"""Receive real telemetry from the private broker, without publishing any data."""
import json,pathlib,threading,time,hashlib
import paho.mqtt.client as mqtt

root=pathlib.Path('/root/workspace/meterlink-mqtt')
credentials=json.loads((root/'credentials.json').read_text())
received=[];ready=threading.Event()
c=mqtt.Client(mqtt.CallbackAPIVersion.VERSION2,client_id='ml-private-observer-'+str(time.time_ns()))
c.username_pw_set('meterlink-operator',credentials['accounts']['meterlink-operator'])
def connected(c,u,flags,reason,props):
    if not reason.is_failure:c.subscribe('meterlink/standalone/+/telemetry',1)
def subscribed(c,u,mid,reasons,props):
    if reasons and all(not r.is_failure for r in reasons):ready.set()
def message(c,u,msg):
    packet=json.loads(msg.payload);rows=packet.get('samples',[])
    if not rows or packet.get('device_id') not in ('ml-b81f3fc62e74','ml-84c7bb54b108'):return
    received.append({'received_us':time.time_ns()//1000,'topic':msg.topic,'retained':bool(msg.retain),
        'sha256':hashlib.sha256(msg.payload).hexdigest(),'device_id':packet['device_id'],
        'boot_id':packet['boot_id'],'schema':packet['schema'],'first_seq':rows[0][0],
        'last_seq':rows[-1][0],'count':len(rows),'last_sample_us':packet['t0_us']+rows[-1][1],
        'payload':bytes(msg.payload).decode()})
c.on_connect=connected;c.on_subscribe=subscribed;c.on_message=message
try:
    c.connect('127.0.0.1',1883,30);c.loop_start()
    if not ready.wait(10):raise RuntimeError('Private broker subscription failed')
    end=time.monotonic()+45
    while len(received)<4 and time.monotonic()<end:time.sleep(.2)
finally:
    c.disconnect();c.loop_stop()
(root/'first-private-live-data.json').write_text(json.dumps(received,indent=2)+'\n')
latest={k:v for k,v in received[-1].items() if k!='payload'} if received else None
if latest:latest['sample_age_seconds']=(latest['received_us']-latest['last_sample_us'])/1e6
print(json.dumps({'received_batches':len(received),'received_samples':sum(r['count'] for r in received),
                  'latest':latest,'published':False}),flush=True)
if not received:raise RuntimeError('No real telemetry on private broker; do not switch collector')
