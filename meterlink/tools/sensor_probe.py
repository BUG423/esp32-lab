#!/usr/bin/env python3
"""Configure ESP32 read-only Modbus queries over its USB console.

The sensor is attached to the configured UART1 pair (currently RX18/TX17);
this opens the ESP32 CH340 console,
not the QY-IRA001 USB-RS485 adapter. No Modbus write functions are allowed.
"""
import argparse
import json
import os
from pathlib import Path
import platform
import subprocess
import time

import serial


def integers(value):
    return [int(part, 0) for part in value.split(',')]


class ConsoleLines:
    """Keep incomplete USB-console lines across serial read timeouts."""
    def __init__(self, port):
        self.port = port
        self.pending = b''

    def readline(self):
        if b'\n' not in self.pending:
            self.pending += self.port.readline()
        line, separator, rest = self.pending.partition(b'\n')
        if not separator:
            if len(self.pending) > 65536:
                raise RuntimeError('USB console line exceeds 64 KiB')
            return ''
        self.pending = rest
        return line.decode('utf-8',errors='replace').strip()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--port', default='COM8')
    parser.add_argument('--bauds', type=integers, default=[9600,14400,19200,38400,115200])
    parser.add_argument('--slaves', type=integers, default=[1])
    parser.add_argument('--functions', type=integers, default=[3,4])
    parser.add_argument('--register', type=int, default=0)
    parser.add_argument('--parity', choices=['N','E','O'], default='N')
    parser.add_argument('--rx-gpio', type=int, help='runtime UART RX pin; requires --tx-gpio')
    parser.add_argument('--tx-gpio', type=int, help='runtime UART TX pin; firmware restricts the configured pair')
    parser.add_argument('--output', type=Path)
    args = parser.parse_args()
    if (not args.bauds or not args.slaves or not args.functions or
            any(not 300 <= b <= 115200 for b in args.bauds) or
            any(not 1 <= s <= 247 for s in args.slaves) or
            any(f not in (3,4) for f in args.functions) or not 0 <= args.register <= 65534):
        parser.error('invalid baud/slave/register; only read functions 3 and 4 supported')
    if ((args.rx_gpio is None) != (args.tx_gpio is None) or
            (args.rx_gpio is not None and {args.rx_gpio,args.tx_gpio} not in ({17,18},{19,20}))):
        parser.error('supply both --rx-gpio and --tx-gpio as a distinct pair: 17/18 or 19/20')
    if os.name != 'nt' and 'microsoft' in platform.release().lower() and args.port.upper().startswith('COM'):
        from board_tool import windows_path
        candidates = list(Path('/mnt/c/Users').glob('*/AppData/Local/MeterLinkBench/python312/python.exe'))
        if len(candidates) != 1:
            parser.error('Windows Python bridge not found')
        cmd = [str(candidates[0]), '-X', 'utf8', '-u', windows_path(Path(__file__)),
               '--port', args.port, '--bauds', ','.join(map(str,args.bauds)),
               '--slaves', ','.join(map(str,args.slaves)), '--functions', ','.join(map(str,args.functions)),
               '--register', str(args.register), '--parity', args.parity]
        if args.output:
            args.output.parent.mkdir(parents=True,exist_ok=True)
            cmd += ['--output',windows_path(args.output)]
        if args.rx_gpio is not None:
            cmd += ['--rx-gpio',str(args.rx_gpio),'--tx-gpio',str(args.tx_gpio)]
        return subprocess.run(cmd,check=False).returncode
    port = serial.Serial(port=None,baudrate=115200,timeout=0.1,write_timeout=1)
    port.dtr = port.rts = False
    port.port = args.port
    output = None
    found = False
    try:
        if args.output:
            args.output.parent.mkdir(parents=True,exist_ok=True)
            output = args.output.open('a',encoding='utf-8')
        with port:
            port.reset_input_buffer()
            console = ConsoleLines(port)
            pin_lines = []
            pin_applied = None
            if args.rx_gpio is not None:
                command = f'PINS {args.rx_gpio} {args.tx_gpio}\n'
                port.write(command.encode('ascii'));port.flush()
                deadline = time.monotonic()+2.5
                pin_applied = False
                while time.monotonic() < deadline:
                    line = console.readline()
                    if not line:
                        continue
                    pin_lines.append(line)
                    if f'UART_PINS rx_gpio={args.rx_gpio} tx_gpio={args.tx_gpio} polling=paused' in line:
                        pin_applied = True
                        break
                if not pin_applied:
                    raise RuntimeError('ESP32 did not acknowledge UART pin mapping; stop probing')
            for baud in args.bauds:
                for slave in args.slaves:
                    for function in args.functions:
                        command = f'MB {baud} {slave} {args.register} {function} {args.parity}'
                        port.write((command+' 1\n').encode('ascii'))
                        port.flush()
                        deadline = time.monotonic()+2.5
                        lines = []
                        applied = False
                        response = False
                        rx = False
                        while time.monotonic() < deadline:
                            line = console.readline()
                            if not line:
                                continue
                            lines.append(line)
                            applied |= f'MB_CONFIG baud={baud} parity={args.parity} slave={slave} start={args.register} function={function} count=1' in line
                            response |= applied and 'Modbus RX function=' in line and 'CRC valid;' in line
                            rx |= applied and 'UART RX' in line
                        result = {'console_port':args.port,'baud':baud,'slave':slave,'function':function,
                                  'register':args.register,'parity':args.parity,'config_applied':applied,
                                  'rx_gpio':args.rx_gpio,'tx_gpio':args.tx_gpio,
                                  'pin_config_applied':pin_applied,'pin_config_lines':pin_lines,
                                  'valid_response':response,'rx_seen':rx,'serial_lines':lines}
                        text = json.dumps(result,ensure_ascii=False)
                        print(text,flush=True)
                        if output:output.write(text+'\n');output.flush()
                        if not applied:
                            raise RuntimeError('ESP32 did not acknowledge query settings; stop probing')
                        if response:
                            # Keep polling this responding profile. An exception is a
                            # working Modbus link, but not a valid sensor measurement.
                            port.write((command+' 0\n').encode('ascii'));port.flush()
                            found = True
                            return 0
    finally:
        if output:output.close()
    return 1 if not found else 0


if __name__ == '__main__':
    raise SystemExit(main())
