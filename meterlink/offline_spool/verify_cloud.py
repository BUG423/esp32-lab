#!/usr/bin/env python3
"""Read-only: compare captured SPOOL_STORED samples with actual raw/SQL history."""
from pathlib import Path
import argparse,base64,hashlib,json,sqlite3,statistics
p=argparse.ArgumentParser();p.add_argument('--input',type=Path,required=True);p.add_argument('--archive',type=Path);p.add_argument('--data-dir',type=Path,default=Path('/root/workspace/meterlink-cloud/data'));a=p.parse_args()
source=json.loads(a.input.read_text());db=sqlite3.connect((a.data_dir/'history.sqlite3').resolve().as_uri()+'?mode=ro',uri=True);db.row_factory=sqlite3.Row
errors=[];checked=0;messages={};evidence={};by_boot={};device='ml-84c7bb54b108'
for entry in source:
 boot,seq=entry['boot_id'],entry['seq'];row=db.execute('SELECT * FROM meter_samples WHERE device_id=? AND boot_id=? AND seq=?',(device,boot,seq)).fetchone()
 if not row:errors.append([boot,seq,'not in SQL']);continue
 msg=db.execute('SELECT * FROM messages WHERE id=?',(row['message_id'],)).fetchone();mk=msg['id']
 if mk not in messages:
  packet=None
  for line in (a.data_dir/msg['raw_path']).read_bytes().splitlines():
   try:r=json.loads(line)
   except ValueError:continue
   if r['received_us']==msg['received_us'] and r['payload_sha256']==msg['sha256']:
    raw=base64.b64decode(r['payload_base64']);assert hashlib.sha256(raw).hexdigest()==msg['sha256'];packet=json.loads(raw);evidence[mk]=dict(r,message_id=mk,raw_path=msg['raw_path']);break
  if packet is None:errors.append([boot,seq,'raw missing']);continue
  messages[mk]=packet
 packet=messages[mk];wire=next((s for s in packet['samples'] if s[0]==seq),None)
 if wire is None:errors.append([boot,seq,'wire missing']);continue
 checks={k:row[k]==entry[k] for k in ('mask','period_ms','gap_ms','energy_raw','voltage_raw','energy_age_us','voltage_age_us','cycle_us')}
 for index,key in enumerate(('mask','period_ms','gap_ms','energy_raw','voltage_raw','energy_age_us','voltage_age_us','cycle_us'),2):checks['wire_'+key]=wire[index]==entry[key]
 checks.update(mono=packet['mono0_us']+wire[1]==entry['captured_us'],utc=packet['t0_us']+wire[1]==row['sampled_us'],energy_utc=row['energy_sampled_us']==row['sampled_us']-row['energy_age_us'],voltage_utc=row['voltage_sampled_us']==row['sampled_us']-row['voltage_age_us'])
 if not all(checks.values()):errors.append([boot,seq,[k for k,v in checks.items() if not v]])
 else:checked+=1
 by_boot.setdefault(boot,[]).append(entry['captured_us'])
boots=[]
for boot,times in by_boot.items():
 n=db.execute('SELECT COUNT(*),MIN(seq),MAX(seq) FROM meter_samples WHERE device_id=? AND boot_id=?',(device,boot)).fetchone();diff=[(b-a)/1e6 for a,b in zip(times,times[1:])];boots.append(dict(boot_id=boot,cloud_count=n[0],first_seq=n[1],last_seq=n[2],range_contiguous=n[0]==n[2]-n[1]+1,captured_count=len(times),mean_sample_seconds=statistics.mean(diff) if diff else None))
s=db.execute('SELECT * FROM device_status WHERE device_id=?',(device,)).fetchone()
result=dict(captured_committed=len(source),checked=checked,errors=errors,boots=boots,status=json.loads(s['payload']) if s else None,raw_packets_verified=len(messages),passed=not errors and checked==len(source))
if a.archive:a.archive.write_text(json.dumps(list(evidence.values()),ensure_ascii=False,indent=2)+"\n")
print(json.dumps(result,ensure_ascii=False,indent=2));raise SystemExit(0 if result['passed'] else 1)
