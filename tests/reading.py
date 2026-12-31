"""Real reading session: python -B tests/reading.py --exe dist/brisa.exe --out results/reading"""
import argparse
import csv
import ctypes
import hashlib
import json
from pathlib import Path
from unittest.mock import patch

import win32api
import win32con as c
import win32gui as gui
import win32process as proc
import win32service as service

import bench
from flow import toolbar_edit


WIKI = 'https://es.wikipedia.org/wiki/'
PAGES, DWELL, CYCLES = 18, 1.3, 2
scroll_pos = ctypes.windll.user32.GetScrollPos
scroll_pos.argtypes = [ctypes.c_void_p, ctypes.c_int]


def latest(path):
    """Read only completed meter records, even during a concurrent WriteFile."""
    try:
        with path.open('rb') as f:
            f.seek(max(0, f.seek(0, 2) - 1024))
            for line in reversed(f.read().split(b'\n')[:-1]):
                values = line.split(b',')
                if len(values) == len(bench.INTERNAL) and values[0].isdigit():
                    return dict(zip(bench.INTERNAL, map(int, values)))
    except (FileNotFoundError, PermissionError):
        pass
    return None


def exercise(desktop, name, pid, args, start, stop, report):
    original = service.GetThreadDesktop(win32api.GetCurrentThreadId())
    meter = args.out / 'internal.csv'
    deadline = start + args.seconds - .45  # Allow time for the final PNG and WM_CLOSE.
    hwnd = None
    steps = report['steps']

    def ms():
        return round((bench.clock() - start) * 1000, 3)

    def pause(seconds):
        remaining = deadline - bench.clock()
        if remaining <= 0 or stop.wait(min(seconds, remaining)):
            raise TimeoutError('session deadline or browser exit')
        if seconds > remaining:
            raise TimeoutError('session deadline; increase --seconds for slower connections')

    def finish():
        step = steps[-1]
        row = latest(meter)
        if row:
            step.update(internal_through_ms=row['ms'], phase=row['phase'], images=row['images'])
        if hwnd and gui.IsWindow(hwnd):
            step.update(title=gui.GetWindowText(hwnd), scroll_y=scroll_pos(hwnd, c.SB_VERT))
        step['end_ms'] = ms()
        step['duration_ms'] = round(step['end_ms'] - step['start_ms'], 3)

    def begin(label, **details):
        if steps:
            finish()
        step = dict(name=label, start_ms=steps[-1]['end_ms'] if steps else 0, **details)
        steps.append(step)
        return step

    def shot(label):
        at = ms()
        image, method = bench.capture(hwnd)
        image.save(args.out / (label + '.png'), compress_level=2)
        handle = win32api.OpenProcess(c.PROCESS_QUERY_INFORMATION | c.PROCESS_VM_READ, False, pid)
        try:
            modules = {Path(proc.GetModuleFileNameEx(handle, m)).name.lower() for m in proc.EnumProcessModules(handle)}
        finally:
            handle.Close()
        report['screenshots'][label] = dict(ms=at, method=method, size=image.size,
                                             image_dll='brisa-image.dll' in modules, wic='windowscodecs.dll' in modules,
                                             js_dll='brisa-js.dll' in modules, net_dll='brisa-net.dll' in modules,
                                             step=steps[-1]['name'])

    def ready(article):
        # Require a new meter tick after seeing the expected title: the previous
        # article's cached images can still be in the last 50 ms sample.
        step = steps[-1]
        first = None
        while True:
            row = latest(meter)
            title = gui.GetWindowText(hwnd)
            if row and row['phase'] == 4:
                raise RuntimeError(f'error page loading {article}: {title}')
            if row and row['phase'] == 3 and title.startswith(article + ' ') and title.endswith(' - Brisa'):
                if first is None:
                    first = row['ms']
                    step['ready_after_ms'] = round(ms() - step['start_ms'], 3)
                elif row['ms'] > first and row['images'] > 0:
                    step.update(images_after_ms=round(ms() - step['start_ms'], 3),
                                ready_title=title, decoded_images=row['images'])
                    return
            else:
                first = None
            pause(.055)

    try:
        desktop.SetThreadDesktop()
        begin('launch_tierra')
        while not hwnd:
            candidate = gui.FindWindow('BrisaMain', None)
            if candidate and gui.IsWindowVisible(candidate):
                tid, owner = proc.GetWindowThreadProcessId(candidate)
                actual = service.GetUserObjectInformation(service.GetThreadDesktop(tid), c.UOI_NAME)
                if owner != pid or actual != name:
                    raise RuntimeError('window PID or desktop mismatch')
                hwnd = candidate
                report['window_ms'] = ms()
            else:
                pause(.03)
        ready('Tierra')
        pause(1.3)
        shot('top')
        edit = toolbar_edit(hwnd)
        if not edit:
            raise RuntimeError('no visible address EDIT')

        for page in range(1, PAGES + 1):
            begin(f'scroll_{page:02}', page=page)
            previous = scroll_pos(hwnd, c.SB_VERT)
            gui.PostMessage(hwnd, c.WM_KEYDOWN, c.VK_NEXT, 1)
            pause(DWELL)
            if scroll_pos(hwnd, c.SB_VERT) <= previous:
                raise RuntimeError(f'Page Down {page} did not advance')
            report['page_downs'] = page
            report['scroll_changed'] = True
            if page in (1, PAGES // 2, 45, 48, PAGES):
                shot('scrolled' if page == PAGES else f'scroll_{page:02}')

        begin('home_tierra')
        report['home_ms'] = ms()
        gui.PostMessage(hwnd, c.WM_KEYDOWN, c.VK_HOME, 1)
        pause(.65)
        if scroll_pos(hwnd, c.SB_VERT) != 0:
            raise RuntimeError('Home did not return to the top')
        ready('Tierra')
        shot('home')

        for leg in range(CYCLES * 2):
            cycle = leg // 2 + 1
            back = leg % 2 == 1
            article = 'Tierra' if back else 'Luna'
            label = f'cycle_{cycle}_{article.lower()}'
            begin(label, cycle=cycle, action='back' if back else 'address')
            # Share the remaining reading time. Slow loads consume dwell time,
            # never trigger retries or additional requests to Wikipedia.
            now = bench.clock()
            until = now + (deadline - now - .25) / (CYCLES * 2 - leg)
            if back:
                gui.PostMessage(hwnd, c.WM_COMMAND, 101, 0)
            else:
                gui.SendMessage(edit, c.WM_SETTEXT, 0, WIKI + 'Luna')
                gui.PostMessage(edit, c.WM_KEYDOWN, c.VK_RETURN, 1)
            ready(article)
            pause(max(0, until - bench.clock()))
            shot('final' if leg == CYCLES * 2 - 1 else label)
        report['title'] = gui.GetWindowText(hwnd)
        report['completed_cycles'] = CYCLES
    except Exception as exc:
        label = steps[-1]['name'] if steps else 'desktop'
        report['errors'].append(f'{label}: {exc}')
    finally:
        try:
            if steps:
                finish()
            # bench.run owns the wall-clock deadline and keeps sampling until then.
            stop.wait()
            if hwnd and gui.IsWindow(hwnd) and proc.GetWindowThreadProcessId(hwnd)[1] == pid:
                gui.PostMessage(hwnd, c.WM_CLOSE, 0, 0)
        except Exception as exc:
            report['errors'].append(f'finish: {exc}')
        finally:
            original.SetThreadDesktop()


def memory_ranges(args, report, rows):
    # The two meters have different clock origins. Slice the app's CSV at the
    # actual last completed record observed at each step boundary.
    with (args.out / 'internal.csv').open(encoding='utf-8-sig', newline='') as f:
        internal = [{key: int(value) for key, value in row.items()} for row in csv.DictReader(f)]

    def ranges(start, end, low, high):
        ext = [r for r in rows if start <= r[0] < end]
        app = [r for r in internal if low < r['ms'] <= high]
        result = dict(external_samples=len(ext), internal_samples=len(app))
        for key, values in [('ws_bytes', [r[1] for r in ext]),
                            ('commit_bytes', [r[3] for r in ext]),
                            ('private_ws_bytes', [r['private_ws_bytes'] for r in app if r['private_ws_bytes'] >= 0])]:
            result[key] = dict(min=min(values), max=max(values)) if values else None
        return result

    low = -1
    scroll_start = None
    for step in report['steps']:
        if 'end_ms' not in step:
            continue
        high = step.get('internal_through_ms', low)
        step['memory'] = ranges(step['start_ms'], step['end_ms'], low, high)
        if 'page' in step:
            if scroll_start is None:
                scroll_start = step['start_ms'], low
            scroll_end = step['end_ms'], high
        low = high
    if scroll_start is not None:
        start, low = scroll_start
        end, high = scroll_end
        report['scrolling'] = dict(duration_ms=round(end - start, 3), memory=ranges(start, end, low, high))
    if not any(r['private_ws_bytes'] >= 0 for r in internal):
        report['errors'].append('private working set unavailable from Brisa meter')


def main():
    global PAGES, DWELL
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--exe', type=Path, default=Path('dist/brisa.exe'))
    parser.add_argument('--out', type=Path, required=True)
    parser.add_argument('--seconds', type=int, default=60, help='total wall-clock budget (minimum 60)')
    parser.add_argument('--pages', type=int, default=PAGES, help='number of Page Down steps before returning to the top')
    parser.add_argument('--dwell', type=float, default=DWELL, help='minimum seconds spent per step')
    args = parser.parse_args()
    PAGES, DWELL = args.pages, args.dwell
    if PAGES < 2 or not 0.1 <= DWELL <= 60 or args.seconds < PAGES * DWELL + 18:
        parser.error('allow time for each step plus 18 seconds for the five loads')
    if args.seconds < 60:
        parser.error('allow at least 60 seconds for the reading session')
    args.exe = args.exe.resolve()
    args.out = args.out.resolve()
    args.out.mkdir(parents=True, exist_ok=True)
    args.url, args.still, args.require_images = WIKI + 'Tierra', False, True
    ctypes.windll.user32.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))
    report = dict(exe=str(args.exe), url=args.url, seconds=args.seconds, pages=PAGES, dwell=DWELL,
                  exe_sha256=hashlib.sha256(args.exe.read_bytes()).hexdigest(), steps=[], screenshots={}, errors=[])
    rows = []
    try:
        (args.out / 'internal.csv').unlink(missing_ok=True)
        with (args.out / 'external.csv').open('w', newline='', encoding='ascii', buffering=1) as f:
            writer = csv.writer(f)
            writer.writerow(bench.EXTERNAL)
            with patch.object(bench, 'exercise', exercise):
                bench.run(args, report, writer, rows)
    except Exception as exc:
        report['errors'].append(f'run: {exc}')
    try:
        bench.validate(args, report, rows)
        memory_ranges(args, report, rows)
    except Exception as exc:
        report['errors'].append(f'validation: {exc}')
    if report.get('completed_cycles') != CYCLES:
        report['errors'].append('incomplete Luna/Back cycles')
    report['ok'] = not report['errors']
    summary = json.dumps(report, indent=2)
    (args.out / 'summary.json').write_text(summary + '\n', encoding='utf-8')
    print(summary)
    return 0 if report['ok'] else 1


if __name__ == '__main__':
    raise SystemExit(main())
