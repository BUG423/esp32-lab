#!/usr/bin/env python3
"""Check committed u32 values across bounded EN resets of the ESP-IDF baseline.

Uses the existing firmware commands; no flashing, erasing, or power interruption.
Raw UART bytes and every received report are retained, including failed boots.
"""
import argparse
from datetime import datetime, timezone
import json
import os
from pathlib import Path
import platform
import subprocess
import sys
import time

import serial

# The Windows embeddable Python bridge omits the script directory from sys.path.
sys.path.insert(0, str(Path(__file__).resolve().parent))
from verify_port import validate


def counter(report):
    value = report.get("selftest", {}).get("persistent_runs")
    if type(value) is not int or not 0 <= value <= 0xffffffff:
        raise ValueError("persistent_runs must be a u32 integer")
    return value


def validate_storage_report(report, expected_device):
    validate(report, expected_device)
    counter(report)
    recovery = report.get("nvs_recovery_count")
    if type(recovery) is not int or recovery < 0:
        raise ValueError("missing or invalid NVS recovery count")


def check_transition(previous, current, expected_device, *, reset):
    """Require the exact next committed value, with the expected boot identity."""
    validate_storage_report(previous, expected_device)
    validate_storage_report(current, expected_device)
    for field in ("app_version", "idf_version", "nvs_partition", "nvs_component",
                  "flash_program_path", "diagnostic_flash_program_override"):
        if field not in previous or current.get(field) != previous[field]:
            raise ValueError("firmware/storage configuration changed: " + field)
    if reset:
        if current.get("trigger") != "boot" or current["boot_id"] == previous["boot_id"]:
            raise ValueError("EN reset did not produce a new boot report")
        if current["seq"] != 1:
            raise ValueError("first boot report missing; reset interval is incomplete")
    elif (current.get("trigger") != "SELFTEST" or
          current["boot_id"] != previous["boot_id"] or current["seq"] <= previous["seq"]):
        raise ValueError("SELFTEST crossed an unexpected reset or used a stale report")
    expected = (counter(previous) + 1) & 0xffffffff
    if counter(current) != expected:
        raise ValueError(f"persisted counter mismatch: expected {expected}, got {counter(current)}")
    if current["selftest"].get("persisted_previous_run") is not (counter(previous) > 0):
        raise ValueError("previous committed counter was not reported as persisted")


class Capture:
    def __init__(self, port, raw, reports):
        self.port, self.raw, self.reports = port, raw, reports
        self.buffer = bytearray()
        self.native_write_failures = 0

    def wait_report(self, trigger, timeout, *, retry_info=False):
        deadline = time.monotonic() + timeout
        next_info = 0
        while time.monotonic() < deadline:
            # INFO has no storage side effects and may precede console startup.
            # Never retry SELFTEST: a lost response must not cause a second write.
            if retry_info and time.monotonic() >= next_info:
                self.command("INFO")
                next_info = time.monotonic() + 1
            data = self.port.read(4096)
            self.raw.write(data)
            self.raw.flush()
            self.buffer.extend(data)
            while b"\n" in self.buffer:
                line, _, rest = self.buffer.partition(b"\n")
                self.buffer[:] = rest
                if len(line) > 32768:
                    raise ValueError("serial line too long")
                text = line.decode("utf-8", errors="replace").strip()
                if "Bad write at" in text:
                    self.native_write_failures += 1
                if "ML_REPORT " not in text:
                    continue
                report = json.loads(text.split("ML_REPORT ", 1)[1])
                if not isinstance(report, dict):
                    raise ValueError("runtime report is not an object")
                self.reports.append(report)  # Retain failures before validation.
                if report.get("trigger") == trigger:
                    return report
            if len(self.buffer) > 32768:
                raise ValueError("serial line too long")
        raise TimeoutError("no " + trigger + " report before deadline")

    def command(self, text):
        payload = (text + "\n").encode("ascii")
        if self.port.write(payload) != len(payload):
            raise OSError("incomplete console command write")
        self.port.flush()


def run(port, raw, result, expected_device, cycles, timeout):
    capture = Capture(port, raw, result["reports"])
    try:
        previous = capture.wait_report("INFO", timeout, retry_info=True)
        validate_storage_report(previous, expected_device)
        result["initial_report"] = previous
        seen_boots = {previous["boot_id"]}
        capture.command("SELFTEST")
        armed = capture.wait_report("SELFTEST", timeout)
        check_transition(previous, armed, expected_device, reset=False)
        result["baseline_report"] = armed
        previous = armed
        for index in range(1, cycles + 1):
            cycle = {"cycle": index, "ok": False}
            result["cycles"].append(cycle)
            port.rts = True
            try:
                time.sleep(0.1)
            finally:
                port.rts = False
            boot = capture.wait_report("boot", timeout)
            cycle["boot_report"] = boot
            check_transition(previous, boot, expected_device, reset=True)
            if boot["boot_id"] in seen_boots:
                raise ValueError("reused boot identifier")
            seen_boots.add(boot["boot_id"])
            capture.command("SELFTEST")
            after = capture.wait_report("SELFTEST", timeout)
            cycle["selftest_report"] = after
            check_transition(boot, after, expected_device, reset=False)
            cycle["ok"] = True
            previous = after
            print(f"cycle {index}/{cycles}: boot={boot['boot_id']} "
                  f"counter={counter(after)} recovery_count={after['nvs_recovery_count']}",
                  file=sys.stderr, flush=True)
        result["ok"] = True
    finally:
        result["native_write_failures_observed"] = capture.native_write_failures


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", default="COM8")
    parser.add_argument("--expected-device", default="ml-2884858a55d8")
    parser.add_argument("--cycles", type=int, default=5)
    parser.add_argument("--timeout", type=float, default=30)
    parser.add_argument("--output", type=Path, required=True,
                        help="new JSON evidence file; raw UART saved beside it as .serial.log")
    args = parser.parse_args()
    if not 1 <= args.cycles <= 20:
        parser.error("cycles must be 1..20")
    if not 1 <= args.timeout <= 60:
        parser.error("timeout must be 1..60 seconds")
    if os.name != "nt" and "microsoft" in platform.release().lower() and args.port.upper().startswith("COM"):
        candidates = list(Path("/mnt/c/Users").glob("*/AppData/Local/MeterLinkBench/python312/python.exe"))
        if len(candidates) != 1:
            parser.error("Windows Python serial bridge unavailable")

        def windows(path):
            return subprocess.check_output(["wslpath", "-w", str(path.resolve())], text=True).strip()

        args.output.parent.mkdir(parents=True, exist_ok=True)
        command = [str(candidates[0]), "-X", "utf8", "-u", windows(Path(__file__)),
                   "--port", args.port, "--expected-device", args.expected_device,
                   "--cycles", str(args.cycles), "--timeout", str(args.timeout),
                   "--output", windows(args.output)]
        return subprocess.run(command, check=False).returncode

    raw_path = args.output.with_suffix(".serial.log")
    args.output.parent.mkdir(parents=True, exist_ok=True)
    if args.output.exists() or raw_path.exists():
        parser.error("evidence output already exists; choose a new output path")
    result = {
        "started_at": datetime.now(timezone.utc).isoformat(), "port": args.port,
        "expected_device": args.expected_device, "requested_cycles": args.cycles,
        "scope": "ESP-IDF u32 commit/reopen across EN resets",
        "official_phm_validation": False, "storage_reliability_accepted": False,
        "power_loss_tested": False, "raw_serial_log": raw_path.name,
        "ok": False, "reports": [], "cycles": [],
    }
    # Reserve both evidence paths before any device I/O; never overwrite old logs.
    with args.output.open("x", encoding="utf-8") as output, raw_path.open("xb") as raw:
        try:
            port = serial.Serial(port=None, baudrate=115200, timeout=0.1, write_timeout=2)
            port.dtr = False
            port.rts = False
            port.port = args.port
            with port:
                # Do not discard the startup bytes, even if opening resets CH340.
                run(port, raw, result, args.expected_device, args.cycles, args.timeout)
        except (OSError, ValueError, TimeoutError, serial.SerialException, KeyboardInterrupt) as error:
            result["error"] = type(error).__name__ + ": " + str(error)
        result["completed_at"] = datetime.now(timezone.utc).isoformat()
        result["completed_cycles"] = sum(cycle["ok"] for cycle in result["cycles"])
        result["recovery_observed"] = any(
            type(report.get("nvs_recovery_count")) is int and report["nvs_recovery_count"] > 0
            for report in result["reports"])
        result["result"] = ("failed" if not result["ok"] else "passed_with_recovery"
                            if result["recovery_observed"] or result.get("native_write_failures_observed")
                            else "passed")
        json.dump(result, output, ensure_ascii=False, indent=2)
        output.write("\n")
    summary = {key: value for key, value in result.items()
               if key not in ("reports", "cycles", "initial_report", "baseline_report")}
    print(json.dumps(summary, ensure_ascii=False), flush=True)
    return 0 if result["ok"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
