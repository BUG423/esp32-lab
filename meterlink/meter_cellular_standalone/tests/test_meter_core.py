"""Cross-check portable C with the independently exercised Python protocols.

Run using the IDF Python environment (which has pyserial for the existing Python
reference helpers). This test performs no serial I/O, networking or device work.
"""
import ctypes as C
from pathlib import Path
import random
import subprocess
import sys
import tempfile
import unittest

PROJECT=Path(__file__).resolve().parents[1]
sys.path.insert(0,str(PROJECT.parent/'tools'))
from ir_meter_protocol import request as reference_meter_request,response as reference_meter_response
from qyira_config import read_frame,write_frame,reboot_frame,mode_values,parse_reply
from qyira_probe import with_modbus_crc

U8=C.c_uint8
U16=C.c_uint16
P8=C.POINTER(U8)


class MeterReply(C.Structure):
    _fields_=[('offset',C.c_size_t),('length',C.c_size_t),('address',U8*6),
              ('control',U8),('error_code',U8),('data_identifier',C.c_uint32),
              ('value_raw',C.c_uint64),('request_echo',C.c_bool)]


class HeadReply(C.Structure):
    _fields_=[('offset',C.c_size_t),('length',C.c_size_t),('register_count',C.c_size_t),
              ('registers',U16*27),('function',U8),('error_code',U8),
              ('request_echo',C.c_bool),('ambiguous_ack',C.c_bool)]


def wire(data):
    return (U8*max(1,len(data)))(*data)


class ReferenceProtocolCrosscheck(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.directory=tempfile.TemporaryDirectory(prefix='meter-protocol-crosscheck-')
        library=Path(cls.directory.name)/'meter_core.so'
        subprocess.run(['gcc','-shared','-fPIC','-std=c11','-Wall','-Wextra','-Werror',
                        '-I',str(PROJECT/'main'),str(PROJECT/'main/meter_core.c'),'-o',str(library)],check=True)
        cls.core=C.CDLL(str(library))
        specs={
            'meter645_make_request':([P8,C.c_size_t,C.c_int,P8],C.c_size_t),
            'meter645_parse_response':([P8,C.c_size_t,C.c_int,P8,C.POINTER(MeterReply)],C.c_int),
            'qyira_make_read':([P8,C.c_size_t,U16,U16],C.c_size_t),
            'qyira_make_mode_write':([P8,C.c_size_t,C.POINTER(U16),U16],C.c_size_t),
            'qyira_make_reboot':([P8,C.c_size_t],C.c_size_t),
            'qyira_parse_response':([P8,C.c_size_t,P8,C.c_size_t,C.POINTER(HeadReply)],C.c_int),
        }
        for name,(args,result) in specs.items():
            getattr(cls.core,name).argtypes=args;getattr(cls.core,name).restype=result
        cls.address=wire(bytes.fromhex('001303000002')[::-1])

    @classmethod
    def tearDownClass(cls):
        cls.directory.cleanup()

    def test_read_only_meter_requests_match_used_python_implementation(self):
        for kind,name in enumerate(['address','energy_2007','voltage_a_2007']):
            out=(U8*64)()
            address=None if kind==0 else self.address
            size=self.core.meter645_make_request(out,len(out),kind,address)
            self.assertEqual(bytes(out[:size]),reference_meter_request(name,None if kind==0 else '001303000002'))

    def test_current_real_meter_frames_decode_to_exact_raw_integers(self):
        cases=[
            (0,'address','68020000031300689306353333364633CB16',0),
            (1,'energy_2007','6802000003130068910833333433755733338016',2442),
            (2,'voltage_a_2007','6802000003130068910633343435A3544616',2170),
        ]
        for kind,name,text,expected in cases:
            data=bytes.fromhex(text);reply=MeterReply()
            self.assertEqual(self.core.meter645_parse_response(wire(data),len(data),kind,self.address,C.byref(reply)),1)
            reference=reference_meter_response(data,name,'001303000002')
            self.assertIsNotNone(reference)
            self.assertEqual(reference['meter_address'],'001303000002')
            self.assertEqual(reply.value_raw,expected)
            if kind:self.assertEqual(round(reference['value']*(100 if kind==1 else 10)),expected)

    def test_head_requests_and_preservation_match_vendor_recovered_python(self):
        rng=random.Random(0x85104150)
        for _ in range(100):
            baseline=[rng.randrange(65536) for _ in range(27)]
            baseline[8]=3;baseline[10]=2
            original=list(baseline);values=(U16*27)(*baseline)
            for mode in range(3):
                out=(U8*64)();size=self.core.qyira_make_mode_write(out,len(out),values,mode)
                self.assertEqual(bytes(out[:size]),write_frame(40009,mode_values(baseline,mode)))
                self.assertEqual(list(values),original)
        for register,count in [(40000,27),(40997,1),(40009,7)]:
            out=(U8*64)();size=self.core.qyira_make_read(out,len(out),register,count)
            self.assertEqual(bytes(out[:size]),read_frame(register,count))
        out=(U8*64)();size=self.core.qyira_make_reboot(out,len(out))
        self.assertEqual(bytes(out[:size]),reboot_frame())

    def test_config_reply_noise_echo_and_every_fragment_boundary(self):
        registers=[(i*1379+0x38)&65535 for i in range(27)]
        request=read_frame(40000,27)
        data=b''.join(x.to_bytes(2,'big') for x in registers)
        frame=with_modbus_crc(b'\xff\x03'+bytes([len(data)])+data)
        raw=b'\x00\x99\xfe'+request+frame+b'\x77'
        reply=HeadReply()
        for end in range(len(frame)):
            self.assertEqual(self.core.qyira_parse_response(wire(frame[:end]),end,wire(request),len(request),C.byref(reply)),0)
        self.assertEqual(self.core.qyira_parse_response(wire(raw),len(raw),wire(request),len(request),C.byref(reply)),1)
        self.assertEqual(list(reply.registers),registers)
        self.assertEqual(reply.offset,3+len(request));self.assertEqual(reply.length,len(frame))
        self.assertTrue(reply.request_echo)
        self.assertEqual(parse_reply(raw,request)['registers'],registers)

    def test_reboot_echo_is_explicitly_ambiguous_and_exception_wins(self):
        request=reboot_frame();reply=HeadReply()
        self.assertEqual(self.core.qyira_parse_response(wire(request),len(request),wire(request),len(request),C.byref(reply)),3)
        self.assertTrue(reply.ambiguous_ack)
        # The existing Python accepts this mirror as an acknowledgement, so its
        # caller always reads back; C makes the same intrinsic ambiguity explicit.
        self.assertTrue(parse_reply(request,request)['acknowledged'])
        raw=request+with_modbus_crc(b'\xff\x86\x03')
        self.assertEqual(self.core.qyira_parse_response(wire(raw),len(raw),wire(request),len(request),C.byref(reply)),2)
        self.assertEqual(reply.error_code,3)


if __name__=='__main__':unittest.main()
