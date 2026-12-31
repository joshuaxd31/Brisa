"""python -B tests/pagination.py --exe dist/brisa.exe --out results/pagination

Live searches on flow.run's private desktop. Only the web pager is clicked;
the YouTube test scrolls the results list and never follows a video link.
"""
import argparse
import csv
import ctypes as ct
from hashlib import sha256
import json
import os
from pathlib import Path
from time import monotonic
from urllib.parse import parse_qs, urlsplit

from PIL import ImageChops
import win32con as c
import win32gui as gui

import bench
from controls import check, text, user
import flow
from youtube import send


WEB = 'python tutorial'
YT = 'https://www.youtube.com/results?search_query=minecraft'


def spans(projection, gap):
    """Group ink separated by less than gap blank pixels, with exclusive ends."""
    start = end = None
    for i, ink in enumerate(projection):
        if ink:
            if end is not None and i - end >= gap:
                yield start, end
                start = None
            if start is None:
                start = i
            end = i + 1
    if start is not None:
        yield start, end


def blue(image, max_red=19):
    # layout.c paints links RGB(1,87,174).
    r, g, b = image.split()
    ink = ImageChops.darker(r.point(lambda v: 255 if v <= max_red else 0),
                            g.point(lambda v: 255 if 80 <= v <= 94 else 0))
    return ImageChops.darker(ink, b.point(lambda v: 255 if 168 <= v <= 206 else 0))


def pager(page, current, label, px):
    # The last table sits above layout.c's 45-DIP document padding. Its cells
    # have three spaces between them. Include the disabled and current cells
    # when locating columns, then require actual blue ink in the clicked cell.
    top = page.height - px(95)
    strip = page.crop((0, top, page.width, page.height - px(40)))
    ink = strip.getchannel('G').point(lambda v: 255 if v < 190 else 0)
    lines = list(spans(ink.getprojection()[1], px(5)))
    check(lines, 'missing bottom pager')
    y, bottom = lines[-1]
    columns = list(spans(ink.crop((0, y, page.width, bottom)).getprojection()[0], px(8)))
    numbers = [1, 2, 3] if current == 1 else [current - 1, current, current + 1]
    if len(columns) == 4:
        numbers.pop()  # No two-page jump, or the last page of results.
    labels = ['Previous', *numbers, 'Next']
    check(len(columns) == len(labels) and columns[0][1] - columns[0][0] > px(40)
          and columns[-1][1] - columns[-1][0] > px(22)
          and all(b - a < px(16) for a, b in columns[1:-1]), f'unexpected pager: {columns}')
    links = blue(strip)

    def cell(name):
        left, right = columns[labels.index(name)]
        return left, y, right, bottom

    check(not links.crop(cell(current)).getbbox(), f'page {current} marked as a link')
    check(label in labels and links.crop(cell(label)).getbbox(), f'missing pager link {label}')
    left, _, right, _ = cell(label)
    return (left + right) // 2, px(40) + top + (y + bottom) // 2


def title_ink(page, px):
    # Thumbnails are centered and 120 DIPs wide. Fingerprint only the left
    # part of blue title text, independent of image decoding and scroll Y.
    # ClearType edges of the search field (red=10) can resemble a third title.
    return blue(page.crop((0, 0, page.width // 2 - px(62), page.height)), max_red=9)


def row_hashes(ink, px):
    rows = []
    for top, bottom in spans(ink.getprojection()[1], px(48)):
        if top < px(3) or bottom > ink.height - px(3) or bottom - top < px(7):
            continue
        row = ink.crop((0, top, ink.width, bottom))
        rows.append(sha256(row.tobytes()).hexdigest())
    return rows


def title_rows(page, px):
    rows = row_hashes(title_ink(page, px), px)
    check(len(set(rows)) >= 2, 'expected at least two distinct visible YouTube titles')
    return rows


def browse(hwnd, handle, args, base, report):
    edit = flow.wait(lambda: flow.toolbar_edit(hwnd), 'address EDIT')
    dpi = report['dpi'] = user.GetDpiForWindow(ct.c_void_p(hwnd))
    meter = args.out / 'internal.csv'

    def px(n):
        return (n * dpi + 48) // 96

    def scroll():
        _, _, maximum, view, y, _ = gui.GetScrollInfo(hwnd, c.SB_VERT, c.SIF_RANGE | c.SIF_PAGE | c.SIF_POS)
        limit = max(0, maximum + 1 - view)
        return dict(y=y, view=view, limit=limit, remaining=limit - y)

    def shot(label):
        # These messages describe the main document, not a continuation POST.
        info = report['screenshots'][label] = dict(
            title=gui.GetWindowText(hwnd), url=text(edit), phase=bench.latest_phase(meter), **scroll(),
            http_status=gui.SendMessage(hwnd, c.WM_APP + 43, 0, 0),
            document_state=gui.SendMessage(hwnd, c.WM_APP + 44, 0, 0),
            from_memory=bool(gui.SendMessage(hwnd, c.WM_APP + 45, 0, 0)))
        image, info['method'] = bench.capture(hwnd, client_repaint=True)
        path = args.out / (label + '.png')
        image.save(path, compress_level=2)
        info['png_sha256'] = sha256(path.read_bytes()).hexdigest()
        page = image.crop((0, px(40), image.width, image.height - px(44)))
        if info['url'] == YT:
            ink = title_ink(page, px)
            info['rows'] = row_hashes(ink, px)
            info['title_ink_sha256'] = sha256(ink.tobytes()).hexdigest()
        return page

    def ready(title, phase=3):
        def loaded():
            actual = gui.GetWindowText(hwnd)
            if actual == 'Error - Brisa':
                raise RuntimeError(f'load failed: {text(edit)}')
            return title in actual and bench.latest_phase(meter) == phase

        flow.wait(loaded, f'expected {title} in phase {phase}', 25)
        check(not gui.FindWindowEx(hwnd, 0, 'BrisaMedia', None), 'unexpected media player')

    def home():
        send(hwnd, c.WM_COMMAND, flow.HOME)
        ready('Home - Brisa', 0)
        check(not text(edit), 'Home retained the address')

    def search(query):
        for i, char in enumerate(query):
            send(edit if i else hwnd, c.WM_CHAR, ord(char), 1)
        check(text(edit) == query, f'address input mismatch: {text(edit)!r}')
        send(edit, c.WM_KEYDOWN, c.VK_RETURN, 1)

    def web_page(name):
        page = shot(name)
        # A verification page can keep the results URL and even restore the
        # saved scroll position on Back. Check the main document on every visit.
        info = report['screenshots'][name]
        status, state = info['http_status'], info['document_state']
        check(status == 200 and state == 0 and WEB in info['title'].casefold(),
              f"{name}: expected search results, got HTTP {status}, document state {state}, title {info['title']!r}")
        return page

    def web():
        search(WEB)
        pages = report['web'] = []
        for number, link in ((1, 2), (2, 3), (3, 'Previous'), (2, None)):
            ready('DuckDuckGo')
            url = text(edit)
            parsed = urlsplit(url)
            params = parse_qs(parsed.query)
            offset = {1: 0, 2: 10, 3: 25}[number]
            check((parsed.scheme, parsed.netloc, parsed.path) == ('https', 'lite.duckduckgo.com', '/lite/')
                  and params.get('q') == [WEB] and params.get('s', ['0']) == [str(offset)],
                  f'wrong page {number}: {url}')
            name = f'web-{number}' if link else 'web-previous'
            page = web_page(name)
            state = scroll()
            check(state['y'] == 0 and state['limit'] > 0, f'{name}: expected scrollable page at top')
            results = blue(page.crop((0, px(100), page.width, page.height)))
            check(results.getbbox(), f'{name}: no visible result links')
            record = dict(page=number, url=url, offset=offset, results_sha256=sha256(results.tobytes()).hexdigest())
            if link:
                check(all(p['url'] != url and p['results_sha256'] != record['results_sha256'] for p in pages),
                      f'{name}: repeated URL or rendered results')
            pages.append(record)
            if not link:
                check(report['screenshots'][name]['from_memory'], 'Previous did not use the recent results')
                check(url == pages[1]['url'] and record['results_sha256'] == pages[1]['results_sha256'],
                      'cached page 2 changed')
                break
            send(hwnd, c.WM_KEYDOWN, c.VK_END, 1)
            record['bottom'] = scroll()
            check(record['bottom']['y'] == state['limit'], f'{name}: End missed the bottom')
            x, y = pager(shot(name + '-bottom'), number, link, px)
            record.update(clicked=link, point=[x, y])
            send(hwnd, c.WM_LBUTTONDOWN, c.MK_LBUTTON, x | (y << 16))
            send(hwnd, c.WM_LBUTTONUP, 0, x | (y << 16))
            check(text(edit) != url, f'{name}: click on {link} did not navigate')

        send(hwnd, c.WM_COMMAND, flow.BACK)
        ready('DuckDuckGo')
        web_page('web-back')
        check(report['screenshots']['web-back']['from_memory'], 'Back did not use the recent results')
        saved = pages[2]['bottom']['y']
        restored = scroll()
        check(text(edit) == pages[2]['url'] and restored['y'] == min(saved, restored['limit']) > 0,
              f'Back did not restore page 3 at {saved}: {restored}')

    def videos():
        search('!yt minecraft')
        ready('YouTube · Results')
        initial = report['youtube_initial'] = dict(first=scroll())
        check(text(edit) == YT and initial['first']['y'] == 0, 'wrong initial YouTube search')
        status = gui.SendMessage(hwnd, c.WM_APP + 43, 0, 0)
        check(status == 200, f'YouTube search returned HTTP {status}')
        # schedule() requests more at y=0 only while the list fits. Wait for
        # that request without sending End (which can retry a failed batch).
        # Even a single pixel of overflow is enough to start the real test.
        start = monotonic()
        if not initial['first']['limit']:
            shot('youtube-short')

        def scrollable():
            state = scroll()
            check(state['y'] == 0 and text(edit) == YT, 'initial continuation left the top of the results')
            return state if state['limit'] > 0 else None

        try:
            initial['scrollable'] = flow.wait(scrollable, 'initial YouTube results never became scrollable', 25)
        finally:
            initial['wait_ms'] = round((monotonic() - start) * 1000)

        def titles(label):
            shot(label)
            info = report['screenshots'][label]
            # recall_feed() rebuilds the list synchronously after reset_content
            # cleared the HTTP status. Only DDG sets the document recalled bit.
            expected = 0 if label == 'youtube-back' else 200
            check(info['url'] == YT and info['http_status'] == expected and info['document_state'] == 0,
                  f'{label}: unexpected results document or refetch')
            check(len(set(info['rows'])) >= 2, f'{label}: expected at least two distinct visible titles')
            return info

        seen = set(titles('youtube-top')['rows'])
        batches = report['continuations'] = []
        for i in range(1, 4):
            before = scroll()
            batch = dict(before=before)
            batches.append(batch)
            check(before['limit'] > before['y'], f'no scrollable results before End {i}: {before}')
            send(hwnd, c.WM_KEYDOWN, c.VK_END, 1)
            end = batch['end'] = scroll()
            check(end['y'] == before['limit'], f'End {i} missed the old limit: {before} -> {end}')
            anchor = titles(f'youtube-end-{i}')

            def extended():
                now = scroll()
                return now if now['remaining'] >= now['view'] and now['limit'] > before['limit'] else None

            more = batch['extended'] = flow.wait(extended, f'no automatic continuation {i}', 25)
            check(more['y'] == end['y'] and more['remaining'] > 0, f'continuation {i} moved the viewport')
            appended = titles(f'youtube-extended-{i}')
            check(anchor['title_ink_sha256'] == appended['title_ink_sha256'],
                  f'continuation {i} moved or replaced the visible titles')
            # Cross the former end before comparing rows. At the old End the
            # previous titles should still be anchored in the same position.
            send(hwnd, c.WM_KEYDOWN, c.VK_NEXT, 1)
            batch['visible'] = scroll()
            check(batch['visible']['y'] > before['limit'] and text(edit) == YT, 'left the results list')
            rows = batch['rows'] = titles(f'youtube-{i}')['rows']
            batch['new_rows'] = len(set(rows) - seen)
            check(batch['new_rows'] >= 2, f'continuation {i} repeated earlier rows')
            seen.update(rows)

        saved = scroll()
        home()
        shot('youtube-home')
        send(hwnd, c.WM_COMMAND, flow.BACK)
        ready('YouTube · Results')
        restored = scroll()
        report['youtube_back'] = dict(saved=saved, restored=restored)
        rows = titles('youtube-back')['rows']
        check(text(edit) == YT and restored == saved and rows == batches[-1]['rows'],
              'Home then Back lost the expanded results, scroll position or visible titles')

    ready('Home - Brisa', 0)
    for name, test, skip in (('web', web, args.youtube_only), ('youtube', videos, args.web_only)):
        if skip:
            continue
        try:
            if name == 'youtube' and not args.youtube_only:
                home()
            test()
        except Exception as exc:
            report['errors'].append(f'{name}: {type(exc).__name__}: {exc}')
            try:
                shot(name + '-failure')
            except Exception as capture_error:
                report['errors'].append(f'{name}: failure capture: {capture_error}')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--exe', type=Path, default=Path('dist/brisa.exe'))
    parser.add_argument('--out', type=Path, required=True)
    modes = parser.add_mutually_exclusive_group()
    modes.add_argument('--web-only', action='store_true')
    modes.add_argument('--youtube-only', action='store_true')
    args = parser.parse_args()
    args.exe, args.out = args.exe.resolve(), args.out.resolve()
    args.cycles = 60  # flow.run deadline for multiple live requests.
    args.out.mkdir(parents=True, exist_ok=False)
    os.environ['BRISA_PRIVATE'] = '1'
    user.SetProcessDpiAwarenessContext(ct.c_void_p(-4))
    report = dict(exe=str(args.exe), screenshots={}, errors=[])
    try:
        report['exe_sha256'] = sha256(args.exe.read_bytes()).hexdigest()
        with (args.out / 'external.csv').open('w', newline='', encoding='ascii') as f:
            writer = csv.writer(f)
            writer.writerow(bench.EXTERNAL)
            flow.run(args, None, report, writer, scenario=browse)
    except Exception as exc:
        report['errors'].append(f'{type(exc).__name__}: {exc}')
    report['ok'] = not report['errors']
    summary = json.dumps(report, indent=2)
    (args.out / 'summary.json').write_text(summary + '\n', encoding='utf-8')
    print(summary)
    return int(not report['ok'])


if __name__ == '__main__':
    raise SystemExit(main())
