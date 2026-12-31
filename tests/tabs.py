"""python -B tests/tabs.py --exe dist/brisa.exe --out results/tabs --tabs 24"""
import argparse
from collections import Counter
from contextlib import contextmanager
import csv
import ctypes as ct
from hashlib import sha256
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from io import BytesIO
import json
from pathlib import Path
import shutil
from statistics import median
import subprocess
from tempfile import TemporaryDirectory
import threading
from types import SimpleNamespace
from unittest.mock import patch

from PIL import Image, ImageStat
import win32con as c
import win32gui as gui
import win32process as proc

import bench
from controls import check, records, text, user
import flow
from reading import latest


NEW, CLOSE, REOPEN, NEXT, PREVIOUS, DARK, METER = range(108, 115)
MEMORY = ('ws_bytes', 'private_ws_bytes', 'commit_bytes')
MIB = 1 << 20


@contextmanager
def site(hits):
    # Identical workloads, distinct URLs and titles. Keeping even the decoded
    # 520 x 320 images of all the inactive tabs would cost ~0.63 MiB per tab.
    png = BytesIO()
    Image.new('RGB', (520, 320), flow.ORANGE).save(png, 'PNG')
    body = ('<body><img src="/photo.png" width="520" height="320" alt="Orange">' +
            ''.join(f'<p>{i}. A long walk along the river, through the trees and over the bridge.</p>'
                    for i in range(500)) + '</body></html>').encode()

    class Handler(BaseHTTPRequestHandler):
        def do_GET(self):
            if self.path == '/photo.png':
                mime, data = 'image/png', png.getvalue()
            elif self.path.startswith('/tab/') and self.path[5:].isalnum():
                mime = 'text/html; charset=utf-8'
                data = f'<!doctype html><html><head><title>Tab {self.path[5:]}</title></head>'.encode() + body
            else:
                self.send_error(404)
                return
            hits[self.path] += 1
            self.send_response(200)
            self.send_header('Content-Type', mime)
            self.send_header('Content-Length', str(len(data)))
            self.send_header('Cache-Control', 'no-store')
            self.end_headers()
            self.wfile.write(data)

        def log_message(self, *args):
            pass

    with ThreadingHTTPServer(('127.0.0.1', 0), Handler) as server:
        worker = threading.Thread(target=server.serve_forever, args=(.05,), daemon=True)
        worker.start()
        try:
            yield f'http://127.0.0.1:{server.server_port}'
        finally:
            server.shutdown()
            worker.join()


def tabs(hwnd, handle, args, base, report):
    edit = flow.wait(lambda: flow.toolbar_edit(hwnd), 'visible address EDIT')
    check(edit == gui.GetDlgItem(hwnd, 106), 'unexpected address control')
    meter = args.out / 'internal.csv'
    hits, memory = report['hits'], report['memory']
    dpi = user.GetDpiForWindow(ct.c_void_p(hwnd))
    report.update(pid=proc.GetProcessId(handle), dpi=dpi)

    def px(dip):
        return (dip * dpi + 48) // 96

    def command(code):
        gui.SendMessageTimeout(hwnd, c.WM_COMMAND, code, 0, c.SMTO_ABORTIFHUNG, 2500)

    def scroll():
        return user.GetScrollPos(hwnd, c.SB_VERT)

    def down(pages):
        for _ in range(pages):
            before = scroll()
            gui.SendMessageTimeout(hwnd, c.WM_KEYDOWN, c.VK_NEXT, 1, c.SMTO_ABORTIFHUNG, 2500)
            check(scroll() > before, 'Page Down did not advance')
        return scroll()

    def fresh(phase, images):
        # The previous document may have been ready too. Require a newer sample
        # after observing the new title and address, even on fast loopback GETs.
        stamp = flow.wait(lambda: latest(meter), 'first meter sample')['ms']

        def ready():
            row = latest(meter)
            return (row and row['ms'] > stamp and row['phase'] == phase and
                    (images is None or row['images'] == images) and row)

        return flow.wait(ready, f"{report['step']}: expected fresh phase={phase}, images={images}")

    def home():
        flow.wait(lambda: gui.GetWindowText(hwnd) == 'Home - Brisa' and not text(edit), report['step'])
        fresh(0, 0)
        check(scroll() == 0, 'Home retained scroll position')

    def new(number):
        report['step'] = f'new tab {number}: empty Home'
        command(NEW)
        home()

    def page(name, code=flow.GO, y=0):
        path = f'/tab/{name}'
        url = base + path
        before = hits[path]
        report['step'] = f'command {code}: GET {path}'
        if code == flow.GO:
            gui.SendMessageTimeout(edit, c.WM_SETTEXT, 0, url, c.SMTO_ABORTIFHUNG, 2500)
        command(code)
        flow.wait(lambda: hits[path] > before and gui.GetWindowText(hwnd) == f'Tab {name} - Brisa'
                  and text(edit) == url, report['step'] + ' with matching title and address')
        fresh(3, None if y else 1)
        check(scroll() == y, f"{report['step']}: restored y={scroll()}, expected {y}")

    def viewport(label, count, visible=True):
        # SIF_PAGE changes after the deferred reflow on a tall document.
        height = gui.GetClientRect(hwnd)[3]
        expected = height - px(40) - (px(30) if count > 1 else 0) - (px(44) if visible else 0)

        def matches():
            actual = gui.GetScrollInfo(hwnd, c.SB_VERT, c.SIF_PAGE)[3]
            report['viewport_px'][label] = actual
            return abs(actual - expected) <= 1

        flow.wait(matches, f'{label}: expected viewport {expected}px')

    def shot(label):
        image, _ = bench.capture(hwnd)
        image.save(args.out / (label + '.png'), compress_level=2)
        chrome = image.crop((0, 0, image.width, px(40) + px(30)))
        return ImageStat.Stat(chrome.convert('L')).mean[0]

    def measure(label, count):
        viewport(label, count)
        start = fresh(3, 1)['ms']

        def settled():
            rows = records(meter)[-5:]
            if len(rows) == 5 and rows[0]['ms'] > start and all(
                    row['phase'] == 3 and row['images'] == 1 for row in rows):
                return rows

        rows = flow.wait(settled, label + ': five consecutive ready samples')
        memory[label] = dict(tabs=count, ms=rows[-1]['ms'], **{
            key: median(row[key] for row in rows) for key in MEMORY})

    report['step'] = 'startup Home'
    home()
    page(1)
    viewport('initial', 1)
    first = down(1)
    page('ahead')
    page(1, flow.BACK, first)  # Leave a forward entry in tab 1.
    new(2)
    page('behind')
    page(2)
    report['step'] = 'toolbar, dark mode and meter'
    viewport('two', 2)
    light = shot('two')
    command(DARK)
    dark = shot('dark')
    report['toolbar_luma'] = dict(light=round(light, 2), dark=round(dark, 2))
    check(dark < light, 'dark mode did not darken the toolbar and tabs')
    command(METER)
    viewport('hidden_meter', 2, False)
    command(METER)
    viewport('restored_meter', 2)
    command(DARK)
    second = down(2)
    check(second != first, 'need distinct scroll positions for the two tabs')
    page(1, PREVIOUS, first)
    page('ahead', flow.FORWARD)
    page(1, flow.BACK, first)
    page(2, NEXT, second)
    page('behind', flow.BACK)
    page(2, flow.FORWARD, second)
    page(1, CLOSE, first)
    page(2, REOPEN, second)
    page(1, CLOSE, first)
    report['restored_scroll_px'] = [first, second]

    # Warm baseline, full set and post-close all show the very same document.
    gui.SendMessageTimeout(hwnd, c.WM_KEYDOWN, c.VK_HOME, 1, c.SMTO_ABORTIFHUNG, 2500)
    page(1, flow.RELOAD)
    measure('one', 1)
    for number in range(2, args.tabs + 1):
        new(number)
        page(number)
        if number in (2, 10):
            measure(f'open_{number}', number)
    page(1, NEXT)
    measure('many', args.tabs)
    shot('many')
    page(args.tabs, PREVIOUS)
    for number in range(args.tabs - 1, 0, -1):
        page(number, CLOSE)
    measure('after_close', 1)
    shot('single')

    report['step'] = 'close last tab'
    gui.PostMessage(hwnd, c.WM_COMMAND, CLOSE, 0)
    flow.wait(lambda: not gui.IsWindow(hwnd) or gui.GetWindowText(hwnd) == 'Home - Brisa', report['step'])
    if gui.IsWindow(hwnd):
        home()
        report['last_tab'] = 'home'
    else:
        report['last_tab'] = 'exit'  # flow.run also checks exit status and job cleanup.


def compare(report):
    memory = report['memory']
    for label, row in memory.items():
        row['delta'] = {k: row[k] - memory['one'][k] for k in MEMORY if min(row[k], memory['one'][k]) >= 0}
        # Working set can change with OS trimming. Gate only large sustained
        # private commit growth, allowing allocator pools to stay warm.
        if label in ('many', 'after_close'):
            limit = max(12 * MIB, (row['tabs'] - 1) * MIB // 2)
            row['commit_limit_bytes'] = limit
            if row['delta']['commit_bytes'] > limit:
                report['errors'].append(f'{label}: commit grew by more than {limit / MIB:.1f} MiB')


def run(args, report):
    with TemporaryDirectory(prefix='BrisaTabs-', dir=args.out) as tmp:
        exe = Path(tmp) / 'brisa.exe'
        shutil.copyfile(args.exe, exe)
        for dll in args.exe.parent.glob('brisa-*.dll'):
            shutil.copyfile(dll, exe.with_name(dll.name))
        cfg = argparse.Namespace(exe=exe, out=args.out, cycles=args.tabs, tabs=args.tabs)
        # flow.run owns the private desktop, PID verification, sampling, job and
        # watchdog. Amend only its local command builder to opt out of persistence.
        private = SimpleNamespace(list2cmdline=lambda argv: subprocess.list2cmdline([*argv, '--private']))
        with site(report['hits']) as base, (args.out / 'external.csv').open('w', newline='', encoding='ascii') as f:
            writer = csv.writer(f)
            writer.writerow(bench.EXTERNAL)
            with patch.object(flow, 'subprocess', private):
                flow.run(cfg, base, report, writer, scenario=tabs)
    rows = records(args.out / 'internal.csv')
    check(not any(row['phase'] == 4 for row in rows), 'unexpected error page')
    report['peaks'] = {key: max(row[key] for row in rows) for key in ('peak_ws_bytes', 'peak_commit_bytes')}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--exe', type=Path, default=Path('dist/brisa.exe'))
    parser.add_argument('--out', type=Path, default=Path('results/tabs'))
    parser.add_argument('--tabs', type=int, default=24, help='total simultaneous tabs, minimum 20')
    args = parser.parse_args()
    if args.tabs < 20:
        parser.error('--tabs must be at least 20')
    args.exe, args.out = args.exe.resolve(), args.out.resolve()
    args.out.mkdir(parents=True, exist_ok=True)
    user.SetProcessDpiAwarenessContext(ct.c_void_p(-4))
    report = dict(exe=str(args.exe), exe_sha256=sha256(args.exe.read_bytes()).hexdigest(), loopback=True,
                  tabs=args.tabs, hits=Counter(), viewport_px={}, memory={}, errors=[])
    try:
        for name in ('internal.csv', 'external.csv', 'two.png', 'dark.png', 'many.png', 'single.png'):
            (args.out / name).unlink(missing_ok=True)
        run(args, report)
    except Exception as exc:
        report['errors'].append(f"{report.get('step', 'launch')}: {type(exc).__name__}: {exc}")
    compare(report)
    report['ok'] = not report['errors']
    summary = args.out / 'summary.json'
    summary.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8')
    print('Stage         Tabs     WS MiB   Commit MiB   Change MiB (commit)')
    for label, row in report['memory'].items():
        print(f"{label:13} {row['tabs']:4} {row['ws_bytes']/MIB:10.2f} {row['commit_bytes']/MIB:12.2f}"
              f" {row['delta']['commit_bytes']/MIB:+12.2f}")
    for error in report['errors']:
        print(f'FAIL: {error}')
    print('PASS' if report['ok'] else 'FAIL', summary)
    return int(not report['ok'])


if __name__ == '__main__':
    raise SystemExit(main())
