#!/usr/bin/env python3
"""Load the local diagnostic into ESP32-S3 RAM after checking its MAC. No Flash writes."""
import argparse,ctypes,hashlib,json,pathlib,time
from datetime import datetime,timezone
from types import SimpleNamespace
import serial
from esptool.targets.esp32s3 import ESP32S3ROM
from esptool.cmds import load_ram
from esptool.bin_image import LoadFirmwareImage
p=argparse.ArgumentParser();p.add_argument('--image',type=pathlib.Path,required=True);p.add_argument('--sha256',required=True);p.add_argument('--out',type=pathlib.Path,required=True);p.add_argument('--port',default='COM8');p.add_argument('--device',default='ml-b81f3fc62e74');a=p.parse_args()
data=a.image.read_bytes()
if hashlib.sha256(data).hexdigest()!=a.sha256:raise RuntimeError('Image hash mismatch; serial port unopened')
image=LoadFirmwareImage('esp32s3',str(a.image))
allowed=[(0x3fc88000,0x3fd00000),(0x40370000,0x403e0000),(0x50000000,0x50002000)]
if not all(any(lo<=s.addr and s.addr+len(s.data)<=hi for lo,hi in allowed) for s in image.segments):raise RuntimeError('Image contains non-RAM sections')
a.out.mkdir(parents=True,exist_ok=False)
port=serial.Serial(port=None,baudrate=115200,timeout=.5,write_timeout=3);port.dtr=port.rts=False;port.port=a.port;port.open()
if hasattr(ctypes,'windll'):ctypes.windll.kernel32.SetThreadExecutionState(0x80000001)
try:
 esp=ESP32S3ROM(port);esp.connect('default_reset',attempts=7)
 mac=bytes(esp.read_mac()).hex();device='ml-'+mac
 if device!=a.device:raise RuntimeError('Unexpected board; no diagnostic downloaded')
 print('Verified '+device,flush=True);esp.change_baud(460800)
 load_ram(esp,SimpleNamespace(filename=str(a.image)))
 result=dict(device_id=device,sha256=a.sha256,bytes=len(data),flash_written=False,loaded_to_ram=True,loaded_utc=datetime.now(timezone.utc).isoformat(),segments=[dict(address=s.addr,bytes=len(s.data)) for s in image.segments])
 (a.out/'ram-load.json').write_text(json.dumps(result,indent=2)+'\n');print(json.dumps(result),flush=True)
finally:
 port.close()
 if hasattr(ctypes,'windll'):ctypes.windll.kernel32.SetThreadExecutionState(0x80000000)
