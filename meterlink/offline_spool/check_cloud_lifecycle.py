#!/usr/bin/env python3
"""Aliyun-only: preserve previous source, deploy final collector, verify stop/start."""
from pathlib import Path
from datetime import datetime,timezone
import json,os,shutil,signal,subprocess,time
stage=Path('/root/workspace/meterlink-cloud/observations/20261130-offline-spool-stage');target=Path('/root/workspace/meterlink-cloud/collector.py')
shutil.copy2(target,stage/('collector-before-lifecycle-'+datetime.now(timezone.utc).strftime('%H%M%S')+'.py'))
new=target.with_suffix('.py.new');shutil.copy2(stage/'collector.py',new);old=target.stat();os.chown(new,old.st_uid,old.st_gid);os.replace(new,target)
r={'started_utc':datetime.now(timezone.utc).isoformat()}
started=time.monotonic();subprocess.run(['systemctl','restart','meterlink-collector'],check=True);r['first_restart_seconds']=round(time.monotonic()-started,3)
time.sleep(3)
try:
 started=time.monotonic();stop=subprocess.Popen(['systemctl','stop','meterlink-collector']);time.sleep(3)
 if stop.poll() is None:
  pid=int(subprocess.check_output(['systemctl','show','meterlink-collector','-p','MainPID','--value']))
  if pid:os.kill(pid,signal.SIGUSR1);r['stack_requested']=True
 r['stop_return_code']=stop.wait(timeout=35);r['controlled_stop_seconds']=round(time.monotonic()-started,3)
finally:
 subprocess.run(['systemctl','start','meterlink-collector'],check=True)
 r['resumed_utc']=datetime.now(timezone.utc).isoformat();r['active']=subprocess.check_output(['systemctl','is-active','meterlink-collector'],text=True).strip();(stage/'lifecycle-result.json').write_text(json.dumps(r,indent=2)+'\n');print(json.dumps(r))
