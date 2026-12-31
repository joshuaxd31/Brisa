"""Open the public Technology board, follow the pinned thread link and go Back."""
import argparse
import csv
import ctypes as ct
from hashlib import sha256
import json
import os
from pathlib import Path
import re
from time import perf_counter

import win32api
import win32con as c
import win32gui as gui
import win32process as proc

import bench
from controls import check, text, user
import flow
import reading
from search_bar import page_color_bounds
from youtube import send


BOARD = 'https://boards.4chan.org/g/'
MESSAGE = 'discussion of technology and related topics'


def photo_rows(image, dpi):
    """Look for a photo-sized block of varied pixels, excluding chrome and meter."""
    half = round(44*dpi/96)
    x = image.width//2
    strip = image.crop((x-half, round(40*dpi/96), x+half, image.height-round(44*dpi/96)))
    best = run = 0
    for y in range(strip.height):
        colors = strip.crop((0, y, strip.width, y+1)).getcolors(32)
        run = run+1 if colors is None else 0
        best = max(best, run)
    return best


def browse(hwnd, handle, args, address, report):
    edit = flow.wait(lambda: flow.toolbar_edit(hwnd), 'address bar')
    meter = args.out / 'internal.csv'
    dpi = user.GetDpiForWindow(ct.c_void_p(hwnd))

    def sample():
        return reading.latest(meter) or {}

    def cpu():
        times = proc.GetProcessTimes(handle)
        return times['UserTime'] + times['KernelTime']

    def shot(name):
        image, method = bench.capture(hwnd)
        image.save(args.out/(name+'.png'), compress_level=2)
        report['visits'].append(dict(label=name, method=method, title=gui.GetWindowText(hwnd),
            url=text(edit), scroll=reading.scroll_pos(hwnd, c.SB_VERT),
            status=gui.SendMessage(hwnd, c.WM_APP+43, 0, 0),
            state=gui.SendMessage(hwnd, c.WM_APP+44, 0, 0), **sample()))
        return image

    def ready(label):
        flow.wait(lambda: sample().get('phase') in (3,4) and gui.GetWindowText(hwnd) != 'Loading... - Brisa',
                  label, 20)
        start = sample()['ms']
        flow.wait(lambda: sample().get('ms', 0) >= start+550, 'settled page')
        shot(label)
        page = report['visits'][-1]
        check(page['status'] == 200 and page['state'] == 0 and page['phase'] == 3,
              f"{label}: {page['title']}, HTTP {page['status']}, state {page['state']}")
        check('4chan' in page['title'].lower(), 'unrecognized page')

    def locate(query, label):
        send(hwnd, c.WM_KEYDOWN, c.VK_F3, 1)
        check(text(gui.GetDlgItem(hwnd, flow.GO)) == 'Search', 'find unavailable')
        gui.SendMessage(edit, c.WM_SETTEXT, 0, query)
        send(edit, c.WM_KEYDOWN, c.VK_RETURN, 1)
        bounds = page_color_bounds(bench.capture(hwnd, client_repaint=True)[0], dpi, (255, 227, 124))
        if not bounds:
            shot(label+'-missing')
            raise AssertionError('missing rendered text: '+query)
        gui.SendMessage(edit, c.WM_SETTEXT, 0, '')
        send(edit, c.WM_KEYDOWN, c.VK_RETURN, 1)
        send(edit, c.WM_KEYDOWN, c.VK_ESCAPE, 1)
        report['matches'][label] = dict(query=query, bounds=bounds)
        return (bounds[0]+bounds[2])//2, (bounds[1]+bounds[3])//2

    flow.wait(lambda: gui.GetWindowText(hwnd) == 'Home - Brisa', 'Home')
    tick, initial_cpu = perf_counter(), cpu()
    gui.SendMessage(edit, c.WM_SETTEXT, 0, address)
    send(edit, c.WM_KEYDOWN, c.VK_RETURN, 1)
    ready('board')
    check(text(edit) == BOARD, 'unexpected board address')
    locate(MESSAGE, 'op')
    x, y = locate('Reply', 'thread-link')
    point = (y << 16) | x
    send(hwnd, c.WM_MOUSEMOVE, 0, point)
    shot('board-post')
    # Reply is an ordinary thread anchor on the board. Never submit a form.
    send(hwnd, c.WM_LBUTTONDOWN, c.MK_LBUTTON, point)
    send(hwnd, c.WM_LBUTTONUP, 0, point)
    flow.wait(lambda: text(edit) != BOARD, 'thread link did not navigate')
    ready('thread')
    check(re.fullmatch(re.escape(BOARD)+r'thread/[0-9]+(?:/[^?#]*)?', text(edit)), 'wrong thread URL')
    locate(MESSAGE, 'thread-op')
    start = sample()['ms']
    flow.wait(lambda: sample().get('ms', 0) >= start+2000, 'thread reading interval')
    first = shot('thread-post')
    send(hwnd, c.WM_VSCROLL, c.SB_PAGEDOWN)
    flow.wait(lambda: reading.scroll_pos(hwnd, c.SB_VERT) > report['visits'][-1]['scroll'], 'scroll replies')
    start = sample()['ms']
    flow.wait(lambda: sample().get('ms', 0) >= start+1500, 'reply images')
    last = shot('replies')
    report['photo_rows'] = [photo_rows(image,dpi) for image in (first,last)]
    report['thumbnail_visible'] = bool(max(report['photo_rows']) >= round(44*dpi/96) and
                                       max(v['images'] for v in report['visits'][-2:]) > 0)
    send(hwnd, c.WM_COMMAND, flow.BACK)
    flow.wait(lambda: text(edit) == BOARD, 'Back address')
    ready('back')
    check(report['visits'][-1]['scroll'] == report['visits'][1]['scroll'], 'Back lost board scroll')
    report['host_peak_ws_bytes'] = proc.GetProcessMemoryInfo(handle)['PeakWorkingSetSize']
    report['logical_cpus'] = win32api.GetSystemInfo()[5]
    report['cpu_100ns'] = cpu()-initial_cpu
    report['elapsed_ms'] = round((perf_counter()-tick)*1000, 3)
    report['cpu_pct'] = round(report['cpu_100ns'] / (100*report['elapsed_ms']*report['logical_cpus']), 6)
    check(report['thumbnail_visible'], 'no photo detected in the thread')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--exe', type=Path, default=Path('dist/brisa.exe'))
    parser.add_argument('--out', type=Path, required=True)
    parser.add_argument('--address', choices=(BOARD, '4chan /g/'), default=BOARD)
    args = parser.parse_args()
    args.exe, args.out, args.cycles = args.exe.resolve(), args.out.resolve(), 3
    args.out.mkdir(parents=True, exist_ok=False)
    os.environ['BRISA_PRIVATE'] = '1'
    user.SetProcessDpiAwarenessContext(ct.c_void_p(-4))
    report = dict(url=BOARD, typed=args.address, exe=str(args.exe), exe_sha256=sha256(args.exe.read_bytes()).hexdigest(),
                  visits=[], matches={}, errors=[])
    try:
        with (args.out/'external.csv').open('w', newline='', encoding='ascii') as f:
            writer = csv.writer(f)
            writer.writerow(bench.EXTERNAL)
            flow.run(args, args.address, report, writer, scenario=browse)
    except Exception as exc:
        report['errors'].append(repr(exc))
    report['ok'] = not report['errors']
    (args.out/'summary.json').write_text(json.dumps(report, indent=2)+'\n', encoding='utf-8')
    print([(v['label'], v['url'], v['ws_bytes'], v['peak_ws_bytes'], v['images']) for v in report['visits']])
    print(report['errors'])
    return int(not report['ok'])


if __name__ == '__main__':
    raise SystemExit(main())
