#!/usr/bin/env python3
"""Measure buffered ESP-side acquisition rates, then continue reading and uploading.

Requires uart485_probe >=0.4 and Windows native Python for a Windows COM port.
OUT/stop.request finishes the active bounded batch, then closes the port.
"""
import argparse
from datetime import datetime
import json
import math
import os
from pathlib import Path
import re
import statistics
import sys
import time

import serial

sys.path.insert(0,str(Path(__file__).resolve().parent))
from ml307_continuous_test import RecordingConsole, cycle_result
from ml307_mqtt_test import SensorUnavailable, TestFailure, run as upload
from rs485_sensor_probe import find_response
from sensor_probe import ConsoleLines


def now():
    return datetime.now().astimezone().isoformat()


def parse_row(line):
    parts = line.split()
    if len(parts) == 10:
        parts.append('')
    if len(parts) != 11 or parts[0] != 'UART485_RATE':
        raise ValueError('invalid rate record')
    keys = ('attempt', 'start_us', 'elapsed_us', 'tx_done', 'rx_bytes', 'crc_valid',
            'exception_code', 'request_echo', 'uart_errors')
    row = dict(zip(keys, map(int, parts[1:10])))
    row['raw_hex'] = parts[10].upper()
    raw = bytes.fromhex(row['raw_hex'])
    reply = find_response(raw, 1, 3, 2, bytes.fromhex('010300000002C40B'))
    row['independently_valid'] = bool(
        row['tx_done'] == 1 and row['rx_bytes'] == 9 and len(raw) == 9
        and row['crc_valid'] == 1 and not row['exception_code']
        and not row['request_echo'] and not row['uart_errors']
        and reply and reply['status'] == 'data_response')
    if row['independently_valid']:
        row['register0'], row['register1'] = reply['registers']
    return row


def metrics(rows, host_seconds):
    if len(rows) < 2 or any(r['attempt'] != i+1 for i, r in enumerate(rows)):
        raise ValueError('incomplete/out-of-order rate records')
    starts = [r['start_us'] for r in rows]
    for previous, current in zip(rows, rows[1:]):
        if current['start_us'] < previous['start_us'] + previous['elapsed_us'] + 4900:
            raise ValueError('timestamps violate required RTU silent interval')
    if host_seconds <= 0:
        raise ValueError('invalid host duration')
    intervals = [(b-a)/1000 for a,b in zip(starts, starts[1:])]
    latency = sorted(r['elapsed_us']/1000 for r in rows)
    good = sum(r['independently_valid'] for r in rows)
    rate = (len(rows)-1)*1e6/(starts[-1]-starts[0])
    return dict(attempts=len(rows), valid=good, failures=len(rows)-good,
                success_rate=good/len(rows), query_hz=rate, valid_hz=rate*good/len(rows),
                host_effective_hz=good/host_seconds, host_seconds=host_seconds,
                acquisition_seconds=(starts[-1]+rows[-1]['elapsed_us']-starts[0])/1e6,
                interval_mean_ms=statistics.mean(intervals),
                latency_p50_ms=statistics.median(latency),
                latency_p95_ms=latency[math.ceil(.95*(len(latency)-1))],
                latency_p99_ms=latency[math.ceil(.99*(len(latency)-1))],
                latency_max_ms=max(latency),
                latest=next((r for r in reversed(rows) if r['independently_valid']),None))


class RateConsole:
    def __init__(self, port, expected, directory):
        self.port, self.expected, self.out = port, expected, directory
        self.lines = ConsoleLines(port)
        self.raw = (directory/'serial.log').open('a',encoding='utf-8')
        self.records = (directory/'records.jsonl').open('a',encoding='utf-8')
        self.batches = (directory/'batches.jsonl').open('a',encoding='utf-8')
        self.index, self.boot_id = 0, None

    def readline(self):
        line = self.lines.readline()
        if line:
            self.raw.write(line+'\n');self.raw.flush()
        return line

    def handshake(self):
        self.port.rts=True;time.sleep(.15);self.port.rts=False
        deadline=time.monotonic()+8
        released=False
        while time.monotonic()<deadline:
            line=self.readline()
            if line.startswith('UART485_RELEASED '):
                released=self.released(line)
            if line.startswith('UART485_READY '):
                fields=dict(re.findall(r'([a-z_]+)=([^ ]+)',line))
                if fields.get('device_id')!=self.expected or not released:
                    raise RuntimeError('board identity/input release mismatch; no probe sent')
                self.boot_id=fields['boot_id'];return
        raise RuntimeError('board identity not confirmed; no probe sent')

    @staticmethod
    def released(line):
        f=dict(re.findall(r'([a-z_]+)=([^ ]+)',line))
        return ({f.get('pin_a'),f.get('pin_b')}=={'17','18'} and
                f.get('input_only_verified')=='true' and
                all(f.get(k)=='0' for k in ('output_a','output_b','peripheral_oe_a','peripheral_oe_b')))

    def batch(self,period,count,phase):
        self.index+=1;started=time.monotonic();rows=[];began=False;released=False
        self.port.write(f'BENCH {period} {count}\n'.encode('ascii'));self.port.flush()
        deadline=started+count*(max(period/1000,.5)+.05)+15
        while time.monotonic()<deadline:
            line=self.readline()
            if line.startswith('UART485_READY ') or line.startswith('UART485_ERROR '):
                raise RuntimeError('unexpected firmware restart/error: '+line)
            if line.startswith('UART485_RATE_BEGIN '):
                f=dict(re.findall(r'([a-z_]+)=([^ ]+)',line))
                if any(f.get(k)!=str(v) for k,v in dict(device_id=self.expected,boot_id=self.boot_id,
                        rx=18,tx=17,baud=9600,period_ms=period,attempts=count).items()):
                    raise RuntimeError('unexpected benchmark configuration')
                began=True
            elif line.startswith('UART485_RELEASED '):
                released=self.released(line)
            elif line.startswith('UART485_RATE '):
                if not began:raise RuntimeError('rate records arrived without matching header')
                r=parse_row(line);r.update(batch=self.index,phase=phase,period_ms=period,
                                          device_id=self.expected,boot_id=self.boot_id)
                rows.append(r);self.records.write(json.dumps(r)+'\n')
            elif line.startswith('UART485_RATE_SUMMARY '):
                summary=json.loads(line.split(' ',1)[1]);break
        else:
            raise RuntimeError('bounded benchmark timed out')
        result=metrics(rows,time.monotonic()-started)
        if (not released or len(rows)!=count or summary['attempts']!=count
                or summary['valid_data']!=result['valid'] or summary['device_id']!=self.expected
                or summary['boot_id']!=self.boot_id or summary['period_ms']!=period
                or summary['first_start_us']!=rows[0]['start_us']
                or summary['last_start_us']!=rows[-1]['start_us']
                or summary['end_us']!=rows[-1]['start_us']+rows[-1]['elapsed_us']):
            raise RuntimeError('benchmark summary/release/raw-record mismatch')
        result.update(time=now(),phase=phase,batch=self.index,period_ms=period,
                      pins_released=True,firmware_summary=summary)
        self.records.flush();self.batches.write(json.dumps(result)+'\n');self.batches.flush()
        return result

    def close(self):
        for f in (self.raw,self.records,self.batches):f.close()


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--port',default='COM8')
    parser.add_argument('--expected-device',required=True)
    parser.add_argument('--out',type=Path,required=True)
    parser.add_argument('--stability-seconds',type=float,default=120)
    parser.add_argument('--cellular',action='store_true')
    args=parser.parse_args()
    args.out.mkdir(parents=True,exist_ok=True)
    if not 30<=args.stability_seconds<=3600:parser.error('invalid stability duration')
    lock=args.out/'running.lock'
    with lock.open('x') as f:f.write(str(os.getpid()))
    state=dict(started_at=now(),pid=os.getpid(),status='starting',phase='sweep',
               port=args.port,device_id=args.expected_device,attempts=0,valid=0,failures=0,
               sweep=[],stability_batches=0,continuous_batches=0,uploads_attempted=0,
               uploads_verified=0,upload_failures=0,latest=None,last_error=None)
    def save():
        state['updated_at']=now();tmp=args.out/'state.tmp'
        tmp.write_text(json.dumps(state,ensure_ascii=False,indent=2)+'\n',encoding='utf-8')
        os.replace(tmp,args.out/'live.state.json')
        print(json.dumps(state,ensure_ascii=False),flush=True)
    def record(r):
        for key in ('attempts','valid','failures'):state[key]+=r[key]
        state['latest_batch']=r
        if r['latest']:state['latest']=r['latest']
        save()
    stop=args.out/'stop.request';reason='stop_requested';rate=None;code=0
    try:
        save()
        port=serial.Serial(port=None,baudrate=115200,timeout=.05,write_timeout=2)
        port.dtr=port.rts=False;port.port=args.port
        with port, (args.out/'cellular.jsonl').open('a',encoding='utf-8') as cell_log:
            rate=RateConsole(port,args.expected_device,args.out);rate.handshake()
            state['status']='testing';save()
            cell=RecordingConsole(port,cell_log);cell.lines=rate.lines
            for period,count in [(1000,10),(500,20),(200,50),(100,100),(50,200),(25,300),(0,300)]:
                if stop.exists():break
                r=rate.batch(period,count,'sweep');state['sweep'].append(r);record(r)
            if not stop.exists():
                candidates=[r for r in state['sweep'] if r['failures']==0]
                if not candidates:raise RuntimeError('no lossless test rate; continuous mode not started')
                best=max(candidates,key=lambda r:r['valid_hz'])
                # 25% period margin over measured saturation and p99 response.
                period=math.ceil(max(1000/best['valid_hz'],best['latency_p99_ms']+5)*1.25)
                state.update(phase='stability',status='testing',recommended_period_ms=period,
                             fastest_tested_hz=best['valid_hz'],stability_started_at=now())
                save();until=time.monotonic()+args.stability_seconds
                while time.monotonic()<until and not stop.exists():
                    r=rate.batch(period,min(200,max(20,round(10000/period))),'stability')
                    state['stability_batches']+=1;record(r)
                    if r['failures']:
                        period=math.ceil(period*1.5)
                        state.update(recommended_period_ms=period,stability_started_at=now())
                        until=time.monotonic()+args.stability_seconds;save()
                        if period>2000:raise RuntimeError('no stable rate within 2 seconds')
                state.update(phase='continuous',status='reading',stability_finished_at=now());save()
                args.host='broker.emqx.io';args.network_wait=15
                args.sensor=True;args.sensor_rx=18;args.sensor_tx=17
                while not stop.exists():
                    r=rate.batch(period,min(200,max(20,round(5000/period))),'continuous')
                    state['continuous_batches']+=1;record(r)
                    if r['failures']:
                        raise RuntimeError('read failures during continuous mode; inspect raw records')
                    if args.cellular and not stop.exists():
                        state.update(status='uploading');state['uploads_attempted']+=1;save()
                        cell.cycle=state['uploads_attempted'];cell.events=[]
                        error=None;started=time.monotonic()
                        try:upload(args,cell)
                        except SensorUnavailable as exc:error=str(exc)
                        except TestFailure as exc:
                            if any(s in str(exc) for s in ('unexpected sensor','sensor query capture incomplete',
                                    'corrupted sensor','invalid raw sensor','sensor register mismatch',
                                    'module did not identify')):raise
                            error=str(exc)
                        result=cycle_result(cell.events,args.expected_device)
                        if result['cleanup_errors']:raise RuntimeError('modem cleanup incomplete')
                        if error is None and result['uploads_verified']!=1:
                            raise RuntimeError('no verified fresh upload in successful cycle')
                        state['uploads_verified']+=result['uploads_verified']
                        state['upload_failures']+=bool(error)
                        state.update(status='reading',last_error=error,last_upload=result,
                                     last_upload_seconds=time.monotonic()-started)
                        if result['latest_verified']:state['latest_verified']=result['latest_verified']
                        save()
    except KeyboardInterrupt:reason='interrupted'
    except Exception as exc:
        state['last_error']=str(exc);reason='controller_or_serial_error';code=1
    finally:
        if rate:rate.close()
        state.update(status='stopped',stopped_at=now(),stop_reason=reason);save()
        lock.unlink(missing_ok=True)
    return code


if __name__=='__main__':
    raise SystemExit(main())
