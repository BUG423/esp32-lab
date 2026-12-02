#!/usr/bin/env python3
"""Read-only QY-IRA001 RS485 probe for a Windows USB-RS485 adapter.

The probe uses the documented default RS485 settings (115200 8N1). It sends
standard Modbus holding-register reads and read-only DL/T645-2007
requests to the all-AA wildcard address. With no real meter attached, a timeout is the
expected result for the DL/T645 request. A Modbus response is only expected
when the QY-IRA001 is configured as a Modbus-converter slave.
"""
from __future__ import annotations

import argparse
import json
import time

import serial


def modbus_crc(frame: bytes) -> int:
    crc = 0xFFFF
    for value in frame:
        crc ^= value
        for _ in range(8):
            crc = ((crc >> 1) ^ 0xA001) if crc & 1 else crc >> 1
    return crc


def with_modbus_crc(frame: bytes) -> bytes:
    crc = modbus_crc(frame)
    return frame + bytes((crc & 0xFF, crc >> 8))


def dlt645_checksum(frame_without_cs: bytes) -> bytes:
    return frame_without_cs + bytes((sum(frame_without_cs) & 0xFF, 0x16))


def validate_response(name: str, response: bytes) -> dict:
    if not response:
        return {"status": "no_response", "protocol_frame_valid": False}
    if name.startswith("modbus"):
        valid_crc = len(response) >= 5 and modbus_crc(response[:-2]) == int.from_bytes(response[-2:], "little")
        valid_data = (len(response) == 9 and response[:3] == b'\x01\x03\x04')
        valid_exception = (len(response) == 5 and response[:2] == b'\x01\x83')
        valid = valid_crc and (valid_data or valid_exception)
        result = {"status": "data_response" if valid and valid_data else
                  "exception_response" if valid else "unvalidated_bytes",
                  "protocol_frame_valid": valid, "modbus_crc_valid": valid_crc}
        if valid and valid_data:
            result["registers"] = [int.from_bytes(response[3:5], 'big'), int.from_bytes(response[5:7], 'big')]
            result["meter_reading_valid"] = False
        return result
    # A request echo (control bit 7 clear) is never a meter reply.
    data = response.lstrip(b'\xfe')
    valid = (len(data) >= 12 and data[0] == 0x68 and data[7] == 0x68 and
             bool(data[8] & 0x80) and len(data) == 12 + data[9] and
             data[-1] == 0x16 and (sum(data[:-2]) & 255) == data[-2])
    return {"status": "meter_response" if valid else "unvalidated_bytes", "protocol_frame_valid": valid}


def read_burst(port: serial.Serial, seconds: float = 1.2) -> bytes:
    end = time.monotonic() + seconds
    chunks: list[bytes] = []
    while time.monotonic() < end:
        chunk = port.read(256)
        if chunk:
            chunks.append(chunk)
    return b"".join(chunks)


def probe(port_name: str) -> int:
    # QY-IRA001 documentation: RS485 default 115200, 8 data bits, 1 stop,
    # no parity. Do not use the IR-side 1200 8E1 setting on this RS485 cable.
    with serial.Serial(port_name, 115200, bytesize=8, parity=serial.PARITY_NONE,
                       stopbits=1, timeout=0.05, write_timeout=1) as port:
        port.reset_input_buffer()
        port.reset_output_buffer()
        probes = {
            "modbus_read_holding_1000": with_modbus_crc(bytes((1, 3, 0x03, 0xE8, 0, 2))),
            "modbus_read_holding_1000_repeat": with_modbus_crc(bytes((1, 3, 0x03, 0xE8, 0, 2))),
            "dlt645_read_address": b'\xfe' * 4 + dlt645_checksum(
                bytes((0x68,) + (0xAA,) * 6 + (0x68, 0x13, 0x00))),
            # DI 00010000 is sent little endian, then each byte is offset +33.
            "dlt645_read_00010000_wildcard": b'\xfe' * 4 + dlt645_checksum(
                bytes((0x68,) + (0xAA,) * 6 + (0x68, 0x11, 0x04, 0x33, 0x33, 0x34, 0x33)))
        }
        for name, request in probes.items():
            port.reset_input_buffer()
            port.write(request)
            port.flush()
            response = read_burst(port)
            print(json.dumps({
                "port": port_name, "baud": "115200 8N1", "probe": name,
                "request_hex": request.hex(" ").upper(),
                "response_hex": response.hex(" ").upper(),
                "response_length": len(response),
                "response_received": bool(response),
                **validate_response(name, response),
            }, ensure_ascii=False), flush=True)
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", default="COM9")
    return probe(parser.parse_args().port)


if __name__ == "__main__":
    raise SystemExit(main())
