from pathlib import Path
import struct
import sys
import unittest
from unittest.mock import Mock, patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'tools'))
from qyira_config import (Head, ProtocolError, UNLOCK, decode_config, mode_values,
                          parse_reply, read_frame, reboot_frame, write_frame)
from qyira_probe import with_modbus_crc


BASELINE = [0, 30, 1, 49664, 0, 1200, 3000, 300, 3, 1, 2, 3, 0,
            0, 1, 0, 83, 0, 4, 0, 1, 0, 60, 33553, 1, 1, 30]


class ConfigProtocol(unittest.TestCase):
    def test_read_uses_actual_pdu_address_and_vendor_slave(self):
        frame = read_frame(40000, 27)
        self.assertEqual(frame[:6], bytes.fromhex('FF 03 9C 40 00 1B'))
        self.assertEqual(reboot_frame()[:6], bytes.fromhex('FF 06 A0 27 00 01'))
        self.assertEqual(UNLOCK, b'QCMD_8510415033323531390F00A3A61543020078_FACTORY\r\n')

    def test_real_configuration_decodes_without_mixing_modes(self):
        config = decode_config(BASELINE)
        self.assertEqual(config['rs485_baud'], 115200)
        self.assertEqual(config['ir_baud'], 1200)
        self.assertEqual(config['run_mode_name'], 'cyclic')
        self.assertEqual(config['ir_anti_interference'], 0)
        self.assertEqual(config['task_count'], 83)

    def test_mode_write_preserves_all_six_neighbouring_fields(self):
        for mode in range(3):
            values = mode_values(BASELINE, mode)
            expected = BASELINE[9:16]
            expected[1] = mode
            self.assertEqual(values, expected)
            frame = write_frame(40009, values)
            self.assertEqual(frame[:7], bytes.fromhex('FF 10 9C 49 00 07 0E'))
            self.assertEqual(list(struct.unpack('>7H', frame[7:-2])), expected)
        self.assertEqual(BASELINE[10], 2)

    def test_noise_echo_and_partial_responses(self):
        req = read_frame(40000, 27)
        reply = with_modbus_crc(b'\xff\x03\x36' + struct.pack('>27H', *BASELINE))
        for length in range(len(reply)):
            self.assertIsNone(parse_reply(reply[:length], req))
        self.assertIsNone(parse_reply(req, req))
        self.assertEqual(parse_reply(b'noise' + req + reply, req)['registers'], BASELINE)
        corrupt = reply[:-2] + bytes((reply[-2] ^ 1, reply[-1]))
        self.assertIsNone(parse_reply(corrupt, req))
        self.assertIsNone(parse_reply(with_modbus_crc(b'\x01' + reply[1:-2]), req))

    def test_write_ack_must_match_address_and_count(self):
        req = write_frame(40009, mode_values(BASELINE, 0))
        self.assertEqual(parse_reply(with_modbus_crc(req[:6]), req), {'acknowledged': True})
        self.assertIsNone(parse_reply(with_modbus_crc(bytes.fromhex('FF 10 9C 49 00 06')), req))
        self.assertIsNone(parse_reply(req, req))
        self.assertEqual(parse_reply(with_modbus_crc(bytes.fromhex('FF 90 02')), req), {'exception': 2})

    def test_invalid_register_ranges_are_rejected(self):
        for address, count in ((-1, 1), (65535, 2), (0, 0), (0, 126)):
            with self.assertRaises(ValueError):
                read_frame(address, count)
        with self.assertRaises(ValueError):
            mode_values(BASELINE, 3)


class SwitchVerification(unittest.TestCase):
    def make_head(self):
        head = Head(Mock())
        head.unlock = Mock()
        head.modbus = Mock()
        head.reboot = Mock()
        head.event = Mock()
        return head

    def test_write_readback_and_persistence_before_success(self):
        target = list(BASELINE)
        target[10] = 0
        head = self.make_head()
        head.read = Mock(side_effect=[list(BASELINE), target, target])
        head.switch(BASELINE, 0)
        head.modbus.assert_called_once_with(write_frame(40009, mode_values(BASELINE, 0)))
        self.assertEqual(head.reboot.call_count, 2)
        head.event.assert_called_once_with('mode_verified', mode=0, all_other_registers_preserved=True)

    def test_preexisting_unrelated_changes_block_write(self):
        changed = list(BASELINE)
        changed[5] = 2400
        head = self.make_head()
        head.read = Mock(return_value=changed)
        with self.assertRaises(ProtocolError):
            head.switch(BASELINE, 0)
        head.modbus.assert_not_called()
        head.reboot.assert_not_called()

    def test_write_ack_without_actual_change_is_not_success(self):
        head = self.make_head()
        head.read = Mock(return_value=list(BASELINE))
        with self.assertRaises(ProtocolError):
            head.switch(BASELINE, 0)
        head.event.assert_not_called()

    def test_reboot_persistence_failure_is_reported(self):
        target = list(BASELINE)
        target[10] = 0
        head = self.make_head()
        head.read = Mock(side_effect=[list(BASELINE), target, list(BASELINE)])
        with self.assertRaises(ProtocolError):
            head.switch(BASELINE, 0)
        head.event.assert_not_called()

    def test_restoring_already_original_mode_avoids_flash_write(self):
        head = self.make_head()
        head.read = Mock(return_value=list(BASELINE))
        head.switch(BASELINE, 2)
        head.modbus.assert_not_called()

    def test_downstream_failure_still_restores_original_mode(self):
        head = self.make_head()
        head.switch = Mock()
        head.meter_trial = Mock(side_effect=ProtocolError('meter timed out'))
        with self.assertRaises(ProtocolError):
            head.trial(BASELINE)
        self.assertEqual([c.args[1] for c in head.switch.call_args_list], [0, 2])
        self.assertNotIn('trial_complete', [c.args[0] for c in head.event.call_args_list])

    def test_unknown_or_different_identity_does_not_replace_known_meter(self):
        head = self.make_head()
        head.exchange = Mock(return_value={'meter_address': '001303000002'})
        with self.assertRaises(ProtocolError):
            head.meter_trial('000000000001')
        self.assertEqual(head.exchange.call_count, 1)


if __name__ == '__main__':
    unittest.main()
