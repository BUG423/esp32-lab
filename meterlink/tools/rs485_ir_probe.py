#!/usr/bin/env python3
"""Read-only IR/meter requests through the dedicated ESP32 RS485 diagnostic console."""
import argparse
from datetime import datetime, timezone
import json
from pathlib import Path
import sys
import time

import serial
# The isolated Windows Python distribution omits the script directory.
sys.path.insert(0, str(Path(__file__).resolve().parent))
from ir_meter_protocol import request, response
from qyira_probe import with_modbus_crc, modbus_crc


class Console:
    def __init__(self, port, output):
        self.port, self.output, self.pending = port, output, b''

    def record(self, obj):
        self.output.write(json.dumps({'host_utc': datetime.now(timezone.utc).isoformat(), **obj},
                                     ensure_ascii=False) + '\n')
        self.output.flush()

    def collect(self, seconds, stop=None):
        end, rows = time.monotonic() + seconds, []
        while time.monotonic() < end:
            self.pending += self.port.read(4096)
            while b'\n' in self.pending:
                line, self.pending = self.pending.split(b'\n', 1)
                text = line.decode('utf-8', errors='replace').strip()
                if not text:
                    continue
                try:
                    row = json.loads(text)
                    if not isinstance(row, dict):
                        raise ValueError('console row must be an object')
                except (ValueError, TypeError):
                    row = {'event': 'console_text', 'text': text}
                self.record(row)
                rows.append(row)
                if stop and stop(row):
                    return rows
        return rows

    def command(self, line):
        self.record({'event': 'host_command', 'command': line})
        self.port.write((line + '\n').encode('ascii'))
        self.port.flush()

    def configure(self, baud, parity, rx, tx, stop_bits):
        self.command(f'CFG {baud} {parity} {rx} {tx} {stop_bits}')
        expected = dict(baud=baud, parity=parity, rx_gpio=rx, tx_gpio=tx, stop_bits=stop_bits)
        def matches(r):
            return r.get('event') == 'configured' and all(r.get(k) == v for k, v in expected.items())
        rows = self.collect(3, matches)
        if not any(matches(r) for r in rows):
            raise RuntimeError('No matching UART configuration acknowledgement; stop')

    def transact(self, name, frame, seconds):
        self.collect(.2)
        self.command('TX ' + frame.hex())
        rows = self.collect(seconds)
        if not any(r.get('event') == 'tx' and r.get('hex', '').lower() == frame.hex() for r in rows):
            raise RuntimeError('No matching transmitted-frame acknowledgement; stop')
        raw = b''.join(bytes.fromhex(r['hex']) for r in rows if r.get('event') == 'rx')
        return dict(probe=name, request_hex=frame.hex(' ').upper(), response_hex=raw.hex(' ').upper(),
                    response_bytes=len(raw), request_echo=raw == frame,
                    uart_error_events=[r for r in rows if r.get('event') == 'uart_error'])


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--port', default='COM8')
    ap.add_argument('--device', required=True)
    ap.add_argument('--profiles', default='1200:E,2400:E', help='Comma-separated baud:parity[:stopbits]')
    ap.add_argument('--probe-modbus', action='store_true', help='Also try read-only gateway registers')
    ap.add_argument('--quick', action='store_true', help='Only address and energy reads for each protocol')
    ap.add_argument('--rx', type=int, default=18)
    ap.add_argument('--tx', type=int, default=17)
    ap.add_argument('--address', help='Optional known meter address, 12 BCD digits')
    ap.add_argument('--wait', type=float, default=5)
    ap.add_argument('--output', type=Path, required=True)
    args = ap.parse_args()
    if {args.rx, args.tx} != {17, 18} or args.rx == args.tx:
        ap.error('Only GPIO17/18 are permitted')
    if args.address and (len(args.address) != 12 or not args.address.isascii() or not args.address.isdigit()):
        ap.error('Meter address must have 12 BCD digits')
    if not 3 <= args.wait <= 15:
        ap.error('--wait must be 3..15 seconds')
    profiles = []
    for value in args.profiles.split(','):
        parts = value.split(':')
        if len(parts) not in (2, 3):
            ap.error('Expected baud:parity[:stopbits]')
        baud, parity = parts[:2]
        stop_bits = int(parts[2]) if len(parts) == 3 else 1
        baud = int(baud)
        if not 300 <= baud <= 460800 or parity not in 'NEO' or len(parity) != 1 or stop_bits not in (1, 2):
            ap.error('Invalid serial profile')
        profiles.append((baud, parity, stop_bits))
    args.output.mkdir(parents=True, exist_ok=True)
    port = serial.Serial(port=None, baudrate=115200, timeout=.05, write_timeout=2)
    port.dtr = port.rts = False
    port.port = args.port
    results = []
    with (args.output/'console.jsonl').open('a', encoding='utf-8') as f, port:
        c = Console(port, f)
        c.collect(1.5)
        c.command('STATUS')
        rows = c.collect(3, lambda r: r.get('event') == 'status')
        if not any(r.get('event') == 'status' and r.get('device_id') == args.device for r in rows):
            raise RuntimeError('Unexpected firmware or board identity; no RS485 requests sent')
        for baud, parity, stop_bits in profiles:
            c.configure(baud, parity, args.rx, args.tx, stop_bits)
            address = args.address
            verified_meter_reply = False
            kinds = ('address', 'energy_2007', 'energy_1997') if args.quick else (
                'address', 'address', 'energy_total_2007', 'energy_2007', 'voltage_a_2007', 'energy_1997')
            for kind in kinds:
                r = c.transact(kind, request(kind, address if kind != 'address' else None), args.wait)
                decoded = response(bytes.fromhex(r['response_hex']), kind,
                                   address if kind != 'address' else None)
                verified_meter_reply |= decoded is not None
                r.update(baud=baud, parity=parity, rx_gpio=args.rx, tx_gpio=args.tx,
                         stop_bits=stop_bits,
                         decoded=decoded, meter_reading_valid=bool(decoded and decoded.get('meter_reading_valid')))
                if decoded and decoded.get('status') == 'meter_address':
                    if address and decoded['meter_address'] != address:
                        raise RuntimeError('Meter address mismatch; stop')
                    address = decoded['meter_address']
                elif decoded and not address:
                    address = decoded['meter_address']
                results.append(r)
                print(json.dumps(r, ensure_ascii=False), flush=True)
            if not args.probe_modbus:
                if verified_meter_reply:
                    break
                continue
            # Read only; a cached gateway reply alone is not a fresh meter measurement.
            frame = with_modbus_crc(bytes.fromhex('01 03 03 E8 00 02'))
            r = c.transact('modbus_holding_1000_count2', frame, args.wait)
            raw = bytes.fromhex(r['response_hex'])
            candidates = []
            for start in range(len(raw)):
                for length in (5, 9):
                    q = raw[start:start+length]
                    if len(q) != length or q[0] != 1 or modbus_crc(q[:-2]) != int.from_bytes(q[-2:], 'little'):
                        continue
                    if length == 5 and q[1] == 0x83:
                        candidates.append({'status': 'modbus_exception', 'code': q[2]})
                    elif length == 9 and q[1:3] == b'\x03\x04':
                        candidates.append({'status': 'modbus_data', 'registers':
                                           [int.from_bytes(q[3:5], 'big'), int.from_bytes(q[5:7], 'big')]})
            r.update(baud=baud, parity=parity, rx_gpio=args.rx, tx_gpio=args.tx,
                     stop_bits=stop_bits,
                     validated_gateway_responses=candidates, meter_reading_valid=False)
            results.append(r)
            print(json.dumps(r, ensure_ascii=False), flush=True)
            if verified_meter_reply:
                break
        c.command('STATUS')
        c.collect(2, lambda r: r.get('event') == 'status')
    summary = {'device_id':args.device, 'results':results,
               'valid_meter_readings':sum(r.get('meter_reading_valid', False) for r in results)}
    (args.output/'summary.json').write_text(json.dumps(summary, ensure_ascii=False, indent=2)+'\n', encoding='utf-8')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
