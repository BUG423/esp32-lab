#!/usr/bin/env python3
"""Periodic, receive-only summaries of the collector's durable history."""
import argparse
from collections import Counter
from datetime import datetime, timedelta, timezone
import fcntl
import json
import os
from pathlib import Path
import shutil
import sqlite3
import tempfile
import time

from collector import readonly, sample_records, SENSOR_SCHEMA, METER_SCHEMA


def iso(us, tz=timezone.utc):
    return datetime.fromtimestamp(us / 1e6, tz).isoformat() if us is not None else None


def missing_sequence_ranges(db, device, gaps):
    """Subtract durable received ranges; pruned sample rows remain received."""
    result = []
    for gap in gaps:
        boot, first, last = gap['boot_id'], gap['first_seq'], gap['last_seq']
        cursor = first
        received = db.execute(
            'SELECT first_seq,last_seq FROM seen_ranges WHERE device_id=? AND boot_id=? '
            'AND last_seq>=? AND first_seq<=? ORDER BY first_seq',
            (device, boot, first, last))
        missing = []
        for a, b in received:
            if a > cursor:
                missing.append((cursor, min(last, a-1)))
            cursor = max(cursor, b+1)
            if cursor > last:
                break
        if cursor <= last:
            missing.append((cursor, last))
        schema = db.execute('SELECT data_schema FROM boots WHERE device_id=? AND boot_id=?',
                            (device, boot)).fetchone()
        table = 'meter_samples' if schema and schema[0] == METER_SCHEMA else 'samples'
        for a, b in missing:
            before = db.execute(f'SELECT sampled_us FROM {table} WHERE device_id=? AND boot_id=? '
                                'AND seq<? ORDER BY seq DESC LIMIT 1', (device, boot, a)).fetchone()
            after = db.execute(f'SELECT sampled_us FROM {table} WHERE device_id=? AND boot_id=? '
                               'AND seq>? ORDER BY seq LIMIT 1', (device, boot, b)).fetchone()
            result.append(dict(boot_id=boot, first_seq=a, last_seq=b, count=b-a+1,
                               observed_utc=iso(gap.get('observed_us')),
                               previous_sample_utc=iso(before[0]) if before else None,
                               next_sample_utc=iso(after[0]) if after else None))
    return result


def snapshot(directory, device, previous=None, clock=lambda: time.time_ns() // 1000):
    db = readonly(directory)
    try:
        db.execute('BEGIN')
        row = db.execute('SELECT * FROM devices WHERE device_id=?', (device,)).fetchone()
        observed = clock()
        dev = dict(row) if row else None
        meta = {r[0]: json.loads(r[1]) for r in db.execute('SELECT key,value FROM meta')}
        boots = [dict(r) for r in db.execute('SELECT * FROM boots WHERE device_id=?', (device,))]
        gaps = [dict(r) for r in db.execute(
            'SELECT * FROM gaps WHERE device_id=? AND resolved_us IS NULL', (device,))]
        missing_ranges = missing_sequence_ranges(db, device, gaps)
        event_id = db.execute('SELECT COALESCE(MAX(id),0) FROM events').fetchone()[0]
        baseline = previous if previous and previous.get('device_id') == device else None
        after = baseline['event_id'] if baseline else event_id
        event_count = db.execute(
            'SELECT COUNT(*) FROM events WHERE id>? AND (device_id=? OR device_id IS NULL)',
            (after, device)).fetchone()[0]
        events = [dict(r) for r in db.execute(
            'SELECT * FROM events WHERE id>? AND (device_id=? OR device_id IS NULL) ORDER BY id LIMIT 500',
            (after, device))]
        for e in events:
            e['details'] = json.loads(e['details'])
            e['at_utc'] = iso(e['at_us'])
        latest = sample_records(db, device=device, boot=dev['current_boot'], limit=1) if dev else []
        return dict(device_id=device, observed_us=observed, device=dev, meta=meta,
                    boots=boots, gaps=gaps, event_id=event_id, events=events,
                    latest_measurement=latest[0] if latest else None,
                    missing_sequence_ranges=missing_ranges,
                    omitted_events=max(0, event_count-len(events)))
    finally:
        db.close()


def summarize(s, previous=None):
    now, dev, meta = s['observed_us'], s['device'], s['meta']
    age = lambda stamp: (now - stamp) / 1e6 if stamp is not None else None
    heartbeat = age(meta.get('heartbeat_us'))
    connected = bool(meta.get('connection', {}).get('connected'))
    receive_age = age(dev['last_received_us']) if dev else None
    fresh_age = age(dev['last_fresh_received_us']) if dev else None
    if heartbeat is None or heartbeat > 15 or heartbeat < -5 or not connected:
        health = 'observer_unavailable'
    elif dev is None:
        health = 'device_not_seen'
    elif receive_age is None or receive_age > 30 or dev['gap_active']:
        health = 'receive_gap'
    elif fresh_age is None or fresh_age > 60 or dev['sampling_stale']:
        health = 'sampling_stale'
    else:
        health = 'receiving'
    total = sum(b['unique_samples'] for b in s['boots'])
    baseline = previous if previous and previous.get('device_id') == s['device_id'] else None
    elapsed = (now - baseline['observed_us']) / 1e6 if baseline else None
    added = total - baseline['total_unique_samples'] if baseline else None
    counter_reset = added is not None and added < 0
    if counter_reset:
        added = None
    boot = next((b for b in s['boots'] if dev and b['boot_id'] == dev['current_boot']), None)
    missing = sum(g['last_seq'] - g['first_seq'] + 1 - g['filled'] for g in s['gaps'])
    current_missing = sum(g['last_seq'] - g['first_seq'] + 1 - g['filled'] for g in s['gaps']
                          if boot and g['boot_id'] == boot['boot_id'])
    counts = dict(Counter(e['kind'] for e in s['events']))
    return dict(schema='meterlink.health.v1', device_id=s['device_id'],
        observed_us=now, observed_utc=iso(now),
        beijing_time=iso(now, timezone(timedelta(hours=8))), current_status=health,
        cloud_connected=connected, cloud_heartbeat_age_seconds=heartbeat,
        seconds_since_receive=receive_age,
        last_received_utc=iso(dev['last_received_us']) if dev else None,
        sample_age_seconds=age(dev['last_sample_us']) if dev else None,
        fresh_sample_receive_age_seconds=fresh_age,
        total_unique_samples=total, current_boot=boot,
        current_measurement_schema=boot.get('data_schema', SENSOR_SCHEMA) if boot else None,
        received_count_unit='valid_meter_cycle' if boot and boot.get('data_schema') == METER_SCHEMA else 'sensor_sample',
        latest_measurement=s.get('latest_measurement'),
        current_boot_missing_sequences=current_missing, historical_open_missing_sequences=missing,
        missing_sequence_ranges=s.get('missing_sequence_ranges', []),
        window_seconds=elapsed, new_unique_samples=added,
        received_unique_samples_per_second=added / elapsed if added is not None and elapsed and elapsed > 0 else None,
        counter_reset=counter_reset, event_id=s['event_id'], event_counts=counts, new_events=s['events'],
        omitted_events=s.get('omitted_events', 0),
        baseline_only=baseline is None,
        boot_changed=bool(baseline and boot and baseline.get('boot_id') != boot['boot_id']))


def render(r):
    labels = {'receiving': '正常接收', 'observer_unavailable': '云端观察器不可用',
              'device_not_seen': '尚未观察到设备', 'receive_gap': '设备接收空窗',
              'sampling_stale': '近期没有新鲜采样'}
    b = r.get('current_boot') or {}
    lines = [f"{r['beijing_time']} 设备 {r['device_id']}",
             f"当前状态：{labels[r['current_status']]}"]
    if r.get('error'):
        lines.append('读取错误：' + r['error'])
    else:
        lines += [f"累计唯一样本：{r['total_unique_samples']}；当前启动：{b.get('boot_id', '无')}",
                  f"本窗口新增：{r['new_unique_samples'] if not r['baseline_only'] else '首次建立基线'}；窗口秒数：{r['window_seconds']}",
                  f"当前启动未补齐序号：{r['current_boot_missing_sequences']}；全部历史未补齐序号：{r['historical_open_missing_sequences']}",
                  f"最近接收距检查：{r['seconds_since_receive']} 秒；本窗口事件：{json.dumps(r['event_counts'], ensure_ascii=False)}"]
        if r.get('current_measurement_schema') == METER_SCHEMA:
            lines.append('电表计数单位：有效读取周期；双项同一周期计1条，不计2条。')
            measurement = r.get('latest_measurement')
            if measurement:
                lines.append(f"电表 {measurement['meter_address']}：电量 {measurement['energy_kwh']} kWh；电压 {measurement['voltage_v']} V；mask={measurement['mask']}，未选项为null。")
        elif r.get('latest_measurement'):
            measurement = r['latest_measurement']
            lines.append(f"变送器原始寄存器：r0={measurement['register0']}，r1={measurement['register1']}；单位及倍率未确认。")
        for gap in r.get('missing_sequence_ranges', [])[:20]:
            lines.append(f"未收到：boot={gap['boot_id']} seq={gap['first_seq']}..{gap['last_seq']}（{gap['count']}条）；相邻已收采样UTC：{gap['previous_sample_utc']} → {gap['next_sample_utc']}。")
        if len(r.get('missing_sequence_ranges', [])) > 20:
            lines.append('其余未收到区间见同目录 latest.json 的 missing_sequence_ranges。')
    lines.append('接收空窗和新启动标识不直接证明断电原因。')
    lines.append('序号缺口也可能来自采集失败；相邻记录时间是范围边界，不是缺失样本的精确时间。')
    return '\n'.join(lines) + '\n'


def atomic(path, text):
    fd, name = tempfile.mkstemp(prefix='.' + path.name, dir=path.parent)
    try:
        with os.fdopen(fd, 'w', encoding='utf-8') as f:
            f.write(text)
            f.flush()
            os.fsync(f.fileno())
        os.replace(name, path)
    finally:
        if os.path.exists(name):
            os.unlink(name)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--data-dir', type=Path, default=Path(__file__).resolve().parent / 'data')
    ap.add_argument('--device', default='ml-84c7bb54b108')
    ap.add_argument('--report-dir', type=Path,
                    help='Separate output and baseline directory for this device')
    args = ap.parse_args(argv)
    out = args.report_dir if args.report_dir is not None else args.data_dir / 'reports'
    out.mkdir(parents=True, exist_ok=True)
    with (out / 'health.lock').open('a') as lock:
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            return 0
        state = out / 'health-state.json'
        state_error = None
        try:
            previous = json.loads(state.read_text()) if state.exists() else None
            if previous is not None and (not isinstance(previous, dict) or
                    any(k not in previous for k in ('device_id','observed_us','event_id','total_unique_samples'))):
                raise ValueError('incomplete report baseline')
        except (OSError, ValueError) as error:
            previous, state_error = None, str(error)
        try:
            r = summarize(snapshot(args.data_dir, args.device, previous), previous)
        except (sqlite3.Error, OSError, ValueError) as error:
            now = time.time_ns() // 1000
            r = dict(schema='meterlink.health.v1', device_id=args.device, observed_us=now,
                     observed_utc=iso(now), beijing_time=iso(now, timezone(timedelta(hours=8))),
                     current_status='observer_unavailable', error=str(error))
        r['disk_free_bytes'] = shutil.disk_usage(args.data_dir).free
        r['baseline_read_error'] = state_error
        r['disk_free_below_512mib'] = r['disk_free_bytes'] < 512 * 1024**2
        day = datetime.fromtimestamp(r['observed_us'] / 1e6, timezone.utc).date()
        with (out / f'{day}.jsonl').open('a', encoding='utf-8') as f:
            f.write(json.dumps(r, ensure_ascii=False) + '\n')
            f.flush()
            os.fsync(f.fileno())
        atomic(out / 'latest.json', json.dumps(r, ensure_ascii=False, indent=2) + '\n')
        atomic(out / 'latest.txt', render(r))
        if 'error' not in r:
            checkpoint = {k: r[k] for k in ('device_id', 'observed_us', 'event_id', 'total_unique_samples')}
            checkpoint['boot_id'] = (r['current_boot'] or {}).get('boot_id')
            atomic(state, json.dumps(checkpoint) + '\n')
        for path in out.glob('????-??-??.jsonl'):
            try:
                expired = datetime.strptime(path.stem, '%Y-%m-%d').date() < day - timedelta(days=30)
            except ValueError:
                continue
            if expired:
                path.unlink()
        print(render(r), flush=True)
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
