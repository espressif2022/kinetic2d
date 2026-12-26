#!/usr/bin/env python3
"""Standalone local Web UI server for tools/quick_face.

Serves the portrait-to-EMS1 Web UI, optional local MediaPipe assets, and native
rig_frame preview endpoints. Binds to 127.0.0.1:8765 by default.
"""
from __future__ import annotations

import argparse
import base64
from http import HTTPStatus
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import io
import json
import mimetypes
from pathlib import Path
import sys
from urllib.parse import urlparse

from PIL import Image

HERE = Path(__file__).resolve().parent
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))

import fetch_mediapipe
import quick_face

WEB_DIR = HERE / 'web'
MEDIAPIPE_DIR = HERE / 'mediapipe'
MAX_BODY_BYTES = 24 * 1024 * 1024

ALLOWED_WEB_FILES = {
    '/': ('index.html', 'text/html; charset=utf-8'),
    '/index.html': ('index.html', 'text/html; charset=utf-8'),
    '/quick.css': ('quick.css', 'text/css; charset=utf-8'),
    '/quick.js': ('quick.js', 'application/javascript; charset=utf-8'),
    '/face-edit.js': ('face-edit.js', 'application/javascript; charset=utf-8'),
    '/face-worker.js': ('face-worker.js', 'application/javascript; charset=utf-8'),
}
ALLOWED_PROJECT_FILES = {'project.zip', 'project-original.zip', '0.png', '1.png', '2.png', '3.png', 'source.png', 'front.ems1'}
ALLOWED_MEDIAPIPE_FILES = set(fetch_mediapipe.ALL_EXPECTED.keys())


def _allowed_hostnames(bind_host: str) -> set[str]:
    hosts = {'127.0.0.1', 'localhost', '[::1]', '::1'}
    if bind_host and bind_host not in ('0.0.0.0', '::'):
        hosts.add(bind_host.lower())
    return hosts


def _hostname_from_header(value: str) -> str:
    v = value.strip()
    if '://' in v:
        return (urlparse(v).hostname or '').lower()
    if v.startswith('['):
        end = v.find(']')
        return v[:end + 1].lower() if end != -1 else v.lower()
    return v.split(':', 1)[0].lower()


def make_handler(bind_host: str):
    allowed_hosts = _allowed_hostnames(bind_host)
    wildcard_bind = bind_host in ('0.0.0.0', '::')

    class QuickFaceHandler(BaseHTTPRequestHandler):
        protocol_version = 'HTTP/1.1'

        def log_message(self, fmt: str, *args) -> None:
            sys.stderr.write(f'[quick_face] {self.address_string()} - {fmt % args}\n')

        def _send_bytes(self, code: int, content_type: str, body: bytes, *, extra_headers: dict | None = None) -> None:
            self.send_response(code)
            self.send_header('Content-Type', content_type)
            self.send_header('Content-Length', str(len(body)))
            self.send_header('Cache-Control', 'no-store')
            self.send_header('X-Content-Type-Options', 'nosniff')
            if extra_headers:
                for k, v in extra_headers.items():
                    self.send_header(k, v)
            self.end_headers()
            self.wfile.write(body)

        def _send_json(self, code: int, payload) -> None:
            body = json.dumps(payload, ensure_ascii=False).encode('utf-8')
            self._send_bytes(code, 'application/json; charset=utf-8', body)

        def _send_error_text(self, code: int, message: str) -> None:
            # Close keep-alive connection on errors so unread POST bodies cannot desync framing.
            self.close_connection = True
            self._send_bytes(
                code,
                'text/plain; charset=utf-8',
                message.encode('utf-8'),
                extra_headers={'Connection': 'close'},
            )

        def _check_origin_and_host(self) -> bool:
            host_hdr = self.headers.get('Host', '')
            host_name = _hostname_from_header(host_hdr) if host_hdr else ''
            origin = self.headers.get('Origin')
            origin_host = _hostname_from_header(origin) if origin else ''
            if wildcard_bind:
                # Even on 0.0.0.0 / ::, block cross-origin CSRF when Origin != Host.
                if origin and host_name and origin_host != host_name:
                    self._send_error_text(HTTPStatus.FORBIDDEN, 'Forbidden cross-origin request')
                    return False
                return True
            if host_hdr and host_name not in allowed_hosts:
                self._send_error_text(HTTPStatus.FORBIDDEN, 'Forbidden Host header')
                return False
            if origin and origin_host not in allowed_hosts:
                self._send_error_text(HTTPStatus.FORBIDDEN, 'Forbidden Origin header')
                return False
            return True

        def _read_json_body(self) -> dict | None:
            ctype = self.headers.get_content_type()
            if ctype != 'application/json':
                self._send_error_text(HTTPStatus.UNSUPPORTED_MEDIA_TYPE, 'Content-Type must be application/json')
                return None
            raw_len = self.headers.get('Content-Length')
            if raw_len is None:
                self._send_error_text(HTTPStatus.LENGTH_REQUIRED, 'Missing Content-Length')
                return None
            try:
                length = int(raw_len)
            except ValueError:
                self._send_error_text(HTTPStatus.BAD_REQUEST, 'Invalid Content-Length')
                return None
            if length < 0 or length > MAX_BODY_BYTES:
                self._send_error_text(HTTPStatus.REQUEST_ENTITY_TOO_LARGE, 'Request body too large')
                return None
            data = self.rfile.read(length)
            try:
                parsed = json.loads(data.decode('utf-8'))
            except Exception:
                self._send_error_text(HTTPStatus.BAD_REQUEST, 'Invalid JSON payload')
                return None
            if not isinstance(parsed, dict):
                self._send_error_text(HTTPStatus.BAD_REQUEST, 'JSON body must be an object')
                return None
            return parsed

        def do_GET(self) -> None:
            if not self._check_origin_and_host():
                return
            path = urlparse(self.path).path

            if path == '/api/config':
                self._send_json(HTTPStatus.OK, {
                    'mediapipe_ready': fetch_mediapipe.is_mediapipe_ready(MEDIAPIPE_DIR),
                    'native_renderer': quick_face.FRAME_BIN.is_file(),
                    'clips': list(quick_face.PUBLIC_CLIPS),
                    'demo_levels': quick_face.demo_line_levels(),
                })
                return

            if path == '/quick-line.wav':
                self._send_bytes(HTTPStatus.OK, 'audio/wav', quick_face.demo_line_wav())
                return

            if path in ALLOWED_WEB_FILES:
                filename, ctype = ALLOWED_WEB_FILES[path]
                target = WEB_DIR / filename
                if not target.is_file():
                    self._send_error_text(HTTPStatus.NOT_FOUND, 'Not found')
                    return
                self._send_bytes(HTTPStatus.OK, ctype, target.read_bytes())
                return

            if path.startswith('/mediapipe/'):
                name = path[len('/mediapipe/'):]
                if '/' in name or name not in ALLOWED_MEDIAPIPE_FILES:
                    self._send_error_text(HTTPStatus.NOT_FOUND, 'Not found')
                    return
                target = MEDIAPIPE_DIR / name
                if not target.is_file():
                    self._send_error_text(HTTPStatus.NOT_FOUND, 'MediaPipe asset not downloaded')
                    return
                ctype = (
                    'application/wasm' if name.endswith('.wasm')
                    else 'application/javascript; charset=utf-8' if name.endswith('.js')
                    else 'application/octet-stream'
                )
                self._send_bytes(HTTPStatus.OK, ctype, target.read_bytes())
                return

            if path.startswith('/quick-files/'):
                parts = path[len('/quick-files/'):].split('/')
                if len(parts) != 2:
                    self._send_error_text(HTTPStatus.NOT_FOUND, 'Not found')
                    return
                pid, filename = parts
                if not quick_face.VALID_ID.fullmatch(pid) or filename not in ALLOWED_PROJECT_FILES:
                    self._send_error_text(HTTPStatus.NOT_FOUND, 'Not found')
                    return
                if filename.endswith('.zip'):
                    try:
                        data = quick_face.export_project(pid, filename == 'project-original.zip')
                    except (ValueError, OSError) as exc:
                        self._send_error_text(HTTPStatus.BAD_REQUEST, str(exc))
                        return
                    self._send_bytes(HTTPStatus.OK, 'application/zip', data, extra_headers={
                        'Content-Disposition': f'attachment; filename="{pid}.zip"'})
                    return
                target = quick_face.path_for(pid) / filename
                if not target.is_file():
                    self._send_error_text(HTTPStatus.NOT_FOUND, 'Not found')
                    return
                ctype = mimetypes.guess_type(filename)[0] or 'application/octet-stream'
                extra = {'Content-Disposition': f'attachment; filename="{pid}.ems1"'} if filename.endswith('.ems1') else None
                self._send_bytes(HTTPStatus.OK, ctype, target.read_bytes(), extra_headers=extra)
                return

            self._send_error_text(HTTPStatus.NOT_FOUND, 'Not found')

        def do_POST(self) -> None:
            if not self._check_origin_and_host():
                return
            path = urlparse(self.path).path
            req = self._read_json_body()
            if req is None:
                return

            try:
                if path == '/quick/list':
                    self._send_json(HTTPStatus.OK, quick_face.list_projects())
                    return

                if path == '/quick/import':
                    raw_b64 = req.get('image')
                    if not isinstance(raw_b64, str) or not raw_b64:
                        raise ValueError('missing base64 image field')
                    try:
                        img_bytes = base64.b64decode(raw_b64, validate=True)
                    except Exception as exc:
                        raise ValueError('invalid base64 image payload') from exc
                    raw_project = req.get('projectZip')
                    if raw_project:
                        img, preset, expected = quick_face.read_project(io.BytesIO(img_bytes))
                        req = {'recipe': preset}
                    else:
                        img = quick_face.open_rgba_image(io.BytesIO(img_bytes))
                    result = quick_face.build_face(img, req, expected=expected if raw_project else None)
                    self._send_json(HTTPStatus.OK, result)
                    return

                if path == '/quick/eye':
                    self._send_json(HTTPStatus.OK, quick_face.revise_eye(req))
                    return

                if path == '/quick/save':
                    pid = req.get('id')
                    if not isinstance(pid, str):
                        raise ValueError('missing project id')
                    self._send_json(HTTPStatus.OK, quick_face.publish(pid))
                    return

                if path == '/quick/pose':
                    png = quick_face.render_pose(req)
                    self._send_bytes(HTTPStatus.OK, 'image/png', png)
                    return

                self._send_error_text(HTTPStatus.NOT_FOUND, 'Unknown endpoint')
            except FileNotFoundError as exc:
                self._send_error_text(HTTPStatus.NOT_FOUND, str(exc))
            except ValueError as exc:
                self._send_error_text(HTTPStatus.BAD_REQUEST, str(exc))
            except Exception as exc:
                self._send_error_text(HTTPStatus.INTERNAL_SERVER_ERROR, str(exc))

    return QuickFaceHandler


def create_server(host: str = '127.0.0.1', port: int = 8765) -> ThreadingHTTPServer:
    return ThreadingHTTPServer((host, port), make_handler(host))


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--host', default='127.0.0.1', help='Bind host (default: 127.0.0.1)')
    parser.add_argument('--port', type=int, default=8765, help='Bind port (default: 8765)')
    args = parser.parse_args(argv)

    if args.host not in ('127.0.0.1', 'localhost', '::1'):
        print(
            f'WARNING: binding to non-loopback address {args.host}; '
            f'do not expose this local authoring tool to untrusted networks.',
            file=sys.stderr,
        )

    server = create_server(args.host, args.port)
    actual_host, actual_port = server.server_address[:2]
    mp_status = 'ready' if fetch_mediapipe.is_mediapipe_ready(MEDIAPIPE_DIR) else 'not downloaded (using NumPy + 3-click fallback)'
    rf_status = str(quick_face.FRAME_BIN) if quick_face.FRAME_BIN.is_file() else 'not built (thumbnail fallback)'
    print(f'Quick Face Studio running at http://{actual_host}:{actual_port}/')
    print(f'  MediaPipe:    {mp_status}')
    print(f'  rig_frame:    {rf_status}')
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        print('\nShutting down.')
    finally:
        server.server_close()
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
