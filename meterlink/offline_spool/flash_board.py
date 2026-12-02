#!/usr/bin/env python3
"""MAC-bound migration: preserve every installed partition; add only ml_spool."""
import argparse,ctypes,hashlib,json,pathlib,subprocess,sys
p=argparse.ArgumentParser();p.add_argument('--backup',type=pathlib.Path,required=True);p.add_argument('--image',type=pathlib.Path,required=True);p.add_argument('--table',type=pathlib.Path,required=True);p.add_argument('--sha256',required=True);p.add_argument('--output',type=pathlib.Path,required=True);a=p.parse_args()
image=a.image.read_bytes();table=a.table.read_bytes();manifest=json.loads((a.backup/'manifest.json').read_text());old=(a.backup/'full-flash.bin').read_bytes()
if hashlib.sha256(image).hexdigest()!=a.sha256 or len(image)>0x200000:raise RuntimeError('Image verification failed')
if len(old)!=16777216 or hashlib.sha256(old).hexdigest()!=manifest['sha256'] or manifest['mac']!='84:c7:bb:54:b1:08':raise RuntimeError('Backup verification failed')
def entries(buf):
 out={}
 for at in range(0,min(len(buf),0x1000),32):
  b=buf[at:at+32]
  if b[:2]!=b'\xaaP':break
  name=b[12:28].split(b'\0',1)[0].decode();out[name]=(b[2],b[3],int.from_bytes(b[4:8],'little'),int.from_bytes(b[8:12],'little'),int.from_bytes(b[28:32],'little'))
 return out
previous=entries(old[0x8000:0x9000]);proposed=entries(table)
if proposed.get('ml_spool')!=(1,0x41,0x300000,0x800000,0) or {k:v for k,v in proposed.items() if k!='ml_spool'}!=previous:raise RuntimeError('Partition migration would modify existing data')
if any(x!=255 for x in old[0x300000:0xb00000]):raise RuntimeError('New spool region was not blank in backup')
a.output.mkdir(parents=True,exist_ok=False)
if sys.platform=='win32':ctypes.windll.kernel32.SetThreadExecutionState(0x80000001)
def run(name,*args):
 with (a.output/name).open('w',encoding='utf-8') as f:
  proc=subprocess.Popen([sys.executable,'-u','-m','esptool','--chip','esp32s3','--port','COM8','--baud','460800',*args],stdout=subprocess.PIPE,stderr=subprocess.STDOUT,text=True);lines=[]
  for line in proc.stdout:
   f.write(line);f.flush();lines.append(line)
   if line.startswith('MAC:') and manifest['mac'] not in line.lower():proc.terminate();proc.wait();raise RuntimeError('Wrong device; stopped before write')
  if proc.wait():raise RuntimeError('esptool failed; see '+name)
 return ''.join(lines)
try:
 ident=run('identity.log','flash_id')
 if manifest['mac'] not in ident.lower() or 'Detected flash size: 16MB' not in ident:raise RuntimeError('Unexpected device')
 run('read-current-table.log','read_flash','0x8000','0x1000',str(a.output/'before-table.bin'))
 live=entries((a.output/'before-table.bin').read_bytes())
 if live not in (previous,proposed):raise RuntimeError('Live partition table changed; no write performed')
 written=run('write.log','write_flash','--flash_mode','dio','--flash_freq','40m','--flash_size','16MB',*(['0x8000',str(a.table)] if live==previous else []),'0x10000',str(a.image))
 if written.count('Hash of data verified.')<(2 if live==previous else 1):raise RuntimeError('Both images were not verified')
 result=dict(device_id='ml-84c7bb54b108',version='3.0.1',sha256=a.sha256,bytes=len(image),preserved=list(previous),added_partition='ml_spool',partition_table_written=live==previous,cache_preserved=live==proposed,spool_offset=0x300000,spool_bytes=0x800000,flashed=True,bootloader_preserved=True)
 (a.output/'deployment.json').write_text(json.dumps(result,indent=2)+'\n');print(json.dumps(result))
finally:
 if sys.platform=='win32':ctypes.windll.kernel32.SetThreadExecutionState(0x80000000)
