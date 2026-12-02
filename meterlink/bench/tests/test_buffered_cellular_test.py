from pathlib import Path
import json
import sys
import unittest
from unittest.mock import Mock,patch
import tempfile

sys.path.insert(0,str(Path(__file__).resolve().parents[2]/'tools'))
from buffered_cellular_test import TestFailure,decode_sample,deliver_outbox,make_batch,Publisher,atomic_json
from decode_sensor_batch import expand_batch


class BufferedSamples(unittest.TestCase):
    def test_windows_reader_sharing_conflict_retries_without_aborting_delivery(self):
        import os
        replace=os.replace
        with tempfile.TemporaryDirectory() as directory:
            path=Path(directory)/'state.json'
            with patch('buffered_cellular_test.os.replace',side_effect=[PermissionError('sharing conflict'),None]) as mocked, \
                 patch('buffered_cellular_test.time.sleep'):
                atomic_json(path,{'samples':3})
                self.assertEqual(mocked.call_count,2)
            replace(path.with_suffix('.tmp'),path)
            self.assertEqual(json.loads(path.read_text()),{'samples':3})

    def row(self,seq=1):
        return decode_sample(f'STREAM_ROW {seq} {seq*51000} {seq*51000+32000} 215 384 01030400D701804A3B')

    def test_every_timestamp_is_reconstructed_from_actual_device_capture(self):
        rows=[self.row(i) for i in range(1,41)]
        clock=dict(offset_us=1794890000000000,uncertainty_us=5000)
        payload,selected=make_batch(rows,'ml-device','12345678','batch-1',clock)
        self.assertLessEqual(len(payload),1024)
        self.assertGreater(len(selected),1)
        self.assertLess(len(selected),len(rows))
        packet=json.loads(payload)
        expanded=expand_batch(packet)
        for wire,row in zip(packet['samples'],selected):
            self.assertEqual(packet['t0_us']+wire[1],row['captured_us']+clock['offset_us'])
            self.assertEqual(wire[0],row['seq'])
            self.assertEqual(wire[2:],[215,384])
        self.assertEqual([r['timestamp_us'] for r in expanded],
                         [r['captured_us']+clock['offset_us'] for r in selected])

    def test_false_crc_flag_wrong_registers_and_invalid_time_are_rejected(self):
        for line in ('STREAM_ROW 1 51000 83000 215 384 01030400D701804A00',
                     'STREAM_ROW 1 51000 83000 216 384 01030400D701804A3B',
                     'STREAM_ROW 1 51000 50000 215 384 01030400D701804A3B'):
            with self.assertRaises(TestFailure):decode_sample(line)

    def test_duplicate_sequence_and_backwards_time_are_rejected(self):
        row=self.row()
        for second in (row,dict(row,seq=2,captured_us=row['captured_us']-1)):
            with self.assertRaises(TestFailure):
                make_batch([row,second],'d','b','x',dict(offset_us=0,uncertainty_us=0))

    def test_no_cache_ack_if_publishing_or_independent_receipt_fails(self):
        publisher,stream=Mock(),Mock()
        outbox=dict(payload='{}',publish_attempts=1,samples=[self.row()])
        publisher.publish.side_effect=TestFailure('PUBACK without independent receipt')
        with self.assertRaises(TestFailure):deliver_outbox(publisher,stream,outbox)
        stream.ack.assert_not_called()

    def test_retry_uses_identical_payload_and_acknowledges_exact_prefix(self):
        publisher,stream=Mock(),Mock()
        payload,rows=make_batch([self.row(i) for i in range(1,5)],'d','b','x',dict(offset_us=0,uncertainty_us=0))
        outbox=dict(payload=payload.decode(),publish_attempts=2,samples=rows)
        deliver_outbox(publisher,stream,outbox)
        publisher.publish.assert_called_once_with(payload,True)
        stream.ack.assert_called_once_with(4)

    def test_mismatched_puback_never_becomes_a_delivery_receipt(self):
        publisher=object.__new__(Publisher)
        publisher.session=5;publisher.topic='test';publisher.cell=Mock()
        import threading
        publisher.lock=threading.Lock();publisher.received=threading.Event()
        publisher.cell.command.return_value='+MQTTPUB: 5,123,88\r\n+MQTTURC: "puback",5,124,0\r\n'
        with self.assertRaisesRegex(TestFailure,'packet id mismatch'):publisher.publish(b'{}')


if __name__=='__main__':unittest.main()
