#!/usr/bin/env python3
"""Run the authorized bench monitors on Windows with local scripts and logs.

No firmware/reset/configuration writes. Only the board monitor opens COM; the
other two processes subscribe to MQTT or summarize files. A new directory marks
each observation window so missing host evidence is never called continuous.
"""
from __future__ import annotations

import argparse
import ctypes
from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys


def process_in_job(process):
    in_job = ctypes.c_int()
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel.IsProcessInJob.argtypes = [ctypes.c_void_p, ctypes.c_void_p,
                                      ctypes.POINTER(ctypes.c_int)]
    kernel.IsProcessInJob.restype = ctypes.c_int
    if not kernel.IsProcessInJob(int(process._handle), None, ctypes.byref(in_job)):
        raise ctypes.WinError(ctypes.get_last_error())
    return bool(in_job.value)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", required=True)
    parser.add_argument("--expected-device", required=True)
    parser.add_argument("--run-dir", required=True, type=Path)
    args = parser.parse_args()
    if os.name != "nt":
        parser.error("run this launcher with Windows Python")
    if not args.port.upper().startswith("COM") or not args.port[3:].isdigit():
        parser.error("a Windows COM port is required")
    run = args.run_dir.resolve()
    if not run.is_absolute() or str(run).startswith("\\\\"):
        parser.error("run-dir must be on a local Windows drive, not WSL/UNC")
    # Never overwrite/relaunch an existing run, which could duplicate COM owners.
    run.mkdir(parents=True, exist_ok=False)
    local_tools = run / "tools"
    local_tools.mkdir()
    sources = {}
    for name in ("board_tool.py", "usb485_mqtt_receive.py", "usb485_log_summary.py"):
        source = Path(__file__).resolve().parent / name
        target = local_tools / name
        shutil.copyfile(source, target)
        digest = hashlib.sha256(source.read_bytes()).hexdigest()
        if hashlib.sha256(target.read_bytes()).hexdigest() != digest:
            raise RuntimeError("local tool copy failed verification: " + name)
        sources[name] = {"source": str(source), "local": str(target), "sha256": digest}

    serial_log = run / "serial.log"
    mqtt_log = run / "mqtt.jsonl"
    commands = {
        "subscriber": [str(local_tools / "usb485_mqtt_receive.py"),
            "--expected-device", args.expected_device, "--output", str(mqtt_log)],
        "serial": [str(local_tools / "board_tool.py"), "monitor", "--port", args.port,
            "--reconnect", "--log", str(serial_log),
            "--command", "MODEM ATI", "--command", "MODEM AT+CEREG?"],
        "health": [str(local_tools / "usb485_log_summary.py"),
            "--serial-log", str(serial_log), "--mqtt-log", str(mqtt_log),
            "--device-id", args.expected_device, "--output", str(run / "summary.json"),
            "--watch-interval", "30"],
    }
    serial_log.touch()
    mqtt_log.touch()
    state = {"created_at": datetime.now(timezone.utc).isoformat(),
             "port": args.port, "expected_device": args.expected_device,
             "run_dir": str(run), "source_tools": sources, "processes": {},
             "resets_requested": 0, "firmware_writes_requested": 0}
    state_path = run / "processes.json"
    processes = []
    try:
        for role, arguments in commands.items():
            with (run / (role + ".stdout")).open("ab", buffering=0) as output:
                # Request Windows breakaway; record actual job membership.
                # A successful spawn does not prove survival across host,
                # WSL, session or externally managed job shutdowns.
                process = subprocess.Popen([sys.executable, "-X", "utf8", "-u", *arguments],
                    cwd=run, stdin=subprocess.DEVNULL, stdout=output,
                    stderr=subprocess.STDOUT, close_fds=True,
                    creationflags=(subprocess.DETACHED_PROCESS |
                                   subprocess.CREATE_NEW_PROCESS_GROUP |
                                   subprocess.CREATE_BREAKAWAY_FROM_JOB))
            processes.append(process)
            state["processes"][role] = {"pid": process.pid,
                "in_windows_job": process_in_job(process),
                "arguments": arguments, "stdout": str(run / (role + ".stdout"))}
            state_path.write_text(json.dumps(state, ensure_ascii=False, indent=2) + "\n",
                                  encoding="utf-8")
    except BaseException:
        for process in reversed(processes):
            if process.poll() is None:
                process.terminate()
                process.wait(timeout=10)
        state["launch_failed"] = True
        state_path.write_text(json.dumps(state, ensure_ascii=False, indent=2) + "\n",
                              encoding="utf-8")
        raise
    print(json.dumps(state, ensure_ascii=False, indent=2), flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
