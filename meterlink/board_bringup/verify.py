#!/usr/bin/env python3
"""Exercise a bring-up image on a board with an explicitly selected MAC.

Saves raw UART and JSON evidence. No GPIO outputs or external peripherals are
driven. NVSTEST writes the firmware's dedicated bringup_nvs partition.
"""
import argparse
from datetime import datetime, timezone
import json
import os
from pathlib import Path
import platform
import re
import secrets
import subprocess
import time

import serial


def validate(report, expected_mac):
    if not isinstance(report, dict) or report.get("schema") != "meterlink.bringup.v1":
        raise ValueError("unexpected firmware report")
    if report.get("mac") != expected_mac:
        raise ValueError("wrong board MAC; stopping before storage writes or restart")
    if not isinstance(report.get("boot_id"), str) or not report["boot_id"]:
        raise ValueError("missing boot identifier")
    if type(report.get("seq")) is not int or report["seq"] < 1:
        raise ValueError("invalid sequence")
    if report.get("flash_size_read_ok") is not True:
        raise ValueError("flash size query failed")
    if type(report.get("flash_bytes")) is not int or report["flash_bytes"] < 4 * 1024 * 1024:
        raise ValueError("firmware requires at least 4 MiB flash")
    if report.get("ok") is not True:
        raise ValueError("device rejected command: " + str(report.get("error", "self-test failed")))
    return report


def check_storage(report, previous_value=None):
    before, after = report.get("previous"), report.get("actual")
    if any(type(value) is not int or not 0 <= value <= 0xffffffff for value in (before, after)):
        raise ValueError("invalid NVS counter types")
    if previous_value is not None and before != previous_value:
        raise ValueError("previous committed NVS value was lost")
    if after != ((before + 1) & 0xffffffff) or report.get("error") != "ESP_OK":
        raise ValueError("NVS commit/reopen comparison failed")
    return after


class Session:
    def __init__(self, port_name, raw, reports, mac, timeout):
        self.name, self.raw, self.reports, self.mac = port_name, raw, reports, mac
        self.timeout = timeout
        self.port = None
        self.buffer = bytearray()
        self.native_write_failures = 0

    def close(self):
        if self.port is not None:
            self.port.close()
            self.port = None

    def open(self):
        port = serial.Serial(port=None, baudrate=115200, timeout=0.1, write_timeout=2)
        port.dtr = False
        port.rts = False
        port.port = self.name
        port.open()
        self.port = port

    def request(self, command, *, reconnect=False):
        expected = command.split(" ", 1)[0]
        deadline = time.monotonic() + self.timeout
        sent = False
        while time.monotonic() < deadline:
            try:
                if self.port is None:
                    self.open()
                if not sent:
                    payload = (command + "\n").encode("ascii")
                    # Only INFO is replayed across an uncertain reconnect.
                    sent = True
                    if self.port.write(payload) != len(payload):
                        raise OSError("partial console write")
                    self.port.flush()
                data = self.port.read(4096)
            except (OSError, serial.SerialException):
                self.close()
                if not reconnect or expected != "INFO":
                    raise
                self.buffer.clear()
                sent = False
                time.sleep(0.2)
                continue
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
                if "BOARD_REPORT " not in text:
                    continue
                report = json.loads(text.split("BOARD_REPORT ", 1)[1])
                self.reports.append(report)
                if isinstance(report, dict) and report.get("command") == expected:
                    if expected == "PING" and report.get("token") != command.split(" ", 1)[1]:
                        continue
                    return validate(report, self.mac)
            if len(self.buffer) > 32768:
                raise ValueError("serial line too long")
            # Reissue read-only INFO if it arrived before console startup.
            if expected == "INFO" and not data:
                sent = False
        raise TimeoutError("no response to " + expected)


def exercise(session, result, pings, storage_rounds):
    info = session.request("INFO", reconnect=True)
    result["initial_info"] = info
    initial_boot = info["boot_id"]
    last_seq = info["seq"]

    def same_boot(report):
        nonlocal last_seq
        if report["boot_id"] != initial_boot or report["seq"] <= last_seq:
            raise ValueError("unexpected restart or stale report during command checks")
        last_seq = report["seq"]

    for _ in range(pings):
        same_boot(session.request("PING " + secrets.token_hex(12)))
    result["verified_pings"] = pings
    test = session.request("SELFTEST")
    same_boot(test)
    if test.get("internal_ram_ok") is not True or test.get("timer_ok") is not True:
        raise ValueError("RAM/timer self-test failed")
    if test.get("psram_enabled") is True and test.get("psram_test_ok") is not True:
        raise ValueError("enabled PSRAM self-test failed")
    result["selftest"] = test
    result["storage_reports"] = []
    value = None
    for _ in range(storage_rounds):
        stored = session.request("NVSTEST")
        result["storage_reports"].append(stored)
        same_boot(stored)
        value = check_storage(stored, value)
    restart = session.request("RESTART")
    same_boot(restart)
    result["restart_ack"] = restart
    time.sleep(0.5)
    new_info = session.request("INFO", reconnect=True)
    result["post_restart_info"] = new_info
    if new_info["boot_id"] == initial_boot:
        raise ValueError("restart command did not produce a new boot identifier")
    after = session.request("NVSTEST")
    result["post_restart_storage"] = after
    if after["boot_id"] != new_info["boot_id"] or after["seq"] <= new_info["seq"]:
        raise ValueError("unexpected reset after restart handshake")
    check_storage(after, value)
    result["ok"] = True


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", required=True)
    parser.add_argument("--mac", required=True, help="MAC identified from this board's ROM")
    parser.add_argument("--pings", type=int, default=20)
    parser.add_argument("--storage-rounds", type=int, default=8)
    parser.add_argument("--timeout", type=float, default=20)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    args.mac = args.mac.lower()
    if not re.fullmatch(r"(?:[0-9a-f]{2}:){5}[0-9a-f]{2}", args.mac):
        parser.error("mac must be six colon-separated hex bytes")
    if not 1 <= args.pings <= 100 or not 1 <= args.storage_rounds <= 128 or not 1 <= args.timeout <= 60:
        parser.error("pings 1..100, storage-rounds 1..128, timeout 1..60")
    if os.name != "nt" and "microsoft" in platform.release().lower() and args.port.upper().startswith("COM"):
        candidates = list(Path("/mnt/c/Users").glob("*/AppData/Local/MeterLinkBench/python312/python.exe"))
        if len(candidates) != 1:
            parser.error("Windows Python bridge unavailable")

        def windows(path):
            return subprocess.check_output(["wslpath", "-w", str(path.resolve())], text=True).strip()

        args.output.parent.mkdir(parents=True, exist_ok=True)
        return subprocess.run([str(candidates[0]), "-X", "utf8", "-u", windows(Path(__file__)),
                               "--port", args.port, "--mac", args.mac, "--pings", str(args.pings),
                               "--storage-rounds", str(args.storage_rounds), "--timeout", str(args.timeout),
                               "--output", windows(args.output)], check=False).returncode
    raw_path = args.output.with_suffix(".serial.log")
    args.output.parent.mkdir(parents=True, exist_ok=True)
    if args.output.exists() or raw_path.exists():
        parser.error("output exists; select a new evidence path")
    result = {"started_at": datetime.now(timezone.utc).isoformat(), "port": args.port,
              "expected_mac": args.mac, "ok": False, "reports": [], "external_io_verified": False,
              "raw_serial_log": raw_path.name}
    with args.output.open("x", encoding="utf-8") as output, raw_path.open("xb") as raw:
        session = Session(args.port, raw, result["reports"], args.mac, args.timeout)
        try:
            exercise(session, result, args.pings, args.storage_rounds)
        except (OSError, ValueError, TimeoutError, serial.SerialException, KeyboardInterrupt) as error:
            result["error"] = type(error).__name__ + ": " + str(error)
        finally:
            session.close()
        result["native_write_failures_observed"] = session.native_write_failures
        result["completed_at"] = datetime.now(timezone.utc).isoformat()
        json.dump(result, output, ensure_ascii=False, indent=2)
        output.write("\n")
    print(json.dumps({key: result[key] for key in ("ok", "expected_mac", "native_write_failures_observed")}
                     | {"error": result.get("error")}), flush=True)
    return 0 if result["ok"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
