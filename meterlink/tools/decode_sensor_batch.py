#!/usr/bin/env python3
"""Expand sensor batch JSON lines from stdin into individual UTC samples.

Deduplication key: (device_id, boot_id, seq). t0_us + dt_us maps the complete
Modbus reply's ESP monotonic time to PC-synchronized UTC Unix microseconds.
"""
from datetime import datetime,timezone
import json
import sys


def expand_batch(packet):
    if (packet.get('schema')!='meterlink.batch.v1'
            or packet.get('fields')!=['seq','dt_us','r0','r1']
            or packet.get('sample_time')!='rx_complete'):
        raise ValueError('unsupported sensor batch schema')
    base=packet['t0_us'];rows=packet['samples']
    if type(base) is not int or not isinstance(rows,list) or not rows:
        raise ValueError('invalid time base or empty samples')
    previous_seq,previous_delta=0,-1;result=[]
    for row in rows:
        if len(row)!=4 or any(type(x) is not int for x in row):raise ValueError('invalid sample')
        seq,delta,r0,r1=row
        if seq<=previous_seq or delta<=previous_delta or not 0<=r0<=65535 or not 0<=r1<=65535:
            raise ValueError('invalid sequence/time/register range')
        timestamp=base+delta
        iso=datetime.fromtimestamp(timestamp//1000000,tz=timezone.utc).replace(microsecond=timestamp%1000000).isoformat()
        result.append(dict(device_id=packet['device_id'],boot_id=packet['boot_id'],seq=seq,
                           timestamp_us=timestamp,timestamp_utc=iso,register0=r0,register1=r1,
                           clock_error_us=packet['clock_error_us'],mapping_confirmed=False))
        previous_seq,previous_delta=seq,delta
    return result


def main():
    for line in sys.stdin:
        if line.strip():
            for sample in expand_batch(json.loads(line)):
                print(json.dumps(sample,ensure_ascii=False))


if __name__=='__main__':main()
