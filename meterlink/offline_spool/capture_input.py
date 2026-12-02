#!/usr/bin/env python3
"""Extract only measurements explicitly committed by the board's flash worker."""
from pathlib import Path
import argparse,json,re
p=argparse.ArgumentParser();p.add_argument('--serial',required=True,type=Path);p.add_argument('--output',required=True,type=Path);a=p.parse_args()
boot=None;data={};stored=set()
for line in a.serial.read_text(errors='replace').splitlines():
 if line.startswith('METERLINK_STATUS '):boot=json.loads(line.split(' ',1)[1])['boot_id']
 if 'METER_AUTONOMOUS_READY' in line:
  m=re.search(r'boot=([0-9a-f]+)',line)
  if m:boot=m[1]
 if line.startswith('METER_SAMPLE '):
  r=json.loads(line.split(' ',1)[1]);data[(boot,r['seq'])]=dict(r,boot_id=boot)
 if line.startswith('SPOOL_STORED '):
  r=json.loads(line.split(' ',1)[1]);stored.add((r['boot_id'],r['seq']))
missing=stored-data.keys()
if missing:raise RuntimeError('No captured source measurement for stored record: '+repr(missing))
records=[data[k] for k in data if k in stored];a.output.write_text(json.dumps(records)+'\n');print(json.dumps(dict(committed=len(stored),extracted=len(records))))
