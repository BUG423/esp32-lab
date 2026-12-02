#!/usr/bin/env python3
"""Observe UART0; optional explicit STATUS/NET_PAUSE/NET_RESUME controls only.

Does not send AT commands, poll the sensor or configure its pins. Stop this
monitor without stopping standalone firmware by creating OUT/stop.request.
"""
import argparse
from datetime import datetime
import json
import os
from pathlib import Path
import re
import time
import serial


def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--port',required=True);p.add_argument('--out',type=Path,required=True)
    args=p.parse_args();args.out.mkdir(parents=True,exist_ok=True)
    state=dict(pid=os.getpid(),status='starting',port=args.port,bytes=0,commands_sent=0,latest_status=None)
    port=serial.Serial(port=None,baudrate=115200,timeout=.1,write_timeout=2)
    port.dtr=port.rts=False;port.port=args.port
    def save():
        state['updated_at']=datetime.now().astimezone().isoformat()
        tmp=args.out/'state.tmp';tmp.write_text(json.dumps(state,ensure_ascii=False,indent=2)+'\n')
        os.replace(tmp,args.out/'live.state.json');print(json.dumps(state,ensure_ascii=False),flush=True)
    pending=b'';next_save=0
    try:
        with port,(args.out/'serial.log').open('ab',buffering=0) as log,(args.out/'control.log').open('a') as control:
            state['status']='observing'
            while not (args.out/'stop.request').exists():
                data=port.read(4096)
                if data:log.write(data);state['bytes']+=len(data);pending+=data
                while b'\n' in pending:
                    line,_,pending=pending.partition(b'\n');text=line.decode('utf-8',errors='replace').strip()
                    if text.startswith('METERLINK_STATUS '):
                        try:state['latest_status']=json.loads(text.split(' ',1)[1])
                        except ValueError:state['parse_errors']=state.get('parse_errors',0)+1
                request=args.out/'command.request'
                if request.exists():
                    command=request.read_text().strip()
                    if command not in ('STATUS','NET_RESUME') and not re.fullmatch(r'NET_PAUSE [0-9]{1,3}',command):
                        raise ValueError('command not allowed')
                    port.write((command+'\n').encode('ascii'));port.flush()
                    state['commands_sent']+=1;control.write(datetime.now().astimezone().isoformat()+' '+command+'\n');control.flush()
                    request.unlink()
                if time.monotonic()>=next_save:save();next_save=time.monotonic()+2
    except Exception as error:state['last_error']=str(error)
    finally:
        state['status']='stopped';save()


if __name__=='__main__':main()
