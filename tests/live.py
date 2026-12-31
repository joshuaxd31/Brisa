"""Visit live Wikipedia through the UI, follow a visible link and verify history."""
import argparse
import csv
import ctypes as ct
import hashlib
import json
from pathlib import Path
from urllib.parse import urlsplit

import win32con as c
import win32gui as gui
import win32process as proc

import bench
import controls
import flow
import reading


def browse(hwnd, handle, args, url, report):
    edit = flow.wait(lambda: flow.toolbar_edit(hwnd), 'address control')
    log = args.out / 'internal.csv'
    dpi = ct.windll.user32.GetDpiForWindow(hwnd)

    def send(target, message, w, l=1):
        gui.SendMessageTimeout(target, message, w, l, c.SMTO_ABORTIFHUNG, 2500)

    def capture(label):
        image, method = bench.capture(hwnd)
        image.save(args.out / (label + '.png'))
        row = reading.latest(log)
        report['visits'].append(dict(label=label, method=method, title=gui.GetWindowText(hwnd),
            url=controls.text(edit), scroll=reading.scroll_pos(hwnd, c.SB_VERT), **row))
        return image

    def ready(expected=None, images=False):
        first = None

        def loaded():
            nonlocal first
            row = reading.latest(log)
            title = gui.GetWindowText(hwnd)
            if title.startswith('Error - Brisa'):
                capture('error')
                raise RuntimeError('error loading ' + controls.text(edit))
            if not row or row['phase'] != 3 or title.startswith('Loading...'):
                return False
            address = controls.text(edit)
            if expected and address != expected:
                return False
            if not expected and (urlsplit(address).path == urlsplit(url).path or
                                 not address.startswith(reading.WIKI)):
                return False
            if first is None:
                first = row['ms']
            return row['ms'] >= first + 250 and (not images or row['images'] >= 1)

        flow.wait(loaded, 'new live article and fresh meter readings', 18)

    flow.wait(lambda: gui.GetWindowText(hwnd) == 'Home - Brisa', 'Home')
    for i, char in enumerate(url):
        send(edit if i else hwnd, c.WM_CHAR, ord(char))
    controls.check(controls.text(edit) == url, 'typing changed address')
    send(edit, c.WM_KEYDOWN, c.VK_RETURN)
    ready(url, True)
    top = capture('teclado')
    before = reading.scroll_pos(hwnd, c.SB_VERT)
    send(hwnd, c.WM_KEYDOWN, c.VK_NEXT)
    flow.wait(lambda: reading.scroll_pos(hwnd, c.SB_VERT) > before, 'Page Down')
    capture('lectura')
    send(hwnd, c.WM_KEYDOWN, c.VK_PRIOR)
    flow.wait(lambda: reading.scroll_pos(hwnd, c.SB_VERT) == before, 'Page Up')
    point = flow.first_blue(top, round(42 * dpi / 96))
    controls.check(point, 'no visible link in the article')
    report['click'] = point
    position = point[0] | (point[1] << 16)
    send(hwnd, c.WM_LBUTTONDOWN, c.MK_LBUTTON, position)
    send(hwnd, c.WM_LBUTTONUP, 0, position)
    ready()
    capture('enlace')
    destination = controls.text(edit)
    send(hwnd, c.WM_COMMAND, flow.BACK, 0)
    ready(url, True)
    controls.check(reading.scroll_pos(hwnd, c.SB_VERT) == before, 'Back lost position')
    capture('atras')
    send(hwnd, c.WM_COMMAND, flow.FORWARD, 0)
    ready(destination)
    capture('adelante')
    report['host_peak_ws_bytes'] = proc.GetProcessMemoryInfo(handle)['PeakWorkingSetSize']


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--exe', type=Path, default=Path('dist/brisa.exe'))
    parser.add_argument('--out', type=Path, required=True)
    args = parser.parse_args()
    args.exe, args.out = args.exe.resolve(), args.out.resolve()
    args.cycles = 5
    args.out.mkdir(parents=True, exist_ok=False)
    ct.windll.user32.SetProcessDpiAwarenessContext(ct.c_void_p(-4))
    report = dict(url=reading.WIKI + 'Tierra', visits=[], errors=[],
                  exe_sha256=hashlib.sha256(args.exe.read_bytes()).hexdigest())
    try:
        with (args.out / 'external.csv').open('w', newline='', encoding='ascii') as f:
            writer = csv.writer(f)
            writer.writerow(bench.EXTERNAL)
            flow.run(args, report['url'], report, writer, scenario=browse)
    except Exception as exc:
        report['errors'].append(f'{type(exc).__name__}: {exc}')
    report['ok'] = not report['errors'] and len(report['visits']) == 5
    data = json.dumps(report, indent=2)
    (args.out / 'summary.json').write_text(data + '\n', encoding='utf-8')
    print(data)
    return 0 if report['ok'] else 1


if __name__ == '__main__':
    raise SystemExit(main())
