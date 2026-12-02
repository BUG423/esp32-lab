#!/usr/bin/env python3
"""Inspect and flash an ESP32-S3, optionally back up, then monitor its serial log."""
from __future__ import annotations

import argparse
from datetime import datetime, timezone
import json
import os
from pathlib import Path
import platform
import signal
import subprocess
import sys
import time

import serial
from serial.tools import list_ports


def run_esptool(port: str, *arguments: str, baud: int = 460800) -> None:
    subprocess.run([sys.executable, "-m", "esptool", "--chip", "esp32s3", "--port", port,
                    "--baud", str(baud), *arguments], check=True)


def windows_path(path: Path) -> str:
    return subprocess.check_output(["wslpath", "-w", str(path.resolve())], text=True).strip()


def windows_bridge(args: argparse.Namespace, linux_ports: list) -> int | None:
    """Use the host COM port directly when WSL has no forwarded USB device."""
    if os.name == "nt" or "microsoft" not in platform.release().lower():
        return None
    if linux_ports or (args.port and not args.port.upper().startswith("COM")):
        return None
    override = os.environ.get("METERLINK_WINDOWS_PYTHON")
    candidates = [Path(override)] if override else list(Path("/mnt/c/Users").glob(
        "*/AppData/Local/MeterLinkBench/python312/python.exe"))
    if len(candidates) != 1 or not candidates[0].is_file():
        return None
    command = [str(candidates[0]), "-X", "utf8", "-u", windows_path(Path(__file__)), args.action,
               "--build", windows_path(args.build), "--backup-dir", windows_path(args.backup_dir),
               "--baud", str(args.baud), "--flash-baud", str(args.flash_baud),
               "--duration", str(args.duration)]
    if args.port:
        command.extend(["--port", args.port])
    if args.log:
        command.extend(["--log", windows_path(args.log)])
    if args.reset:
        command.append("--reset")
    if args.reconnect:
        command.append("--reconnect")
    if args.backup:
        command.append("--backup")
    for serial_command in args.command:
        command.extend(["--command", serial_command])
    print("WSL has no USB serial device; using isolated Windows Python to access host COM ports.", flush=True)
    return subprocess.run(command, check=False).returncode


def monitor_reconnecting(args: argparse.Namespace, port: str) -> None:
    """Retry serial handles only; never repeat startup reset/console commands."""
    log = None
    connection = None
    previous_sigterm = None
    initial_actions_pending = True
    gap_started = None
    deadline = time.monotonic() + args.duration if args.duration else None
    attempt = 0
    retry_interval = 1.0

    def event(message: str) -> None:
        stamp = datetime.now(timezone.utc).isoformat(timespec="milliseconds")
        line = f"[HOST_MONITOR {stamp}] {message}"
        print(line, file=sys.stderr, flush=True)
        if log:
            # A preceding partial UART line must not swallow a host gap marker.
            log.write("\n" + line + "\n")
            log.flush()

    def close_connection() -> None:
        nonlocal connection
        if connection is not None:
            retired = connection
            connection = None
            try:
                retired.close()
            except (serial.SerialException, OSError) as error:
                event(f"CLOSE_ERROR {error!r}")

    def request_stop(signum, frame) -> None:
        raise KeyboardInterrupt

    def running() -> bool:
        return deadline is None or time.monotonic() < deadline

    try:
        if args.log:
            args.log.parent.mkdir(parents=True, exist_ok=True)
            log = args.log.open("a", encoding="utf-8")
        previous_sigterm = signal.signal(signal.SIGTERM, request_stop)
        event(f"START port={port} baud={args.baud} reconnect=enabled "
              f"reset_first_open={args.reset} commands_first_open={len(args.command)}")
        while running():
            attempt += 1
            failure = None
            try:
                # Set inactive levels before open, just as in the default monitor.
                # USB/OS driver behavior can still cause an electrical transition.
                connection = serial.Serial(port=None, baudrate=args.baud, timeout=0.5)
                connection.dtr = False
                connection.rts = False
                connection.port = port
                connection.open()
            except (serial.SerialException, OSError) as error:
                failure = error
            if failure is None:
                if gap_started is None:
                    event(f"OPENED attempt={attempt}")
                else:
                    event(f"RECONNECTED attempt={attempt} "
                          f"host_observation_gap_seconds={time.monotonic() - gap_started:.3f}; "
                          "MCU continuity unknown; reset/commands will not be repeated")
                    gap_started = None
                if initial_actions_pending:
                    # Consume before any I/O: a partially sent command must not be
                    # resent after an uncertain write or a later reconnect.
                    initial_actions_pending = False
                    try:
                        if args.reset:
                            connection.rts = True
                            time.sleep(0.1)
                            connection.rts = False
                            if args.command:
                                time.sleep(2)
                    except (serial.SerialException, OSError) as error:
                        failure = error
                    if failure is None:
                        for serial_command in args.command:
                            try:
                                connection.write((serial_command + "\n").encode("utf-8"))
                                connection.flush()
                            except (serial.SerialException, OSError) as error:
                                failure = error
                                break
                            print(f"SERIAL COMMAND: {serial_command}", flush=True)
                while failure is None and running():
                    try:
                        data = connection.read(4096)
                    except (serial.SerialException, OSError) as error:
                        failure = error
                        break
                    if data:
                        text = data.decode("utf-8", errors="replace")
                        # Output errors are fatal, not mistaken for a serial loss.
                        sys.stdout.write(text)
                        sys.stdout.flush()
                        if log:
                            log.write(text)
                            log.flush()
            close_connection()
            if failure is not None:
                if gap_started is None:
                    gap_started = time.monotonic()
                    event(f"OBSERVATION_GAP_BEGIN attempt={attempt} error={failure!r}")
                else:
                    event(f"RETRY_FAILED attempt={attempt} error={failure!r} "
                          f"host_observation_gap_seconds={time.monotonic() - gap_started:.3f}")
                if running():
                    delay = retry_interval if deadline is None else min(
                        retry_interval, max(0, deadline - time.monotonic()))
                    event(f"RETRY_IN seconds={delay:.3f}; no reset or command replay")
                    time.sleep(delay)
    finally:
        try:
            close_connection()
            if log is not None or previous_sigterm is not None:
                suffix = (f" host_observation_gap_seconds={time.monotonic() - gap_started:.3f}"
                          if gap_started is not None else "")
                event(f"STOP attempts={attempt}{suffix}")
        finally:
            if previous_sigterm is not None:
                signal.signal(signal.SIGTERM, previous_sigterm)
            if log:
                log.close()


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=["list", "info", "flash", "monitor"])
    parser.add_argument("--port", help="Linux /dev/ttyACM0 or /dev/ttyUSB0, Windows COMx")
    parser.add_argument("--build", type=Path, default=Path(__file__).resolve().parents[1] / "bench" / "build")
    parser.add_argument("--backup-dir", type=Path, default=Path(__file__).resolve().parents[1] / "bench" / "backups")
    parser.add_argument("--backup", action="store_true", help="opt in to a full flash backup before writing")
    parser.add_argument("--baud", type=int, default=115200, help="monitor baud rate")
    parser.add_argument("--flash-baud", type=int, default=115200, help="esptool data transfer baud rate")
    parser.add_argument("--duration", type=float, default=0, help="monitor seconds; 0 means until Ctrl-C")
    parser.add_argument("--log", type=Path, help="append serial output to this UTF-8 file")
    parser.add_argument("--reset", action="store_true", help="pulse RTS/EN before monitoring")
    parser.add_argument("--reconnect", action="store_true",
                        help="monitor: retry serial failures without repeating initial reset/commands")
    parser.add_argument("--command", action="append", default=[],
                        help="send one console line after opening monitor; repeatable")
    args = parser.parse_args()
    if args.duration < 0:
        parser.error("duration must be nonnegative")
    if args.command and args.action != "monitor":
        parser.error("--command requires monitor")
    if args.reconnect and args.action != "monitor":
        parser.error("--reconnect requires monitor")
    if any(not line or '\r' in line or '\n' in line for line in args.command):
        parser.error("each --command must be one nonempty console line")
    # Built-in ttyS* entries in a VM do not imply a forwarded USB development board.
    ports = [port for port in list_ports.comports() if port.vid is not None or
             port.device.startswith(("/dev/ttyUSB", "/dev/ttyACM", "/dev/cu.usb"))]
    bridge_result = windows_bridge(args, ports)
    if bridge_result is not None:
        return bridge_result
    if args.action == "list":
        for port in ports:
            print(f"{port.device}\t{port.description}\t{port.hwid}")
        if not ports:
            print("No USB serial devices visible. Connect/forward USB to this environment.")
        return 0
    port = args.port
    if not port:
        if len(ports) != 1:
            parser.error("use --port; expected exactly one visible serial device")
        port = ports[0].device
    try:
        if args.action == "info":
            run_esptool(port, "chip_id", baud=args.flash_baud)
            run_esptool(port, "flash_id", baud=args.flash_baud)
        elif args.action == "flash":
            build = args.build.resolve()
            manifest = build / "flasher_args.json"
            if not manifest.is_file():
                parser.error(f"build artifacts missing: {manifest}; build meterlink/bench first")
            config = json.loads(manifest.read_text())
            if config.get("extra_esptool_args", {}).get("chip") != "esp32s3":
                parser.error("build manifest must target esp32s3")
            settings = config.get("flash_settings", {})
            if any(not isinstance(settings.get(key), str) or not settings[key]
                   for key in ("flash_mode", "flash_freq", "flash_size")):
                parser.error("build manifest is missing Flash mode/frequency/size")
            files = config["flash_files"]
            for filename in files.values():
                if not (build / filename).is_file():
                    parser.error(f"missing binary: {build / filename}")
            run_esptool(port, "chip_id", baud=args.flash_baud)  # Reject the wrong silicon.
            run_esptool(port, "flash_id", baud=args.flash_baud)
            if args.backup:
                args.backup_dir.mkdir(parents=True, exist_ok=True)
                backup = (args.backup_dir / f"before-bench-{datetime.now():%Y%m%d-%H%M%S-%f}.bin").resolve()
                print(f"Backing up full flash to {backup}", flush=True)
                run_esptool(port, "read_flash", "0", "ALL", str(backup), baud=args.flash_baud)
                if not backup.is_file() or backup.stat().st_size == 0:
                    raise RuntimeError("backup is empty; refusing to flash")
            # Preserve the built image's settings, including diagnostic builds
            # at 20 MHz. Hardcoding 40 MHz here would invalidate that A/B test.
            write_args = ["write_flash", "--flash_mode", settings["flash_mode"],
                          "--flash_freq", settings["flash_freq"],
                          "--flash_size", settings["flash_size"]]
            for offset, filename in sorted(files.items(), key=lambda item: int(item[0], 0)):
                write_args.extend([offset, str(build / filename)])
            run_esptool(port, *write_args, baud=args.flash_baud)
            print("Flash write/verification completed. Reconnect USB if the port renumbered.")
        elif args.reconnect:
            monitor_reconnecting(args, port)
        else:
            # Avoid deliberately pulsing DTR/RTS when opening a download bridge.
            connection = serial.Serial(port=None, baudrate=args.baud, timeout=0.5)
            connection.dtr = False
            connection.rts = False
            connection.port = port
            with connection:
                print("Monitoring; Ctrl-C to stop. Press board RESET/EN to capture boot.", file=sys.stderr)
                log = None
                try:
                    if args.log:
                        args.log.parent.mkdir(parents=True, exist_ok=True)
                        log = args.log.open("a", encoding="utf-8")
                    if args.reset:
                        connection.rts = True
                        time.sleep(0.1)
                        connection.rts = False
                        if args.command:
                            time.sleep(2)
                    for serial_command in args.command:
                        connection.write((serial_command + "\n").encode("utf-8"))
                        connection.flush()
                        print(f"SERIAL COMMAND: {serial_command}", flush=True)
                    deadline = time.monotonic() + args.duration if args.duration else None
                    while deadline is None or time.monotonic() < deadline:
                        data = connection.read(4096)
                        if data:
                            text = data.decode("utf-8", errors="replace")
                            sys.stdout.write(text)
                            sys.stdout.flush()
                            if log:
                                log.write(text)
                                log.flush()
                finally:
                    if log:
                        log.close()
    except KeyboardInterrupt:
        return 0
    except (OSError, RuntimeError, subprocess.CalledProcessError, serial.SerialException) as error:
        print(f"ERROR: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
