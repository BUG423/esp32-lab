"""Read-only DL/T645 helpers for a single meter behind an IR head."""
from qyira_probe import dlt645_checksum

POINTS = {
    'energy_2007': (0x11, '00010000', 4, 100, 'import_active_energy', 'kWh', '正向有功总电能'),
    'energy_total_2007': (0x11, '00000000', 4, 100, 'combined_active_energy', 'kWh', '组合有功总电能'),
    'voltage_a_2007': (0x11, '02010100', 2, 10, 'voltage_a', 'V', 'A相/单相电压'),
    'energy_1997': (0x01, '9010', 4, 100, 'import_active_energy', 'kWh', '正向有功总电能'),
}


def request(kind, address=None, wake_bytes=4):
    if not 4 <= wake_bytes <= 32:
        raise ValueError('wake bytes must be between 4 and 32')
    wire_address = bytes.fromhex(address)[::-1] if address else b'\xaa' * 6
    if kind == 'address':
        control, data = 0x13, b''
    elif kind in POINTS:
        control, di, *_ = POINTS[kind]
        data = bytes.fromhex(di)[::-1]
    else:
        raise ValueError('unsupported read operation')
    body = b'\x68' + wire_address + bytes([0x68, control, len(data)])
    return b'\xfe' * wake_bytes + dlt645_checksum(body + bytes((b + 0x33) & 255 for b in data))


def bcd_digits(data):
    if any((value & 15) > 9 or value >> 4 > 9 for value in data):
        return None
    return data[::-1].hex().upper()


def response(raw, kind, address=None):
    """Match checksum, direction, operation, address, DI and BCD before decoding."""
    if kind == 'address':
        control, di = 0x93, b''
    else:
        request_control, di_text, size, divisor, name, unit, label = POINTS[kind]
        control, di = request_control | 0x80, bytes.fromhex(di_text)[::-1]
    for start in range(len(raw)):
        data = raw[start:]
        if len(data) < 12 or data[0] != 0x68 or data[7] != 0x68:
            continue
        length = 12 + data[9]
        frame = data[:length]
        if len(frame) != length or frame[-1] != 0x16 or sum(frame[:-2]) & 255 != frame[-2]:
            continue
        meter_address = bcd_digits(frame[1:7])
        if meter_address is None or (address and meter_address != address):
            continue
        payload = bytes((value - 0x33) & 255 for value in frame[10:-2])
        reply = {'frame_hex': frame.hex(' ').upper(), 'meter_address': meter_address,
                 'checksum_valid': True, 'meter_reading_valid': False}
        if frame[8] == control | 0x40 and len(payload) == 1:
            return {**reply, 'status': 'meter_exception', 'error_bits': payload[0]}
        # Follow-up/continuation responses are not complete readings.
        if frame[8] != control:
            continue
        if kind == 'address':
            if len(payload) == 6 and payload == frame[1:7]:
                return {**reply, 'status': 'meter_address'}
            continue
        if len(payload) != len(di) + size or payload[:len(di)] != di:
            continue
        digits = bcd_digits(payload[len(di):])
        if digits is not None:
            return {**reply, 'status': 'meter_energy' if unit == 'kWh' else 'meter_measurement',
                    'meter_reading_valid': True,
                    'protocol': 'DL/T645-2007' if kind.endswith('2007') else 'DL/T645-1997',
                    'data_identifier': di[::-1].hex().upper(),
                    'name': name, 'label': label, 'value': int(digits) / divisor, 'unit': unit}
    return None
