"""Offline evidence checks; no serial ports, MQTT or server connections."""
import importlib.util
import json
from pathlib import Path
import tempfile
import unittest

MODULE = Path(__file__).resolve().parents[1] / "tools/analyze_meter_rate.py"
SPEC = importlib.util.spec_from_file_location("analyze_meter_rate", MODULE)
RATE = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(RATE)


def config(phase=0, mask=3, period=3000, boot="b"):
    return {"event": "SAMPLE_CONFIG_APPLIED", "device_id": "d", "boot_id": boot,
            "phase": phase, "period_ms": period, "gap_ms": 50, "mask": mask}


def sample(seq, captured, mask=3, **kwargs):
    obj = {"event": "METER_SAMPLE", "seq": seq, "captured_us": captured,
           "cycle_us": 2_000_000, "energy_raw": 2442 if mask & 1 else None,
           "voltage_raw": 2170 if mask & 2 else None,
           "energy_age_us": 900_000 if mask & 1 else None,
           "voltage_age_us": 0 if mask & 2 else None}
    return dict(obj, **kwargs)


class RateEvidence(unittest.TestCase):
    def test_real_three_transaction_times_use_mcu_tx_done_and_rx_read(self):
        path = Path(__file__).resolve().parents[1] / "bench/results/20261123-latest-board-ir/20261123T031603Z/qyira-trial-console.jsonl"
        events, parse = RATE.read_events([path])
        self.assertEqual(parse["parse_error_count"], 0)
        txs = RATE.analyze(events)["legacy_dlt645_transactions"]
        self.assertEqual([tx["tx_done_to_rx_read_us"] for tx in txs], [858578, 1218230, 908230])
        self.assertEqual([tx["data_identifier"] for tx in txs], [None, "00010000", "02010100"])
        self.assertTrue(all(tx["ok"] for tx in txs))
        self.assertAlmostEqual(txs[1]["ir_1200_8e1_wire_floor_us"], 403333.3333333333)
        self.assertEqual(txs[2]["tx_done_us"] - txs[1]["rx_read_us"], 701770)

    def test_fragmented_reply_validates_address_di_checksum_and_does_not_accept_echo(self):
        req = "FEFEFEFE6802000003130068110433343435CD16"
        reply = bytes.fromhex("FEFEFE6802000003130068910633343435A3544616")
        bad = bytearray(reply)
        bad[-2] ^= 1
        events = [{"event": "tx", "mono_us": 100, "hex": req},
                  {"event": "rx", "mono_us": 110, "hex": req},
                  {"event": "rx", "mono_us": 120, "hex": bad.hex()},
                  {"event": "rx", "mono_us": 130, "hex": reply[:10].hex()},
                  {"event": "rx", "mono_us": 140, "hex": reply[10:].hex()}]
        result = RATE.legacy_transactions(events)[0]
        self.assertTrue(result["ok"])
        self.assertEqual(result["tx_done_to_rx_read_us"], 40)
        self.assertEqual(result["invalid_frames"], 1)
        self.assertEqual(result["rx_chunks"], 4)
        self.assertEqual(result["response_bytes"], len(reply))
        self.assertFalse(RATE.legacy_transactions(events[:3])[0]["ok"])
        # A checksum-valid foreign meter is still not this request's response.
        foreign = bytearray(reply)
        foreign[4] = 1
        start = foreign.index(0x68)
        foreign[-2] = sum(foreign[start:-2]) & 255
        self.assertFalse(RATE.legacy_transactions([events[0], {"event": "rx", "mono_us": 150,
                                                               "hex": foreign.hex()}])[0]["ok"])

    def test_raw_envelope_and_direct_json_are_equivalent_with_parse_errors_visible(self):
        obj = sample(7, 10_000_000)
        raw = "I (123) meter: METER_SAMPLE " + json.dumps({k: v for k, v in obj.items() if k != "event"})
        self.assertEqual(RATE.normalize_line(raw), obj)
        self.assertEqual(RATE.normalize_line(json.dumps(dict(obj, event="meter_sample"))), obj)
        enveloped = RATE.normalize_line(json.dumps({"host_utc": "2099-01-01T00:00:00Z", "line": raw}))
        self.assertEqual(enveloped["captured_us"], obj["captured_us"])
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "serial.jsonl"
            path.write_text('METER_SAMPLE {broken\nregular UART text\n' + json.dumps(obj) + '\n')
            events, summary = RATE.read_events([path])
            self.assertEqual(len(events), 1)
            self.assertEqual(summary["parse_error_count"], 1)
            self.assertEqual(summary["ignored_text_lines"], 1)

    def test_phase_and_boot_separation_real_rate_failed_attempts_and_pair_units(self):
        events = [config(), sample(1, 2_000_000, host_utc="2099-01-01"),
                  sample(3, 8_000_000, host_utc="2000-01-01"),
                  config(phase=1, mask=2, period=0), sample(4, 9_000_000, mask=2),
                  sample(5, 10_000_000, mask=2), config(boot="new"), sample(1, 2_000_000)]
        phases = RATE.analyze(events)["phases"]
        self.assertEqual(len(phases), 3)
        self.assertEqual(phases[0]["local"]["successful_samples"], 2)
        self.assertEqual(phases[0]["configuration"]["sample_unit"], "one_complete_energy_voltage_pair")
        self.assertEqual(phases[0]["local"]["missing_attempt_seqs_inside_range"], 1)
        self.assertAlmostEqual(phases[0]["local"]["observed_valid_sample_rate_hz"], 1 / 6)
        self.assertEqual(phases[1]["local"]["observed_valid_sample_rate_hz"], 1)
        self.assertIsNone(phases[2]["local"]["observed_valid_sample_rate_hz"])
        self.assertEqual(phases[2]["boot_id"], "new")

    def test_invalid_field_ages_and_unselected_values_do_not_become_success(self):
        events = [config(mask=2), sample(1, 2_000_000, mask=2),
                  sample(2, 3_000_000, mask=2, voltage_age_us=3_000_000),
                  sample(3, 4_000_000, mask=2, energy_raw=2442)]
        local = RATE.analyze(events)["phases"][0]["local"]
        self.assertEqual(local["successful_samples"], 1)
        self.assertEqual(local["invalid_sample_lines"], 2)

    def test_delayed_mixed_phase_broker_batch_is_not_claimed_as_database_persistence(self):
        events = [config(), sample(1, 2_000_000), config(phase=1), sample(2, 5_000_000),
                  {"event": "BATCH_ACKED", "boot_id": "b", "first_seq": 1, "last_seq": 2,
                   "count": 2, "publish_us": 400_000}]
        result = RATE.analyze(events)
        self.assertEqual(result["broker_ack"]["matched_unique_local_samples"], 2)
        self.assertEqual([p["broker_ack"]["matched_local_samples"] for p in result["phases"]], [1, 1])
        self.assertTrue(all(p["broker_ack"]["mixed_phase_batches"] == 1 for p in result["phases"]))
        self.assertTrue(all(p["cloud"] is None for p in result["phases"]))
        # Insufficient local capture cannot assign an ACK merely by its range.
        events[-1]["count"] = 3
        self.assertEqual(RATE.analyze(events)["broker_ack"]["matched_unique_local_samples"], 0)

    def test_server_unique_persistence_matches_boot_and_does_not_count_backfill_twice(self):
        events = [config(), sample(1, 2_000_000), sample(2, 5_000_000), sample(3, 8_000_000)]
        rows = [{"device_id": "d", "boot_id": "b", "seq": 1, "received_us": 12_000_000,
                 "sampled_us": 10_000_000},
                {"device_id": "d", "boot_id": "b", "seq": 3, "received_us": 12_000_000},
                {"device_id": "d", "boot_id": "wrong", "seq": 2}]
        rows.append(dict(rows[0]))
        cloud = RATE.analyze(events, rows)["phases"][0]["cloud"]
        self.assertEqual(cloud["unique_persisted_samples"], 2)
        self.assertEqual(cloud["duplicate_export_rows"], 1)
        self.assertEqual(cloud["missing_seqs_first_100"], [2])
        self.assertEqual(cloud["persisted_fraction"], 2 / 3)
        self.assertIsNone(cloud["arrival_rate_hz"])
        self.assertEqual(cloud["received_minus_sampled_us"]["mean"], 2_000_000)
        rows[0]["voltage_raw"] = 9999
        mismatched = RATE.analyze(events, rows)["phases"][0]["cloud"]
        self.assertEqual(mismatched["content_mismatch_count"], 1)
        empty_cloud = RATE.analyze(events, [])["phases"][0]["cloud"]
        self.assertEqual(empty_cloud["persisted_fraction"], 0)

    def test_transaction_errors_and_growing_queue_are_exposed(self):
        events = [config(), {"event": "METER_TRANSACTION", "kind": "energy", "start_us": 1,
                             "end_us": 3_000_001, "ok": False, "error": "timeout", "bytes": 0},
                  {"event": "METERLINK_STATUS", "uptime_ms": 1_000, "pending": 1, "dropped_new": 0},
                  {"event": "METERLINK_STATUS", "uptime_ms": 11_000, "pending": 11, "dropped_new": 2}]
        result = RATE.analyze(events)["phases"][0]
        self.assertEqual(result["transactions"]["energy"]["failed"], 1)
        self.assertEqual(result["transactions"]["energy"]["errors"], {"timeout": 1})
        self.assertEqual(result["queue"]["linear_trend_samples_per_s"], 1)
        self.assertEqual(result["queue"]["dropped_new"]["observed_delta"], 2)


if __name__ == "__main__":
    unittest.main()
