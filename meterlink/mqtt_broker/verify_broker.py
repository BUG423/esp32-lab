"""Run on the server, before migration; only publish synthetic data under ops/."""
import hashlib,json,pathlib,subprocess,threading,time,uuid
import paho.mqtt.client as mqtt

root=pathlib.Path('/root/workspace/meterlink-mqtt')
credentials=json.loads((root/'credentials.json').read_text())
token=uuid.uuid4().hex;prefix='meterlink/ops/verification/'+token
clients=[]
def client(user=None, password=None, protocol=mqtt.MQTTv5, identifier=None, clean=True):
    args={'client_id':identifier or 'ml-check-'+uuid.uuid4().hex,'protocol':protocol}
    if protocol==mqtt.MQTTv311:args['clean_session']=clean
    c=mqtt.Client(mqtt.CallbackAPIVersion.VERSION2,**args)
    if user is not None:c.username_pw_set(user, password or credentials['accounts'][user])
    c.ready=threading.Event();c.connection_result=None;c.session_present=False
    def connected(c,u,flags,reason,properties):
        c.connection_result=reason.value;c.session_present=flags.session_present;c.ready.set()
    c.on_connect=connected;c.connect('127.0.0.1',1883,30);c.loop_start();clients.append(c)
    if not c.ready.wait(10):raise RuntimeError('MQTT CONNACK timeout')
    return c
def close(c):
    c.disconnect();c.loop_stop()
    if c in clients:clients.remove(c)
def subscribe(c,topic):
    done=threading.Event();reasons=[]
    def subscribed(c,u,mid,codes,properties):reasons.extend(r.value for r in codes);done.set()
    c.on_subscribe=subscribed;c.subscribe(topic,1)
    if not done.wait(10) or not reasons or max(reasons)>2:raise RuntimeError('Subscription rejected')
def properties():
    raw=subprocess.check_output(['systemctl','show','mosquitto','-p','MemoryCurrent','-p','CPUUsageNSec','-p','MainPID'],text=True)
    return {key:int(value) for line in raw.splitlines() for key,value in [line.split('=',1)] if value.isdigit()}
report={'synthetic_topic_prefix':prefix,'synthetic_telemetry_published':False}
try:
    anonymous=client();report['anonymous_connack']=anonymous.connection_result
    assert anonymous.connection_result!=0;close(anonymous)
    wrong=client('meterlink-operator','deliberately-wrong-test-password');report['wrong_password_connack']=wrong.connection_result
    assert wrong.connection_result!=0;close(wrong)
    device=client('ml-b81f3fc62e74');assert device.connection_result==0
    denied=threading.Event();codes=[]
    def published(c,u,mid,reason,props):codes.append(reason.value);denied.set()
    device.on_publish=published;device.publish(prefix+'/not-permitted',b'ACL validation only',qos=1)
    assert denied.wait(10) and codes[-1]==135
    report['device_cross_topic_puback']=codes[-1];close(device)
    receiver=client('meterlink-operator');sender=client('meterlink-operator');received=set();done=threading.Event()
    def message(c,u,msg):
        index=int(bytes(msg.payload).split(b':',1)[0]);received.add(index)
        if len(received)==200:done.set()
    receiver.on_message=message;subscribe(receiver,prefix+'/load')
    before=properties();start=time.monotonic()
    for index in range(200):
        payload=str(index).encode()+b':'+b'x'*1000
        info=sender.publish(prefix+'/load',payload,qos=1);info.wait_for_publish(timeout=5)
        assert info.is_published()
        time.sleep(max(0,start+(index+1)*.05-time.monotonic()))
    assert done.wait(10) and received==set(range(200))
    elapsed=time.monotonic()-start;after=properties()
    report['load_check']={'published':200,'received':len(received),'payload_bytes':1002,'seconds':elapsed,
                          'messages_per_second':200/elapsed,'broker_before':before,'broker_after':after}
    close(receiver);close(sender)
    persistent_id='ml-queue-test-'+token
    dormant=client('meterlink-operator',protocol=mqtt.MQTTv311,identifier=persistent_id,clean=False)
    subscribe(dormant,prefix+'/queued');close(dormant)
    sender=client('meterlink-operator');info=sender.publish(prefix+'/queued',token.encode(),qos=1);info.wait_for_publish(5);assert info.is_published();close(sender)
    subprocess.run(['systemctl','restart','mosquitto'],check=True,timeout=30)
    restored=threading.Event();contents=[]
    # Install callback before connecting so queued packets cannot outrun it.
    dormant=mqtt.Client(mqtt.CallbackAPIVersion.VERSION2,client_id=persistent_id,clean_session=False,protocol=mqtt.MQTTv311)
    dormant.username_pw_set('meterlink-operator',credentials['accounts']['meterlink-operator'])
    session=[]
    def reconnected(c,u,flags,reason,props):session.append(bool(flags.session_present))
    def queued(c,u,msg):contents.append(bytes(msg.payload));restored.set()
    dormant.on_connect=reconnected;dormant.on_message=queued;dormant.connect('127.0.0.1',1883,30);dormant.loop_start();clients.append(dormant)
    assert restored.wait(10) and token.encode() in contents and session==[True]
    report['offline_queue_survived_service_restart']=True;close(dormant)
    cleanup=client('meterlink-operator',protocol=mqtt.MQTTv311,identifier=persistent_id,clean=True);close(cleanup)
    # Pre-create the real private subscriber session before enabling the bridge.
    import sqlite3
    db=sqlite3.connect('file:/root/workspace/meterlink-cloud/data/history.sqlite3?mode=ro',uri=True)
    identity=json.loads(db.execute("SELECT value FROM meta WHERE key='connection'").fetchone()[0])['client_id'];db.close()
    seed=client('meterlink-collector',protocol=mqtt.MQTTv311,identifier=identity,clean=False)
    assert seed.connection_result==0;subscribe(seed,'meterlink/standalone/+/telemetry');close(seed)
    report['collector_session_seeded']=identity;report['broker_final']=properties()
    (root/'verification.json').write_text(json.dumps(report,indent=2)+'\n');print(json.dumps(report),flush=True)
finally:
    for c in clients[:]:close(c)
