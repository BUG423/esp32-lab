#!/usr/bin/env python3
"""Collect case-body preflight evidence; never interpret it as official XTS."""
import argparse
from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path
import platform
import re
import subprocess
import time

import serial

SNAPSHOT = Path(__file__).resolve().parents[2] / "vendor/sources-20261111/openharmony4-api"
LOCAL_NAMES = {
    "uart_invalid_init", "uart_invalid_read", "uart_invalid_write", "uart_invalid_flow",
    "uart_invalid_deinit", "gpio_invalid_init", "gpio_invalid_direction",
    "gpio_invalid_read_direction", "gpio_invalid_deinit", "project_console_protected",
    "project_usb_pins_protected", "project_memory_pins_protected",
}


def upstream_names():
    manifest = json.loads((SNAPSHOT / "manifest.json").read_text())
    names = set()
    for item in manifest["files"]:
        if not item["local_path"].startswith("acts/"):
            continue
        data = (SNAPSHOT / item["local_path"]).read_bytes()
        if hashlib.sha256(data).hexdigest() != item["sha256"]:
            raise ValueError("upstream source checksum differs: " + item["local_path"])
        names.update(re.findall(r"LITE_TEST_CASE\(\s*\w+\s*,\s*(\w+)", data.decode()))
    if len(names) != 16:
        raise ValueError("unexpected upstream case inventory")
    return names


def validate_evidence(summary, cases, expected_mac, boot_id, expected_names):
    if summary.get("schema") != "meterlink.oh.api-preflight.v1" or summary.get("mac") != expected_mac:
        raise ValueError("wrong report or wrong board")
    if summary.get("boot_id") != boot_id or not boot_id:
        raise ValueError("summary is not tied to the captured boot")
    for flag in ("official_xts_run", "official_phm_backend", "native_openharmony_runtime"):
        if summary.get(flag) is not False:
            raise ValueError("misleading runtime or certification claim")
    if summary.get("backend") != "esp_idf" or summary.get("framework") != "project_case_body_bridge":
        raise ValueError("unexpected execution backend")
    if summary.get("upstream_release") != "OpenHarmony-v4.0-Release":
        raise ValueError("unexpected upstream release")
    if summary.get("upstream_acts_commit") != "c77464766736dd01da3db368e503983c03032073":
        raise ValueError("unexpected upstream revision")
    expected_counts = {"upstream_case_count": 16, "upstream_functional_assertions": 0,
                       "upstream_execution_failures": 0, "local_contract_count": 12,
                       "local_contract_failures": 0}
    if any(type(summary.get(key)) is not int or summary[key] != value for key, value in expected_counts.items()):
        raise ValueError("incomplete or failed execution counts")
    if summary.get("completed") is not True:
        raise ValueError("run incomplete")
    if summary.get("flash_bytes") != 16777216 or summary.get("psram_bytes") != 8388608:
        raise ValueError("N16R8 size mismatch")
    upstream = [case for case in cases if case.get("kind") == "upstream_compile_overlay"]
    local = [case for case in cases if case.get("kind") == "project_return_contract"]
    if len(upstream) != 16 or {case.get("name") for case in upstream} != expected_names:
        raise ValueError("upstream case evidence missing or duplicated")
    if len(local) != 12 or {case.get("name") for case in local} != LOCAL_NAMES:
        raise ValueError("local contract evidence missing or duplicated")
    if any(case.get("completed") is not True or case.get("functional_assertions") != 0 for case in upstream):
        raise ValueError("upstream overlay incomplete or scope changed")
    if any(case.get("completed") is not True or case.get("passed") is not True for case in local):
        raise ValueError("a local contract failed")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", required=True)
    parser.add_argument("--mac", required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    if os.name != "nt" and "microsoft" in platform.release().lower() and args.port.upper().startswith("COM"):
        candidates = list(Path("/mnt/c/Users").glob("*/AppData/Local/MeterLinkBench/python312/python.exe"))
        if len(candidates) != 1:
            parser.error("Windows Python serial bridge unavailable")

        def windows(path):
            return subprocess.check_output(["wslpath", "-w", str(path.resolve())], text=True).strip()

        args.output.parent.mkdir(parents=True, exist_ok=True)
        return subprocess.run([str(candidates[0]), "-X", "utf8", "-u", windows(Path(__file__)),
                               "--port", args.port, "--mac", args.mac,
                               "--output", windows(args.output)], check=False).returncode
    names = upstream_names()
    raw_path = args.output.with_suffix(".serial.log")
    args.output.parent.mkdir(parents=True, exist_ok=True)
    if args.output.exists() or raw_path.exists():
        parser.error("evidence path exists")
    result = {"started_at": datetime.now(timezone.utc).isoformat(), "ok": False,
              "expected_mac": args.mac.lower(), "port": args.port, "cases": [],
              "official_certification_result": False}
    with args.output.open("x", encoding="utf-8") as output, raw_path.open("xb") as raw:
        try:
            port = serial.Serial(port=None, baudrate=115200, timeout=0.1, write_timeout=2)
            port.dtr = False
            port.rts = False
            port.port = args.port
            with port:
                port.rts = True
                try:
                    time.sleep(0.1)
                finally:
                    port.rts = False
                buffer = bytearray()
                boot_id = None
                deadline = time.monotonic() + 30
                while time.monotonic() < deadline and "summary" not in result:
                    data = port.read(4096)
                    raw.write(data)
                    raw.flush()
                    buffer.extend(data)
                    while b"\n" in buffer:
                        line, _, rest = buffer.partition(b"\n")
                        buffer[:] = rest
                        text = line.decode("utf-8", errors="replace").strip()
                        if "OH_API_BOOT " in text:
                            match = re.search(r"OH_API_BOOT mac=(\S+) boot_id=(\S+)", text)
                            if not match or match[1] != args.mac.lower():
                                raise ValueError("wrong boot identity")
                            if boot_id is not None:
                                raise ValueError("unexpected second boot before complete evidence")
                            boot_id = match[2]
                        elif "OH_API_CASE " in text:
                            if not boot_id:
                                raise ValueError("case without boot identity")
                            result["cases"].append(json.loads(text.split("OH_API_CASE ", 1)[1]))
                        elif "OH_API_SUMMARY " in text:
                            result["summary"] = json.loads(text.split("OH_API_SUMMARY ", 1)[1])
                    if len(buffer) > 32768:
                        raise ValueError("serial line too long")
                if "summary" not in result:
                    raise TimeoutError("no complete preflight summary")
                validate_evidence(result["summary"], result["cases"], args.mac.lower(), boot_id, names)
                result["ok"] = True
        except (OSError, ValueError, TimeoutError, serial.SerialException, KeyboardInterrupt) as error:
            result["error"] = type(error).__name__ + ": " + str(error)
        result["completed_at"] = datetime.now(timezone.utc).isoformat()
        json.dump(result, output, ensure_ascii=False, indent=2)
        output.write("\n")
    print(json.dumps({key: result.get(key) for key in ("ok", "error", "summary")}), flush=True)
    return 0 if result["ok"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
