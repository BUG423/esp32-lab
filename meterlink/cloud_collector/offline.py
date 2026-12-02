"""Application receipts for the durable device spool; no MQTT callback I/O here."""
import hashlib
import json
import re

UNTIMED = 'meterlink.meter_untimed.v1'
STATUS = 'meterlink.status.v1'
OFFLINE_SCHEMA = '''
CREATE TABLE IF NOT EXISTS spool_records(
 device_id TEXT NOT NULL, spool_id TEXT NOT NULL, storage_key INTEGER NOT NULL,
 fingerprint TEXT NOT NULL, PRIMARY KEY(device_id,spool_id,storage_key));
CREATE TABLE IF NOT EXISTS spool_state(
 device_id TEXT NOT NULL, spool_id TEXT NOT NULL, durable_ack INTEGER NOT NULL,
 PRIMARY KEY(device_id,spool_id));
CREATE TABLE IF NOT EXISTS device_status(
 device_id TEXT PRIMARY KEY,received_us INTEGER NOT NULL,payload TEXT NOT NULL);
CREATE TABLE IF NOT EXISTS meter_untimed_samples(
 device_id TEXT NOT NULL,boot_id TEXT NOT NULL,seq INTEGER NOT NULL,
 captured_mono_us INTEGER NOT NULL,received_us INTEGER NOT NULL,
 mask INTEGER NOT NULL,period_ms INTEGER NOT NULL,gap_ms INTEGER NOT NULL,
 energy_raw INTEGER,voltage_raw INTEGER,energy_age_us INTEGER,voltage_age_us INTEGER,
 cycle_us INTEGER NOT NULL,message_id INTEGER NOT NULL,
 PRIMARY KEY(device_id,boot_id,seq));
CREATE INDEX IF NOT EXISTS untimed_received ON meter_untimed_samples(received_us);
'''

def app_contract(p):
    if 'app_ack' not in p:
        return None
    if type(p['app_ack']) is not int or p['app_ack'] != 1 or p.get('schema') not in ('meterlink.meter_batch.v1', UNTIMED):
        raise ValueError('invalid app ACK contract')
    vol, keys = p.get('spool_id'), p.get('storage_keys')
    if not isinstance(vol,str) or not re.fullmatch('[0-9a-f]{16}',vol) or not p['boot_id'].startswith(vol):
        raise ValueError('invalid spool/boot identity')
    if not isinstance(keys,list) or len(keys)!=len(p['samples']) or any(type(k) is not int or not 0<k<2**63 for k in keys):
        raise ValueError('invalid storage keys')
    if type(p.get('first_key')) is not int or type(p.get('last_key')) is not int:raise ValueError('invalid storage range type')
    if any(a>=b for a,b in zip(keys,keys[1:])) or p.get('first_key')!=keys[0] or p.get('last_key')!=keys[-1]:
        raise ValueError('invalid storage range')
    return vol,keys

def fingerprints(p):
    # Absolute monotonic and UTC preserve identity when a reboot changes batch boundaries.
    for key,row in zip(p['storage_keys'],p['samples']):
        sample=[p['boot_id'],row[0],p['mono0_us']+row[1],None if p['t0_us'] is None else p['t0_us']+row[1],*row[2:]]
        yield key,hashlib.sha256(json.dumps(sample,separators=(',',':')).encode()).hexdigest()

def preflight(db,p):
    contract=app_contract(p)
    if not contract:return
    for key,fp in fingerprints(p):
        old=db.execute('SELECT fingerprint FROM spool_records WHERE device_id=? AND spool_id=? AND storage_key=?',(p['device_id'],p['spool_id'],key)).fetchone()
        if old and old[0]!=fp:raise ValueError('conflicting durable storage key')

def receipt(db,p,payload,conflicted=False):
    if not app_contract(p) or conflicted:return None
    device,vol=p['device_id'],p['spool_id']
    watermark=db.execute('SELECT durable_ack FROM spool_state WHERE device_id=? AND spool_id=?',(device,vol)).fetchone()
    low=watermark[0] if watermark else 0
    for key,fp in fingerprints(p):
        if key>low:db.execute('INSERT OR IGNORE INTO spool_records VALUES(?,?,?,?)',(device,vol,key,fp))
    sha=hashlib.sha256(payload).hexdigest()
    return dict(topic=f'meterlink/standalone/{device}/ack',payload=f"v1,{vol},{p['first_key']},{p['last_key']},{sha}")

def decode_special(payload,topic,normal_decode):
    if len(payload)>65536:raise ValueError("message exceeds 64 KiB")
    p=json.loads(payload)
    if not isinstance(p,dict):return None
    if p.get('schema')==UNTIMED:
        if p.get('t0_us') is not None or p.get('clock_error_us') is not None or p.get('clock')!='unsynced' or p.get('app_ack')!=1:
            raise ValueError('untimed readings must preserve unknown UTC')
        temp=dict(p,schema='meterlink.meter_batch.v1',t0_us=0,clock_error_us=0,clock='4g_ntp')
        normal_decode(json.dumps(temp).encode(),topic) # Validate values only; never store synthetic UTC.
        app_contract(p)
        return p
    if p.get('schema')==STATUS:
        dev,boot,vol=p.get('device_id'),p.get('boot_id'),p.get('spool_id')
        if (not isinstance(dev,str) or not re.fullmatch('ml-[0-9a-f]{12}',dev)
            or topic!=f'meterlink/standalone/{dev}/status' or not isinstance(boot,str)
            or not re.fullmatch('[0-9a-f]{32}',boot) or not isinstance(vol,str)
            or not re.fullmatch('[0-9a-f]{16}',vol) or not boot.startswith(vol)):
            raise ValueError('invalid status identity')
        for k in ('pending','capacity','durable_ack','dropped_new','staging_pending','write_failures','period_ms'):
            if type(p.get(k)) is not int or not 0<=p[k]<2**63:raise ValueError('invalid status '+k)
        if not p['capacity'] or p['pending']>p['capacity'] or p['period_ms']>60000:raise ValueError('invalid status capacity/period')
        return p
    return None

def ingest_special(store,p,payload,topic,qos,retained,raw,received):
    device=p['device_id'];boot=p['boot_id']
    preflight(store.db,p)
    with store.db:
        cur=store.db.execute('INSERT INTO messages(received_us,topic,sha256,qos,retained,device_id,boot_id,batch_id,valid,raw_path) VALUES(?,?,?,?,?,?,?,?,1,?)',(received,topic,hashlib.sha256(payload).hexdigest(),qos,int(retained),device,boot,p.get('batch_id',''),raw))
        mid=cur.lastrowid
        if p['schema']==STATUS:
            if retained:raise ValueError('retained status is not a live heartbeat')
            old=store.db.execute('SELECT payload FROM device_status WHERE device_id=?',(device,)).fetchone()
            previous=json.loads(old[0]) if old else {}
            if p['dropped_new']>previous.get('dropped_new',0):store.event('device_cache_drop_reported',device,boot,received,total_reported=p['dropped_new'],previous_reported=previous.get('dropped_new',0))
            if p.get('storage_fault') and not previous.get('storage_fault'):store.event('device_storage_fault',device,boot,received,note='device reports persistent storage fault; inspect before erasing')
            store.db.execute('INSERT INTO device_status VALUES(?,?,?) ON CONFLICT(device_id) DO UPDATE SET received_us=excluded.received_us,payload=excluded.payload',(device,received,json.dumps(p,separators=(',',':'))))
            store.db.execute('INSERT INTO spool_state VALUES(?,?,?) ON CONFLICT(device_id,spool_id) DO UPDATE SET durable_ack=MAX(durable_ack,excluded.durable_ack)',(device,p['spool_id'],p['durable_ack']))
            store.db.execute('DELETE FROM spool_records WHERE device_id=? AND spool_id=? AND storage_key<=?',(device,p['spool_id'],p['durable_ack']))
            return dict(valid=True,added=0,device_id=device,schema=STATUS,message_id=mid)
        known=store.db.execute('SELECT data_schema FROM boots WHERE device_id=? AND boot_id=?',(device,boot)).fetchone()
        if known and known[0]!=UNTIMED:raise ValueError('untimed boot cannot mix clock domains')
        first,last=p['samples'][0][0],p['samples'][-1][0]
        store.db.execute('INSERT INTO boots(device_id,boot_id,first_seen_us,last_received_us,first_seq,max_seq,unique_samples,data_schema) VALUES(?,?,?,?,?,?,0,?) ON CONFLICT(device_id,boot_id) DO UPDATE SET last_received_us=excluded.last_received_us,max_seq=MAX(max_seq,excluded.max_seq)',(device,boot,received,received,first,last,UNTIMED))
        # Untimed history does not replace the current boot or fabricate freshness.
        added=0
        for row in p['samples']:
            seq,delta,mask,period,gap,e,v,ea,va,cycle=row
            values=(p['mono0_us']+delta,mask,period,gap,e,v,ea,va,cycle)
            old=store.db.execute('SELECT captured_mono_us,mask,period_ms,gap_ms,energy_raw,voltage_raw,energy_age_us,voltage_age_us,cycle_us FROM meter_untimed_samples WHERE device_id=? AND boot_id=? AND seq=?',(device,boot,seq)).fetchone()
            if old and tuple(old)!=values:raise ValueError('untimed sample conflict')
            if old:continue
            seen=store.db.execute('SELECT 1 FROM seen_ranges WHERE device_id=? AND boot_id=? AND first_seq<=? AND last_seq>=?',(device,boot,seq,seq)).fetchone()
            store.db.execute('INSERT INTO meter_untimed_samples VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?)',(device,boot,seq,values[0],received,*values[1:],mid))
            if not seen:
                adjacent=store.db.execute('SELECT first_seq,last_seq FROM seen_ranges WHERE device_id=? AND boot_id=? AND first_seq<=? AND last_seq>=?',(device,boot,seq+1,seq-1)).fetchall()
                lo=min([seq]+[a[0] for a in adjacent]);hi=max([seq]+[a[1] for a in adjacent])
                for a in adjacent:store.db.execute('DELETE FROM seen_ranges WHERE device_id=? AND boot_id=? AND first_seq=?',(device,boot,a[0]))
                store.db.execute('INSERT INTO seen_ranges VALUES(?,?,?,?)',(device,boot,lo,hi));added+=1
        store.db.execute('UPDATE boots SET unique_samples=unique_samples+? WHERE device_id=? AND boot_id=?',(added,device,boot))
        ack=receipt(store.db,p,payload)
        if added:store.event('untimed_history_saved',device,boot,received,count=added,first_seq=first,last_seq=last,note='UTC unknown; monotonic timestamp retained')
    return dict(valid=True,added=added,device_id=device,boot_id=boot,schema=UNTIMED,message_id=mid,app_ack=ack)
