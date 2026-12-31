"""Live Wikipedia on a private desktop: python -B tests/real_idle.py --exe dist/brisa.exe --out <empty-dir>

Requires x64 Python, pywin32 and Pillow. The browser alone contacts Wikipedia.
Both CSVs end while the last article is still open, before flow sends WM_CLOSE.
"""
import argparse
import csv
import ctypes as ct
from hashlib import sha256
import json
from pathlib import Path
from statistics import mean, median
from tempfile import TemporaryDirectory
from time import monotonic, sleep

from PIL import ImageChops
import win32con as c
import win32gui as gui
import win32process as proc
import win32service as service

import bench
from controls import check, text
import flow
import reading
from report import metrics


PAGES, DWELL = 8, .8
READ_SECONDS, LOAD_TIMEOUT = 5, 45


class Samples(list):
    """Sink for bench.sample, which runs on flow.run's sampler thread."""
    writerow = list.append


def net_loaded(handle, exe):
    # A decoder or the network DLL may unload between enumeration and lookup.
    for attempt in range(3):
        try:
            names = {Path(proc.GetModuleFileNameEx(handle, m)).name.lower()
                     for m in proc.EnumProcessModules(handle)}
            check(exe.name.lower() in names, 'incomplete module snapshot')
            return 'brisa-net.dll' in names
        except proc.error:
            if attempt == 2:
                raise


def browse(hwnd, handle, args, meter, outside, report):
    tid, pid = proc.GetWindowThreadProcessId(hwnd)  # flow.exercise already checked PID + desktop
    edit = flow.wait(lambda: flow.toolbar_edit(hwnd), 'address EDIT')
    check(proc.GetWindowThreadProcessId(edit)[1] == pid, 'foreign address control')
    dpi = ct.windll.user32.GetDpiForWindow(hwnd)
    _, _, width, height = gui.GetClientRect(hwnd)
    box = (0, (40*dpi+48)//96, width, height-(44*dpi+48)//96)
    report.update(pid=pid, desktop=service.GetUserObjectInformation(service.GetThreadDesktop(tid), c.UOI_NAME),
                  dpi=dpi, document_box=box)

    def send(target, msg, w, l=1):
        gui.SendMessageTimeout(target, msg, w, l, c.SMTO_ABORTIFHUNG, 2500)

    def submit(query, home=False):
        if not home:
            send(edit, c.EM_SETSEL, 0, -1)
        for i, char in enumerate(query):
            send(hwnd if home and i == 0 else edit, c.WM_CHAR, ord(char))
        check(text(edit) == query, f'address input changed: {query}')
        report['typed'].append(query)
        send(edit, c.WM_KEYDOWN, c.VK_RETURN)

    def scroll():
        return reading.scroll_pos(hwnd, c.SB_VERT)

    def tick():
        row = reading.latest(meter)
        check(row and row['phase'] != 4, 'meter unavailable or error page: ' + gui.GetWindowText(hwnd))
        return row

    def mark():
        # The samplers have different time origins. Record each one's last completed sample.
        return dict(internal_through_ms=tick()['ms'], external_count=len(outside), scroll_y=scroll())

    def idle(label, article, navigation=True):
        info = report['idle'][label] = dict(article=article, start_ms=tick()['ms'])
        title = article + ' - Wikipedia'
        deadline = monotonic() + LOAD_TIMEOUT
        while monotonic() < deadline:
            row = tick()
            stamp = row['ms']
            loaded = net_loaded(handle, args.exe)
            if loaded:
                info.setdefault('first_net_loaded_ms', stamp)
                info['last_net_loaded_ms'] = stamp
            if (row['phase'] == 3 and gui.GetWindowText(hwnd).startswith(title)
                    and text(edit) == reading.WIKI + article):
                first = info.setdefault('ready_ms', stamp)
                # Ignore stale counters left by the preceding article or scroll position.
                if stamp >= first + 250 and row['images'] >= 2:
                    info.setdefault('images_ms', stamp)
                    if not loaded and (not navigation or 'last_net_loaded_ms' in info):
                        info.update(net_absent_ms=stamp, images=row['images'], scroll_y=scroll())
                        return
            sleep(.2)
        raise TimeoutError(f'{label}: expected fresh {article}, two images and unloaded brisa-net.dll; {info}')

    def read(label, article):
        idle(label, article)
        start = mark()
        deadline = monotonic() + READ_SECONDS
        probes = 0
        while True:
            check(not net_loaded(handle, args.exe), label + ': network reloaded during reading')
            probes += 1
            left = deadline - monotonic()
            if left <= 0:
                break
            sleep(min(.25, left))
        end = mark()
        check(end['scroll_y'] == start['scroll_y'] and text(edit) == reading.WIKI + article,
              label + ': position or address changed during reading')
        report['windows'][label] = dict(start=start, end=end, net_absent_probes=probes)

    def capture(label, photo=True):
        image, method = bench.capture(hwnd)
        check(image.size == (width, height), 'unexpected resize')
        image.save(args.out / (label + '.png'), compress_level=2)
        frame = image.crop(box)  # Exclude the address bar and changing memory graph.
        shot = dict(label=label, method=method, title=gui.GetWindowText(hwnd), url=text(edit),
                    scroll=scroll(), net_loaded=net_loaded(handle, args.exe),
                    document_sha256=sha256(frame.tobytes()).hexdigest(), **tick())
        report['screenshots'][label] = shot
        check(shot['phase'] == 3, label + ': document not ready')
        if photo:
            # Also require photo-like pixels. A cached icon and a blank placeholder are insufficient.
            shot['over_4096_colors'] = frame.getcolors(4096) is None
            check(shot['images'] >= 2 and not shot['net_loaded'] and shot['over_4096_colors'],
                  label + ': missing visible photo, decoded images or network idle')
        return frame

    flow.wait(lambda: gui.GetWindowText(hwnd) == 'Home - Brisa' and bench.latest_phase(meter) == 0, 'Home')
    check(not net_loaded(handle, args.exe), 'network loaded on Home')
    submit(report['url'], home=True)
    read('tierra', 'Tierra')
    top = capture('top')
    steps = report['steps']
    steps.append(dict(name='before_scroll', **mark()))
    for page in range(1, PAGES + 1):
        send(hwnd, c.WM_KEYDOWN, c.VK_NEXT)
        sleep(DWELL)
        step = dict(name=f'scroll_{page:02}', page=page, **mark())
        check(step['scroll_y'] > steps[-1]['scroll_y'], f'Page Down {page} did not advance')
        steps.append(step)
    report['page_downs'] = PAGES
    report['windows']['scrolling'] = dict(start=steps[0], end=steps[-1])
    scrolled = capture('scrolled', photo=False)
    report['scroll_changed'] = bool(ImageChops.difference(top, scrolled).getbbox())
    check(report['scroll_changed'] and scrolled.convert('L').getextrema()[0] < 150, 'blank or unchanged scroll')
    report['home_ms'] = tick()['ms']
    send(hwnd, c.WM_KEYDOWN, c.VK_HOME)
    check(scroll() == 0, 'Home did not reach zero')
    idle('home', 'Tierra', navigation=False)  # Scrolling may have evicted the lead photo.
    home = capture('home')
    # Tierra opens at the main article anchor, which can be a few pixels below Home.
    dy = steps[0]['scroll_y']
    w, h = home.size
    check(0 <= dy < h, 'no overlap with Home')
    report['home_diff'] = ImageChops.difference(top.crop((0, 0, w, h-dy)), home.crop((0, dy, w, h))).getbbox()
    check(not report['home_diff'], 'Home changed article pixels')
    saved = scroll()
    submit('!w Sol')
    read('sol', 'Sol')
    capture('sol')
    back = gui.GetDlgItem(hwnd, flow.BACK)
    check(gui.IsWindowEnabled(back), 'Back disabled')
    send(back, c.BM_CLICK, 0, 0)
    read('back', 'Tierra')
    final = capture('final')
    report['title'] = gui.GetWindowText(hwnd)
    report['restored_diff'] = ImageChops.difference(home, final).getbbox()
    check(scroll() == saved == 0 and not report['restored_diff'], 'Back lost position or document pixels')


def run(args, report, outside):
    def scenario(hwnd, handle, cfg, base, report):
        log = cfg.out / 'internal.csv'
        try:
            browse(hwnd, handle, args, log, outside, report)
        finally:
            # meter_stop adds a final sample after WM_DESTROY. Freeze complete rows now,
            # while the window is still alive, including the concurrent sampler's cutoff.
            raw = log.read_bytes()
            report['preclose_external_count'] = len(outside)
            mem = proc.GetProcessMemoryInfo(handle)
            report.update(host_peak_ws_bytes=mem['PeakWorkingSetSize'],
                          host_peak_commit_bytes=mem['PeakPagefileUsage'])
            (args.out / 'internal.csv').write_bytes(raw[:raw.rfind(b'\n') + 1])

    with TemporaryDirectory(dir=args.out) as tmp:
        # flow's watchdog uses 60 + 4*cycles seconds. Allow four independent idle waits.
        cfg = argparse.Namespace(exe=args.exe, out=Path(tmp), cycles=LOAD_TIMEOUT)
        try:
            flow.run(cfg, None, report, outside, scenario=scenario)
        finally:
            del outside[report.get('preclose_external_count', 0):]
            report['samples'] = len(outside)
            with (args.out / 'external.csv').open('w', newline='', encoding='ascii') as f:
                writer = csv.writer(f)
                writer.writerow(bench.EXTERNAL)
                writer.writerows(outside)


def memory(args, report, outside):
    bench.validate(args, report, outside)
    with (args.out / 'internal.csv').open(newline='', encoding='ascii') as f:
        rows = [{k: int(v) for k, v in r.items()} for r in csv.DictReader(f)]
    for key in ('peak_ws_bytes', 'peak_commit_bytes'):
        report[key] = max(report['internal'][key], report['external'][key], report['host_' + key])
    for label, window in report['windows'].items():
        a, b = window['start'], window['end']
        app = [r for r in rows if a['internal_through_ms'] < r['ms'] <= b['internal_through_ms']]
        ext = outside[a['external_count']:b['external_count']]
        check(app and ext and all(r['phase'] == 3 and r['private_ws_bytes'] >= 0 for r in app),
              label + ': incomplete meter data or page not ready')
        if label != 'scrolling':
            check(all(r['images'] >= 2 for r in app), label + ': images lost during steady reading')
        ws = [r[1] for r in ext]
        window.update(internal=metrics(app), external_samples=len(ext),
                      external_ws_bytes=dict(min=min(ws), average=round(mean(ws), 1), median=median(ws), max=max(ws)),
                      peak_ws_through_end_bytes=max(app[-1]['peak_ws_bytes'], ext[-1][2]))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--exe', type=Path, default=Path('dist/brisa.exe'))
    parser.add_argument('--out', type=Path, required=True)
    args = parser.parse_args()
    args.exe, args.out = args.exe.resolve(), args.out.resolve()
    args.still, args.require_images = False, True
    args.out.mkdir(parents=True, exist_ok=True)
    if any(args.out.iterdir()):
        parser.error('use an empty output directory')
    ct.windll.user32.SetProcessDpiAwarenessContext(ct.c_void_p(-4))
    report = dict(exe=str(args.exe), exe_sha256=sha256(args.exe.read_bytes()).hexdigest(),
                  address=True, url='!w Tierra', typed=[], read_seconds=READ_SECONDS, dwell=DWELL,
                  idle={}, windows={}, screenshots={}, steps=[], errors=[])
    outside = Samples()
    try:
        run(args, report, outside)
    except Exception as exc:
        report['errors'].append(f'{type(exc).__name__}: {exc}')
    try:
        memory(args, report, outside)
    except Exception as exc:
        report['errors'].append(f'memory: {exc}')
    report['ok'] = not report['errors']
    summary = json.dumps(report, indent=2)
    (args.out / 'summary.json').write_text(summary + '\n', encoding='utf-8')
    print(summary)
    return int(not report['ok'])


if __name__ == '__main__':
    raise SystemExit(main())
