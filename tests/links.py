"""Follow public documentation links by their rendered coordinates, then verify Back."""
import argparse
import csv
import ctypes as ct
from hashlib import sha256
import json
import os
from pathlib import Path
from time import monotonic, sleep

import win32con as c
import win32gui as gui

import bench
from controls import check, text, user
import flow
import reading
from search_bar import page_color_bounds, search_field
from sites import GENERAL
from youtube import send


ROUTES = {
    'go': ('Tutorial: Create a module', 'https://go.dev/doc/tutorial/create-module', 'go mod init'),
    'rust': ('Appendix E', 'https://doc.rust-lang.org/book/appendix-05-editions.html', 'editions'),
    'mdn': ('<header>', 'https://developer.mozilla.org/en-US/docs/Web/HTML/Reference/Elements/header', 'introductory content'),
}
SCRIPTED = {
    'jquery': 'https://quotes.toscrape.com/js/',
    'delayed': 'https://quotes.toscrape.com/js-delayed/',
}
DATA = {
    'lifecycle': ('https://mdn.github.io/web-components-examples/life-cycle-callbacks/', 'life cycle callbacks', ()),
    'json': ('https://mdn.github.io/learning-area/javascript/oojs/json/heroes-finished.html', 'our superheroes',
             ('Super Hero Squad', 'Madame Uppercut', 'Interdimensional travel')),
    'component': ('https://mdn.github.io/web-components-examples/element-details/', 'element-details',
                  ('Attributes', 'The name of the slot.', 'None')),
    'ajax': ('https://quotes.toscrape.com/scroll', 'quotes to scrape',
             ('Albert Einstein', 'Douglas Adams', 'Pablo Neruda')),
}
TODO = 'https://todomvc.com/examples/javascript-es6/dist/'


def browse(hwnd, handle, args, name, report):
    edit = flow.wait(lambda: flow.toolbar_edit(hwnd), 'address')
    dpi = user.GetDpiForWindow(ct.c_void_p(hwnd))
    if name == 'todo':
        origin, marker = TODO, 'todomvc'
    elif name in DATA:
        origin, marker, terms = DATA[name]
    elif name in SCRIPTED:
        origin, marker = SCRIPTED[name], 'quotes to scrape'
        link, destination, body = 'Next', origin+'page/2/', 'This life is what you make it'
    else:
        origin, marker, _ = GENERAL[name]
        link, destination, body = ROUTES[name]

    def sample():
        return reading.latest(args.out/'internal.csv') or {}

    def extent():
        return gui.GetScrollInfo(hwnd,c.SB_VERT,c.SIF_RANGE)[2]

    def visit(url, label):
        start = sample().get('ms', 0)
        flow.wait(lambda: text(edit) == url and gui.GetWindowText(hwnd) != 'Loading... - Brisa'
                  and sample().get('ms', 0) > start and sample().get('phase') in (3, 4), label, 20)
        row = dict(label=label, url=text(edit), title=gui.GetWindowText(hwnd),
                   scroll=reading.scroll_pos(hwnd, c.SB_VERT), status=gui.SendMessage(hwnd, c.WM_APP+43, 0, 0),
                   state=gui.SendMessage(hwnd, c.WM_APP+44, 0, 0), **sample())
        report['visits'].append(row)
        check(row['phase'] == 3 and row['status'] == 200 and (not row['state'] or
              (name=='json' and row['state']==1)), f'{label}: {row}')
        if url == origin:
            check(marker in row['title'].lower(), 'unexpected title')
        return row

    def locate(query, label, wait=0):
        start = monotonic()
        send(hwnd, c.WM_KEYDOWN, c.VK_F3, 1)
        check(text(gui.GetDlgItem(hwnd, flow.GO)) == 'Search', 'find unavailable')
        gui.SendMessage(edit, c.WM_SETTEXT, 0, query)
        while True:
            send(edit, c.WM_KEYDOWN, c.VK_RETURN, 1)
            image = bench.capture(hwnd, client_repaint=True)[0]
            box = page_color_bounds(image, dpi, (255, 227, 124))
            if box or monotonic()-start >= wait:
                break
            sleep(.25)
        image.save(args.out/(label+'.png'))
        check(box, f'no highlight for {query}')
        gui.SendMessage(edit, c.WM_SETTEXT, 0, '')
        send(edit, c.WM_KEYDOWN, c.VK_RETURN, 1)
        send(edit, c.WM_KEYDOWN, c.VK_ESCAPE, 1)
        report[label] = dict(query=query, bounds=box, scroll=reading.scroll_pos(hwnd, c.SB_VERT),
                             elapsed_ms=round(1000*(monotonic()-start)), **sample())
        return ((box[1]+box[3])//2 << 16) | (box[0]+4)

    def add_task(value, label, cancel=False):
        image = bench.capture(hwnd, client_repaint=True)[0]
        image.save(args.out/(label+'-before.png'))
        x,y = search_field(hwnd, image, dpi, 'What needs to be done?')
        point = (y << 16) | x
        send(hwnd, c.WM_LBUTTONDOWN, c.MK_LBUTTON, point)
        send(hwnd, c.WM_LBUTTONUP, 0, point)
        check(text(gui.GetDlgItem(hwnd, flow.GO)) == 'Apply' and not text(edit), 'standalone editor unavailable')
        for char in value:
            send(edit, c.WM_CHAR, ord(char), 1)
        check(text(edit) == value, 'wrong task text')
        send(edit, c.WM_KEYDOWN, c.VK_ESCAPE if cancel else c.VK_RETURN, 1)
        check(text(edit) == origin and text(gui.GetDlgItem(hwnd, flow.GO)) == 'Go', 'unexpected navigation')
        if not cancel:
            locate(value, label)

    try:
        flow.wait(lambda: gui.GetWindowText(hwnd) == 'Home - Brisa', 'Home')
        gui.SendMessage(edit, c.WM_SETTEXT, 0, origin)
        send(edit, c.WM_KEYDOWN, c.VK_RETURN, 1)
        visit(origin, 'index')
        if name=='lifecycle':
            def square(label):
                image=bench.capture(hwnd,client_repaint=True)[0]
                image.save(args.out/(label+'.png'))
                boxes=[]
                for count,rgb in image.getcolors(image.width*image.height):
                    if count<(48*dpi//96)**2 or rgb==(255,255,255):
                        continue
                    box=page_color_bounds(image,dpi,rgb)
                    if box:
                        x,y,right,bottom=box
                        if right-x==bottom-y and (right-x)**2==count:
                            boxes.append((rgb,right-x))
                report[label]=boxes
                return boxes

            for label,query in [('added','Add custom-square'),('changed','Update attributes'),('removed','Remove custom-square')]:
                point=locate(query,'click-'+label)
                send(hwnd,c.WM_LBUTTONDOWN,c.MK_LBUTTON,point)
                send(hwnd,c.WM_LBUTTONUP,0,point)
                box=square(label)
                if label=='added':
                    check(box==[((255,0,0),(100*dpi+48)//96)],'missing red CSS square')
                elif label=='changed':
                    check(len(box)==1 and box!=report['added'] and 49*dpi//96<=box[0][1]<=201*dpi//96,'unchanged square')
                else:
                    check(not box,'disconnected square remains visible')
            return
        if name in DATA:
            for index,term in enumerate(terms):
                if name=='ajax' and index:
                    # A real native end-of-document scroll must append a new batch.
                    before=extent()
                    send(hwnd,c.WM_VSCROLL,c.SB_BOTTOM,0)
                    flow.wait(lambda: extent() > before+300,term,12)
                    report.setdefault('growth',[]).append([before,extent()])
                locate(term, 'rendered-'+str(index+1), 10 if index==0 else 1)
            check(text(edit)==origin and not gui.SendMessage(hwnd,c.WM_APP+44,0,0),'unexpected page state')
            bench.capture(hwnd,client_repaint=True)[0].save(args.out/'final.png')
            return
        if name == 'todo':
            add_task('Discard', 'cancel', True)
            add_task('Café mañana', 'first')
            add_task('Buy paper', 'second')
            locate('Café mañana', 'kept')
            locate('2', 'count')
            return
        if name in SCRIPTED:
            # Both phrases occur in script data only. The delayed variant
            # builds rows with innerHTML ten seconds after the response.
            locate('Albert Einstein', 'generated', 14 if name == 'delayed' else 0)
            locate('Steve Martin', 'last')
            if name == 'delayed':
                check(report['generated']['elapsed_ms'] >= 8000, 'expected delayed rendering')
                return
        point = locate(link, 'link')
        send(hwnd, c.WM_LBUTTONDOWN, c.MK_LBUTTON, point)
        send(hwnd, c.WM_LBUTTONUP, 0, point)
        # Go's index links to create-module.html, which can redirect to the
        # extensionless address. Record the actual click before following it.
        report['clicked_url'] = text(edit)
        allowed = (destination, destination+'.html') if name=='go' else (destination,)
        check(report['clicked_url'] in allowed, f'clicked {link!r}: {text(edit)}')
        flow.wait(lambda: gui.GetWindowText(hwnd) != 'Loading... - Brisa', 'article title', 20)
        check(text(edit) in allowed, 'unexpected article redirect')
        destination = text(edit)
        visit(destination, 'article')
        locate(body, 'body')
        send(hwnd, c.WM_COMMAND, flow.BACK)
        row = visit(origin, 'back')
        check(row['scroll'] == report['link']['scroll'], 'Back lost position')
        bench.capture(hwnd, client_repaint=True)[0].save(args.out/'back.png')
        if name in SCRIPTED:
            locate('Albert Einstein', 'returned')
    except Exception:
        bench.capture(hwnd)[0].save(args.out/'failure.png')
        raise


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--exe', type=Path, default=Path('dist/brisa.exe'))
    ap.add_argument('--out', type=Path, required=True)
    group = ap.add_mutually_exclusive_group()
    group.add_argument('--scripted', action='store_true', help='Check immediate and delayed jQuery rendering')
    group.add_argument('--todo', action='store_true', help='Enter two items in the public TodoMVC example')
    group.add_argument('--data', action='store_true', help='Live fetch, Web Components and jQuery infinite scroll')
    args = ap.parse_args()
    os.environ['BRISA_PRIVATE'] = '1'
    args.exe, root, args.cycles = args.exe.resolve(), args.out.resolve(), 3
    user.SetProcessDpiAwarenessContext(ct.c_void_p(-4))
    report = dict(exe_sha256=sha256(args.exe.read_bytes()).hexdigest(),
                  js_sha256=sha256(args.exe.with_name('brisa-js.dll').read_bytes()).hexdigest(), routes={})
    for name in (['todo'] if args.todo else DATA if args.data else SCRIPTED if args.scripted else ROUTES):
        args.out = root/name
        args.out.mkdir(parents=True, exist_ok=False)
        route = report['routes'][name] = dict(visits=[], errors=[])
        try:
            with (args.out/'external.csv').open('w', newline='', encoding='ascii') as f:
                writer = csv.writer(f)
                writer.writerow(bench.EXTERNAL)
                flow.run(args, name, route, writer, scenario=browse)
        except Exception as exc:
            route['errors'].append(repr(exc))
        print(name, [v['url'] for v in route['visits']], route['errors'])
    report['ok'] = not any(r['errors'] for r in report['routes'].values())
    (root/'summary.json').write_text(json.dumps(report, indent=2)+'\n', encoding='utf-8')
    return int(not report['ok'])


if __name__ == '__main__':
    raise SystemExit(main())
