#!/usr/bin/env python3
"""Continuously verify fresh RS485 -> ML307R -> EMQX -> independent subscriber.

Run with Windows native Python when the board is on a Windows COM port.
Create OUT/stop.request to finish the active cycle and close the serial port.
"""
import argparse
from datetime import datetime
import json
import os
from pathlib import Path
import re
import sys
import time

import serial

sys.path.insert(0, str(Path(__file__).resolve().parent))
from ml307_mqtt_test import Console, SensorUnavailable, TestFailure, matching_puback, run
from rs485_sensor_probe import find_response


def now():
    return datetime.now().astimezone().isoformat()


def valid_sample(query, expected_device):
    if not query.get('summary_seen') or not query.get('pin_release_verified'):
        return None
    records = query.get('records', [])
    if len(records) != 1:
        return None
    row = records[0]
    required = dict(device_id=expected_device, rx_gpio=18, tx_gpio=17, baud=9600,
                    slave=1, function=3, start_register=0, tx_bytes=8, tx_done=True,
                    rx_bytes=9, request_echo=False, uart_errors=0, exception_code=0)
    if any(row.get(k) != v for k, v in required.items()):
        return None
    try:
        raw = bytes.fromhex(row['raw_hex'])
        reply = find_response(raw, 1, 3, 2, bytes.fromhex('010300000002C40B'))
        if (len(raw) != 9 or not reply or reply['status'] != 'data_response'
                or reply['registers'] != [row.get('register0'), row.get('register1')]):
            return None
    except (KeyError, TypeError, ValueError):
        return None
    return row


def cycle_result(events, expected_device):
    queries = [e for e in events if e['event'] == 'sensor_query']
    samples = [r for q in queries if (r := valid_sample(q, expected_device))]
    verified = []
    for e in events:
        if e['event'] != 'cellular_mqtt_verified':
            continue
        if not (e.get('payload_source') == 'fresh_modbus_response'
                and e.get('modem_puback') and e.get('independent_pc_received')
                and e.get('pc_published') is False):
            continue
        try:
            payload = json.loads(e['payload'])
            sample = next(r for r in samples if all(payload.get(k) == r.get(k) for k in
                          ('device_id', 'boot_id', 'raw_hex', 'register0', 'register1')))
            exact_receipt = any(env['topic'] == e['topic'] and not env['retain']
                                and bytes.fromhex(env['payload_hex']) == e['payload'].encode('ascii')
                                for env in e['received_envelopes'])
            puback = any(a['event'] == 'at' and a.get('command', '').startswith('AT+MQTTPUB=5,')
                         and e['topic'] in a['command'] and e['payload'] in a['command']
                         and matching_puback(a['rx_text']) for a in events)
            if exact_receipt and puback and payload.get('source') == 'modbus_rtu':
                verified.append(dict(time=e['time'], topic=e['topic'], sample=sample))
        except (StopIteration, KeyError, TypeError, ValueError):
            continue
    return dict(sensor_attempts=len(queries), sensor_valid=len(samples),
                uploads_verified=len(verified), latest_sensor=samples[-1] if samples else None,
                latest_verified=verified[-1] if verified else None,
                cleanup_errors=[e.get('detail') for e in events if e['event'] == 'cleanup_error'])


class RecordingConsole(Console):
    def __init__(self, port, log):
        super().__init__(port, log)
        self.events = []
        self.cycle = 0

    def event(self, event, **fields):
        item = dict(time=now(), cycle=self.cycle, event=event, **fields)
        self.events.append(item)
        self.log.write(json.dumps(item, ensure_ascii=False) + '\n')
        self.log.flush()


def save_state(path, state):
    state['updated_at'] = now()
    temporary = path.with_suffix('.tmp')
    temporary.write_text(json.dumps(state, ensure_ascii=False, indent=2) + '\n', encoding='utf-8')
    os.replace(temporary, path)
    print(json.dumps(state, ensure_ascii=False), flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--port', default='COM8')
    parser.add_argument('--host', default='broker.emqx.io')
    parser.add_argument('--expected-device', required=True)
    parser.add_argument('--interval', type=float, default=10)
    parser.add_argument('--network-wait', type=float, default=15)
    parser.add_argument('--out', type=Path, required=True)
    args = parser.parse_args()
    if (args.interval < 5 or not 0 <= args.network_wait <= 180
            or not re.fullmatch(r'[A-Za-z0-9.-]{1,128}', args.host)):
        parser.error('invalid interval, network wait or broker')
    args.sensor, args.sensor_rx, args.sensor_tx = True, 18, 17
    args.out.mkdir(parents=True, exist_ok=True)
    lock = args.out / 'running.lock'
    with lock.open('x', encoding='utf-8') as f:
        f.write(str(os.getpid()))
    state_path = args.out / 'live.state.json'
    stop = args.out / 'stop.request'
    state = dict(started_at=now(), status='starting', pid=os.getpid(), port=args.port,
                 host=args.host, device_id=args.expected_device, interval_seconds=args.interval,
                 sensor_rx=18, sensor_tx=17, cell_rx=11, cell_tx=12,
                 cycles_started=0, cycles_completed=0, cycle_successes=0, cycle_failures=0,
                 sensor_attempts=0, sensor_valid=0, uploads_verified=0,
                 consecutive_failures=0, latest_sensor=None, latest_verified=None,
                 last_error=None, stop_reason=None)
    save_state(state_path, state)
    reason = 'stop_requested'
    exit_code = 0
    try:
        with (args.out / 'events.jsonl').open('a', encoding='utf-8') as log:
            port = serial.Serial(port=None, baudrate=115200, timeout=0.05, write_timeout=2)
            port.dtr = port.rts = False
            port.port = args.port
            with port:
                time.sleep(1)
                console = RecordingConsole(port, log)
                while not stop.exists():
                    started = time.monotonic()
                    console.cycle += 1
                    console.events = []
                    state.update(status='testing', cycles_started=console.cycle)
                    save_state(state_path, state)
                    error, fatal = None, False
                    try:
                        run(args, console)
                    except serial.SerialException:
                        raise
                    except (TestFailure, OSError) as exc:
                        error = str(exc)
                        fatal = (isinstance(exc, TestFailure) and not isinstance(exc, SensorUnavailable)
                                 and any(s in error for s in (
                                     'unexpected sensor', 'sensor query capture incomplete',
                                     'corrupted sensor', 'invalid raw sensor',
                                     'sensor register mismatch', 'module did not identify')))
                    result = cycle_result(console.events, args.expected_device)
                    if result['cleanup_errors']:
                        error, fatal = 'MQTT cleanup failed: ' + str(result['cleanup_errors']), True
                    success = error is None and result['uploads_verified'] == 1
                    if not success and error is None:
                        error, fatal = 'cycle did not contain exactly one verified fresh upload', True
                    for key in ('sensor_attempts', 'sensor_valid', 'uploads_verified'):
                        state[key] += result[key]
                    for key in ('latest_sensor', 'latest_verified'):
                        if result[key] is not None:
                            state[key] = result[key]
                    state['cycles_completed'] += 1
                    state['cycle_successes' if success else 'cycle_failures'] += 1
                    state['consecutive_failures'] = 0 if success else state['consecutive_failures'] + 1
                    state.update(status='waiting', last_error=error, last_cycle=result)
                    console.event('cycle_completed', success=success, error=error, result=result)
                    save_state(state_path, state)
                    if fatal:
                        reason, exit_code = 'unexpected_device_or_incomplete_cleanup', 1
                        break
                    deadline = started + args.interval
                    while time.monotonic() < deadline and not stop.exists():
                        time.sleep(max(0, min(0.5, deadline - time.monotonic())))
    except KeyboardInterrupt:
        reason = 'interrupted'
    except Exception as exc:
        reason, exit_code = 'serial_or_controller_error', 1
        state['last_error'] = str(exc)
    finally:
        state.update(status='stopped', stopped_at=now(), stop_reason=reason)
        save_state(state_path, state)
        lock.unlink(missing_ok=True)
    return exit_code


if __name__ == '__main__':
    sys.exit(main())
