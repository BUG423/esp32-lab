#!/usr/bin/env python3
"""Independent MQTT receiver and optional UART0 diagnostics for standalone firmware.

Never publishes MQTT or sends modem AT commands. Attach UART0 by creating
OUT/attach.serial. OUT/command.request accepts STATUS, NET_PAUSE N, NET_RESUME.
Removing USB leaves the independent MQTT subscriber running.
"""
from datetime import datetime
import argparse
import json
from pathlib import Path
import os
import re
import sys
import threading
import time

import paho.mqtt.client as mqtt
import serial

sys.path.insert(0,str(Path(__file__).resolve().parent))
from buffered_cellular_test import atomic_json
from decode_sensor_batch import expand_batch


def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--out',type=Path,required=True);p.add_argument('--device',required=True)
    p.add_argument('--port',default='COM8');args=p.parse_args();args.out.mkdir(parents=True,exist_ok=True)
    topic=f'meterlink/standalone/{args.device}/telemetry'
    state=dict(pid=os.getpid(),started_at=datetime.now().astimezone().isoformat(),status='monitoring',topic=topic,
               mqtt_connected=False,subscribed=False,mqtt_messages=0,unique_samples=0,duplicate_samples=0,
               sequence_gaps=0,invalid_messages=0,serial_connected=False,latest_status=None,latest_sample=None,
               pc_published=False,serial_commands_sent=0)
    guard=threading.RLock();last_seq={};port=None;pending=b''
    mqtt_log=(args.out/'mqtt.jsonl').open('a',encoding='utf-8')
    serial_log=(args.out/'serial.log').open('a',encoding='utf-8')
    events=(args.out/'monitor.events.jsonl').open('a',encoding='utf-8')
    def event(name,**fields):
        with guard:
            events.write(json.dumps(dict(time=datetime.now().astimezone().isoformat(),event=name,**fields),ensure_ascii=False)+'\n');events.flush()
    def connect(client,userdata,flags,reason,properties):
        with guard:state['mqtt_connected']=not reason.is_failure
        if not reason.is_failure:client.subscribe(topic,qos=1)
    def subscribe(client,userdata,mid,reasons,properties):
        with guard:state['subscribed']=bool(reasons and all(not r.is_failure for r in reasons))
    def disconnect(client,userdata,flags,reason,properties):
        with guard:state['mqtt_connected']=False;state['subscribed']=False
    def message(client,userdata,msg):
        received=time.time_ns()//1000
        with guard:
            state['mqtt_messages']+=1
            mqtt_log.write(json.dumps(dict(received_epoch_us=received,topic=msg.topic,retain=bool(msg.retain),
                qos=msg.qos,payload=bytes(msg.payload).decode('utf-8',errors='replace')),ensure_ascii=False)+'\n');mqtt_log.flush()
            try:
                body=json.loads(msg.payload);samples=expand_batch(body)
                if msg.retain or body['device_id']!=args.device:raise ValueError('unexpected retained/source message')
                for sample in samples:
                    boot=sample['boot_id'];seq=sample['seq'];previous=last_seq.get(boot,0)
                    if seq<=previous:state['duplicate_samples']+=1;continue
                    if previous and seq>previous+1:state['sequence_gaps']+=seq-previous-1
                    if not previous and seq>1:state['first_sample_seq']=seq
                    state['unique_samples']+=1;last_seq[boot]=seq;state['latest_sample']=sample
                state['last_batch_samples']=len(samples)
                state['last_batch_id']=body['batch_id']
                state['latest_sample_age_ms']=(received-samples[-1]['timestamp_us'])/1000
                state['oldest_sample_age_ms']=(received-samples[0]['timestamp_us'])/1000
                state['last_received_at']=datetime.now().astimezone().isoformat()
            except (ValueError,KeyError,TypeError) as error:
                state['invalid_messages']+=1;event('invalid_message',detail=str(error))
    client=mqtt.Client(mqtt.CallbackAPIVersion.VERSION2,client_id='ml-observer-'+str(os.getpid()))
    client.on_connect=connect;client.on_subscribe=subscribe;client.on_disconnect=disconnect;client.on_message=message
    client.connect_timeout=8;client.connect_async('broker.emqx.io',1883,30);client.loop_start()
    keepawake=None
    if os.name=='nt':
        import ctypes
        keepawake=ctypes.windll.kernel32.SetThreadExecutionState;keepawake(0x80000001)
    next_save=0;next_serial=0
    try:
        while not (args.out/'stop.request').exists():
            if port is None and (args.out/'attach.serial').exists() and time.monotonic()>=next_serial:
                try:
                    port=serial.Serial(port=None,baudrate=115200,timeout=.05,write_timeout=2)
                    port.dtr=port.rts=False;port.port=args.port;port.open()
                    state['serial_connected']=True;event('serial_attached',port=args.port)
                except (OSError,serial.SerialException) as error:
                    if port:port.close()
                    port=None;state['serial_connected']=False;next_serial=time.monotonic()+5
                    event('serial_unavailable',detail=str(error))
            if port:
                try:
                    pending+=port.read(4096)
                    while b'\n' in pending:
                        raw,_,pending=pending.partition(b'\n');line=raw.decode('utf-8',errors='replace').rstrip('\r')
                        serial_log.write(line+'\n');serial_log.flush()
                        if line.startswith('METERLINK_STATUS '):
                            with guard:state['latest_status']=json.loads(line.split(' ',1)[1])
                    request=args.out/'command.request'
                    if request.exists():
                        command=request.read_text(encoding='utf-8').strip()
                        if command not in ('STATUS','NET_RESUME') and not re.fullmatch(r'NET_PAUSE [0-9]{1,3}',command):
                            raise ValueError('control command not allowed')
                        port.write((command+'\n').encode('ascii'));port.flush()
                        state['serial_commands_sent']+=1;event('console_control',command=command)
                        request.unlink()
                except (OSError,serial.SerialException,ValueError) as error:
                    event('serial_disconnected',detail=str(error));port.close();port=None
                    state['serial_connected']=False;next_serial=time.monotonic()+5;pending=b''
            else:time.sleep(.1)
            if time.monotonic()>=next_save:
                with guard:
                    state['updated_at']=datetime.now().astimezone().isoformat()
                    try:atomic_json(args.out/'monitor.state.json',state)
                    except OSError as error:state['state_file_error']=str(error)
                    print(json.dumps(state,ensure_ascii=False),flush=True)
                next_save=time.monotonic()+2
    finally:
        if port:port.close()
        client.disconnect();client.loop_stop()
        state['status']='stopped';print(json.dumps(state,ensure_ascii=False),flush=True)
        for f in (mqtt_log,serial_log,events):f.close()
        if keepawake:keepawake(0x80000000)


if __name__=='__main__':main()
