"""Synthetic collector-negative cases; no device or certification evidence."""
import copy
import unittest
from collect_results import LOCAL_NAMES, upstream_names, validate_evidence

MAC = "00:11:22:33:44:55"


class CollectorTests(unittest.TestCase):
    def setUp(self):
        self.names = upstream_names()
        self.cases = [{"kind": "upstream_compile_overlay", "name": name, "completed": True,
                       "functional_assertions": 0} for name in self.names]
        self.cases += [{"kind": "project_return_contract", "name": name, "completed": True,
                        "passed": True} for name in LOCAL_NAMES]
        self.summary = {"schema": "meterlink.oh.api-preflight.v1", "mac": MAC, "boot_id": "fixture",
                        "backend": "esp_idf", "framework": "project_case_body_bridge",
                        "upstream_release": "OpenHarmony-v4.0-Release",
                        "upstream_acts_commit": "c77464766736dd01da3db368e503983c03032073",
                        "official_xts_run": False, "official_phm_backend": False,
                        "native_openharmony_runtime": False, "upstream_case_count": 16,
                        "upstream_functional_assertions": 0, "upstream_execution_failures": 0,
                        "local_contract_count": 12, "local_contract_failures": 0,
                        "completed": True, "flash_bytes": 16777216, "psram_bytes": 8388608}

    def validate(self, cases=None, summary=None):
        validate_evidence(self.summary if summary is None else summary,
                          self.cases if cases is None else cases, MAC, "fixture", self.names)

    def test_complete_fixture_is_accepted_as_api_preflight_only(self):
        self.validate()

    def test_empty_case_evidence_is_rejected(self):
        with self.assertRaises(ValueError): self.validate(cases=[])

    def test_missing_and_duplicate_cases_are_rejected(self):
        with self.assertRaises(ValueError): self.validate(cases=self.cases[1:] + [self.cases[1]])

    def test_failure_is_not_hidden_by_green_summary(self):
        cases = copy.deepcopy(self.cases)
        cases[-1]["passed"] = False
        with self.assertRaises(ValueError): self.validate(cases=cases)

    def test_fake_native_or_certification_claims_are_rejected(self):
        for flag in ("official_xts_run", "official_phm_backend", "native_openharmony_runtime"):
            with self.subTest(flag=flag), self.assertRaises(ValueError):
                self.validate(summary=self.summary | {flag: True})

    def test_wrong_board_boot_or_revision_is_rejected(self):
        for key, value in (("mac", "wrong-board"), ("boot_id", "stale-boot"),
                           ("upstream_acts_commit", "wrong-source")):
            with self.subTest(key=key), self.assertRaises(ValueError):
                self.validate(summary=self.summary | {key: value})

    def test_zero_or_boolean_counts_are_rejected(self):
        for key, value in (("upstream_case_count", 0), ("local_contract_failures", False),
                           ("local_contract_count", 11)):
            with self.subTest(key=key), self.assertRaises(ValueError):
                self.validate(summary=self.summary | {key: value})


if __name__ == "__main__":
    unittest.main()
