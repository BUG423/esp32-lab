"""Synthetic report/serial cases; these are not hardware persistence evidence."""
import copy
import io
import json
from pathlib import Path
import sys
import subprocess
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import verify_persistence as verifier
from verify_port import CASES

DEVICE = "fixture-device"


def report(value=10, boot="fixture-boot-0", seq=2, trigger="INFO"):
    return {
        "schema": "meterlink.bench.v1", "device_id": DEVICE,
        "backend": "esp_idf", "official_phm_backend": False,
        "phm_status": "official_sdk_not_integrated", "source": "runtime_status",
        "boot_id": boot, "seq": seq, "trigger": trigger,
        "meter_reading_valid": False, "sensor_reading_valid": False,
        "nvs_test_type": "u32", "generic_blob_storage_verified": False,
        "boot_selftest_failures": 0, "flash_bytes": 16777216, "psram_bytes": 8388608,
        "nvs_recovery_count": 0, "app_version": "fixture-version",
        "idf_version": "fixture-sdk", "nvs_partition": "eh_nvs",
        "nvs_component": "fixture-nvs", "flash_program_path": "stock_dedicated_pp",
        "diagnostic_flash_program_override": False,
        "selftest": {**dict.fromkeys(CASES, True), "failures": 0,
                     "psram_tested_bytes": 262144, "persistent_runs": value,
                     "persisted_previous_run": True},
    }


def encoded(item):
    return ("ML_REPORT " + json.dumps(item) + "\r\n").encode()


class FakePort:
    def __init__(self, *, wrong_board=False, bad_boot=False, lost_counter=False):
        self.current = report()
        if wrong_board:
            self.current["device_id"] = "wrong-fixture-device"
        self.bad_boot, self.lost_counter = bad_boot, lost_counter
        self.writes, self.pending = [], bytearray()
        self.resets = 0
        self._rts = False

    @property
    def rts(self):
        return self._rts

    @rts.setter
    def rts(self, value):
        if self._rts and not value:
            self.resets += 1
            self.current["boot_id"] = f"fixture-boot-{self.resets}"
            self.current.update(trigger="boot", seq=1)
            self.current["selftest"]["persistent_runs"] += 1
            if self.lost_counter:
                self.current["selftest"]["persistent_runs"] = 1
            if self.bad_boot:
                self.current["boot_selftest_failures"] = 1
                self.pending.extend(b"E fixture: Bad write at fixture-address\r\n")
            self.pending.extend(encoded(self.current))
        self._rts = value

    def write(self, payload):
        self.writes.append(payload)
        trigger = payload.decode().strip()
        self.current.update(trigger=trigger, seq=self.current["seq"] + 1)
        if trigger == "SELFTEST":
            self.current["selftest"]["persistent_runs"] += 1
        self.pending.extend(encoded(self.current))
        return len(payload)

    def flush(self):
        pass

    def read(self, size):
        chunk = bytes(self.pending[:size])
        del self.pending[:size]
        return chunk


class PersistenceVerifierTests(unittest.TestCase):
    def test_cli_imports_under_isolated_python(self):
        completed = subprocess.run([sys.executable, "-I", verifier.__file__, "--help"],
                                   capture_output=True, text=True, timeout=10)
        self.assertEqual(completed.returncode, 0, completed.stderr)
        self.assertIn("--cycles", completed.stdout)

    def test_complete_reset_cycles_use_exact_counter_and_new_boot(self):
        port, raw = FakePort(), io.BytesIO()
        result = {"reports": [], "cycles": [], "ok": False}
        with mock.patch.object(verifier.time, "sleep"):
            verifier.run(port, raw, result, DEVICE, 3, 1)
        self.assertTrue(result["ok"])
        self.assertEqual(port.resets, 3)
        self.assertEqual(port.writes.count(b"SELFTEST\n"), 4)
        self.assertEqual([c["boot_report"]["selftest"]["persistent_runs"]
                          for c in result["cycles"]], [12, 14, 16])
        self.assertEqual(len(result["reports"]), 8)
        self.assertEqual(raw.getvalue().count(b"ML_REPORT "), 8)

    def test_wrong_device_stops_before_selftest_or_reset(self):
        port = FakePort(wrong_board=True)
        with self.assertRaisesRegex(ValueError, "wrong board"):
            verifier.run(port, io.BytesIO(), {"reports": [], "cycles": []}, DEVICE, 3, 1)
        self.assertEqual(port.resets, 0)
        self.assertEqual(port.writes, [b"INFO\n"])

    def test_failed_boot_is_retained_and_not_overwritten_by_manual_test(self):
        port, raw = FakePort(bad_boot=True), io.BytesIO()
        result = {"reports": [], "cycles": [], "ok": False}
        with mock.patch.object(verifier.time, "sleep"), self.assertRaisesRegex(ValueError, "boot self-test"):
            verifier.run(port, raw, result, DEVICE, 3, 1)
        self.assertFalse(result["ok"])
        self.assertFalse(result["cycles"][0]["ok"])
        self.assertEqual(result["reports"][-1]["boot_selftest_failures"], 1)
        self.assertEqual(port.writes.count(b"SELFTEST\n"), 1)
        self.assertEqual(result["native_write_failures_observed"], 1)
        self.assertIn(b"Bad write at", raw.getvalue())

    def test_lost_counter_stops_even_with_nine_green_selftests(self):
        port = FakePort(lost_counter=True)
        result = {"reports": [], "cycles": [], "ok": False}
        with mock.patch.object(verifier.time, "sleep"), self.assertRaisesRegex(ValueError, "counter mismatch"):
            verifier.run(port, io.BytesIO(), result, DEVICE, 3, 1)
        self.assertFalse(result["cycles"][0]["ok"])

    def test_stale_selftest_and_unexpected_reboot_are_rejected(self):
        before = report()
        for boot, seq in ((before["boot_id"], before["seq"]), ("other-boot", 3)):
            with self.subTest(boot=boot, seq=seq), self.assertRaisesRegex(ValueError, "stale report"):
                verifier.check_transition(before, report(11, boot, seq, "SELFTEST"), DEVICE, reset=False)

    def test_missing_or_duplicate_boot_is_rejected(self):
        for boot, seq in (("fixture-boot-0", 1), ("new-boot", 2)):
            with self.subTest(boot=boot, seq=seq), self.assertRaises(ValueError):
                verifier.check_transition(report(), report(11, boot, seq, "boot"), DEVICE, reset=True)

    def test_changed_firmware_and_hidden_failed_startup_are_rejected(self):
        before, after = report(), report(11, seq=3, trigger="SELFTEST")
        for field, value in (("app_version", "changed"), ("nvs_partition", "changed"),
                             ("boot_selftest_failures", 1), ("official_phm_backend", True),
                             ("nvs_recovery_count", None)):
            current = copy.deepcopy(after)
            current[field] = value
            with self.subTest(field=field), self.assertRaises(ValueError):
                verifier.check_transition(before, current, DEVICE, reset=False)

    def test_invalid_counter_types_are_rejected(self):
        for value in (True, False, None, -1, 2**32, "10"):
            with self.subTest(value=value), self.assertRaises(ValueError):
                verifier.counter(report(value))

    def test_uint32_rollover_follows_firmware_semantics(self):
        maximum = report(0xffffffff)
        zero = report(0, "boot-after-wrap", 1, "boot")
        verifier.check_transition(maximum, zero, DEVICE, reset=True)
        one = report(1, "boot-after-wrap", 2, "SELFTEST")
        one["selftest"]["persisted_previous_run"] = False
        verifier.check_transition(zero, one, DEVICE, reset=False)

    def test_persistence_claim_is_required(self):
        after = report(11, seq=3, trigger="SELFTEST")
        after["selftest"]["persisted_previous_run"] = False
        with self.assertRaisesRegex(ValueError, "not reported as persisted"):
            verifier.check_transition(report(), after, DEVICE, reset=False)

    def test_missing_selftest_response_is_not_retried(self):
        port = FakePort()
        capture = verifier.Capture(port, io.BytesIO(), [])
        with mock.patch.object(verifier.time, "monotonic", side_effect=[0, 0, 0.2, 0.4, 2]):
            with self.assertRaises(TimeoutError):
                capture.wait_report("SELFTEST", 1)
        self.assertEqual(port.writes, [])

    def test_malformed_report_is_preserved_in_raw_evidence(self):
        port, raw = FakePort(), io.BytesIO()
        port.pending.extend(b"ML_REPORT {broken-json}\n")
        capture = verifier.Capture(port, raw, [])
        with self.assertRaises(ValueError):
            capture.wait_report("boot", 1)
        self.assertIn(b"{broken-json}", raw.getvalue())


if __name__ == "__main__":
    unittest.main()
