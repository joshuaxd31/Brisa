"""Check the shared bottom hint during scrolling and after dismissal."""
import argparse
from collections import Counter
import ctypes as ct
import hashlib
import json
from pathlib import Path
from unittest.mock import patch

import win32con as c
import win32gui as gui

import bench
import controls
import flow


def exercise(hwnd, pid, folder, url, report):
    flow.wait(lambda: gui.GetWindowText(hwnd) == flow.TWO + ' - Brisa', 'link page')
    dpi = controls.user.GetDpiForWindow(ct.c_void_p(hwnd))
    _, _, width, height = gui.GetClientRect(hwnd)
    top = (40 * dpi + 48) // 96
    bottom = height - (44 * dpi + 48) // 96
    strip = (24 * dpi + 48) // 96

    def send(msg, w=0, l=0):
        gui.SendMessageTimeout(hwnd, msg, w, l, c.SMTO_ABORTIFHUNG, 2000)

    def capture(label):
        image, _ = bench.capture(hwnd)
        page = image.crop((0, top, width, bottom))
        report['frames'][label] = hashlib.sha256(page.tobytes()).hexdigest()
        return image

    wheel = (-c.WHEEL_DELTA & 0xffff) << 16
    capture('start')
    send(c.WM_MOUSEWHEEL, wheel)
    capture('plain_scroll')
    send(c.WM_KEYDOWN, c.VK_HOME)
    capture('home')
    # F3 keeps the same strip as a link hint visible while the page moves.
    # TrackMouseEvent can dismiss a synthetic hover on a private desktop.
    send(c.WM_KEYDOWN, c.VK_F3)
    hint = capture('hint')
    for y in range(bottom - strip, bottom):
        controls.check(hint.getpixel((width - 3, y)) == (22, 29, 34), 'incomplete hint')
    send(c.WM_MOUSEWHEEL, wheel)
    moved = capture('hint_scroll')
    box = (0, bottom - strip, width, bottom)
    controls.check(hint.crop(box).tobytes() == moved.crop(box).tobytes(), 'hint changed during scroll')
    send(c.WM_KEYDOWN, c.VK_ESCAPE)
    capture('dismissed')
    send(c.WM_KEYDOWN, c.VK_HOME)
    capture('restored')
    frames = report['frames']
    controls.check(frames['start'] == frames['home'] == frames['restored'], 'Home changed the page')
    controls.check(frames['start'] != frames['plain_scroll'] == frames['dismissed'], 'stale hint or scroll')
    controls.check(frames['start'] != frames['hint'] != frames['hint_scroll'], 'missing hint or scroll')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--exe', type=Path, default=Path('dist/brisa.exe'))
    args = parser.parse_args()
    controls.user.SetProcessDpiAwarenessContext(ct.c_void_p(-4))
    report = dict(exe_sha256=hashlib.sha256(args.exe.read_bytes()).hexdigest(),
                  hits=Counter(), frames={}, errors=[])
    try:
        with flow.site(report['hits']) as base, patch.object(controls, 'controls', exercise):
            controls.run(args.exe.resolve(), base + '/dos', report)
    except Exception as exc:
        report['errors'].append(f'{type(exc).__name__}: {exc}')
    report['ok'] = not report['errors']
    print(json.dumps(report, indent=2))
    return int(not report['ok'])


if __name__ == '__main__':
    raise SystemExit(main())
