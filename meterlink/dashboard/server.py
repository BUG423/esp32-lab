#!/usr/bin/env python3
"""Authenticated, read-only demo dashboard; never connects to device or MQTT."""
import argparse
import hashlib
import hmac
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import logging
from pathlib import Path
import threading
import time
from urllib.parse import parse_qs, urlsplit

from data import DashboardData

STATIC = Path(__file__).resolve().parent / 'static'
ASSETS = {'': ('index.html', 'text/html; charset=utf-8'),
          'index.html': ('index.html', 'text/html; charset=utf-8'),
          'app.js': ('app.js', 'text/javascript; charset=utf-8'),
          'style.css': ('style.css', 'text/css; charset=utf-8')}


class Server(ThreadingHTTPServer):
    daemon_threads = True
    request_queue_size = 24
    def __init__(self, address, database, token):
        if len(token) < 32:
            raise ValueError('A strong read-only access token is required')
        self.database, self.token = database, token
        self.cache = {}
        self.cache_lock = threading.Lock()
        self.query_slots = threading.BoundedSemaphore(3)
        self.slots = threading.BoundedSemaphore(16)
        super().__init__(address, Handler)

    def process_request(self, request, client_address):
        if not self.slots.acquire(blocking=False):
            request.close()
            return
        try:
            super().process_request(request, client_address)
        except Exception:
            self.slots.release()
            raise

    def process_request_thread(self, request, client_address):
        try:
            super().process_request_thread(request, client_address)
        finally:
            self.slots.release()


class Handler(BaseHTTPRequestHandler):
    server_version = 'MeterLink'
    sys_version = ''

    def setup(self):
        super().setup()
        self.connection.settimeout(10)

    def log_message(self, fmt, *args):
        # Never include URL fragments, query strings, authentication or payloads.
        logging.info('%s %s', self.command, urlsplit(self.path).path[:100])

    def respond(self, status, body, content_type='application/json; charset=utf-8'):
        body = body if isinstance(body, bytes) else json.dumps(body, ensure_ascii=False).encode()
        self.send_response(status)
        self.send_header('Content-Type', content_type)
        self.send_header('Content-Length', str(len(body)))
        self.send_header('Cache-Control', 'no-store')
        self.send_header('X-Content-Type-Options', 'nosniff')
        self.send_header('Referrer-Policy', 'no-referrer')
        self.send_header('X-Frame-Options', 'DENY')
        self.send_header('Content-Security-Policy', "default-src 'self'; script-src 'self'; style-src 'self'; img-src 'self' data:; connect-src 'self'; frame-ancestors 'none'; base-uri 'none'; form-action 'self'")
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        if len(self.path) > 2048:
            return self.respond(414, {'error': '请求过长'})
        url = urlsplit(self.path)
        if url.path == '/':
            self.send_response(302)
            self.send_header('Location', '/meterlink/')
            self.end_headers()
            return
        if not url.path.startswith('/meterlink/'):
            return self.respond(404, {'error': '页面不存在'})
        name = url.path[len('/meterlink/'):]
        if name in ASSETS:
            file, kind = ASSETS[name]
            return self.respond(200, (STATIC / file).read_bytes(), kind)
        if name != 'api/dashboard':
            return self.respond(404, {'error': '页面不存在'})
        supplied = self.headers.get('Authorization', '')
        if not hmac.compare_digest(supplied.encode(), ('Bearer ' + self.server.token).encode()):
            return self.respond(401, {'error': '请输入有效的只读访问密钥'})
        try:
            query = parse_qs(url.query, keep_blank_values=True)
            if any(k not in {'device', 'window', 'history', 'event_filter'} or len(v) != 1 for k, v in query.items()):
                raise ValueError('查询参数无效')
            device = query.get('device', [None])[0]
            window = int(query.get('window', ['900'])[0])
            history = query.get('history', ['0'])[0]
            event_filter = query.get('event_filter', ['important'])[0]
            if history not in ('0', '1') or window not in (300, 900, 3600) or event_filter not in ('important', 'all', 'gap', 'boot'):
                raise ValueError('时间窗口无效')
            key = (device, window, history, event_filter)
            with self.server.cache_lock:
                cached = self.server.cache.get(key)
            body = cached[1] if cached and time.monotonic() - cached[0] < 3 else None
            if body is None:
                if not self.server.query_slots.acquire(timeout=2):
                    return self.respond(503, {'error': '查询繁忙，请稍后重试'})
                try:
                    with self.server.cache_lock:
                        cached = self.server.cache.get(key)
                    if cached and time.monotonic() - cached[0] < 3:
                        body = cached[1]
                    else:
                        snapshot = DashboardData(self.server.database).snapshot(device, window, history == '1', event_filter)
                        body = json.dumps(snapshot, ensure_ascii=False, allow_nan=False).encode()
                        with self.server.cache_lock:
                            if len(self.server.cache) >= 32:
                                self.server.cache.clear()
                            self.server.cache[key] = (time.monotonic(), body)
                finally:
                    self.server.query_slots.release()
            return self.respond(200, body)
        except ValueError:
            return self.respond(400, {'error': '设备或查询参数无效'})
        except Exception:
            logging.exception('Read-only dashboard query failed')
            return self.respond(503, {'error': '暂时无法读取云端记录，请稍后重试'})


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--host', default='127.0.0.1')
    p.add_argument('--port', type=int, default=8088)
    p.add_argument('--database', type=Path, required=True)
    p.add_argument('--token-file', type=Path, required=True)
    args = p.parse_args()
    logging.basicConfig(level=logging.INFO, format='%(asctime)s %(message)s')
    server = Server((args.host, args.port), args.database, args.token_file.read_text().strip())
    logging.info('Read-only dashboard listening on %s:%s', args.host, args.port)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        server.server_close()


if __name__ == '__main__':
    main()
