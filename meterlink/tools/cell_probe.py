#!/usr/bin/env python3
"""Send AT commands through ESP32 UART2 (RX11/TX12), separately from RS485 UART1."""
import argparse
import json
import os
from pathlib import Path
import platform
import re
import subprocess
import sys
import time

import serial
sys.path.insert(0, str(Path(__file__).resolve().parent))
from sensor_probe import ConsoleLines


def classify_reply(command, data):
    lines = [line.strip() for line in data.decode('utf-8',errors='replace').splitlines() if line.strip()]
    body = [line for line in lines if line != command]
    terminal = next((line for line in body if line in ('OK','ERROR') or
                     line.startswith(('+CME ERROR:', '+CMS ERROR:'))), None)
    # The vendor AT guide lists ATV0 (numeric results) as ML307R's default.
    # Result codes use CR without LF in that mode; splitlines handles both.
    if terminal is None and body and body[-1] in ('0','4'):
        terminal = body[-1]
    return {'echo_only':bool(lines) and not body,'at_result':terminal,
            'at_response_confirmed':terminal is not None,'command_ok':terminal in ('OK','0')}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--port', default='COM8')
    parser.add_argument('--baud', type=int, default=115200)
    parser.add_argument('--rx-gpio', type=int, choices=[11,12], default=11)
    parser.add_argument('--tx-gpio', type=int, choices=[11,12], default=12)
    parser.add_argument('--line-ending', choices=['CR','CRLF'], default='CR')
    parser.add_argument('--escape', action='store_true', help='send isolated +++ with firmware guard intervals before AT queries')
    parser.add_argument('--command', action='append', help='AT command; repeat for a sequence')
    parser.add_argument('--duration', type=float, default=2.5, help='response collection seconds per command')
    parser.add_argument('--output', type=Path)
    args = parser.parse_args()
    commands = args.command or ['AT','ATI','AT+CGMM','AT+GMR','AT+CPIN?','AT+CSQ','AT+CEREG?','AT+CGATT?']
    if args.rx_gpio == args.tx_gpio or not 1200 <= args.baud <= 921600 or not 0 < args.duration <= 60:
        parser.error('invalid pins/baud/duration')
    if any(not c.startswith('AT') or len(c) >= 600 or any(ord(x)<32 or ord(x)>126 for x in c) for c in commands):
        parser.error('commands must be printable ASCII AT commands shorter than 600 characters')
    if os.name != 'nt' and 'microsoft' in platform.release().lower() and args.port.upper().startswith('COM'):
        from board_tool import windows_path
        candidates = list(Path('/mnt/c/Users').glob('*/AppData/Local/MeterLinkBench/python312/python.exe'))
        if len(candidates) != 1:
            parser.error('Windows Python bridge not found')
        cmd = [str(candidates[0]), '-X','utf8','-u',windows_path(Path(__file__)),
               '--port',args.port,'--baud',str(args.baud),'--rx-gpio',str(args.rx_gpio),
               '--tx-gpio',str(args.tx_gpio),'--duration',str(args.duration),'--line-ending',args.line_ending]
        if args.escape:cmd.append('--escape')
        for command in commands:cmd += ['--command',command]
        if args.output:
            args.output.parent.mkdir(parents=True,exist_ok=True)
            cmd += ['--output',windows_path(args.output)]
        return subprocess.run(cmd,check=False).returncode
    port = serial.Serial(port=None,baudrate=115200,timeout=0.1,write_timeout=2)
    port.dtr = port.rts = False
    port.port = args.port
    output = None
    try:
        if args.output:
            args.output.parent.mkdir(parents=True,exist_ok=True)
            output = args.output.open('a',encoding='utf-8')
        with port:
            console = ConsoleLines(port)
            for setting, expected in [
                (f'CELL_PINS {args.rx_gpio} {args.tx_gpio}',f'CELL_PINS rx_gpio={args.rx_gpio} tx_gpio={args.tx_gpio}'),
                (f'CELL_BAUD {args.baud}',f'CELL_BAUD baud={args.baud}'),
                (f'CELL_ENDING {args.line_ending}',f'CELL_ENDING mode={args.line_ending}'),
            ]:
                port.write((setting+'\n').encode());port.flush()
                deadline=time.monotonic()+3
                while time.monotonic()<deadline:
                    if expected in console.readline():break
                else:raise RuntimeError('ESP32 did not acknowledge '+setting)
            any_rx=False
            any_response=False
            sequence = [('+++',8)] if args.escape else []
            sequence += [(command,args.duration) for command in commands]
            for command,duration in sequence:
                line = 'CELL_ESCAPE' if command == '+++' else 'CELL '+command
                port.write((line+'\n').encode());port.flush()
                deadline=time.monotonic()+duration
                chunks=[];lines=[];tx=False
                while time.monotonic()<deadline:
                    line=console.readline()
                    if not line:continue
                    if 'meterlink_cell:' not in line:continue
                    lines.append(line)
                    tx |= 'CELL_TX bytes=' in line
                    match=re.search(r'CELL_RX_HEX ([0-9A-F]+)',line)
                    if match:chunks.append(bytes.fromhex(match.group(1)))
                data=b''.join(chunks)
                result={'port':args.port,'rx_gpio':args.rx_gpio,'tx_gpio':args.tx_gpio,'baud':args.baud,
                        'command':command,'line_ending':None if command == '+++' else args.line_ending,
                        'tx_hex':(command if command=='+++' else command+('\r' if args.line_ending=='CR' else '\r\n')).encode().hex().upper(),
                        'tx_confirmed':tx,'rx_hex':data.hex().upper(),
                        'rx_text':data.decode('utf-8',errors='replace'),'serial_lines':lines}
                result.update(classify_reply(command,data))
                line=json.dumps(result,ensure_ascii=False)
                print(line,flush=True)
                if output:output.write(line+'\n');output.flush()
                if not tx:raise RuntimeError('ESP32 did not confirm AT transmission')
                any_rx |= bool(data)
                any_response |= result['at_response_confirmed']
            return 0 if any_response else (2 if any_rx else 1)
    finally:
        if output:output.close()


if __name__ == '__main__':
    raise SystemExit(main())
