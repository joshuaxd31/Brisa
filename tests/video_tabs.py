"""python -B tests/video_tabs.py --exe dist/brisa.exe --out results/video-tabs

Exercise one public YouTube watch URL on youtube.run's never-activated desktop.
Use the normal Brisa build: M toggles the player mute once, during first open.
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
import ctypes as ct
import json
import os
from pathlib import Path
from time import perf_counter, sleep
from unittest.mock import patch

from PIL import ImageChops
import win32con as c
import win32gui as gui
import win32process as proc

import bench
from controls import check, text, user
import flow
import youtube


NEW, PREVIOUS, NEXT = 108, 112, 111


def exercise(hwnd, pid, out, report, start):
    def ms():
        return round((perf_counter() - start) * 1000, 2)

    def title():
        check(gui.IsWindow(hwnd), 'Brisa closed unexpectedly')
        value = gui.GetWindowText(hwnd)
        history = report['titles']
        if not history or value != history[-1]['title']:
            history.append(dict(ms=ms(), title=value))
        check('Media error' not in value and not value.startswith('Error -'), value)
        return value

    def child():
        return gui.FindWindowEx(hwnd, 0, 'BrisaMedia', None)

    def player(first=False):
        deadline = perf_counter() + 45
        while not (media := child()):
            if perf_counter() >= deadline:
                raise TimeoutError('BrisaMedia creation: ' + title())
            title()
            sleep(.01)
        check(proc.GetWindowThreadProcessId(media)[1] == pid, 'unexpected player owner')
        if first:
            # Queue behind WM_RESULT. Brisa retains mute across player recreation.
            gui.PostMessage(hwnd, c.WM_KEYDOWN, ord('M'), 1)
            report['mute_posted_ms'] = ms()
        check(text(edit) == youtube.WATCH, 'wrong watch URL')
        return media

    def status(state, minimum=0):
        match = youtube.STATUS.search(title())  # H.264/AAC 640x360 and stream counters
        if not match:
            return None
        check(match[4], 'player is not muted')
        pos = int(match[2]) * 60 + float(match[3])
        video, audio = int(match[5]), int(match[6])
        if match[1] == state and pos >= minimum and video and audio:
            return dict(ms=ms(), position=pos, V=video, A=audio, title=match.string)

    def sample(label, state, minimum=0, timeout=15):
        report[label] = flow.wait(lambda: status(state, minimum),
                                  f'{label}: muted 640x360 {state} at {minimum:.1f}s', timeout)
        return report[label]['position']

    def shot(label, target):
        check(gui.IsWindowVisible(target), f'{label}: hidden window')
        image, method = bench.capture(target)
        image.save(out / (label + '.png'), compress_level=1)
        report['screenshots'][label] = dict(ms=ms(), method=method, title=title())
        return image

    def home(command, media):
        youtube.send(hwnd, c.WM_COMMAND, command)
        flow.wait(lambda: title() == 'Home - Brisa' and not text(edit) and not child(),
                  f'command {command}: expected empty Home tab without a player')
        check(not gui.IsWindow(media), 'inactive tab retained its player')

    edit = gui.GetDlgItem(hwnd, 106)
    check(edit and proc.GetWindowThreadProcessId(edit)[1] == pid, 'missing address field')
    media = player(first=True)
    first = sample('playing', 'Playing', .6, 35)
    shot('playing', media)
    sample('advanced', 'Playing', max(3.2, first + .5))
    youtube.send(hwnd, c.WM_KEYDOWN, c.VK_SPACE, 1)
    paused = sample('paused', 'Paused', timeout=5)
    check(3 <= paused <= 4.2, f'pause outside expected window: {paused:.1f}s')
    shot('paused', media)
    menu = gui.FindWindowEx(hwnd, 0, 'BrisaMenu', None)
    youtube.send(hwnd, c.WM_COMMAND, 107)
    flow.wait(lambda: gui.IsWindowVisible(menu), 'popup over paused video')
    check(gui.GetTopWindow(hwnd) == menu, 'media child covers the popup')
    shot('video-menu', menu)
    youtube.send(hwnd, c.WM_COMMAND, 113)
    check(not gui.IsWindowVisible(menu) and gui.IsWindowVisible(media), 'theme lost the video')
    check(status('Paused')['position'] == paused, 'theme changed playback')

    home(NEW, media)
    shot('new_tab', hwnd)
    youtube.send(hwnd, c.WM_COMMAND, PREVIOUS)
    media = player()
    restored = sample('restored', 'Paused', timeout=35)
    report['restore_delta_s'] = round(restored - paused, 2)
    check(abs(report['restore_delta_s']) <= .5, 'restored at the wrong position')
    sleep(1.1)  # Cover two 500 ms title refreshes without sending a pause key.
    held = report['held'] = status('Paused')
    check(held and abs(held['position'] - restored) <= .1, 'restored pause did not hold')
    before = shot('restored', media)

    youtube.send(hwnd, c.WM_KEYDOWN, c.VK_SPACE, 1)
    resumed = sample('resumed', 'Playing', restored + .3)
    sample('resumed_advanced', 'Playing', resumed + 1)
    after = shot('resumed', media)
    diff = ImageChops.difference(before, after).convert('L')
    report['changed_pixels'] = sum(diff.histogram()[8:])
    check(report['changed_pixels'] > diff.width * diff.height * .001, 'no visible motion after resume')
    home(NEXT, media)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--exe', type=Path, default=Path('dist/brisa.exe'))
    parser.add_argument('--out', type=Path, default=Path('results/video-tabs'))
    args = parser.parse_args()
    exe, out = args.exe.resolve(), args.out.resolve()
    out.mkdir(parents=True, exist_ok=True)
    report = dict(exe=str(exe), query=youtube.WATCH, cancel=False, titles=[], screenshots={}, errors=[])
    user.SetProcessDpiAwarenessContext(ct.c_void_p(-4))
    try:
        # Keep the launcher, desktop/PID checks, failure capture and job cleanup intact.
        with patch.dict(os.environ, BRISA_PRIVATE='1'), patch.object(youtube, 'exercise', exercise):
            with ThreadPoolExecutor(max_workers=1) as pool:
                pool.submit(youtube.run, exe, out, report).result()
    except Exception as exc:
        report['errors'].append(f'{type(exc).__name__}: {exc}')
    report['ok'] = not report['errors']
    summary = json.dumps(report, indent=2)
    (out / 'summary.json').write_text(summary + '\n', encoding='utf-8')
    print(summary)
    return int(not report['ok'])


if __name__ == '__main__':
    raise SystemExit(main())
