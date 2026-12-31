"""Fill all 128 tabs, restart on the selected tab, then verify every page and scroll position."""
import argparse
from collections import Counter
import csv
import ctypes as ct
from hashlib import sha256
import json
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory
from types import SimpleNamespace
from unittest.mock import patch

import win32con as c
import win32gui as gui

import bench
from controls import check, text, user
import flow
import tabs


COUNT = 128


def browse(hwnd, handle, args, base, result):
    edit = flow.wait(lambda: flow.toolbar_edit(hwnd), 'address')

    def command(code):
        gui.SendMessageTimeout(hwnd, c.WM_COMMAND, code, 0, c.SMTO_ABORTIFHUNG, 2500)

    def scroll():
        return user.GetScrollPos(hwnd, c.SB_VERT)

    def page(i, initial):
        link = f'{base}/tab/{i}'
        if initial:
            if i > 1:
                command(tabs.NEW)
            gui.SendMessage(edit, c.WM_SETTEXT, 0, link)
            command(flow.GO)
        flow.wait(lambda: text(edit) == link and gui.GetWindowText(hwnd) == f'Tab {i} - Brisa', link)
        if initial:
            for _ in range(1+i%4):
                before = scroll()
                gui.SendMessageTimeout(hwnd, c.WM_KEYDOWN, c.VK_NEXT, 1, c.SMTO_ABORTIFHUNG, 2500)
                check(scroll() > before, f'tab {i}: could not scroll')
            args.positions[i] = scroll()
        else:
            check(scroll() == args.positions[i], f'tab {i}: expected y={args.positions[i]}, got {scroll()}')
        result['checked'].append([i, scroll()])

    if args.stage == 'fill':
        flow.wait(lambda: gui.GetWindowText(hwnd) == 'Home - Brisa', 'Home')
        for i in range(1, COUNT+1):
            page(i, True)
        command(tabs.NEW)
        check(text(edit) == f'{base}/tab/{COUNT}', 'exceeding tab limit displaced a page')
    else:
        page(COUNT, False)
        started = {k:v for k,v in args.hits.items() if k.startswith('/tab/')}
        check(started == {f'/tab/{COUNT}': 1}, f'unexpected requests on restart: {started}')
        result['pages_requested_at_restart'] = started
        for i in range(1, COUNT):
            command(tabs.NEXT)
            page(i, False)
        check(all(args.hits[f'/tab/{i}'] == 1 for i in range(1, COUNT+1)), 'unexpected refetch count')
    bench.capture(hwnd)[0].save(args.out/'last.png')


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--exe', type=Path, default=Path('dist/brisa.exe'))
    ap.add_argument('--out', type=Path, required=True)
    args = ap.parse_args()
    args.exe, root = args.exe.resolve(), args.out.resolve()
    root.mkdir(parents=True, exist_ok=False)
    user.SetProcessDpiAwarenessContext(ct.c_void_p(-4))
    args.hits, args.positions, args.cycles = Counter(), {}, COUNT
    report = dict(exe_sha256=sha256(args.exe.read_bytes()).hexdigest(), loopback=True, errors=[])
    try:
        with TemporaryDirectory(dir=root) as tmp, tabs.site(args.hits) as base:
            profile = Path(tmp)/'profile'
            def command(argv):
                return subprocess.list2cmdline([*argv, '--profile', profile])
            for stage in ('fill', 'restart'):
                args.hits.clear()
                args.stage, args.out = stage, root/stage
                args.out.mkdir()
                run = report[stage] = dict(checked=[], errors=[])
                with patch.object(flow, 'subprocess', SimpleNamespace(list2cmdline=command)), \
                        (args.out/'external.csv').open('w', newline='', encoding='ascii') as f:
                    writer = csv.writer(f)
                    writer.writerow(bench.EXTERNAL)
                    flow.run(args, base, run, writer, scenario=browse)
                check(not run['errors'] and len(run['checked']) == COUNT, f"{stage}: {run['errors']}")
                run['session_bytes'] = (profile/'tabs.bin').stat().st_size
                run['peak_ws_bytes'] = max(r['peak_ws_bytes'] for r in tabs.records(args.out/'internal.csv'))
                print(stage, len(run['checked']), 'tabs,', run['session_bytes'], 'session bytes,',
                      run['peak_ws_bytes'], 'peak WS bytes')
    except Exception as exc:
        report['errors'].append(repr(exc))
    report['ok'] = not report['errors']
    (root/'summary.json').write_text(json.dumps(report, indent=2)+'\n', encoding='utf-8')
    print(report['errors'])
    return int(not report['ok'])


if __name__ == '__main__':
    raise SystemExit(main())
