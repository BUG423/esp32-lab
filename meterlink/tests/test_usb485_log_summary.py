"""Synthetic log boundary fixtures; no serial or MQTT connections are used."""
import importlib.util
import json
from pathlib import Path
import tempfile
import unittest


SPEC = importlib.util.spec_from_file_location(
    "usb485_log_summary", Path(__file__).resolve().parents[1] / "tools/usb485_log_summary.py")
SUMMARY = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(SUMMARY)
PAYLOAD = {"device_id": "fixture-device", "boot_id": "aaaa", "seq": 1,
           "register0": 220, "register1": 450}


def stamp(ms, line):
    return f"I ({ms}) usb485: {line}\n"


def boot(ms=100, value="aaaa"):
    return stamp(ms, f"boot_id={value}; fixture boot")


def sample(ms):
    return stamp(ms, "MODBUS DATA VALID CRC: register0=220 register1=450")


def publish(ms=2200, payload=PAYLOAD):
    return stamp(ms, 'MODEM TX: AT+MQTTPUB=5,"fixture/topic",0,0,"' +
                 json.dumps(payload, separators=(",", ":")) + '"')


def ack(ms=2400):
    return stamp(ms, '+MQTTURC: "puback",5,9,0')


def host(event, second=1, details=""):
    return f"[HOST_MONITOR 2026-11-04T03:00:{second:02d}.000+00:00] {event} {details}\n"


class SummaryBoundaries(unittest.TestCase):
    def summarize(self, serial, payloads=()):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory)
            serial_path = path / "serial.log"
            mqtt_path = path / "mqtt.jsonl"
            serial_path.write_text(serial)
            mqtt_path.write_text("".join(json.dumps({"data": item}) + "\n" for item in payloads))
            return SUMMARY.summarize(serial_path, mqtt_path, "fixture-device")

    def test_fresh_retry_log_is_not_reported_as_live_device_capture(self):
        result = self.summarize(host("START", 0) + boot() + sample(2000) +
                                host("OBSERVATION_GAP_BEGIN", 1) +
                                host("RETRY_FAILED", 6, "host_observation_gap_seconds=5.000"))
        self.assertEqual(result["log_completeness"]["capture_status"], "observation_gap")
        self.assertIsNotNone(result["log_completeness"]["open_host_observation_gap_seconds"])
        self.assertIsNone(result["ram_queue"]["current_boot_pending_estimate"])
        line = SUMMARY.health_line(result)
        self.assertIn("capture=observation_gap", line)
        self.assertIn("last_known_uptime_ms=2000", line)
        self.assertIn("serial_log_file_age_s=", line)

    def test_complete_legacy_log_preserves_interval_queue_and_exact_match(self):
        result = self.summarize(boot() + sample(2000) + publish() +
                                stamp(2300, "+MQTTPUB: 5,9,0") + ack() + sample(7000), [PAYLOAD])
        self.assertEqual(result["sensor"]["interval_ms"],
                         {"count": 1, "min": 5000, "median": 5000, "max": 5000})
        self.assertEqual(result["sensor"]["last_sample"]["seq_inferred"], 2)
        self.assertEqual(result["ram_queue"]["current_boot_pending_estimate"], 1)
        self.assertEqual(result["mqtt"]["pc_unique_payloads_matching_puback"], 1)

    def test_gap_clears_old_boot_mid_sequence_and_diagnostic(self):
        result = self.summarize(host("START", 0) + boot() + sample(2000) + sample(7000) +
                                publish(7100) + stamp(7200, "+MQTTPUB: 5,9,0") +
                                stamp(7300, "DIAGNOSTIC BEGIN AT+CSQ") +
                                host("OBSERVATION_GAP_BEGIN", 1) +
                                host("RECONNECTED", 6, "host_observation_gap_seconds=5.000; MCU continuity unknown") +
                                ack(12000) + sample(13000) + sample(18000) +
                                stamp(18100, "DIAGNOSTIC END AT+CSQ") + host("STOP", 20))
        self.assertEqual(result["sensor"]["interval_ms"]["count"], 1)
        self.assertIsNone(result["sensor"]["last_sample"]["boot_id"])
        self.assertIsNone(result["sensor"]["last_sample"]["seq_inferred"])
        self.assertEqual(result["sensor"]["last_sample"]["seq_inference_status"], "unknown")
        self.assertIsNone(result["ram_queue"]["current_boot_pending_estimate"])
        self.assertEqual(result["mqtt"]["puback_success_count"], 0)
        self.assertEqual(result["mqtt"]["puback_unmatched_count"], 1)
        self.assertEqual(result["diagnostics"][0]["interrupted_by"], "OBSERVATION_GAP_BEGIN")
        self.assertEqual([item["event"] for item in result["monitor_events"]],
                         ["START", "OBSERVATION_GAP_BEGIN", "RECONNECTED", "STOP"])
        self.assertEqual(result["observation_gaps"][0]["host_observation_gap_seconds"], 5.0)
        self.assertEqual(result["log_completeness"]["samples_with_unknown_boot_count"], 2)
        self.assertEqual(result["log_completeness"]["last_observed_boot_id"], "aaaa")
        self.assertEqual(result["log_completeness"]["last_observed_device_uptime_ms"], 18100)

    def test_missing_boot_still_matches_actual_serial_payload_identity(self):
        result = self.summarize(sample(2000) + publish() + stamp(2300, "+MQTTPUB: 5,9,0") +
                                ack() + sample(7000), [PAYLOAD])
        self.assertEqual(result["boots"], [])
        self.assertIsNone(result["sensor"]["interval_ms"])
        self.assertIsNone(result["sensor"]["first_sample"]["seq_inferred"])
        self.assertIsNone(result["ram_queue"]["current_boot_pending_estimate"])
        self.assertEqual(result["mqtt"]["pc_unique_payloads_matching_tx"], 1)
        self.assertEqual(result["mqtt"]["pc_unique_payloads_matching_puback"], 1)

    def test_uptime_regression_invalidates_boot_and_pending_ack(self):
        result = self.summarize(boot() + sample(2000) + sample(7000) + publish(7100) +
                                stamp(7200, "+MQTTPUB: 5,9,0") + ack(1000) + sample(2000))
        self.assertEqual(result["sensor"]["interval_ms"]["count"], 1)
        self.assertEqual(result["log_completeness"]["uptime_regression_count"], 1)
        self.assertIsNone(result["log_completeness"]["current_boot_id"])
        self.assertIsNone(result["sensor"]["last_sample"]["seq_inferred"])
        self.assertEqual(result["mqtt"]["puback_success_count"], 0)
        self.assertIsNone(result["ram_queue"]["current_boot_pending_estimate"])
        self.assertEqual(result["last_device_uptime_ms"], 2000)

    def test_new_boot_after_gap_restores_only_new_segment_estimate(self):
        new_payload = {**PAYLOAD, "boot_id": "bbbb"}
        result = self.summarize(boot() + sample(2000) + sample(7000) +
                                host("OBSERVATION_GAP_BEGIN", 1) + host("RECONNECTED", 3) +
                                boot(100, "bbbb") + sample(2000) + publish(2200, new_payload) +
                                stamp(2300, "+MQTTPUB: 5,9,0") + ack() + sample(7000), [new_payload])
        self.assertEqual(len(result["boots"]), 2)
        self.assertEqual(result["sensor"]["interval_ms"]["count"], 2)
        self.assertEqual(result["sensor"]["last_sample"]["seq_inferred"], 2)
        self.assertEqual(result["sensor"]["last_sample"]["boot_id"], "bbbb")
        self.assertTrue(result["log_completeness"]["current_observation_complete_since_boot"])
        self.assertEqual(result["ram_queue"]["current_boot_pending_estimate"], 1)

    def test_appended_monitor_start_without_new_boot_never_reuses_old_boot(self):
        result = self.summarize(boot() + sample(2000) + publish() +
                                stamp(2300, "+MQTTPUB: 5,9,0") + host("START", 5) +
                                ack(8000) + sample(9000))
        self.assertIsNone(result["sensor"]["last_sample"]["boot_id"])
        self.assertIsNone(result["sensor"]["interval_ms"])
        self.assertEqual(result["mqtt"]["puback_success_count"], 0)
        self.assertIsNone(result["ram_queue"]["current_boot_pending_estimate"])

    def test_post_gap_untimestamped_lines_do_not_inherit_old_uptime(self):
        result = self.summarize(boot() + sample(2000) + host("OBSERVATION_GAP_BEGIN", 1) +
                                host("RECONNECTED", 3) +
                                "MODBUS DATA VALID CRC: register0=220 register1=450\n" +
                                "MODEM TX: AT+CFUN=1\n")
        self.assertIsNone(result["sensor"]["last_sample"]["uptime_ms_logged"])
        self.assertIsNone(result["radio_recovery"]["cfun_writes"][0]["uptime_ms"])
        self.assertEqual(result["radio_recovery"]["cfun_writes_before_uptime_600s"], 0)

    def test_small_timestamp_reverse_is_uncertain_not_a_reset_claim(self):
        result = self.summarize(boot() + sample(2000) + sample(1999))
        self.assertEqual(result["log_completeness"]["uptime_regression_count"], 1)
        self.assertIn("does not prove an MCU reset", result["log_completeness"]["uptime_regression_note"])
        self.assertIsNone(result["sensor"]["interval_ms"])
        self.assertIsNone(result["ram_queue"]["current_boot_pending_estimate"])

    def test_stop_then_new_start_does_not_pair_gaps_across_monitors(self):
        result = self.summarize(boot() + host("OBSERVATION_GAP_BEGIN", 1) +
                                host("STOP", 3, "host_observation_gap_seconds=2.000") +
                                host("START", 10) + host("RECONNECTED", 15,
                                    "host_observation_gap_seconds=5.000"))
        self.assertEqual(len(result["observation_gaps"]), 2)
        first, second = result["observation_gaps"]
        self.assertEqual(first["interrupted_by"], "STOP")
        self.assertIsNone(first["end_host_time"])
        self.assertEqual(first["host_observation_gap_seconds"], 2)
        self.assertIsNone(second["begin_host_time"])
        self.assertEqual(second["host_observation_gap_seconds"], 5)


if __name__ == "__main__":
    unittest.main()
