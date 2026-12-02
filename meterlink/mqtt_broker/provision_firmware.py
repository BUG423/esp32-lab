#!/usr/bin/env python3
"""Generate private per-board build headers; never print or commit passwords."""
import argparse
import json
import os
from pathlib import Path


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--credentials', required=True, type=Path)
    parser.add_argument('--meterlink-root', type=Path, default=Path(__file__).resolve().parents[1])
    args = parser.parse_args()
    credentials = json.loads(args.credentials.read_text())
    results = []
    for project, device in [('cellular_standalone', 'ml-b81f3fc62e74'),
                            ('meter_cellular_standalone', 'ml-84c7bb54b108')]:
        password = credentials['accounts'][device]
        if len(password) < 24 or not password.isascii() or not password.isalnum():
            raise ValueError('Expected a generated strong ASCII credential')
        values = {'METERLINK_MQTT_HOST': credentials['host'],
                  'METERLINK_MQTT_PORT': credentials['port'],
                  'METERLINK_MQTT_DEVICE_ID': device,
                  'METERLINK_MQTT_USERNAME': device,
                  'METERLINK_MQTT_PASSWORD': password}
        header = '#pragma once\n/* Generated locally; contains this board\'s credential. */\n'
        header += ''.join(f'#define {name} {json.dumps(value)}\n' for name, value in values.items())
        path = args.meterlink_root/project/'main/mqtt_credentials.local.h'
        descriptor = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
        with os.fdopen(descriptor, 'w') as handle:
            handle.write(header)
        os.chmod(path, 0o600)
        results.append(dict(project=project, device_id=device, host=credentials['host'],
                            port=credentials['port'], header=str(path.resolve())))
    print(json.dumps(results, indent=2))


if __name__ == '__main__':
    main()
