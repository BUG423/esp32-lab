from pathlib import Path
import sys
import unittest
from unittest.mock import Mock

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'tools'))
from sensor_probe import ConsoleLines


class ConsoleFraming(unittest.TestCase):
    def test_configuration_ack_survives_partial_read_and_timeout(self):
        port = Mock()
        port.readline.side_effect = [
            b'I (275829) meterlink_bench: MB_C', b'',
            b'ONFIG baud=14400 parity=N slave=2 start=0 function=3 count=1\r\n',
        ]
        console = ConsoleLines(port)
        self.assertEqual(console.readline(), '')
        self.assertEqual(console.readline(), '')
        self.assertIn('MB_CONFIG baud=14400 parity=N slave=2', console.readline())

    def test_keeps_complete_lines_separate_from_next_partial_line(self):
        port = Mock()
        port.readline.side_effect = [b'first\r\nsecond\npart', b'ial\n']
        console = ConsoleLines(port)
        self.assertEqual(console.readline(), 'first')
        self.assertEqual(console.readline(), 'second')
        self.assertEqual(console.readline(), 'partial')
        self.assertEqual(port.readline.call_count, 2)


if __name__ == '__main__':
    unittest.main()
