#!/usr/bin/env python3
"""Listen to the sensor's A/B bus through a second USB-RS485 adapter.

Never writes serial data. The ESP32 remains the only polling master.
Decodes the known slave-1/function-03/two-register bench transaction.
The selected port must be the second adapter, not the ESP32 console.
"""
import argparse
from datetime import datetime, timezone
import json
import os
from pathlib import Path
import platform
import subprocess
import time

import serial
from rs485_sensor_probe import find_response

REQUEST = bytes.fromhex('01 03 00 00 00 02 C4 0B')


def capture(port, duration, clock=time.monotonic):
    """Read a bounded observation window without changing or transmitting data."""
    deadline = clock() + duration
    data = bytearray()
    while clock() < deadline:
        chunk = port.read(256)
        if len(data) + len(chunk) > 65536:
            raise RuntimeError('capture exceeds 64 KiB; stop and inspect bus traffic')
        data.extend(chunk)
    return bytes(data)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--port', required=True, help='USB-RS485 adapter; NOT the ESP32 console')
    parser.add_argument('--baud', type=int, default=9600)
    parser.add_argument('--duration', type=float, default=30)
    parser.add_argument('--output', type=Path)
    args = parser.parse_args()
    if not 300 <= args.baud <= 115200 or not 1 <= args.duration <= 300:
        parser.error('baud must be 300..115200; duration must be 1..300 seconds')
    if os.name != 'nt' and 'microsoft' in platform.release().lower() and args.port.upper().startswith('COM'):
        from board_tool import windows_path
        candidates = list(Path('/mnt/c/Users').glob('*/AppData/Local/MeterLinkBench/python312/python.exe'))
        if len(candidates) != 1:
            parser.error('Windows Python bridge not found')
        command = [str(candidates[0]), '-X', 'utf8', '-u', windows_path(Path(__file__)),
                   '--port', args.port, '--baud', str(args.baud), '--duration', str(args.duration)]
        if args.output:
            args.output.parent.mkdir(parents=True, exist_ok=True)
            command += ['--output', windows_path(args.output)]
        return subprocess.run(command, check=False).returncode
    try:
        port = serial.Serial(port=None, baudrate=args.baud, bytesize=8, parity='N', stopbits=1, timeout=0.05)
        port.dtr = port.rts = False
        port.port = args.port
        started = datetime.now(timezone.utc).isoformat()
        with port:
            raw = capture(port, args.duration)
        response = find_response(raw, 1, 3, 2, REQUEST)
        result = {
            'transport': 'pc_usb_rs485_passive', 'port': args.port,
            'started_at': started, 'finished_at': datetime.now(timezone.utc).isoformat(),
            'baud': args.baud, 'format': '8N1', 'serial_data_writes': 0,
            'query_sent_by_this_tool': False, 'expected_query_hex': REQUEST.hex(' ').upper(),
            'query_observed': REQUEST in raw, 'query_occurrences': raw.count(REQUEST),
            'received_bytes': len(raw), 'raw_hex': raw.hex(' ').upper(),
            'valid_response': response is not None, 'response': response,
            'sensor_mapping_confirmed': False,
        }
        line = json.dumps(result, ensure_ascii=False)
        if args.output:
            args.output.parent.mkdir(parents=True, exist_ok=True)
            with args.output.open('a', encoding='utf-8') as output:
                output.write(line + '\n')
        print(line, flush=True)
        return 0 if REQUEST in raw or response else 1
    except (OSError, serial.SerialException, RuntimeError) as error:
        print(str(error), flush=True)
        return 2


if __name__ == '__main__':
    raise SystemExit(main())
