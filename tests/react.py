"""Exercise public React, Vue, Lit and Svelte TodoMVC builds on a private desktop."""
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
from search_bar import FIELD, page_color_bounds, search_field
from youtube import send


def browse(hwnd, handle, args, name, report):
    framework = 'Vue' if args.vue else 'Svelte' if args.svelte else 'Lit' if args.lit else 'React'
    url = f'https://todomvc.com/examples/{framework.lower()}/dist/'
    edit = flow.wait(lambda: flow.toolbar_edit(hwnd), 'address')
    go = gui.GetDlgItem(hwnd, flow.GO)
    dpi = user.GetDpiForWindow(ct.c_void_p(hwnd))

    def sample():
        return reading.latest(args.out/'internal.csv') or {}

    def capture():
        return bench.capture(hwnd, client_repaint=True)[0]

    def locate(query, label, visible=True):
        send(hwnd, c.WM_KEYDOWN, c.VK_F3, 1)
        check(text(go) == 'Search', 'find unavailable')
        gui.SendMessage(edit, c.WM_SETTEXT, 0, query)
        # A framework may schedule the filter's rerender on the next turn.
        deadline=monotonic()+1.5
        while True:
            send(edit, c.WM_KEYDOWN, c.VK_RETURN, 1)
            if query=='All': # First match is the toggle-all checkbox label.
                send(edit,c.WM_KEYDOWN,c.VK_RETURN,1)
            image = capture()
            box = page_color_bounds(image, dpi, (255, 227, 124))
            if bool(box)==visible or monotonic()>=deadline:
                break
            sleep(.04)
        image.save(args.out/(label+'.png'))
        check(bool(box)==visible, f'{query}: expected visible={visible}, got {box}')
        report[label] = dict(query=query, bounds=box, **sample())
        gui.SendMessage(edit, c.WM_SETTEXT, 0, '')
        send(edit, c.WM_KEYDOWN, c.VK_RETURN, 1)
        send(edit, c.WM_KEYDOWN, c.VK_ESCAPE, 1)
        return box

    def click(x,y,twice=False):
        point = (y << 16) | x
        send(hwnd, c.WM_LBUTTONDOWN, c.MK_LBUTTON, point)
        send(hwnd, c.WM_LBUTTONUP, 0, point)
        if twice:
            send(hwnd, c.WM_LBUTTONDBLCLK, c.MK_LBUTTON, point)
            send(hwnd, c.WM_LBUTTONUP, 0, point)

    def press(query, label, twice=False):
        x,y,right,bottom=locate(query,label)
        click((x+right)//2,(y+bottom)//2,twice)
        check(text(edit)==url,'unexpected full navigation: '+text(edit))

    def rename(old, new):
        press(old,'double-click',True)
        def editor():
            bounds=page_color_bounds(capture(),dpi,FIELD)
            return bounds if bounds and bounds[3]-bounds[1] > (45*dpi)//96 else None
        x,_,_,bottom=flow.wait(editor,'second input after double-click')
        capture().save(args.out/'editor.png')
        click(x+12,bottom-12)
        check(text(go)=='Apply' and text(edit)==old,'edit did not preserve current value')
        gui.SendMessage(edit,c.WM_SETTEXT,0,new)
        send(edit,c.WM_KEYDOWN,c.VK_RETURN,1)
        locate(new,'renamed')
        locate(old,'before-rename',False)

    def checkbox(index):
        # Locate the native empty squares by their fill and left border.
        image = capture()
        pixels = image.load()
        size = (20*dpi+48)//96
        boxes = []
        for y in range((40*dpi+48)//96, image.height-size):
            for x in range(1, image.width//4):
                if (pixels[x,y]==(245,250,253) and pixels[x-1,y]==pixels[x,y-1]==(1,87,174)
                        and pixels[x+size-3,y+size-3]==(245,250,253)):
                    boxes.append((x+size//2, y+size//2))
        report.setdefault('checkboxes',[]).append(boxes)
        check(index<len(boxes), f'checkbox {index} missing: {boxes}')
        click(*boxes[index])

    def add(value, label, cancel=False):
        # Find scrolls to the previous match, sometimes clipping the input.
        send(hwnd, c.WM_KEYDOWN, c.VK_HOME, 1)
        image = capture()
        image.save(args.out/(label+'-before.png'))
        x, y = search_field(hwnd, image, dpi, 'What needs to be done?')
        click(x,y)
        check(text(go) == 'Apply' and not text(edit), 'expected empty standalone editor')
        for char in value:
            send(edit, c.WM_CHAR, ord(char), 1)
        check(text(edit) == value, 'wrong task text')
        send(edit, c.WM_KEYDOWN, c.VK_ESCAPE if cancel else c.VK_RETURN, 1)
        check(text(edit) == url and text(go) == 'Go', 'unexpected navigation')
        if not cancel:
            locate(value, label)

    try:
        flow.wait(lambda: gui.GetWindowText(hwnd) == 'Home - Brisa', 'Home')
        gui.SendMessage(edit, c.WM_SETTEXT, 0, url)
        send(edit, c.WM_KEYDOWN, c.VK_RETURN, 1)
        flow.wait(lambda: text(edit) == url and 'TodoMVC: '+framework in gui.GetWindowText(hwnd)
                  and sample().get('phase') == 3, framework+' page', 20)
        visit = dict(url=text(edit), title=gui.GetWindowText(hwnd), **sample(),
                     status=gui.SendMessage(hwnd, c.WM_APP+43, 0, 0),
                     state=gui.SendMessage(hwnd, c.WM_APP+44, 0, 0))
        report['visits'].append(visit)
        check(visit['status'] == 200 and not visit['state'], f'page failed: {visit}')
        # createRoot schedules the mount after the initial document arrives.
        flow.wait(lambda: page_color_bounds(capture(), dpi, FIELD), framework+' input mount', 10)
        add('Discard', 'cancel', True)
        locate('Discard','cancelled',False)
        add('Café mañana', 'first')
        add('Buy paper', 'second')
        locate('Café mañana', 'kept')
        locate('2 items left', 'count')
        send(hwnd, c.WM_KEYDOWN, c.VK_HOME, 1)
        capture().save(args.out/'tasks.png')
        checkbox(1)
        locate('1 item left','toggled')
        press('Active','active')
        locate('Buy paper','active-item')
        locate('Café mañana','active-hidden',False)
        press('Completed','completed')
        locate('Café mañana','completed-item')
        locate('Buy paper','completed-hidden',False)
        press('All','all')
        locate('Buy paper','restored')
        locate('Café mañana','restored-done')
        for index in range(2):
            if index:
                checkbox(0)
                locate('0 items left','all-done')
            x,y,_,bottom = locate('Clear completed','clear-'+str(index))
            click(x+5,(y+bottom)//2)
            locate('Café mañana' if not index else 'Buy paper','removed-'+str(index),False)
            if not index:
                locate('Buy paper','remaining')
        send(hwnd, c.WM_KEYDOWN, c.VK_HOME, 1)
        check(text(edit)==url and page_color_bounds(capture(),dpi,FIELD), 'lost editor')
        add('New entry','fresh')
        rename('New entry','Revised')
        press('×' if args.vue else 'Delete','delete')
        locate('Revised','deleted',False)
        check(page_color_bounds(capture(),dpi,FIELD),'lost editor after deletion')
    except Exception:
        bench.capture(hwnd)[0].save(args.out/'failure.png')
        raise


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--exe', type=Path, default=Path('dist/brisa.exe'))
    ap.add_argument('--out', type=Path, required=True)
    group=ap.add_mutually_exclusive_group()
    group.add_argument('--todo', action='store_true', help='Run React TodoMVC (default)')
    group.add_argument('--vue', action='store_true', help='Run Vue TodoMVC')
    group.add_argument('--svelte', action='store_true', help='Run Svelte TodoMVC')
    group.add_argument('--lit', action='store_true', help='Run Lit TodoMVC')
    args = ap.parse_args()
    os.environ['BRISA_PRIVATE'] = '1'
    args.exe, root, args.cycles = args.exe.resolve(), args.out.resolve(), 3
    args.out = root/'todo'
    args.out.mkdir(parents=True, exist_ok=False)
    user.SetProcessDpiAwarenessContext(ct.c_void_p(-4))
    route = dict(visits=[], errors=[])
    report = dict(exe_sha256=sha256(args.exe.read_bytes()).hexdigest(),
                  js_sha256=sha256(args.exe.with_name('brisa-js.dll').read_bytes()).hexdigest(),
                  routes={'todo':route})
    try:
        with (args.out/'external.csv').open('w', newline='', encoding='ascii') as f:
            writer = csv.writer(f)
            writer.writerow(bench.EXTERNAL)
            flow.run(args, 'todo', route, writer, scenario=browse)
    except Exception as exc:
        route['errors'].append(repr(exc))
    report['ok'] = not route['errors']
    (root/'summary.json').write_text(json.dumps(report, indent=2)+'\n', encoding='utf-8')
    print([v['url'] for v in route['visits']], route['errors'])
    return int(not report['ok'])


if __name__ == '__main__':
    raise SystemExit(main())
