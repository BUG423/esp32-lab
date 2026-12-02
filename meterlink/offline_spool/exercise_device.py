#!/usr/bin/env python3
"""Bounded physical-board test: online -> offline spool -> software reset -> drain."""
import argparse,ctypes,json,pathlib,time
from datetime import datetime,timezone
import serial
p=argparse.ArgumentParser();p.add_argument('--output',required=True,type=pathlib.Path);a=p.parse_args();a.output.mkdir(parents=True,exist_ok=False)
s=serial.Serial(port=None,baudrate=115200,timeout=.05,write_timeout=2);s.dtr=s.rts=False;s.port='COM8'
state=dict(started_utc=datetime.now(timezone.utc).isoformat(),phase='baseline',samples=0,stored=0,acks=0,events=[],boots=[])
start=time.monotonic();phase_start=start;pending=b'';laststatus=0
ctypes.windll.kernel32.SetThreadExecutionState(0x80000001)
def command(c):s.write((c+'\n').encode());s.flush();state['events'].append(dict(command=c,elapsed=round(time.monotonic()-start,3)))
def save():
 tmp=a.output/'state.tmp';tmp.write_text(json.dumps(state,ensure_ascii=False,indent=2)+'\n',encoding='utf-8');tmp.replace(a.output/'state.json')
try:
 with s,(a.output/'serial.log').open('ab',buffering=0) as log:
  command('STATUS')
  while time.monotonic()-start<260:
   now=time.monotonic();raw=s.read(4096)
   if raw:log.write(raw);pending+=raw
   while b'\n' in pending:
    line,_,pending=pending.partition(b'\n');text=line.decode(errors='replace').strip()
    for marker,key in [('METER_SAMPLE ','samples'),('SPOOL_STORED ','stored'),('BATCH_ACKED ','acks')]:
     if text.startswith(marker):state[key]+=1
    if text.startswith('METERLINK_STATUS '):
     try:
      st=json.loads(text.split(' ',1)[1]);state['latest_status']=st
      if st['boot_id'] not in state['boots']:state['boots'].append(st['boot_id'])
     except ValueError:state['parse_errors']=state.get('parse_errors',0)+1
    if text.startswith('SPOOL_STATUS '):
     state['latest_spool_status']=json.loads(text.split(' ',1)[1])
    if state['phase']=='baseline' and text.startswith('BATCH_ACKED ') and state['acks']>=10:
     state['phase']='offline';phase_start=now;state['baseline_status']=state.get('latest_status');command('NET_PAUSE 120')
   if state['phase']=='baseline' and now-start>130:raise RuntimeError('No verified application ACK baseline')
   if state['phase']=='offline' and now-phase_start>30:
    state['offline_status']=state.get('latest_status');state['phase']='recovery';phase_start=now;state['acks_before_reset']=state['acks'];command('STATUS');command('TEST_REBOOT')
   if state['phase']=='recovery' and now-phase_start>100 and len(state['boots'])>=2 and state['acks']>state['acks_before_reset']+10:
    state['phase']='done';command('STATUS');break
   if now-laststatus>5:save();laststatus=now
  state['completed_utc']=datetime.now(timezone.utc).isoformat();state['passed']=state['phase']=='done';save();print(json.dumps(state,ensure_ascii=False))
finally:
 ctypes.windll.kernel32.SetThreadExecutionState(0x80000000)
