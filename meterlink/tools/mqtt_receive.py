#!/usr/bin/env python3
"""Receive bench telemetry, or test the PC <-> public broker path explicitly."""
from __future__ import annotations

import argparse
from datetime import datetime, timezone
import json
from pathlib import Path
import queue
import signal
import sys
import threading
import time
import uuid

import paho.mqtt.client as mqtt


def parse_telemetry(payload: bytes) -> dict:
    """Validate the source marker so raw serial data never becomes meter readings."""
    if len(payload) > 8192:
        raise ValueError("payload exceeds bench limit")
    data = json.loads(payload)
    if not isinstance(data, dict) or data.get("schema") != "meterlink.bench.v1":
        raise ValueError("not a MeterLink bench message")
    if data.get("source") not in {"runtime_status", "uart_rx", "modbus_response", "modbus_sensor", "uart_tx_test", "pc_broker_probe"}:
        raise ValueError("unknown bench source")
    if data.get("meter_reading_valid") is not False:
        raise ValueError("bench messages must not claim valid meter readings")
    if not isinstance(data.get("device_id"), str) or not data["device_id"]:
        raise ValueError("missing device_id")
    for name in ("seq", "uptime_ms"):
        if type(data.get(name)) is not int or data[name] < 0:
            raise ValueError(f"invalid {name}")
    if data["source"] == "modbus_sensor":
        if data.get("sensor_reading_valid") is not True or not isinstance(data.get("sensor"), dict):
            raise ValueError("invalid Modbus sensor reading")
        sensor = data["sensor"]
        for name in ("temperature_c", "humidity_rh", "register0", "register1"):
            if name not in sensor or not isinstance(sensor[name], (int, float)):
                raise ValueError(f"missing sensor field: {name}")
    if data["source"] == "modbus_response":
        frame = bytes.fromhex(data.get("raw_hex", ""))
        if data.get("modbus_frame_valid") is not True or len(frame) not in (5, 9):
            raise ValueError("missing validated Modbus response")
        crc = 0xffff
        for value in frame[:-2]:
            crc ^= value
            for _ in range(8):
                crc = ((crc >> 1) ^ 0xa001) if crc & 1 else crc >> 1
        if crc != int.from_bytes(frame[-2:], "little"):
            raise ValueError("invalid Modbus response CRC")
        registers = data.get("modbus", {})
        if not isinstance(registers, dict):
            raise ValueError("invalid Modbus metadata")
        if frame[0] != registers.get("slave") or frame[1] != registers.get("function"):
            raise ValueError("Modbus frame metadata mismatch")
        if frame[1] in (3, 4) and len(frame) == 9 and frame[2] == 4:
            if [registers.get("register0"), registers.get("register1")] != [
                    int.from_bytes(frame[3:5], "big"), int.from_bytes(frame[5:7], "big")]:
                raise ValueError("Modbus register values mismatch")
        elif not (len(frame) == 5 and frame[1] in (0x83, 0x84) and frame[2] == registers.get("exception_code")):
            raise ValueError("invalid Modbus function or length")
    if data["source"] in {"uart_rx", "modbus_response", "modbus_sensor", "uart_tx_test"}:
        raw = data.get("raw_hex")
        length = data.get("raw_length")
        if not isinstance(raw, str) or type(length) is not int or not 1 <= length <= 192:
            raise ValueError("invalid UART chunk")
        if len(raw) != length * 2 or len(bytes.fromhex(raw)) != length:
            raise ValueError("UART length/hex mismatch")
    return data


def arguments() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", default="broker.emqx.io")
    parser.add_argument("--port", type=int, default=1883)
    parser.add_argument("--device", help="e.g. ml-aabbccddeeff; narrows the topic")
    parser.add_argument("--topic", help="custom subscription filter")
    parser.add_argument("--output", type=Path, help="append received envelopes as JSONL")
    parser.add_argument("--timeout", type=float, default=0, help="seconds; 0 means keep listening")
    parser.add_argument("--count", type=int, default=0, help="stop after N messages; 0 means unlimited")
    parser.add_argument("--source", choices=["runtime_status", "uart_rx", "modbus_response", "modbus_sensor", "uart_tx_test", "pc_broker_probe"],
                        help="only print/count this bench source")
    parser.add_argument("--self-test", action="store_true", help="publish a labelled PC probe to a fresh private topic")
    args = parser.parse_args()
    if args.device and ("/" in args.device or "+" in args.device or "#" in args.device):
        parser.error("device_id must be a single literal topic segment")
    if args.timeout < 0 or args.count < 0:
        parser.error("timeout and count must be nonnegative")
    if args.self_test and (args.device or args.topic):
        parser.error("--self-test uses its own isolated topic; omit --device/--topic")
    return args


def main() -> int:
    args = arguments()
    run = uuid.uuid4().hex
    device = f"pc-{run}" if args.self_test else args.device
    topic = args.topic or f"meterlink/bench/{device or '+'}/telemetry"
    timeout = args.timeout or (20 if args.self_test else 0)
    count_limit = 1 if args.self_test else args.count
    messages: queue.Queue = queue.Queue(maxsize=256)
    subscribed = threading.Event()
    stopped = threading.Event()
    failures: list[str] = []
    received = 0
    probe_sent = False
    output = None

    def on_connect(client, userdata, flags, reason, properties):
        if reason.is_failure:
            failures.append(f"connection refused: {reason}")
            stopped.set()
            return
        result, _ = client.subscribe(topic, qos=1)
        if result != mqtt.MQTT_ERR_SUCCESS:
            failures.append(f"subscribe failed: {result}")
            stopped.set()

    def on_subscribe(client, userdata, mid, reasons, properties):
        if any(reason.is_failure for reason in reasons):
            failures.append("broker rejected subscription")
            stopped.set()
        else:
            subscribed.set()

    def on_message(client, userdata, message):
        try:
            messages.put_nowait((message.topic, bytes(message.payload), bool(message.retain)))
        except queue.Full:
            failures.append("receiver queue full; output could not keep up")
            stopped.set()

    def on_disconnect(client, userdata, flags, reason, properties):
        subscribed.clear()
        if not stopped.is_set():
            print(f"MQTT disconnected ({reason}); reconnecting", file=sys.stderr, flush=True)

    def stop(signum, frame):
        stopped.set()

    signal.signal(signal.SIGINT, stop)
    signal.signal(signal.SIGTERM, stop)
    client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2, client_id=f"ml-pc-{run[:20]}")
    client.on_connect = on_connect
    client.on_subscribe = on_subscribe
    client.on_message = on_message
    client.on_disconnect = on_disconnect
    client.reconnect_delay_set(1, 15)
    client.connect_timeout = 8
    try:
        if args.output:
            args.output.parent.mkdir(parents=True, exist_ok=True)
            output = args.output.open("a", encoding="utf-8")
        print(f"Broker: {args.host}:{args.port}; topic: {topic}", file=sys.stderr, flush=True)
        print("Self-test source is PC; this does not verify an ESP32 or RS485." if args.self_test else
              "Public test broker: only bench telemetry; QoS 1 duplicates are possible.", file=sys.stderr, flush=True)
        # Start the deadline before initial connection attempts, not after a successful connect.
        deadline = time.monotonic() + timeout if timeout else None
        client.connect_async(args.host, args.port, keepalive=30)
        client.loop_start()
        while not stopped.is_set():
            if deadline is not None and time.monotonic() >= deadline:
                break
            if args.self_test and subscribed.is_set() and not probe_sent:
                probe = {
                    "schema": "meterlink.bench.v1", "device_id": device,
                    "boot_id": run[:8], "seq": 1, "uptime_ms": 0,
                    "source": "pc_broker_probe", "meter_reading_valid": False,
                    "note": "PC broker integration test; not ESP32 telemetry",
                }
                result = client.publish(topic, json.dumps(probe), qos=1, retain=False)
                if result.rc != mqtt.MQTT_ERR_SUCCESS:
                    raise RuntimeError(f"probe publish failed: {result.rc}")
                probe_sent = True
            try:
                actual_topic, payload, retained = messages.get(timeout=0.1)
            except queue.Empty:
                continue
            try:
                data = parse_telemetry(payload)
                if args.self_test and (data["device_id"] != device or data["source"] != "pc_broker_probe"):
                    continue
                if args.source and data["source"] != args.source:
                    continue
            except (ValueError, UnicodeError, TypeError) as error:
                print(f"Ignored invalid message on {actual_topic}: {error}", file=sys.stderr, flush=True)
                continue
            envelope = {
                "received_at": datetime.now(timezone.utc).isoformat(),
                "topic": actual_topic, "retained": retained, "data": data,
            }
            line = json.dumps(envelope, ensure_ascii=False, separators=(",", ":"))
            print(line, flush=True)
            if output:
                output.write(line + "\n")
                output.flush()
            received += 1
            if count_limit and received >= count_limit:
                break
    except (OSError, RuntimeError) as error:
        failures.append(str(error))
    finally:
        stopped.set()
        client.disconnect()
        client.loop_stop()
        if output:
            output.close()
    for failure in failures:
        print(f"ERROR: {failure}", file=sys.stderr)
    print(f"Received {received} valid message(s)", file=sys.stderr)
    return 1 if failures or received == 0 or (count_limit and received < count_limit) else 0


if __name__ == "__main__":
    raise SystemExit(main())
