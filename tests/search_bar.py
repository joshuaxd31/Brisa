"""python -B tests/search_bar.py --exe dist/brisa.exe --out results/search-bar

Live searches on flow.run's private desktop. Only send messages to Brisa.
"""
import argparse
import csv
import ctypes as ct
import hashlib
import json
from pathlib import Path
import re

from PIL import Image, ImageChops
import win32api
import win32con as c
import win32gui as gui

import bench
from controls import check, text, user
import flow
import reading
import youtube


WEB = 'https://lite.duckduckgo.com/lite/?q=python%20tutorial'
TUTORIAL = 'The Python Tutorial'
VIDEOS = 'https://www.youtube.com/results?search_query=big%20buck%20bunny'
FIELD = (229, 239, 244)


def page_color_bounds(image, dpi, color):
    # Exclude the toolbar and meter, but return client coordinates for clicks.
    top = (40 * dpi + 48) // 96
    page = image.crop((0, top, image.width, image.height - (44 * dpi + 48) // 96))
    red, green, blue = ImageChops.difference(page, Image.new('RGB', page.size, color)).split()
    diff = ImageChops.lighter(red, ImageChops.lighter(green, blue))
    bounds = diff.point(lambda v: 0 if v else 255).getbbox()
    if bounds:
        x, y, right, bottom = bounds
        return x, top + y, right, top + bottom


def search_field(hwnd, image, dpi, label):
    # FIELD is painted by layout.c, not a native EDIT or a searchable text run.
    def px(n):
        return (n * dpi + 48) // 96

    bounds = page_color_bounds(image, dpi, FIELD)
    check(bounds, f'missing search field: {label}')
    x, y, right, bottom = bounds
    width, height = right - x, bottom - y
    check((width, height) == (px(410), px(33)), f'unexpected FIELD bounds: {bounds}')

    # Compare the placeholder with the same GDI rendering at the window DPI.
    # All reference pixels are drawn into an off-screen compatible bitmap.
    spec = gui.LOGFONT()
    spec.lfFaceName, spec.lfHeight, spec.lfWeight = 'Segoe UI', -px(17), c.FW_NORMAL
    spec.lfCharSet, spec.lfQuality = c.DEFAULT_CHARSET, c.CLEARTYPE_QUALITY
    src = gui.GetDC(hwnd)
    dc = gui.CreateCompatibleDC(src)
    bitmap = gui.CreateCompatibleBitmap(src, width, height)
    font = gui.CreateFontIndirect(spec)
    brush = gui.CreateSolidBrush(win32api.RGB(*FIELD))
    try:
        gui.SelectObject(dc, bitmap)
        gui.SelectObject(dc, font)
        gui.FillRect(dc, (0, 0, width, height), brush)
        gui.SetBkMode(dc, c.TRANSPARENT)
        gui.SetTextColor(dc, win32api.RGB(10, 80, 130))
        gui.DrawTextW(dc, label, -1, (px(9), 0, width, height),
                      c.DT_SINGLELINE | c.DT_VCENTER | c.DT_END_ELLIPSIS | c.DT_NOPREFIX)
        pixels = image.load()
        check(all(gui.GetPixel(dc, i, j) == win32api.RGB(*pixels[x + i, y + j])
                   for j in range(height) for i in range(width)), f'expected placeholder {label}')
    finally:
        gui.DeleteDC(dc)
        gui.DeleteObject(brush)
        gui.DeleteObject(font)
        gui.DeleteObject(bitmap)
        gui.ReleaseDC(hwnd, src)
    return x + px(64), y + height // 2


def browse(hwnd, handle, args, base, report):
    edit = flow.wait(lambda: flow.toolbar_edit(hwnd), 'address EDIT')
    go = gui.GetDlgItem(hwnd, flow.GO)
    dpi = report['dpi'] = user.GetDpiForWindow(ct.c_void_p(hwnd))
    log = args.out / 'internal.csv'

    def send(target, msg, w, l=1):
        gui.SendMessageTimeout(target, msg, w, l, c.SMTO_ABORTIFHUNG, 2500)

    def enter(value, home=False):
        for i, char in enumerate(value):
            send(hwnd if home and not i else edit, c.WM_CHAR, ord(char))
        check(text(edit) == value, f'wrong input: {text(edit)!r}, expected {value!r}')
        send(edit, c.WM_KEYDOWN, c.VK_RETURN)

    def click(point):
        x, y = point
        pos = x | (y << 16)
        send(hwnd, c.WM_LBUTTONDOWN, c.MK_LBUTTON, pos)
        send(hwnd, c.WM_LBUTTONUP, 0, pos)

    def shot(label):
        image, method = bench.capture(hwnd)
        image.save(args.out / (label + '.png'), compress_level=2)
        report['screenshots'][label] = dict(method=method, title=gui.GetWindowText(hwnd), bar=text(edit))
        return image

    def ready(label, expected_url, expected_title, phase=3):
        first = None

        def loaded():
            nonlocal first
            row = reading.latest(log)
            title = gui.GetWindowText(hwnd)
            if title == 'Error - Brisa' or (row and row['phase'] == 4):
                raise RuntimeError(f'{label}: error loading {text(edit)}')
            if (not row or row['phase'] != phase or not re.fullmatch(expected_url, text(edit))
                    or not re.fullmatch(expected_title + ' - Brisa', title) or text(go) != 'Go'):
                first = None
                return False
            # Require another meter tick after the title and URL both match.
            if first is None:
                first = row['ms']
            return row['ms'] > first

        flow.wait(loaded, f'{label}: expected {expected_title} at {expected_url}', 18)
        return shot(label)

    def address(value):
        # A real first click must replace, not splice text into, the old URL.
        send(edit, c.WM_LBUTTONDOWN, c.MK_LBUTTON, 16 | (10 << 16))
        send(edit, c.WM_LBUTTONUP, 0, 16 | (10 << 16))
        enter(value)

    def tutorial_match(label):
        bounds = page_color_bounds(shot(label), dpi, (255, 227, 124))
        check(bounds, f'{label}: no rendered match for {TUTORIAL!r}')
        return bounds

    try:
        ready('inicio', '', 'Home', phase=0)
        enter('python tutorial', home=True)
        ready('web', re.escape(WEB), '.*DuckDuckGo.*')
        web_title = gui.GetWindowText(hwnd).removesuffix(' - Brisa')

        send(hwnd, c.WM_KEYDOWN, c.VK_F3)
        check(text(go) == 'Search' and not text(edit), 'F3 did not enter Find mode')
        enter(TUTORIAL)
        left, top, right, bottom = tutorial_match('find')
        send(edit, c.WM_KEYDOWN, c.VK_ESCAPE)
        check(text(go) == 'Go' and text(edit) == WEB, 'Find did not restore the search URL')
        point = flow.first_blue(shot('link'), top)
        check(point and left <= point[0] < right and top <= point[1] < bottom,
              'no visible link at the tutorial match')
        report['tutorial_click'] = point
        click(point)
        ready('docs', r'https://docs\.python\.org/3(?:\.\d+)?/tutorial/(?:index\.html)?', TUTORIAL + '.*')
        # F3 repeats the retained query even when the docs stylesheet changes link colors.
        docs_url = text(edit)
        send(hwnd, c.WM_KEYDOWN, c.VK_F3)
        tutorial_match('docs-find')
        check(text(go) == 'Go' and text(edit) == docs_url, 'F3 did not repeat the retained search')
        send(hwnd, c.WM_KEYDOWN, c.VK_ESCAPE)

        back = gui.GetDlgItem(hwnd, flow.BACK)
        check(gui.IsWindowEnabled(back), 'Back is disabled')
        send(back, c.BM_CLICK, 0, 0)
        restored = ready('back', re.escape(WEB), re.escape(web_title))
        check(flow.first_blue(restored, top), 'no links after Back')
        send(hwnd, c.WM_KEYDOWN, c.VK_HOME)
        click(search_field(hwnd, shot('top'), dpi, 'Search the web'))
        check(text(go) == 'Search' and not text(edit), 'web form was not activated')
        enter('cómo preparar café')
        spanish = ready('spanish', re.escape('https://lite.duckduckgo.com/lite/?q=c%C3%B3mo%20preparar%20caf%C3%A9'),
                        'cómo preparar café at DuckDuckGo')
        check(flow.first_blue(spanish, round(130 * dpi / 96)), 'missing Spanish search results')

        address('youtube.com')
        landing = ready('youtube', r'https://(?:www\.)?youtube\.com/?', 'YouTube · Search')
        point = report['field_click'] = search_field(hwnd, landing, dpi, 'Search videos')
        click(point)
        check(text(go) == 'Search' and not text(edit), 'click did not activate the YouTube form')
        shot('form')
        enter('big buck bunny')
        results = ready('results', re.escape(VIDEOS), 'YouTube · Results')
        # Wrapped titles may produce several blue lines. Each new result has
        # a 90-DIP thumbnail between its title and the preceding title.
        points = report['video_links'] = []
        previous = None
        for x, y in youtube.result_points(results, dpi):
            if previous is None or y - previous >= (90 * dpi + 48) // 96:
                points.append((x, y))
            previous = y
        check(len(points) >= 2, 'expected at least two visible YouTube result links')
        address('youtube')
        ready('keyword', r'https://www\.youtube\.com/', 'YouTube · Search')
        enter('documentales del océano', home=True)
        ocean = ready('typed', re.escape('https://www.youtube.com/results?search_query=documentales%20del%20oc%C3%A9ano'),
                      'YouTube · Results')
        check(next(youtube.result_points(ocean, dpi), None), 'missing YouTube links after typing on landing page')
        address('https://m.youtube.com/results?search_query=big+buck+bunny#top')
        mobile = ready('mobile', re.escape('https://www.youtube.com/results?search_query=big+buck+bunny'),
                       'YouTube · Results')
        check(next(youtube.result_points(mobile, dpi), None), 'missing mobile YouTube search results')
        address('https://www.youtube.com/feed/subscriptions')
        section = ready('section', re.escape('https://www.youtube.com/feed/subscriptions'), 'YouTube · Search')
        search_field(hwnd, section, dpi, 'Search videos')
    except Exception:
        try:
            shot('failure')
        except Exception as exc:
            report['errors'].append(f'failure capture: {exc}')
        raise


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--exe', type=Path, default=Path('dist/brisa.exe'))
    parser.add_argument('--out', type=Path, required=True)
    args = parser.parse_args()
    args.exe, args.out = args.exe.resolve(), args.out.resolve()
    args.cycles = 8  # flow.run deadline for the web and video searches
    args.out.mkdir(parents=True, exist_ok=True)
    user.SetProcessDpiAwarenessContext(ct.c_void_p(-4))
    report = dict(exe=str(args.exe), exe_sha256=hashlib.sha256(args.exe.read_bytes()).hexdigest(), screenshots={}, errors=[])
    try:
        (args.out / 'internal.csv').unlink(missing_ok=True)
        with (args.out / 'external.csv').open('w', newline='', encoding='ascii') as f:
            writer = csv.writer(f)
            writer.writerow(bench.EXTERNAL)
            flow.run(args, None, report, writer, scenario=browse)
    except Exception as exc:
        report['errors'].append(f'{type(exc).__name__}: {exc}')
    report['ok'] = not report['errors'] and len(report.get('video_links', [])) >= 2
    summary = json.dumps(report, indent=2)
    (args.out / 'summary.json').write_text(summary + '\n', encoding='utf-8')
    print(summary)
    return 0 if report['ok'] else 1


if __name__ == '__main__':
    raise SystemExit(main())
