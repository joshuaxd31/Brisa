"""Local Windows integration test: python -B tests/flow.py --exe dist/brisa.exe --out results/flow"""
import argparse
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
from contextlib import contextmanager
import csv
import ctypes
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from io import BytesIO
import json
import os
from hashlib import sha256
from pathlib import Path
from statistics import median
import subprocess
import threading
import time
from urllib.parse import urlsplit
import uuid

from PIL import Image, ImageChops
import win32api
import win32con as c
import win32event
import win32gui as gui
import win32job as job
import win32process as proc
import win32service as service

import bench


BACK, FORWARD, RELOAD, HOME, GO = 101, 102, 103, 104, 105
ONE, TWO = 'Café & océano', 'Río de montaña'
ORANGE = (243, 111, 25)


@contextmanager
def site(hits):
    png = BytesIO()
    Image.new('RGB', (200, 100), ORANGE).save(png, 'PNG')
    paragraphs = [f'<p>{i}. El agua recorre el valle, entre árboles y pequeñas islas. '
                  f'El camino de regreso mide {i + 12} kilómetros.</p>' for i in range(360)]

    def page(title, body):
        return (f'<!doctype html><html><head><meta charset="utf-8"><title>{title}</title>'
                f'</head><body>{body}</body></html>').encode('utf-8')

    html = 'text/html; charset=utf-8'
    routes = {
        '/start': (302, html, b''),
        '/uno': (200, html, page('Café &amp; océano',
            '<p><a href="/dos">Visitar el río de montaña</a></p>'
            '<p><img src="/foto.png" width="200" height="100" alt="Naranja"></p>' + ''.join(paragraphs))),
        '/dos': (200, html, page(TWO,
            '<p><a href="#destino">Saltar al destino</a></p>' + ''.join(paragraphs[:65])
            + '<h2 id="destino">Llegamos al destino</h2><p>Fin del camino.</p>')),
        '/foto.png': (200, 'image/png', png.getvalue()),
    }

    class Handler(BaseHTTPRequestHandler):
        def do_GET(self):
            path = urlsplit(self.path).path
            with lock:
                hits[path] += 1
                visit = hits[path]
            status, mime, body = routes.get('/dos' if path == '/retry' else path, (404, html, b'<p>Not found</p>'))
            if path == '/retry' and visit == 2:
                status, body = 503, b'<p>Try again</p>'
            self.send_response(status)
            if status == 302:
                self.send_header('Location', '/uno')
            self.send_header('Content-Type', mime)
            self.send_header('Content-Length', str(len(body)))
            self.send_header('Cache-Control', 'no-store')
            self.end_headers()
            if body:
                self.wfile.write(body)

        def log_message(self, *args):
            pass

    lock = threading.Lock()
    with ThreadingHTTPServer(('127.0.0.1', 0), Handler) as server:
        worker = threading.Thread(target=server.serve_forever, args=(.05,), daemon=True)
        worker.start()
        try:
            yield f'http://127.0.0.1:{server.server_port}'
        finally:
            server.shutdown()
            worker.join()


def wait(check, label, timeout=6):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        result = check()
        if result:
            return result
        time.sleep(.035)
    raise TimeoutError(label)


def first_blue(image, top):
    # Ignore the toolbar and live memory graph. Both fixtures put their link first.
    area = image.crop((4, top, image.width - 20, image.height * 3 // 4))
    # Match solid link ink. ClearType also produces blue edge pixels on dark text.
    red, green, blue = area.split()
    mask = ImageChops.darker(red.point(lambda v: 255 if v < 20 else 0),
                             green.point(lambda v: 255 if 80 <= v <= 94 else 0))
    mask = ImageChops.darker(mask, blue.point(lambda v: 255 if 168 <= v <= 183 else 0))
    # Choose an actual ink pixel of the first text line, avoiding spaces between words.
    bounds = mask.getbbox()
    if bounds:
        left, y, right, bottom = bounds
        line = mask.crop((left, y, right, min(y + 24, bottom)))
        ink = [(x, row) for row in range(line.height) for x in range(line.width) if line.getpixel((x, row))]
        x, row = ink[len(ink) // 2]
        return 4 + left + x, top + y + row


def toolbar_edit(hwnd):
    matches = []

    def collect(child, _):
        if gui.IsWindowVisible(child) and gui.GetClassName(child).upper() == 'EDIT':
            matches.append(child)

    gui.EnumChildWindows(hwnd, collect, None)
    return matches[0] if matches else None


def flow(hwnd, handle, args, base, report):
    hits = report['hits']
    edit = wait(lambda: toolbar_edit(hwnd), 'visible address EDIT')
    top = gui.ScreenToClient(hwnd, gui.GetWindowRect(edit)[2:])[1] + 4
    meter = args.out / 'internal.csv'

    def command(code):
        gui.PostMessage(hwnd, c.WM_COMMAND, code, 0)

    def navigate(path, go=False):
        gui.SendMessage(edit, c.WM_SETTEXT, 0, base + path)
        if go:
            command(GO)
        else:
            gui.PostMessage(edit, c.WM_KEYDOWN, c.VK_RETURN, 1)

    def ready(title):
        wait(lambda: gui.GetWindowText(hwnd) == title + ' - Brisa' and bench.latest_phase(meter) == 3,
             f'phase 3 with title {title!r}')

    def shot(label):
        image, _ = bench.capture(hwnd)
        image.save(args.out / (label + '.png'))
        return image

    def orange():
        image, _ = bench.capture(hwnd)
        colors = image.getcolors(65536) or []
        return any(color == ORANGE and count >= 1000 for count, color in colors)

    def click_link(image):
        point = first_blue(image, top)
        if not point:
            raise AssertionError('no blue link in document')
        x, y = point
        pos = (y << 16) | x
        gui.PostMessage(hwnd, c.WM_LBUTTONDOWN, c.MK_LBUTTON, pos)
        gui.PostMessage(hwnd, c.WM_LBUTTONUP, 0, pos)

    def home():
        command(HOME)
        wait(lambda: bench.latest_phase(meter) == 0, 'Home did not release the page')

    navigate('/start')
    ready(ONE)
    wait(lambda: hits['/start'] and hits['/uno'] and hits['/foto.png'], 'redirect, document and PNG requests')
    wait(orange, 'decoded PNG at top of page')
    shot('top')
    gui.PostMessage(hwnd, c.WM_KEYDOWN, c.VK_NEXT, 1)
    wait(lambda: not orange(), 'Page Down did not scroll past PNG')
    shot('scrolled')
    gui.PostMessage(hwnd, c.WM_KEYDOWN, c.VK_HOME, 1)
    wait(orange, 'Home key did not restore PNG')
    click_link(shot('restored'))
    ready(TWO)
    wait(lambda: hits['/dos'], 'linked page request')
    command(BACK)
    ready(ONE)
    command(FORWARD)
    ready(TWO)
    before = hits['/dos']
    command(RELOAD)
    wait(lambda: hits['/dos'] > before, 'reload did not issue a new GET')
    time.sleep(.12)  # The CSV may still show the previous load of the same title.
    ready(TWO)
    click_link(shot('second'))
    wait(lambda: not first_blue(bench.capture(hwnd)[0], top), 'anchor did not scroll past the link')
    ready(TWO)
    shot('anchor')
    gui.PostMessage(hwnd, c.WM_KEYDOWN, c.VK_HOME, 1)
    wait(lambda: first_blue(bench.capture(hwnd)[0], top), 'Home did not restore the anchor link')
    home()
    navigate('/missing', go=True)
    wait(lambda: hits['/missing'] and bench.latest_phase(meter) == 4 and
         gui.SendMessage(hwnd, c.WM_APP+43, 0, 0) == 404, 'HTTP 404 error state')
    shot('error')
    navigate('/dos', go=True)
    ready(TWO)
    shot('recovered')
    home()

    # Back refetches /retry. Its second response fails; F5 must restore the
    # old document's scroll position, even though the error view was at zero.
    navigate('/retry')
    ready(TWO)
    def scroll_y():
        return ctypes.windll.user32.GetScrollPos(ctypes.c_void_p(hwnd), c.SB_VERT)
    gui.PostMessage(hwnd, c.WM_KEYDOWN, c.VK_NEXT, 1)
    saved = wait(scroll_y, 'initial scroll before failed Back')
    home()
    command(BACK)
    wait(lambda: hits['/retry'] == 2 and bench.latest_phase(meter) == 4 and
         gui.SendMessage(hwnd, c.WM_APP+43, 0, 0) == 503, 'expected 503 on Back')
    gui.PostMessage(hwnd, c.WM_KEYDOWN, c.VK_F5, 1)
    ready(TWO)
    report['retry_position'] = dict(saved=saved, restored=scroll_y())
    if hits['/retry'] != 3 or scroll_y() != saved:
        raise AssertionError('lost scroll position on F5 after failed Back')
    home()

    returns = report['returns']
    for cycle in range(1, args.cycles + 1):
        before = hits['/uno']
        navigate(f'/uno?cycle={cycle}', go=cycle % 2 == 0)
        ready(ONE)
        wait(lambda: hits['/uno'] > before and orange(), f'cycle {cycle}: image page')
        home()
        time.sleep(.15)  # Let pending work drain before comparing the same idle state.
        with meter.open(encoding='utf-8-sig', newline='') as f:
            samples = [row for row in csv.DictReader(f) if row.get('images')]
        if not samples or (samples[-1]['phase'], samples[-1]['images']) != ('0', '0'):
            raise AssertionError(f'cycle {cycle}: expected Home with zero cached images')
        mem = proc.GetProcessMemoryInfo(handle)
        returns.append(dict(cycle=cycle, ws_bytes=mem['WorkingSetSize'], commit_bytes=mem['PagefileUsage']))

    # Allow the first two cycles to warm allocator pools. Medians reject isolated spikes.
    for key, limit in [('ws_bytes', 3 << 20), ('commit_bytes', 2 << 20)]:
        delta = median(r[key] for r in returns[-3:]) - median(r[key] for r in returns[2:5])
        report['growth_' + key] = delta
        if delta > limit:
            report['errors'].append(f'Home {key} grew by {delta} bytes (limit {limit})')


def exercise(desktop, name, pid, handle, args, base, report, scenario):
    original = service.GetThreadDesktop(win32api.GetCurrentThreadId())
    desktop.SetThreadDesktop()
    hwnd = None
    try:
        def find():
            candidate = gui.FindWindow('BrisaMain', None)
            if candidate and gui.IsWindowVisible(candidate):
                tid, owner = proc.GetWindowThreadProcessId(candidate)
                actual = service.GetUserObjectInformation(service.GetThreadDesktop(tid), c.UOI_NAME)
                if owner != pid or actual != name:
                    raise RuntimeError('Brisa PID or desktop mismatch')
                return candidate

        hwnd = wait(find, 'BrisaMain window')
        scenario(hwnd, handle, args, base, report)
    except Exception:
        if hwnd and gui.IsWindow(hwnd):
            report['last_title'] = gui.GetWindowText(hwnd)
        report['last_phase'] = bench.latest_phase(args.out / 'internal.csv')
        raise
    finally:
        try:
            if hwnd and gui.IsWindow(hwnd) and proc.GetWindowThreadProcessId(hwnd)[1] == pid:
                gui.PostMessage(hwnd, c.WM_CLOSE, 0, 0)
        finally:
            original.SetThreadDesktop()


def run(args, base, report, writer, scenario=flow):
    startup = proc.STARTUPINFO()
    startup.lpDesktop = 'BrisaFlow' + uuid.uuid4().hex
    desktop = service.CreateDesktop(startup.lpDesktop, 0, c.GENERIC_ALL, None)
    group = job.CreateJobObject(None, '')
    handle = thread = None
    rows = []
    errors = report['errors']
    try:
        limits = job.QueryInformationJobObject(group, job.JobObjectExtendedLimitInformation)
        limits['BasicLimitInformation']['LimitFlags'] = job.JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
        job.SetInformationJobObject(group, job.JobObjectExtendedLimitInformation, limits)
        cmd = subprocess.list2cmdline([args.exe, '--csv', args.out / 'internal.csv'])
        start = time.perf_counter()
        handle, thread, pid, _ = proc.CreateProcess(str(args.exe), cmd, None, None, False,
                                                    c.CREATE_SUSPENDED, None, None, startup)
        job.AssignProcessToJobObject(group, handle)
        bench.sample(handle, start, writer, rows)
        proc.ResumeThread(thread)
        with ThreadPoolExecutor(max_workers=1) as pool:
            result = pool.submit(exercise, desktop, startup.lpDesktop, pid, handle, args, base, report, scenario)
            try:
                while not result.done():
                    if win32event.WaitForSingleObject(handle, int(1000 * bench.INTERVAL)) == win32event.WAIT_OBJECT_0:
                        break
                    if time.perf_counter() - start > 60 + 4 * args.cycles:
                        raise TimeoutError('flow exceeded overall deadline')
                    bench.sample(handle, start, writer, rows)
                result.result(timeout=2)
            finally:
                if win32event.WaitForSingleObject(handle, 2500) != win32event.WAIT_OBJECT_0:
                    errors.append('Brisa did not exit on WM_CLOSE')
                    job.TerminateJobObject(group, 1)
        report['exit_code'] = proc.GetExitCodeProcess(handle)
        if report['exit_code']:
            errors.append(f"exit code {report['exit_code']}")
    finally:
        if handle:
            if win32event.WaitForSingleObject(handle, 0) != win32event.WAIT_OBJECT_0:
                proc.TerminateProcess(handle, 1)
                win32event.WaitForSingleObject(handle, 2000)
            handle.Close()
        if thread:
            thread.Close()
        try:
            stats = job.QueryInformationJobObject(group, job.JobObjectBasicAccountingInformation)
            report['children'] = max(0, stats['TotalProcesses'] - 1)
            report['remaining_processes'] = stats['ActiveProcesses']
            report['samples'] = len(rows)
            if rows:
                limits = job.QueryInformationJobObject(group, job.JobObjectExtendedLimitInformation)
                cpu = (stats['TotalUserTime'] + stats['TotalKernelTime']) / 10000
                elapsed = round((time.perf_counter() - start)*1000, 3)
                logical = win32api.GetSystemInfo()[5]
                report['lifetime'] = dict(elapsed_ms=elapsed, job_cpu_ms=cpu, logical_cpus=logical,
                    normalized_cpu_pct=round(100*cpu / (logical*elapsed), 5),
                    sampled_host_peak_ws_bytes=max(r[2] for r in rows),
                    sampled_host_peak_commit_bytes=max(r[4] for r in rows),
                    job_peak_commit_bytes=limits['PeakJobMemoryUsed'])
            if report['children'] or report['remaining_processes']:
                errors.append('unexpected child or surviving process')
        finally:
            group.Close()
            desktop.CloseDesktop()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--exe', type=Path, default=Path('dist/brisa.exe'))
    parser.add_argument('--out', type=Path, default=Path('results/flow'))
    parser.add_argument('--cycles', type=int, default=12)
    args = parser.parse_args()
    if args.cycles < 10:
        parser.error('--cycles must be at least 10')
    args.exe = args.exe.resolve()
    args.out = args.out.resolve()
    args.out.mkdir(parents=True, exist_ok=True)
    ctypes.windll.user32.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))
    os.environ['BRISA_PRIVATE'] = '1'
    report = dict(hits=Counter(), returns=[], errors=[], loopback=True, exe_sha256=sha256(args.exe.read_bytes()).hexdigest())
    try:
        (args.out / 'internal.csv').unlink(missing_ok=True)
        with site(report['hits']) as base, (args.out / 'external.csv').open('w', newline='', encoding='ascii') as f:
            writer = csv.writer(f)
            writer.writerow(bench.EXTERNAL)
            run(args, base, report, writer)
    except Exception as exc:
        report['errors'].append(f'{type(exc).__name__}: {exc}')
    report['ok'] = not report['errors']
    summary = json.dumps(report, indent=2)
    (args.out / 'summary.json').write_text(summary + '\n', encoding='utf-8')
    print(summary)
    return 0 if report['ok'] else 1


if __name__ == '__main__':
    raise SystemExit(main())
