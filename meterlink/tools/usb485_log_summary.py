#!/usr/bin/env python3
"""Read real USB485 serial/MQTT evidence without opening a device or publishing."""
from __future__ import annotations

import argparse
from collections import Counter
from datetime import datetime, timezone
import json
import os
from pathlib import Path
import re
import signal
from statistics import median
import tempfile
import time


STAMP = re.compile(r"^[IWEVD] \((\d+)\) [^:]+: (.*)$")
ANSI = re.compile(r"\x1b\[[0-9;]*m")
CEREG = re.compile(r"^\+CEREG:\s*(\d+)(?:\s*,\s*(\d+)(?=\s*(?:,|$)))?")
HOST_MONITOR = re.compile(r"^\[HOST_MONITOR ([^\]]+)\]\s+([A-Z_]+)(?:\s+(.*))?$")


def identity(payload):
    return (payload.get("device_id"), payload.get("boot_id"), payload.get("seq"))


def identifiable(payload):
    device, boot, seq = identity(payload)
    return (isinstance(device, str) and bool(device) and isinstance(boot, str) and bool(boot)
            and type(seq) is int and seq >= 0)


def file_info(path):
    stat = path.stat()
    modified = datetime.fromtimestamp(stat.st_mtime, timezone.utc)
    return {"path": str(path), "bytes": stat.st_size,
            "modified_at": modified.isoformat(),
            "age_seconds": round((datetime.now(timezone.utc) - modified).total_seconds(), 2)}


def summarize(serial_path, mqtt_path=None, device_id=None):
    text = ANSI.sub("", serial_path.read_text(encoding="utf-8", errors="replace"))
    boots = []
    samples = []
    registrations = []
    rf_writes = []
    pubacks = []
    publishes = []
    diagnostics = []
    modem_errors = Counter()
    timeouts = invalid_frames = disconnects = queue_drops = mqtt_connections = 0
    uptime = last_observed_uptime = last_stamp = None
    boot = None
    sequence = None
    segment = 0
    complete_since_boot = False
    capture_active = True  # Legacy logs have no HOST_MONITOR records.
    monitor_events = []
    observation_boundaries = []
    observation_gaps = []
    open_gap = None
    drops_by_segment = Counter()
    last_command = None
    pending_payload = None
    pending_client = None
    submitted_mid = None
    active_diagnostic = None

    def break_observation(reason, line_number, host_time=None, preserve_stamp=False):
        nonlocal boot, sequence, segment, complete_since_boot, uptime, last_stamp
        nonlocal last_command, pending_payload, pending_client, submitted_mid, active_diagnostic
        observation_boundaries.append({"reason": reason, "line_number": line_number,
                                       "host_time": host_time, "previous_boot_id": boot,
                                       "previous_uptime_ms": uptime,
                                       "previous_observation_segment": segment})
        if active_diagnostic:
            active_diagnostic["interrupted_by"] = reason
            active_diagnostic = None
        segment += 1
        boot = sequence = None
        complete_since_boot = False
        last_command = pending_payload = pending_client = submitted_mid = None
        if not preserve_stamp:
            uptime = last_stamp = None

    for line_number, raw in enumerate(text.splitlines(), 1):
        line = raw.strip()
        host = HOST_MONITOR.match(line)
        if host:
            event = {"host_time": host[1], "event": host[2], "details": host[3] or "",
                     "line_number": line_number, "previous_boot_id": boot,
                     "previous_uptime_ms": uptime}
            duration = re.search(r"host_observation_gap_seconds=([0-9.]+)", event["details"])
            if duration:
                try:
                    event["host_observation_gap_seconds"] = float(duration[1])
                except ValueError:
                    pass
            monitor_events.append(event)
            if host[2] in {"START", "STOP", "OBSERVATION_GAP_BEGIN", "RECONNECTED"}:
                break_observation(host[2], line_number, host[1])
                capture_active = host[2] in {"START", "RECONNECTED"}
                if host[2] == "OBSERVATION_GAP_BEGIN":
                    open_gap = {"begin_host_time": host[1], "begin_line_number": line_number,
                                "end_host_time": None, "host_observation_gap_seconds": None}
                    observation_gaps.append(open_gap)
                elif host[2] == "RECONNECTED":
                    if open_gap is None:
                        open_gap = {"begin_host_time": None, "begin_line_number": None,
                                    "end_host_time": None, "host_observation_gap_seconds": None}
                        observation_gaps.append(open_gap)
                    open_gap.update(end_host_time=host[1], end_line_number=line_number,
                                    host_observation_gap_seconds=event.get("host_observation_gap_seconds"))
                    open_gap = None
                elif open_gap is not None:
                    # A later monitor process must not close an earlier
                    # process's unresolved gap as if capture were continuous.
                    open_gap["interrupted_by"] = host[2]
                    open_gap["monitor_boundary_host_time"] = host[1]
                    if "host_observation_gap_seconds" in event:
                        open_gap["host_observation_gap_seconds"] = event["host_observation_gap_seconds"]
                    open_gap = None
            event["observation_segment"] = segment
            continue
        stamp = STAMP.match(line)
        if stamp:
            next_uptime = int(stamp[1])
            if last_stamp is not None and next_uptime < last_stamp:
                break_observation("DEVICE_UPTIME_REGRESSION", line_number)
            uptime = last_stamp = last_observed_uptime = next_uptime
            line = stamp[2]
        boot_match = re.search(r"boot_id=([0-9a-fA-F]+);", line)
        if boot_match:
            break_observation("BOOT_MARKER", line_number, preserve_stamp=True)
            boot = boot_match[1]
            sequence = 0
            complete_since_boot = capture_active
            boots.append({"boot_id": boot, "uptime_ms": uptime,
                          "observation_segment": segment})
        if line.startswith("DIAGNOSTIC BEGIN "):
            active_diagnostic = {"command": line.removeprefix("DIAGNOSTIC BEGIN "),
                                 "begin_uptime_ms": uptime, "end_uptime_ms": None,
                                 "response_lines": []}
            diagnostics.append(active_diagnostic)
        elif line.startswith("DIAGNOSTIC END "):
            if active_diagnostic and line.removeprefix("DIAGNOSTIC END ") == active_diagnostic["command"]:
                active_diagnostic["end_uptime_ms"] = uptime
                active_diagnostic = None
        elif active_diagnostic and line and not line.startswith("MODEM TX: "):
            active_diagnostic["response_lines"].append(line)
        if line.startswith("MODEM TX: "):
            last_command = line.removeprefix("MODEM TX: ")
            # Match ACKs only within this command's response window.  A late
            # URC from an earlier publish must not confirm a different sample.
            pending_payload = None
            pending_client = submitted_mid = None
            rf = re.fullmatch(r"AT\+CFUN=([01])", last_command)
            if rf:
                rf_writes.append({"boot_id": boot, "uptime_ms": uptime,
                                  "command": last_command})
            if last_command.startswith("AT+MQTTPUB="):
                client_match = re.match(r"AT\+MQTTPUB=(\d+),", last_command)
                pending_client = int(client_match[1]) if client_match else None
                payload_match = re.search(r',"(\{.*\})"$', last_command)
                if payload_match:
                    try:
                        payload = json.loads(payload_match[1])
                        if isinstance(payload, dict):
                            pending_payload = payload
                            publishes.append({"uptime_ms": uptime, "data": payload,
                                              "observation_segment": segment})
                    except json.JSONDecodeError:
                        pass
        sample = re.search(r"MODBUS DATA VALID CRC: register0=(\d+) register1=(\d+)", line)
        if sample:
            if sequence is not None:
                sequence += 1
            samples.append({"boot_id": boot, "seq_inferred": sequence,
                            "seq_inference_status": "counted_from_boot_marker" if sequence is not None else "unknown",
                            "observation_segment": segment,
                            "uptime_ms_logged": uptime,
                            "register0": int(sample[1]), "register1": int(sample[2])})
        cereg = CEREG.match(line)
        if cereg:
            # Query responses include <n>,<stat>; URCs start with <stat>.
            # Quoted numeric TAC fields must not be mistaken for <stat>.
            status = cereg[2] if cereg[2] is not None else cereg[1]
            registrations.append({"boot_id": boot, "uptime_ms": uptime,
                                  "status": int(status) if status.isdigit() else None,
                                  "raw": line})
        submitted = re.fullmatch(r"\+MQTTPUB:\s*(\d+),\s*(\d+),\s*(\d+)", line)
        if submitted and pending_payload and int(submitted[1]) == pending_client:
            submitted_mid = int(submitted[2])
        ack = re.fullmatch(r'\+MQTTURC: "puback",\s*(\d+),\s*(\d+),\s*(-?\d+)', line)
        if ack:
            duplicate = int(ack[3])
            matched = (int(ack[1]) == pending_client and int(ack[2]) == submitted_mid
                       and duplicate in {0, 1} and pending_payload is not None)
            pubacks.append({"boot_id": boot, "uptime_ms": uptime,
                            "observation_segment": segment,
                            "client": int(ack[1]), "mid": int(ack[2]), "duplicate": duplicate,
                            "matched_to_current_publish": matched,
                            "data": pending_payload if matched else None})
            if matched:
                pending_payload = None
                pending_client = submitted_mid = None
        if re.search(r'\+MQTTURC: "conn",5,0(?:\D|$)', line):
            mqtt_connections += 1
        error = re.search(r"\+CME ERROR: (\d+)", line)
        if error:
            modem_errors[error[1]] += 1
        timeouts += "No valid Modbus response in" in line
        invalid_frames += "bytes but no valid Modbus CRC frame" in line
        disconnects += "USB-RS485 converter disconnected" in line
        dropped = "RAM sample queue full: dropped new" in line
        queue_drops += dropped
        drops_by_segment[segment] += dropped

    intervals = [b["uptime_ms_logged"] - a["uptime_ms_logged"]
                 for a, b in zip(samples, samples[1:])
                 if a["boot_id"] is not None and a["boot_id"] == b["boot_id"]
                 and a["observation_segment"] == b["observation_segment"]
                 and a["uptime_ms_logged"] is not None and b["uptime_ms_logged"] is not None
                 and b["uptime_ms_logged"] >= a["uptime_ms_logged"]]
    successful = [ack for ack in pubacks if ack["matched_to_current_publish"]]
    acknowledged = {identity(ack["data"]): ack["data"] for ack in successful if ack["data"]}
    transmitted = {identity(pub["data"]): pub["data"] for pub in publishes if identifiable(pub["data"])}
    envelopes = []
    invalid_json_lines = 0
    if mqtt_path and mqtt_path.exists():
        for line in mqtt_path.read_text(encoding="utf-8", errors="replace").splitlines():
            try:
                envelope = json.loads(line)
                if isinstance(envelope, dict) and isinstance(envelope.get("data"), dict):
                    envelopes.append(envelope)
                else:
                    invalid_json_lines += 1
            except json.JSONDecodeError:
                invalid_json_lines += 1
    boot_ids = {item["boot_id"] for item in boots}
    scoped = [item for item in envelopes
              if (device_id is None or item["data"].get("device_id") == device_id)
              and (item["data"].get("boot_id") in boot_ids or identity(item["data"]) in transmitted)]
    matching = [item for item in scoped if transmitted.get(identity(item["data"])) == item["data"]]
    matched_ids = {identity(item["data"]) for item in matching}
    ack_matched_ids = matched_ids & acknowledged.keys()
    counters = Counter(item["status"] for item in registrations)
    latest_boot_samples = [item for item in samples if item["boot_id"] == boot
                           and item["observation_segment"] == segment]
    latest_boot_acks = {identity(ack["data"]) for ack in successful
                       if ack["observation_segment"] == segment and ack["data"].get("boot_id") == boot}
    capture_status = ("legacy_log_unknown" if not monitor_events else
                      "observation_gap" if open_gap else
                      "observing" if capture_active else "stopped")
    open_gap_seconds = None
    if open_gap and open_gap.get("begin_host_time"):
        try:
            started = datetime.fromisoformat(open_gap["begin_host_time"])
            if started.tzinfo is not None:
                open_gap_seconds = round(max(0, (datetime.now(timezone.utc) - started).total_seconds()), 2)
        except ValueError:
            pass

    return {
        "generated_at": datetime.now(timezone.utc).isoformat(),
        "serial_log": file_info(serial_path),
        "mqtt_log": file_info(mqtt_path) if mqtt_path and mqtt_path.exists() else None,
        "expected_device_id": device_id,
        "boots": boots,
        "monitor_events": monitor_events,
        "observation_gaps": observation_gaps,
        "observation_boundaries": observation_boundaries,
        "log_completeness": {
            "boot_marker_observed": bool(boots),
            "capture_status": capture_status,
            "open_host_observation_gap_seconds": open_gap_seconds,
            "current_boot_id": boot,
            "last_observed_boot_id": boots[-1]["boot_id"] if boots else None,
            "last_observed_device_uptime_ms": last_observed_uptime,
            "current_observation_segment": segment,
            "current_observation_complete_since_boot": complete_since_boot and boot is not None,
            "samples_with_unknown_boot_count": sum(item["boot_id"] is None for item in samples),
            "uptime_regression_count": sum(item["reason"] == "DEVICE_UPTIME_REGRESSION" for item in observation_boundaries),
            "uptime_regression_note": "A timestamp decrease marks uncertain observation continuity. Task/core log ordering can also cause it; this does not prove an MCU reset.",
            "sample_interval_over_6000ms_count": sum(interval > 6000 for interval in intervals),
            "note": "A boot marker does not prove uninterrupted capture. A brief no-reset serial reopening for diagnostics can omit lines; inspect sample intervals and monitor windows.",
        },
        "diagnostics": diagnostics,
        "last_device_uptime_ms": last_observed_uptime,
        "sensor": {
            "crc_valid_frames": len(samples), "timeouts": timeouts,
            "invalid_crc_responses": invalid_frames, "usb_disconnects": disconnects,
            "first_sample": samples[0] if samples else None,
            "last_sample": samples[-1] if samples else None,
            "interval_ms": {"count": len(intervals), "min": min(intervals),
                            "median": median(intervals), "max": max(intervals)} if intervals else None,
            "sequence_note": "seq_inferred counts CRC records only within uninterrupted observation from a boot marker; null means unknown. Payload seq is separately logged, not inferred.",
        },
        "registration": {"status_counts": dict(counters),
                         "registered_reports": counters[1] + counters[5],
                         "denied_reports": counters[3],
                         "first_report": registrations[0] if registrations else None,
                         "last_report": registrations[-1] if registrations else None,
                         "status_meaning": {0: "not registered, not searching", 1: "home registered",
                                            2: "searching", 3: "registration denied", 5: "roaming registered"}},
        "radio_recovery": {"cfun_writes": rf_writes,
                           "cfun_writes_before_uptime_600s": sum(item["uptime_ms"] is not None and item["uptime_ms"] < 600000 for item in rf_writes)},
        "mqtt": {
            "successful_connection_urcs": mqtt_connections,
            "puback_urc_count": len(pubacks),
            "puback_success_count": len(successful),
            "puback_unmatched_count": len(pubacks) - len(successful),
            "puback_retransmitted_count": sum(ack["duplicate"] == 1 for ack in successful),
            "puback_note": "The final PUBACK field is duplicate (0 or 1), not a success/error code. Count only ACKs matching the session/mid returned by this publish.",
            "puback_unique_payload_count": len(acknowledged),
            "first_successful_puback": successful[0] if successful else None,
            "last_successful_puback": successful[-1] if successful else None,
            "pc_envelopes_total": len(envelopes),
            "pc_envelopes_current_device_boots": len(scoped),
            "pc_scope_note": "Observed boot markers or identities of real serial TX payloads establish MQTT scope; a payload identity does not restore boot continuity or queue estimates.",
            "pc_payload_exact_matches_to_serial_tx": len(matching),
            "pc_unique_payloads_matching_tx": len(matched_ids),
            "pc_unique_payloads_matching_puback": len(ack_matched_ids),
            "pc_unmatched_current_envelopes": len(scoped) - len(matching),
            "pc_invalid_json_lines": invalid_json_lines,
            "last_pc_matching_envelope": matching[-1] if matching else None,
        },
        "ram_queue": {
            "dropped_new_samples": queue_drops,
            "current_boot_pending_estimate": max(0, len(latest_boot_samples) - len(latest_boot_acks) - drops_by_segment[segment])
            if complete_since_boot and boot is not None else None,
            "note": "Estimate requires continuous observation from the current boot marker; host boundaries or uptime regression invalidate it until a new marker. Pending samples are RAM only and lost at power-off.",
        },
        "cme_error_counts": dict(modem_errors),
    }


def write_atomic(path, rendered):
    path.parent.mkdir(parents=True, exist_ok=True)
    temporary = None
    try:
        with tempfile.NamedTemporaryFile(mode="w", encoding="utf-8", dir=path.parent,
                                         prefix="." + path.name + ".", delete=False) as stream:
            temporary = Path(stream.name)
            stream.write(rendered)
        os.replace(temporary, path)
    finally:
        if temporary and temporary.exists():
            temporary.unlink()


def health_line(summary):
    status = summary["registration"]["last_report"]
    capture = summary["log_completeness"]
    return (f"{summary['generated_at']} capture={capture['capture_status']} "
            f"host_gap_s={capture['open_host_observation_gap_seconds']} "
            f"last_known_uptime_ms={summary['last_device_uptime_ms']} "
            f"samples={summary['sensor']['crc_valid_frames']} "
            f"timeouts={summary['sensor']['timeouts']} "
            f"last_known_registration={status['status'] if status else 'unknown'} "
            f"4G_PUBACK={summary['mqtt']['puback_success_count']} "
            f"PC_exact={summary['mqtt']['pc_unique_payloads_matching_tx']} "
            f"PC_ACK_match={summary['mqtt']['pc_unique_payloads_matching_puback']} "
            f"dropped={summary['ram_queue']['dropped_new_samples']} "
            f"serial_log_file_age_s={summary['serial_log']['age_seconds']}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--serial-log", required=True, type=Path)
    parser.add_argument("--mqtt-log", type=Path)
    parser.add_argument("--device-id")
    parser.add_argument("--output", type=Path)
    parser.add_argument("--watch-interval", type=float, default=0,
                        help="refresh seconds; 0 (default) prints one JSON summary")
    args = parser.parse_args()
    if not 0 <= args.watch_interval < float("inf"):
        parser.error("watch interval must be finite and non-negative")
    if args.output and args.output.resolve() in {args.serial_log.resolve(), args.mqtt_log.resolve() if args.mqtt_log else None}:
        parser.error("output must not overwrite an input log")
    stopped = False

    def stop(_signum, _frame):
        nonlocal stopped
        stopped = True

    signal.signal(signal.SIGINT, stop)
    signal.signal(signal.SIGTERM, stop)
    previous_matches = 0
    while not stopped:
        summary = summarize(args.serial_log, args.mqtt_log, args.device_id)
        rendered = json.dumps(summary, ensure_ascii=False, indent=2) + "\n"
        if args.output:
            write_atomic(args.output, rendered)
        if not args.watch_interval:
            print(rendered, end="")
            break
        print(health_line(summary), flush=True)
        matches = summary["mqtt"]["pc_unique_payloads_matching_tx"]
        if matches > previous_matches:
            envelope = summary["mqtt"]["last_pc_matching_envelope"]
            data = envelope["data"]
            print("\n" + "!" * 72 +
                  f"\n*** VERIFIED DEVICE MQTT PAYLOAD IN PC LOG: new_unique={matches - previous_matches} "
                  f"device={data.get('device_id')} boot={data.get('boot_id')} seq={data.get('seq')} "
                  f"received_at={envelope.get('received_at')} "
                  f"registers={data.get('register0')},{data.get('register1')} ***\n" +
                  "!" * 72 + "\n", flush=True)
        previous_matches = matches
        deadline = time.monotonic() + args.watch_interval
        while not stopped and time.monotonic() < deadline:
            time.sleep(min(1, max(0, deadline - time.monotonic())))


if __name__ == "__main__":
    main()
