from pathlib import Path
import sqlite3
import sys
import tempfile
import unittest
from unittest.mock import patch
import contextlib
import io

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from collector import SCHEMA
from health_report import snapshot, summarize, render, main, missing_sequence_ranges


class HealthTests(unittest.TestCase):
    def setUp(self):
        self.now = 1_800_000_000_000_000
        self.s = dict(device_id='ml-84c7bb54b108', observed_us=self.now,
            device=dict(current_boot='bbbbbbbb', last_received_us=self.now-1_000_000,
                        last_sample_us=self.now-3_000_000, last_fresh_received_us=self.now-1_000_000,
                        gap_active=0, sampling_stale=0),
            meta=dict(heartbeat_us=self.now, connection=dict(connected=True)),
            boots=[dict(boot_id='aaaaaaaa', unique_samples=10), dict(boot_id='bbbbbbbb', unique_samples=20)],
            gaps=[dict(boot_id='aaaaaaaa', first_seq=7, last_seq=7, filled=0)],
            event_id=42, events=[])
        self.previous = dict(device_id=self.s['device_id'], observed_us=self.now-600_000_000,
                             total_unique_samples=12, event_id=40, boot_id='bbbbbbbb')

    def test_first_run_establishes_baseline_and_separates_old_gaps(self):
        r = summarize(self.s)
        self.assertEqual(r['current_status'], 'receiving')
        self.assertIsNone(r['new_unique_samples'])
        self.assertEqual(r['current_boot_missing_sequences'], 0)
        self.assertEqual(r['historical_open_missing_sequences'], 1)
        self.assertIn('首次建立基线', render(r))

    def test_new_samples_survive_boot_change_and_report_window_events(self):
        old = dict(self.previous, boot_id='aaaaaaaa')
        self.s['events'] = [dict(kind='device_boot_seen'), dict(kind='sequence_gap_observed')]
        r = summarize(self.s, old)
        self.assertEqual(r['new_unique_samples'], 18)
        self.assertEqual(r['window_seconds'], 600)
        self.assertTrue(r['boot_changed'])
        self.assertEqual(r['event_counts']['sequence_gap_observed'], 1)

    def test_observer_failure_precedes_device_gap(self):
        self.s['meta']['connection']['connected'] = False
        self.s['device']['gap_active'] = 1
        self.assertEqual(summarize(self.s)['current_status'], 'observer_unavailable')

    def test_receive_gap_and_stale_sampling_are_distinct(self):
        self.s['device']['last_received_us'] = self.now-31_000_000
        self.assertEqual(summarize(self.s)['current_status'], 'receive_gap')
        self.s['device']['last_received_us'] = self.now-1_000_000
        self.s['device']['last_fresh_received_us'] = self.now-61_000_000
        self.assertEqual(summarize(self.s)['current_status'], 'sampling_stale')

    def test_database_reset_is_not_reported_as_negative_throughput(self):
        old = dict(self.previous, total_unique_samples=100)
        r = summarize(self.s, old)
        self.assertTrue(r['counter_reset'])
        self.assertIsNone(r['new_unique_samples'])

    def test_read_only_snapshot_does_not_create_missing_database(self):
        with tempfile.TemporaryDirectory() as directory:
            with self.assertRaises(sqlite3.OperationalError):
                snapshot(Path(directory), self.s['device_id'])
            self.assertFalse((Path(directory)/'history.sqlite3').exists())

    def test_read_only_snapshot_keeps_initial_history_out_of_new_events(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory)
            db = sqlite3.connect(path/'history.sqlite3')
            db.executescript(SCHEMA)
            db.execute("INSERT INTO events VALUES(1,?,'device_boot_seen',?,'aaaaaaaa','{}')",
                       (self.now, self.s['device_id']))
            db.commit()
            before = db.total_changes
            initial = snapshot(path, self.s['device_id'], clock=lambda: self.now)
            self.assertEqual(initial['events'], [])
            self.assertEqual(initial['event_id'], 1)
            old = dict(self.previous, event_id=0)
            later = snapshot(path, self.s['device_id'], old, clock=lambda: self.now)
            self.assertEqual(len(later['events']), 1)
            self.assertEqual(db.total_changes, before)
            db.close()

    def test_reports_for_two_devices_keep_independent_baselines_and_files(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory)
            def sample(device, total, observed):
                return dict(self.s, device_id=device, observed_us=observed,
                            boots=[dict(boot_id='bbbbbbbb', unique_samples=total)])
            def run(device, total, observed, output):
                with patch('health_report.snapshot', return_value=sample(device, total, observed)), contextlib.redirect_stdout(io.StringIO()):
                    self.assertEqual(main(['--data-dir', str(path), '--device', device,
                                           '--report-dir', str(output)]), 0)
            sensor = path/'reports'/'sensor'
            meter = path/'reports'/'meter'
            run('sensor', 100, self.now, sensor)
            run('meter', 900, self.now, meter)
            run('sensor', 110, self.now+600_000_000, sensor)
            import json
            sensor_report = json.loads((sensor/'latest.json').read_text())
            meter_report = json.loads((meter/'latest.json').read_text())
            self.assertEqual(sensor_report['new_unique_samples'], 10)
            self.assertFalse(sensor_report['baseline_only'])
            self.assertTrue(meter_report['baseline_only'])
            self.assertEqual(meter_report['total_unique_samples'], 900)
            self.assertEqual(json.loads((sensor/'health-state.json').read_text())['device_id'], 'sensor')
            self.assertFalse((path/'reports'/'latest.json').exists())

    def test_partial_gap_lists_only_sequences_never_received(self):
        db = sqlite3.connect(':memory:')
        db.executescript(SCHEMA)
        for a, b in ((1, 6), (8, 8), (11, 12)):
            db.execute('INSERT INTO seen_ranges VALUES(?,?,?,?)', ('sensor', 'aaaaaaaa', a, b))
        gaps = [dict(boot_id='aaaaaaaa', first_seq=5, last_seq=10, observed_us=self.now)]
        result = missing_sequence_ranges(db, 'sensor', gaps)
        self.assertEqual([(r['first_seq'], r['last_seq']) for r in result], [(7, 7), (9, 10)])
        self.assertTrue(all(r['previous_sample_utc'] is None for r in result))
        db.close()

    def test_pruned_sample_details_do_not_become_missing_again(self):
        db = sqlite3.connect(':memory:')
        db.executescript(SCHEMA)
        db.execute('INSERT INTO seen_ranges VALUES(?,?,?,?)', ('sensor', 'aaaaaaaa', 1, 12))
        self.assertEqual(missing_sequence_ranges(db, 'sensor',
            [dict(boot_id='aaaaaaaa', first_seq=5, last_seq=10)]), [])
        db.close()


if __name__ == '__main__':
    unittest.main()
