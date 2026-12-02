import json
from pathlib import Path
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import Mock

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'tools'))
from ir_meter_protocol import request, response
from ir_meter_watch import Monitor, Outbox
from qyira_probe import dlt645_checksum


def meter_reply(control, payload, address='123456789012'):
    wire = bytes.fromhex(address)[::-1]
    return dlt645_checksum(b'\x68' + wire + bytes([0x68, control, len(payload)]) +
                           bytes((value + 0x33) & 255 for value in payload))


class MeterReadValidation(unittest.TestCase):
    def setUp(self):
        self.di = bytes.fromhex('00 00 01 00')
        self.energy = self.di + bytes.fromhex('56 34 12 00')
        self.frame = meter_reply(0x91, self.energy)

    def test_known_request_matches_existing_probe(self):
        self.assertEqual(request('energy_2007').hex(),
                         'fefefefe68aaaaaaaaaaaa68110433333433ae16')
        self.assertEqual(request('address').hex(),
                         'fefefefe68aaaaaaaaaaaa681300df16')

    def test_complete_energy_reply_after_noise_and_echo(self):
        result = response(b'\x00' + request('energy_2007') + self.frame, 'energy_2007')
        self.assertTrue(result['meter_reading_valid'])
        self.assertEqual(result['meter_address'], '123456789012')
        self.assertEqual(result['value'], 1234.56)

    def test_echo_partial_bad_checksum_and_wrong_meter_are_rejected(self):
        self.assertIsNone(response(request('energy_2007'), 'energy_2007'))
        for length in range(len(self.frame)):
            with self.subTest(length=length):
                self.assertIsNone(response(self.frame[:length], 'energy_2007'))
        corrupted = bytearray(self.frame)
        corrupted[-2] ^= 1
        self.assertIsNone(response(corrupted, 'energy_2007'))
        self.assertIsNone(response(self.frame, 'energy_2007', '000000000001'))

    def test_bad_bcd_wrong_di_and_continuation_are_rejected(self):
        for control, payload in ((0x91, self.di + bytes.fromhex('FA 34 12 00')),
                                 (0x91, b'\x01' + self.energy[1:]),
                                 (0xB1, self.energy)):
            with self.subTest(control=control, payload=payload):
                self.assertIsNone(response(meter_reply(control, payload), 'energy_2007'))

    def test_address_response_is_not_an_energy_reading(self):
        result = response(meter_reply(0x93, bytes.fromhex('12 90 78 56 34 12')), 'address')
        self.assertEqual(result['status'], 'meter_address')
        self.assertFalse(result['meter_reading_valid'])

    def test_exception_response_is_not_an_energy_reading(self):
        result = response(meter_reply(0xD1, b'\x02'), 'energy_2007')
        self.assertEqual(result['status'], 'meter_exception')
        self.assertFalse(result['meter_reading_valid'])

    def test_1997_energy_response(self):
        result = response(meter_reply(0x81, bytes.fromhex('10 90 56 34 12 00')), 'energy_1997')
        self.assertTrue(result['meter_reading_valid'])
        self.assertEqual(result['value'], 1234.56)

    def test_combined_energy_and_voltage_have_distinct_di_unit_and_scale(self):
        result = response(meter_reply(0x91, bytes.fromhex('00 00 00 00 56 34 12 00')),
                          'energy_total_2007')
        self.assertEqual(result['name'], 'combined_active_energy')
        self.assertEqual(result['value'], 1234.56)
        self.assertEqual(result['unit'], 'kWh')
        result = response(meter_reply(0x91, bytes.fromhex('00 01 01 02 01 22')),
                          'voltage_a_2007')
        self.assertEqual(result['status'], 'meter_measurement')
        self.assertEqual(result['value'], 220.1)
        self.assertEqual(result['unit'], 'V')
        self.assertIsNone(response(self.frame, 'voltage_a_2007'))

    def test_longer_wakeup_preserves_frame_and_checksum(self):
        self.assertEqual(request('energy_2007', wake_bytes=16),
                         b'\xfe' * 12 + request('energy_2007'))
        for count in (0, 3, 33):
            with self.assertRaises(ValueError):request('energy_2007', wake_bytes=count)


class DurableOutbox(unittest.TestCase):
    def test_unacknowledged_events_survive_restart(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / 'outbox.sqlite3'
            spool = Outbox(path)
            spool.put({'event_id': 'test-1', 'meter_reading_valid': False})
            first = spool.first()
            spool.close()
            spool = Outbox(path)
            self.assertEqual(spool.first(), first)
            self.assertEqual(json.loads(first[1])['event_id'], 'test-1')
            spool.acknowledge(first[0])
            self.assertEqual(spool.count(), 0)
            spool.close()


class MonitorLifecycle(unittest.TestCase):
    def test_monitor_starts_with_callable_run_and_does_not_promote_cached_zeroes(self):
        with tempfile.TemporaryDirectory() as directory:
            args = SimpleNamespace(state_dir=Path(directory), port='test', host='localhost',
                                   mqtt_port=1883, topic='test/ir', address=None,
                                   device='test', slave=1, register=1000)
            monitor = Monitor(args)
            try:
                self.assertTrue(callable(monitor.run))
                monitor.log = Mock()
                monitor.alert = Mock()
                monitor.exchange = lambda *unused: (bytes.fromhex('01 03 04 00 00 00 00 FA 33'),
                                                     {'status': 'data_response', 'registers': [0, 0]})
                monitor.read_cache(None)
                result = json.loads(monitor.outbox.first()[1])
                self.assertEqual(result['event'], 'head_cache')
                self.assertFalse(result['meter_reading_valid'])
                self.assertEqual(result['freshness'], 'unknown')
                self.assertEqual(result['float32_be_candidate'], 0)
                monitor.exchange = lambda *unused: (bytes.fromhex('01 03 04 41 C3 5C 29 E6 ED'),
                                                     {'status': 'data_response', 'registers': [16835, 23593]})
                monitor.read_cache(None)
                event = monitor.state['last_event']
                self.assertAlmostEqual(event['float32_be_candidate'], 24.42, places=5)
                self.assertEqual(event['event'], 'head_cache_changed')
                self.assertFalse(event['meter_reading_valid'])
            finally:
                monitor.outbox.close()
                monitor.output.close()
                monitor.console.close()


if __name__ == '__main__':
    unittest.main()
