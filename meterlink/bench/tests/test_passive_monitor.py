from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'tools'))
from rs485_passive_monitor import REQUEST, capture, find_response


class PassiveBusCapture(unittest.TestCase):
    def test_reads_fragmented_query_and_reply_without_transmitting(self):
        response = bytes.fromhex('01 03 04 01 0F 01 96 4A 32')

        class ReceiveOnlyPort:
            now = 0
            chunks = iter([REQUEST[:3], REQUEST[3:] + response[:4], response[4:]])

            def read(self, size):
                self.now += 0.1
                return next(self.chunks, b'')

            def write(self, data):
                raise AssertionError('passive listener must not become another bus master')

        port = ReceiveOnlyPort()
        raw = capture(port, 0.5, clock=lambda: port.now)
        self.assertEqual(raw, REQUEST + response)
        parsed = find_response(raw, 1, 3, 2, REQUEST)
        self.assertEqual(parsed['status'], 'data_response')
        self.assertEqual(parsed['registers'], [271, 406])
        self.assertIsNone(find_response(REQUEST, 1, 3, 2, REQUEST))


if __name__ == '__main__':
    unittest.main()
