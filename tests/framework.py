"""Exercise Preact 10.26.4 in Brisa on a private Windows desktop.

Supply package/dist/preact.umd.js from the npm archive (no download by this test):
https://registry.npmjs.org/preact/-/preact-10.26.4.tgz

python -B tests/framework.py --exe dist/brisa.exe --library results/compat21/preact.umd.js --out results/framework
"""
import argparse
from collections import Counter
import csv
import ctypes
from hashlib import sha256
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import threading

from PIL import ImageChops
import win32con as c
import win32gui as gui
import win32process as proc

import bench
from controls import check, text, user
import flow
import reading
from search_bar import page_color_bounds
from youtube import send


LIBRARY_SHA256 = '6ba7a5946990492ba7fc40e79530a1164739f586077070e558878a51d341c0b5'
PAGE = b'''<!doctype html><html><head><meta charset="utf-8"><title>Loading Preact</title></head>
<body><h1>Preact 10.26.4</h1><div id="app"></div><p id="error"></p>
<script src="/preact.umd.js"></script>
<script>
try {
    const {h, Component, render} = preact;
    const lists = [
        {a:'Cedar', b:'Maple', c:'Birch'},
        {c:'Birch', a:'Cedar', b:'Maple'},
        {c:'Birch', d:'Willow', b:'Maple'},
        {c:'Birch', d:'Willow'},
        {c:'Birch', d:'Walnut'}
    ];
    class Trees extends Component {
        constructor(props) {
            super(props);
            this.state = {step:0};
            this.previous = [];
        }
        render(props, state) {
            const advance = () => this.setState(s => ({step:(s.step+1) % lists.length}));
            return h('div', null,
                h('button', {id:'advance', type:'button', onClick:advance}, 'Change list'),
                h('ul', {id:'rows'}, Object.entries(lists[state.step]).map(([key, name]) =>
                    h('li', {key, id:key}, name))));
        }
        componentDidMount() { this.observe('Mount'); }
        componentDidUpdate() { this.observe('Update'); }
        observe(event) {
            const rows = Array.from(document.getElementById('rows').childNodes);
            if (rows.some(row => row.firstChild?.nodeType !== 3 || row.firstChild.data !== row.textContent)) {
                document.title = 'Preact error: inconsistent text node';
                return;
            }
            for (const [id, old, text] of this.previous) {
                const current = rows.find(row => row.id === id);
                if (current ? current !== old || current.firstChild !== text : old.parentNode !== null) {
                    document.title = 'Preact error: keyed node ' + id;
                    return;
                }
            }
            this.previous = rows.map(row => [row.id, row, row.firstChild]);
            document.title = event + ' ' + rows.map(row => row.id + ':' + row.textContent).join(' ');
        }
    }
    render(h(Trees), document.getElementById('app'));
} catch (error) {
    const missing = ['createElementNS', 'createTextNode'].filter(name => typeof document[name] !== 'function');
    document.title = 'Preact error: ' + error + (missing.length ? '; missing ' + missing.join(', ') : '');
    document.getElementById('error').textContent = document.title + ' ' + (error.stack || '');
}
</script></body></html>'''

STEPS = [
    ('mount', 'Mount a:Cedar b:Maple c:Birch'),
    ('reorder', 'Update c:Birch a:Cedar b:Maple'),
    ('replace', 'Update c:Birch d:Willow b:Maple'),
    ('remove', 'Update c:Birch d:Willow'),
    ('rename', 'Update c:Birch d:Walnut'),
]


def exercise(hwnd, handle, args, url, report):
    edit = flow.wait(lambda: flow.toolbar_edit(hwnd), 'address bar')
    dpi = report['dpi'] = user.GetDpiForWindow(ctypes.c_void_p(hwnd))
    meter = args.out / 'internal.csv'

    def ready_sample(after):
        row = reading.latest(meter)
        if row and row['ms'] > after and row['phase'] == 3:
            return row

    def find_rows(names, removed, matches):
        # Check the native text runs independently of the JavaScript DOM.
        send(hwnd, c.WM_KEYDOWN, c.VK_F3, 1)
        check(text(gui.GetDlgItem(hwnd, flow.GO)) == 'Search', 'Find unavailable')
        top = 0
        for name in names + removed:
            gui.SendMessage(edit, c.WM_SETTEXT, 0, name)
            send(edit, c.WM_KEYDOWN, c.VK_RETURN, 1)
            image, _ = bench.capture(hwnd, client_repaint=True)
            bounds = matches[name] = page_color_bounds(image, dpi, (255, 227, 124))
            if name in removed:
                check(not bounds, f'stale rendered row: {name}')
            else:
                check(bounds and bounds[1] > top, f'missing or misordered rendered row: {name}')
                top = bounds[1]
        gui.SendMessage(edit, c.WM_SETTEXT, 0, '')
        send(edit, c.WM_KEYDOWN, c.VK_RETURN, 1)
        send(edit, c.WM_KEYDOWN, c.VK_ESCAPE, 1)

    try:
        flow.wait(lambda: gui.GetWindowText(hwnd) == 'Home - Brisa', 'Home')
        gui.SendMessage(edit, c.WM_SETTEXT, 0, url)
        send(edit, c.WM_KEYDOWN, c.VK_RETURN, 1)
        previous, names = None, []
        for index, (label, expected) in enumerate(STEPS):
            target = expected + ' - Brisa'
            step = dict(label=label, expected=target, matches={})
            report['steps'].append(step)
            flow.wait(lambda: gui.GetWindowText(hwnd) == target or
                      gui.GetWindowText(hwnd).startswith('Preact error:'), target)
            # Wait for a fresh meter tick after this particular DOM commit.
            start = (reading.latest(meter) or {}).get('ms', -1)
            row = flow.wait(lambda: ready_sample(start), label + ': ready memory sample')
            step.update(title=gui.GetWindowText(hwnd), memory=row)
            check(step['title'] == target, f"{label}: {step['title']}")
            if not index:
                modules = {Path(proc.GetModuleFileNameEx(handle, m)).resolve() for m in proc.EnumProcessModules(handle)}
                check(args.exe.with_name('brisa-js.dll') in modules, 'expected local brisa-js.dll')
            image, method = bench.capture(hwnd, client_repaint=True)
            image.save(args.out / (label + '.png'))
            point = flow.first_blue(image, round(40*dpi/96))
            check(point, f'{label}: no blue button')
            step.update(method=method, button=point)
            if previous is None:
                # Exclude the button, toolbar, hint strip and live memory graph.
                box = report['list_crop'] = (0, point[1]+round(14*dpi/96), image.width, image.height-round(68*dpi/96))
            frame = image.crop(box)
            if previous is not None:
                delta = ImageChops.difference(frame, previous)
                step['diff_bbox'] = delta.getbbox()
                check(step['diff_bbox'], f'{label}: identical list pixels')
            previous = frame
            old, names = names, [item.split(':')[1] for item in expected.split()[1:]]
            find_rows(names, [name for name in old if name not in names], step['matches'])
            if index + 1 < len(STEPS):
                pos = point[0] | (point[1] << 16)
                send(hwnd, c.WM_LBUTTONDOWN, c.MK_LBUTTON, pos)
                send(hwnd, c.WM_LBUTTONUP, 0, pos)
    except Exception as exc:
        # Return normally so flow.run also records the browser exit code on a failed check.
        report['errors'].append(f'{type(exc).__name__}: {exc}')
        report['last_title'] = gui.GetWindowText(hwnd)
        bench.capture(hwnd, client_repaint=True)[0].save(args.out / 'failure.png')


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--exe', type=Path, default=Path('dist/brisa.exe'))
    parser.add_argument('--library', type=Path, required=True)
    parser.add_argument('--out', type=Path, required=True)
    args = parser.parse_args()
    args.exe, args.out, args.cycles = args.exe.resolve(), args.out.resolve(), len(STEPS)
    library = args.library.read_bytes()
    digest = sha256(library).hexdigest()
    if digest != LIBRARY_SHA256:
        parser.error(f'expected npm preact@10.26.4 dist/preact.umd.js ({LIBRARY_SHA256}), got {digest}')
    routes = {'/': ('text/html; charset=utf-8', PAGE), '/preact.umd.js': ('text/javascript', library)}
    report = dict(exe=str(args.exe), exe_sha256=sha256(args.exe.read_bytes()).hexdigest(),
                  js_dll_sha256=sha256(args.exe.with_name('brisa-js.dll').read_bytes()).hexdigest(),
                  library='preact@10.26.4/dist/preact.umd.js', library_sha256=digest, library_bytes=len(library),
                  page_sha256=sha256(PAGE).hexdigest(), hits=Counter(), steps=[], errors=[])
    args.out.mkdir(parents=True, exist_ok=True)
    if any(args.out.iterdir()):
        parser.error('--out must be new or empty to preserve previous results')

    class Handler(BaseHTTPRequestHandler):
        def do_GET(self):
            report['hits'][self.path] += 1
            kind, data = routes.get(self.path, ('text/plain', b'Unexpected'))
            self.send_response(200 if self.path in routes else 404)
            self.send_header('Content-Type', kind)
            self.send_header('Content-Length', str(len(data)))
            self.send_header('Cache-Control', 'no-store')
            self.end_headers()
            self.wfile.write(data)

        def log_message(self, *args):
            pass

    os.environ['BRISA_PRIVATE'] = '1'
    user.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))
    with ThreadingHTTPServer(('127.0.0.1', 0), Handler) as server:
        report['url'] = f'http://127.0.0.1:{server.server_port}/'
        worker = threading.Thread(target=server.serve_forever, args=(.05,), daemon=True)
        worker.start()
        try:
            with (args.out / 'external.csv').open('w', newline='', encoding='ascii') as f:
                writer = csv.writer(f)
                writer.writerow(bench.EXTERNAL)
                flow.run(args, report['url'], report, writer, scenario=exercise)
        except Exception as exc:
            report['errors'].append(f'{type(exc).__name__}: {exc}')
        finally:
            server.shutdown()
            worker.join()
    if report['hits'] != Counter({path: 1 for path in routes}):
        report['errors'].append('expected one request each for the page and Preact')
    for source in ('internal', 'external'):
        try:
            with (args.out / (source + '.csv')).open(newline='', encoding='ascii') as f:
                rows = list(csv.DictReader(f))
            check(rows, 'no memory samples')
            report[source] = dict(samples=len(rows), **{key: max(int(row[key]) for row in rows)
                                  for key in rows[0] if key.endswith('_bytes')})
        except Exception as exc:
            report['errors'].append(f'{source}: {exc}')
    report['ok'] = not report['errors'] and report.get('remaining_processes') == 0
    summary = json.dumps(report, indent=2)
    (args.out / 'summary.json').write_text(summary + '\n', encoding='utf-8')
    print(summary)
    return int(not report['ok'])


if __name__ == '__main__':
    raise SystemExit(main())
