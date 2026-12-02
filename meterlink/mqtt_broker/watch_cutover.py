"""Read-only, finite audit of private MQTT ingestion after migration."""
import json,pathlib,sqlite3,subprocess,time
from datetime import datetime,timezone,timedelta

root=pathlib.Path('/root/workspace/meterlink-mqtt')
db=sqlite3.connect('file:/root/workspace/meterlink-cloud/data/history.sqlite3?mode=ro',uri=True,timeout=15)
db.row_factory=sqlite3.Row;rows=[];started=time.monotonic()
with (root/'cutover-observations.jsonl').open('w',buffering=1) as out:
    for index in range(13):
        device=dict(db.execute('SELECT * FROM devices WHERE device_id=?',('ml-b81f3fc62e74',)).fetchone())
        boot=dict(db.execute('SELECT * FROM boots WHERE device_id=? AND boot_id=?',(device['device_id'],device['current_boot'])).fetchone())
        latest=dict(db.execute('SELECT * FROM samples WHERE device_id=? AND boot_id=? ORDER BY seq DESC LIMIT 1',(device['device_id'],device['current_boot'])).fetchone())
        gaps=db.execute('SELECT COALESCE(SUM(last_seq-first_seq+1-filled),0) FROM gaps WHERE device_id=? AND boot_id=? AND resolved_us IS NULL',(device['device_id'],device['current_boot'])).fetchone()[0]
        meta={r['key']:json.loads(r['value']) for r in db.execute('SELECT * FROM meta')}
        now=time.time_ns()//1000
        row={'utc':datetime.fromtimestamp(now/1e6,timezone.utc).isoformat(),
             'beijing':datetime.fromtimestamp(now/1e6,timezone(timedelta(hours=8))).isoformat(),
             'elapsed_seconds':round(time.monotonic()-started,2),'boot_id':boot['boot_id'],
             'max_seq':boot['max_seq'],'unique_samples':boot['unique_samples'],
             'current_boot_missing_sequences':gaps,'receive_age_seconds':(now-device['last_received_us'])/1e6,
             'sample_age_seconds':(now-device['last_sample_us'])/1e6,'register0':latest['register0'],
             'register1':latest['register1'],'connected':meta.get('connection',{}).get('connected'),
             'receive_gap_active':bool(device['gap_active']),'sampling_stale':bool(device['sampling_stale'])}
        rows.append(row);line=json.dumps(row);out.write(line+'\n');print(line,flush=True)
        if index<12:time.sleep(max(0,started+(index+1)*15-time.monotonic()))
    first,last=rows[0],rows[-1]
    missing=[];rate=None
    if first['boot_id']==last['boot_id']:
        samples=[tuple(r) for r in db.execute('SELECT seq,sampled_us FROM samples WHERE device_id=? AND boot_id=? AND seq BETWEEN ? AND ? ORDER BY seq',('ml-b81f3fc62e74',first['boot_id'],first['max_seq'],last['max_seq']))]
        present={r[0] for r in samples};missing=[n for n in range(first['max_seq'],last['max_seq']+1) if n not in present]
        if len(samples)>1:rate=(len(samples)-1)*1e6/(samples[-1][1]-samples[0][1])
    process={}
    pid=int(subprocess.check_output(['systemctl','show','mosquitto','-p','MainPID','--value'],text=True))
    for line in pathlib.Path(f'/proc/{pid}/status').read_text().splitlines():
        if line.startswith(('VmRSS:','VmPeak:','Threads:')):process[line.split(':')[0]]=line.split(':',1)[1].strip()
    services={name:{'active':subprocess.check_output(['systemctl','is-active',name],text=True).strip(),
                    'enabled':subprocess.check_output(['systemctl','is-enabled',name],text=True).strip()}
              for name in ('mosquitto','meterlink-collector','meterlink-health-report.timer','meterlink-health-report@ml-b81f3fc62e74.timer')}
    report={'first':first,'last':last,'observations':len(rows),'new_samples':last['unique_samples']-first['unique_samples'],
            'boot_ids':sorted({r['boot_id'] for r in rows}),'window_missing_sequences':missing,
            'sample_rate_hz':rate,'maximum_observed_receive_age_seconds':max(r['receive_age_seconds'] for r in rows),
            'receive_gap_seen':any(r['receive_gap_active'] for r in rows),
            'sampling_stale_seen':any(r['sampling_stale'] for r in rows),'broker_process':process,'services':services,
            'route':'device -> public EMQX -> TLS bridge -> private broker -> SQLite','direct_device_connection_verified':False}
    (root/'cutover-observation-summary.json').write_text(json.dumps(report,indent=2)+'\n');print(json.dumps({'summary':report}),flush=True)
db.close()
