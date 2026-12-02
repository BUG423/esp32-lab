#!/usr/bin/env python3
"""Audit an input-only S3's GPIO20 request / GPIO19 response console log."""
import argparse
import json
from pathlib import Path

from qyira_probe import modbus_crc

REQUEST = bytes.fromhex('010300000002C40B')
INPUT_FLAGS = {'gpio19_output_enabled': False, 'gpio20_output_enabled': False,
               'sensor_tx_pin_assigned': False, 'usb_pad_enabled': False,
               'input_only_verified': True}


def summarize(text, expected_device):
    streams = {19: bytearray(), 20: bytearray()}
    boot = None
    status_count = malformed = gaps = 0
    last_seq = None
    latest_status = None
    for line in text.splitlines():
        if line.startswith('SNIFFER_ERROR '):
            raise ValueError('sniffer failed input-only verification')
        tag, separator, payload = line.partition(' ')
        if not separator or tag not in ('SNIFFER_READY', 'SNIFFER_HEALTH', 'SNIFFER_RX'):
            continue
        try:
            item = json.loads(payload)
            if not isinstance(item, dict):
                raise ValueError('not an object')
        except (ValueError, TypeError):
            malformed += 1
            continue
        if item.get('device_id') != expected_device:
            raise ValueError('unexpected sniffer identity')
        if not isinstance(item.get('boot_id'), str):
            raise ValueError('missing boot identity')
        if boot is None:
            boot = item['boot_id']
        elif boot != item['boot_id']:
            raise ValueError('sniffer rebooted during capture; use separate captures')
        if tag != 'SNIFFER_RX':
            if any(item.get(key) is not value for key, value in INPUT_FLAGS.items()):
                raise ValueError('unsafe or unverified GPIO output state')
            if item.get('baud') != 9600:
                raise ValueError('unexpected sniffer baud')
            for key in ('request_gpio20_bytes', 'response_gpio19_bytes',
                        'request_uart_errors', 'response_uart_errors'):
                if type(item.get(key)) is not int or item[key] < 0:
                    raise ValueError('missing or invalid sniffer counter: ' + key)
            status_count += 1
            latest_status = item
            continue
        try:
            pin = item['gpio']
            if pin not in streams:
                raise ValueError('unexpected GPIO')
            raw = bytes.fromhex(item['raw_hex'])
            if len(raw) != item['bytes'] or type(item['seq']) is not int:
                raise ValueError('invalid chunk length or sequence')
            if last_seq is not None:
                if item['seq'] <= last_seq:
                    raise ValueError('non-monotonic chunk sequence')
                gaps += item['seq'] - last_seq - 1
            last_seq = item['seq']
            streams[pin].extend(raw)
        except (KeyError, ValueError, TypeError):
            malformed += 1
    if not status_count:
        raise ValueError('no identity and input-only GPIO verification in capture')

    # Keep raw streams available: console chunks need not coincide with RTU frames.
    request_raw, reply_raw = bytes(streams[20]), bytes(streams[19])
    requests = []
    offset = 0
    while (offset := request_raw.find(REQUEST, offset)) != -1:
        requests.append(offset)
        offset += len(REQUEST)
    replies = []
    echoes = []
    position = 0
    while position < len(reply_raw):
        if reply_raw[position:position + len(REQUEST)] == REQUEST:
            echoes.append(position)
            position += len(REQUEST)
            continue
        prefix = reply_raw[position:position + 3]
        length = 9 if prefix == bytes([1, 3, 4]) else (
            5 if reply_raw[position:position + 2] == bytes([1, 0x83]) else 0)
        frame = reply_raw[position:position + length]
        if length and len(frame) == length and modbus_crc(frame[:-2]) == int.from_bytes(frame[-2:], 'little'):
            result = {'offset': position, 'frame_hex': frame.hex().upper(),
                      'status': 'exception' if frame[1] & 0x80 else 'data'}
            if result['status'] == 'data':
                result['registers'] = [int.from_bytes(frame[3:5], 'big'), int.from_bytes(frame[5:7], 'big')]
            else:
                result['exception_code'] = frame[2]
            replies.append(result)
            position += length
        else:
            position += 1
    reported_request = latest_status.get('request_gpio20_bytes', 0)
    reported_reply = latest_status.get('response_gpio19_bytes', 0)
    known_missing_bytes = max(0, reported_request - len(request_raw)) + max(0, reported_reply - len(reply_raw))
    uart_errors = latest_status.get('request_uart_errors', 0) + latest_status.get('response_uart_errors', 0)
    return {'device_id': expected_device, 'boot_id': boot,
            'input_only_status_samples': status_count,
            'malformed_console_records': malformed, 'missing_console_chunks': gaps,
            'known_missing_bytes': known_missing_bytes, 'sniffer_uart_errors': uart_errors,
            'capture_clean': malformed == 0 and gaps == 0 and known_missing_bytes == 0 and uart_errors == 0,
            'request_gpio20_bytes': len(request_raw), 'reply_gpio19_bytes': len(reply_raw),
            'complete_expected_requests': len(requests),
            'valid_data_replies': sum(x['status'] == 'data' for x in replies),
            'exception_replies': sum(x['status'] == 'exception' for x in replies),
            'request_echoes_on_reply_wire': len(echoes),
            'request_stream_hex': request_raw.hex().upper(),
            'reply_stream_hex': reply_raw.hex().upper(), 'responses': replies,
            'mapping_confirmed': False}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('log', type=Path)
    parser.add_argument('--expected-device', required=True)
    parser.add_argument('--out', type=Path)
    args = parser.parse_args()
    result = summarize(args.log.read_text(encoding='utf-8', errors='replace'), args.expected_device)
    text = json.dumps(result, ensure_ascii=False, indent=2) + '\n'
    if args.out:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(text)
    print(text, end='')


if __name__ == '__main__':
    main()
