#!/usr/bin/env python3
"""Windows-only serial trace of a user-supplied QiYunTools process.

Research dependency: frida. Only COM-handle traffic is recorded. The optional
managed-image capture extracts byte arrays loaded by this process, so packaged
configuration code can be inspected offline. No device commands are injected.
"""
import argparse
from datetime import datetime
import hashlib
import json
import os
from pathlib import Path
import signal
import threading
import time


HOOKS = r"""
const ports = new Map();
const arrays = new Map();
const reads = new Map();
const dumped = new Set();
function report(event, fields) { send(Object.assign({event:event}, fields)); }
function hex(pointer, size) {
  if (pointer.isNull() || size <= 0 || size > 65536) return '';
  return Array.from(new Uint8Array(pointer.readByteArray(size))).map(b=>b.toString(16).padStart(2,'0')).join('').toUpperCase();
}
function hook(module, name, callbacks) {
  try {
    const address = Process.getModuleByName(module).getExportByName(name);
    Interceptor.attach(address, callbacks);
    report('hook_ready', {name:name});
  } catch(error) { report('hook_error', {name:name,error:String(error)}); }
}
for (const wide of [false,true]) {
  const name = wide ? 'CreateFileW' : 'CreateFileA';
  hook('kernel32.dll', name, {
    onEnter(args) {
      this.path = null;
      try {
        const path = wide ? args[0].readUtf16String() : args[0].readUtf8String();
        if (path && /COM\d+$/i.test(path)) this.path = path;
      } catch(error) {}
    },
    onLeave(result) {
      if (this.path) {
        if (result.toInt32() !== -1) ports.set(result.toString(),this.path);
        report('serial_open',{path:this.path,handle:result.toString(),success:result.toInt32()!==-1});
      }
    }
  });
}
hook('kernel32.dll','CloseHandle',{
  onEnter(args) {
    const key=args[0].toString();
    if(ports.has(key)){report('serial_close',{port:ports.get(key)});ports.delete(key);}
  }
});
hook('kernel32.dll','SetCommState',{
  onEnter(args) {
    const port=ports.get(args[0].toString());
    if(port) report('serial_config',{port:port,baud:args[1].add(4).readU32(),
      bits:args[1].add(18).readU8(),parity:args[1].add(19).readU8(),stopbits:args[1].add(20).readU8()});
  }
});
hook('kernel32.dll','WriteFile',{
  onEnter(args) {
    this.port=ports.get(args[0].toString());
    if(this.port) report('serial_tx',{port:this.port,hex:hex(args[1],args[2].toUInt32()),bytes:args[2].toUInt32()});
  },
  onLeave(result) { if(this.port)report('serial_tx_result',{port:this.port,success:!result.isNull()}); }
});
function readDone(item,count) {
  if(item && count>0 && count<=item.size)report('serial_rx',{port:item.port,hex:hex(item.buffer,count),bytes:count});
}
hook('kernel32.dll','ReadFile',{
  onEnter(args) {
    const port=ports.get(args[0].toString());
    this.item=port?{port:port,buffer:args[1],size:args[2].toUInt32()}:null;
    this.count=args[3];this.overlap=args[4];
    if(this.item&&!this.overlap.isNull())reads.set(this.overlap.toString(),this.item);
  },
  onLeave(result) {
    if(this.item&&!result.isNull()&&!this.count.isNull()){
      readDone(this.item,this.count.readU32());
      if(!this.overlap.isNull())reads.delete(this.overlap.toString());
    }
  }
});
hook('kernel32.dll','GetOverlappedResult',{
  onEnter(args) {this.key=args[1].toString();this.count=args[2];},
  onLeave(result) {
    if(!result.isNull()&&!this.count.isNull()){
      readDone(reads.get(this.key),this.count.readU32());reads.delete(this.key);
    }
  }
});
hook('oleaut32.dll','SafeArrayAccessData',{
  onEnter(args) {this.array=args[0];this.output=args[1];},
  onLeave(result) {
    if(result.toInt32()===0){
      const lengthOffset=Process.pointerSize===4?16:24;
      if(this.array.readU16()===1&&this.array.add(4).readU32()===1){
        const size=this.array.add(lengthOffset).readU32();
        if(size>256&&size<16777216)arrays.set(this.array.toString(),{data:this.output.readPointer(),size:size});
      }
    }
  }
});
hook('oleaut32.dll','SafeArrayUnaccessData',{
  onEnter(args) {
    const key=args[0].toString();const item=arrays.get(key);
    if(item&&!dumped.has(key)&&item.data.readU16()===0x5a4d){
      dumped.add(key);send({event:'managed_image',size:item.size},item.data.readByteArray(item.size));
    }
    arrays.delete(key);
  }
});
report('trace_ready',{arch:Process.arch,pid:Process.id});
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--exe', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--duration', type=float, default=0)
    args = parser.parse_args()
    if os.name != 'nt':
        parser.error('run this research helper with Windows Python')
    import frida
    args.output.mkdir(parents=True, exist_ok=True)
    log = (args.output / 'api-trace.jsonl').open('a', encoding='utf-8')
    stopped = threading.Event()
    lock = threading.Lock()

    def message(message, data):
        record = {'time': datetime.now().astimezone().isoformat(), **message}
        if data:
            digest = hashlib.sha256(data).hexdigest()
            target = args.output / f'managed-{digest[:12]}.bin'
            target.write_bytes(data)
            record['dump_path'] = str(target)
            record['sha256'] = digest
        with lock:
            line = json.dumps(record, ensure_ascii=False)
            log.write(line + '\n'); log.flush()
            print(line, flush=True)

    device = frida.get_local_device()
    pid = device.spawn([str(args.exe.resolve())], cwd=str(args.exe.resolve().parent))
    session = device.attach(pid)
    session.on('detached', lambda *unused: stopped.set())
    script = session.create_script(HOOKS)
    script.on('message', message)
    script.load()
    for signum in (signal.SIGINT, signal.SIGTERM):
        signal.signal(signum, lambda *unused: stopped.set())
    device.resume(pid)
    (args.output / 'process.json').write_text(json.dumps({'pid':pid,'trace_pid':os.getpid(),
                                                        'exe':str(args.exe)},indent=2),encoding='utf-8')
    deadline = time.monotonic() + args.duration if args.duration else None
    try:
        while not stopped.wait(0.25):
            if deadline and time.monotonic() >= deadline:
                break
            if (args.output / 'stop.request').exists():
                break
    finally:
        session.detach()
        log.close()


if __name__ == '__main__':
    main()
