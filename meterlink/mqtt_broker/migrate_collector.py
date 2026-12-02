"""Server-side cutover, after a persistent private subscription was seeded.

PAYLOAD_FILES is supplied by the deployment wrapper. Only service configuration
and receive code change; the existing database remains the authoritative history.
"""
import base64,json,os,pathlib,shutil,sqlite3,subprocess,time
from datetime import datetime,timezone

project=pathlib.Path('/root/workspace/meterlink-cloud')
broker=pathlib.Path('/root/workspace/meterlink-mqtt')
backup=project/'backups/20261127T010913Z-private-mqtt'
backup.mkdir(parents=True,exist_ok=True)
live=json.loads((broker/'first-private-live-data.json').read_text())
if not live or not (broker/'verification.json').exists():
    raise RuntimeError('Private broker must pass policy/persistence and real-data checks before migration')
for name,encoded in PAYLOAD_FILES.items():
    target=project/name;target.parent.mkdir(parents=True,exist_ok=True)
    if target.exists():
        old=backup/name;old.parent.mkdir(parents=True,exist_ok=True);shutil.copy2(target,old)
    temporary=target.with_suffix(target.suffix+'.new');temporary.write_bytes(base64.b64decode(encoded));os.replace(temporary,target)
tests=subprocess.run([str(project/'.venv/bin/python'),'-m','unittest','discover','-s','tests','-v'],cwd=project,capture_output=True,text=True,timeout=60)
(broker/'collector-tests.log').write_text(tests.stdout+tests.stderr)
if tests.returncode:raise RuntimeError('Updated collector tests failed; live service remains on original configuration')
credential=json.loads((broker/'credentials.json').read_text())
secret=broker/'collector.password';descriptor=os.open(secret,os.O_WRONLY|os.O_CREAT|os.O_TRUNC,0o600)
with os.fdopen(descriptor,'w') as f:f.write(credential['accounts']['meterlink-collector']+'\n')
os.chmod(secret,0o600)
def snapshot():
    db=sqlite3.connect((project/'data/history.sqlite3').as_uri()+'?mode=ro',uri=True,timeout=15);db.row_factory=sqlite3.Row
    device=dict(db.execute('SELECT * FROM devices WHERE device_id=?',('ml-b81f3fc62e74',)).fetchone())
    boot=dict(db.execute('SELECT * FROM boots WHERE device_id=? AND boot_id=?',(device['device_id'],device['current_boot'])).fetchone())
    meta={r['key']:json.loads(r['value']) for r in db.execute('SELECT * FROM meta')}
    event=db.execute('SELECT * FROM events WHERE kind=? ORDER BY id DESC LIMIT 1',('collector_started',)).fetchone()
    result={'observed_us':time.time_ns()//1000,'device':device,'boot':boot,'meta':meta,'collector_start':dict(event) if event else None}
    if result['collector_start']:result['collector_start']['details']=json.loads(result['collector_start']['details'])
    db.close();return result
before=snapshot();(broker/'pre-migration.json').write_text(json.dumps(before,indent=2)+'\n')
dropin=pathlib.Path('/etc/systemd/system/meterlink-collector.service.d/private-mqtt.conf');dropin.parent.mkdir(exist_ok=True)
prior=dropin.read_bytes() if dropin.exists() else None
config='''[Service]
ExecStart=
ExecStart=/root/workspace/meterlink-cloud/.venv/bin/python -u /root/workspace/meterlink-cloud/collector.py run --host 127.0.0.1 --port 1883 --username meterlink-collector --password-file /root/workspace/meterlink-mqtt/collector.password --data-dir /root/workspace/meterlink-cloud/data --retention-days 7 --raw-retention-days 3 --max-data-mb 2048 --min-free-mb 512
'''
try:
    temporary=dropin.with_suffix('.new');temporary.write_text(config);os.replace(temporary,dropin)
    subprocess.run(['systemctl','daemon-reload'],check=True,timeout=25)
    subprocess.run(['systemctl','restart','meterlink-collector'],check=True,timeout=40)
    deadline=time.monotonic()+60;after=None
    while time.monotonic()<deadline:
        after=snapshot();details=(after['collector_start'] or {}).get('details',{})
        progressed=after['boot']['boot_id']!=before['boot']['boot_id'] or after['boot']['max_seq']>before['boot']['max_seq']+30
        if (after['meta'].get('connection',{}).get('connected') and
            details.get('broker')=='127.0.0.1' and details.get('authenticated') and progressed and
            after['observed_us']-after['device']['last_received_us']<12_000_000):break
        time.sleep(.5)
    else:raise RuntimeError('Private collector did not resume fresh samples within the cutover window')
    cutover=None
    if after['boot']['boot_id']==before['boot']['boot_id']:
        lower=max(1,before['boot']['max_seq']-100);upper=after['boot']['max_seq']
        db=sqlite3.connect((project/'data/history.sqlite3').as_uri()+'?mode=ro',uri=True,timeout=15)
        seqs=[r[0] for r in db.execute('SELECT seq FROM samples WHERE device_id=? AND boot_id=? AND seq BETWEEN ? AND ? ORDER BY seq',(after['device']['device_id'],after['boot']['boot_id'],lower,upper))];db.close()
        cutover={'boot_id':after['boot']['boot_id'],'first_seq':lower,'last_seq':upper,
                 'missing_seqs':[n for n in range(lower,upper+1) if n not in set(seqs)]}
    report={'completed_utc':datetime.now(timezone.utc).isoformat(),'before':before,'after':after,
            'cutover_sequence_check':cutover,'database_preserved':True,'tests_passed':True,
            'route':'device -> public EMQX -> inbound TLS bridge -> private Mosquitto -> durable collector',
            'direct_device_migration_verified':False,'collector_dropin':str(dropin)}
    (broker/'migration.json').write_text(json.dumps(report,indent=2)+'\n')
    print(json.dumps(report),flush=True)
except BaseException:
    if prior is None:dropin.unlink(missing_ok=True)
    else:dropin.write_bytes(prior)
    shutil.copy2(backup/'collector.py',project/'collector.py')
    subprocess.run(['systemctl','daemon-reload'],check=True,timeout=25)
    subprocess.run(['systemctl','restart','meterlink-collector'],check=True,timeout=40)
    raise
