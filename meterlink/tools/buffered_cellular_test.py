#!/usr/bin/env python3
"""Independent ESP sampling + timestamped FIFO batches over persistent ML307R MQTT.

Native Windows Python is required for a Windows COM port. No PC MQTT publishing.
Create OUT/stop.request for a graceful stop; OUT/pause.request pauses uploads only.
"""
import argparse
from datetime import datetime
import hashlib
import json
import os
from pathlib import Path
import re
import sys
import threading
import time
import uuid

import paho.mqtt.client as mqtt
import serial

sys.path.insert(0,str(Path(__file__).resolve().parent))
from ml307_mqtt_test import Console, TestFailure, matching_puback, registered
from rs485_sensor_probe import find_response
from sensor_probe import ConsoleLines


def now():
    return datetime.now().astimezone().isoformat()


def atomic_json(path,value):
    tmp=path.with_suffix('.tmp')
    tmp.write_text(json.dumps(value,ensure_ascii=False,indent=2)+'\n',encoding='utf-8')
    deadline=time.monotonic()+5
    while True:
        try:
            os.replace(tmp,path);return
        except PermissionError:
            if time.monotonic()>=deadline:raise
            time.sleep(.02)


def decode_sample(line):
    p=line.split()
    if len(p)!=7 or p[0]!='STREAM_ROW':raise TestFailure('corrupted sample line')
    seq,start,captured,r0,r1=map(int,p[1:6]);raw=bytes.fromhex(p[6])
    reply=find_response(raw,1,3,2,bytes.fromhex('010300000002C40B'))
    if (seq<1 or start<0 or captured<=start or captured-start>1500000 or len(raw)!=9
            or not reply or reply['status']!='data_response' or reply['registers']!=[r0,r1]):
        raise TestFailure('sample CRC/timestamp/register mismatch')
    return dict(seq=seq,start_us=start,captured_us=captured,register0=r0,register1=r1,raw_hex=raw.hex().upper())


def make_batch(samples,device,boot,batch_id,clock,limit=1024):
    if not samples:raise TestFailure('empty batch')
    base=samples[0]['captured_us']
    packet=dict(schema='meterlink.batch.v1',device_id=device,boot_id=boot,batch_id=batch_id,
                t0_us=base+clock['offset_us'],mono0_us=base,clock_error_us=clock['uncertainty_us'],
                clock='pc_sync',sample_time='rx_complete',
                fields=['seq','dt_us','r0','r1'],samples=[],mapping_confirmed=False)
    selected=[];payload=None;previous_seq=0;previous_time=-1
    for sample in samples:
        if sample['seq']<=previous_seq or sample['captured_us']<=previous_time:
            raise TestFailure('sample ordering is invalid')
        previous_seq,previous_time=sample['seq'],sample['captured_us']
        packet['samples'].append([sample['seq'],sample['captured_us']-base,
                                  sample['register0'],sample['register1']])
        candidate=json.dumps(packet,separators=(',',':')).encode('ascii')
        if len(candidate)>limit:
            packet['samples'].pop();break
        selected.append(sample);payload=candidate
    if not selected:raise TestFailure('one sample exceeds MQTT payload limit')
    return payload,selected


class LogConsole(Console):
    def event(self,event,**fields):
        if self.log.closed:return
        self.log.write(json.dumps(dict(time=now(),event=event,**fields),ensure_ascii=False)+'\n')
        self.log.flush()


class Stream:
    def __init__(self,cell,expected):
        self.cell,self.port,self.lines,self.expected=cell,cell.port,cell.lines,expected
        self.boot=None

    def send(self,command):
        self.port.write((command+'\n').encode('ascii'));self.port.flush()

    def read(self,deadline):
        while time.monotonic()<deadline:
            line=self.lines.readline()
            if not line:continue
            self.cell.event('stream_line',line=line)
            if line.startswith('UART485_READY ') and self.boot is None:continue
            if line.startswith(('STREAM_ERROR','UART485_ERROR','UART485_READY ')):
                raise TestFailure('stream restarted or rejected command: '+line)
            return line
        raise TestFailure('stream console timeout')

    def request(self,command,prefix,timeout=5):
        self.send(command);deadline=time.monotonic()+timeout
        while True:
            line=self.read(deadline)
            if line.startswith(prefix):return line

    def clock(self):
        candidates=[]
        for _ in range(7):
            before=time.time_ns()//1000;mono=time.monotonic_ns()//1000
            line=self.request('STREAM_CLOCK','STREAM_CLOCK ')
            after=time.time_ns()//1000;elapsed=time.monotonic_ns()//1000-mono
            f=dict(re.findall(r'([a-z_]+)=([^ ]+)',line))
            if f.get('device_id')!=self.expected:raise TestFailure('unexpected board identity')
            if self.boot and f['boot_id']!=self.boot:raise TestFailure('board rebooted; preserve old outbox')
            self.boot=f['boot_id']
            if abs(after-before-elapsed)>20000:continue
            candidates.append(dict(offset_us=(before+after)//2-int(f['monotonic_us']),
                                   uncertainty_us=(after-before+1)//2,synced_at=now(),
                                   boot_id=self.boot,source='pc_utc_roundtrip'))
        if not candidates:raise TestFailure('host UTC changed during clock synchronization')
        best=min(candidates,key=lambda x:x['uncertainty_us'])
        self.cell.event('clock_sync',**best);return best

    def status(self):
        s=json.loads(self.request('STREAM_STATUS','STREAM_STATUS ').split(' ',1)[1])
        if s['device_id']!=self.expected or s['boot_id']!=self.boot:raise TestFailure('unexpected sampler source')
        return s

    def peek(self,count=40):
        self.send(f'STREAM_GET {count}');deadline=time.monotonic()+8;rows=[];header=None
        while True:
            line=self.read(deadline)
            if line.startswith('STREAM_BATCH_BEGIN '):
                header=json.loads(line.split(' ',1)[1])
                if header['device_id']!=self.expected or header['boot_id']!=self.boot:
                    raise TestFailure('unexpected cached sample source')
            elif line.startswith('STREAM_ROW '):
                if header is None:raise TestFailure('sample arrived before batch identity')
                rows.append(decode_sample(line))
            elif line.startswith('STREAM_BATCH_END '):
                f=dict(re.findall(r'([a-z_]+)=([^ ]+)',line))
                if (header is None or len(rows)!=header['count'] or len(rows)!=int(f['count'])
                        or int(f['last_seq'])!=(rows[-1]['seq'] if rows else 0)):
                    raise TestFailure('incomplete cached batch')
                return rows

    def ack(self,last_seq):
        line=self.request(f'STREAM_ACK {self.boot} {last_seq}','STREAM_ACKED ')
        f=dict(re.findall(r'([a-z_]+)=([^ ]+)',line))
        if f.get('boot_id')!=self.boot or int(f['last_seq'])!=last_seq:
            raise TestFailure('cache ACK did not match the verified batch')


class Publisher:
    def __init__(self,cell,host,topic,nonce):
        self.cell,self.host,self.topic,self.nonce=cell,host,topic,nonce
        self.session=None;self.owned=False;self.encoding=None
        self.subscribed=threading.Event();self.received=threading.Event();self.lock=threading.Lock()
        self.expected=None;self.envelopes=[]
        self.pc=mqtt.Client(mqtt.CallbackAPIVersion.VERSION2,client_id='ml-batch-pc-'+nonce)
        self.pc.connect_timeout=8
        self.pc.on_connect=self.on_connect;self.pc.on_subscribe=self.on_subscribe
        self.pc.on_message=self.on_message

    def on_connect(self,client,userdata,flags,reason,properties):
        if not reason.is_failure:client.subscribe(self.topic,qos=1)

    def on_subscribe(self,client,userdata,mid,reasons,properties):
        if reasons and all(not r.is_failure for r in reasons):self.subscribed.set()

    def on_message(self,client,userdata,message):
        with self.lock:
            if message.topic==self.topic and not message.retain and bytes(message.payload)==self.expected:
                self.envelopes.append(dict(topic=message.topic,payload_hex=bytes(message.payload).hex().upper(),
                                           retain=False,qos=message.qos,received_epoch_us=time.time_ns()//1000))
                self.received.set()

    def connect(self):
        c=self.cell;c.configure();c.command('AT')
        if 'ML307R' not in c.command('ATI'):raise TestFailure('unexpected modem model')
        if '+CPIN: READY' not in c.command('AT+CPIN?'):raise TestFailure('SIM not ready')
        if not registered(c.command('AT+CEREG?')):raise TestFailure('network not registered')
        if not re.search(r'\+CGATT:\s*1\b',c.command('AT+CGATT?')):raise TestFailure('packet service not attached')
        if not re.search(r'\+MIPCALL:\s*1,1,',c.command('AT+MIPCALL?')):
            c.command('AT+MIPCALL=1,1',timeout=30,urc=r'\+MIPCALL:\s*1,1,')
        self.pc.connect_async(self.host,1883,30);self.pc.loop_start()
        if not self.subscribed.wait(15):raise TestFailure('independent subscriber unavailable')
        for session in [5,4,3,2,1,0]:
            if re.search(r'\+MQTTSTATE:\s*3\b',c.command(f'AT+MQTTSTATE={session}')):
                self.session=session;break
        if self.session is None:raise TestFailure('no free MQTT session; existing sessions untouched')
        s=self.session
        encoding=c.command(f'AT+MQTTCFG="encoding",{s}')
        match=re.search(r'\+MQTTCFG:\s*"encoding",\s*(\d+),\s*(\d+)',encoding)
        if not match:raise TestFailure('cannot read MQTT encoding')
        self.encoding=(match[1],match[2])
        for command in [f'AT+MQTTCFG="version",{s},4',f'AT+MQTTCFG="ssl",{s},0',
                        f'AT+MQTTCFG="cid",{s},1',f'AT+MQTTCFG="encoding",{s},0,0']:
            c.command(command)
        self.owned=True
        reply=c.command(f'AT+MQTTCONN={s},"{self.host}",1883,"ml-batch-4g-{self.nonce}","",""',
                        timeout=45,urc=rf'\+MQTTURC:\s*"conn",{s},\d+')
        if not re.search(rf'\+MQTTURC:\s*"conn",{s},0\b',reply):raise TestFailure('modem MQTT connection failed')
        c.event('persistent_mqtt_connected',session=s,topic=self.topic,pc_published=False)

    def publish(self,payload,duplicate=False):
        s=self.session
        command=f'AT+MQTTPUB={s},"{self.topic}",1,0,{int(duplicate)},{len(payload)},"{payload.decode("ascii")}"'
        if len(payload)>1024 or len(command.encode('ascii'))>=1280:raise TestFailure('MQTT/bridge byte limit exceeded')
        with self.lock:
            self.expected=payload;self.envelopes=[];self.received.clear()
        started=time.monotonic()
        reply=self.cell.command(command,timeout=20,urc=rf'\+MQTTURC:\s*"puback",{s},\d+,\d+')
        if not matching_puback(reply,s):raise TestFailure('PUBACK packet id mismatch')
        if not self.received.wait(10):raise TestFailure('matching PUBACK without exact independent receipt')
        packet=int(re.search(rf'\+MQTTPUB:\s*{s},\s*(\d+),',reply)[1])
        return dict(packet_id=packet,publish_seconds=time.monotonic()-started,
                    received_envelopes=list(self.envelopes),pc_published=False)

    def recover(self):
        """Only recover the MQTT session allocated by this controller."""
        reply=self.cell.command(f'AT+MQTTSTATE={self.session}')
        if re.search(r'\+MQTTSTATE:\s*2\b',reply):return
        if re.search(r'\+MQTTSTATE:\s*1\b',reply):return  # Modem is already reconnecting.
        if not re.search(r'\+MQTTSTATE:\s*3\b',reply):raise TestFailure('unknown owned MQTT state')
        s=self.session
        reply=self.cell.command(f'AT+MQTTCONN={s},"{self.host}",1883,"ml-batch-4g-{self.nonce}","",""',
                               timeout=45,urc=rf'\+MQTTURC:\s*"conn",{s},\d+')
        if not re.search(rf'\+MQTTURC:\s*"conn",{s},0\b',reply):raise TestFailure('MQTT reconnection pending')

    def close(self):
        if self.owned:
            try:self.cell.command(f'AT+MQTTDISC={self.session}')
            except Exception as e:self.cell.event('cleanup_error',detail=str(e))
        if self.encoding is not None:
            try:self.cell.command(f'AT+MQTTCFG="encoding",{self.session},{self.encoding[0]},{self.encoding[1]}')
            except Exception as e:self.cell.event('cleanup_error',detail=str(e))
        self.pc.disconnect();self.pc.loop_stop()


def deliver_outbox(publisher,stream,outbox):
    receipt=publisher.publish(outbox['payload'].encode('ascii'),outbox['publish_attempts']>1)
    stream.ack(outbox['samples'][-1]['seq'])
    return receipt


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--port',default='COM8');parser.add_argument('--expected-device',required=True)
    parser.add_argument('--out',type=Path,required=True);parser.add_argument('--period-ms',type=int,default=51)
    parser.add_argument('--pause-after-batches',type=int,default=3);parser.add_argument('--pause-seconds',type=float,default=15)
    parser.add_argument('--host',default='broker.emqx.io')
    parser.add_argument('--drain-only',action='store_true',help='upload retained samples without restarting sampling')
    args=parser.parse_args()
    if not 40<=args.period_ms<=2000 or not 0<=args.pause_seconds<=60:parser.error('invalid sampling/pause period')
    args.out.mkdir(parents=True,exist_ok=True);lock=args.out/'running.lock'
    with lock.open('x') as f:f.write(str(os.getpid()))
    state=dict(started_at=now(),pid=os.getpid(),status='starting',device_id=args.expected_device,
               period_ms=args.period_ms,batches_verified=0,samples_verified=0,publish_failures=0,
               pending_outbox_samples=0,pause_done=False,last_error=None)
    nonce_path=args.out/'run.json'
    if nonce_path.exists():nonce=json.loads(nonce_path.read_text())['nonce']
    else:
        nonce=uuid.uuid4().hex[:12];atomic_json(nonce_path,dict(nonce=nonce,device_id=args.expected_device))
    topic=f'meterlink/batch/{args.expected_device}/{nonce}/telemetry';state['topic']=topic
    outbox_path=args.out/'outbox.json';outbox=None;publisher=None;stream=None;port=None;user_stop=False
    keepawake=None
    if os.name=='nt':
        import ctypes
        keepawake=ctypes.windll.kernel32.SetThreadExecutionState
        keepawake(0x80000001)
    def save():
        state['updated_at']=now()
        try:
            atomic_json(args.out/'live.state.json',state)
            state.pop('state_file_error',None)
        except OSError as error:
            # Monitoring failure must never interrupt acquisition/delivery.
            state['state_file_error']=str(error)
        print(json.dumps(state,ensure_ascii=False),flush=True)
    try:
        save()
        with (args.out/'events.jsonl').open('a',encoding='utf-8') as log, (args.out/'samples.jsonl').open('a',encoding='utf-8') as samples_log:
            port=serial.Serial(port=None,baudrate=115200,timeout=.03,write_timeout=3)
            port.dtr=port.rts=False;port.port=args.port;port.open()
            cell=LogConsole(port,log);stream=Stream(cell,args.expected_device)
            clock=stream.clock();state['clock']=clock;state['boot_id']=stream.boot
            status=stream.status()
            if args.drain_only and status['active']:raise TestFailure('stop sampler before drain-only recovery')
            if not status['active'] and not args.drain_only:
                stream.request(f'STREAM_START {args.period_ms}','STREAM_STARTED ')
            elif status['active'] and status['period_ms']!=args.period_ms:raise TestFailure('another sampling period is active')
            publisher=Publisher(cell,args.host,topic,nonce);publisher.connect()
            if outbox_path.exists():
                outbox=json.loads(outbox_path.read_text())
                if outbox['boot_id']!=stream.boot:raise TestFailure('saved outbox belongs to a previous boot; kept on disk')
            last_upload=time.monotonic();last_sync=time.monotonic();last_state=0;previous_status=None
            state['sampler_baseline_valid']=status['valid']
            while not (args.out/'stop.request').exists():
                status=stream.status();state['sensor']=status
                if args.drain_only and status['pending']==0 and outbox is None:break
                if previous_status is not None:
                    span=status['last_capture_us']-previous_status['last_capture_us']
                    gained=status['valid']-previous_status['valid']
                    if span>0 and gained>0:state['sampling_hz']=gained*1e6/span
                previous_status=status
                if status['failures'] or status['dropped_new']:
                    state['sampling_warning']='sampling failures or FIFO overflow; inspect counters'
                if time.monotonic()-last_sync>60:
                    clock=stream.clock();state['clock']=clock;last_sync=time.monotonic()
                pause_file=(args.out/'pause.request').exists()
                if not state['pause_done'] and state['batches_verified']>=args.pause_after_batches and args.pause_seconds:
                    before=stream.status();state.update(status='testing_upload_pause',pause_before=before);save()
                    deadline=time.monotonic()+args.pause_seconds
                    while time.monotonic()<deadline and not (args.out/'stop.request').exists():
                        time.sleep(min(1,max(0,deadline-time.monotonic())))
                        state['sensor']=stream.status();save()
                    after=stream.status();state.update(pause_after=after,pause_done=True)
                    cell.event('upload_pause_test',requested_seconds=args.pause_seconds,before=before,after=after)
                    save();continue
                if pause_file:
                    state['status']='uploads_paused_sampling_continues';save();time.sleep(1);continue
                if outbox is None:
                    if not args.drain_only and status['pending']<30 and (not status['pending'] or time.monotonic()-last_upload<2):
                        state['status']='sampling'
                        if time.monotonic()-last_state>2:save();last_state=time.monotonic()
                        time.sleep(.1);continue
                    rows=stream.peek()
                    if not rows:continue
                    batch_id=nonce+'-'+str(rows[0]['seq'])
                    payload,selected=make_batch(rows,args.expected_device,stream.boot,batch_id,clock)
                    outbox=dict(boot_id=stream.boot,batch_id=batch_id,payload=payload.decode('ascii'),
                                samples=selected,clock=clock,publish_attempts=0)
                    atomic_json(outbox_path,outbox)
                    for sample in selected:
                        sample_epoch=sample['captured_us']+clock['offset_us']
                        samples_log.write(json.dumps(dict(device_id=args.expected_device,boot_id=stream.boot,
                                          batch_id=batch_id,captured_epoch_us=sample_epoch,**sample))+'\n')
                    samples_log.flush()
                state.update(status='uploading',pending_outbox_samples=len(outbox['samples']));save()
                outbox['publish_attempts']+=1;atomic_json(outbox_path,outbox)
                try:
                    receipt=deliver_outbox(publisher,stream,outbox)
                except serial.SerialException:raise
                except TestFailure as error:
                    if any(s in str(error) for s in ('stream restarted','unexpected','cache ACK')):raise
                    state['publish_failures']+=1;state['last_error']=str(error)
                    cell.event('batch_retained_for_retry',batch_id=outbox['batch_id'],detail=str(error))
                    state['status']='retry_wait_sampling_continues';save()
                    try:publisher.recover()
                    except TestFailure as recovery_error:cell.event('recovery_pending',detail=str(recovery_error))
                    time.sleep(3);continue
                # Firmware FIFO is modified only after BOTH delivery proofs exist.
                state['batches_verified']+=1;state['samples_verified']+=len(outbox['samples'])
                state.update(last_error=None,last_publish_seconds=receipt['publish_seconds'],
                             last_batch_samples=len(outbox['samples']),last_batch_payload_bytes=len(outbox['payload'].encode('ascii')),
                             last_verified_seq=outbox['samples'][-1]['seq'],pending_outbox_samples=0,
                             status='sampling',last_verified_at=now())
                cell.event('batch_verified_and_acked',batch_id=outbox['batch_id'],samples=outbox['samples'],
                           payload=outbox['payload'],clock=outbox['clock'],**receipt)
                outbox_path.unlink();outbox=None;last_upload=time.monotonic();save()
            user_stop=True
            stream.request('STREAM_STOP','STREAM_STOPPED ',timeout=6)
            state['sensor']=stream.status();publisher.close();publisher=None
    except KeyboardInterrupt:
        state['last_error']='controller interrupted; device sampling may continue until explicitly stopped'
    except Exception as error:
        state['last_error']=str(error)
    finally:
        if publisher:
            try:publisher.close()
            except Exception:pass
        if port and port.is_open:port.close()
        state.update(status='stopped',stopped_at=now(),stop_reason=('drained' if args.drain_only else 'user_stop') if user_stop else 'controller_error',
                     device_sampling_may_continue=not user_stop)
        save();lock.unlink(missing_ok=True)
        if keepawake:keepawake(0x80000000)
    return 0 if user_stop else 1


if __name__=='__main__':
    raise SystemExit(main())
