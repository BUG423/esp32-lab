"""Known wire bytes and unsafe-pin records must produce reliable diagnosis inputs."""
import json
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
from ttl_sniffer_summary import INPUT_FLAGS, REQUEST, summarize

DEVICE = 'ml-2884858a55d8'
FRAME = bytes.fromhex('01030400D401B0BA2F')  # Historical CRC-verified registers 212,432.


def status(**extra):
    return 'SNIFFER_READY ' + json.dumps({'device_id': DEVICE, 'boot_id': '12345678',
                                         'baud': 9600, 'request_gpio20_bytes': 0,
                                         'response_gpio19_bytes': 0,
                                         'request_uart_errors': 0, 'response_uart_errors': 0,
                                         **INPUT_FLAGS, **extra})


def chunk(pin, seq, raw):
    return 'SNIFFER_RX ' + json.dumps({'device_id': DEVICE, 'boot_id': '12345678',
                                      'gpio': pin, 'seq': seq, 'bytes': len(raw),
                                      'raw_hex': raw.hex()})


class SnifferSummaryTests(unittest.TestCase):
    def test_fragmented_two_channels_reassemble_independently(self):
        text = '\n'.join([status(), chunk(20, 1, REQUEST[:3]), chunk(19, 2, FRAME[:2]),
                          chunk(20, 3, REQUEST[3:]), chunk(19, 4, FRAME[2:])])
        r = summarize(text, DEVICE)
        self.assertTrue(r['capture_clean'])
        self.assertEqual((r['complete_expected_requests'], r['valid_data_replies']), (1, 1))
        self.assertEqual(r['responses'][0]['registers'], [212, 432])


    def test_echo_and_bad_crc_are_not_sensor_data(self):
        bad = bytearray(FRAME)
        bad[-1] ^= 1
        r = summarize('\n'.join([status(), chunk(19, 1, REQUEST + bad)]), DEVICE)
        self.assertEqual(r['valid_data_replies'], 0)
        self.assertEqual(r['request_echoes_on_reply_wire'], 1)


    def test_active_output_is_rejected(self):
        with self.assertRaisesRegex(ValueError, 'GPIO output'):
            summarize(status(gpio20_output_enabled=True), DEVICE)


    def test_wrong_board_is_rejected(self):
        with self.assertRaisesRegex(ValueError, 'identity'):
            summarize(status(), 'ml-b81f3fc62e74')


    def test_dropped_console_chunk_taints_capture(self):
        r = summarize('\n'.join([status(), chunk(20, 1, REQUEST), chunk(20, 3, REQUEST)]), DEVICE)
        self.assertEqual(r['complete_expected_requests'], 2)
        self.assertFalse(r['capture_clean'])
        self.assertEqual(r['missing_console_chunks'], 1)

    def test_missing_counter_is_rejected(self):
        with self.assertRaisesRegex(ValueError, 'sniffer counter'):
            summarize(status(request_uart_errors=None), DEVICE)
