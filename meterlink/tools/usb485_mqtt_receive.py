#!/usr/bin/env python3
"""Subscribe to the USB-RS485 cellular telemetry topic and validate samples."""
from __future__ import annotations

import argparse
from datetime import datetime, timezone
import json
from pathlib import Path
import signal
import sys
import time

import paho.mqtt.client as mqtt


def validate_sample(data):
    required = {"schema", "device_id", "boot_id", "seq", "uptime_ms", "source",
                "slave", "function", "register0", "register1"}
    if not isinstance(data, dict) or not required.issubset(data):
        raise ValueError("missing telemetry fields")
    if data["schema"] != "meterlink.usb485.v1" or data["source"] != "modbus_rtu":
        raise ValueError("unexpected schema/source")
    for key in ("device_id", "boot_id"):
        if not isinstance(data[key], str) or not data[key]:
            raise ValueError("invalid " + key)
    for key, low, high in (("seq", 1, 0xffffffff), ("uptime_ms", 0, 0xffffffffffffffff),
                           ("slave", 1, 247), ("register0", 0, 65535), ("register1", 0, 65535)):
        if type(data[key]) is not int or not low <= data[key] <= high:
            raise ValueError("invalid " + key)
    if type(data["function"]) is not int or data["function"] not in (3, 4):
        raise ValueError("unexpected Modbus function")
    return data


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", default="broker.emqx.io")
    parser.add_argument("--port", type=int, default=1883)
    parser.add_argument("--topic", default="meterlink/usb485/test")
    parser.add_argument("--expected-device", help="accept only this device_id")
    parser.add_argument("--expected-boot", help="accept only this boot_id")
    parser.add_argument("--timeout", type=float, default=0,
                        help="seconds; 0 means keep listening")
    parser.add_argument("--count", type=int, default=0,
                        help="valid messages to receive; 0 means unlimited")
    parser.add_argument("--output", type=Path,
                        help="append received envelopes as JSONL")
    args = parser.parse_args()
    if args.timeout < 0 or args.count < 0 or not args.topic:
        parser.error("invalid timeout, count, or topic")

    stopped = False
    received = 0
    previous_seq = {}
    output = None

    def stop(_signum, _frame):
        nonlocal stopped
        stopped = True

    signal.signal(signal.SIGINT, stop)
    signal.signal(signal.SIGTERM, stop)

    client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2,
                         client_id="usb485-monitor-" + str(int(time.time() * 1000)))

    def on_connect(client, _userdata, _flags, reason, _properties):
        if reason.is_failure:
            print(f"MQTT connection rejected: {reason}", file=sys.stderr, flush=True)
        else:
            print(f"MQTT connected: {reason}; subscribing {args.topic}", flush=True)
            client.subscribe(args.topic, qos=1)

    def on_subscribe(_client, _userdata, mid, reasons, _properties):
        if reasons and all(not reason.is_failure for reason in reasons):
            print(f"MQTT subscription confirmed: {args.topic}; mid={mid}", flush=True)
        else:
            print(f"MQTT subscription rejected: {reasons}", file=sys.stderr, flush=True)

    def on_disconnect(_client, _userdata, _flags, reason, _properties):
        if not stopped:
            print(f"MQTT disconnected: {reason}; waiting for reconnect", file=sys.stderr, flush=True)

    def on_message(_client, _userdata, message):
        nonlocal received
        if message.retain:
            print("IGNORED retained message: waiting for live device data", flush=True)
            return
        try:
            data = validate_sample(json.loads(message.payload.decode("utf-8")))
            if ((args.expected_device and data["device_id"] != args.expected_device) or
                    (args.expected_boot and data["boot_id"] != args.expected_boot)):
                print("IGNORED message from another device or boot", flush=True)
                return
            identity = data["device_id"], data["boot_id"]
            old_seq = previous_seq.get(identity)
            if old_seq is not None and data["seq"] <= old_seq:
                print(f"WARNING: non-increasing seq {old_seq} -> {data['seq']}",
                      file=sys.stderr, flush=True)
            previous_seq[identity] = data["seq"]
            received += 1
            envelope = {
                "received_at": datetime.now(timezone.utc).isoformat(),
                "topic": message.topic,
                "qos": message.qos,
                "retained": message.retain,
                "data": data,
            }
            line = json.dumps(envelope, ensure_ascii=False, separators=(",", ":"))
            print(f"VALID USB485 DATA: {line}", flush=True)
            if output:
                output.write(line + "\n")
                output.flush()
        except (UnicodeDecodeError, json.JSONDecodeError, TypeError, ValueError) as error:
            print(f"INVALID MQTT PAYLOAD on {message.topic}: {error}",
                  file=sys.stderr, flush=True)

    client.on_connect = on_connect
    client.on_subscribe = on_subscribe
    client.on_disconnect = on_disconnect
    client.on_message = on_message
    client.reconnect_delay_set(1, 15)
    client.connect_timeout = 8
    if args.output:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        output = args.output.open("a", encoding="utf-8")
    deadline = time.monotonic() + args.timeout if args.timeout else None
    try:
        client.connect_async(args.host, args.port, keepalive=30)
        client.loop_start()
        while not stopped:
            if deadline is not None and time.monotonic() >= deadline:
                break
            if args.count and received >= args.count:
                break
            time.sleep(0.1)
    except OSError as error:
        print(f"MQTT receiver error: {error}", file=sys.stderr)
        return 1
    finally:
        stopped = True
        client.disconnect()
        client.loop_stop()
        if output:
            output.close()
    print(f"Received {received} valid USB485 sample(s)", file=sys.stderr)
    return 0 if received or args.timeout == 0 else 1


if __name__ == "__main__":
    raise SystemExit(main())
