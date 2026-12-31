"""python -B tests/window.py --exe dist/brisa.exe --out results/window

Exercise the popup and restart Brisa with the same disposable profile. All
input goes to windows on flow.run's private desktop. Never inspect tabs.bin.
"""
import argparse
from collections import Counter
import csv
import ctypes as ct
import json
import os
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory
from types import SimpleNamespace
from unittest.mock import patch

from PIL import ImageChops
import win32con as c
import win32gui as gui
import win32process as proc

import bench
from controls import check, text, user
import flow
from home_input import GUIThreadInfo


MENU_BUTTON, PLUS = 107, 108
# Zero-based rows of chrome.c's owner-drawn BrisaMenu, inside its 1px frame.
THEME, RAM, RESTORE, ROWS = 9, 10, 12, 13
TABS = ('left', 'middle', 'right')


def key(target, vk):
    gui.PostMessage(target, c.WM_KEYDOWN, vk, 1)
    gui.PostMessage(target, c.WM_KEYUP, vk, 0xc0000001)


def alt_shift(target):
    # shortcut() runs in the message pump, before DispatchMessage. Include
    # Alt context on Shift and release both keys before the next chord.
    gui.PostMessage(target, c.WM_SYSKEYDOWN, c.VK_MENU, 0x00380001)
    gui.PostMessage(target, c.WM_SYSKEYDOWN, c.VK_SHIFT, 0x202a0001)
    gui.PostMessage(target, c.WM_SYSKEYUP, c.VK_SHIFT, 0xe02a0001)
    gui.PostMessage(target, c.WM_SYSKEYUP, c.VK_MENU, 0xc0380001)


def click(target, x, y):
    pos = (y << 16) | x
    gui.PostMessage(target, c.WM_LBUTTONDOWN, c.MK_LBUTTON, pos)
    gui.PostMessage(target, c.WM_LBUTTONUP, 0, pos)


def window(hwnd, handle, args, base, report):
    edit = flow.wait(lambda: flow.toolbar_edit(hwnd), 'address EDIT')
    menu = flow.wait(lambda: gui.FindWindowEx(hwnd, 0, 'BrisaMenu', None), 'BrisaMenu child')
    dpi = user.GetDpiForWindow(ct.c_void_p(hwnd))
    report.update(pid=proc.GetProcessId(handle), dpi=dpi, pages=[], screenshots={})
    check(dpi and not gui.IsWindowVisible(menu), 'expected a closed menu on startup')

    def px(n):
        return (n * dpi + 48) // 96

    def shot(label, target=hwnd):
        image, method = bench.capture(target)
        image.save(args.out / (label + '.png'), compress_level=2)
        report['screenshots'][label] = dict(size=image.size, method=method)
        return image

    def button(code):
        child = gui.GetDlgItem(hwnd, code)
        check(gui.IsWindowVisible(child) and gui.IsWindowEnabled(child), f'unavailable button {code}')
        gui.PostMessage(child, c.BM_CLICK, 0, 0)

    def visible(opened, action):
        flow.wait(lambda: gui.IsWindow(menu) and bool(gui.IsWindowVisible(menu)) == opened,
                  f'{action}: expected menu {"open" if opened else "closed"}')

    def toggle(opened, target=None):
        if target is None:
            button(MENU_BUTTON)
        else:
            alt_shift(target)
        visible(opened, 'Menu button' if target is None else 'Alt+Shift')

    def row_height():
        height, remainder = divmod(gui.GetClientRect(menu)[3] - 2, ROWS)
        check(height > 4 and not remainder, 'unexpected BrisaMenu row geometry')
        return height

    def menu_state(label, dark, meter, restore=True):
        image = shot(label, menu)
        height = row_height()
        # The left gutter has only checkmarks. Skip the separator at row 9.
        for row, expected in ((THEME, dark), (RAM, meter), (RESTORE, restore)):
            top = 1 + row * height
            mark = image.crop((2, top + 1, px(25), top + height))
            checked = any(lo != hi for lo, hi in mark.getextrema())
            check(checked == expected, f'{label}: row {row} checked={checked}, expected {expected}')

    def choose(row):
        height = row_height()
        click(menu, gui.GetClientRect(menu)[2] // 2, 1 + row * height + height // 2)
        visible(False, f'click row {row}')

    def arrow(vk, row):
        key(hwnd, vk)
        height = row_height()
        y = 1 + row * height + height // 2
        flow.wait(lambda: gui.IsWindowVisible(menu) and
                  bench.capture(menu)[0].getpixel((3, y)) == (59, 77, 96), f'highlight row {row}')

    def scroll():
        return user.GetScrollPos(hwnd, c.SB_VERT)

    def viewport(tabs, meter):
        top = px(70 if tabs else 40)
        expected = gui.GetClientRect(hwnd)[3] - top - (px(44) if meter else 0)
        is_home = gui.GetWindowText(hwnd) == 'Home - Brisa'

        def matches():
            _, low, high, page, y, _ = gui.GetScrollInfo(hwnd, c.SB_VERT, c.SIF_RANGE | c.SIF_PAGE | c.SIF_POS)
            # SetScrollInfo clamps nPage to the inclusive range on short Home.
            # The article fixtures must still fill the entire viewport.
            if is_home:
                return low == 0 and high > 0 and y == 0 and page == min(expected, high + 1)
            return page == expected

        flow.wait(matches, f'expected {expected}px viewport with tabs={tabs}, meter={meter}')
        return top

    def dark_page(label, tabs, meter):
        top = viewport(tabs, meter)
        image = shot(label)
        check(image.getpixel((1, 1)) == (41, 43, 46), f'{label}: toolbar is not dark')
        # Check the actual chrome boundary even when the scrollbar is clamped.
        check(image.getpixel((1, top - 1)) == (85, 88, 92) and image.getpixel((1, top)) == (22, 29, 34),
              f'{label}: expected page to start at y={top}')
        check(image.getpixel((1, px(80))) == (22, 29, 34), f'{label}: page is not dark')
        bottom = image.getpixel((1, image.height - px(20)))
        check(bottom == ((38, 38, 38) if meter else (22, 29, 34)), f'{label}: wrong meter area {bottom}')
        return image

    def home():
        flow.wait(lambda: gui.GetWindowText(hwnd) == 'Home - Brisa' and not text(edit), 'blank Home tab')

    def url(name):
        return base + ('/dos?' if name == 'middle' else '/uno?') + name

    def ready(name):
        title = flow.TWO if name == 'middle' else flow.ONE
        expected = args.saved.get(name, 0)
        flow.wait(lambda: gui.GetWindowText(hwnd) == title + ' - Brisa' and text(edit) == url(name)
                  and scroll() == expected, f'{name}: expected {url(name)} at y={expected}')
        report['pages'].append(dict(url=text(edit), title=title, y=scroll()))

    def navigate(name):
        gui.SendMessageTimeout(edit, c.WM_SETTEXT, 0, url(name), c.SMTO_ABORTIFHUNG, 2000)
        key(edit, c.VK_RETURN)
        ready(name)

    def down(name, count):
        for _ in range(count):
            before = scroll()
            key(hwnd, c.VK_NEXT)
            flow.wait(lambda: scroll() > before, f'{name}: Page Down after y={before}')
        args.saved[name] = scroll()

    def tab_x(index):
        width = min(px(204), gui.GetClientRect(hwnd)[2] // len(TABS))
        return index * width + width // 2

    def select(index):
        click(hwnd, tab_x(index), px(55))
        ready(TABS[index])

    def history(code, name):
        button(code)
        ready(name)

    if args.stage == 'disabled':
        home()
        dark_page('empty-session', False, False)
        toggle(True)
        menu_state('settings-only', True, False, False)
        key(hwnd, c.VK_ESCAPE)
        visible(False, 'settings-only startup')
        check(args.hits == args.previous, 'disabled restore loaded an old page')
        return
    if args.stage == 'restart':
        # No command-line URL, address entry or tab selection before this check.
        ready('middle')
        check(args.hits['/dos'] == args.previous['/dos'] + 1 and args.hits['/uno'] == args.previous['/uno'],
              'restart should fetch only the selected tab')
        restored = dark_page('restored', True, False)
        # Include the tab labels and selected stripe; exclude the native EDIT.
        area = restored.crop((0, px(40), restored.width, restored.height))
        check(area.size == args.previous_view.size and not ImageChops.difference(area, args.previous_view).getbbox(),
              'restored strip or scrolled document differs from the previous window')
        toggle(True, hwnd)
        menu_state('restored-menu', True, False)
        key(hwnd, c.VK_ESCAPE)
        visible(False, 'Escape after restart')
        history(flow.BACK, 'back')
        history(flow.FORWARD, 'middle')
        history(flow.FORWARD, 'forward')
        history(flow.BACK, 'middle')
        for index in (0, 2, 1):
            select(index)
            shot(TABS[index])
        toggle(True)
        choose(RESTORE)
        toggle(True)
        menu_state('restore-disabled', True, False, False)
        return

    home()
    navigate('left')
    viewport(False, True)
    light = shot('light')
    link = flow.first_blue(light, px(40))
    check(link and light.getpixel((1, px(80))) == (255, 255, 255), 'expected light article with a link')
    toggle(True, hwnd)
    menu_state('light-menu', False, True)
    shot('menu-open')
    toggle(False, hwnd)
    toggle(True)
    toggle(False)
    toggle(True, edit)
    key(edit, c.VK_ESCAPE)
    visible(False, 'Escape in EDIT')

    # Dismiss over an actual link: the first outside click must be consumed.
    toggle(True)
    check(link[0] < gui.ScreenToClient(hwnd, gui.GetWindowRect(menu)[:2])[0], 'link under popup')
    click(hwnd, *link)
    visible(False, 'outside click on document')
    toggle(True)
    check(text(edit) == url('left') and not args.hits['/dos'], 'outside click followed the link')
    click(edit, px(10), px(10))
    visible(False, 'outside click in address field')
    tid = proc.GetWindowThreadProcessId(hwnd)[0]
    info = GUIThreadInfo(size=ct.sizeof(GUIThreadInfo))
    flow.wait(lambda: user.GetGUIThreadInfo(tid, ct.byref(info)) and info.focus == edit,
              'outside click did not focus the address field')
    toggle(True, edit)
    choose(THEME)
    dark_page('dark', False, True)
    toggle(True)
    menu_state('dark-menu', True, True)
    choose(RAM)
    dark_page('hidden-meter', False, False)
    down('left', 2)

    toggle(True)
    menu_state('hidden-meter-menu', True, False)
    arrow(c.VK_DOWN, 0)
    arrow(c.VK_DOWN, 1)
    arrow(c.VK_UP, 0)
    shot('new-tab', menu)
    check(scroll() == args.saved['left'], 'menu arrows scrolled the document')
    key(hwnd, c.VK_RETURN)
    visible(False, 'Enter on New tab')
    home()
    navigate('back')
    down('back', 3)
    navigate('middle')
    down('middle', 1)
    navigate('forward')
    down('forward', 4)
    history(flow.BACK, 'middle')
    button(PLUS)
    home()
    navigate('right')
    down('right', 5)
    draft = 'unsent draft: café 42'
    gui.SendMessage(edit, c.WM_SETTEXT, 0, draft)
    select(1)
    click(hwnd, tab_x(2), px(55))
    flow.wait(lambda: text(edit) == draft and scroll() == args.saved['right'] and
              gui.GetWindowText(hwnd) == flow.ONE + ' - Brisa', 'unsent address lost on tab switch')
    report['draft_restored'] = True
    select(1)
    check(len(set(args.saved.values())) == 5, 'expected five distinct scroll positions')
    image = dark_page('before-close', True, False)
    check(image.getpixel((tab_x(1), px(40))) == (126, 184, 234), 'middle tab is not highlighted')
    args.previous_view = image.crop((0, px(40), image.width, image.height))


def run(args, report):
    hits = report['hits']
    with TemporaryDirectory(prefix='BrisaWindow-') as tmp, flow.site(hits) as base:
        profile = Path(tmp) / 'profile'
        profile.mkdir()

        # Keep flow.run's PID/desktop checks, job, watchdog and normal WM_CLOSE.
        # Pass --profile last (also overrides suite.py's BRISA_PRIVATE).
        def command(argv):
            return subprocess.list2cmdline([*argv, '--profile', profile])

        cfg = argparse.Namespace(exe=args.exe, cycles=0, hits=hits, saved=report['scroll_px'])
        with patch.object(flow, 'subprocess', SimpleNamespace(list2cmdline=command)):
            for stage in ('first', 'restart', 'disabled'):
                cfg.out = args.out / stage
                cfg.out.mkdir(parents=True, exist_ok=True)
                cfg.stage = stage
                cfg.previous = hits.copy()
                launch = report[stage] = dict(errors=[])
                # Separate fallback locations protect the real profile and
                # prevent a build ignoring --profile from passing the test.
                local = Path(tmp) / stage
                local.mkdir()
                with patch.dict(os.environ, LOCALAPPDATA=str(local)), \
                        (cfg.out / 'external.csv').open('w', newline='', encoding='ascii') as f:
                    writer = csv.writer(f)
                    writer.writerow(bench.EXTERNAL)
                    flow.run(cfg, base, launch, writer, scenario=window)
                check(not launch['errors'], f"{stage}: {launch['errors']}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--exe', type=Path, default=Path('dist/brisa.exe'))
    parser.add_argument('--out', type=Path, default=Path('results/window'))
    args = parser.parse_args()
    args.exe, args.out = args.exe.resolve(), args.out.resolve()
    args.out.mkdir(parents=True, exist_ok=True)
    user.SetProcessDpiAwarenessContext(ct.c_void_p(-4))
    report = dict(exe=str(args.exe), hits=Counter(), scroll_px={}, errors=[])
    try:
        run(args, report)
    except Exception as exc:
        report['errors'].append(f'{type(exc).__name__}: {exc}')
    report['ok'] = not report['errors']
    summary = json.dumps(report, indent=2)
    (args.out / 'summary.json').write_text(summary + '\n', encoding='utf-8')
    print(summary)
    return int(not report['ok'])


if __name__ == '__main__':
    raise SystemExit(main())
