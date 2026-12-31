"""Click through a public repository on flow's private desktop. No sign-in."""
import argparse
import csv
import ctypes as ct
from hashlib import sha256
import json
import os
from pathlib import Path

import win32con as c
import win32gui as gui

import bench
from controls import check, text, user
import flow
import reading
from search_bar import page_color_bounds
from youtube import send


REPO = 'https://github.com/quickjs-ng/quickjs'
TREE = REPO + '/tree/master/examples'
BLOB = REPO + '/blob/master/'
ISSUES = REPO + '/issues'
COMMITS = REPO + '/commits/master/'
TAGS = REPO + '/tags'
RELEASES = REPO + '/releases'
VERSION = REPO + '/commit/1be9d97be830a174ac53ff64fa3d819d264c62df'


def browse(hwnd, handle, args, base, report):
    edit = flow.wait(lambda: flow.toolbar_edit(hwnd), 'address')
    dpi = user.GetDpiForWindow(ct.c_void_p(hwnd))

    def shot(label):
        image = bench.capture(hwnd, client_repaint=True)[0]
        image.save(args.out / (label + '.png'))
        return image

    def scroll():
        return reading.scroll_pos(hwnd, c.SB_VERT)

    def visit(url, label):
        def sample():
            return reading.latest(args.out / 'internal.csv') or {}
        start = sample().get('ms', 0)
        flow.wait(lambda: text(edit) == url and gui.GetWindowText(hwnd) != 'Loading... - Brisa'
                  and sample().get('ms', 0) > start and sample().get('phase') in (3, 4), label, 18)
        row = dict(label=label, url=text(edit), title=gui.GetWindowText(hwnd), scroll=scroll(),
                   status=gui.SendMessage(hwnd, c.WM_APP+43, 0, 0),
                   state=gui.SendMessage(hwnd, c.WM_APP+44, 0, 0), **sample())
        report['visits'].append(row)
        shot(label)
        check(row['phase'] == 3 and row['status'] == 200 and not row['state'], str(row))

    def locate(query, label):
        send(hwnd, c.WM_KEYDOWN, c.VK_F3, 1)
        check(text(gui.GetDlgItem(hwnd, flow.GO)) == 'Search', 'Find unavailable')
        gui.SendMessage(edit, c.WM_SETTEXT, 0, query)
        send(edit, c.WM_KEYDOWN, c.VK_RETURN, 1)
        box = page_color_bounds(shot(label), dpi, (255, 227, 124))
        check(box, 'missing rendered text: ' + query)
        gui.SendMessage(edit, c.WM_SETTEXT, 0, '')
        send(edit, c.WM_KEYDOWN, c.VK_RETURN, 1)
        send(edit, c.WM_KEYDOWN, c.VK_ESCAPE, 1)
        report[label] = dict(query=query, bounds=box, scroll=scroll())
        return ((box[1]+box[3])//2 << 16) | (box[0]+4)

    def follow(query, url, label):
        point = locate(query, label+'-link')
        saved = scroll()
        send(hwnd, c.WM_LBUTTONDOWN, c.MK_LBUTTON, point)
        send(hwnd, c.WM_LBUTTONUP, 0, point)
        check(text(edit) == url, f'{query} opened {text(edit)}')
        visit(url, label)
        return saved

    def back(url, label, saved):
        gui.SendMessage(hwnd, c.WM_COMMAND, flow.BACK)
        visit(url, label)
        check(scroll() == saved, f'{label}: expected scroll {saved}, got {scroll()}')

    try:
        flow.wait(lambda: gui.GetWindowText(hwnd) == 'Home - Brisa', 'Home')
        gui.SendMessage(edit, c.WM_SETTEXT, 0, REPO)
        send(edit, c.WM_KEYDOWN, c.VK_RETURN, 1)
        visit(REPO, 'repo')
        files = follow('examples', TREE, 'directory')
        example = follow('fib.c', BLOB+'examples/fib.c', 'example')
        locate('return fib(n - 1) + fib(n - 2);', 'function')
        shot('source')
        back(TREE, 'back-directory', example)
        back(REPO, 'back-files', files)
        header = follow('quickjs.h', BLOB+'quickjs.h', 'header')
        locate('#include <stdint.h>', 'include')
        shot('declarations')
        locate('JS_EXTERN const char* JS_GetVersion(void);', 'tail-api')
        locate('#endif /* QUICKJS_H */', 'last-line')
        check(report['last-line']['scroll'] > report['include']['scroll'], 'missing source tail')
        shot('end-of-header')
        back(REPO, 'back-header', header)
        nav = follow('Issues', ISSUES, 'issues')
        issue = follow('Fold arithmetic on number literals', ISSUES+'/2071', 'issue')
        locate('The bytecode contains every operand', 'body')
        back(ISSUES, 'back-issues', issue)
        back(REPO, 'back-repo', nav)
        log = follow('Commits', COMMITS, 'commits')
        version = follow('Set version to 0.19.0', VERSION, 'diff')
        locate('@@ -1,7 +1,7 @@', 'first-hunk')
        locate("-  version: '0.18.0'", 'meson-before')
        locate("+  version: '0.19.0'", 'meson-after')
        locate('-#define QJS_VERSION_MINOR 18', 'header-before')
        locate('+#define QJS_VERSION_MINOR 19', 'header-after')
        image = shot('patch')
        for color in [(218,251,225), (255,235,233)]:
            check(page_color_bounds(image,dpi,color), 'missing diff color: '+str(color))
        back(COMMITS, 'back-commits', version)
        back(REPO, 'back-diff', log)
        tags = follow('Tags', TAGS, 'tags')
        release = follow('v0.19.0', RELEASES+'/tag/v0.19.0', 'release')
        locate('Fix BJSON RegExp reference registration', 'release-notes')
        pull = follow('#1809', REPO+'/pull/1809', 'pull')
        locate('the decoded RegExp in the BJSON object reference table', 'pull-description')
        files_tab = follow('Files changed', REPO+'/pull/1809/files', 'pull-files')
        locate('@@ -40278,6 +40278,7 @@', 'pull-hunk')
        locate('+    JSValue obj;', 'pull-declaration')
        locate('-    return js_regexp_constructor_internal', 'pull-before')
        image = shot('pull-patch')
        for color in [(218,251,225), (255,235,233)]:
            check(page_color_bounds(image,dpi,color), 'missing PR color: '+str(color))
        locate('+    if (BC_add_object_ref(s, obj)) {', 'pull-after')
        locate('tests/test_bjson.js', 'pull-test')
        back(REPO+'/pull/1809', 'back-pull', files_tab)
        back(RELEASES+'/tag/v0.19.0', 'back-notes', pull)
        assets = follow('View release assets', RELEASES+'/expanded_assets/v0.19.0', 'assets')
        locate('qjs-windows-x86_64.exe', 'windows-asset')
        locate('qjsc-windows-x86_64.exe', 'compiler-asset')
        back(RELEASES+'/tag/v0.19.0', 'back-assets', assets)
        back(TAGS, 'back-version', release)
        releases = follow('Releases', RELEASES, 'releases')
        locate('Fix RegExp deletion bytecode lifetime', 'latest-changes')
        back(TAGS, 'back-releases', releases)
        back(REPO, 'back-tags', tags)
        discussions = follow('Discussions', REPO+'/discussions', 'discussions')
        thread = follow('Profile-Guided Optimization (PGO)', REPO+'/discussions/1915', 'thread')
        locate('QuickJS benchmarks with and without PGO', 'question')
        back(REPO+'/discussions', 'back-discussions', thread)
        back(REPO, 'back-thread', discussions)
    except Exception:
        shot('failure')
        raise


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--exe', type=Path, default=Path('dist/brisa.exe'))
    ap.add_argument('--out', type=Path, required=True)
    args = ap.parse_args()
    os.environ['BRISA_PRIVATE'] = '1'
    args.exe, args.out, args.cycles = args.exe.resolve(), args.out.resolve(), 35
    args.out.mkdir(parents=True, exist_ok=False)
    user.SetProcessDpiAwarenessContext(ct.c_void_p(-4))
    report = dict(exe_sha256=sha256(args.exe.read_bytes()).hexdigest(),
                  js_sha256=sha256(args.exe.with_name('brisa-js.dll').read_bytes()).hexdigest(),
                  net_sha256=sha256(args.exe.with_name('brisa-net.dll').read_bytes()).hexdigest(),
                  visits=[], errors=[])
    try:
        with (args.out/'external.csv').open('w', newline='', encoding='ascii') as f:
            writer = csv.writer(f)
            writer.writerow(bench.EXTERNAL)
            flow.run(args, REPO, report, writer, scenario=browse)
    except Exception as exc:
        report['errors'].append(repr(exc))
    report['ok'] = not report['errors']
    (args.out/'summary.json').write_text(json.dumps(report, indent=2)+'\n', encoding='utf-8')
    print([v['label'] for v in report['visits']], report['errors'])
    return int(not report['ok'])


if __name__ == '__main__':
    raise SystemExit(main())
