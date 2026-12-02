import json
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'tools'))
from mqtt_receive import parse_telemetry
from qyira_probe import validate_response


class ResponseValidation(unittest.TestCase):
    def sample(self):
        return {
            'schema':'meterlink.bench.v1', 'device_id':'test-device', 'seq':1, 'uptime_ms':123,
            'source':'modbus_response', 'meter_reading_valid':False, 'sensor_reading_valid':False,
            'modbus_frame_valid':True, 'raw_hex':'01030400000000FA33', 'raw_length':9,
            'modbus':{'slave':1,'function':3,'register0':0,'register1':0},
        }

    def test_captured_frame(self):
        self.assertEqual(parse_telemetry(json.dumps(self.sample()).encode())['modbus']['register0'], 0)

    def test_tampered_crc(self):
        data=self.sample(); data['raw_hex']='01030400010000FA33'
        with self.assertRaises(ValueError):parse_telemetry(json.dumps(data).encode())

    def test_wrong_decoded_value(self):
        data=self.sample(); data['modbus']['register0']=999
        with self.assertRaises(ValueError):parse_telemetry(json.dumps(data).encode())

    def test_raw_not_meter_reading(self):
        data=self.sample(); data['meter_reading_valid']=True
        with self.assertRaises(ValueError):parse_telemetry(json.dumps(data).encode())

    def test_echo_not_response(self):
        frame=bytes.fromhex('010303E80002447B')
        self.assertFalse(validate_response('modbus_read_holding_1000',frame)['protocol_frame_valid'])

    def test_dlt_echo_not_response(self):
        frame=bytes.fromhex('FEFEFEFE68AAAAAAAAAAAA681300DF16')
        self.assertFalse(validate_response('dlt645_read_address',frame)['protocol_frame_valid'])

    def test_captured_qy_frame(self):
        result=validate_response('modbus_read_holding_1000',bytes.fromhex(self.sample()['raw_hex']))
        self.assertTrue(result['protocol_frame_valid'])
        self.assertFalse(result['meter_reading_valid'])


if __name__ == '__main__':unittest.main()
