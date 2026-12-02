#!/usr/bin/env python3
"""Verify real ESP32 port reports over serial and optionally independent MQTT.

This tool publishes nothing. --mqtt requires the exact serial SELFTEST report
to arrive from the board via the broker, with matching device/boot/sequence.
"""
import argparse
from datetime import datetime, timezone
import json
import os
from pathlib import Path
import platform
import queue
import subprocess
import sys
import threading
import time
import uuid

import serial

CASES=("flash_16mb","psram_size_8mb","psram_write_read","monotonic_timer",
       "nvs_commit_reopen","task_mutex","modbus_codec","dlt645_codec","iot_hal_contract")


def validate(report, expected_device):
    if not isinstance(report,dict) or report.get("schema")!="meterlink.bench.v1":
        raise ValueError("not a port-baseline report")
    if report.get("device_id")!=expected_device:
        raise ValueError("wrong board: device_id differs from expected target")
    if report.get("backend")!="esp_idf" or report.get("official_phm_backend") is not False:
        raise ValueError("unexpected backend or misleading PHM status")
    if report.get("phm_status")!="official_sdk_not_integrated" or report.get("source")!="runtime_status":
        raise ValueError("unexpected runtime status or PHM integration claim")
    if not isinstance(report.get("boot_id"),str) or not report["boot_id"]:
        raise ValueError("missing boot identifier")
    if type(report.get("seq")) is not int or report["seq"]<1:
        raise ValueError("invalid report sequence")
    if report.get("meter_reading_valid") is not False or report.get("sensor_reading_valid") is not False:
        raise ValueError("port diagnostics must not claim sensor readings")
    if report.get("nvs_test_type")!="u32" or report.get("generic_blob_storage_verified") is not False:
        raise ValueError("unexpected storage test scope or misleading blob status")
    if report.get("boot_selftest_failures")!=0:
        raise ValueError("boot self-test failed or boot result unavailable")
    tests=report.get("selftest",{})
    if not isinstance(tests,dict): raise ValueError("missing self-test object")
    failures=[key for key in CASES if tests.get(key) is not True]
    if failures or tests.get("failures")!=0:
        raise ValueError("device self-test failed: "+", ".join(failures))
    if report.get("flash_bytes")!=16777216 or report.get("psram_bytes")!=8388608:
        raise ValueError("N16R8 memory size mismatch")
    if tests.get("psram_tested_bytes",0)<262144:
        raise ValueError("PSRAM write/read exercise incomplete")
    return report


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port",default="COM9")
    parser.add_argument("--expected-device",default="ml-2884858a55d8")
    parser.add_argument("--reset",action="store_true",help="reset target before INFO/SELFTEST")
    parser.add_argument("--mqtt",action="store_true",help="require matching board report over MQTT")
    parser.add_argument("--timeout",type=float,default=40)
    parser.add_argument("--repeat",type=int,default=1,help="number of actual SELFTEST commands (1..100)")
    parser.add_argument("--output",type=Path)
    args=parser.parse_args()
    if not 1<=args.timeout<=180: parser.error("timeout must be 1..180 seconds")
    if not 1<=args.repeat<=100: parser.error("repeat must be 1..100")
    if os.name!="nt" and "microsoft" in platform.release().lower() and args.port.upper().startswith("COM"):
        candidates=list(Path("/mnt/c/Users").glob("*/AppData/Local/MeterLinkBench/python312/python.exe"))
        if len(candidates)!=1: parser.error("Windows Python serial bridge unavailable")
        def windows(path):
            return subprocess.check_output(["wslpath","-w",str(path.resolve())],text=True).strip()
        command=[str(candidates[0]),"-X","utf8","-u",windows(Path(__file__)),
                 "--port",args.port,"--expected-device",args.expected_device,"--timeout",str(args.timeout),
                 "--repeat",str(args.repeat)]
        if args.reset: command.append("--reset")
        if args.mqtt: command.append("--mqtt")
        if args.output:
            args.output.parent.mkdir(parents=True,exist_ok=True)
            command.extend(["--output",windows(args.output)])
        return subprocess.run(command,check=False).returncode

    broker_reports=queue.Queue(maxsize=64)
    client=None
    mqtt_subscribed=threading.Event()
    result={"time":datetime.now(timezone.utc).isoformat(),"port":args.port,
            "expected_device":args.expected_device,"official_phm_validation":False}
    serial_lines=[]
    try:
        if args.mqtt:
            import paho.mqtt.client as mqtt
            topic=f"meterlink/eh-port/{args.expected_device}/status"
            client=mqtt.Client(mqtt.CallbackAPIVersion.VERSION2,client_id="eh-verify-"+uuid.uuid4().hex[:16])
            def connected(client,userdata,flags,reason,properties):
                if not reason.is_failure: client.subscribe(topic,qos=1)
            def subscribed(client,userdata,mid,reasons,properties):
                if reasons and all(not reason.is_failure for reason in reasons): mqtt_subscribed.set()
            def received(client,userdata,message):
                if message.retain: return
                try:
                    data=json.loads(message.payload)
                    if isinstance(data,dict) and data.get("device_id")==args.expected_device:
                        broker_reports.put_nowait(data)
                except (ValueError,queue.Full): pass
            client.on_connect=connected; client.on_subscribe=subscribed; client.on_message=received
            client.connect_async("broker.emqx.io",1883,30); client.loop_start()
            if not mqtt_subscribed.wait(args.timeout):
                raise TimeoutError("independent MQTT subscription not established")
        port=serial.Serial(port=None,baudrate=115200,timeout=0.1,write_timeout=2)
        port.dtr=False; port.rts=False; port.port=args.port
        with port:
            port.reset_input_buffer()
            buffer=bytearray()
            if args.reset:
                port.rts=True; time.sleep(0.1); port.rts=False
                # Keep early flash/NVS diagnostics: a reset can fail before
                # INFO is accepted, and discarding this interval hides why.
                boot_deadline=time.monotonic()+2
                while time.monotonic()<boot_deadline:
                    buffer.extend(port.read(4096))
            def get_report(trigger):
                deadline=time.monotonic()+args.timeout
                while time.monotonic()<deadline:
                    buffer.extend(port.read(4096))
                    if len(buffer)>32768: raise ValueError("serial line too long")
                    while b"\n" in buffer:
                        line,_,remainder=buffer.partition(b"\n"); buffer[:]=remainder
                        text=line.decode("utf-8",errors="replace").strip()
                        serial_lines.append(text)
                        if "ML_REPORT " not in text: continue
                        data=json.loads(text.split("ML_REPORT ",1)[1])
                        if data.get("trigger")==trigger: return validate(data,args.expected_device)
                raise TimeoutError("no compatible "+trigger+" report from target")
            port.write(b"INFO\n"); port.flush(); info=get_report("INFO")
            result["info"]=info
            if args.mqtt:
                # A freshly reset board may still be associating with Wi-Fi.
                # Do not emit the one report to compare before it can publish.
                deadline=time.monotonic()+args.timeout
                ready=info
                while not ready.get("mqtt_connected"):
                    if time.monotonic()>=deadline:
                        raise TimeoutError("board did not establish Wi-Fi/MQTT")
                    time.sleep(0.5)
                    port.write(b"STATUS\n"); port.flush(); ready=get_report("STATUS")
                result["network_ready_report"]=ready
            result["selftest_reports"]=[]
            for _ in range(args.repeat):
                port.write(b"SELFTEST\n"); port.flush(); test=get_report("SELFTEST")
                result["selftest_reports"].append(test)
            result.update(selftest_report=test,serial_verified=True)
        if client:
            deadline=time.monotonic()+args.timeout
            while time.monotonic()<deadline:
                try: message=broker_reports.get(timeout=0.5)
                except queue.Empty: continue
                if message.get("boot_id")==test["boot_id"] and message.get("seq")==test["seq"]:
                    validate(message,args.expected_device)
                    if message!=test: raise ValueError("MQTT data differs from serial report")
                    result.update(mqtt_verified=True,mqtt_report=message); break
            else: raise TimeoutError("matching serial SELFTEST report not received via MQTT")
        result["ok"]=True
    except (ImportError,OSError,ValueError,TimeoutError,serial.SerialException) as error:
        result.update(ok=False,error=str(error))
    finally:
        if client: client.disconnect(); client.loop_stop()
    result["serial_lines"]=serial_lines
    text=json.dumps(result,ensure_ascii=False)
    print(text,flush=True)
    if args.output:
        args.output.parent.mkdir(parents=True,exist_ok=True)
        with args.output.open("a",encoding="utf-8") as output: output.write(text+"\n")
    return 0 if result["ok"] else 1


if __name__=="__main__": raise SystemExit(main())
