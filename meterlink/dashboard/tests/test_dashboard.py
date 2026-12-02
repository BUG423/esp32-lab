import json
from pathlib import Path
import sqlite3
import sys
import tempfile
import threading
import unittest
from unittest.mock import patch
from urllib.error import HTTPError
from urllib.request import Request, urlopen

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from data import DashboardData
from server import Server
from collector import SCHEMA

DEVICE = 'ml-b81f3fc62e74'
METER = 'ml-84c7bb54b108'
NOW = 1_795_760_000_000_000
TOKEN = 'test-read-only-key-' + 'x' * 32


class DashboardTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.path = Path(self.tmp.name) / 'history.sqlite3'
        self.db = sqlite3.connect(self.path)
        self.db.executescript(SCHEMA)
        for key, value in [('heartbeat_us', NOW), ('connection', {'connected': True})]:
            self.db.execute('INSERT INTO meta VALUES(?,?)', (key, json.dumps(value)))
        self.db.execute('INSERT INTO devices VALUES(?,?,?,?,?,?,?,?,?)', (DEVICE, 'new', NOW-100_000_000, NOW-1_000_000, NOW-2_000_000, NOW-1_000_000, 0, None, 0))
        self.db.execute('INSERT INTO devices VALUES(?,?,?,?,?,?,?,?,?)', (METER, 'meter', NOW-200_000_000, NOW-100_000_000, NOW-101_000_000, NOW-100_000_000, 1, NOW-100_000_000, 0))
        self.db.execute('INSERT INTO boots VALUES(?,?,?,?,?,?,?,?,?,?)', (DEVICE, 'new', NOW-100_000_000, NOW-1_000_000, 1, 10, 9, 0, 1, 'meterlink.batch.v1'))
        self.db.execute('INSERT INTO boots VALUES(?,?,?,?,?,?,?,?,?,?)', (DEVICE, 'old', NOW-200_000_000, NOW-150_000_000, 1, 5, 5, 0, 1, 'meterlink.batch.v1'))
        self.db.execute('INSERT INTO boots VALUES(?,?,?,?,?,?,?,?,?,?)', (METER, 'meter', NOW-200_000_000, NOW-100_000_000, 1, 1, 1, 0, 1, 'meterlink.meter_batch.v1'))
        # Received sequence 4 and 6 have had their detail rows pruned. They are
        # still received; only sequence 5 is absent in the persistent evidence.
        for seq in [1, 2, 3, 7, 8, 9, 10]:
            sampled = NOW-3_000_000+seq*51_000
            if seq == 9:
                sampled += 70_000  # A UTC correction reorders two adjacent rows.
            self.db.execute('INSERT INTO samples VALUES(?,?,?,?,?,?,?,?,?,?)',
                            (DEVICE, 'new', seq, sampled, NOW-1_000_000, 200+seq, 400, 2_000_000, '4g_ntp', 1))
        for a, b in [(1, 4), (6, 10)]:
            self.db.execute('INSERT INTO seen_ranges VALUES(?,?,?,?)', (DEVICE, 'new', a, b))
        self.db.execute('INSERT INTO seen_ranges VALUES(?,?,?,?)', (DEVICE, 'old', 1, 5))
        self.db.execute('INSERT INTO gaps VALUES(?,?,?,?,?,?,?,?)', (1, DEVICE, 'new', 4, 6, NOW-20_000_000, 2, None))
        self.db.execute('INSERT INTO gaps VALUES(?,?,?,?,?,?,?,?)', (2, DEVICE, 'old', 2, 3, NOW-100_000_000, 0, None))
        self.db.execute('INSERT INTO meter_samples VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)',
                        (METER, 'meter', 1, NOW-101_000_000, NOW-100_000_000, 3, 3000, 0, 1234, 2201, 2000, 1000,
                         NOW-101_002_000, NOW-101_001_000, 3000, '001303000002', 'DL/T645-2007', 'direct_ir', 2_000_000, '4g_ntp', 2))
        self.db.execute('INSERT INTO seen_ranges VALUES(?,?,?,?)', (METER, 'meter', 1, 1))
        self.db.execute('INSERT INTO events VALUES(?,?,?,?,?,?)', (1, NOW-5_000_000, 'device_receive_resumed', DEVICE, 'new', json.dumps({'gap_started_us': NOW-50_000_000})))
        self.db.commit()
        self.data = DashboardData(self.path, clock=lambda: NOW)

    def tearDown(self):
        self.db.close()
        self.tmp.cleanup()

    def test_pruned_or_filled_rows_are_not_false_missing_sequences(self):
        x = self.data.snapshot(DEVICE)
        self.assertEqual(x['selected']['current_missing'], 1)
        self.assertEqual(x['selected']['historical_missing'], 0)
        self.assertEqual([(r['first_seq'], r['last_seq']) for r in x['missing_ranges']], [(5, 5)])
        self.assertEqual(x['selected']['latest']['register0'], 210)

    def test_time_reordering_does_not_hide_real_chart_samples(self):
        x = self.data.snapshot(DEVICE)
        self.assertEqual(sum(p['n'] for p in x['series']), 7)
        self.assertEqual(x['selected']['health'], 'receiving')

    def test_entire_fifteen_minute_window_survives_chart_aggregation(self):
        self.db.execute('DELETE FROM samples')
        for seq in range(1, 451):
            self.db.execute('INSERT INTO samples VALUES(?,?,?,?,?,?,?,?,?,?)',
                            (DEVICE, 'new', seq, NOW-900_000_000+seq*2_000_000,
                             NOW-1_000_000, seq, 400, 2_000_000, '4g_ntp', 1))
        self.db.execute('UPDATE boots SET max_seq=450,unique_samples=450 WHERE boot_id=?', ('new',))
        self.db.commit()
        x = self.data.snapshot(DEVICE, window=900)
        self.assertEqual(sum(p['n'] for p in x['series']), 450)
        self.assertLessEqual(len(x['series']), 400)
        self.assertEqual(x['series'][-1]['max0'], 450)

    def test_old_meter_is_historical_and_values_keep_their_actual_units(self):
        self.db.execute('UPDATE devices SET last_received_us=?,last_sample_us=?,last_fresh_received_us=? WHERE device_id=?',
                        (NOW-7_200_000_000, NOW-7_201_000_000, NOW-7_200_000_000, METER))
        self.db.execute('UPDATE meter_samples SET sampled_us=? WHERE device_id=?', (NOW-7_201_000_000, METER))
        self.db.commit()
        live = self.data.snapshot(METER)
        self.assertEqual(live['selected']['health'], 'receive_gap')
        self.assertEqual(live['series'], [])
        old = self.data.snapshot(METER, history=True)
        self.assertTrue(old['window']['historical'])
        self.assertEqual(old['selected']['latest']['energy_kwh'], 12.34)
        self.assertEqual(old['selected']['latest']['voltage_v'], 220.1)
        self.assertEqual(sum(p['n'] for p in old['series']), 1)

    def test_observer_failure_is_not_attributed_to_device(self):
        self.db.execute('UPDATE meta SET value=? WHERE key=?', (json.dumps({'connected': False}), 'connection'))
        self.db.commit()
        x = self.data.snapshot(DEVICE)
        self.assertTrue(all(d['health'] == 'observer_unavailable' for d in x['devices']))

    def test_meter_rate_uses_current_configuration_after_speed_tests(self):
        original = self.db.execute('SELECT * FROM meter_samples WHERE device_id=?', (METER,)).fetchone()
        for seq, seconds, mask, period in [(2, 100, 1, 1000), (3, 99, 1, 1000),
                                          (4, 96, 3, 3000), (5, 93, 3, 3000), (6, 90, 3, 3000)]:
            row = list(original)
            row[2], row[3], row[4], row[5], row[6] = seq, NOW-seconds*1_000_000, NOW-1_000_000, mask, period
            self.db.execute('INSERT INTO meter_samples VALUES('+','.join('?' for _ in row)+')', row)
        self.db.execute('UPDATE boots SET max_seq=6,unique_samples=6 WHERE device_id=?', (METER,))
        self.db.commit()
        x = self.data.snapshot(METER)['selected']
        self.assertAlmostEqual(x['sampling_hz'], 1/3)
        self.assertEqual(x['sampling_period_ms'], 3000)
        self.assertEqual(x['sampling_window_samples'], 3)
        self.assertEqual(x['sampling_config']['mask'], 3)

    def test_default_page_selects_the_board_actually_receiving_data(self):
        self.db.execute('UPDATE devices SET gap_active=1,last_received_us=? WHERE device_id=?', (NOW-100_000_000, DEVICE))
        self.db.execute('UPDATE devices SET gap_active=0,last_received_us=?,last_sample_us=?,last_fresh_received_us=? WHERE device_id=?',
                        (NOW-1_000_000, NOW-2_000_000, NOW-1_000_000, METER))
        self.db.commit()
        x = self.data.snapshot()
        self.assertEqual(x['selected']['device_id'], METER)
        self.assertEqual(x['selected']['health'], 'receiving')

    def test_database_connection_cannot_write(self):
        connection = self.data.connect()
        try:
            with self.assertRaises(sqlite3.OperationalError):
                connection.execute('DELETE FROM samples')
        finally:
            connection.close()
        self.assertEqual(self.db.execute('SELECT COUNT(*) FROM samples').fetchone()[0], 7)

    def test_maintenance_events_do_not_hide_older_outages_or_boots(self):
        self.db.execute('INSERT INTO events VALUES(?,?,?,?,?,?)', (2, NOW-4_000_000, 'device_boot_seen', DEVICE, 'new', '{}'))
        for event_id in range(3, 103):
            self.db.execute('INSERT INTO events VALUES(?,?,?,?,?,?)', (event_id, NOW-1000, 'retention_pruned', None, None, '{}'))
        self.db.commit()
        self.assertEqual([e['id'] for e in self.data.snapshot(DEVICE)['events']], [2, 1])
        self.assertEqual([e['id'] for e in self.data.snapshot(DEVICE, event_filter='gap')['events']], [1])
        self.assertEqual([e['id'] for e in self.data.snapshot(DEVICE, event_filter='boot')['events']], [2])
        all_events = self.data.snapshot(DEVICE, event_filter='all')['events']
        self.assertEqual(len(all_events), 70)
        self.assertEqual(all_events[0]['kind'], 'retention_pruned')

    def test_user_confirmation_is_separate_and_must_match_exact_outage(self):
        annotations = Path(self.tmp.name) / 'annotations.json'
        annotation = {'device_id': DEVICE, 'start_us': NOW-50_000_000,
                      'end_us': NOW-5_000_000, 'source': 'user_confirmation',
                      'note': '用户确认主动断电'}
        annotations.write_text(json.dumps([annotation]))
        data = DashboardData(self.path, clock=lambda: NOW, annotations=annotations)
        original = self.db.execute('SELECT details FROM events WHERE id=1').fetchone()[0]
        outage = data.snapshot(DEVICE)['selected']['latest_outage']
        self.assertEqual(outage['duration_seconds'], 45)
        self.assertEqual(outage['user_confirmation'], annotation)
        self.assertEqual(self.db.execute('SELECT details FROM events WHERE id=1').fetchone()[0], original)
        annotation['end_us'] += 1
        annotations.write_text(json.dumps([annotation]))
        self.assertIsNone(data.snapshot(DEVICE)['selected']['latest_outage']['user_confirmation'])

    def test_slow_query_does_not_block_other_devices(self):
        entered, release, fast_done = threading.Event(), threading.Event(), threading.Event()
        errors = []
        class FakeData:
            def __init__(self, *args):
                pass
            def snapshot(self, device, *args):
                if device == DEVICE:
                    entered.set()
                    release.wait(3)
                return {'device_id': device}
        http = Server(('127.0.0.1', 0), self.path, TOKEN)
        worker = threading.Thread(target=http.serve_forever, daemon=True)
        worker.start()
        def request(device, done=None):
            try:
                req = Request(f'http://127.0.0.1:{http.server_port}/meterlink/api/dashboard?device={device}',
                              headers={'Authorization': 'Bearer '+TOKEN})
                with urlopen(req, timeout=4) as response:
                    self.assertEqual(json.load(response)['device_id'], device)
            except Exception as error:
                errors.append(error)
            finally:
                if done:
                    done.set()
        slow = threading.Thread(target=request, args=(DEVICE,))
        fast = threading.Thread(target=request, args=(METER, fast_done))
        try:
            with patch('server.DashboardData', FakeData):
                slow.start()
                self.assertTrue(entered.wait(1))
                fast.start()
                independent = fast_done.wait(1)
                release.set()
                slow.join(4)
                fast.join(4)
            self.assertTrue(independent, 'Another device must not wait behind a slow query')
            self.assertEqual(errors, [])
        finally:
            release.set()
            http.shutdown()
            http.server_close()
            worker.join(3)

    def test_api_requires_key_and_static_html_does_not_embed_it(self):
        http = Server(('127.0.0.1', 0), self.path, TOKEN)
        worker = threading.Thread(target=http.serve_forever, daemon=True)
        worker.start()
        base = f'http://127.0.0.1:{http.server_port}/meterlink/'
        try:
            with urlopen(base) as response:
                self.assertNotIn(TOKEN, response.read().decode())
            with self.assertRaises(HTTPError) as error:
                urlopen(base+'api/dashboard')
            self.assertEqual(error.exception.code, 401)
            error.exception.close()
            with urlopen(Request(base+'api/dashboard', headers={'Authorization': 'Bearer '+TOKEN})) as response:
                self.assertEqual(json.load(response)['selected']['device_id'], DEVICE)
            for path, status in [('api/dashboard?window=999999', 400), ('api/dashboard?device=unknown', 400), ('api/dashboard?event_filter=invalid', 400), ('../.secrets/view.key', 404)]:
                with self.assertRaises(HTTPError) as error:
                    urlopen(Request(base+path, headers={'Authorization': 'Bearer '+TOKEN}))
                self.assertEqual(error.exception.code, status)
                error.exception.close()
        finally:
            http.shutdown()
            http.server_close()
            worker.join(3)


if __name__ == '__main__':
    unittest.main()
