"""Run from projects/tianyi_stage. One native stage shared by local viewers."""
import argparse
import ctypes as C
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
import math
import threading
import time
from urllib.parse import parse_qs, urlsplit


class Studio:
    def __init__(self, library):
        lib = self.lib = C.CDLL(str(Path(library).resolve()))
        lib.studio_frame.argtypes = [C.c_float] + [C.c_int]*4 + [C.c_float]*2
        lib.studio_frame.restype = C.c_void_p
        lib.studio_free.argtypes = [C.c_void_p]
        lib.studio_jpeg.argtypes = [C.POINTER(C.c_void_p)]
        lib.studio_jpeg.restype = C.c_ulong
        lib.studio_action.restype = lib.studio_pending.restype = C.c_char_p
        lib.studio_time.restype = lib.studio_yaw.restype = C.c_float
        lib.studio_open()
        self.last = None
        self.lock = threading.Lock()

    def render(self, query):
        def number(key, low, high, default=0):
            n = float(query.get(key, [default])[0])
            if not math.isfinite(n) or not low <= n <= high:
                raise ValueError(key)
            return n
        args = (int(number('scene', 0, 2)), int(number('mic', -1, 2, -1)),
                int(number('cue', 0, 8)), int(number('g', 0, 4)),
                number('x', -7200, 7200), number('y', 0, 480))
        with self.lock:
            now = time.monotonic()
            dt = min(.09, now - self.last) if self.last else .04
            self.last = now
            lib = self.lib
            lib.studio_frame(dt, *args)
            ptr = C.c_void_p()
            size = lib.studio_jpeg(C.byref(ptr))
            try:
                data = C.string_at(ptr, size)
            finally:
                lib.studio_free(ptr)
            return data, ','.join(map(str, [lib.studio_action().decode(),
                lib.studio_pending().decode(), lib.studio_mic(),
                round(lib.studio_yaw(), 2), round(lib.studio_time(), 3)]))


class Viewer(BaseHTTPRequestHandler):
    disable_nagle_algorithm = True
    protocol_version = 'HTTP/1.1'

    def log_message(self, fmt, *args):
        pass

    def do_GET(self):
        url = urlsplit(self.path)
        if self.headers.get('Sec-Fetch-Site') == 'cross-site':
            return self.send_error(403)
        if url.path == '/':
            data = Path('host/studio.html').read_bytes()
            mime, status = 'text/html; charset=utf-8', ''
        elif url.path in ("/loop.mp3", "/coast.png", "/rooftop.png"):
            data = (Path("host/art") / url.path[1:]).read_bytes()
            mime, status = ("audio/mpeg" if url.path.endswith(".mp3") else "image/png"), ""
        elif url.path == '/frame':
            try:
                data, status = studio.render(parse_qs(url.query, max_num_fields=10))
            except ValueError:
                return self.send_error(400)
            mime = 'image/jpeg'
        else:
            return self.send_error(404)
        self.send_response(200)
        self.send_header('Content-Type', mime)
        self.send_header('Content-Length', str(len(data)))
        self.send_header('Cache-Control', 'no-store')
        self.send_header('X-Stage', status)
        self.end_headers()
        try:
            self.wfile.write(data)
        except (ConnectionResetError, BrokenPipeError):
            pass


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--library', default='/tmp/tianyi-studio/libtianyi_studio.so')
    parser.add_argument('--port', type=int, default=18967)
    parser.add_argument('--demo', type=Path)
    args = parser.parse_args()
    studio = Studio(args.library)
    if args.demo:
        events = {52: (1,0), 162: (-1,1), 211: (2,0), 340: (-1,3),
                  500: (0,7), 590: (1,2), 680: (-1,8)}
        with args.demo.open('wb') as f:
            prev = None
            for i in range(800):
                mic, cue = events.get(i, (-1,0))
                g, x, y = (0,0,0)
                if 151 <= i < 188:
                    g, x, y = 4, 85 + (i-151)*8, 144
                if i == 570:
                    g, x, y = 1, 220, 118
                buf = studio.lib.studio_frame(.04, 0 if i<200 else 1 if i<500 else 2,
                                              mic, cue, g, x, y)
                state = (studio.lib.studio_action(), studio.lib.studio_mic())
                if prev != state:
                    print('demo', i/25, state, flush=True)
                    prev = state
                f.write(C.string_at(buf, 480*480*2))
    else:
        server = ThreadingHTTPServer(('127.0.0.1', args.port), Viewer)
        print(f'http://127.0.0.1:{args.port}/', flush=True)
        server.serve_forever()
