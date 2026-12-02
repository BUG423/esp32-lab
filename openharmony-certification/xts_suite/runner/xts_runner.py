#!/usr/bin/env python3
"""Run local compatibility models. Results are never official ACTS/certification."""
from __future__ import annotations
import argparse
from collections import Counter
import importlib
import inspect
import json
import math
import multiprocessing as mp
from pathlib import Path
import platform
import sys
import time
import tracemalloc
import unittest
from typing import Any, Type

PROJECT_ROOT = str(Path(__file__).resolve().parents[2])
if PROJECT_ROOT not in sys.path:
    sys.path.insert(0, PROJECT_ROOT)
from xts_suite.core.xts_test_case import XtsTestCase, XtsAssertionError
from xts_suite.runner.report_generator import CtrReportGenerator

MODULE_MAP = {
    "kernel": "xts_suite.acts_mini_system.test_kernel_lite",
    "test_kernel_lite": "xts_suite.acts_mini_system.test_kernel_lite",
    "posix": "xts_suite.acts_mini_system.test_posix_api",
    "test_posix_api": "xts_suite.acts_mini_system.test_posix_api",
    "samgr": "xts_suite.acts_mini_system.test_samgr_lite",
    "test_samgr_lite": "xts_suite.acts_mini_system.test_samgr_lite",
    "storage": "xts_suite.acts_mini_system.test_littlefs_kvstore",
    "test_littlefs_kvstore": "xts_suite.acts_mini_system.test_littlefs_kvstore",
    "littlefs": "xts_suite.acts_mini_system.test_littlefs_kvstore",
    "hdf": "xts_suite.acts_mini_system.test_hdf_drivers",
    "test_hdf_drivers": "xts_suite.acts_mini_system.test_hdf_drivers",
    "communication": "xts_suite.acts_mini_system.test_communication_wifi",
    "test_communication_wifi": "xts_suite.acts_mini_system.test_communication_wifi",
    "wifi": "xts_suite.acts_mini_system.test_communication_wifi",
    "huks": "xts_suite.acts_mini_system.test_huks_security",
    "test_huks_security": "xts_suite.acts_mini_system.test_huks_security",
    "security": "xts_suite.acts_mini_system.test_huks_security",
    "dfx": "xts_suite.acts_mini_system.test_hilog_dfx",
    "hilog": "xts_suite.acts_mini_system.test_hilog_dfx",
    "test_hilog_dfx": "xts_suite.acts_mini_system.test_hilog_dfx"
}

ALL_MODULE_FILES = [
    "xts_suite.acts_mini_system.test_kernel_lite",
    "xts_suite.acts_mini_system.test_posix_api",
    "xts_suite.acts_mini_system.test_samgr_lite",
    "xts_suite.acts_mini_system.test_littlefs_kvstore",
    "xts_suite.acts_mini_system.test_hdf_drivers",
    "xts_suite.acts_mini_system.test_communication_wifi",
    "xts_suite.acts_mini_system.test_huks_security",
    "xts_suite.acts_mini_system.test_hilog_dfx",
]


def _execute(cls, method, connection):
    instance = cls(method)
    start = time.perf_counter()
    tracemalloc.start()
    status, errors = "PASS", []
    setup_ok = False
    try:
        instance.setUp()
        setup_ok = True
        getattr(instance, method)()
    except unittest.SkipTest as exc:
        status, errors = "SKIP", [str(exc)]
    except AssertionError as exc:
        status, errors = "FAIL", [str(exc)]
    except Exception as exc:
        status, errors = "ERROR", [f"{type(exc).__name__}: {exc}"]
    finally:
        if setup_ok:
            try:
                instance.tearDown()
            except Exception as exc:
                status = "ERROR"
                errors.append(f"tearDown: {type(exc).__name__}: {exc}")
    if instance.assertions_failed:
        status = "FAIL"
        errors.append("recorded failed assertions")
    elif status == "PASS" and not instance.assertions_count:
        status, errors = "ERROR", ["test made no recorded assertions"]
    _, peak = tracemalloc.get_traced_memory()
    tracemalloc.stop()
    record = {
        "subsystem": instance.subsystem, "module": instance.module_name,
        "class": cls.__name__, "name": method,
        "description": (getattr(instance, method).__doc__ or "").strip().split("\n")[0],
        "status": status, "duration_ms": (time.perf_counter() - start) * 1000,
        "memory_peak_bytes": peak, "assertions_total": instance.assertions_count,
        "assertions_passed": instance.assertions_passed,
        "assertions_failed": instance.assertions_failed,
        "error_message": "; ".join(errors), "records": instance.assertion_records,
    }
    try:
        connection.send(record)
    finally:
        connection.close()


class XtsTestRunner:
    def __init__(self, output_dir="deliverables/model-results", verbose=True, timeout=10.0, report_format="all"):
        if not math.isfinite(timeout) or timeout <= 0:
            raise ValueError("timeout must be positive and finite")
        if report_format not in ("all", "md", "json", "html"):
            raise ValueError("unknown report format")
        self.output_dir = Path(output_dir)
        self.verbose, self.timeout, self.report_format = verbose, timeout, report_format
        self.test_records = []
        self.subsystem_records = {}
        self.total_assertions = self.passed_assertions = 0

    def discover_test_classes(self, module_name):
        module = importlib.import_module(module_name)
        return [obj for _, obj in inspect.getmembers(module, inspect.isclass)
                if issubclass(obj, XtsTestCase) and obj is not XtsTestCase and obj.__module__ == module.__name__]

    def run_test_method(self, cls, method_name):
        # Terminate an isolated process on timeout, including a hung cleanup.
        context = mp.get_context("fork" if "fork" in mp.get_all_start_methods() else "spawn")
        parent, child = context.Pipe(duplex=False)
        process = context.Process(target=_execute, args=(cls, method_name, child))
        start = time.perf_counter()
        process.start()
        child.close()
        record = None
        try:
            if parent.poll(self.timeout):
                try:
                    record = parent.recv()
                except EOFError:
                    pass
            if record is None:
                record = {"subsystem": cls.subsystem, "module": cls.module_name,
                    "class": cls.__name__, "name": method_name, "description": "",
                    "status": "TIMEOUT" if process.is_alive() else "ERROR",
                    "duration_ms": (time.perf_counter() - start) * 1000,
                    "memory_peak_bytes": 0, "assertions_total": 0,
                    "assertions_passed": 0, "assertions_failed": 0,
                    "error_message": "worker timed out or exited without a result", "records": []}
        finally:
            parent.close()
            if process.is_alive():
                process.terminate()
            process.join(timeout=1)
            if process.is_alive():
                process.kill()
                process.join()
            process.close()
        self.total_assertions += record["assertions_total"]
        self.passed_assertions += record["assertions_passed"]
        return record

    def run_modules(self, module_names):
        self.test_records = []
        self.subsystem_records = {}
        self.total_assertions = self.passed_assertions = 0
        errors = []
        selected = list(dict.fromkeys(module_names))
        start = time.perf_counter()
        for name in selected:
            discovered = 0
            try:
                classes = self.discover_test_classes(name)
                for cls in classes:
                    methods = sorted(m for m in dir(cls) if m.startswith("test_") and callable(getattr(cls, m)))
                    for method in methods:
                        record = self.run_test_method(cls, method)
                        self.test_records.append(record)
                        discovered += 1
                        if self.verbose:
                            print(f"{record['status']:8} {cls.__name__}.{method} {record['error_message']}", flush=True)
            except Exception as exc:
                errors.append(f"{name}: {type(exc).__name__}: {exc}")
            if not discovered:
                errors.append(f"{name}: no tests discovered")
        counts = Counter(r["status"] for r in self.test_records)
        total = len(self.test_records)
        success = total > 0 and counts["PASS"] == total and not errors
        for record in self.test_records:
            sub = self.subsystem_records.setdefault(record["subsystem"], {"subsystem": record["subsystem"],
                "module": record["module"], "total": 0, "passed": 0, "failed": 0, "duration_ms": 0,
                "assertions_total": 0, "assertions_passed": 0})
            sub["total"] += 1
            sub["passed"] += record["status"] == "PASS"
            sub["failed"] += record["status"] != "PASS"
            for key in ("duration_ms", "assertions_total", "assertions_passed"):
                sub[key] += record[key]
        summary = {"total_tests": total, "passed_tests": counts["PASS"],
            "failed_tests": total - counts["PASS"], "status_counts": dict(counts),
            "pass_rate": round(counts["PASS"] * 100 / total, 2) if total else 0,
            "assertions_total": self.total_assertions, "assertions_passed": self.passed_assertions,
            "total_duration_ms": round((time.perf_counter() - start) * 1000, 2),
            "peak_memory_kb": max((r["memory_peak_bytes"] for r in self.test_records), default=0) / 1024,
            "verdict": "MODEL_TESTS_PASSED" if success else "FAILED", "discovery_errors": errors}
        data = {"timestamp": time.strftime("%Y-%m-%d %H:%M:%S UTC", time.gmtime()),
            "summary": summary, "environment": {"scope": "host-model", "host_os": platform.platform(),
            "python": platform.python_version(), "target_device_verified": False, "official_certification": "NOT_ASSESSED"},
            "selected_modules": selected, "expected_modules": ALL_MODULE_FILES,
            "subsystems": list(self.subsystem_records.values()), "test_cases": self.test_records}
        self.output_dir.mkdir(parents=True, exist_ok=True)
        generator = CtrReportGenerator(data)
        for extension, method in (("json", generator.generate_json), ("md", generator.generate_markdown), ("html", generator.generate_html)):
            if self.report_format in ("all", extension):
                method(str(self.output_dir / f"CTR_COMPATIBILITY_TEST_REPORT.{extension}"))
        print(json.dumps(summary, ensure_ascii=False))
        return success


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    group = parser.add_mutually_exclusive_group()
    group.add_argument("--all", action="store_true")
    group.add_argument("--module", action="append", help="repeatable names or comma-separated names")
    parser.add_argument("--output-dir", default="deliverables/model-results")
    parser.add_argument("--format", choices=("all", "md", "json", "html"), default="all")
    parser.add_argument("--timeout", type=float, default=10)
    parser.add_argument("--quiet", action="store_true")
    args = parser.parse_args()
    if not math.isfinite(args.timeout) or args.timeout <= 0:
        parser.error("timeout must be positive and finite")
    modules = []
    if args.module is not None:
        for item in args.module:
            for name in item.split(","):
                name = name.strip().lower()
                if name not in MODULE_MAP:
                    parser.error(f"unknown or empty module: {name!r}")
                modules.append(MODULE_MAP[name])
    else:
        modules = ALL_MODULE_FILES
    output = Path(args.output_dir)
    if not output.is_absolute():
        output = Path(PROJECT_ROOT) / output
    runner = XtsTestRunner(output, not args.quiet, args.timeout, args.format)
    return 0 if runner.run_modules(modules) else 1


if __name__ == "__main__":
    sys.exit(main())
