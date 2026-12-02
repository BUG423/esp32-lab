from pathlib import Path
import json
import sys
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'tools'))
from ml307_mqtt_test import TestFailure, matching_puback, read_sensor_sample, registered, run


class CellularStages(unittest.TestCase):
    def test_home_and_roaming_registration_only(self):
        self.assertTrue(registered('\r\n+CEREG: 0,1\r\nOK\r\n'))
        self.assertTrue(registered('+CEREG: 2,5,"1234","12345678",7'))
        for reply in ('+CEREG: 0,0', '+CEREG: 0,2', '+CEREG: 0,3', 'OK', 'AT+CEREG?'):
            self.assertFalse(registered(reply))

    def test_unregistered_network_never_attempts_mqtt_or_apn_changes(self):
        console = Mock()
        replies = {'AT': 'OK', 'ATI': 'ML307R\r\nOK', 'AT+CPIN?': '+CPIN: READY\r\nOK',
                   'AT+CFUN?': '+CFUN: 1\r\nOK', 'AT+CEREG?': '+CEREG: 0,0\r\nOK',
                   'AT+CSQ': '+CSQ: 99,99\r\nOK'}
        console.command.side_effect = lambda cmd, **kw: replies[cmd]
        with patch('ml307_mqtt_test.mqtt.Client') as pc:
            with self.assertRaisesRegex(TestFailure, 'not registered'):
                run(SimpleNamespace(network_wait=0, host='broker.emqx.io'), console)
            pc.assert_not_called()
        self.assertFalse(any('MQTT' in c.args[0] or 'CGDCONT=' in c.args[0]
                             for c in console.command.call_args_list))

    def test_verified_upload_requires_module_puback_and_exact_pc_receipt(self):
        console = Mock()
        pc = Mock()
        topic = 'meterlink/cellular/ml307r-0123456789abcdef/test'
        payload = b'meterlink-cellular-0123456789abcdef'
        replies = {'AT': 'OK', 'ATI': 'ML307R\r\nOK', 'AT+CPIN?': '+CPIN: READY\r\nOK',
                   'AT+CFUN?': '+CFUN: 1\r\nOK', 'AT+CEREG?': '+CEREG: 0,1\r\nOK',
                   'AT+CGATT?': '+CGATT: 1\r\nOK', 'AT+MIPCALL?': '+MIPCALL: 1,1,"10.0.0.1"\r\nOK',
                   'AT+MQTTSTATE=5': '+MQTTSTATE: 3\r\nOK',
                   'AT+MQTTCFG="encoding",5': '+MQTTCFG: "encoding",0,0\r\nOK'}
        def command(cmd, **kw):
            if cmd.startswith('AT+MQTTCONN='):
                return '+MQTTURC: "conn",5,0\r\nOK'
            if cmd.startswith('AT+MQTTPUB='):
                self.assertIn(payload.decode('ascii'), cmd)
                pc.on_message(pc, None, SimpleNamespace(topic=topic, payload=payload, retain=False))
                return '+MQTTPUB: 5,123,88\r\n+MQTTURC: "puback",5,123,0\r\nOK'
            return replies.get(cmd, 'OK')
        console.command.side_effect = command
        pc.loop_start.side_effect = lambda: pc.on_subscribe(pc, None, 1, [SimpleNamespace(is_failure=False)], None)
        with patch('ml307_mqtt_test.mqtt.Client', return_value=pc), \
             patch('ml307_mqtt_test.uuid.uuid4', return_value=SimpleNamespace(hex='0123456789abcdef')):
            run(SimpleNamespace(network_wait=0, host='broker.emqx.io'), console)
        pc.publish.assert_not_called()
        self.assertTrue(any(c.args[0] == 'cellular_mqtt_verified' for c in console.event.call_args_list))
        self.assertIn('AT+MQTTDISC=5', [c.args[0] for c in console.command.call_args_list])

    def test_puback_requires_matching_packet_id(self):
        self.assertTrue(matching_puback('+MQTTPUB: 5,123,88\r\n+MQTTURC: "puback",5,123,0\r\n'))
        self.assertFalse(matching_puback('+MQTTPUB: 5,123,88\r\n+MQTTURC: "puback",5,124,0\r\n'))
        self.assertFalse(matching_puback('+MQTTURC: "puback",5,123,0\r\n'))

    def test_sensor_upload_requires_fresh_valid_wire_response(self):
        row = {'device_id': 'ml-b81f3fc62e74', 'boot_id': '12345678',
               'rx_gpio': 18, 'tx_gpio': 17, 'baud': 9600, 'slave': 1,
               'function': 3, 'start_register': 0, 'tx_bytes': 8, 'tx_done': True,
               'raw_hex': '01030400F0015E7A68', 'rx_bytes': 9,
               'register0': 240, 'register1': 350}
        released = 'UART485_RELEASED pin_a=18 pin_b=17 output_a=0 output_b=0 peripheral_oe_a=0 peripheral_oe_b=0 input_only_verified=true'
        console = Mock()
        console.lines.readline.side_effect = ['UART485_RESULT ' + json.dumps(row), released,
                                              'UART485_SUMMARY attempts=1 valid_data=1']
        sample = read_sensor_sample(console, row['device_id'])
        self.assertEqual((sample['register0'], sample['register1']), (240, 350))
        self.assertFalse(sample['mapping_confirmed'])
        row.update(raw_hex='', rx_bytes=0)
        console.lines.readline.side_effect = ['UART485_RESULT ' + json.dumps(row), released,
                                              'UART485_SUMMARY attempts=1 valid_data=0']
        with self.assertRaisesRegex(TestFailure, 'no fresh CRC-valid'):
            read_sensor_sample(console, row['device_id'])

    def test_missing_sensor_data_never_constructs_mqtt_publisher(self):
        console = Mock()
        replies = {'AT': 'OK', 'ATI': 'ML307R\r\nOK', 'AT+CPIN?': '+CPIN: READY\r\nOK',
                   'AT+CFUN?': '+CFUN: 1\r\nOK', 'AT+CEREG?': '+CEREG: 0,1\r\nOK',
                   'AT+CGATT?': '+CGATT: 1\r\nOK', 'AT+MIPCALL?': '+MIPCALL: 1,1,"10.0.0.1"\r\nOK'}
        console.command.side_effect = lambda cmd, **kw: replies[cmd]
        args = SimpleNamespace(network_wait=0, host='broker.emqx.io', sensor=True,
                               expected_device='ml-b81f3fc62e74', sensor_rx=18, sensor_tx=17)
        with patch('ml307_mqtt_test.read_sensor_sample', side_effect=TestFailure('no sensor response')), \
             patch('ml307_mqtt_test.mqtt.Client') as pc:
            with self.assertRaisesRegex(TestFailure, 'no sensor response'):
                run(args, console)
            pc.assert_not_called()
        self.assertFalse(any('MQTTPUB' in call.args[0] for call in console.command.call_args_list))


if __name__ == '__main__':
    unittest.main()
