"""python -B tests/sites.py --exe dist/brisa.exe --out results/sites

One public URL per private Brisa process. Only the browser contacts the sites.
The exit code covers the harness and process lifetime; inspect sites[].outcome
and the screenshots for live results. A nonblank viewport cannot prove fidelity.
"""
import argparse
from collections import Counter
import csv
import ctypes as ct
from datetime import datetime, timezone
from hashlib import sha256
import json
import os
from pathlib import Path
import re
from time import monotonic, sleep
from urllib.parse import urlsplit

from PIL import Image, ImageChops, ImageDraw, ImageFont, ImageStat
import win32con as c
import win32gui as gui
import win32process as proc
import win32api

import bench
from controls import check, text
import flow
import reading
from search_bar import page_color_bounds


# Title markers are a positive check before scrolling. Never follow links,
# submit page forms, play media or retry a challenge.
SITES = {
    '4chan': ('https://4chan.org/', '4chan'),
    'facebook': ('https://www.facebook.com/', 'facebook'),
    'wikipedia': ('https://es.wikipedia.org/wiki/Tierra', 'tierra'),
    'youtube': ('https://www.youtube.com/results?search_query=space', 'youtube · results'),
    'google': ('https://www.google.com/', 'google'),
    'github': ('https://github.com/', 'github'),
    'reddit': ('https://www.reddit.com/', 'reddit'),
    'microsoft': ('https://www.microsoft.com/', 'microsoft'),
    'python': ('https://www.python.org/', 'python.org'),
    'hackernews': ('https://news.ycombinator.com/', 'hacker news'),
    'duckduckgo': ('https://lite.duckduckgo.com/lite/', 'duckduckgo'),
}
COMMUNITIES = {
    'technology': ('https://boards.4chan.org/g/', 'technology'),
    'science': ('https://boards.4chan.org/sci/', 'science'),
    'programming': ('https://www.reddit.com/r/programming/', 'programming'),
    'post': ('https://www.reddit.com/r/reddit/comments/tqbf9w/bringing_back_rplace/', 'bringing back'),
    'classic': ('https://old.reddit.com/r/programming/', 'programming'),
}
# Each page must also yield a visible Find highlight within the rendered body.
GENERAL = {
    'mdn': ('https://developer.mozilla.org/en-US/docs/Web/HTML', 'html', 'hypertext markup language'),
    'rust': ('https://doc.rust-lang.org/book/', 'rust', 'programming language'),
    'go': ('https://go.dev/doc/', 'go', 'getting started'),
    'w3c': ('https://www.w3.org/', 'w3c', 'standards'),
    'wikipedia-en': ('https://en.wikipedia.org/wiki/Moon', 'moon', 'earth'),
    'nasa': ('https://www.nasa.gov/', 'nasa', 'missions'),
    'bbc': ('https://www.bbc.com/news', 'bbc', 'world'),
    'guardian': ('https://www.theguardian.com/international', 'guardian', 'world'),
    'gnu': ('https://www.gnu.org/', 'gnu', 'free software'),
    'kernel': ('https://www.kernel.org/', 'linux', 'stable'),
    'debian': ('https://www.debian.org/', 'debian', 'software'),
    'gutenberg': ('https://www.gutenberg.org/', 'gutenberg', 'ebooks'),
    'archive': ('https://archive.org/', 'internet archive', 'books'),
    'openstreetmap': ('https://www.openstreetmap.org/', 'openstreetmap', 'map'),
    'stackoverflow': ('https://stackoverflow.com/questions', 'questions', 'newest'),
}
LOAD_SECONDS, SETTLE_MS = 20, 1250
EMPTY_MESSAGE = 'This page has no displayable content.'


def empty_message(gray, background, dpi):
    # doc.c:finish_html can emit a heading and this sentence even on HTTP 200.
    # Match only the last ink line, using Brisa's default 17px Segoe UI face.
    # Downsampling tolerates the different antialiasing in GDI and Pillow.
    ink = gray.point(lambda v: 255 if abs(v - background) >= 80 else 0)
    rows = bytes(ink.getprojection()[1]).rstrip(b'\0')
    if not rows:
        return False
    line = ink.crop((0, rows.rfind(b'\0') + 1, ink.width, len(rows)))
    line = line.crop(line.getbbox())
    font = ImageFont.truetype('segoeui.ttf', (17*dpi+48)//96)
    stamp = font.getmask(EMPTY_MESSAGE, mode='L')
    ref = Image.frombytes('L', stamp.size, bytes(stamp)).point(lambda v: 255 if v >= 80 else 0)
    ref = ref.crop(ref.getbbox())
    if abs(line.width - ref.width) > 5 or abs(line.height - ref.height) > 2:
        return False
    diff = ImageChops.difference(line.resize((144, 8)), ref.resize((144, 8)))
    return ImageStat.Stat(diff).mean[0] < 28


def outcome(site):
    phase, status = site['phase'], site['http_status']
    if phase not in (3, 4):
        return 'timeout'
    if site.get('document_state') == 2:
        return 'protected'
    if status >= 400:
        return 'http_error'
    if phase == 4:
        return 'page_error'
    if site.get('placeholder') or site.get('document_state') == 1:
        return 'no_content'
    title = site['title'].removesuffix(' - Brisa').casefold()
    if re.search(r'verif|captcha|challenge|just a moment|unusual traffic|access denied|'
                 r'blocked|security check|are you|robot|cloudflare|checking your browser', title):
        return 'protected'
    expected = urlsplit(site['url'])
    actual = urlsplit(site['address'])
    if (actual.hostname in ('www.reddit.com', 'old.reddit.com', 'reddit.com') and
            actual.path.rstrip('/') in ('/login', '/account/login')):
        return 'login'
    path_ok = actual.path.rstrip('/') == expected.path.rstrip('/')
    if site['name'] == 'microsoft' and re.fullmatch('/[a-z]{2}-[a-z]{2}/?', actual.path, re.I):
        path_ok = True
    if (status != 200 or actual.scheme != 'https' or not path_ok or actual.query != expected.query
            or actual.netloc.removeprefix('www.') != expected.netloc.removeprefix('www.')
             or title.startswith('https:') or (SITES | COMMUNITIES | GENERAL)[site['name']][1] not in title):
        return 'unrecognized'
    return 'ready' if site['visible_content'] else 'blank'


def inspect_document(site, document, dpi):
    gray = document.convert('L')
    histogram = gray.histogram()
    background = max(range(256), key=histogram.__getitem__)
    ink = sum(count for v, count in enumerate(histogram) if abs(v - background) >= 32)
    empty = site['phase'] == 3 and not site['images'] and empty_message(gray, background, dpi)
    site.update(dpi=dpi, ink_pixels=ink, placeholder=EMPTY_MESSAGE if empty else None,
                visible_content=site['phase'] == 3 and ink >= 100 and not empty)
    site['outcome'] = outcome(site)


def modules(handle):
    # DLLs can disappear between enumeration and name lookup. An unavailable
    # snapshot is distinct from an observed absence, especially for short-lived JS.
    try:
        names = {Path(proc.GetModuleFileNameEx(handle, m)).name.lower()
                 for m in proc.EnumProcessModules(handle)}
        return sorted(n for n in names if n.startswith('brisa-') and n.endswith('.dll'))
    except proc.error:
        return None


def browse(hwnd, handle, args, url, site):
    site['pid'] = proc.GetWindowThreadProcessId(hwnd)[1]
    edit = flow.wait(lambda: flow.toolbar_edit(hwnd), 'address EDIT')
    check(proc.GetWindowThreadProcessId(edit)[1] == site['pid'], 'foreign address control')
    meter = args.out / 'internal.csv'
    flow.wait(lambda: gui.GetWindowText(hwnd) == 'Home - Brisa' and bench.latest_phase(meter) == 0,
              'private Home and initial CSV sample')
    gui.SendMessage(edit, c.WM_SETTEXT, 0, url)
    check(text(edit) == url, 'address input changed')
    def cpu():
        times = proc.GetProcessTimes(handle)
        return times['KernelTime'] + times['UserTime']
    baseline = cpu()
    start = monotonic()
    gui.SendMessageTimeout(edit, c.WM_KEYDOWN, c.VK_RETURN, 1, c.SMTO_ABORTIFHUNG, 2500)

    seen = set()
    snapshots = 0
    first = None
    while True:
        check(gui.IsWindow(hwnd), 'Brisa window closed during load')
        row = reading.latest(meter)
        loaded = modules(handle)
        if loaded is not None:
            seen.update(loaded)
            snapshots += 1
        elapsed = monotonic() - start
        if row and row['phase'] in (3, 4):
            if first is None:
                site['load_ms'] = round(elapsed * 1000)
                first = row['ms']
            if row['phase'] == 4 or row['ms'] - first >= SETTLE_MS:
                break
        elif elapsed >= LOAD_SECONDS:
            check(row and row['phase'] in (1, 2), 'navigation or meter never started')
            break
        check(elapsed < LOAD_SECONDS + 3, 'meter stopped updating')
        sleep(.04)

    status = gui.SendMessage(hwnd, c.WM_APP + 43, 0, 0) if row['phase'] in (3, 4) else None
    site.update(phase=row['phase'], http_status=status, document_state=gui.SendMessage(hwnd, c.WM_APP+44, 0, 0),
                address=text(edit), title=gui.GetWindowText(hwnd),
                images=row['images'], ws_bytes=row['ws_bytes'], private_ws_bytes=row['private_ws_bytes'],
                capture_ms=row['ms'], modules=loaded, modules_seen=sorted(seen) if snapshots else None,
                js_dll='brisa-js.dll' in loaded if loaded is not None else None,
                js_seen='brisa-js.dll' in seen if snapshots else None)
    check(not gui.FindWindowEx(hwnd, 0, 'BrisaMedia', None), 'unexpected media window')
    top, method = bench.capture(hwnd)
    top.save(args.out / 'top.png', compress_level=2)
    dpi = ct.windll.user32.GetDpiForWindow(ct.c_void_p(hwnd))
    # main.c:resize, one tab. Exclude the toolbar and the live meter.
    box = (0, (40*dpi+48)//96, top.width, top.height-(44*dpi+48)//96)
    document = top.crop(box)
    site.update(screenshot=f"{site['name']}/top.png", method=method, document_box=box)
    inspect_document(site, document, dpi)
    _, _, maximum, view, y, _ = gui.GetScrollInfo(hwnd, c.SB_VERT, c.SIF_RANGE | c.SIF_PAGE | c.SIF_POS)
    limit = max(0, maximum + 1 - view)
    scroll = site['scroll'] = dict(before=y, limit=limit, result='skipped')
    if site['outcome'] == 'ready':
        if not limit:
            scroll['result'] = 'fits'
        else:
            direction = c.SB_PAGEDOWN if y < limit else c.SB_PAGEUP
            gui.SendMessageTimeout(hwnd, c.WM_VSCROLL, direction, 0, c.SMTO_ABORTIFHUNG, 2500)
            sleep(.3)
            after = reading.scroll_pos(hwnd, c.SB_VERT)
            image, _ = bench.capture(hwnd)
            image.save(args.out / 'scrolled.png', compress_level=2)
            changed = bool(ImageChops.difference(document, image.crop(box)).getbbox())
            moved = after > y if direction == c.SB_PAGEDOWN else after < y
            scroll.update(after=after, changed=changed, result='moved' if moved and changed else 'unchanged',
                          screenshot=f"{site['name']}/scrolled.png")
        if site['name'] in GENERAL:
            term = GENERAL[site['name']][2]
            gui.SendMessageTimeout(hwnd, c.WM_KEYDOWN, c.VK_F3, 1, c.SMTO_ABORTIFHUNG, 2500)
            check(text(gui.GetDlgItem(hwnd, flow.GO)) == 'Search', 'Find failed to open')
            gui.SendMessage(edit, c.WM_SETTEXT, 0, term)
            gui.SendMessageTimeout(edit, c.WM_KEYDOWN, c.VK_RETURN, 1, c.SMTO_ABORTIFHUNG, 2500)
            # PW_RENDERFULLCONTENT can return the pre-Find page before WM_PAINT.
            found, _ = bench.capture(hwnd, client_repaint=True)
            found.save(args.out/'find.png', compress_level=2)
            bounds = page_color_bounds(found, dpi, (255, 227, 124))
            site['find'] = dict(text=term, bounds=bounds)
            if not bounds:
                site['outcome'] = 'text_missing'
            elif scroll['result'] == 'unchanged':
                site['outcome'] = 'scroll_failed'
    site['cpu_ms'] = (cpu() - baseline) / 10000
    site['elapsed_ms'] = round(1000 * (monotonic()-start), 3)
    site['logical_cpus'] = win32api.GetSystemInfo()[5]
    site['cpu_pct'] = round(100 * site['cpu_ms'] / (site['elapsed_ms'] * site['logical_cpus']), 6)
    site['host_peak_ws_bytes'] = proc.GetProcessMemoryInfo(handle)['PeakWorkingSetSize']


def measure(exe, folder, name, url):
    args = argparse.Namespace(out=folder / name, exe=exe, cycles=0)
    site = dict(name=name, url=url, errors=[])
    try:
        args.out.mkdir(exist_ok=True)
        for file in ('internal.csv', 'top.png', 'scrolled.png'):
            (args.out / file).unlink(missing_ok=True)
        external = args.out / 'external.csv'
        with external.open('w', newline='', encoding='ascii') as f:
            writer = csv.writer(f)
            writer.writerow(bench.EXTERNAL)
            flow.run(args, url, site, writer, scenario=browse)
        with (args.out / 'internal.csv').open(newline='', encoding='ascii') as f:
            rows = list(csv.DictReader(f))
        with external.open(newline='', encoding='ascii') as f:
            outside = list(csv.DictReader(f))
        site['peak_images'] = max(int(r['images']) for r in rows)
        site['peak_ws_bytes'] = max(site['host_peak_ws_bytes'], max(int(r['peak_ws_bytes']) for r in rows + outside))
    except Exception as exc:
        site['errors'].append(f'{type(exc).__name__}: {exc}')
    if site['errors']:
        site['outcome'] = 'harness_error'
    return site


def contact_sheet(folder, sites):
    width, height = 460, 352
    sheet = Image.new('RGB', (3*width, ((len(sites)+2)//3)*height), '#e4e9ee')
    draw = ImageDraw.Draw(sheet)
    font = ImageFont.truetype('segoeui.ttf', 16)
    for i, site in enumerate(sites):
        x, y = i % 3 * width + 8, i // 3 * height + 4
        label = f"{site['name']}   HTTP {site.get('http_status') or '-'}   {site['outcome']}"
        draw.text((x, y), label, font=font, fill='#142b3b')
        if 'screenshot' in site:
            with Image.open(folder / site['screenshot']) as image:
                image.thumbnail((width-16, height-36), Image.Resampling.LANCZOS)
                sheet.paste(image, (x, y+25))
    sheet.save(folder / 'contact.png')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--exe', type=Path, default=Path('dist/brisa.exe'))
    parser.add_argument('--out', type=Path, required=True)
    group = parser.add_mutually_exclusive_group()
    group.add_argument('--communities', action='store_true', help='Test direct board, community and post links')
    group.add_argument('--general', action='store_true', help='Check visible text on a wider set of public sites')
    args = parser.parse_args()
    exe, folder = args.exe.resolve(), args.out.resolve()
    folder.mkdir(parents=True, exist_ok=True)
    os.environ['BRISA_PRIVATE'] = '1'
    ct.windll.user32.SetProcessDpiAwarenessContext(ct.c_void_p(-4))
    sites = []
    report = dict(exe=str(exe), exe_sha256=sha256(exe.read_bytes()).hexdigest(),
                  started_utc=datetime.now(timezone.utc).isoformat(), settle_ms=SETTLE_MS,
                  timeout_seconds=LOAD_SECONDS, sites=sites, errors=[])
    pages = GENERAL if args.general else COMMUNITIES if args.communities else SITES
    for name, (url, *_) in pages.items():
        site = measure(exe, folder, name, url)
        sites.append(site)
        report['errors'].extend(f'{name}: {error}' for error in site['errors'])
        print(name, site.get('http_status'), site['outcome'], site.get('scroll', {}).get('result', '-'),
              *site['errors'], flush=True)
    report['counts'] = Counter(site['outcome'] for site in sites)
    try:
        contact_sheet(folder, sites)
    except Exception as exc:
        report['errors'].append(f'contact sheet: {exc}')
    report['ok'] = not report['errors']
    (folder / 'summary.json').write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8')
    print(json.dumps(dict(counts=report['counts'], errors=report['errors'])))
    return int(not report['ok'])


if __name__ == '__main__':
    raise SystemExit(main())
