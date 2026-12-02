#!/usr/bin/env python3
"""Back up and update only the approved, MAC-bound ESP32-S3 application.

Run with the Python installation that owns the serial port and has esptool.
The firmware manifest and image must be copied onto that host beforehand.
"""
import argparse,hashlib,json,pathlib,subprocess,sys


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--manifest',required=True,type=pathlib.Path)
    parser.add_argument('--device',required=True,choices=['ml-b81f3fc62e74','ml-84c7bb54b108'])
    parser.add_argument('--image',type=pathlib.Path,help='Override host path while retaining manifest SHA verification')
    parser.add_argument('--port')
    parser.add_argument('--backup-dir',type=pathlib.Path)
    parser.add_argument('--backup-baud',type=int,default=460800)
    parser.add_argument('--verify-only',action='store_true')
    args=parser.parse_args()
    records=json.loads(args.manifest.read_text());record=next(r for r in records if r['device_id']==args.device)
    image=args.image or pathlib.Path(record['image'])
    if hashlib.sha256(image.read_bytes()).hexdigest()!=record['sha256'] or image.stat().st_size!=record['bytes']:
        parser.error('Image does not match manifest; no serial port opened')
    if record['app_only_offset']!='0x10000' or not record['authenticated']:
        parser.error('Unexpected deployment manifest')
    if args.verify_only:
        print(json.dumps({k:record[k] for k in ['device_id','version','sha256','bytes','mqtt_host','mqtt_port']}))
        return 0
    if not args.port or args.backup_dir is None:
        parser.error('--port and a new --backup-dir are required for an actual update')
    backup=args.backup_dir.resolve();backup.mkdir(parents=True,exist_ok=False,mode=0o700)
    expected=':'.join(args.device[3:][i:i+2] for i in range(0,12,2))
    def run(name,*arguments,guard=False,baud=115200):
        command=[sys.executable,'-u','-m','esptool','--chip','esp32s3','--port',args.port,'--baud',str(baud),*arguments]
        lines=[]
        with (backup/name).open('w',encoding='utf-8') as log:
            process=subprocess.Popen(command,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,text=True)
            for line in process.stdout:
                log.write(line);log.flush();lines.append(line)
                if guard and line.startswith('MAC:') and expected not in line.lower():
                    process.terminate();process.wait();raise RuntimeError('Wrong board; update stopped before writing')
            code=process.wait()
        if code:raise RuntimeError(f'{name} failed; inspect the preserved log')
        return ''.join(lines)
    identity=run('identity.log','flash_id')
    if expected not in identity.lower() or 'Detected flash size: 16MB' not in identity:
        raise RuntimeError('Unexpected chip identity or flash capacity; no write performed')
    run('backup-layout.log','read_flash','0','0x10000',str(backup/'layout.bin'),baud=args.backup_baud)
    layout=(backup/'layout.bin').read_bytes();factory=None
    for offset in range(0x8000,0x9000,32):
        entry=layout[offset:offset+32]
        if entry[:2]!=b'\xaaP':break
        if entry[2:4]==b'\0\0':factory=(int.from_bytes(entry[4:8],'little'),int.from_bytes(entry[8:12],'little'))
    if not factory or factory[0]!=0x10000 or not image.stat().st_size<=factory[1]<=0x200000:
        raise RuntimeError('Unexpected factory partition; no write performed')
    run('backup-app.log','read_flash',str(factory[0]),str(factory[1]),str(backup/'previous-app.bin'),baud=args.backup_baud)
    output=run('write-app.log','write_flash','--flash_mode','dio','--flash_freq','40m','--flash_size','16MB','0x10000',str(image.resolve()),guard=True)
    if 'Hash of data verified.' not in output:raise RuntimeError('No flash verification acknowledgement')
    result=dict(record,flashed=True,port=args.port,image_on_flash_host=str(image.resolve()),backup_directory=str(backup),factory_offset=factory[0],factory_bytes=factory[1],bootloader_and_partition_preserved=True)
    (backup/'deployment.json').write_text(json.dumps(result,indent=2)+'\n');print(json.dumps(result));return 0


if __name__=='__main__':
    raise SystemExit(main())
