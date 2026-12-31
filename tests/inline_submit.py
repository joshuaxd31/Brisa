"""Exercise an inline-only GET form on loopback: python -B tests/inline_submit.py --out results/inline-submit"""
import argparse
import ctypes as ct
from hashlib import sha256
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
from pathlib import Path
from threading import Thread

from PIL import ImageChops
import win32con as c
import win32gui as gui

import bench
import controls
from controls import check, text
import flow
from search_bar import FIELD, page_color_bounds
from youtube import send


# Keep onsubmit the only JavaScript so the page exercises the runtime's initial scan.
FORM = b'''<!doctype html><title>Ready</title><body>
<h1 id="result">Ready</h1>
<form method="get" action="/unexpected" onsubmit="
    event.preventDefault();
    if (!event.defaultPrevented || event.submitter !== this.elements.go) return;
    this.count = (this.count || 0) + 1;
    document.getElementById('result').textContent = document.title =
        'Saved ' + this.count + ': ' + this.elements.q.value;">
    <input type="search" name="q" placeholder="Search">
    <button type="submit" id="go">Save</button>
</form></body>'''


class Fixture(BaseHTTPRequestHandler):
    def do_GET(self):
        self.server.requests.append(f'{self.command} {self.path}')
        if self.command != 'GET' or self.path != '/form':
            return self.send_error(404)
        self.send_response(200)
        self.send_header('Content-Type', 'text/html; charset=utf-8')
        self.send_header('Content-Length', str(len(FORM)))
        self.send_header('Cache-Control', 'no-store')
        self.end_headers()
        self.wfile.write(FORM)

    do_POST = do_GET

    def log_message(self, *args):
        pass


def exercise(hwnd, pid, folder, url, report):
    edit = flow.wait(lambda: flow.toolbar_edit(hwnd), 'address EDIT')
    go = gui.GetDlgItem(hwnd, flow.GO)
    dpi = controls.user.GetDpiForWindow(ct.c_void_p(hwnd))
    out = Path(report['out'])

    def shot(name):
        image = bench.capture(hwnd, client_repaint=True)[0]
        image.save(out / (name + '.png'))
        return image

    def click(x, y):
        pos = x | (y << 16)
        send(hwnd, c.WM_LBUTTONDOWN, c.MK_LBUTTON, pos)
        send(hwnd, c.WM_LBUTTONUP, 0, pos)

    def unchanged_url():
        address = text(edit)
        check(text(go) == 'Go' and address == url, f'unexpected address: {address}')

    def type_field(draft, key):
        click((left + right) // 2, (top + bottom) // 2)
        mode = text(go)
        check(mode == 'Apply' and not text(edit), f'expected empty JS editor, got {mode}: {text(edit)!r}')
        for char in draft:
            send(edit, c.WM_CHAR, ord(char), 1)
        check(text(edit) == draft, 'wrong input in Brisa editor')
        send(edit, c.WM_KEYDOWN, key, 1)

    def result(before, action, count):
        expected = f'Saved {count}: {value} - Brisa'
        flow.wait(lambda: gui.GetWindowText(hwnd) == expected, f'{action}: expected {expected}')
        after = shot(action)
        unchanged_url()
        diff = ImageChops.difference(before.crop(heading), after.crop(heading))
        changed = sum(diff.convert('L').histogram()[16:])
        report[action] = dict(title=expected, heading_pixels_changed=changed, url=text(edit))
        check(changed >= 8, f'{action}: result heading did not visibly change')
        return after

    try:
        flow.wait(lambda: gui.GetWindowText(hwnd) == 'Ready - Brisa', 'inline GET form')
        ready = shot('ready')
        field = page_color_bounds(ready, dpi, FIELD)
        check(field, 'missing GET field')
        left, top, right, bottom = field
        # Only the result heading is above the field. Exclude the editor, field and meter.
        heading = (0, (40 * dpi + 48) // 96, ready.width, top)
        type_field('Discard', c.VK_ESCAPE)
        unchanged_url()
        check(gui.GetWindowText(hwnd) == 'Ready - Brisa', 'Escape submitted the form')

        value = 'Café azul'
        type_field(value, c.VK_RETURN)
        entered = result(ready, 'enter', 1)
        button = flow.first_blue(entered, bottom)
        check(button, 'missing submit button below field')
        click(*button)
        result(entered, 'click', 2)
    except Exception:
        if gui.IsWindow(hwnd):
            report.update(last_title=gui.GetWindowText(hwnd), last_address=text(edit))
            shot('failure')
        raise


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--exe', type=Path, default=Path('dist/brisa.exe'))
    parser.add_argument('--out', type=Path, required=True)
    args = parser.parse_args()
    args.out.mkdir(exist_ok=False, parents=True)
    exe = args.exe.resolve()
    controls.user.SetProcessDpiAwarenessContext(ct.c_void_p(-4))
    report = dict(out=str(args.out), requests=[], errors=[],
                  exe_sha256=sha256(exe.read_bytes()).hexdigest(),
                  js_sha256=sha256(exe.with_name('brisa-js.dll').read_bytes()).hexdigest())
    controls.controls = exercise
    with ThreadingHTTPServer(('127.0.0.1', 0), Fixture) as server:
        server.requests = report['requests']
        Thread(target=server.serve_forever, args=(.05,), daemon=True).start()
        try:
            controls.run(exe, f'http://127.0.0.1:{server.server_port}/form', report)
        except Exception as exc:
            report['errors'].append(repr(exc))
        finally:
            server.shutdown()
    if report['requests'] != ['GET /form']:
        report['errors'].append(f"unexpected requests: {report['requests']}")
    report['ok'] = not report['errors']
    summary = json.dumps(report, indent=2)
    (args.out / 'summary.json').write_text(summary + '\n', encoding='utf-8')
    print(summary)
    return int(not report['ok'])


if __name__ == '__main__':
    raise SystemExit(main())
