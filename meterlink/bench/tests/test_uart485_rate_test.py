from pathlib import Path
import copy
import json
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'tools'))
from uart485_rate_test import metrics, parse_row
from ml307_continuous_test import cycle_result


class RateRecords(unittest.TestCase):
    def test_wire_crc_is_checked_even_when_firmware_claims_valid(self):
        good = parse_row('UART485_RATE 1 1000000 20000 1 9 1 0 0 0 01030400D701804A3B')
        bad = parse_row('UART485_RATE 1 1000000 20000 1 9 1 0 0 0 01030400D701804A00')
        self.assertTrue(good['independently_valid'])
        self.assertEqual((good['register0'], good['register1']), (215, 384))
        self.assertFalse(bad['independently_valid'])
        self.assertNotIn('register0', bad)

    def test_empty_and_echo_are_failures_without_placeholder_measurements(self):
        for line in ('UART485_RATE 1 1000000 500000 1 0 0 0 0 0',
                     'UART485_RATE 1 1000000 500000 1 8 0 0 1 0 010300000002C40B'):
            row = parse_row(line)
            self.assertFalse(row['independently_valid'])
            self.assertNotIn('register0', row)

    def test_device_rate_is_separate_from_host_log_transfer_rate(self):
        row = parse_row('UART485_RATE 1 1000000 20000 1 9 1 0 0 0 01030400D701804A3B')
        result = metrics([row, dict(row, attempt=2, start_us=1050000)], .2)
        self.assertEqual(result['query_hz'], 20)
        self.assertEqual(result['host_effective_hz'], 10)
        self.assertEqual(result['latency_p99_ms'], 20)

    def test_missing_records_and_short_silent_intervals_are_rejected(self):
        row = parse_row('UART485_RATE 1 1000000 20000 1 9 1 0 0 0 01030400D701804A3B')
        for second in (dict(row, attempt=3, start_us=1050000),
                       dict(row, attempt=2, start_us=1021000)):
            with self.assertRaises(ValueError):
                metrics([row, second], 1)


class FreshUploadAccounting(unittest.TestCase):
    def events(self):
        row = dict(device_id='ml-b81f3fc62e74', boot_id='12345678', rx_gpio=18, tx_gpio=17,
                   baud=9600, slave=1, function=3, start_register=0, tx_bytes=8, tx_done=True,
                   rx_bytes=9, request_echo=False, uart_errors=0, exception_code=0,
                   raw_hex='01030400D701804A3B', register0=215, register1=384)
        payload = json.dumps(dict(source='modbus_rtu', **row))
        topic = 'meterlink/uart485/example/nonce/telemetry'
        return [dict(event='sensor_query', records=[row], summary_seen=True, pin_release_verified=True),
                dict(event='at', command='AT+MQTTPUB=5,"'+topic+'","'+payload+'"',
                     rx_text='+MQTTPUB: 5,123,88\r\n+MQTTURC: "puback",5,123,0\r\n'),
                dict(event='cellular_mqtt_verified', time='2026-11-16T13:00:00+08:00',
                     payload_source='fresh_modbus_response', modem_puback=True,
                     independent_pc_received=True, pc_published=False, payload=payload, topic=topic,
                     received_envelopes=[dict(topic=topic, retain=False, payload_hex=payload.encode().hex())])]

    def test_current_valid_frame_ack_and_exact_receipt_are_required(self):
        result = cycle_result(self.events(), 'ml-b81f3fc62e74')
        self.assertEqual((result['sensor_valid'], result['uploads_verified']), (1, 1))

    def test_previous_cycle_success_is_not_counted_without_a_current_sample(self):
        self.assertEqual(cycle_result(self.events()[1:], 'ml-b81f3fc62e74')['uploads_verified'], 0)
        events = self.events()
        events[0]['records'][0]['boot_id'] = 'different'
        self.assertEqual(cycle_result(events, 'ml-b81f3fc62e74')['uploads_verified'], 0)

    def test_wrong_ack_retained_payload_and_unreleased_pins_never_count_as_success(self):
        original = self.events()
        for problem in ('ack', 'retained', 'release', 'payload'):
            events = copy.deepcopy(original)
            if problem == 'ack':events[1]['rx_text'] = '+MQTTPUB: 5,123,88\r\n+MQTTURC: "puback",5,124,0\r\n'
            if problem == 'retained':events[2]['received_envelopes'][0]['retain'] = True
            if problem == 'release':events[0]['pin_release_verified'] = False
            if problem == 'payload':events[2]['received_envelopes'][0]['payload_hex'] = '00'
            self.assertEqual(cycle_result(events, 'ml-b81f3fc62e74')['uploads_verified'], 0, problem)


if __name__ == '__main__':
    unittest.main()
