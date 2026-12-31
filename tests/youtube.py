"""python -B tests/youtube.py --exe dist/brisa.exe --out results/youtube-controls

Live YouTube UI test. All input is addressed to our own Brisa windows on a
private, never activated desktop. No clipboard, global input or mixer changes.
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
import ctypes as ct
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
from time import perf_counter as monotonic, sleep
import uuid

from PIL import ImageChops
import win32api
import win32con as c
import win32event
import win32gui as gui
import win32job as job
import win32process as proc
import win32service as service

import bench
from controls import check, text, user


QUERY = '!yt big buck bunny'
SEARCH = 'https://www.youtube.com/results?search_query=big%20buck%20bunny'
BAR_QUERY = 'youtube big buck bunny 60fps 4k official blender foundation'
BAR_SEARCH = SEARCH + '%2060fps%204k%20official%20blender%20foundation'
WATCH = 'https://www.youtube.com/watch?v=aqz-KE-bpKQ'
STATUS = re.compile(r'(Playing|Paused) · H\.264/AAC 640x360 · (\d+):(\d+\.\d+) / '
                    r'\d+:\d+ · (M )?\d+% · V (\d+) A (\d+)')


def send(hwnd, message, w=0, l=0):
    gui.SendMessageTimeout(hwnd, message, w, l, c.SMTO_ABORTIFHUNG, 2500)


def result_points(image, dpi):
    """Find blue link text on white rows, excluding chrome, thumbnails and the search field."""
    scale = dpi / 96
    w, h = image.size
    x0, x1 = round(20 * scale), min(w // 3, round(290 * scale))
    area = image.crop((x0, 0, x1, h))
    r, g, b = area.split()
    ink = ImageChops.darker(r.point(lambda v: 255 if v < 32 else 0),
                            g.point(lambda v: 255 if 78 <= v <= 104 else 0))
    ink = ImageChops.darker(ink, b.point(lambda v: 255 if 162 <= v <= 196 else 0))
    last = -1000
    # The header, search field and first 90-DIP thumbnail precede the first title.
    for y in range(round(205 * scale), h - round(46 * scale)):
        if image.getpixel((x0 + 4, y)) != (255, 255, 255):
            continue
        line = ink.crop((0, y, area.width, y + 1))
        bounds = line.getbbox()
        if bounds and line.histogram()[255] >= 4:
            if y - last > 12 * scale:
                yield x0 + bounds[0], y
            last = y


def exercise(hwnd, pid, out, report, start):
    edit = gui.GetDlgItem(hwnd, 106)
    check(edit and proc.GetWindowThreadProcessId(edit)[1] == pid, 'missing address field')
    typed = report.get('address', False)
    search_url = BAR_SEARCH if typed else SEARCH

    def ms():
        return round((monotonic() - start) * 1000, 2)

    def title():
        check(gui.IsWindow(hwnd), 'Brisa closed unexpectedly')
        value = gui.GetWindowText(hwnd)
        history = report['titles']
        if not history or value != history[-1]['title']:
            history.append(dict(ms=ms(), title=value))
        if 'Media error' in value or value.startswith('Error -'):
            raise RuntimeError(value)
        return value

    def wait(test, label, timeout=15, interval=.035):
        until = monotonic() + timeout
        while True:
            value = test()
            if value:
                return value
            if monotonic() >= until:
                raise TimeoutError(f'{label}: {title()}')
            sleep(interval)

    def shot(label, target=hwnd):
        at = ms()
        image, method = bench.capture(target)
        image.save(out / (label + '.png'), compress_level=1)
        report['screenshots'][label] = dict(ms=at, method=method, size=image.size,
                                            source=gui.GetClassName(target), title=title())
        return image

    def child():
        return gui.FindWindowEx(hwnd, 0, 'BrisaMedia', None)

    def search():
        return 'YouTube · Results' in title() and text(edit) == search_url and not child()

    def back():
        send(hwnd, c.WM_COMMAND, 101)
        wait(search, 'return to YouTube search', 25)

    def key(vk):
        send(hwnd, c.WM_KEYDOWN, vk, 1)

    if typed:
        wait(lambda: title() == 'Home - Brisa' and not text(edit), 'Home')
        for i, char in enumerate(BAR_QUERY):
            send(edit if i else hwnd, c.WM_CHAR, ord(char), 1)
        check(text(edit) == BAR_QUERY, 'input lost in address bar')
        send(edit, c.WM_KEYDOWN, c.VK_RETURN, 1)
    wait(search, 'launch search', 25)
    report['search_url'] = text(edit)
    report['search_status'] = gui.SendMessage(hwnd, c.WM_APP+43, 0, 0)
    report['document_state'] = gui.SendMessage(hwnd, c.WM_APP+44, 0, 0)
    image = shot('search')
    dpi = user.GetDpiForWindow(ct.c_void_p(hwnd))
    # Inspect the address synchronously after each click, before media opens.
    # If the live ranking changed, cancel the wrong navigation immediately.
    attempts = report['clicks'] = []
    for x, y in result_points(image, dpi):
        pos = (y << 16) | x
        send(hwnd, c.WM_LBUTTONDOWN, c.MK_LBUTTON, pos)
        send(hwnd, c.WM_LBUTTONUP, 0, pos)
        url = text(edit)
        attempts.append(dict(ms=ms(), x=x, y=y, url=url))
        if url == WATCH:
            report['navigation'] = 'result_click'
            break
        if url.startswith('https://www.youtube.com/watch?'):
            back()
        elif url != search_url:
            key(c.VK_ESCAPE)
        if len(attempts) >= 5:
            break
    else:
        report['fallback_reason'] = 'target not found among visible link rows'
    if 'navigation' not in report:
        check(not typed, 'official video not reached via result click')
        report.setdefault('fallback_reason', 'visible result click limit reached')
        report['navigation'] = 'address_field_WM_SETTEXT_then_Enter'
        gui.SendMessage(edit, c.WM_SETTEXT, 0, WATCH)
        send(edit, c.WM_KEYDOWN, c.VK_RETURN, 1)
    report['watch_url'] = text(edit)
    check(report['watch_url'] == WATCH, 'wrong video URL')

    def opening():
        window = child()
        if not window:
            title()
        return window

    media = wait(opening, 'BrisaMedia creation', 40, .01)
    report['child_seen_ms'] = ms()
    check(proc.GetWindowThreadProcessId(media)[1] == pid, 'unexpected player owner')
    # The parent forwards M to media_key. Queue it so WM_RESULT can finish first.
    gui.PostMessage(hwnd, c.WM_KEYDOWN, ord('M'), 1)
    report['mute_posted_ms'] = ms()

    def status(state, minimum=0):
        match = STATUS.search(title())
        if not match:
            return None
        check(match[4], 'Brisa player does not report muted audio')
        position = int(match[2]) * 60 + float(match[3])
        v, a = int(match[5]), int(match[6])
        if match[1] == state and position >= minimum and v and a:
            return dict(ms=ms(), position=position, V=v, A=a, title=match.string)

    def playing(after=0, timeout=15):
        return wait(lambda: status('Playing', after), f'playing at {after:.1f}s', timeout)

    first = report['playing'] = playing(.6, timeout=35)  # Let the opening fade produce a nonblank frame.
    check(gui.IsWindowVisible(media), 'hidden video child')
    frame1 = shot('playing', media)
    report['advanced'] = playing(first['position'] + 1.0)
    frame2 = shot('advanced', media)
    diff = ImageChops.difference(frame1, frame2).convert('L')
    changed = sum(diff.histogram()[8:])
    report['motion'] = dict(changed_pixels=changed, threshold=8, total_pixels=diff.width * diff.height)
    check(changed > diff.width * diff.height * .001, 'no significant change in BrisaMedia pixels')

    key(c.VK_SPACE)
    paused = report['paused'] = wait(lambda: status('Paused'), 'pause', 5)
    shot('paused', media)
    sleep(1.1)  # More than two 500 ms title updates.
    held = report['held'] = status('Paused')
    check(held and abs(held['position'] - paused['position']) <= .1, 'position moved during pause')
    key(c.VK_RIGHT)
    seek = report['seek'] = wait(lambda: status('Paused', held['position'] + 4.5), 'paused +5s seek')
    report['seek_delta_s'] = round(seek['position'] - held['position'], 2)
    check(abs(report['seek_delta_s'] - 5) <= .5, 'unexpected seek distance')
    shot('seek', media)
    key(c.VK_SPACE)
    report['resumed'] = playing(seek['position'] + .7)
    shot('resumed', media)
    back()
    report['back'] = dict(ms=ms(), url=text(edit), title=title(), child_destroyed=not gui.IsWindow(media))
    check(report['back']['child_destroyed'], 'player survived Back')
    shot('back')


def cancel(hwnd, group, report, start):
    """Cancel an active public-video resolver, then verify no helper outlives it."""
    def active():
        return job.QueryInformationJobObject(group, job.JobObjectBasicAccountingInformation)['ActiveProcesses']

    while active() < 2 and monotonic() - start < 6:
        sleep(.01)
    report['before_cancel'] = active()
    check(report['before_cancel'] >= 2, 'did not observe an active resolver')
    now = monotonic()
    send(hwnd, c.WM_KEYDOWN, c.VK_ESCAPE, 1)
    send(hwnd, c.WM_COMMAND, 104)  # Home
    while (active() != 1 or gui.GetWindowText(hwnd) != 'Home - Brisa') and monotonic() - now < 3:
        sleep(.01)
    report.update(cancel_ms=round((monotonic() - now) * 1000, 2), after_cancel=active(),
                  home=gui.GetWindowText(hwnd))
    check(report['after_cancel'] == 1 and report['home'] == 'Home - Brisa', 'cancel/home failed')
    check(not gui.FindWindowEx(hwnd, 0, 'BrisaMedia', None), 'unexpected player after cancellation')


def run(exe, out, report):
    startup = proc.STARTUPINFO()
    startup.lpDesktop = 'BrisaYouTube' + uuid.uuid4().hex
    original = service.GetThreadDesktop(win32api.GetCurrentThreadId())
    group = job.CreateJobObject(None, '')
    desktop = handle = thread = hwnd = None
    assigned = False
    try:
        limits = job.QueryInformationJobObject(group, job.JobObjectExtendedLimitInformation)
        limits['BasicLimitInformation']['LimitFlags'] = job.JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
        job.SetInformationJobObject(group, job.JobObjectExtendedLimitInformation, limits)
        desktop = service.CreateDesktop(startup.lpDesktop, 0, c.GENERIC_ALL, None)
        desktop.SetThreadDesktop()
        cmd = subprocess.list2cmdline([exe] if report.get('address') else [exe, report['query']])
        handle, thread, pid, _ = proc.CreateProcess(str(exe), cmd, None, None, False,
                                                   c.CREATE_SUSPENDED, None, str(exe.parent), startup)
        report['pid'] = pid
        job.AssignProcessToJobObject(group, handle)
        assigned = True
        start = monotonic()
        proc.ResumeThread(thread)
        while monotonic() - start < 8:
            candidate = gui.FindWindow('BrisaMain', None)
            if candidate and gui.IsWindowVisible(candidate):
                tid, owner = proc.GetWindowThreadProcessId(candidate)
                name = service.GetUserObjectInformation(service.GetThreadDesktop(tid), c.UOI_NAME)
                check(owner == pid and name == startup.lpDesktop, 'PID or desktop mismatch')
                report['desktop'] = name
                hwnd = candidate
                break
            sleep(.025)
        check(hwnd, 'BrisaMain did not appear')
        try:
            if report['cancel']:
                cancel(hwnd, group, report, start)
            else:
                exercise(hwnd, pid, out, report, start)
        except Exception:
            try:
                if gui.IsWindow(hwnd):
                    image, method = bench.capture(hwnd)
                    image.save(out / 'failure.png')
                    report['screenshots']['failure'] = dict(method=method, title=gui.GetWindowText(hwnd))
            except Exception as exc:
                report['errors'].append(f'failure capture: {exc}')
            raise
    finally:
        try:
            if hwnd and gui.IsWindow(hwnd) and proc.GetWindowThreadProcessId(hwnd)[1] == pid:
                gui.PostMessage(hwnd, c.WM_CLOSE, 0, 0)
            if handle:
                if not assigned:
                    proc.TerminateProcess(handle, 1)  # Only our suspended launch.
                if win32event.WaitForSingleObject(handle, 5000) != win32event.WAIT_OBJECT_0:
                    report['errors'].append('Brisa failed to close cleanly')
                report['exit_code'] = proc.GetExitCodeProcess(handle)
                if report['exit_code']:
                    report['errors'].append('nonzero exit code')
            info = job.QueryInformationJobObject(group, job.JobObjectBasicAccountingInformation)
            report['children'] = max(0, info['TotalProcesses'] - 1)
            report['remaining_processes'] = info['ActiveProcesses']
            if report['remaining_processes']:
                report['errors'].append('job members survived browser shutdown')
        finally:
            group.Close()
            if thread:
                thread.Close()
            if handle:
                handle.Close()
            if desktop:
                original.SetThreadDesktop()
                desktop.CloseDesktop()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--exe', type=Path, default=Path('dist/brisa.exe'))
    parser.add_argument('--out', type=Path, default=Path('results/youtube-controls'))
    parser.add_argument('--cancel', action='store_true', help='cancel while yt-dlp is running')
    parser.add_argument('--address', action='store_true', help='type a search on Home and require a real click')
    args = parser.parse_args()
    if args.address and args.cancel:
        parser.error('select one test at a time')
    args.out.mkdir(parents=True, exist_ok=True)
    os.environ['BRISA_PRIVATE'] = '1'
    report = dict(exe=str(args.exe.resolve()), query=WATCH if args.cancel else BAR_QUERY if args.address else QUERY,
                  exe_sha256=hashlib.sha256(args.exe.read_bytes()).hexdigest(), address=args.address, cancel=args.cancel,
                  titles=[], screenshots={}, errors=[])
    user.SetProcessDpiAwarenessContext(ct.c_void_p(-4))
    try:
        # The main thread may already own a hidden COM window from pywin32.
        with ThreadPoolExecutor(max_workers=1) as pool:
            pool.submit(run, args.exe.resolve(), args.out.resolve(), report).result()
    except Exception as exc:
        report['errors'].append(f'{type(exc).__name__}: {exc}')
    report['ok'] = not report['errors']
    summary = json.dumps(report, indent=2)
    (args.out / 'summary.json').write_text(summary + '\n', encoding='utf-8')
    print(summary)
    return 0 if report['ok'] else 1


if __name__ == '__main__':
    raise SystemExit(main())
