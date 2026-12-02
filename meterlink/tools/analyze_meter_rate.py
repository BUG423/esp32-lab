#!/usr/bin/env python3
"""Offline meter-rate evidence: serial text/JSONL and optional cloud SQL exports.

Example:
  python meterlink/tools/analyze_meter_rate.py serial.jsonl \
      --cloud-samples meter_samples.json --output rate-report.json

Pass one serial representation per capture, not both mirrored serial.log/JSONL.
No hardware, MQTT, database, or network connections are made by this program.
Cloud input is a JSON array, {"meter_samples": [...]}, or JSONL SQL row export.
"""
from __future__ import annotations

import argparse
from collections import Counter, defaultdict
import json
import math
from pathlib import Path
import re
import statistics

MARKERS = ("METER_SAMPLE", "METER_TRANSACTION", "METERLINK_STATUS",
           "BATCH_ACKED", "SAMPLE_CONFIG_APPLIED")
MARKER_RE = re.compile(r"\b(" + "|".join(MARKERS) + r")\s+(\{.*)")
CONFIG_KEYS = ("period_ms", "gap_ms", "mask")
LABELS = {1: "one_import_energy_read", 2: "one_voltage_read",
          3: "one_complete_energy_voltage_pair"}


def integer(value):
    return isinstance(value, int) and not isinstance(value, bool)


def distribution(values):
    values = sorted(v for v in values if isinstance(v, (int, float))
                    and not isinstance(v, bool) and math.isfinite(v))
    if not values:
        return None

    def percentile(p):
        index = (len(values) - 1) * p
        low = int(index)
        high = min(low + 1, len(values) - 1)
        return values[low] + (values[high] - values[low]) * (index - low)

    return {"count": len(values), "min": values[0], "mean": statistics.mean(values),
            "p50": percentile(.5), "p95": percentile(.95), "p99": percentile(.99),
            "max": values[-1]}


def normalize_line(line):
    """Return one event or None; malformed recognized JSON raises ValueError."""
    line = line.strip()
    if not line:
        return None
    if line.startswith("{"):
        obj = json.loads(line)
        if not isinstance(obj, dict):
            raise ValueError("event must be an object")
        if isinstance(obj.get("line"), str):
            result = normalize_line(obj["line"])
            if result is not None:
                result.setdefault("host_utc", obj.get("host_utc"))
            return result
        kind = obj.get("event", obj.get("type", obj.get("kind")))
        if isinstance(kind, str) and kind.upper() in MARKERS:
            obj["event"] = kind.upper()
        return obj
    match = MARKER_RE.search(line)
    if match:
        obj, _ = json.JSONDecoder().raw_decode(match[2])
        if not isinstance(obj, dict):
            raise ValueError("event must be an object")
        return dict(obj, event=match[1])
    return None


def read_events(paths):
    events, errors = [], []
    ignored = 0
    for path in paths:
        with Path(path).open(encoding="utf-8", errors="replace") as handle:
            for line_no, line in enumerate(handle, 1):
                try:
                    event = normalize_line(line)
                except (ValueError, TypeError, RecursionError) as error:
                    errors.append({"path": str(path), "line": line_no, "error": str(error)})
                    continue
                if event is None:
                    ignored += 1
                else:
                    events.append(event)
    return events, {"parsed_events": len(events), "ignored_text_lines": ignored,
                    "parse_error_count": len(errors), "parse_errors": errors[:30]}


def read_cloud(paths):
    rows = []
    for path in paths:
        text = Path(path).read_text(encoding="utf-8")
        try:
            obj = json.loads(text)
        except json.JSONDecodeError:
            objects = [json.loads(line) for line in text.splitlines() if line.strip()]
        else:
            objects = obj if isinstance(obj, list) else [obj]
        for obj in objects:
            if isinstance(obj, dict) and ("meter_samples" in obj or "rows" in obj):
                rows.extend(obj.get("meter_samples", obj.get("rows")))
            else:
                rows.append(obj)
    for row in rows:
        if not isinstance(row, dict) or not all(key in row for key in ("device_id", "boot_id", "seq")):
            raise ValueError("cloud rows require device_id, boot_id and seq")
        if not integer(row["seq"]):
            raise ValueError("cloud seq must be an integer")
    return rows


def dlt_frames(data):
    """Extract complete frames, including invalid checksums for diagnostics."""
    frames = []
    offset = 0
    while offset + 12 <= len(data):
        if data[offset] != 0x68 or data[offset + 7] != 0x68:
            offset += 1
            continue
        end = offset + 12 + data[offset + 9]
        if end > len(data):
            offset += 1
            continue
        raw = data[offset:end]
        frames.append({"address": raw[1:7][::-1].hex().upper(), "control": raw[8],
                       "data": bytes((b - 0x33) & 255 for b in raw[10:-2]),
                       "valid": raw[-1] == 0x16 and sum(raw[:-2]) & 255 == raw[-2],
                       "start": offset, "end": end})
        offset = end
    return frames


def frame_wire_bytes(data, frame):
    start = frame["start"]
    while start and data[start - 1] == 0xFE:
        start -= 1
    return frame["end"] - start


def legacy_transactions(events):
    """Diagnostic TX timestamps are TX-done, RX timestamps are chunk-read time."""
    result, pending = [], None
    device, boot = None, None

    def close(reason):
        nonlocal pending
        if pending:
            item = {key: value for key, value in pending.items() if not key.startswith("_")}
            item.update(ok=False, error=reason)
            result.append(item)
            pending = None

    for event in events:
        new_device, new_boot = event.get("device_id", device), event.get("boot_id", boot)
        if (new_device, new_boot) != (device, boot):
            close("identity_changed_before_reply")
        device, boot = new_device, new_boot
        kind = event.get("event")
        if kind not in ("tx", "rx"):
            continue
        try:
            data = bytes.fromhex(event.get("hex", ""))
        except (ValueError, TypeError):
            close("invalid_hex")
            continue
        if kind == "tx":
            close("next_tx_before_valid_reply")
            requests = [f for f in dlt_frames(data) if f["control"] in (0x11, 0x13)]
            if not requests:
                continue
            request = requests[0]
            di = request["data"][:4][::-1].hex().upper() if request["control"] == 0x11 else None
            pending = {"device_id": device, "boot_id": boot, "address": request["address"],
                       "data_identifier": di, "tx_done_us": event.get("mono_us"),
                       "request_bytes": frame_wire_bytes(data, request), "rx_chunks": 0, "invalid_frames": 0,
                       "_request": request, "_rx": b"", "_bad_seen": set()}
            if not request["valid"]:
                close("request_checksum_or_framing")
        elif pending:
            pending["_rx"] += data
            pending["rx_chunks"] += 1
            request = pending["_request"]
            for frame in dlt_frames(pending["_rx"]):
                position = (frame["start"], frame["end"])
                if not frame["valid"]:
                    if position not in pending["_bad_seen"]:
                        pending["invalid_frames"] += 1
                        pending["_bad_seen"].add(position)
                    continue
                if frame["control"] != request["control"] | 0x80:
                    continue
                if request["control"] == 0x11 and (frame["address"] != request["address"]
                                                       or frame["data"][:4] != request["data"][:4]):
                    continue
                end_us, start_us = event.get("mono_us"), pending["tx_done_us"]
                if not integer(end_us) or not integer(start_us) or end_us < start_us:
                    close("missing_or_regressing_mcu_timestamp")
                    break
                item = {key: value for key, value in pending.items() if not key.startswith("_")}
                response_bytes = frame_wire_bytes(pending["_rx"], frame)
                item.update(ok=True, error=None, response_address=frame["address"],
                            rx_read_us=end_us, tx_done_to_rx_read_us=end_us - start_us,
                            response_bytes=response_bytes, observed_rx_bytes=len(pending["_rx"]),
                            ir_1200_8e1_wire_floor_us=(pending["request_bytes"] + response_bytes) * 11e6 / 1200)
                result.append(item)
                pending = None
                break
    close("end_of_capture_before_valid_reply")
    return result


def annotate(events):
    """Carry identity/config from startup status and boundary-applied configs."""
    current_device, current_boot = None, None
    contexts = {}
    result = []
    for raw in events:
        event = dict(raw)
        current_device = event.get("device_id", current_device)
        current_boot = event.get("boot_id", current_boot)
        identity = (current_device, current_boot)
        context = contexts.setdefault(identity, {})
        if event.get("event") in ("METERLINK_STATUS", "SAMPLE_CONFIG_APPLIED", "METER_SAMPLE"):
            for field in ("phase",) + CONFIG_KEYS:
                if field in event:
                    context[field] = event[field]
        event["_identity"] = identity
        event["_config"] = {key: event.get(key, context.get(key)) for key in CONFIG_KEYS}
        event["_phase"] = event.get("phase", context.get("phase"))
        event["_group"] = identity + (event["_phase"],) + tuple(event["_config"][key] for key in CONFIG_KEYS)
        result.append(event)
    return result


def sample_errors(sample):
    errors = []
    for field in ("seq", "captured_us", "cycle_us"):
        if not integer(sample.get(field)) or sample[field] < 0:
            errors.append("invalid_" + field)
    mask = sample["_config"]["mask"]
    if mask not in LABELS:
        errors.append("invalid_mask")
        return errors
    for bit, name in ((1, "energy"), (2, "voltage")):
        for suffix in ("_raw", "_age_us"):
            value = sample.get(name + suffix)
            if mask & bit:
                if not integer(value) or value < 0:
                    errors.append("invalid_" + name + suffix)
            elif value is not None:
                errors.append("unselected_" + name + suffix)
        age = sample.get(name + "_age_us")
        if mask & bit and integer(age) and integer(sample.get("cycle_us")) and age > sample["cycle_us"]:
            errors.append("age_exceeds_cycle_" + name)
    return errors


def counter_delta(statuses, name):
    values = [event[name] for event in statuses if integer(event.get(name))]
    return {"first": values[0], "last": values[-1], "observed_delta": values[-1] - values[0],
            "counter_regressed": any(b < a for a, b in zip(values, values[1:]))} if values else None


def queue_summary(statuses):
    points = [(event.get("uptime_ms"), event.get("pending")) for event in statuses]
    points = [(x, y) for x, y in points if integer(x) and integer(y)]
    points.sort()
    slope = None
    if len(points) >= 2:
        mean_x, mean_y = statistics.mean(x for x, _ in points), statistics.mean(y for _, y in points)
        denom = sum((x - mean_x) ** 2 for x, _ in points)
        if denom:
            slope = sum((x - mean_x) * (y - mean_y) for x, y in points) / denom * 1000
    return {"observations": len(points), "first": points[0][1] if points else None,
            "last": points[-1][1] if points else None, "maximum": max((y for _, y in points), default=None),
            "linear_trend_samples_per_s": slope,
            "dropped_new": counter_delta(statuses, "dropped_new"),
            "publish_failures": counter_delta(statuses, "publish_failures"),
            "transaction_failures": counter_delta(statuses, "transaction_failures"),
            "note": "Counter deltas cover status observations only; phase edges may be outside this window."}


def cloud_summary(samples, rows):
    keys = {(event["_identity"][0], event["_identity"][1], event["seq"]) for event in samples}
    local_by_key = {event["_identity"] + (event["seq"],): event for event in samples}
    selected = [row for row in rows if (row["device_id"], row["boot_id"], row["seq"]) in keys]
    unique = {}
    for row in selected:
        unique.setdefault((row["device_id"], row["boot_id"], row["seq"]), row)
    received = sorted(row["received_us"] for row in unique.values() if integer(row.get("received_us")))
    spread = received[-1] - received[0] if len(received) > 1 else 0
    age = [row["received_us"] - row["sampled_us"] for row in unique.values()
           if integer(row.get("received_us")) and integer(row.get("sampled_us"))]
    missing = sorted(keys - unique.keys(), key=lambda key: key[2])
    mismatches = []
    for key, row in unique.items():
        sample = local_by_key[key]
        compared = {**sample, **sample["_config"]}
        differences = [name for name in CONFIG_KEYS + ("energy_raw", "voltage_raw", "energy_age_us", "voltage_age_us", "cycle_us")
                       if name in row and row[name] != compared.get(name)]
        if differences:
            mismatches.append({"seq": key[2], "fields": differences})
    return {"unique_persisted_samples": len(unique), "local_unique_samples": len(keys),
            "persisted_fraction": len(unique) / len(keys) if keys else None,
            "duplicate_export_rows": len(selected) - len(unique),
            "missing_seq_count": len(missing), "missing_seqs_first_100": [key[2] for key in missing[:100]],
            "content_mismatch_count": len(mismatches), "content_mismatches_first_30": mismatches[:30],
            "arrival_window_us": spread,
            "arrival_rate_hz": (len(received) - 1) * 1e6 / spread if spread else None,
            "received_minus_sampled_us": distribution(age),
            "clock_error_us": distribution([row.get("clock_error_us") for row in unique.values()]),
            "note": "SQL export proves persistence. Batch arrivals, late backfill and device clock error affect arrival rate/age; neither is an upload capacity benchmark."}


def analyze(events, cloud_rows=None):
    annotated = annotate(events)
    groups = defaultdict(list)
    for event in annotated:
        if event.get("event") in MARKERS and event["event"] != "BATCH_ACKED":
            groups[event["_group"]].append(event)
    sample_lookup = {}
    reports, by_group = [], {}
    for key, phase_events in groups.items():
        device, boot, phase, period, gap, mask = key
        all_samples = [event for event in phase_events if event["event"] == "METER_SAMPLE"]
        unique, invalid, duplicates = {}, [], 0
        for sample in all_samples:
            errors = sample_errors(sample)
            if errors:
                invalid.append({"seq": sample.get("seq"), "errors": errors})
                continue
            if sample["seq"] in unique:
                duplicates += 1
            else:
                unique[sample["seq"]] = sample
                sample_lookup[sample["_identity"] + (sample["seq"],)] = key
        samples = sorted(unique.values(), key=lambda event: event["captured_us"])
        times = [event["captured_us"] for event in samples]
        seqs = sorted(unique)
        duration = times[-1] - times[0] if len(times) >= 2 else 0
        intervals = [b - a for a, b in zip(times, times[1:])]
        sequence_gaps = sum(max(0, b - a - 1) for a, b in zip(seqs, seqs[1:]))
        txs = [event for event in phase_events if event["event"] == "METER_TRANSACTION"]
        transaction_reports = {}
        for kind in sorted({str(event.get("kind", "unknown")) for event in txs}):
            selected = [event for event in txs if str(event.get("kind", "unknown")) == kind]
            good = [event for event in selected if event.get("ok") is True]
            transaction_reports[kind] = {"count": len(selected), "ok": len(good),
                "failed": len(selected) - len(good),
                "errors": dict(Counter(str(event.get("error")) for event in selected if event.get("ok") is not True)),
                "duration_us": distribution([event["end_us"] - event["start_us"] for event in selected
                                              if integer(event.get("start_us")) and integer(event.get("end_us"))
                                              and event["end_us"] >= event["start_us"]])}
        report = {"device_id": device, "boot_id": boot, "phase": phase,
            "configuration": {"period_ms": period, "gap_ms": gap, "mask": mask, "sample_unit": LABELS.get(mask)},
            "local": {"successful_samples": len(samples), "duplicate_sample_lines": duplicates,
                      "invalid_sample_lines": len(invalid), "invalid_samples_first_30": invalid[:30],
                      "first_seq": seqs[0] if seqs else None, "last_seq": seqs[-1] if seqs else None,
                      "missing_attempt_seqs_inside_range": sequence_gaps,
                      "sequence_regressions": sum(b["seq"] <= a["seq"] for a, b in zip(samples, samples[1:])),
                      "first_capture_us": times[0] if times else None, "last_capture_us": times[-1] if times else None,
                      "capture_window_us": duration,
                      "observed_valid_sample_rate_hz": (len(samples) - 1) * 1e6 / duration if duration else None,
                      "capture_interval_us": distribution(intervals),
                      "cycle_us": distribution([event["cycle_us"] for event in samples]),
                      "energy_age_us": distribution([event.get("energy_age_us") for event in samples]),
                      "voltage_age_us": distribution([event.get("voltage_age_us") for event in samples]),
                      "cycles_exceeding_requested_period": sum(event["cycle_us"] > period * 1000 for event in samples)
                      if integer(period) and period > 0 else None},
            "transactions": transaction_reports,
            "queue": queue_summary([event for event in phase_events if event["event"] == "METERLINK_STATUS"]),
            "broker_ack": {"matched_local_samples": 0, "batch_publish_us": [], "mixed_phase_batches": 0},
            "cloud": cloud_summary(samples, cloud_rows) if cloud_rows is not None else None}
        reports.append(report)
        by_group[key] = report
    acked, ack_durations, unmatched_batches = set(), [], 0
    ack_count = 0
    for event in annotated:
        if event.get("event") != "BATCH_ACKED":
            continue
        first, last, count = event.get("first_seq"), event.get("last_seq"), event.get("count")
        if not all(integer(value) for value in (first, last, count)) or last < first or count < 1:
            unmatched_batches += 1
            continue
        ack_count += count
        ack_durations.append(event.get("publish_us"))
        matches = [(sample_key, group) for sample_key, group in sample_lookup.items()
                   if sample_key[:2] == event["_identity"] and first <= sample_key[2] <= last]
        if len(matches) != count:
            unmatched_batches += 1
            continue  # A partial capture cannot identify exactly which count samples were ACKed.
        matched_groups = {group for _, group in matches}
        for group in matched_groups:
            by_group[group]["broker_ack"]["batch_publish_us"].append(event.get("publish_us"))
            by_group[group]["broker_ack"]["mixed_phase_batches"] += len(matched_groups) > 1
        for sample_key, group in matches:
            if sample_key not in acked:
                by_group[group]["broker_ack"]["matched_local_samples"] += 1
                acked.add(sample_key)
    for report in reports:
        report["broker_ack"]["batch_publish_us"] = distribution(report["broker_ack"]["batch_publish_us"])
    return {"phases": reports, "legacy_dlt645_transactions": legacy_transactions(events),
            "broker_ack": {"reported_sample_count_including_repeated_acks": ack_count,
                           "matched_unique_local_samples": len(acked), "unmatched_batches": unmatched_batches,
                           "publish_us": distribution(ack_durations)},
            "interpretation": [
                "Rates use ESP captured_us within one boot/phase, never host receipt timestamps or requested period.",
                "gap_ms is the minimum delay after each transaction, including between cycles. The firmware schedules next_start=max(start+period_ms,cycle_end+gap_ms); period 0 is unrestricted.",
                "Mask 3 is one successful complete energy+voltage pair, not two samples. seq advances on attempted cycles; local sequence gaps are not proof of network loss.",
                "Every selected field age must fit its own successful cycle. Unchanged numerical readings do not disprove fresh acquisition.",
                "Diagnostic tx timestamps follow uart_wait_tx_done; rx timestamps follow a chunk read with about 20ms polling uncertainty. Their delta is not TX-start to last physical wire bit.",
                "IR1200 8E1 wire floors exclude processing, turnaround, frame timeout and pacing. Legacy one-off transactions cannot establish maximum or sustainable rate.",
                "BATCH_ACKED proves broker confirmation only. Full-chain persistence requires optional cloud SQL rows matched by device_id,boot_id,seq.",
                "No stable-rate verdict is automatic: inspect sufficient observation duration, transaction checks/errors, sample freshness, queue/drop trend and cloud completeness after draining."]}


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("logs", nargs="+", type=Path)
    parser.add_argument("--cloud-samples", nargs="+", type=Path, help="Local JSON/JSONL export from cloud meter_samples")
    parser.add_argument("--output", type=Path)
    args = parser.parse_args(argv)
    events, input_summary = read_events(args.logs)
    cloud = read_cloud(args.cloud_samples) if args.cloud_samples is not None else None
    report = analyze(events, cloud)
    report["input"] = input_summary
    report["input"]["cloud_export_rows"] = len(cloud) if cloud is not None else None
    text = json.dumps(report, indent=2, ensure_ascii=False, allow_nan=False) + "\n"
    if args.output:
        args.output.write_text(text, encoding="utf-8")
    else:
        print(text, end="")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
