#!/usr/bin/env python3
"""Run on the existing Aliyun host after copying the staged, tested sources."""
from pathlib import Path
from datetime import datetime,timezone
import json,os,shutil,sqlite3,subprocess,sys
root=Path('/root/workspace');stage=Path(sys.argv[1]).resolve();stamp=datetime.now(timezone.utc).strftime('%Y%m%dT%H%M%SZ')
backup=root/'meterlink-cloud/backups'/('offline-spool-'+stamp);backup.mkdir(mode=0o700)
cloud=root/'meterlink-cloud';dash=root/'meterlink-dashboard';python=cloud/'.venv/bin/python'
def run(*args,**kwargs):return subprocess.run(args,check=True,**kwargs)
# Verify all staged code before touching services.
env=dict(os.environ,METERLINK_COLLECTOR_SOURCE=str(stage/'cloud_collector'))
with (stage/'cloud-tests.log').open('w') as f:run(str(python),'-m','unittest','discover','-s',str(stage/'cloud_collector/tests'),'-v',stdout=f,stderr=subprocess.STDOUT,env=env)
with (stage/'dashboard-tests.log').open('w') as f:run(str(python),'-m','unittest','discover','-s',str(stage/'dashboard/tests'),'-v',stdout=f,stderr=subprocess.STDOUT,env=env)
files=[(stage/'cloud_collector/collector.py',cloud/'collector.py'),(stage/'cloud_collector/offline.py',cloud/'offline.py'),(stage/'dashboard/data.py',dash/'data.py'),(stage/'dashboard/static/index.html',dash/'static/index.html'),(stage/'dashboard/static/app.js',dash/'static/app.js'),(stage/'dashboard/static/style.css',dash/'static/style.css'),(stage/'meterlink.acl',Path('/etc/mosquitto/meterlink.acl'))]
manifest=[]
for src,dst in files:
 saved=backup/str(dst).lstrip('/');saved.parent.mkdir(parents=True,exist_ok=True)
 if dst.exists():shutil.copy2(dst,saved)
 manifest.append(dict(target=str(dst),previous_existed=dst.exists()))
conn=sqlite3.connect(cloud/'data/history.sqlite3');dest=sqlite3.connect(backup/'history.sqlite3');conn.backup(dest);dest.close();conn.close()
(backup/'files.json').write_text(json.dumps(manifest,indent=2)+'\n')
# Stop the writer only for atomic replacement/startup; the broker queues QoS1.
run('systemctl','stop','meterlink-collector')
try:
 for src,dst in files:
  tmp=dst.with_name(dst.name+'.offline-new');shutil.copy2(src,tmp)
  if dst.exists():
   shutil.copystat(dst,tmp);prior=dst.stat();os.chown(tmp,prior.st_uid,prior.st_gid)
  os.replace(tmp,dst)
 run('systemctl','reload','mosquitto')
 run('systemctl','start','meterlink-collector')
 run('systemctl','restart','meterlink-dashboard')
 run('systemctl','is-active','mosquitto','meterlink-collector','meterlink-dashboard')
except BaseException:
 for r in manifest:
  dst=Path(r['target']);src=backup/str(dst).lstrip('/')
  if r['previous_existed']:
   prior=dst.stat();shutil.copy2(src,dst);os.chown(dst,prior.st_uid,prior.st_gid)
  elif dst.exists():dst.unlink()
 run('systemctl','reload','mosquitto');run('systemctl','start','meterlink-collector');run('systemctl','restart','meterlink-dashboard')
 raise
print(json.dumps(dict(backup=str(backup),deployed=True,broker_restarted=False)))
