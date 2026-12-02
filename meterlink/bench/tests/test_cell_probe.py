from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'tools'))
from cell_probe import classify_reply


class AtReplies(unittest.TestCase):
    def test_captured_echo_is_not_at_success(self):
        result = classify_reply('AT+CPIN?', b'AT+CPIN?\r\n')
        self.assertTrue(result['echo_only'])
        self.assertFalse(result['at_response_confirmed'])
        self.assertFalse(result['command_ok'])

    def test_echo_followed_by_real_response(self):
        result = classify_reply('AT+CPIN?', b'AT+CPIN?\r\n\r\n+CPIN: READY\r\n\r\nOK\r\n')
        self.assertTrue(result['at_response_confirmed'])
        self.assertTrue(result['command_ok'])
        self.assertFalse(result['echo_only'])

    def test_error_proves_response_but_not_command_success(self):
        result = classify_reply('AT+CPIN?', b'\r\n+CME ERROR: 10\r\n')
        self.assertTrue(result['at_response_confirmed'])
        self.assertFalse(result['command_ok'])

    def test_vendor_numeric_success_with_cr_only_termination(self):
        result = classify_reply('AT', b'AT\r\n0\r')
        self.assertEqual(result['at_result'], '0')
        self.assertTrue(result['command_ok'])
        self.assertTrue(result['at_response_confirmed'])

    def test_vendor_numeric_error_is_not_success(self):
        result = classify_reply('AT+UNKNOWN', b'AT+UNKNOWN\r\n4\r')
        self.assertEqual(result['at_result'], '4')
        self.assertTrue(result['at_response_confirmed'])
        self.assertFalse(result['command_ok'])


if __name__ == '__main__':
    unittest.main()
