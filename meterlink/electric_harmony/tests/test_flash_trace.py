"""Compile the real diagnostic wrapper; reject stale bytes in its public logs."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest


class FlashTraceTests(unittest.TestCase):
    def test_failed_capture_then_success_does_not_reuse_old_rechecks(self):
        root = Path(__file__).resolve().parents[1]
        with tempfile.TemporaryDirectory(prefix="meterlink-flash-trace-") as directory:
            binary = Path(directory) / "trace_test"
            subprocess.run([
                os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror", "-pedantic",
                "-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-g",
                "-I" + str(root / "tests/flash_trace_stubs"),
                "-I" + str(root / "tests/nvs_stubs"), "-I" + str(root / "main"),
                str(root / "main/flash_trace.c"), str(root / "tests/test_flash_trace.c"),
                "-o", str(binary),
            ], check=True, capture_output=True, text=True, timeout=30)
            output = subprocess.check_output([str(binary)], text=True, timeout=10)
        failed, success, failed_again = output.split("SESSION ")[1:]
        self.assertEqual(failed.count("ML_FLASH_RECHECK "), 2)
        self.assertIn("write=ESP_FAIL", failed)
        self.assertIn("offset=0xf00040", success)
        self.assertIn("write=ESP_OK", success)
        self.assertIn("flash_matches=1", success)
        self.assertNotIn("ML_FLASH_RECHECK ", success)
        self.assertEqual(failed_again.count("ML_FLASH_RECHECK "), 2)
        self.assertIn("offset=0xf00080", failed_again)


if __name__ == "__main__":
    unittest.main()
