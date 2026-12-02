#!/usr/bin/env python3
"""QY-IRA001 configuration protocol recovered from user-supplied QiYunTools.

inspect reads configuration; set-mode changes only RunMode and reboots; trial
temporarily enables transparent mode, tries read-only DL/T645 requests, and
restores the original mode even if the downstream meter does not answer.
Use on a point-to-point cable: vendor configuration address 255 is shared.
"""
from __future__ import annotations

import argparse
from datetime import datetime
import json
import os
from pathlib import Path
import platform
import struct
import subprocess
import sys
import time

import serial

sys.path.insert(0, str(Path(__file__).resolve().parent))
from ir_meter_protocol import request as meter_request, response as meter_response
from qyira_probe import modbus_crc, with_modbus_crc

UNLOCK = b'QCMD_8510415033323531390F00A3A61543020078_FACTORY\r\n'
UNLOCK_OK = b'QCMD_FACTORY_OK'
CONFIG_SLAVE = 255
CONFIG_BASE = 40000  # Actual PDU address; do not subtract 40001.
CONFIG_COUNT = 27
MODE_OFFSET = 10
COMMAND_REGISTER = 40999
MODES = {'transparent': 0, 'realtime': 1, 'cyclic': 2}


class ProtocolError(RuntimeError):
    pass


def read_frame(address, count):
    if not 0 <= address <= 65536 - count or not 1 <= count <= 125:
        raise ValueError('invalid register range')
    return with_modbus_crc(struct.pack('>BBHH', CONFIG_SLAVE, 3, address, count))


def write_frame(address, values):
    if not 1 <= len(values) <= 123 or not 0 <= address <= 65536 - len(values):
        raise ValueError('invalid register range')
    return with_modbus_crc(struct.pack('>BBHHB', CONFIG_SLAVE, 16, address,
                                      len(values), 2 * len(values)) +
                           struct.pack('>' + 'H' * len(values), *values))


def reboot_frame():
    return with_modbus_crc(struct.pack('>BBHH', CONFIG_SLAVE, 6, COMMAND_REGISTER, 1))


def parse_reply(raw, request):
    """Accept matching, complete CRC-valid frames, including device exceptions.

    A function-06 echo is intrinsically indistinguishable from a local echo.
    Successful reboot/configuration is always checked in a later read.
    """
    function = request[1]
    for start in range(len(raw) - 4):
        if raw[start] != request[0]:
            continue
        code = raw[start + 1]
        if code == function | 0x80:
            size = 5
        elif code == function == 3 and raw[start + 2] == 2 * int.from_bytes(request[4:6], 'big'):
            size = 5 + raw[start + 2]
        elif code == function and function in (6, 16):
            size = 8
        else:
            continue
        frame = raw[start:start + size]
        if len(frame) != size or modbus_crc(frame[:-2]) != int.from_bytes(frame[-2:], 'little'):
            continue
        if code & 0x80:
            return {'exception': frame[2]}
        if function == 3:
            if frame == request:
                continue
            return {'registers': list(struct.unpack('>' + 'H' * ((size - 5) // 2), frame[3:-2]))}
        if frame[:6] == request[:6]:
            return {'acknowledged': True}
    return None


def decode_config(regs):
    if len(regs) != CONFIG_COUNT:
        raise ValueError('expected 27 configuration registers')
    return {'poll_interval_s': (regs[0] << 16) | regs[1],
            'rs485_baud': (regs[2] << 16) | regs[3],
            'ir_baud': (regs[4] << 16) | regs[5],
            'ir_timeout_ms': regs[6], 'ir_char_timeout_ms': regs[7],
            'device_type': regs[8], 'modbus_slave': regs[9],
            'run_mode': regs[10], 'run_mode_name': next((k for k, v in MODES.items() if v == regs[10]), 'unknown'),
            'error_retries': regs[11], 'error_policy': regs[12],
            'rs485_serial_param': regs[13], 'ir_serial_param': regs[14],
            'ir_anti_interference': regs[15], 'task_count': regs[16],
            'rs485_delay': regs[17], 'rs485_de_chars': regs[18],
            'rs485_ic': regs[19], 'mbs_boc': regs[20],
            'config_idle_s': (regs[21] << 16) | regs[22],
            'led_enabled': regs[24], 'data_type': regs[25],
            'ble_pack_time': regs[26]}


def mode_values(regs, mode):
    if len(regs) != CONFIG_COUNT or mode not in MODES.values():
        raise ValueError('invalid configuration or mode')
    # Exactly the vendor's 40009..40015 write block, preserving all other fields.
    values = list(regs[9:16])
    values[MODE_OFFSET - 9] = mode
    return values


class Head:
    def __init__(self, port, timeout=3, log=None):
        self.port, self.timeout, self.log = port, timeout, log
        self.last_io = 0.0

    def event(self, event, **fields):
        record = {'time': datetime.now().astimezone().isoformat(), 'event': event, **fields}
        line = json.dumps(record, ensure_ascii=False, allow_nan=False)
        print(line, flush=True)
        if self.log:
            self.log.write(line + '\n')
            self.log.flush()

    def exchange(self, request, parser, timeout=None):
        # Vendor spaces configuration transactions by >= 500 ms.
        time.sleep(max(0, self.last_io + 0.5 - time.monotonic()))
        self.port.reset_input_buffer()
        if self.port.write(request) != len(request):
            raise ProtocolError('short serial write')
        self.port.flush()
        raw = bytearray()
        result = None
        deadline = time.monotonic() + (self.timeout if timeout is None else timeout)
        try:
            while time.monotonic() < deadline:
                raw.extend(self.port.read(512))
                result = parser(bytes(raw))
                if result is not None or len(raw) >= 8192:
                    break
        finally:
            self.last_io = time.monotonic()
            self.event('exchange', tx=request.hex(' ').upper(), rx=raw.hex(' ').upper(), result=result)
        return result

    def unlock(self):
        result = self.exchange(UNLOCK, lambda data: {'unlocked': True} if UNLOCK_OK in data else None)
        if not result:
            raise ProtocolError('configuration unlock failed; no QCMD_FACTORY_OK received')

    def modbus(self, frame):
        result = self.exchange(frame, lambda raw: parse_reply(raw, frame))
        if result is None:
            raise ProtocolError('configuration transaction timed out')
        if 'exception' in result:
            raise ProtocolError(f'Modbus exception {result["exception"]}')
        return result

    def read(self, address=CONFIG_BASE, count=CONFIG_COUNT):
        return self.modbus(read_frame(address, count))['registers']

    def inspect(self):
        self.unlock()
        regs = self.read()
        version = self.read(40997, 1)[0]
        self.event('configuration', **decode_config(regs), firmware_version_raw=version)
        return regs, version

    def switch(self, baseline, mode):
        self.unlock()
        before = self.read()
        if before[:10] + before[11:] != baseline[:10] + baseline[11:]:
            raise ProtocolError('non-mode configuration changed; refusing to overwrite')
        expected = list(baseline)
        expected[MODE_OFFSET] = mode
        if before[MODE_OFFSET] != mode:
            self.modbus(write_frame(CONFIG_BASE + 9, mode_values(before, mode)))
            after = self.read()
            if after != expected:
                raise ProtocolError('configuration readback differs after mode write')
        self.reboot()
        # Verify that the stored mode survives reboot, then reboot once more
        # to exit the configuration session and resume normal data traffic.
        self.unlock()
        after_boot = self.read()
        if after_boot != expected:
            raise ProtocolError('configuration differs after reboot')
        self.reboot()
        self.event('mode_verified', mode=mode, all_other_registers_preserved=True)

    def reboot(self):
        frame = reboot_frame()
        result = self.exchange(frame, lambda raw: parse_reply(raw, frame), timeout=1)
        if result and 'exception' in result:
            raise ProtocolError(f'reboot rejected: {result}')
        # A resetting device may not return an ACK. Later reads prove recovery.
        time.sleep(1.2)

    def meter_trial(self, address=None):
        readings = []
        result = self.exchange(meter_request('address'),
                               lambda raw: meter_response(raw, 'address'), timeout=5)
        if result:
            if address and address != result['meter_address']:
                raise ProtocolError('discovered meter differs from the requested meter address')
            address = result['meter_address']
        self.event('transparent_address', response=result)
        for kind in ('energy_2007', 'voltage_a_2007'):
            result = self.exchange(meter_request(kind, address),
                                   lambda raw: meter_response(raw, kind, address), timeout=5)
            self.event('transparent_meter_read', kind=kind, response=result)
            readings.append(result)
        # Requests above only read meter data; no meter parameters are written.
        return readings

    def trial(self, baseline, address=None):
        try:
            self.switch(baseline, MODES['transparent'])
            readings = self.meter_trial(address)
        finally:
            self.event('restoring_original_mode')
            self.switch(baseline, baseline[MODE_OFFSET])
        self.event('trial_complete', original_mode_restored=True,
                   meter_data_received=any(r and r.get('meter_reading_valid') for r in readings))


def bridge(args):
    if os.name == 'nt' or 'microsoft' not in platform.release().lower() or not args.port.upper().startswith('COM'):
        return None
    from board_tool import windows_path
    candidates = list(Path('/mnt/c/Users').glob('*/AppData/Local/MeterLinkBench/python312/python.exe'))
    if len(candidates) != 1:
        raise ProtocolError('Windows Python bridge not found')
    args.output.mkdir(parents=True, exist_ok=True)
    command = [str(candidates[0]), '-X', 'utf8', '-u', windows_path(Path(__file__)), args.action,
               '--port', args.port, '--baud', str(args.baud), '--timeout', str(args.timeout),
               '--output', windows_path(args.output)]
    if args.mode:
        command += ['--mode', args.mode]
    if args.address:
        command += ['--address', args.address]
    return subprocess.run(command, check=False).returncode


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('action', choices=['inspect', 'set-mode', 'trial'])
    parser.add_argument('--port', default='COM9')
    parser.add_argument('--baud', type=int, default=115200)
    parser.add_argument('--timeout', type=float, default=3)
    parser.add_argument('--mode', choices=MODES)
    parser.add_argument('--address', help='optional 12-digit meter communication address')
    parser.add_argument('--output', type=Path, default=Path(__file__).resolve().parents[1] / 'bench/results/qyira-config')
    args = parser.parse_args()
    if not 0.1 <= args.timeout <= 10 or not 1200 <= args.baud <= 460800:
        parser.error('invalid timeout or baud')
    if args.action == 'set-mode' and not args.mode:
        parser.error('set-mode requires --mode')
    if args.address and (len(args.address) != 12 or not args.address.isascii() or not args.address.isdigit()):
        parser.error('meter address must have 12 decimal digits')
    try:
        bridged = bridge(args)
        if bridged is not None:
            return bridged
        args.output.mkdir(parents=True, exist_ok=True)
        stamp = datetime.now().strftime('%Y%m%d-%H%M%S-%f')
        with (args.output / f'session-{stamp}.jsonl').open('x', encoding='utf-8') as log:
            with serial.Serial(args.port, args.baud, bytesize=8, parity='N', stopbits=1,
                               timeout=0.03, write_timeout=2) as port:
                head = Head(port, args.timeout, log)
                baseline, version = head.inspect()
                backup = args.output / f'config-{stamp}.json'
                backup.write_text(json.dumps({'port': args.port, 'baud': args.baud,
                                             'firmware_version_raw': version, 'registers': baseline,
                                             'decoded': decode_config(baseline)}, indent=2), encoding='utf-8')
                head.event('backup_saved', path=str(backup))
                if args.action == 'inspect':
                    head.event('inspect_complete', note='configuration session expires after idle timeout')
                    return 0
                if baseline[8] != 3 or baseline[10] not in MODES.values():
                    raise ProtocolError('this product type does not expose selectable RunMode in vendor software')
                if args.action == 'set-mode':
                    target = MODES[args.mode]
                    try:
                        head.switch(baseline, target)
                    except BaseException:
                        head.event('recovering_original_mode')
                        head.switch(baseline, baseline[MODE_OFFSET])
                        raise
                else:
                    head.trial(baseline, args.address)
        return 0
    except (OSError, ValueError, ProtocolError, serial.SerialException) as error:
        print(f'ERROR: {error}', file=sys.stderr)
        return 1


if __name__ == '__main__':
    raise SystemExit(main())
