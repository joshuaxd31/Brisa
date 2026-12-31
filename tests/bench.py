"""Windows 10 x64 Brisa benchmark. Requires pywin32 and Pillow.

python -B tests/bench.py --exe dist/brisa.exe --url https://es.wikipedia.org/wiki/Tierra --out results --seconds 16
"""
import argparse
import csv
import ctypes as ct
import json
import math
import os
from pathlib import Path
import struct
import subprocess
import threading
from time import perf_counter as clock
import uuid

from PIL import Image, ImageChops
import win32api
import win32con as c
import win32event
import win32gui as gui
import win32job as job
import win32process as proc
import win32service as service


# GUI tests never open, clear or overwrite a normal browser session.
os.environ['BRISA_PRIVATE'] = '1'
EXTERNAL = 'ms ws_bytes peak_ws_bytes commit_bytes peak_commit_bytes'.split()
INTERNAL = 'ms ws_bytes peak_ws_bytes private_ws_bytes commit_bytes peak_commit_bytes phase images'.split()
INTERVAL = .040
PRINT_WINDOW = ct.windll.user32.PrintWindow
PRINT_WINDOW.argtypes = [ct.c_void_p, ct.c_void_p, ct.c_uint]
GET_DIBITS = ct.windll.gdi32.GetDIBits
GET_DIBITS.argtypes = [ct.c_void_p, ct.c_void_p, ct.c_uint, ct.c_uint,
                      ct.c_void_p, ct.c_void_p, ct.c_uint]


def capture(hwnd, *, client_repaint=False):
    """Request a client repaint; never read pixels from the screen."""
    _, _, w, h = gui.GetClientRect(hwnd)
    if min(w, h) <= 0:
        raise RuntimeError('empty client area')
    # A negative DIB height requests top-down rows, independent of display depth.
    header = ct.create_string_buffer(struct.pack('<IiiHH6I', 40, w, -h, 1, 32, 0, 0, 0, 0, 0, 0))
    pixels = ct.create_string_buffer(w * h * 4)
    src = gui.GetDC(hwnd)
    dc = gui.CreateCompatibleDC(src)
    bitmap = gui.CreateCompatibleBitmap(src, w, h)
    try:
        for method in ('PrintWindow', 'WM_PRINTCLIENT'):
            old = gui.SelectObject(dc, bitmap)
            try:
                gui.PatBlt(dc, 0, 0, w, h, c.BLACKNESS)
                if method == 'WM_PRINTCLIENT':
                    try:
                        gui.SendMessageTimeout(hwnd, c.WM_PRINTCLIENT, int(dc), c.PRF_CLIENT | c.PRF_CHILDREN,
                                               c.SMTO_ABORTIFHUNG, 700)
                    except gui.error:
                        continue
                # PW_RENDERFULLCONTENT can capture the redirected surface during
                # a multi-band update. Pixel tests request a fresh client paint.
                elif not PRINT_WINDOW(hwnd, int(dc), 1 if client_repaint else 3):
                    continue
            finally:
                gui.SelectObject(dc, old)
            if GET_DIBITS(int(src), int(bitmap), 0, h, pixels, header, 0) == h:
                image = Image.frombytes('RGB', (w, h), pixels.raw, 'raw', 'BGRX')
                if any(lo != hi for lo, hi in image.getextrema()):
                    return image, method
        raise RuntimeError('both client capture methods returned blank or failed')
    finally:
        gui.DeleteObject(bitmap)
        gui.DeleteDC(dc)
        gui.ReleaseDC(hwnd, src)


def latest_phase(path):
    # A writer may have buffered the file, locked it or left a partial last line.
    try:
        with path.open('rb') as f:
            f.seek(max(0, f.seek(0, 2) - 4096))
            for line in reversed(f.read().split(b'\n')[:-1]):
                fields = line.split(b',')
                if len(fields) == len(INTERNAL):
                    return int(fields[6])
    except (OSError, ValueError):
        pass
    return None


def exercise(desktop, name, pid, args, start, stop, report):
    """Only this thread touches windows; printing and PNG encoding cannot stall sampling."""
    original = service.GetThreadDesktop(win32api.GetCurrentThreadId())
    hwnd = None
    end = start + args.seconds
    ready = None
    top = None
    next_key = 0
    pages = 0
    home = False
    shots = report['screenshots']

    def shot(label):
        ms = round((clock() - start) * 1000)
        image, method = capture(hwnd)
        image.save(args.out / (label + '.png'), compress_level=2)
        shots[label] = dict(ms=ms, method=method, size=image.size)
        return image

    try:
        desktop.SetThreadDesktop()  # Never switch the visible desktop or inject input.
        while not stop.wait(.025):
            if not hwnd:
                candidate = gui.FindWindow('BrisaMain', None)
                if not candidate or not gui.IsWindowVisible(candidate):
                    continue
                tid, owner = proc.GetWindowThreadProcessId(candidate)
                actual = service.GetUserObjectInformation(service.GetThreadDesktop(tid), c.UOI_NAME)
                if owner != pid or actual != name:
                    raise RuntimeError('window PID or desktop mismatch')
                hwnd = candidate
                report['window_ms'] = round((clock() - start) * 1000)
                if args.viewport:
                    # Match page pixels, excluding toolbar, meter and non-client decorations.
                    dpi = ct.windll.user32.GetDpiForWindow(hwnd)
                    bars = (40*dpi + 48)//96 + (44*dpi + 48)//96
                    width, height = args.viewport
                    x, y, right, bottom = gui.GetWindowRect(hwnd)
                    _, _, cw, ch = gui.GetClientRect(hwnd)
                    gui.MoveWindow(hwnd, x, y, right-x+width-cw, bottom-y+height+bars-ch, True)
                    _, _, cw, ch = gui.GetClientRect(hwnd)
                    report['viewport'] = [cw, ch-bars]
                    report['dpi'] = dpi
                    if report['viewport'] != list(args.viewport):
                        raise RuntimeError(f"viewport size {report['viewport']}, expected {args.viewport}")

            now = clock()
            if ready is None:
                phase = latest_phase(args.out / 'internal.csv')
                if phase == 3:
                    ready = now
                elif phase is None and now >= start + 5:
                    # Recheck the complete CSV after exit even when live reads are unavailable.
                    ready = start
                    report['buffered_csv_fallback'] = True
            if top is None and (now >= end - .9 or (ready is not None and now >= ready + 5)):
                top = shot('top')
            if not args.still and ready is not None and now >= ready + 5 and top is not None:
                if now < end - 1.6 and now >= next_key:
                    gui.PostMessage(hwnd, c.WM_KEYDOWN, c.VK_NEXT, 1)
                    pages += 1
                    report['page_downs'] = pages
                    next_key = now + args.page_interval
                if pages and 'scrolled' not in shots and (pages >= 3 or now >= end - .6):
                    scrolled = shot('scrolled')
                    diff = ImageChops.difference(top, scrolled)
                    report['scroll_changed'] = bool(diff.crop((0, 80, diff.width, diff.height-90)).getbbox())
                if pages and not home and now >= end - 1.5:
                    gui.PostMessage(hwnd, c.WM_KEYDOWN, c.VK_HOME, 1)
                    home = True
                    report['home_ms'] = round((now - start) * 1000)
            if now >= end - .8 and 'final' not in shots:
                report['title'] = gui.GetWindowText(hwnd)
                shot('final')
    except Exception as exc:
        report['errors'].append(f'window: {exc}')
        stop.wait(max(0, end - clock()))
    finally:
        try:
            if hwnd and gui.IsWindow(hwnd) and proc.GetWindowThreadProcessId(hwnd)[1] == pid:
                gui.PostMessage(hwnd, c.WM_CLOSE, 0, 0)
        except gui.error as exc:
            report['errors'].append(f'close: {exc}')
        finally:
            original.SetThreadDesktop()


def sample(handle, start, writer, rows):
    # On Windows 10 PagefileUsage is the process's private commit, not disk usage.
    mem = proc.GetProcessMemoryInfo(handle)
    row = (round((clock() - start) * 1000, 3), mem['WorkingSetSize'], mem['PeakWorkingSetSize'],
           mem['PagefileUsage'], mem['PeakPagefileUsage'])
    rows.append(row)
    writer.writerow(row)


def run(args, report, writer, rows):
    startup = proc.STARTUPINFO()
    startup.lpDesktop = 'BrisaBench' + uuid.uuid4().hex
    cmd = subprocess.list2cmdline([args.exe, '--csv', args.out / 'internal.csv', args.url])
    desktop = service.CreateDesktop(startup.lpDesktop, 0, c.GENERIC_ALL, None)
    group = job.CreateJobObject(None, '')
    handle = thread = ui = None
    stop = threading.Event()
    errors = report['errors']
    children = set()
    try:
        limits = job.QueryInformationJobObject(group, job.JobObjectExtendedLimitInformation)
        limits['BasicLimitInformation']['LimitFlags'] = job.JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
        job.SetInformationJobObject(group, job.JobObjectExtendedLimitInformation, limits)
        start = clock()
        handle, thread, pid, _ = proc.CreateProcess(str(args.exe), cmd, None, None, False,
                                                    c.CREATE_SUSPENDED, None, None, startup)
        report['pid'] = pid
        job.AssignProcessToJobObject(group, handle)
        sample(handle, start, writer, rows)
        ui = threading.Thread(target=exercise, daemon=True,
                              args=(desktop, startup.lpDesktop, pid, args, start, stop, report))
        ui.start()
        proc.ResumeThread(thread)
        end = start + args.seconds
        tick = start + INTERVAL
        while True:
            delay = max(0, min(tick, end) - clock())
            if win32event.WaitForSingleObject(handle, math.ceil(delay * 1000)) == win32event.WAIT_OBJECT_0:
                errors.append('Brisa exited before the deadline')
                break
            sample(handle, start, writer, rows)
            children.update(set(job.QueryInformationJobObject(group, job.JobObjectBasicProcessIdList)) - {pid})
            if clock() >= end:
                break
            tick += INTERVAL
            if tick < clock():
                tick = clock() + INTERVAL
        report['duration_ms'] = round((clock() - start) * 1000)
        stop.set()
        if win32event.WaitForSingleObject(handle, 2000) != win32event.WAIT_OBJECT_0:
            errors.append('Brisa did not exit on WM_CLOSE')
        else:
            report['exit_code'] = proc.GetExitCodeProcess(handle)
            if report['exit_code']:
                errors.append(f"exit code {report['exit_code']}")
    finally:
        stop.set()
        if handle and win32event.WaitForSingleObject(handle, 0) != win32event.WAIT_OBJECT_0:
            proc.TerminateProcess(handle, 1)  # Also covers a failed job assignment.
            win32event.WaitForSingleObject(handle, 2000)
            report['forced_termination'] = True
        if thread:
            thread.Close()
        if handle:
            handle.Close()
        if ui and ui.ident:
            ui.join(1)
            if ui.is_alive():
                errors.append('window thread did not stop')
        try:
            # TotalProcesses includes descendants that exited between samples.
            stats = job.QueryInformationJobObject(group, job.JobObjectBasicAccountingInformation)
            report['children'] = max(0, stats['TotalProcesses'] - 1)
            report['child_pids_observed'] = sorted(children)
            if report['children']:
                errors.append('unexpected child process')
            if stats['ActiveProcesses']:
                errors.append('processes left running at shutdown')
                job.TerminateJobObject(group, 1)
                win32event.WaitForSingleObject(group, 1500)
            report['remaining_processes'] = job.QueryInformationJobObject(
                group, job.JobObjectBasicAccountingInformation)['ActiveProcesses']
        finally:
            group.Close()
            desktop.CloseDesktop()


def validate(args, report, rows):
    errors = report['errors']
    if rows:
        report['external'] = dict(samples=len(rows), first_ms=rows[0][0], last_ms=rows[-1][0],
                                  **{key: max(row[i] for row in rows)
                                     for i, key in enumerate(EXTERNAL) if i})
        report['last_sample'] = dict(zip(EXTERNAL, rows[-1]))
    else:
        errors.append('no external samples')
    if not report.get('title', '').endswith(' - Brisa'):
        errors.append('missing expected Brisa title')
    for label in (('top', 'final') if args.still else ('top', 'scrolled', 'final')):
        if label not in report['screenshots']:
            errors.append(f'missing {label}.png')
    if not args.still and ('home_ms' not in report or not report.get('scroll_changed')):
        errors.append('scroll test incomplete or unchanged; allow 6+ seconds after ready')
    with (args.out / 'internal.csv').open(encoding='utf-8-sig', newline='') as f:
        reader = csv.DictReader(f, strict=True)
        if reader.fieldnames != INTERNAL:
            raise ValueError(f'unexpected internal.csv header: {reader.fieldnames}')
        data = [{k: int(v) for k, v in row.items()} for row in reader]
    if not data:
        raise ValueError('empty internal.csv')
    phases = sorted({r['phase'] for r in data})
    ready = [r for r in data if r['phase'] == 3]
    images = max((r['images'] for r in ready), default=0)
    report['internal'] = dict(samples=len(data), phases=phases, images=images,
                              ready_ms=ready[0]['ms'] if ready else None,
                              **{k: max(r[k] for r in data) for k in INTERNAL[1:6]})
    if not ready or 4 in phases:
        errors.append(f'expected phase 3 without errors; saw {phases}')
    if args.require_images and not images:
        errors.append('no decoded images while ready')
    if rows:
        # CSV flushes and the last external read do not occur atomically. Allow a
        # small late allocation, but report exact signed differences in bytes.
        for key in ('peak_ws_bytes', 'peak_commit_bytes'):
            inside = report['internal'][key]
            outside = report['external'][key]
            report['delta_' + key] = outside - inside
            if not inside or abs(outside - inside) > max(1024**2, outside * .02):
                errors.append(f'{key} mismatch: OS {outside}, internal {inside}')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--exe', type=Path, default=Path('dist/brisa.exe'))
    parser.add_argument('--url', required=True)
    parser.add_argument('--out', type=Path, required=True)
    parser.add_argument('--seconds', type=float, default=16, help='total measurement time from launch')
    parser.add_argument('--still', action='store_true', help='skip Page Down/Home and scrolled.png')
    parser.add_argument('--require-images', action='store_true')
    parser.add_argument('--page-interval', type=float, default=.16, help='minimum seconds between Page Downs')
    parser.add_argument('--viewport', type=int, nargs=2, metavar=('WIDTH', 'HEIGHT'), help='content pixels')
    args = parser.parse_args()
    if not math.isfinite(args.seconds) or args.seconds <= 0:
        parser.error('--seconds must be finite and positive')
    if not math.isfinite(args.page_interval) or args.page_interval <= 0:
        parser.error('--page-interval must be finite and positive')
    args.exe = args.exe.resolve()
    args.out = args.out.resolve()
    args.out.mkdir(parents=True, exist_ok=True)
    report = dict(exe=str(args.exe), url=args.url, seconds=args.seconds, still=args.still,
                   require_images=args.require_images, page_interval=args.page_interval, screenshots={}, errors=[])
    ct.windll.user32.SetProcessDpiAwarenessContext(ct.c_void_p(-4))
    rows = []
    try:
        for file in ('internal.csv', 'top.png', 'scrolled.png', 'final.png', 'summary.json'):
            (args.out / file).unlink(missing_ok=True)
        with (args.out / 'external.csv').open('w', newline='', encoding='ascii', buffering=1) as f:
            writer = csv.writer(f)
            writer.writerow(EXTERNAL)
            run(args, report, writer, rows)
    except Exception as exc:
        report['errors'].append(f'run: {exc}')
    try:
        validate(args, report, rows)
    except Exception as exc:
        report['errors'].append(f'validation: {exc}')
    report['ok'] = not report['errors']
    text = json.dumps(report, indent=2)
    (args.out / 'summary.json').write_text(text + '\n', encoding='utf-8')
    print(text)
    return 0 if report['ok'] else 1


if __name__ == '__main__':
    raise SystemExit(main())
