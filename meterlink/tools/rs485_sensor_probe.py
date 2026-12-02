#!/usr/bin/env python3
"""Read a Modbus RTU sensor directly through USB-RS485, without the ESP32.

Only functions 03 and 04 and unicast addresses are permitted. Sensor parameters
are never written. Raw registers are not converted without the register map.
"""
import argparse
import json
import os
from pathlib import Path
import platform
import subprocess
import sys
import time

import serial

sys.path.insert(0, str(Path(__file__).resolve().parent))
from qyira_probe import modbus_crc, with_modbus_crc


def find_response(data, slave, function, count, request):
    """Extract a matching CRC-valid response; exclude requests and local echoes."""
    candidates = []
    for start in range(len(data)):
        if data[start] != slave or start + 2 > len(data):
            continue
        code = data[start + 1]
        if code == function | 0x80:
            length = 5
        elif code == function and start + 3 <= len(data) and data[start + 2] == count * 2:
            length = 5 + count * 2
        else:
            continue
        frame = data[start:start + length]
        if len(frame) != length or frame == request:
            continue
        if modbus_crc(frame[:-2]) != int.from_bytes(frame[-2:], 'little'):
            continue
        result = {'frame_hex':frame.hex(' ').upper(),'offset':start,
                  'status':'exception_response' if code & 0x80 else 'data_response'}
        if code & 0x80:
            result['exception_code'] = frame[2]
        else:
            result['registers'] = [int.from_bytes(frame[i:i + 2], 'big') for i in range(3, length - 2, 2)]
        candidates.append(result)
    return next((item for item in candidates if item['status'] == 'data_response'),
                candidates[0] if candidates else None)


def integers(text):
    return [int(part, 0) for part in text.split(',')]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--port', default='COM9')
    parser.add_argument('--bauds', type=integers, default=[9600])
    parser.add_argument('--slaves', type=integers, default=[1])
    parser.add_argument('--functions', type=integers, default=[3,4])
    parser.add_argument('--registers', type=integers, default=[0,1])
    parser.add_argument('--count', type=int, default=2)
    parser.add_argument('--parity', choices=['N','E','O'], default='N')
    parser.add_argument('--stopbits', type=int, choices=[1,2], default=1)
    parser.add_argument('--timeout', type=float, default=1)
    parser.add_argument('--repeat', type=int, default=1)
    parser.add_argument('--output', type=Path)
    args = parser.parse_args()
    if (not 1 <= args.count <= 20 or not 0.1 <= args.timeout <= 10 or not 1 <= args.repeat <= 20 or
        not all([args.bauds,args.slaves,args.functions,args.registers]) or
        any(not 300 <= b <= 115200 for b in args.bauds) or
        any(not 1 <= s <= 247 for s in args.slaves) or any(f not in (3,4) for f in args.functions) or
        any(not 0 <= r <= 65536 - args.count for r in args.registers)):
        parser.error('invalid baud/address/register/count/timeout; read functions 03/04 only')
    if os.name != 'nt' and 'microsoft' in platform.release().lower() and args.port.upper().startswith('COM'):
        from board_tool import windows_path
        candidates = list(Path('/mnt/c/Users').glob('*/AppData/Local/MeterLinkBench/python312/python.exe'))
        if len(candidates) != 1:
            parser.error('Windows Python bridge not found')
        command = [str(candidates[0]),'-X','utf8','-u',windows_path(Path(__file__)),
                   '--port',args.port,'--bauds',','.join(map(str,args.bauds)),
                   '--slaves',','.join(map(str,args.slaves)),'--functions',','.join(map(str,args.functions)),
                   '--registers',','.join(map(str,args.registers)),'--count',str(args.count),
                   '--parity',args.parity,'--stopbits',str(args.stopbits),
                   '--timeout',str(args.timeout),'--repeat',str(args.repeat)]
        if args.output:
            args.output.parent.mkdir(parents=True,exist_ok=True)
            command += ['--output',windows_path(args.output)]
        return subprocess.run(command,check=False).returncode
    output = None
    found = False
    try:
        if args.output:
            args.output.parent.mkdir(parents=True,exist_ok=True)
            output = args.output.open('a',encoding='utf-8')
        with serial.Serial(args.port,args.bauds[0],bytesize=8,parity=args.parity,
                           stopbits=args.stopbits,timeout=0.03,write_timeout=2) as port:
            for baud in args.bauds:
                port.baudrate = baud
                for slave in args.slaves:
                    for register in args.registers:
                        for function in args.functions:
                            for attempt in range(args.repeat):
                                request = with_modbus_crc(bytes([slave,function,register >> 8,register & 255,
                                                                 args.count >> 8,args.count & 255]))
                                port.reset_input_buffer()
                                time.sleep(max(0.005, 44 / baud))
                                if port.write(request) != len(request):
                                    raise RuntimeError('short serial write')
                                port.flush()
                                deadline = time.monotonic() + args.timeout
                                chunks = []
                                while time.monotonic() < deadline:
                                    chunk = port.read(256)
                                    if chunk:chunks.append(chunk)
                                raw = b''.join(chunks)
                                reply = find_response(raw,slave,function,args.count,request)
                                result = {'transport':'pc_usb_rs485','port':args.port,'baud':baud,
                                          'format':f'8{args.parity}{args.stopbits}','slave':slave,
                                          'function':function,'start_register':register,'count':args.count,
                                          'attempt':attempt + 1,'request_hex':request.hex(' ').upper(),
                                          'response_hex':raw.hex(' ').upper(),'response_bytes':len(raw),
                                          'valid_response':reply is not None,'response':reply,
                                          'request_echo_seen':request in raw,'sensor_reading_valid':False}
                                line = json.dumps(result,ensure_ascii=False)
                                print(line,flush=True)
                                if output:output.write(line+'\n');output.flush()
                                if reply:
                                    found = True
                            if found:return 0
        return 1
    except (serial.SerialException,OSError,RuntimeError) as error:
        print(str(error),file=sys.stderr)
        return 2
    finally:
        if output:output.close()


if __name__ == '__main__':
    raise SystemExit(main())
