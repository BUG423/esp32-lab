#!/usr/bin/env python3
"""Test ESP32 UART2 -> ML307R cellular -> EMQX -> independent PC subscriber.

AT syntax: manufacturer AT guide V1.8.1, communication flow V1.0.1 and MQTT
manual V6.7.0 from the user's Mini-core documentation. No APN is guessed.
The PC publishes no MQTT messages; only the module publishes the test nonce.
"""
import argparse
from datetime import datetime
import json
import os
from pathlib import Path
import platform
import re
import subprocess
import sys
import threading
import time
import uuid

import paho.mqtt.client as mqtt
import serial

sys.path.insert(0, str(Path(__file__).resolve().parent))
from cell_probe import classify_reply
from sensor_probe import ConsoleLines
from rs485_sensor_probe import find_response


class TestFailure(RuntimeError):
    pass


class SensorUnavailable(TestFailure):
    pass


def registered(text):
    match = re.search(r'\+CEREG:\s*\d+,\s*(\d+)\b', text)
    return bool(match and int(match[1]) in (1, 5))


def read_sensor_sample(console, expected_device, rx=18, tx=17):
    """Require one fresh device response, not an old register value or a TX echo."""
    command = f'PROBE {rx} {tx} 9600 1 3 0 1'
    console.port.write((command + '\n').encode('ascii'))
    console.port.flush()
    rows, lines, released, summary = [], [], False, False
    deadline = time.monotonic() + 8
    while time.monotonic() < deadline:
        line = console.lines.readline()
        if not line:
            continue
        lines.append(line)
        if line.startswith('UART485_READY ') or line.startswith('UART485_ERROR '):
            raise TestFailure('unexpected sensor console restart/error: ' + line)
        if line.startswith('UART485_RESULT '):
            try:
                rows.append(json.loads(line.split(' ', 1)[1]))
            except ValueError as error:
                raise TestFailure('corrupted sensor console record') from error
        elif line.startswith('UART485_RELEASED '):
            fields = dict(re.findall(r'([a-z_]+)=([^ ]+)', line))
            released = ({fields.get('pin_a'), fields.get('pin_b')} == {str(rx), str(tx)}
                        and fields.get('input_only_verified') == 'true'
                        and all(fields.get(k) == '0' for k in
                                ('output_a', 'output_b', 'peripheral_oe_a', 'peripheral_oe_b')))
        elif line.startswith('UART485_SUMMARY '):
            summary = True
            break
    console.event('sensor_query', command=command, records=rows,
                  pin_release_verified=released, summary_seen=summary, serial_lines=lines)
    if not summary or not released or len(rows) != 1:
        raise TestFailure('sensor query capture incomplete; no sensor data published')
    row = rows[0]
    if any(row.get(k) != v for k, v in {'device_id': expected_device, 'rx_gpio': rx,
                                       'tx_gpio': tx, 'baud': 9600, 'slave': 1,
                                       'function': 3, 'start_register': 0,
                                       'tx_bytes': 8, 'tx_done': True}.items()):
        raise TestFailure('unexpected sensor source/configuration; no sensor data published')
    try:
        raw = bytes.fromhex(row['raw_hex'])
        reply = find_response(raw, 1, 3, 2, bytes.fromhex('010300000002C40B'))
    except (ValueError, KeyError, TypeError) as error:
        raise TestFailure('invalid raw sensor bytes') from error
    if not reply or reply['status'] != 'data_response' or row.get('rx_bytes') != len(raw):
        raise SensorUnavailable('no fresh CRC-valid sensor response; no sensor data published')
    if reply['registers'] != [row.get('register0'), row.get('register1')]:
        raise TestFailure('sensor register mismatch')
    return {'device_id': row['device_id'], 'boot_id': row['boot_id'],
            'register0': reply['registers'][0], 'register1': reply['registers'][1],
            'raw_hex': reply['frame_hex'].replace(' ', ''), 'mapping_confirmed': False}


def matching_puback(text, session=5):
    submitted = re.search(r'\+MQTTPUB:\s*' + str(session) + r',\s*(\d+),\s*\d+', text)
    return bool(submitted and re.search(r'\+MQTTURC:\s*"puback",\s*' + str(session) +
                                        r',\s*' + submitted[1] + r',\s*[01](?:\s|$)', text))


class Console:
    def __init__(self, port, log):
        self.port, self.log = port, log
        self.lines = ConsoleLines(port)

    def event(self, event, **fields):
        line = json.dumps({'time': datetime.now().astimezone().isoformat(),
                           'event': event, **fields}, ensure_ascii=False)
        print(line, flush=True)
        self.log.write(line + '\n')
        self.log.flush()

    def configure(self):
        for command, expected in (
            ('CELL_PINS 11 12', 'CELL_PINS rx_gpio=11 tx_gpio=12'),
            ('CELL_BAUD 115200', 'CELL_BAUD baud=115200'),
            ('CELL_ENDING CR', 'CELL_ENDING mode=CR'),
        ):
            self.port.write((command + '\n').encode())
            deadline = time.monotonic() + 3
            while time.monotonic() < deadline:
                if expected in self.lines.readline():
                    break
            else:
                raise TestFailure('ESP32 console did not acknowledge ' + command)

    def command(self, command, timeout=4, urc=None):
        self.port.write(('CELL ' + command + '\n').encode('ascii'))
        self.port.flush()
        data = bytearray()
        tx_seen = False
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            line = self.lines.readline()
            if 'meterlink_cell:' not in line:
                continue
            tx_seen |= 'CELL_TX bytes=' in line
            match = re.search(r'CELL_RX_HEX ([0-9A-F]+)', line)
            if match:
                data.extend(bytes.fromhex(match[1]))
            result = classify_reply(command, bytes(data))
            text = data.decode('ascii', errors='replace')
            if result['at_response_confirmed'] and (not result['command_ok'] or not urc or re.search(urc, text)):
                break
        self.event('at', command=command, tx_confirmed=tx_seen,
                   rx_hex=data.hex().upper(), rx_text=data.decode('ascii', errors='replace'))
        result = classify_reply(command, bytes(data))
        if not tx_seen or not result['command_ok']:
            raise TestFailure(f'{command}: no successful AT result ({result["at_result"]})')
        text = data.decode('ascii', errors='replace')
        if urc and not re.search(urc, text):
            raise TestFailure(f'{command}: asynchronous result missing')
        return text


def run(args, console):
    console.configure()
    console.command('AT')
    identity = console.command('ATI')
    if 'ML307R' not in identity:
        raise TestFailure('module did not identify as ML307R; use its own manual')
    if '+CPIN: READY' not in console.command('AT+CPIN?'):
        raise TestFailure('SIM not ready')
    if not re.search(r'\+CFUN:\s*1\b', console.command('AT+CFUN?')):
        console.command('AT+CFUN=1', timeout=10)
    deadline = time.monotonic() + args.network_wait
    while True:
        state = console.command('AT+CEREG?')
        if registered(state):
            break
        signal = console.command('AT+CSQ')
        console.event('waiting_for_network', registration=state.strip(), signal=signal.strip())
        if time.monotonic() >= deadline:
            raise TestFailure('network not registered; MQTT was not attempted')
        time.sleep(min(5, max(0, deadline - time.monotonic())))
    if not re.search(r'\+CGATT:\s*1\b', console.command('AT+CGATT?')):
        raise TestFailure('registered but packet service is not attached')
    pdp = console.command('AT+MIPCALL?')
    if not re.search(r'\+MIPCALL:\s*1,1,', pdp):
        console.command('AT+MIPCALL=1,1', timeout=30, urc=r'\+MIPCALL:\s*1,1,')

    token = uuid.uuid4().hex[:16]
    if getattr(args, 'sensor', False):
        sample = read_sensor_sample(console, args.expected_device, args.sensor_rx, args.sensor_tx)
        topic = 'meterlink/uart485/' + sample['device_id'] + '/' + token + '/telemetry'
        payload = json.dumps({'schema': 'meterlink.uart485.v1', 'source': 'modbus_rtu',
                              'run_nonce': token, 'seq': 1, **sample}, separators=(',', ':')).encode('ascii')
        payload_source = 'fresh_modbus_response'
    else:
        topic = 'meterlink/cellular/ml307r-' + token + '/test'
        payload = ('meterlink-cellular-' + token).encode('ascii')
        payload_source = 'transport_test_nonce'
    subscribed, received = threading.Event(), threading.Event()
    received_envelopes = []
    client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2, client_id='ml-pc-' + token)
    def on_connect(client, userdata, flags, reason, properties):
        if not reason.is_failure:
            client.subscribe(topic, qos=1)
    def on_subscribe(client, userdata, mid, reasons, properties):
        if reasons and all(not r.is_failure for r in reasons):
            subscribed.set()
    def on_message(client, userdata, message):
        if message.topic == topic and not message.retain and bytes(message.payload) == payload:
            received_envelopes.append({'topic': message.topic, 'payload_hex': bytes(message.payload).hex().upper(),
                                       'retain': bool(message.retain), 'qos': getattr(message, 'qos', None)})
            received.set()
    client.on_connect, client.on_subscribe, client.on_message = on_connect, on_subscribe, on_message
    client.connect_timeout = 8
    connection_attempted = False
    encoding_changed = False
    old_encoding = None
    try:
        client.connect_async(args.host, 1883, 30)
        client.loop_start()
        if not subscribed.wait(15):
            raise TestFailure('PC could not subscribe to EMQX')
        # Session 5 is reserved for this bench test; never disconnect an active session.
        state = console.command('AT+MQTTSTATE=5')
        if not re.search(r'\+MQTTSTATE:\s*3\b', state):
            raise TestFailure('MQTT session 5 is already active or its state is unknown')
        encoding = console.command('AT+MQTTCFG="encoding",5')
        old_encoding = re.search(r'\+MQTTCFG:\s*"encoding",\s*(\d+),\s*(\d+)', encoding)
        if not old_encoding:
            raise TestFailure('cannot read current MQTT encoding')
        console.command('AT+MQTTCFG="version",5,4')
        console.command('AT+MQTTCFG="ssl",5,0')
        console.command('AT+MQTTCFG="cid",5,1')
        # Use the manual's default ASCII input mode. Hex mode has a separate
        # converted-length rule and some ML307R firmware builds enter data
        # mode when a long quoted hex argument is supplied; ASCII avoids that
        # ambiguity for this transport test.
        console.command('AT+MQTTCFG="encoding",5,0,0')
        encoding_changed = True
        console.event('subscriber_ready', host=args.host, topic=topic, nonce=token)
        connection_attempted = True
        reply = console.command(f'AT+MQTTCONN=5,"{args.host}",1883,"ml-4g-{token}","",""',
                                timeout=45, urc=r'\+MQTTURC:\s*"conn",5,\d+')
        if not re.search(r'\+MQTTURC:\s*"conn",5,0\b', reply):
            raise TestFailure('module MQTT connection failed')
        publish = f'AT+MQTTPUB=5,"{topic}",1,0,0,{len(payload)},"{payload.decode("ascii")}"'
        if len(publish.encode('ascii')) >= 600:
            raise TestFailure('publish exceeds the diagnostic AT bridge command limit')
        publish_result = console.command(publish, timeout=20,
                                         urc=r'\+MQTTURC:\s*"puback",5,\d+,\d+')
        if not matching_puback(publish_result):
            raise TestFailure('MQTT PUBACK did not match the submitted packet id')
        if not received.wait(15):
            raise TestFailure('module PUBACK seen but PC did not receive the exact test nonce')
        console.event('cellular_mqtt_verified', host=args.host, topic=topic, payload=payload.decode(),
                      payload_source=payload_source, received_envelopes=received_envelopes,
                      modem_puback=True, independent_pc_received=True, pc_published=False)
    finally:
        if connection_attempted:
            try:
                console.command('AT+MQTTDISC=5')
            except TestFailure as error:
                console.event('cleanup_error', detail=str(error))
        if encoding_changed:
            try:
                console.command(f'AT+MQTTCFG="encoding",5,{old_encoding[1]},{old_encoding[2]}')
            except TestFailure as error:
                console.event('cleanup_error', detail=str(error))
        client.disconnect()
        client.loop_stop()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--port', default='COM10')
    parser.add_argument('--host', default='broker.emqx.io')
    parser.add_argument('--network-wait', type=float, default=90)
    parser.add_argument('--sensor', action='store_true', help='upload one newly queried sensor frame instead of a test nonce')
    parser.add_argument('--sensor-rx', type=int, default=18)
    parser.add_argument('--sensor-tx', type=int, default=17)
    parser.add_argument('--expected-device')
    parser.add_argument('--sensor-wait', type=float, default=0,
                        help='retry missing sensor replies for this many seconds; never upload placeholders')
    parser.add_argument('--output', type=Path, default=Path(__file__).resolve().parents[1] / 'bench/results/cell-mqtt-test.jsonl')
    args = parser.parse_args()
    if not 0 <= args.network_wait <= 180 or not re.fullmatch(r'[A-Za-z0-9.-]{1,128}', args.host):
        parser.error('invalid network wait or broker hostname')
    if args.sensor and (not args.expected_device or {args.sensor_rx, args.sensor_tx} != {17, 18}):
        parser.error('sensor mode requires expected-device and distinct pins17/18')
    if not 0 <= args.sensor_wait <= 600:
        parser.error('sensor-wait must be between 0 and 600 seconds')
    if os.name != 'nt' and 'microsoft' in platform.release().lower() and args.port.upper().startswith('COM'):
        from board_tool import windows_path
        candidates = list(Path('/mnt/c/Users').glob('*/AppData/Local/MeterLinkBench/python312/python.exe'))
        if len(candidates) != 1:
            parser.error('Windows Python bridge not found')
        args.output.parent.mkdir(parents=True, exist_ok=True)
        command = [str(candidates[0]), '-X', 'utf8', '-u', windows_path(Path(__file__)),
                   '--port', args.port, '--host', args.host, '--network-wait', str(args.network_wait),
                   '--output', windows_path(args.output)]
        if args.sensor:
            command += ['--sensor', '--sensor-rx', str(args.sensor_rx), '--sensor-tx', str(args.sensor_tx),
                        '--expected-device', args.expected_device, '--sensor-wait', str(args.sensor_wait)]
        return subprocess.run(command, check=False).returncode
    args.output.parent.mkdir(parents=True, exist_ok=True)
    try:
        with args.output.open('a', encoding='utf-8') as log:
            port = serial.Serial(port=None, baudrate=115200, timeout=0.05, write_timeout=2)
            port.dtr = port.rts = False
            port.port = args.port
            with port:
                if args.sensor:
                    time.sleep(1)
                console = Console(port, log)
                deadline = time.monotonic() + args.sensor_wait
                while True:
                    try:
                        run(args, console)
                        break
                    except SensorUnavailable as error:
                        if time.monotonic() >= deadline:
                            raise
                        console.event('waiting_for_sensor', detail=str(error),
                                      remaining_seconds=max(0, deadline - time.monotonic()),
                                      sensor_data_published=False)
                        time.sleep(min(5, max(0, deadline - time.monotonic())))
        return 0
    except (TestFailure, OSError, serial.SerialException) as error:
        print('TEST INCOMPLETE: ' + str(error), file=sys.stderr)
        return 1


if __name__ == '__main__':
    raise SystemExit(main())
