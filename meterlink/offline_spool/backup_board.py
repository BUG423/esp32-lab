#!/usr/bin/env python3
"""Read-only MAC-guarded full flash backup. Run with the serial-owning Python."""
import argparse, ctypes, hashlib, json, pathlib, subprocess, sys
from datetime import datetime, timezone
p=argparse.ArgumentParser();p.add_argument('--port',default='COM8');p.add_argument('--output',required=True,type=pathlib.Path);a=p.parse_args()
a.output.mkdir(parents=True,exist_ok=False)
expected='84:c7:bb:54:b1:08'
if sys.platform=='win32':ctypes.windll.kernel32.SetThreadExecutionState(0x80000001)
def run(name,*args):
    cmd=[sys.executable,'-u','-m','esptool','--chip','esp32s3','--port',a.port,'--baud','460800',*args]
    with (a.output/name).open('w',encoding='utf-8') as f:
        proc=subprocess.Popen(cmd,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,text=True)
        lines=[]
        for line in proc.stdout:
            f.write(line);f.flush();lines.append(line)
            if line.startswith('MAC:') and expected not in line.lower():
                proc.terminate();proc.wait();raise RuntimeError('Unexpected MAC; stopped')
        if proc.wait():raise RuntimeError('Read failed: '+name)
    return ''.join(lines)
try:
    ident=run('identity.log','flash_id')
    if expected not in ident.lower() or 'Detected flash size: 16MB' not in ident:raise RuntimeError('Identity/capacity mismatch')
    run('read.log','read_flash','0','0x1000000',str(a.output/'full-flash.bin'))
    data=(a.output/'full-flash.bin').read_bytes()
    if len(data)!=16777216:raise RuntimeError('Incomplete backup')
    result=dict(mac=expected,bytes=len(data),sha256=hashlib.sha256(data).hexdigest(),completed_utc=datetime.now(timezone.utc).isoformat(),write_performed=False)
    (a.output/'manifest.json').write_text(json.dumps(result,indent=2)+'\n');print(json.dumps(result))
finally:
    if sys.platform=='win32':ctypes.windll.kernel32.SetThreadExecutionState(0x80000000)
