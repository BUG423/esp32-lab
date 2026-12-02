"""Verify public MQTT ingress without restarting services or publishing measurements."""
import argparse
import json
import pathlib
import threading
import time
import uuid
from datetime import datetime, timezone

import paho.mqtt.client as mqtt


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--credentials', required=True, type=pathlib.Path)
    parser.add_argument('--output', required=True, type=pathlib.Path)
    args = parser.parse_args()
    credentials = json.loads(args.credentials.read_text())
    token = uuid.uuid4().hex
    identifier = 'ml-ingress-' + token[:20]
    topic = 'meterlink/ops/verification/' + token + '/ingress'
    payload = json.dumps({'test': 'public_ingress', 'nonce': token}).encode()
    client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2, client_id=identifier,
                         protocol=mqtt.MQTTv311)
    client.username_pw_set('meterlink-operator', credentials['accounts']['meterlink-operator'])
    connected, subscribed, received = (threading.Event() for _ in range(3))
    report = {'checked_utc': datetime.now(timezone.utc).isoformat(),
              'host': credentials['host'], 'port': credentials['port'],
              'client_id': identifier, 'test_topic': topic,
              'synthetic_telemetry_published': False, 'success': False}
    def on_connect(c, u, flags, reason, properties):
        report['connack'] = reason.value
        connected.set()
    def on_subscribe(c, u, mid, reasons, properties):
        report['suback'] = [reason.value for reason in reasons]
        subscribed.set()
    def on_message(c, u, message):
        if message.topic == topic and bytes(message.payload) == payload:
            received.set()
    client.on_connect = on_connect
    client.on_subscribe = on_subscribe
    client.on_message = on_message
    client.connect_timeout = 8
    started = time.monotonic()
    try:
        client.connect(credentials['host'], credentials['port'], 20)
        client.loop_start()
        if not connected.wait(12) or report.get('connack') != 0:
            raise RuntimeError('Public authenticated MQTT connection not established')
        client.subscribe(topic, qos=1)
        if not subscribed.wait(10) or report.get('suback') != [1]:
            raise RuntimeError('Public MQTT subscription not accepted')
        publication = client.publish(topic, payload, qos=1, retain=False)
        publication.wait_for_publish(timeout=10)
        report['qos1_publish_acked'] = publication.is_published()
        report['exact_payload_received'] = received.wait(10)
        if not report['qos1_publish_acked'] or not report['exact_payload_received']:
            raise RuntimeError('Public MQTT round trip failed')
        report['success'] = True
    except Exception as exc:
        report['error_type'] = type(exc).__name__
        report['error'] = str(exc)
    finally:
        client.disconnect()
        client.loop_stop()
        report['elapsed_seconds'] = time.monotonic() - started
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(json.dumps(report, indent=2) + '\n')
        print(json.dumps(report), flush=True)
    return 0 if report['success'] else 1


if __name__ == '__main__':
    raise SystemExit(main())
