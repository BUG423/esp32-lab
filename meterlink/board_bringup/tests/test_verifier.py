"""Synthetic protocol checks; no physical board or USB device is simulated as evidence."""
import importlib.util
from pathlib import Path
import unittest
from unittest import mock

SPEC = importlib.util.spec_from_file_location("bringup_verify", Path(__file__).resolve().parents[1] / "verify.py")
VERIFY = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(VERIFY)
MAC = "00:11:22:33:44:55"


def report(**changes):
    return {"schema": "meterlink.bringup.v1", "mac": MAC, "boot_id": "fixture-a",
            "seq": 1, "flash_size_read_ok": True, "flash_bytes": 16777216,
            "ok": True, **changes}


class FakeSession:
    def __init__(self, *, early_reset=False, lost_storage=False, bad_memory=False):
        self.commands = []
        self.boot = "fixture-a"
        self.seq = 0
        self.counter = 10
        self.early_reset = early_reset
        self.lost_storage = lost_storage
        self.bad_memory = bad_memory

    def request(self, command, **kwargs):
        self.commands.append(command.split(" ", 1)[0])
        self.seq += 1
        item = report(command=command.split(" ", 1)[0], boot_id=self.boot, seq=self.seq)
        if command.startswith("PING "):
            item["token"] = command.split(" ", 1)[1]
            if self.early_reset:
                item["boot_id"] = "fixture-unexpected"
        elif command == "SELFTEST":
            item.update(internal_ram_ok=not self.bad_memory, timer_ok=True, psram_enabled=False)
        elif command == "NVSTEST":
            item.update(previous=self.counter, actual=self.counter + 1, error="ESP_OK")
            self.counter += 1
        elif command == "RESTART":
            self.boot = "fixture-b"
            self.seq = 0
            if self.lost_storage:
                self.counter = 0
        return item


class VerifierTests(unittest.TestCase):
    def test_wrong_mac_is_rejected(self):
        with self.assertRaisesRegex(ValueError, "wrong board"):
            VERIFY.validate(report(mac="ff:ff:ff:ff:ff:ff"), MAC)

    def test_failed_and_malformed_reports_are_rejected(self):
        for changes in ({"ok": False}, {"seq": True}, {"flash_bytes": True},
                        {"flash_size_read_ok": False}, {"boot_id": ""}):
            with self.subTest(changes=changes), self.assertRaises(ValueError):
                VERIFY.validate(report(**changes), MAC)

    def test_healthy_flow_reopens_and_checks_persisted_value(self):
        session, result = FakeSession(), {}
        with mock.patch.object(VERIFY.time, "sleep"):
            VERIFY.exercise(session, result, 3, 2)
        self.assertTrue(result["ok"])
        self.assertEqual(session.commands.count("PING"), 3)
        self.assertEqual(result["post_restart_storage"]["previous"], 12)
        self.assertNotEqual(result["initial_info"]["boot_id"], result["post_restart_info"]["boot_id"])

    def test_unexpected_reset_stops_before_storage(self):
        session = FakeSession(early_reset=True)
        with self.assertRaisesRegex(ValueError, "unexpected restart"):
            VERIFY.exercise(session, {}, 3, 2)
        self.assertNotIn("NVSTEST", session.commands)
        self.assertNotIn("RESTART", session.commands)

    def test_failed_memory_stops_before_storage(self):
        session = FakeSession(bad_memory=True)
        with self.assertRaisesRegex(ValueError, "RAM/timer"):
            VERIFY.exercise(session, {}, 3, 2)
        self.assertNotIn("NVSTEST", session.commands)

    def test_lost_storage_after_restart_fails(self):
        session, result = FakeSession(lost_storage=True), {}
        with mock.patch.object(VERIFY.time, "sleep"), self.assertRaisesRegex(ValueError, "was lost"):
            VERIFY.exercise(session, result, 3, 2)
        self.assertNotIn("ok", result)
        self.assertIn("post_restart_storage", result)

    def test_same_handle_increment_does_not_substitute_for_cross_restart_check(self):
        self.assertEqual(VERIFY.check_storage({"previous": 10, "actual": 11, "error": "ESP_OK"}, 10), 11)
        with self.assertRaisesRegex(ValueError, "was lost"):
            VERIFY.check_storage({"previous": 0, "actual": 1, "error": "ESP_OK"}, 11)

    def test_storage_types_and_exact_readback_are_required(self):
        for before, after, error in ((True, 2, "ESP_OK"), (3, 5, "ESP_OK"),
                                     (3, 4, "ESP_FAIL"), (None, 1, "ESP_OK")):
            with self.subTest(before=before, after=after), self.assertRaises(ValueError):
                VERIFY.check_storage({"previous": before, "actual": after, "error": error})

    def test_counter_rollover(self):
        self.assertEqual(VERIFY.check_storage({"previous": 0xffffffff, "actual": 0, "error": "ESP_OK"}), 0)


if __name__ == "__main__":
    unittest.main()
