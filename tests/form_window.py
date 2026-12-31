"""Offline form regression: python -B tests/form_window.py --exe dist/brisa.exe --out results/form"""
import argparse
import csv
import ctypes as ct
from hashlib import sha256
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
from pathlib import Path
from threading import Thread
from urllib.parse import parse_qsl

from PIL import ImageChops
import win32con as c
import win32gui as gui
import win32process as proc

import bench
from controls import check, records, text, user
import flow
from pagination import spans
from reading import latest


FORM = b"""<!doctype html><html><head><title>Sample form</title></head><body>
<h1>Sample form</h1>
<form method=post action='/save'><input type=hidden name=page value='a&amp;b'><p><label><input type=checkbox name='color' value='blue' required>Blue</label></p><button type=submit name=save value=yes>Save choice</button></form>
</body></html>"""
RESULT = (b'<!doctype html><html><head><title>Saved choice</title></head>'
          b'<body><h1>Saved choice</h1></body></html>')
SCRIPTED = FORM.replace(b"<input type=checkbox name='color' value='blue' required>",
                        b'<input id="choice">').replace(b'</body>', b'''<script>
    const box=document.querySelector('#choice');
    box.name='color'; box.value='blue'; box.type='checkbox'; box.required=true;
    document.addEventListener('change', e=>document.title=e.target.checked?'Blue selected':'Sample form');
    </script></body>''')


class Fixture(BaseHTTPRequestHandler):
    def serve(self):
        route = f'{self.command} {self.path}'
        cookies = sorted(pair.strip() for header in self.headers.get_all('Cookie', [])
                         for pair in header.split(';'))
        body = self.rfile.read(int(self.headers.get('Content-Length', 0)))
        self.server.requests.append(dict(route=route, cookies=cookies, body=body.decode('ascii', 'replace'),
                                         origin=self.headers.get('Origin'),
                                         content_type=self.headers.get('Content-Type', '')))
        if route == 'GET /form':
            self.send_response(403)
            self.send_header('cf-mitigated', 'challenge')
            self.send_header('Set-Cookie', 'choice=one; Path=/; HttpOnly')
            data = SCRIPTED if self.server.scripted else FORM
        elif route == 'POST /save':
            if (cookies != ['choice=one'] or self.headers.get('Origin') != 'http://' + self.headers['Host']
                    or self.headers.get_content_type() != 'application/x-www-form-urlencoded'
                    or body != b'page=a%26b&color=blue&save=yes'):
                return self.send_error(400)
            self.send_response(303)
            self.send_header('Location', '/result')
            self.send_header('Set-Cookie', 'session=two; Path=/; HttpOnly')
            data = b''
        elif route == 'GET /result':
            if cookies != ['choice=one', 'session=two'] or body:
                return self.send_error(403)
            self.send_response(200)
            data = RESULT
        else:
            return self.send_error(404)
        self.send_header('Content-Type', 'text/html; charset=utf-8')
        self.send_header('Content-Length', str(len(data)))
        self.send_header('Cache-Control', 'no-store')
        self.end_headers()
        self.wfile.write(data)

    do_GET = do_POST = serve

    def log_message(self, *args):
        pass


def verify_requests(requests):
    # Check the wire data on the test thread so handler failures can't pass silently.
    routes = [r['route'] for r in requests]
    check(routes == ['GET /form', 'POST /save', 'GET /result'], f'unexpected requests: {routes}')
    form, post, result = requests
    check(not form['cookies'] and not form['body'], f'expected a fresh GET: {form}')
    check(post['cookies'] == ['choice=one'], f'wrong POST cookies: {post}')
    check(post['content_type'].partition(';')[0].strip().lower() == 'application/x-www-form-urlencoded',
          f'wrong form content type: {post}')
    fields = parse_qsl(post['body'], keep_blank_values=True, strict_parsing=True)
    check(sorted(fields) == [('color', 'blue'), ('page', 'a&b'), ('save', 'yes')], f'wrong form data: {post}')
    check(result['cookies'] == ['choice=one', 'session=two'] and not result['body'],
          f'wrong redirected GET: {result}')


def checkbox(image, dpi):
    def px(n):
        return (n * dpi + 48) // 96

    # The heading anchors X even if the empty box is too pale for the ink mask.
    # The second row (box and label) supplies Y. Exclude the toolbar and meter.
    top = px(40)
    page = image.crop((0, top, image.width, image.height - px(44)))
    ink = page.getchannel('G').point(lambda g: 255 if g < 215 else 0)
    rows = [(a, b) for a, b in spans(ink.getprojection()[1], px(4)) if b - a >= px(6)]
    check(len(rows) >= 3, f'expected heading, checkbox and submit rows: {rows}')
    (a, b), (y, bottom) = rows[:2]
    left = ink.crop((0, a, ink.width, b)).getbbox()[0]
    return left, top + y, left + px(20), top + bottom


def exercise(hwnd, handle, args, base, report):
    edit = flow.wait(lambda: flow.toolbar_edit(hwnd), 'address EDIT')
    dpi = report['dpi'] = user.GetDpiForWindow(ct.c_void_p(hwnd))
    meter = args.out / 'internal.csv'

    def shot(name):
        image, method = bench.capture(hwnd)
        path = args.out / (name + '.png')
        image.save(path, compress_level=2)
        report['screenshots'][name] = dict(method=method, sha256=sha256(path.read_bytes()).hexdigest(),
                                           title=gui.GetWindowText(hwnd), url=text(edit), sample=latest(meter),
                                           http_status=gui.SendMessage(hwnd, c.WM_APP + 43, 0, 0),
                                           document_state=gui.SendMessage(hwnd, c.WM_APP + 44, 0, 0))
        return image

    def ready(name, title, status, state):
        flow.wait(lambda: gui.GetWindowText(hwnd) == title + ' - Brisa', title)
        # Both pages reach phase 3. Require a fresh sample after the title changes.
        start = (latest(meter) or {}).get('ms', -1)

        def loaded():
            row = latest(meter)
            return row and row['ms'] > start and row['phase'] == 3

        flow.wait(loaded, f'{title}: READY')
        image = shot(name)
        info = report['screenshots'][name]
        check(info['url'] == base + '/' + name, f'{name}: unexpected address {info["url"]}')
        check((info['http_status'], info['document_state']) == (status, state),
              f'{name}: expected HTTP {status}, document state {state}: {info}')
        return image

    def click(x, y):
        pos = (y << 16) | x
        gui.SendMessageTimeout(hwnd, c.WM_LBUTTONDOWN, c.MK_LBUTTON, pos, c.SMTO_ABORTIFHUNG, 2000)
        gui.SendMessageTimeout(hwnd, c.WM_LBUTTONUP, 0, pos, c.SMTO_ABORTIFHUNG, 2000)

    try:
        gui.SendMessage(edit, c.WM_SETTEXT, 0, base + '/form')
        gui.PostMessage(edit, c.WM_KEYDOWN, c.VK_RETURN, 1)
        before = ready('form', 'Sample form', 403, 2)
        box = report['checkbox'] = checkbox(before, dpi)
        left, top, right, bottom = box
        button = report['submit'] = flow.first_blue(before, bottom)
        check(button, 'missing blue Save choice text below checkbox')
        click(*button)
        check(gui.GetWindowText(hwnd) == 'Sample form - Brisa' and len(report['requests']) == 1,
              'required checkbox did not block submission')
        click((left + right) // 2, (top + bottom) // 2)
        if args.scripted:
            flow.wait(lambda: gui.GetWindowText(hwnd) == 'Blue selected - Brisa', 'delegated change event')
        checked = shot('checked')
        check(report['screenshots']['checked']['document_state'] == 2, 'verification flag lost after click')
        diff = ImageChops.difference(before.crop(box), checked.crop(box))
        changed = report['changed_pixels'] = sum(diff.convert('L').histogram()[16:])
        check(changed >= 8, f'checkbox did not visibly change: {changed} pixels')
        label = report['label'] = (right+round(dpi*14/96), (top+bottom)//2)
        click(*label)
        check(not ImageChops.difference(before.crop(box), shot('unchecked').crop(box)).getbbox(),
              'label did not restore the unchecked state')
        click(*label)
        check(len(report['requests']) == 1, 'unexpected request before submit')
        click(*button)
        ready('result', 'Saved choice', 200, 0)
    except Exception:
        if gui.IsWindow(hwnd):
            try:
                shot('failure')
            except Exception as exc:
                report['capture_error'] = str(exc)
        raise
    finally:
        mem = proc.GetProcessMemoryInfo(handle)
        report.update(host_peak_ws_bytes=mem['PeakWorkingSetSize'], host_peak_commit_bytes=mem['PeakPagefileUsage'])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--exe', type=Path, default=Path('dist/brisa.exe'))
    parser.add_argument('--out', type=Path, required=True)
    parser.add_argument('--scripted', action='store_true')
    args = parser.parse_args()
    args.exe, args.out, args.cycles = args.exe.resolve(), args.out.resolve(), 0
    args.out.mkdir(exist_ok=True, parents=True)
    user.SetProcessDpiAwarenessContext(ct.c_void_p(-4))
    report = dict(exe=str(args.exe), scripted=args.scripted, requests=[], screenshots={}, errors=[])
    try:
        report['exe_sha256'] = sha256(args.exe.read_bytes()).hexdigest()
        report['dll_sha256'] = {p.name: sha256(p.read_bytes()).hexdigest() for p in args.exe.parent.glob('brisa-*.dll')}
        meter = args.out / 'internal.csv'
        meter.unlink(missing_ok=True)
        with ThreadingHTTPServer(('127.0.0.1', 0), Fixture) as server:
            server.requests = report['requests']
            server.scripted = args.scripted
            base = f'http://127.0.0.1:{server.server_port}'
            worker = Thread(target=server.serve_forever, args=(.05,), daemon=True)
            worker.start()
            try:
                with (args.out / 'external.csv').open('w', newline='', encoding='ascii') as output:
                    writer = csv.writer(output)
                    writer.writerow(bench.EXTERNAL)
                    flow.run(args, base, report, writer, scenario=exercise)
            finally:
                server.shutdown()
                worker.join()
        report['internal_samples'] = len(records(meter))
        verify_requests(report['requests'])
    except Exception as exc:
        report['errors'].append(f'{type(exc).__name__}: {exc}')
    report['ok'] = not report['errors']
    summary = json.dumps(report, indent=2)
    (args.out / 'summary.json').write_text(summary + '\n', encoding='utf-8')
    print(summary)
    return int(not report['ok'])


if __name__ == '__main__':
    raise SystemExit(main())
