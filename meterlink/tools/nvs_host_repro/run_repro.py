#!/usr/bin/env python3
"""Exercise the real IDF NVS Linux backend across fresh host processes.

Build this directory with an unchanged ESP-IDF checkout and IDF_TARGET=linux.
Requires the SDK's normal Linux-host dependencies: libbsd-dev, Ruby, and Catch2.
No physical serial port, ESP32, or original flash image is modified.
"""

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import tempfile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, required=True)
    parser.add_argument("--boots", type=int, default=100)
    parser.add_argument("--initial-partition", type=Path)
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    if args.boots < 1:
        parser.error("--boots must be positive")
    binary = args.binary.resolve(strict=True)
    result = {
        "binary_sha256": hashlib.sha256(binary.read_bytes()).hexdigest(),
        "physical_device_test": False,
        "backend": "ESP-IDF Linux real NVS plus official partition mmap emulator",
        "rounds_per_boot": 21,
        "requested_process_boots": args.boots,
        "process_boots_passed": 0,
        "passed": False,
        "limitations": [
            "Linux host success does not establish ESP32-S3 flash driver correctness",
            "No physical power-cut or interrupted-write simulation",
        ],
    }
    if args.initial_partition:
        initial = args.initial_partition.read_bytes()
        if len(initial) != 6 * 4096:
            parser.error("--initial-partition must be a 24 KiB NVS partition dump")
        result["initial_partition_sha256"] = hashlib.sha256(initial).hexdigest()
    else:
        initial = b""

    with tempfile.TemporaryDirectory(prefix="meterlink-nvs-repro-") as folder:
        flash = Path(folder) / "flash.bin"
        # The mapped file is large enough for the official emulator's table offset.
        flash.write_bytes(initial + b"\xff" * (16 * 1024 * 1024 - len(initial)))
        env = dict(os.environ, NVS_REPRO_FLASH_FILE=str(flash),
                   GCOV_PREFIX=str(Path(folder) / "gcov"), GCOV_PREFIX_STRIP="0")
        expected = None if initial else 0
        for boot in range(args.boots):
            process = subprocess.run(
                [str(binary), "[runs-process]", "--reporter", "compact"],
                env=env, text=True, capture_output=True, check=False, timeout=30,
            )
            match = re.search(
                r"PROCESS_RESULT previous=(\d+) increments=(\d+) PASS", process.stdout
            )
            if process.returncode or not match:
                result.update(failed_at_boot=boot + 1, error_output=process.stdout + process.stderr)
                break
            previous, current = map(int, match.groups())
            if current != previous + 21 or (expected is not None and previous != expected):
                result.update(failed_at_boot=boot + 1, expected_previous=expected,
                              actual_previous=previous, actual_current=current)
                break
            if boot == 0:
                result["first_previous_counter"] = previous
            expected = current
            result["process_boots_passed"] += 1
        else:
            result.update(passed=True, final_counter=expected,
                          process_updates_passed=21 * args.boots)

    text = json.dumps(result, ensure_ascii=False, indent=2) + "\n"
    if args.output:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(text)
    print(text, end="")
    return 0 if result["passed"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
