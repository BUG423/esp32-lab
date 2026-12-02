"""Bounded, read-only views of MeterLink's existing durable collector history."""
import json
import os
from pathlib import Path
import sqlite3
import statistics
import sys
import time

sys.path.insert(0, os.environ.get('METERLINK_COLLECTOR_SOURCE', str(Path(__file__).resolve().parents[1] / 'cloud_collector')))
from health_report import missing_sequence_ranges

METER_SCHEMA = 'meterlink.meter_batch.v1'
LABELS = {'ml-b81f3fc62e74': '温湿度采集板', 'ml-84c7bb54b108': '红外电表采集板'}
GAP_EVENTS = ('device_receive_gap', 'device_receive_resumed', 'device_sampling_stale',
              'device_sampling_current', 'collector_disconnected', 'collector_connected',
              'collector_connect_failed', 'observer_blind_interval')
BOOT_EVENTS = ('device_boot_seen', 'device_boot_current')


class DashboardData:
    def __init__(self, database, clock=lambda: time.time_ns() // 1000, annotations=None):
        self.database = Path(database)
        self.clock = clock
        self.annotations = Path(annotations) if annotations else Path(__file__).resolve().parent / '.local/annotations.json'

    def connect(self):
        db = sqlite3.connect(self.database.resolve().as_uri() + '?mode=ro', uri=True, timeout=3)
        db.row_factory = sqlite3.Row
        db.execute('PRAGMA query_only=ON')
        deadline = time.monotonic() + 5
        db.set_progress_handler(lambda: time.monotonic() > deadline, 10000)
        return db

    def snapshot(self, device=None, window=900, history=False, event_filter='important'):
        if window not in (300, 900, 3600):
            raise ValueError('window must be 300, 900, or 3600 seconds')
        if event_filter not in ('important', 'all', 'gap', 'boot'):
            raise ValueError('unknown event filter')
        # A new repository instance is used per HTTP request; deadlines are not shared.
        self.query_deadline = time.monotonic() + 5
        db = self.connect()
        try:
            db.execute('BEGIN')
            now = self.clock()
            meta = {r[0]: json.loads(r[1]) for r in db.execute('SELECT key,value FROM meta')}
            heartbeat = meta.get('heartbeat_us')
            heartbeat_age = (now - heartbeat) / 1e6 if heartbeat else None
            observer_ok = (heartbeat_age is not None and -5 <= heartbeat_age <= 15
                           and bool(meta.get('connection', {}).get('connected')))
            devices = []
            for row in db.execute('SELECT * FROM devices ORDER BY device_id'):
                item = dict(row)
                item['label'] = LABELS.get(row['device_id'], '采集设备')
                age = (now - row['last_received_us']) / 1e6 if row['last_received_us'] else None
                fresh_age = (now - row['last_fresh_received_us']) / 1e6 if row['last_fresh_received_us'] else None
                state = ('observer_unavailable' if not observer_ok else
                         'receive_gap' if age is None or age > 30 or row['gap_active'] else
                         'sampling_stale' if fresh_age is None or fresh_age > 60 or row['sampling_stale'] else
                         'receiving')
                item.update(health=state, receive_age_seconds=age, fresh_age_seconds=fresh_age)
                devices.append(item)
            if not devices:
                return {'server_us': now, 'devices': [], 'selected': None,
                        'observer': {'healthy': observer_ok, 'heartbeat_age_seconds': heartbeat_age}}
            if device is None:
                candidates = [d for d in devices if d['health'] == 'receiving'] or devices
                device = max(candidates, key=lambda d: d['last_received_us'] or 0)['device_id']
            selected = next((d.copy() for d in devices if d['device_id'] == device), None)
            if selected is None:
                raise ValueError('unknown device')
            boots = [dict(r) for r in db.execute('SELECT * FROM boots WHERE device_id=? ORDER BY last_received_us DESC', (device,))]
            boot = next((b for b in boots if b['boot_id'] == selected['current_boot']), None)
            if boot is None:
                raise ValueError('current boot not found')
            meter = boot['data_schema'] == METER_SCHEMA
            table = 'meter_samples' if meter else 'samples'
            recent = [dict(r) for r in db.execute(
                f'SELECT * FROM {table} WHERE device_id=? AND boot_id=? ORDER BY seq DESC LIMIT 1200',
                (device, boot['boot_id']))]
            if meter:
                for r in recent:
                    r['energy_kwh'] = r['energy_raw'] / 100 if r['energy_raw'] is not None else None
                    r['voltage_v'] = r['voltage_raw'] / 10 if r['voltage_raw'] is not None else None
            latest = recent[0] if recent else None
            rate_rows = recent
            sampling_config = None
            if meter and latest:
                keys = ('period_ms', 'gap_ms', 'mask')
                sampling_config = {key: latest[key] for key in keys}
                rate_rows = []
                for row in recent:
                    if any(row[key] != sampling_config[key] for key in keys):
                        break
                    rate_rows.append(row)
            span = rate_rows[0]['sampled_us'] - rate_rows[-1]['sampled_us'] if len(rate_rows) > 1 else 0
            rate = (len(rate_rows) - 1) * 1e6 / span if span > 0 else None
            intervals = [(a['sampled_us'] - b['sampled_us']) / 1000 for a, b in zip(rate_rows, rate_rows[1:])
                         if a['seq'] == b['seq'] + 1 and a['sampled_us'] > b['sampled_us']]
            gaps = [dict(r) for r in db.execute('SELECT * FROM gaps WHERE device_id=? AND resolved_us IS NULL', (device,))]
            missing = missing_sequence_ranges(db, device, gaps)
            current_missing = sum(r['count'] for r in missing if r['boot_id'] == boot['boot_id'])
            batches = [r[0] for r in db.execute(
                'SELECT received_us FROM messages WHERE received_us BETWEEN ? AND ? AND device_id=? AND boot_id=? '
                'AND valid=1 AND retained=0 ORDER BY received_us DESC LIMIT 120',
                ((selected['last_received_us'] or now) - 120_000_000, selected['last_received_us'] or now, device, boot['boot_id']))]
            batch_intervals = [(a - b) / 1000 for a, b in zip(batches, batches[1:]) if a > b]
            end = latest['sampled_us'] if history and latest else now
            start = end - window * 1_000_000
            bucket = max(1, (window + 359) // 360) * 1_000_000
            columns = ('energy_raw*0.01', 'voltage_raw*0.1') if meter else ('register0', 'register1')
            # Current deployments produce at most ~20 groups/s. Limit each
            # query to 100,000 sequence positions (>one hour at that rate),
            # preserving rows even when network clock corrections reorder UTC.
            low = max(boot['first_seq'], boot['max_seq'] - 99_999)
            series = []
            sql = (f'SELECT CAST(sampled_us / ? AS INTEGER) AS bucket, MIN(sampled_us) AS t_us, COUNT(*) AS n,'
                   f' AVG({columns[0]}) AS v0, MIN({columns[0]}) AS min0, MAX({columns[0]}) AS max0,'
                   f' AVG({columns[1]}) AS v1, MIN({columns[1]}) AS min1, MAX({columns[1]}) AS max1'
                   f' FROM {table} WHERE device_id=? AND boot_id=? AND seq>=? AND sampled_us BETWEEN ? AND ?'
                   ' GROUP BY bucket ORDER BY bucket LIMIT 400')
            for r in db.execute(sql, (bucket, device, boot['boot_id'], low, start, end)):
                series.append(dict(r))
            events = []
            condition, parameters = '(device_id=? OR device_id IS NULL)', [device]
            if event_filter == 'important':
                condition += " AND kind!='retention_pruned'"
            elif event_filter in ('gap', 'boot'):
                kinds = GAP_EVENTS if event_filter == 'gap' else BOOT_EVENTS
                condition += ' AND kind IN (' + ','.join('?' for _ in kinds) + ')'
                parameters.extend(kinds)
            for r in db.execute('SELECT * FROM events WHERE ' + condition + ' ORDER BY id DESC LIMIT 70', parameters):
                event = dict(r)
                event['details'] = json.loads(event['details'])
                events.append(event)
            outage = None
            if selected['gap_active'] and selected['gap_started_us']:
                outage = dict(start_us=selected['gap_started_us'], end_us=None, ongoing=True)
            else:
                resumed = db.execute("SELECT at_us,details FROM events WHERE device_id=? AND kind='device_receive_resumed' ORDER BY id DESC LIMIT 1", (device,)).fetchone()
                if resumed:
                    details = json.loads(resumed['details'])
                    began = details.get('gap_started_us')
                    if isinstance(began, int) and 0 < began <= resumed['at_us']:
                        outage = dict(start_us=began, end_us=resumed['at_us'], ongoing=False)
            if outage:
                outage['duration_seconds'] = ((outage['end_us'] or now) - outage['start_us']) / 1e6
                outage['user_confirmation'] = None
                try:
                    annotations = json.loads(self.annotations.read_text())
                except (OSError, ValueError):
                    annotations = []
                if isinstance(annotations, list):
                    for entry in annotations:
                        if (isinstance(entry, dict) and entry.get('device_id') == device
                                and entry.get('start_us') == outage['start_us']
                                and entry.get('end_us') == outage['end_us']
                                and entry.get('source') == 'user_confirmation'):
                            outage['user_confirmation'] = entry
            storage = None
            if db.execute("SELECT 1 FROM sqlite_master WHERE type='table' AND name='device_status'").fetchone():
                row = db.execute('SELECT received_us,payload FROM device_status WHERE device_id=?',(device,)).fetchone()
                if row:
                    storage = json.loads(row['payload'])
                    storage['received_us'] = row['received_us']
                    storage['age_seconds'] = (now-row['received_us'])/1e6
                    storage['stale'] = storage['age_seconds'] > 90 or storage.get('boot_id') != selected['current_boot']
                    storage['untimed_saved'] = db.execute('SELECT COALESCE(SUM(unique_samples),0) FROM boots WHERE device_id=? AND data_schema=?',(device,'meterlink.meter_untimed.v1')).fetchone()[0]
            selected.update(storage=storage, kind='meter' if meter else 'sensor', boot=boot, latest=latest,
                            sampling_hz=rate, sampling_period_ms=statistics.median(intervals) if intervals else None,
                            batch_interval_ms=statistics.median(batch_intervals) if batch_intervals else None,
                            total_received=sum(b['unique_samples'] for b in boots),
                            current_missing=current_missing,
                            historical_missing=sum(r['count'] for r in missing if r['boot_id'] != boot['boot_id']),
                            boot_count=len(boots), latest_outage=outage,
                            sampling_config=sampling_config, sampling_window_samples=len(rate_rows))
            return dict(server_us=now, observer={'healthy': observer_ok, 'heartbeat_age_seconds': heartbeat_age},
                        devices=devices, selected=selected, samples=recent[:12], boots=boots[:20],
                        series=series, window={'start_us': start, 'end_us': end, 'seconds': window,
                                             'bucket_us': bucket, 'historical': bool(history), 'boot_id': boot['boot_id']},
                        events=events, event_filter=event_filter,
                        missing_ranges=missing[:100], missing_ranges_total=len(missing))
        finally:
            db.close()
