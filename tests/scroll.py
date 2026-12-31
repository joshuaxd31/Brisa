"""python -B tests/scroll.py --exe path/to/brisa.exe --out path/to/scroll

Detects stuck or reversed scrolling, blank exposed strips, incorrect pixel shifts,
differences on revisiting a position and failure to restore the top with Home.
The fresh loopback page is static. Comparisons are within one run, not against a
reference browser: a consistently wrong layout can pass. bench.capture requests
a client repaint on a private desktop; it cannot measure visible flicker, tearing,
frame rate, or what the compositor presented between requests.
"""
import argparse
import ctypes
from hashlib import sha256
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import secrets
import threading
from unittest.mock import patch

from PIL import ImageChops
import win32con as c
import win32gui as gui

import bench
import controls
import flow


STEPS = 32
SHOTS = ('top', 'middle', 'bottom', 'return', 'home', 'failure')


def page(nonce):
    # Keep the geometry deterministic, even though the URL and title are fresh.
    rows = ''.join(f'<p><b>Tramo {i:03}</b> · El camino cruza el valle a {i * 13} metros. '
                   f'<i>Parada {i * 7}.</i></p>' for i in range(1, 181))
    return (f'<!doctype html><html><head><meta charset="utf-8"><title>Scroll {nonce}</title>'
            f'</head><body><h1>Cuaderno de ruta</h1>{rows}</body></html>').encode()


def scroll(hwnd, out, report):
    title = f"Scroll {report['nonce']} - Brisa"
    flow.wait(lambda: report['hits'] and gui.GetWindowText(hwnd) == title, title)
    dpi = controls.user.GetDpiForWindow(hwnd)
    _, _, width, height = gui.GetClientRect(hwnd)
    # main.c:resize, MulDiv rounding. Exclude the toolbar and the live meter.
    box = (0, (40 * dpi + 48) // 96, width, height - (44 * dpi + 48) // 96)
    report.update(title=title, dpi=dpi, document_box=box)
    frames = report['frames']

    def capture(action, label=None):
        # Complete any pending WM_PAINT before requesting a second paint for
        # PrintWindow. UpdateWindow leaves an already painted client alone.
        gui.UpdateWindow(hwnd)
        image, method = bench.capture(hwnd, client_repaint=True)
        controls.check(image.size == (width, height), 'client resized during scroll')
        frame = image.crop(box)
        y = controls.user.GetScrollPos(hwnd, c.SB_VERT)
        row = dict(action=action, y=y, method=method, sha256=sha256(frame.tobytes()).hexdigest())
        frames.append(row)
        if label:
            row['png'] = label + '.png'
            frame.save(out / row['png'], compress_level=2)
        return frame, row

    def send(msg, wparam, lparam=0):
        gui.SendMessageTimeout(hwnd, msg, wparam, lparam, c.SMTO_ABORTIFHUNG, 2000)

    top, first = capture('start', 'top')
    controls.check(first['y'] == 0, 'document did not start at zero')
    previous, last = top, first
    w, h = top.size
    seen = {0: first['sha256']}
    labels = {STEPS // 2: 'middle', STEPS: 'bottom', STEPS + STEPS // 2: 'return'}
    for step in range(1, STEPS * 2):
        down = step <= STEPS
        wheel = -c.WHEEL_DELTA if down else c.WHEEL_DELTA
        send(c.WM_MOUSEWHEEL, (wheel & 0xffff) << 16)
        frame, row = capture('down' if down else 'up', labels.get(step))
        delta = row['y'] - last['y']
        row['dy'] = delta
        try:
            controls.check(0 < (delta if down else -delta) < h, f'unexpected scroll delta {delta}')
            controls.check(row['sha256'] != last['sha256'], 'unchanged document')
            # Translate by the measured scroll distance, then compare all common RGB pixels.
            d = abs(delta)
            before, after = (previous, frame) if down else (frame, previous)
            diff = ImageChops.difference(before.crop((0, d, w, h)), after.crop((0, 0, w, h-d)))
            row['overlap_diff'] = diff.getbbox()
            controls.check(not row['overlap_diff'], 'shifted rows differ')
            strip = frame.crop((0, h-d, w, h) if down else (0, 0, w, d))
            low, high = strip.convert('L').getextrema()
            row['strip_contrast'] = high - low
            controls.check(high - low >= 100, 'blank or low-contrast exposed strip')
            if down:
                controls.check(row['sha256'] not in seen.values(), 'repeated document while descending')
                seen[row['y']] = row['sha256']
            else:
                controls.check(seen.get(row['y']) == row['sha256'], 'return pixels or position differ')
        except AssertionError as exc:
            frame.save(out / 'failure.png')
            raise AssertionError(f"step {step}, y={row['y']}: {exc}") from exc
        previous, last = frame, row
        report['scroll_frames'] = step

    # Leave one wheel step outstanding so Home must actually move the page.
    controls.check(last['y'] > 0, 'already at top before Home')
    send(c.WM_KEYDOWN, c.VK_HOME, 1)
    home, final = capture('home', 'home')
    report['restored_diff'] = ImageChops.difference(top, home).getbbox()
    controls.check(final['y'] == 0 and not report['restored_diff'], 'Home failed to restore position or pixels')
    controls.check(gui.GetWindowText(hwnd) == title, 'document changed during scroll')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--exe', type=Path, default=Path('dist/brisa.exe'))
    parser.add_argument('--out', type=Path, required=True)
    args = parser.parse_args()
    os.environ['BRISA_PRIVATE'] = '1'
    exe, out = args.exe.resolve(), args.out.resolve()
    out.mkdir(parents=True, exist_ok=True)
    nonce = secrets.token_hex(8)
    body = page(nonce)
    report = dict(exe=str(exe), nonce=nonce, hits=0, frames=[], scroll_frames=0, errors=[], update_window=True,
                  print_window_flags='PW_CLIENTONLY')

    class Handler(BaseHTTPRequestHandler):
        def do_GET(self):
            if self.path != '/' + nonce:
                self.send_error(404)
                return
            report['hits'] += 1
            self.send_response(200)
            self.send_header('Content-Type', 'text/html; charset=utf-8')
            self.send_header('Content-Length', str(len(body)))
            self.send_header('Cache-Control', 'no-store')
            self.end_headers()
            self.wfile.write(body)

        def log_message(self, *args):
            pass

    def exercise(hwnd, *_):
        scroll(hwnd, out, report)

    controls.user.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))
    try:
        for name in SHOTS:
            (out / (name + '.png')).unlink(missing_ok=True)
        report['exe_sha256'] = sha256(exe.read_bytes()).hexdigest()
        # controls.run binds the worker to a new desktop, verifies PID and desktop
        # before calling exercise, and closes the window and its job afterwards.
        with ThreadingHTTPServer(('127.0.0.1', 0), Handler) as server:
            worker = threading.Thread(target=server.serve_forever, args=(.05,), daemon=True)
            worker.start()
            try:
                with patch.object(controls, 'controls', exercise):
                    controls.run(exe, f'http://127.0.0.1:{server.server_port}/{nonce}', report)
            finally:
                server.shutdown()
                worker.join()
        controls.check(report['scroll_frames'] == 2 * STEPS - 1, 'incomplete scroll sequence')
    except Exception as exc:
        report['errors'].append(f'{type(exc).__name__}: {exc}')
    report['ok'] = not report['errors']
    summary = json.dumps(report, indent=2)
    (out / 'summary.json').write_text(summary + '\n', encoding='utf-8')
    print(summary)
    return int(not report['ok'])


if __name__ == '__main__':
    raise SystemExit(main())
