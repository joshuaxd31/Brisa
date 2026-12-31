"""python -B tests/cross_site.py --exe dist/brisa.exe --out results/v2/sitios"""
import argparse
import csv
import ctypes as ct
import hashlib
import json
from pathlib import Path
import re
from urllib.parse import urlsplit

from PIL import Image, ImageChops
import win32con as c
import win32gui as gui
import win32process as proc

import bench
import controls
import flow
import reading


PYTHON = 'https://www.python.org/'
DOCS = 'https://docs.python.org/3/'
RFC = 'https://www.rfc-editor.org/rfc/rfc9110.html'
PAGES = {
    PYTHON: (r'Welcome to Python\.org', 'docs.python.org'),
    DOCS: (r'Python 3\.[\d.]+ documentation', 'Library reference'),
    RFC: (r'RFC 9110: HTTP Semantics', 'Internet Engineering Task Force'),
}


def browse(hwnd, handle, args, url, report):
    # Adapt live.browse's keyboard, capture and fresh-meter checks for sites
    # without images. Its original destination check requires Wikipedia.
    edit = flow.wait(lambda: flow.toolbar_edit(hwnd), 'address control')
    log = args.out / 'internal.csv'
    report['pid'] = proc.GetWindowThreadProcessId(hwnd)[1]

    def send(target, message, w, l=1):
        gui.SendMessageTimeout(target, message, w, l, c.SMTO_ABORTIFHUNG, 2500)

    def type_url(address, home=False):
        if not home:
            send(edit, c.EM_SETSEL, 0, -1)
        for i, char in enumerate(address):
            send(hwnd if home and i == 0 else edit, c.WM_CHAR, ord(char))
        controls.check(controls.text(edit) == address, 'typing changed address')
        send(edit, c.WM_KEYDOWN, c.VK_RETURN)

    def find_text(query):
        # Locate the rendered match via Brisa's Find highlight. This also
        # identifies the intended link if other links precede it or wrap.
        send(hwnd, c.WM_KEYDOWN, c.VK_F3)
        controls.check(controls.text(gui.GetDlgItem(hwnd, flow.GO)) == 'Search', 'Find mode')
        for char in query:
            send(edit, c.WM_CHAR, ord(char))
        send(edit, c.WM_KEYDOWN, c.VK_RETURN)
        image, _ = bench.capture(hwnd)
        yellow = Image.new('RGB', image.size, (255, 227, 124))
        diff = ImageChops.difference(image, yellow).convert('L')
        bounds = diff.point(lambda v: 255 if v == 0 else 0).getbbox()
        if not bounds:
            image.save(args.out / 'find-error.png')
            report['find_error'] = dict(query=query, input=controls.text(edit),
                                        title=gui.GetWindowText(hwnd), scroll=reading.scroll_pos(hwnd, c.SB_VERT))
        controls.check(bounds, f'no rendered match for {query!r}')
        # An empty query resets F3 for the next document. Keep the scroll position.
        send(edit, c.EM_SETSEL, 0, -1)
        send(edit, c.WM_CHAR, c.VK_BACK)
        send(edit, c.WM_KEYDOWN, c.VK_RETURN)
        send(edit, c.WM_KEYDOWN, c.VK_ESCAPE)
        return bounds

    def visit(label, expected, restore=None):
        pattern, query = PAGES[expected]
        first = None

        def loaded():
            nonlocal first
            row = reading.latest(log)
            title = gui.GetWindowText(hwnd)
            if title == 'Error - Brisa':
                bench.capture(hwnd)[0].save(args.out / 'load-error.png')
                raise RuntimeError('error loading ' + controls.text(edit))
            if (not row or row['phase'] != 3 or not re.fullmatch(pattern + ' - Brisa', title)
                    or controls.text(edit) != expected):
                first = None
                return False
            if first is None:
                first = row['ms']
            return row['ms'] >= first + 250

        flow.wait(loaded, f'{label}: expected {expected} and {pattern}', 15)
        if restore is not None:
            controls.check(reading.scroll_pos(hwnd, c.SB_VERT) == restore, label + ': scroll lost')
        bounds = find_text(query)
        controls.check(controls.text(edit) == expected, 'address after Find')
        image, method = bench.capture(hwnd)
        image.save(args.out / (label + '.png'))
        row = reading.latest(log)
        controls.check(row and row['phase'] == 3, label + ': page no longer ready')
        report['visits'].append(dict(label=label, method=method, title=gui.GetWindowText(hwnd),
            url=controls.text(edit), scroll=reading.scroll_pos(hwnd, c.SB_VERT),
            text=query, match=bounds, **row))
        return image, bounds

    def history(button):
        control = gui.GetDlgItem(hwnd, button)
        controls.check(gui.IsWindowEnabled(control), 'disabled history button')
        send(control, c.BM_CLICK, 0, 0)

    flow.wait(lambda: gui.GetWindowText(hwnd) == 'Home - Brisa', 'Home')
    type_url(url, home=True)
    image, (left, top, right, bottom) = visit('teclado', url)
    point = flow.first_blue(image, top)
    controls.check(point and left <= point[0] < right and top <= point[1] < bottom,
                   'no visible blue link at the matched text')
    report['click'] = point
    position = point[0] | (point[1] << 16)
    send(hwnd, c.WM_MOUSEMOVE, 0, position)
    send(hwnd, c.WM_LBUTTONDOWN, c.MK_LBUTTON, position)
    send(hwnd, c.WM_LBUTTONUP, 0, position)
    visit('enlace', DOCS)
    visits = report['visits']
    controls.check(urlsplit(visits[1]['url']).netloc != urlsplit(url).netloc, 'same origin')
    history(flow.BACK)
    visit('atras', url, visits[0]['scroll'])
    history(flow.FORWARD)
    visit('adelante', DOCS, visits[1]['scroll'])
    type_url(RFC)
    visit('barra', RFC)
    report['host_peak_ws_bytes'] = proc.GetProcessMemoryInfo(handle)['PeakWorkingSetSize']


def memory(folder, report):
    # Both clocks start at launch, with a small offset for process creation.
    for name in ('internal', 'external'):
        with (folder / (name + '.csv')).open(newline='', encoding='ascii') as f:
            rows = list(csv.DictReader(f))
        times = [float(row['ms']) for row in rows]
        gaps = [b - a for a, b in zip(times, times[1:])]
        controls.check(gaps and 0 < min(gaps) and max(gaps) <= 500, name + ': sampling gap')
        controls.check(times[0] < 500 and times[-1] >= report['visits'][-1]['ms'] - 100,
                       name + ': incomplete session')
        controls.check(all(int(r['ws_bytes']) > 0 and int(r['commit_bytes']) > 0 for r in rows),
                       name + ': invalid memory counters')
        report[name] = dict(samples=len(rows), through_ms=times[-1], max_gap_ms=round(max(gaps), 3),
            peak_ws_bytes=max(int(r['peak_ws_bytes']) for r in rows),
            peak_commit_bytes=max(int(r['peak_commit_bytes']) for r in rows))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--exe', type=Path, default=Path('dist/brisa.exe'))
    parser.add_argument('--out', type=Path, required=True)
    args = parser.parse_args()
    args.exe, args.out = args.exe.resolve(), args.out.resolve()
    args.cycles = 5
    args.out.mkdir(parents=True, exist_ok=False)
    ct.windll.user32.SetProcessDpiAwarenessContext(ct.c_void_p(-4))
    report = dict(url=PYTHON, visits=[], errors=[],
                  exe_sha256=hashlib.sha256(args.exe.read_bytes()).hexdigest())
    try:
        with (args.out / 'external.csv').open('w', newline='', encoding='ascii') as f:
            writer = csv.writer(f)
            writer.writerow(bench.EXTERNAL)
            flow.run(args, PYTHON, report, writer, scenario=browse)
        memory(args.out, report)
    except Exception as exc:
        report['errors'].append(f'{type(exc).__name__}: {exc}')
    report['ok'] = not report['errors'] and len(report['visits']) == 5
    data = json.dumps(report, indent=2)
    (args.out / 'summary.json').write_text(data + '\n', encoding='utf-8')
    print(data)
    return 0 if report['ok'] else 1


if __name__ == '__main__':
    raise SystemExit(main())
