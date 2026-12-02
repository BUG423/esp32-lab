from pathlib import Path
import json
import sqlite3
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from collector import Store, decode_packet

DEVICE = "ml-b81f3fc62e74"
TOPIC = f"meterlink/standalone/{DEVICE}/telemetry"


class CollectorTests(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.now = 1_800_000_000_000_000
        self.store = Store(Path(self.directory.name), clock=lambda: self.now)
        self.store.connection("collector_started")
        self.store.connection("collector_subscribed")

    def tearDown(self):
        self.store.close()
        self.directory.cleanup()

    def packet(self, seqs=(1, 2, 3), boot="aaaaaaaa", sampled=None, r0=250):
        return json.dumps(dict(schema="meterlink.batch.v1", device_id=DEVICE, boot_id=boot,
            batch_id=f"{boot}-{seqs[0]}", fields=["seq", "dt_us", "r0", "r1"],
            sample_time="rx_complete", clock="4g_ntp", clock_error_us=2_000_000,
            t0_us=self.now-2_000_000 if sampled is None else sampled,
            samples=[[seq, i*51000, r0, 350] for i, seq in enumerate(seqs)])).encode()

    def ingest(self, *args, **kwargs):
        return self.store.ingest(TOPIC, self.packet(*args, **kwargs))

    def kinds(self):
        return [r[0] for r in self.store.db.execute("SELECT kind FROM events")]

    def device(self):
        return self.store.db.execute("SELECT * FROM devices WHERE device_id=?", (DEVICE,)).fetchone()

    def test_receive_is_durable_and_duplicate_samples_are_not_reinserted(self):
        body = self.packet()
        first = self.store.ingest(TOPIC, body)
        fresh = self.device()["last_fresh_received_us"]
        self.now += 1_000_000
        duplicate = self.store.ingest(TOPIC, body)
        self.assertEqual((first["added"], duplicate["added"]), (3, 0))
        self.assertEqual(self.device()["last_fresh_received_us"], fresh)
        self.assertEqual(self.store.db.execute("SELECT COUNT(*) FROM messages").fetchone()[0], 2)
        files = list(Path(self.directory.name).glob("raw/*/*.jsonl"))
        self.assertEqual(len(files), 1)
        self.assertEqual(len(files[0].read_text().splitlines()), 2)
        reopened = sqlite3.connect(Path(self.directory.name)/"history.sqlite3")
        self.assertEqual(reopened.execute("SELECT COUNT(*) FROM samples").fetchone()[0], 3)
        reopened.close()

    def test_short_raw_file_writes_are_completed_before_returning_success(self):
        self.ingest()
        real = self.store.raw_file
        class ShortWriter:
            def write(self, data): return real.write(data[:11])
            def fileno(self): return real.fileno()
            def close(self): return real.close()
        self.store.raw_file = ShortWriter()
        self.assertTrue(self.ingest((4, 5))["valid"])
        files = list(Path(self.directory.name).glob("raw/*/*.jsonl"))
        self.assertEqual(len([json.loads(x) for x in files[0].read_text().splitlines()]), 2)

    def test_incomplete_raw_tail_is_preserved_and_next_message_is_parseable(self):
        from datetime import datetime, timezone
        moment = datetime.fromtimestamp(self.now/1e6, timezone.utc)
        path = Path(self.directory.name)/"raw"/moment.strftime("%Y-%m-%d")/(moment.strftime("%H")+".jsonl")
        path.parent.mkdir(parents=True)
        path.write_bytes(b'{"incomplete":')
        self.ingest()
        lines = path.read_text().splitlines()
        self.assertEqual(lines[0], '{"incomplete":')
        self.assertEqual(json.loads(lines[1])["topic"], TOPIC)
        self.assertIn("raw_incomplete_tail_preserved", self.kinds())

    def test_late_samples_fill_previously_observed_sequence_gap(self):
        self.ingest((10, 11))
        self.ingest((14, 15))
        gap = self.store.db.execute("SELECT * FROM gaps").fetchone()
        self.assertEqual((gap["first_seq"], gap["last_seq"]), (12, 13))
        self.assertIsNone(gap["resolved_us"])
        self.ingest((12, 13), sampled=self.now-10_000_000)
        self.assertIsNotNone(self.store.db.execute("SELECT resolved_us FROM gaps").fetchone()[0])
        self.assertIn("sequence_gap_filled", self.kinds())
        self.assertEqual(self.store.db.execute("SELECT COUNT(*) FROM samples").fetchone()[0], 6)

    def test_known_old_boot_does_not_replace_new_boot(self):
        self.ingest()
        self.now += 5_000_000
        self.ingest(boot="bbbbbbbb")
        fresh = self.device()["last_fresh_received_us"]
        self.now += 1_000_000
        self.ingest((4, 5), sampled=self.now-300_000_000)
        self.assertEqual(self.device()["current_boot"], "bbbbbbbb")
        self.assertEqual(self.device()["last_fresh_received_us"], fresh)
        self.assertIn("late_previous_boot_data", self.kinds())

    def test_stale_first_new_boot_is_promoted_when_current_samples_catch_up(self):
        self.ingest()
        self.now += 120_000_000
        self.ingest((1,), boot="bbbbbbbb", sampled=self.now-120_000_000)
        self.assertEqual(self.device()["current_boot"], "aaaaaaaa")
        self.now += 1_000_000
        self.ingest((2,), boot="bbbbbbbb")
        self.assertEqual(self.device()["current_boot"], "bbbbbbbb")
        self.assertEqual(self.device()["last_fresh_received_us"], self.now)

    def test_retained_messages_do_not_refresh_live_heartbeat(self):
        self.store.ingest(TOPIC, self.packet(), retained=True)
        self.assertIsNone(self.device()["last_received_us"])
        self.assertIsNone(self.device()["last_fresh_received_us"])
        self.now += 120_000_000
        self.store.heartbeat()
        self.assertNotIn("device_receive_gap", self.kinds())

    def test_old_buffered_samples_are_saved_but_do_not_refresh_sampling_health(self):
        self.ingest()
        fresh = self.device()["last_fresh_received_us"]
        self.now += 61_000_000
        result = self.ingest((4, 5), sampled=self.now-600_000_000)
        self.assertEqual(result["added"], 2)
        self.assertEqual(self.device()["last_fresh_received_us"], fresh)
        self.store.heartbeat()
        self.assertIn("device_sampling_stale", self.kinds())

    def test_unset_clock_is_archived_and_not_a_current_sample(self):
        result = self.ingest(sampled=0)
        self.assertEqual(result["added"], 3)
        self.assertIsNone(self.device()["last_fresh_received_us"])

    def test_observer_disconnect_is_not_misclassified_as_device_power_loss(self):
        self.ingest()
        self.store.connection("collector_disconnected", reason="test")
        self.now += 120_000_000
        self.store.heartbeat()
        self.assertNotIn("device_receive_gap", self.kinds())
        self.store.connection("collector_subscribed")
        self.now += 31_000_000
        self.store.heartbeat()
        self.assertIn("device_receive_gap", self.kinds())
        self.ingest((4, 5))
        self.assertIn("device_receive_resumed", self.kinds())
        self.assertEqual(self.device()["gap_active"], 0)

    def test_unclean_observer_restart_preserves_last_heartbeat_as_blind_interval(self):
        self.store.heartbeat()
        self.now += 60_000_000
        self.store.connection("collector_started")
        self.assertIn("observer_blind_interval", self.kinds())
        event = self.store.db.execute("SELECT details FROM events WHERE kind='collector_started' ORDER BY id DESC LIMIT 1").fetchone()
        self.assertEqual(json.loads(event[0])["previous_heartbeat_us"], self.now-60_000_000)

    def test_malformed_input_is_archived_without_throwing_or_poison_retries(self):
        bad = [b'{', b'[]', b'['*2000+b'0'+b']'*2000, b'x'*70000]
        for payload in bad:
            self.assertFalse(self.store.ingest(TOPIC, payload)["valid"])
        body = json.loads(self.packet())
        body["samples"][0][0] = 2**63
        self.assertFalse(self.store.ingest(TOPIC, json.dumps(body).encode())["valid"])
        body = json.loads(self.packet()); body["t0_us"] = 2**63-1
        self.assertFalse(self.store.ingest(TOPIC, json.dumps(body).encode())["valid"])
        body = json.loads(self.packet()); body["batch_id"] = "\ud800"
        self.assertFalse(self.store.ingest(TOPIC, json.dumps(body).encode())["valid"])
        self.assertFalse(self.store.ingest("meterlink/standalone/ml-000000000000/telemetry", self.packet())["valid"])
        logs = list(Path(self.directory.name).glob("raw/*/*.jsonl"))[0].read_text().splitlines()
        archived = json.loads(logs[3]); self.assertTrue(archived["payload_truncated"])
        self.assertEqual(archived["original_payload_bytes"], 70000)

    def test_same_identity_conflict_preserves_first_value_and_records_event(self):
        self.ingest()
        self.ingest(r0=999)
        self.assertEqual(self.store.db.execute("SELECT register0 FROM samples LIMIT 1").fetchone()[0], 250)
        self.assertIn("sample_conflict", self.kinds())

    def bulk_old_samples(self, received):
        rows = [(DEVICE, "aaaaaaaa", i, received, received, 250, 350, 1, "test", 1) for i in range(1,40001)]
        self.store.db.executemany("INSERT INTO samples VALUES(?,?,?,?,?,?,?,?,?,?)", rows)
        self.store.db.commit()
        self.store.db.execute("PRAGMA wal_checkpoint(TRUNCATE)").fetchall()

    def physical_size(self):
        return sum(p.stat().st_size for p in Path(self.directory.name).rglob('*') if p.is_file())

    def test_retention_reclaims_actual_database_and_wal_bytes(self):
        self.bulk_old_samples(self.now-9*86400*1_000_000)
        before = self.physical_size()
        self.assertGreater(before, 2*1024**2)
        self.store.retention(min_free_mb=1)
        after = self.physical_size()
        self.assertLess(after, before//4)
        self.assertEqual(self.store.db.execute("SELECT COUNT(*) FROM samples").fetchone()[0], 0)
        self.assertIn("retention_pruned", self.kinds())

    def test_quota_reclaims_physical_bytes_and_records_specific_cutoff(self):
        self.bulk_old_samples(self.now-2*3600*1_000_000)
        self.store.retention(max_mb=1, min_free_mb=1)
        self.assertLessEqual(self.physical_size(), 1024**2)
        event = self.store.db.execute("SELECT details FROM events WHERE kind='quota_pruned'").fetchone()
        self.assertIsNotNone(event)
        self.assertIn("received_before_us", json.loads(event[0]))

    def test_retention_uses_receive_time_and_preserves_late_samples_and_rollups(self):
        self.ingest(sampled=self.now-40*86400*1_000_000)
        self.store.retention(min_free_mb=1)
        self.assertEqual(self.store.db.execute("SELECT COUNT(*) FROM samples").fetchone()[0], 3)
        self.now += 8*86400*1_000_000
        self.store.retention(min_free_mb=1)
        self.assertEqual(self.store.db.execute("SELECT COUNT(*) FROM samples").fetchone()[0], 0)
        self.assertEqual(self.store.db.execute("SELECT samples FROM daily").fetchone()[0], 3)
        self.assertTrue(self.kinds())

    def test_partial_gap_fill_evidence_survives_sample_retention(self):
        self.ingest((1, 5))
        self.ingest((2,))
        self.assertEqual(self.store.db.execute("SELECT filled FROM gaps").fetchone()[0], 1)
        self.now += 8*86400*1_000_000
        self.store.retention(min_free_mb=1)
        self.ingest((6,))
        self.assertEqual(self.store.db.execute("SELECT filled FROM gaps").fetchone()[0], 1)
        self.ingest((3, 4))
        gap = self.store.db.execute("SELECT * FROM gaps").fetchone()
        self.assertEqual(gap["filled"], 3)
        self.assertIsNotNone(gap["resolved_us"])

    def test_lifetime_dedup_survives_sample_retention_without_recounting_daily(self):
        payload = self.packet()
        self.store.ingest(TOPIC, payload)
        self.now += 8*86400*1_000_000
        self.store.retention(min_free_mb=1)
        self.assertEqual(self.store.ingest(TOPIC, payload)["added"], 0)
        self.assertEqual(self.store.db.execute("SELECT SUM(samples) FROM daily").fetchone()[0], 3)
        self.assertEqual(self.store.db.execute("SELECT unique_samples FROM boots").fetchone()[0], 3)
        self.assertEqual(self.store.db.execute("SELECT COUNT(*) FROM seen_ranges").fetchone()[0], 1)


if __name__ == "__main__":
    unittest.main()
