#!/usr/bin/env python3
"""Continuously poll QY-IRA001, print alerts, and forward durable events to MQTT."""
from __future__ import annotations

import argparse
from datetime import datetime
import json
import math
import os
from pathlib import Path
import platform
import signal
import sqlite3
import subprocess
import struct
import sys
import threading
import time
import uuid

import paho.mqtt.client as mqtt
import serial

sys.path.insert(0, str(Path(__file__).resolve().parent))
from ir_meter_protocol import request as dlt_request, response as dlt_response
from qyira_probe import with_modbus_crc
from rs485_sensor_probe import find_response


class Outbox:
    """Keep events until the broker has acknowledged their QoS 1 publication."""
    def __init__(self, path):
        self.lock = threading.Lock()
        self.db = sqlite3.connect(path, check_same_thread=False)
        self.db.execute('PRAGMA journal_mode=WAL')
        self.db.execute('CREATE TABLE IF NOT EXISTS pending (id INTEGER PRIMARY KEY, payload TEXT NOT NULL)')
        self.db.commit()

    def put(self, event):
        payload = json.dumps(event, ensure_ascii=False, separators=(',', ':'), allow_nan=False)
        with self.lock:
            self.db.execute('INSERT INTO pending(payload) VALUES (?)', (payload,))
            self.db.commit()

    def first(self):
        with self.lock:
            return self.db.execute('SELECT id,payload FROM pending ORDER BY id LIMIT 1').fetchone()

    def acknowledge(self, row_id):
        with self.lock:
            self.db.execute('DELETE FROM pending WHERE id=?', (row_id,))
            self.db.commit()

    def count(self):
        with self.lock:
            return self.db.execute('SELECT COUNT(*) FROM pending').fetchone()[0]

    def close(self):
        self.db.close()


class Monitor:
    def __init__(self, args):
        self.args = args
        self.run_id = uuid.uuid4().hex[:12]
        self.sequence = 0
        self.stopped = threading.Event()
        self.connected = threading.Event()
        self.io_lock = threading.RLock()
        self.output = (args.state_dir / 'events.jsonl').open('a', encoding='utf-8')
        self.console = (args.state_dir / 'live.log').open('a', encoding='utf-8')
        self.outbox = Outbox(args.state_dir / 'outbox.sqlite3')
        self.state = {'pid': os.getpid(), 'run_id': self.run_id, 'port': args.port,
                      'broker': f'{args.host}:{args.mqtt_port}', 'topic': args.topic,
                      'mqtt_connected': False, 'mqtt_acked': 0, 'cycles': 0,
                      'meter_address': args.address, 'last_meter_reading': None}
        self.last_cache = None
        self.last_alert = {}
        self.topic = args.topic
        self.client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2, client_id=f'ml-ir-{self.run_id}')
        self.client.on_connect = self.on_connect
        self.client.on_connect_fail = self.on_connect_fail
        self.client.on_disconnect = self.on_disconnect
        self.client.connect_timeout = 6
        self.client.reconnect_delay_set(2, 30)
        self.client.max_queued_messages_set(1)
        self.client.max_inflight_messages_set(1)

    def log(self, text, alert=False):
        now = datetime.now().astimezone().strftime('%H:%M:%S')
        line = f'[{now}] {text}'
        with self.io_lock:
            print(line, flush=True)
            self.console.write(line + '\n')
            self.console.flush()
        if alert:
            print('\a', end='', flush=True)
            if os.name == 'nt':
                import ctypes
                import winsound
                ctypes.windll.kernel32.SetConsoleTitleW('MeterLink !!! ' + text[:100])
                winsound.MessageBeep(winsound.MB_ICONEXCLAMATION)

    def alert(self, key, text, interval=30):
        now = time.monotonic()
        if now - self.last_alert.get(key, -1e9) >= interval:
            self.log('=' * 68)
            self.log('!!! ' + text + ' !!!', alert=True)
            self.log('=' * 68)
            self.last_alert[key] = now

    def snapshot(self):
        with self.io_lock:
            self.state['updated_at'] = datetime.now().astimezone().isoformat()
            self.state['pending_uploads'] = self.outbox.count()
            target = self.args.state_dir / 'status.json'
            temporary = target.with_suffix('.tmp')
            temporary.write_text(json.dumps(self.state, ensure_ascii=False, indent=2), encoding='utf-8')
            temporary.replace(target)

    def emit(self, event, **details):
        with self.io_lock:
            self.sequence += 1
            record = {'schema': 'meterlink.ir.v1', 'event_id': f'{self.run_id}-{self.sequence}',
                      'device_id': self.args.device, 'timestamp': datetime.now().astimezone().isoformat(),
                      'event': event, 'meter_reading_valid': False, **details}
            self.outbox.put(record)
            self.output.write(json.dumps(record, ensure_ascii=False, allow_nan=False) + '\n')
            self.output.flush()
            self.state['last_event'] = record
            self.snapshot()
            return record

    def on_connect(self, client, userdata, flags, reason, properties):
        if reason.is_failure:
            self.log(f'MQTT 连接被拒绝: {reason}；本地继续保存')
            return
        self.connected.set()
        with self.io_lock:
            self.state['mqtt_connected'] = True
        self.log(f'MQTT 已连接 {self.args.host}:{self.args.mqtt_port}；话题 {self.topic}')

    def on_connect_fail(self, client, userdata):
        self.log('MQTT 连接失败，自动重试；采集继续，本地待传队列保留')

    def on_disconnect(self, client, userdata, flags, reason, properties):
        self.connected.clear()
        with self.io_lock:
            self.state['mqtt_connected'] = False
        if not self.stopped.is_set():
            self.log(f'MQTT 已断开 ({reason})，自动重连')

    def upload(self):
        pending = None
        while not self.stopped.wait(0.1):
            if not self.connected.is_set():
                continue
            row = self.outbox.first()
            if row is None:
                continue
            if pending is None:
                info = self.client.publish(self.topic, row[1], qos=1, retain=False)
                if info.rc not in (mqtt.MQTT_ERR_SUCCESS, mqtt.MQTT_ERR_NO_CONN):
                    self.log(f'MQTT publish暂未入队: {info.rc}')
                    self.stopped.wait(1)
                    continue
                # Paho retains QoS 1 messages across its automatic reconnects.
                # Keep the same message object to await the actual PUBACK.
                pending = (row[0], info)
            try:
                pending[1].wait_for_publish(timeout=0.5)
                published = pending[1].is_published()
            except (RuntimeError, ValueError):
                pending = None
                self.stopped.wait(1)
                continue
            if published:
                self.outbox.acknowledge(pending[0])
                with self.io_lock:
                    self.state['mqtt_acked'] += 1
                    self.state['last_mqtt_ack_at'] = datetime.now().astimezone().isoformat()
                self.log(f'MQTT PUBACK 已确认；累计 {self.state["mqtt_acked"]} 条，待传 {self.outbox.count()} 条')
                pending = None

    def exchange(self, port, request, parser):
        port.reset_input_buffer()
        self.stopped.wait(0.01)
        port.write(request)
        port.flush()
        self.log('TX ' + request.hex(' ').upper())
        deadline = time.monotonic() + self.args.timeout
        raw = bytearray()
        reply = None
        while time.monotonic() < deadline and not self.stopped.is_set():
            part = port.read(512)
            if part:
                raw.extend(part)
                reply = parser(bytes(raw))
                if reply or len(raw) >= 4096:
                    break
        if raw:
            self.log('RX ' + raw.hex(' ').upper())
            if not self.state.get('received_any_bytes'):
                self.state['received_any_bytes'] = True
                self.alert('any_bytes', '收到串口数据，正在校验协议', interval=0)
        return bytes(raw), reply

    def read_cache(self, port):
        body = bytes([self.args.slave, 3, self.args.register >> 8, self.args.register & 255, 0, 2])
        request = with_modbus_crc(body)
        raw, reply = self.exchange(port, request,
                                   lambda data: find_response(data, self.args.slave, 3, 2, request))
        if reply and reply['status'] == 'data_response':
            registers = reply['registers']
            packed = struct.pack('>HH', *registers)
            candidate = struct.unpack('>f', packed)[0]
            candidate = candidate if math.isfinite(candidate) else None
            changed = self.last_cache is not None and self.last_cache != registers
            self.log(f'抄表头 Modbus 正常回复: 寄存器{self.args.register}={registers}；红外采集时间未知')
            if candidate is not None:
                self.log(f'按厂家float格式解析候选值={candidate:.6g}；数据项、类型设置和新鲜度待确认')
            if changed:
                self.alert('cache_change', f'抄表头缓存值变化 {self.last_cache} -> {registers}；需核对表号和数据映射', interval=0)
            elif self.last_cache is None:
                self.alert('head_reply', f'抄表头已回复，原始寄存器 {registers}；尚未确认电表读数', interval=0)
            self.last_cache = registers
            self.emit('head_cache_changed' if changed else 'head_cache', transport='modbus_rtu',
                      request_hex=request.hex(' ').upper(), raw_hex=raw.hex(' ').upper(),
                      slave=self.args.slave, start_register=self.args.register, registers=registers,
                      float32_be_candidate=candidate,
                      freshness='unknown', mapping='unconfirmed', protocol_frame_valid=True)
        else:
            status = reply['status'] if reply else 'unvalidated_bytes' if raw else 'timeout'
            self.log(f'抄表头 Modbus: {status}')
            self.emit('head_query', status=status, raw_hex=raw.hex(' ').upper(), response=reply)

    def read_meter(self, port, kind):
        address = self.state['meter_address']
        request = dlt_request(kind, address, getattr(self.args, 'wake_bytes', 4))
        raw, reply = self.exchange(port, request, lambda data: dlt_response(data, kind, address))
        if reply:
            self.state['meter_address'] = reply['meter_address']
            if reply['status'] in ('meter_energy', 'meter_measurement'):
                self.state['last_meter_reading'] = reply
                value = f'{reply["label"]} {reply["value"]:.2f} {reply["unit"]}'
                self.alert('meter_reading_' + reply['name'], f'有效电表读数！表号 {reply["meter_address"]} {value}')
                self.log(f'电表读数 {reply["meter_address"]}: {value} ({reply["protocol"]})')
            elif reply['status'] == 'meter_address':
                self.alert('meter_address', f'电表有效回复！读到表号 {reply["meter_address"]}', interval=0)
            else:
                self.alert('meter_exception', f'电表返回协议异常，错误位 {reply["error_bits"]}')
            self.emit(reply['status'], request_hex=request.hex(' ').upper(), **reply)
            return reply['status'] in ('meter_energy', 'meter_measurement')
        self.log(f'DL/T645 {kind}: ' + ('收到字节但未通过应答校验' if raw else '等待超时，暂无电表回复'))
        self.emit('meter_query', operation=kind, status='unvalidated_bytes' if raw else 'timeout',
                  request_hex=request.hex(' ').upper(), raw_hex=raw.hex(' ').upper())
        return False

    def run(self):
        self.client.connect_async(self.args.host, self.args.mqtt_port, keepalive=30)
        self.client.loop_start()
        worker = threading.Thread(target=self.upload, name='mqtt-outbox')
        worker.start()
        deadline = time.monotonic() + self.args.duration if self.args.duration else None
        self.log(f'持续只读采集启动: {self.args.port} {self.args.baud} 8N1；模式 {self.args.mode}')
        self.log(f'日志 {self.args.state_dir / "live.log"}；关闭窗口或 Ctrl+C 停止')
        self.emit('watch_started', mode=self.args.mode, baud=self.args.baud,
                  protocol=self.args.protocol, wake_bytes=self.args.wake_bytes,
                  response_timeout=self.args.timeout, diagnostic=self.args.diagnostic)
        try:
            while not self.stopped.is_set():
                if (self.args.state_dir / 'stop.request').exists() or (deadline and time.monotonic() >= deadline):
                    break
                try:
                    with serial.Serial(self.args.port, self.args.baud, timeout=0.05, write_timeout=2) as port:
                        self.log(f'串口 {self.args.port} 已打开')
                        while not self.stopped.is_set():
                            if (self.args.state_dir / 'stop.request').exists() or (deadline and time.monotonic() >= deadline):
                                return
                            cycle_start = time.monotonic()
                            self.state['cycles'] += 1
                            self.log(f'----- 第 {self.state["cycles"]} 轮查询 -----')
                            if self.args.mode in ('auto', 'modbus'):
                                self.read_cache(port)
                            if self.args.mode in ('auto', 'transparent') and not self.stopped.is_set():
                                if not self.state['meter_address'] and self.args.protocol != '1997':
                                    self.read_meter(port, 'address')
                                success = False
                                if self.args.protocol != '1997':
                                    success = self.read_meter(port, 'energy_2007')
                                    if self.args.diagnostic:
                                        self.read_meter(port, 'energy_total_2007')
                                        self.read_meter(port, 'voltage_a_2007')
                                if self.args.protocol == '1997' or (self.args.protocol == 'auto' and not success):
                                    self.read_meter(port, 'energy_1997')
                            self.snapshot()
                            self.stopped.wait(max(0.1, self.args.interval - (time.monotonic() - cycle_start)))
                except (serial.SerialException, OSError) as error:
                    self.log(f'串口错误: {error}；3秒后重新打开')
                    self.emit('serial_error', error=str(error))
                    self.stopped.wait(3)
        finally:
            self.emit('watch_stopped')
            # Give a live broker a short opportunity to ACK the final events.
            end = time.monotonic() + 2
            while self.connected.is_set() and self.outbox.count() and time.monotonic() < end:
                time.sleep(0.05)
            self.stopped.set()
            worker.join(timeout=3)
            self.client.disconnect()
            self.client.loop_stop()
            self.state['running'] = False
            self.snapshot()
            self.log('采集已停止；未确认上传的事件保留在本地，下次启动继续发送')
            self.outbox.close()
            self.output.close()
            self.console.close()


def arguments():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--port', default='COM9')
    parser.add_argument('--baud', type=int, default=115200)
    parser.add_argument('--slave', type=int, default=1)
    parser.add_argument('--register', type=int, default=1000)
    parser.add_argument('--mode', choices=['auto', 'modbus', 'transparent'], default='auto')
    parser.add_argument('--address', help='12-digit meter address, if known')
    parser.add_argument('--protocol', choices=['auto', '2007', '1997'], default='auto')
    parser.add_argument('--diagnostic', action='store_true', help='also read 2007 combined energy and voltage')
    parser.add_argument('--wake-bytes', type=int, default=4, help='FE prefix length; 4 is standard, up to 32 for comparison')
    parser.add_argument('--interval', type=float, default=5)
    parser.add_argument('--timeout', type=float, default=2)
    parser.add_argument('--duration', type=float, default=0, help='0 means run until stopped')
    parser.add_argument('--host', default='broker.emqx.io')
    parser.add_argument('--mqtt-port', type=int, default=1883)
    parser.add_argument('--device', default='qyira001-usb-bench')
    parser.add_argument('--topic', default='meterlink/ir/qyira001-usb-bench/telemetry')
    # Windows byte-range locks and SQLite WAL require a native local filesystem;
    # the source tree can reside under the WSL UNC share.
    default_state = (Path(os.environ['LOCALAPPDATA']) / 'MeterLinkBench/ir-live' if os.name == 'nt'
                     else Path(__file__).resolve().parents[1] / 'bench/results/ir-live')
    parser.add_argument('--state-dir', type=Path, default=default_state)
    parser.add_argument('--launch', action='store_true', help='start a persistent visible Windows console')
    parser.add_argument('--stop', action='store_true', help='ask the running monitor to stop and release the port')
    args = parser.parse_args()
    if (not 1 <= args.slave <= 247 or not 0 <= args.register <= 65534 or
            not 1 <= args.interval <= 3600 or not 0.2 <= args.timeout <= 15 or args.duration < 0 or
            not 1200 <= args.baud <= 460800 or not 1 <= args.mqtt_port <= 65535 or
            not 4 <= args.wake_bytes <= 32 or (args.protocol == '1997' and args.diagnostic)):
        parser.error('invalid serial, timeout or interval parameter')
    if args.address and (len(args.address) != 12 or any(char not in '0123456789' for char in args.address)):
        parser.error('meter address must contain exactly 12 decimal digits, including leading zeroes')
    if not args.topic or any(char in args.topic for char in '+#\x00'):
        parser.error('publish topic must be a nonempty literal topic')
    return args


def main():
    args = arguments()
    args.state_dir = args.state_dir.resolve()
    args.state_dir.mkdir(parents=True, exist_ok=True)
    # The entire monitor runs natively on Windows, including MQTT and sounds.
    if os.name != 'nt' and 'microsoft' in platform.release().lower() and args.port.upper().startswith('COM'):
        from board_tool import windows_path
        candidates = list(Path('/mnt/c/Users').glob('*/AppData/Local/MeterLinkBench/python312/python.exe'))
        if len(candidates) != 1:
            raise RuntimeError('Windows Python bridge not found')
        forwarded = sys.argv[1:]
        if '--state-dir' in forwarded:
            index = forwarded.index('--state-dir')
            forwarded[index + 1] = windows_path(args.state_dir)
        return subprocess.run([str(candidates[0]), '-X', 'utf8', '-u', windows_path(Path(__file__)), *forwarded], check=False).returncode
    if args.stop:
        (args.state_dir / 'stop.request').write_text('stop\n', encoding='utf-8')
        print('已请求停止，当前查询结束后释放串口。', flush=True)
        return 0
    if args.launch:
        if os.name != 'nt':
            raise RuntimeError('--launch requires Windows; otherwise run in a terminal')
        child = subprocess.Popen([sys.executable, '-X', 'utf8', '-u', str(Path(__file__).resolve()),
                                  *(value for value in sys.argv[1:] if value != '--launch')],
                                 creationflags=subprocess.CREATE_NEW_CONSOLE)
        print(f'实时采集窗口已启动，Windows PID={child.pid}；日志={args.state_dir / "live.log"}', flush=True)
        return 0
    # OS file locking prevents a second watcher from sharing the same state or COM port.
    lock = (args.state_dir / 'watch.lock').open('a+b')
    try:
        lock.seek(0)
        if os.name == 'nt':
            import msvcrt
            if lock.read(1) == b'':
                lock.write(b'1'); lock.flush()
            lock.seek(0)
            msvcrt.locking(lock.fileno(), msvcrt.LK_NBLCK, 1)
        else:
            import fcntl
            fcntl.flock(lock.fileno(), fcntl.LOCK_EX | fcntl.LOCK_NB)
    except OSError as error:
        lock.close()
        print(f'无法取得采集锁: {error}。请检查已有实例及运行目录是否支持文件锁。', file=sys.stderr)
        return 2
    monitor = None
    try:
        (args.state_dir / 'stop.request').unlink(missing_ok=True)
        monitor = Monitor(args)
        monitor.state['running'] = True
        for event in (signal.SIGINT, signal.SIGTERM):
            signal.signal(event, lambda signum, frame: monitor.stopped.set())
        monitor.run()
        return 0
    finally:
        lock.close()


if __name__ == '__main__':
    raise SystemExit(main())
