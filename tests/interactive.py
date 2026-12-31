"""Drive public web apps with only native Brisa window messages and visible pixels."""
import argparse
import csv
import ctypes as ct
from contextlib import contextmanager
from hashlib import sha256
from html.parser import HTMLParser
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
from threading import Thread
from urllib.parse import quote, urljoin

import win32con as c
import win32gui as gui

import bench
from controls import check, text, user
import flow
import reading
from search_bar import FIELD, page_color_bounds
from youtube import send


@contextmanager
def replay(pages):
    class Handler(BaseHTTPRequestHandler):
        def do_GET(self):
            page = pages.get(self.path)
            if page is None:
                self.send_error(404)
                return
            self.send_response(200)
            self.send_header('Content-Type', 'text/html; charset=utf-8')
            self.send_header('Content-Length', str(len(page)))
            self.end_headers()
            self.wfile.write(page)

    with ThreadingHTTPServer(('127.0.0.1', 0), Handler) as server:
        Thread(target=server.serve_forever, daemon=True).start()
        try:
            yield f'http://127.0.0.1:{server.server_port}'
        finally:
            server.shutdown()


@contextmanager
def reddit_capture(path, report):
    # Original HTML, served verbatim. Never count a replay as a live visit.
    page = path.read_bytes()
    digest = sha256(page).hexdigest()
    check(digest == 'c0879b0367e83e0893c201363f78f1bf28a52e4d05f3910428545bad19e08d09', 'wrong r/Python capture')
    report.update(replay=True, source='https://github.com/adbar/trafilatura/blob/master/tests/eval/reddit.com.init.html.gz',
                  html_sha256=digest, html_bytes=len(page), comment_nodes=page.count(b'data-test-id="comment"'))
    route='/archive/r/Python/1bbbwk/'
    with replay({route:page}) as origin:
        yield origin+route


class RedditHTML(HTMLParser):
    def __init__(self, raw):
        super().__init__()
        self.posts, self.comments, self.comment = [], [], None
        self.feed(raw.decode('utf-8'))
        self.close()

    def handle_starttag(self, tag, attrs):
        attrs = dict(attrs)
        if tag == 'shreddit-post':
            self.posts.append(attrs)
        elif tag == 'shreddit-comment':
            self.depth = int(attrs['depth'])
        elif attrs.get('slot') == 'comment':
            self.comment = self.depth

    def handle_data(self, s):
        if self.comment is not None and s.strip():
            self.comments.append((self.comment, ' '.join(s.split())[:32]))
            self.comment = None


def modern_reddit(folder, report):
    raw = 'https://raw.githubusercontent.com/'
    readit = raw+'njhurst/readit/d6fc14493ed74430d76cc9f634c42d111a99e349/test/fixtures/'
    stealth = raw+'haasanen/cosmosapps_stealth/da7b6a01dcbbd8a477dd1135c831dfcd3c6f5f44/app/src/test/resources/reddit_ssr/'
    sources = [('njhurst-',readit,'listing','23fd505c098323b5e591a7eb1b7f9b5c78c8f8091992c6ca13b4bb8e364b544d'),
               ('njhurst-',readit,'page','99a689ba8c652f8f06411e6ef6b9e3dffa2ce1378dc2f499d805813fa1b50c01'),
               ('haasanen-',stealth,'text_post_detail_war_dogs','0252eca86be4386259212bc1ec66a7f33ec1e7a0eb9e986d83ba0bfb8529450d')]
    pages, docs = {}, []
    report.update(replay=True, sources=[])
    for prefix, url, name, digest in sources:
        path = folder / (prefix+name+'.html')
        data = path.read_bytes()
        check(sha256(data).hexdigest()==digest, 'changed capture: '+str(path))
        doc = RedditHTML(data)
        route = doc.posts[0]['permalink'] if docs else '/r/programming/'
        pages[route] = data
        report['sources'].append(dict(url=url+name+'.html', sha256=digest, size=len(data), route=route,
                                      posts=len(doc.posts), comments=len(doc.comments)))
        docs.append(doc)
    check([len(d.posts) for d in docs]==[24,1,1] and [len(d.comments) for d in docs]==[0,4,25], 'capture counts')
    check(docs[0].posts[0]['permalink']==docs[1].posts[0]['permalink'], 'wrong destination')
    return pages, docs


def browse(hwnd, handle, args, site, report):
    edit = flow.wait(lambda: flow.toolbar_edit(hwnd), 'address')
    go = gui.GetDlgItem(hwnd, flow.GO)
    dpi = user.GetDpiForWindow(ct.c_void_p(hwnd))

    def shot(label):
        image = bench.capture(hwnd, client_repaint=True)[0]
        image.save(args.out / (label + '.png'))
        return image

    def visit(url, label, navigate=True):
        def sample():
            return reading.latest(args.out / 'internal.csv') or {}
        start = sample().get('ms', 0)
        if navigate:
            gui.SendMessage(edit, c.WM_SETTEXT, 0, url)
            send(edit, c.WM_KEYDOWN, c.VK_RETURN, 1)
        flow.wait(lambda: text(edit) == url and gui.GetWindowText(hwnd) != 'Loading... - Brisa'
                  and sample().get('ms', 0) > start and sample().get('phase') in (3, 4), label, 20)
        row = dict(url=text(edit), title=gui.GetWindowText(hwnd), **sample(),
                   status=gui.SendMessage(hwnd, c.WM_APP+43, 0, 0),
                   state=gui.SendMessage(hwnd, c.WM_APP+44, 0, 0))
        report['visits'].append(row)
        shot(label)
        return row

    def locate(query, label, visible=True, deferred=False, occurrence=1):
        send(hwnd, c.WM_KEYDOWN, c.VK_F3, 1)
        check(text(go) == 'Search', 'Find unavailable')
        gui.SendMessage(edit, c.WM_SETTEXT, 0, query)
        def find():
            send(edit, c.WM_KEYDOWN, c.VK_RETURN, 1)
            return page_color_bounds(bench.capture(hwnd, client_repaint=True)[0], dpi, (255, 227, 124))
        if deferred:
            flow.wait(find, 'delayed render: '+query)
        else:
            send(edit, c.WM_KEYDOWN, c.VK_RETURN, 1)
        for _ in range(1, occurrence):
            send(edit, c.WM_KEYDOWN, c.VK_F3, 1)
        bounds = page_color_bounds(shot(label), dpi, (255, 227, 124))
        report[label] = dict(query=query, bounds=bounds)
        if visible is not None:
            check(bool(bounds) == visible, f'{query}: expected visible={visible}, got {bounds}')
        gui.SendMessage(edit, c.WM_SETTEXT, 0, '')
        send(edit, c.WM_KEYDOWN, c.VK_RETURN, 1)
        send(edit, c.WM_KEYDOWN, c.VK_ESCAPE, 1)
        return bounds

    def click(x, y):
        point = (y << 16) | x
        send(hwnd, c.WM_LBUTTONDOWN, c.MK_LBUTTON, point)
        send(hwnd, c.WM_LBUTTONUP, 0, point)

    def press(query, label, occurrence=1):
        x, y, right, bottom = locate(query, label, occurrence=occurrence)
        click((x+right)//2, (y+bottom)//2)

    def change(index, before, value, label, cancel=False):
        bounds = page_color_bounds(shot(label+'-before'), dpi, FIELD)
        check(bounds, 'missing textarea')
        x, y, _, bottom = bounds
        click(x+12, bottom-14 if index else y+14)
        editors = []
        def collect(w, _):
            if gui.GetClassName(w).lower() == 'edit' and w != edit and gui.IsWindowVisible(w):
                editors.append(w)
            return True
        gui.EnumChildWindows(hwnd, collect, None)
        check(len(editors) == 1 and text(go) == 'Apply', 'multiline editor missing')
        area = editors[0]
        if before is None:
            buf = ct.create_unicode_buffer(32768)
            n = user.SendMessageW(ct.c_void_p(area), c.WM_GETTEXT, len(buf), buf)
            check(n > 4095 and buf.value.startswith('---\r\n__Advertisement') and 'Footnotes' in buf.value,
                  'incomplete initial example: '+str(n))
            report['example_units'] = n
        else:
            check(text(area) == before, 'incorrect field contents: '+repr(text(area)))
        gui.SendMessage(area, c.WM_SETTEXT, 0, value)
        check(text(area) == value, 'edit failed')
        if cancel:
            send(hwnd, c.WM_KEYDOWN, c.VK_ESCAPE, 1)
        else:
            send(hwnd, c.WM_COMMAND, flow.GO, 0)
        check(not gui.IsWindowVisible(area) and text(go) == 'Go', 'edit not closed')
        shot(label)

    try:
        flow.wait(lambda: gui.GetWindowText(hwnd) == 'Home - Brisa', 'Home')
        if site == 'diff':
            url = 'https://incaseofstairs.com/jsdiff/'
            start = visit(url, 'initial')
            check(start['title'] == 'Diff Chars - Brisa', 'initial diff not computed')
            for mode in ('Words', 'Lines', 'Patch'):
                press(mode, mode.lower())
                check(gui.GetWindowText(hwnd) == 'Diff '+mode+' - Brisa', 'mode: '+mode)
            locate('-restaurant', 'old')
            locate('+aura', 'new')
            change(0, 'restaurant', 'unexpected', 'cancel', True)
            left, right = 'Café\r\nOld line\r\nEnd', 'Café\r\nNew line\r\nEnd'
            change(0, 'restaurant', left, 'first')
            change(1, 'aura', right, 'second')
            locate('-Old line', 'removed')
            locate('+New line', 'added')
            locate('@@ -1,3 +1,3 @@', 'hunk')
            locate('+aura', 'replaced', False)
            image = shot('patch')
            for color in [(250, 218, 215), (234, 242, 194)]:
                check(page_color_bounds(image, dpi, color), 'missing change color: '+str(color))
            change(1, right, left, 'identical')
            locate('-Old line', 'unchanged', False)
            check(text(edit) == url, 'unexpected navigation')
        elif site == 'markdown':
            url = 'https://markdown-it.github.io/'
            start = visit(url, 'initial')
            check(start['status'] == 200 and not start['state'], 'markdown-it unavailable')
            locate('Footnotes', 'example')
            send(hwnd, c.WM_KEYDOWN, c.VK_HOME, 1)
            sample = '## Café **Brisa**\r\n\r\n~~gone~~ (c) 2026\r\n\r\n```js\r\nconst k = 42;\r\n```'
            change(0, None, sample, 'markdown')
            locate('Café Brisa', 'heading', deferred=True)
            locate('gone © 2026', 'typography')
            locate('const k = 42;', 'code')
            press('source', 'source-tab')
            locate('<strong>Brisa</strong>', 'html-heading')
            locate('<s>gone</s>', 'html-strike')
            locate('class="hljs-keyword">const</span>', 'highlighted')
            press('debug', 'debug-tab')
            locate('"type": "heading_open"', 'token')
            locate('"type": "fence"', 'code-token')
            press('clear', 'clear')
            locate('"type": "fence"', 'cleared', False)
            check(text(edit) == url, 'unexpected navigation')
        elif site == 'caniuse':
            url = 'https://caniuse.com/fetch'
            start = visit(url, 'initial')
            check(start['status'] == 200 and not start['state'], 'Can I Use unavailable')
            locate('A modern replacement for XMLHttpRequest.', 'description', deferred=True)
            locate('Chrome', 'chrome')
            version = locate('4 - 39', 'versions')
            table = shot('support-table')
            colors = [(196,66,48), (128,115,1), (42,132,54)]
            report['support_colors'] = [page_color_bounds(table,dpi,color) for color in colors]
            check(all(report['support_colors']), 'missing support category: '+str(report['support_colors']))
            ink = table.crop(version).convert('RGB').getcolors(maxcolors=table.width*table.height)
            check(sum(n for n,pixel in ink if pixel==colors[0])>50 and sum(n for n,pixel in ink if min(pixel)>210)>6,
                  'unreadable version text with Find closed')
            locate('Partial support', 'partial')
            locate('Safari on iOS', 'mobile')
            locate('dom.fetch.enabled', 'notes')
            send(hwnd, c.WM_KEYDOWN, c.VK_HOME, 1)
            bounds = page_color_bounds(shot('search'), dpi, FIELD)
            check(bounds, 'missing search field')
            x, y, _, bottom = bounds
            click(x+10, (y+bottom)//2)
            check(text(go) == 'Apply', 'search editor not bound')
            gui.SendMessage(edit, c.WM_SETTEXT, 0, 'web-bluetooth')
            send(edit, c.WM_KEYDOWN, c.VK_RETURN, 1)
            check(text(go) == 'Go' and text(edit) == url, 'unexpected navigation')
            locate('Allows web sites to communicate over GATT', 'bluetooth', deferred=True)
            locate('A modern replacement for XMLHttpRequest.', 'replaced', False)
            locate('Safari on iOS', 'second-table')
            shot('bluetooth-table')
            locate('navigator.bluetooth', 'bluetooth-notes')
        elif site == 'json':
            url = 'https://www.jsondiff.com/'
            start = visit(url, 'initial')
            check(start['status'] == 200 and not start['state'], 'JSON Diff unavailable')
            left = '{"a":1,"b":true,"z":"old"}'
            right = '{"a":2,"b":"true"}'
            change(0, '', left, 'first')
            change(1, '', right, 'second')
            press('Compare','compare',3)
            locate('Found 3 differences', 'count')
            locate('1 missing property', 'missing')
            locate('1 incorrect type', 'type')
            locate('1 unequal value', 'value')
            locate('1 of 3', 'selected')
            def toggle_missing(on):
                suffix = 'on' if on else 'off'
                press('1 missing property', 'missing-'+suffix)
                area = locate('"z": "old"', 'z-'+suffix)
                colors = shot('filtered-'+suffix).crop(area).convert('RGB').getcolors(100000)
                green = sum(n for n, rgb in colors if rgb == (0,128,0))
                report['green_'+suffix] = green
                check((green>0)==on, 'missing property filter had no effect')
            toggle_missing(False)
            toggle_missing(True)
            def check_filter(label, query, row, color):
                for state, expected in [('before', color), ('off', (243,246,249)), ('on', color)]:
                    step = label+'-'+state
                    if state != 'before':
                        press(query, step)
                    area = locate(row, 'row-'+step)
                    check(text(go) == 'Go', 'Find still open: '+step)
                    crop = shot('filtered-'+step).crop(area).convert('RGB')
                    pixels, background = max(crop.getcolors(crop.width*crop.height))
                    report['background-'+step] = dict(rgb=background, pixels=pixels)
                    check(background == expected and pixels > crop.width*crop.height//2,
                          f'{step}: expected {expected} behind {row}, got {background} ({pixels} pixels)')
            # The selected row is blue regardless of its filter. Measure the other row.
            check_filter('type', '1 incorrect type', '"b": true', (252,240,240))
            press('"b": true', 'pick')
            locate('2 of 3', 'second-change')
            check_filter('value', '1 unequal value', '"a": 1', (235,235,238))
            press('Perform a new diff','reset')
            change(1, right, '{"z":"old","b":true,"a":1}', 'equal')
            press('Compare','again',3)
            locate('semantically identical', 'same')
            press('Perform a new diff','reset-again')
            a = {f'key{i:02d}':i for i in range(56)}
            b = dict(a, key02=-2, key28=-28, key53=-53)
            change(0, left, json.dumps(a), 'large-left')
            change(1, '{"z":"old","b":true,"a":1}', json.dumps(b), 'large-right')
            press('Compare','third',3)
            locate('Found 3 differences', 'large-count')
            def jump(label, arrow, expected):
                step = ('next-' if arrow=='>' else 'previous-') + expected
                locate(label, 'toolbar-'+step)
                before = reading.scroll_pos(hwnd,c.SB_VERT)
                press(arrow, 'arrow-'+step)
                after = reading.scroll_pos(hwnd,c.SB_VERT)
                report['jump-'+step] = [before,after]
                image = shot('jump-'+step)
                selected = page_color_bounds(image,dpi,(204,238,255))
                check(0 < after < before and selected and selected[1] < 80*dpi/96,
                      'scrollTo did not position the selected row: '+str((before,after,selected)))
                locate('"'+expected+'"', 'target-'+step)
            jump('1 of 3','>','key28')
            jump('2 of 3','>','key53')
            jump('3 of 3','<','key28')
            locate('2 of 3', 'previous')
            check(text(edit) == url, 'unexpected navigation')
        elif site == 'commonmark':
            url = 'https://spec.commonmark.org/dingus/'
            start = visit(url, 'initial')
            check(start['status'] == 200 and not start['state'], 'commonmark.js unavailable')
            flow.wait(lambda: page_color_bounds(bench.capture(hwnd, client_repaint=True)[0], dpi, FIELD),
                      'preview load and editor binding')
            locate('JavaScript reference implementation.', 'example', deferred=True)
            press('clear', 'clear-example')
            locate('JavaScript reference implementation.', 'empty', False)
            sample = '## Café **Brisa**\r\n\r\n"Hello" -- one...\r\n\r\n- alpha\r\n- beta'
            change(0, '', sample, 'markdown')
            locate('Café Brisa', 'heading', deferred=True)
            locate('"Hello" -- one...', 'straight')
            press('Smart punctuation', 'smart')
            locate('“Hello” – one…', 'typography')
            shot('preview')
            locate('<strong>Brisa</strong>', 'html-inactive', False)
            press('HTML', 'html-tab')
            locate('<h2>Café <strong>Brisa</strong></h2>', 'html-heading')
            locate('<li>beta</li>', 'html-list')
            shot('html')
            press('AST', 'tree-tab')
            locate('<heading level="2">', 'tree-heading')
            locate('<text>Brisa</text>', 'tree-value')
            locate('<list type="bullet" tight="true">', 'tree-list')
            shot('ast')
            press('Preview', 'preview-tab')
            locate('“Hello” – one…', 'restored')
            press('clear', 'clear')
            locate('Café Brisa', 'removed', False)
            check(text(edit) == url, 'unexpected navigation')
        elif site == 'math':
            url = 'https://mathjs.org/'
            start = visit(url, 'initial')
            check(start['status'] == 200 and not start['state'], 'math.js unavailable')
            locate('a = 5.08 cm + 2 inch', 'examples')

            def evaluate(expression, result, name):
                locate('Shortcut keys:', name+'-position')
                send(hwnd, c.WM_VSCROLL, c.SB_LINEUP, 0)
                send(hwnd, c.WM_VSCROLL, c.SB_LINEUP, 0)
                bounds = page_color_bounds(shot(name+'-input'), dpi, FIELD)
                check(bounds, 'missing math.js command line')
                x, y, _, bottom = bounds
                click(x+12, (y+bottom)//2)
                check(text(go) == 'Apply' and not text(edit), 'expression not editable')
                gui.SendMessage(edit, c.WM_SETTEXT, 0, expression)
                send(edit, c.WM_KEYDOWN, c.VK_RETURN, 1)
                check(text(edit) == url and text(go) == 'Go', 'unexpected navigation')
                if result:
                    locate(result, name)
                else:
                    locate('4.31649e+5', name, False)

            evaluate('M = [17, 5; 8, 41]', '[[17, 5], [8, 41]]', 'matrix')
            evaluate('det(M)^2', '4.31649e+5', 'determinant')
            evaluate('123.45 km to m', '1.2345e+5 m', 'units')
            evaluate("derivative('7*x^4 + 13*x', 'x')", '28 * x ^ 3 + 13', 'symbolic')
            evaluate("simplify('2*x + 3*x - 5 + 4*x')", '9 * x - 5', 'simplified')
            locate('M = [17, 5; 8, 41]', 'history')
            shot('calculations')
            evaluate('clear', None, 'cleared')
            locate('1.2345e+5 m', 'cleared-units', False)
        elif site == 'hn':
            url = 'https://news.ycombinator.com/item?id=8863'
            start = visit(url, 'discussion')
            check(start['status'] == 200 and not start['state'], 'discussion unavailable')
            root = 'I have a few qualms with this app:'
            child = 'many people want something plug and play'
            locate(root, 'parent')
            locate(child, 'reply')
            press('[–]', 'collapse')
            shot('collapsed')
            locate(root, 'hidden-parent', False)
            locate(child, 'hidden-reply', False)
            press('[3 more]', 'expand')
            locate(root, 'restored-parent')
            locate(child, 'restored-reply')
            check(text(edit) == url, 'unexpected navigation')
        elif site == 'reddit-modern':
            pages, (listing, thread, linux) = modern_reddit(args.capture.parent, report)
            def replies(doc, name):
                offsets = []
                for i,(depth,passage) in enumerate(doc.comments):
                    rect = locate(passage, name+'-comment-%02d'%(i+1))
                    offsets.append((depth,rect[0]))
                report[name+'-positions'] = offsets
                base = offsets[0][1]
                check(all(abs(x-base-round(depth*22*dpi/96))<=1 for depth,x in offsets), 'wrong indentation: '+str(offsets))
            with replay(pages) as origin:
                home = origin+'/r/programming/'
                row = visit(home,'listing')
                check(row['status']==200 and not row['state'], 'missing listing')
                for i, post in enumerate(listing.posts):
                    locate(post['post-title'][:42], 'post-%02d'%(i+1))
                locate('106 points','score')
                press('4 comments','open-thread')
                row = visit(origin+thread.posts[0]['permalink'],'thread',False)
                check(row['status']==200 and not row['state'], 'missing discussion')
                locate('DanielRosenwasser','author')
                locate('npm install -D typescript@rc','excerpt')
                replies(thread,'typescript')
                locate('import type Foo from "bar"','example')
                gui.SendMessage(hwnd,c.WM_COMMAND,flow.BACK)
                row = visit(home,'back',False)
                check(row['status']==200,'listing not restored')
                locate(listing.posts[-1]['post-title'],'last')
                row = visit(origin+linux.posts[0]['permalink'],'linux')
                check(row['status']==200 and not row['state'], 'missing text post')
                locate('Basically the title. I’ve been a Linux user','opening')
                locate('the only way to actually fight for more support','closing')
                replies(linux,'linux')
                shot('last-replies')
        elif site == 'pinterest':
            base = 'https://co.pinterest.com/'
            def photos(count,label,board=False):
                # Image counts include cached rows outside the viewport. For
                # boards, require actual photographic detail in four columns.
                points = []
                def decoded():
                    row = reading.latest(args.out/'internal.csv') or {}
                    if row.get('images',0)<count or row.get('phase')!=3:
                        return None
                    image = bench.capture(hwnd,client_repaint=True)[0].convert('RGB')
                    page = image.crop((0,round(44*dpi/96),image.width,image.height-round(50*dpi/96)))
                    # Even one partly visible loading tile covers thousands of
                    # pixels. Ignore isolated matching pixels within real photos.
                    colors = dict((rgb,n) for n,rgb in page.getcolors(page.width*page.height))
                    row['placeholder_pixels'] = colors.get((239,243,245),0)
                    if row['placeholder_pixels']>round(1800*(dpi/96)**2):
                        return None
                    if board:
                        row['photo_fraction']=round(1-colors.get((255,255,255),0)/(page.width*page.height),3)
                        if row['photo_fraction']<.45:
                            return None
                        points.clear()
                        stride=art[0]-animals[0]
                        for col in range(4):
                            x=animals[0]+col*stride+stride//2
                            for y in range(image.height-round(175*dpi/96),round(95*dpi/96),-48):
                                if image.crop((x-32,y-32,x+32,y+32)).getcolors(512) is None:
                                    points.append((x,y))
                                    break
                        if len(points)<4:
                            return None
                        row['photo_centers']=points[:]
                    return row
                report[label] = flow.wait(decoded,'images: '+label,20)
                shot(label)
                return points
            start=visit(base,'home')
            check(start['status']==200 and start['state']!=2,'home unavailable')
            # Pinterest rotates between a full home page and a bare shell.
            box=locate('Explorar','home-explore',visible=None)
            if box:
                click((box[0]+box[2])//2,(box[1]+box[3])//2)
            else:
                press('Explore Pinterest ideas','explore')
            row=visit(base+'ideas/','ideas',False)
            check(row['status']==200 and not row['state'],'ideas unavailable')
            locate('Explora por categoría','categories')
            animals=locate('Animals','animals-link')
            art=locate('Art','art-link')
            check(art[0]>animals[0] and abs(art[1]-animals[1])<4,'categories not in columns')
            locate('Explora por categoría','category-row')
            photos(8,'gallery')
            animals=locate('Animals','animals-click')
            click((animals[0]+animals[2])//2,(animals[1]+animals[3])//2)
            row=visit(base+'ideas/animals/925056443165/','animals',False)
            check(row['status']==200 and not row['state'],'category unavailable')
            locate('Explora tableros de Animals','boards')
            locate('Funny animal memes','other-board')
            locate('Explora tableros de Animals','first-boards')
            photos(6,'animal-photos')
            press('Cute animal collages','board-link')
            row=visit(base+'collages/cute-animal-collages/','board',False)
            check(row['status']==200 and not row['state'],'board unavailable')
            locate('Cute animal collages','board-title')
            send(hwnd,c.WM_KEYDOWN,c.VK_END,1)
            points=photos(6,'pins',True)
            saved=reading.scroll_pos(hwnd,c.SB_VERT)
            click(*points[0])
            image_url=flow.wait(lambda: text(edit) if text(edit).startswith('https://i.pinimg.com/') else None,'photo URL')
            row=visit(image_url,'opened-image',False)
            check(row['status']==200 and row['images']==1 and not row['state'],'photo unavailable')
            gui.SendMessage(hwnd,c.WM_COMMAND,flow.BACK)
            row=visit(base+'collages/cute-animal-collages/','back-to-pins',False)
            check(row['status']==200 and reading.scroll_pos(hwnd,c.SB_VERT)==saved,'board position lost')
            gui.SendMessage(hwnd,c.WM_COMMAND,flow.BACK)
            row=visit(base+'ideas/animals/925056443165/','back',False)
            check(row['status']==200 and not row['state'],'back failed')
            locate('Explora tableros de Animals','back-boards')
            row=visit(base+'pinterest/','profile')
            check(row['status']==200 and not row['state'],'profile unavailable')
            locate('Find your reason to go offline','bio')
            locate('Tang It sour recipes','profile-board')
            locate('Find your reason to go offline','profile-start')
            photos(6,'profile-gallery')
            press('Swan Affair is your new favorite aesthetic','swan-link')
            row=visit(base+'pinterestpredicts/swan-affair-is-your-new-favorite-aesthetic/','swan',False)
            check(row['status']==200 and not row['state'],'profile navigation failed')
            locate('Swan Affair is your new favorite aesthetic','swan-title')
            send(hwnd,c.WM_KEYDOWN,c.VK_END,1)
            # A partial final row can leave only five pictures in view. Check
            # the preceding full rows with the same four-column requirements.
            bottom=reading.scroll_pos(hwnd,c.SB_VERT)
            send(hwnd,c.WM_KEYDOWN,c.VK_PRIOR,1)
            check(0<reading.scroll_pos(hwnd,c.SB_VERT)<bottom, 'board did not scroll up')
            photos(6,'swan-pins',True)
        elif site == 'reddit-archive':
            with reddit_capture(args.capture, report) as url:
                row = visit(url, 'archive')
                check(row['status']==200 and not row['state'], 'capture did not render')
                locate('opinion on what to include', 'topic')
                locate('packaging and publishing on PyPI', 'body')
                shot('original-post')
                locate('Leave the __init__.py blank', 'list')
                locate('And the Stack Overflow posts I mentioned', 'post-edit')
                # Unique passages from each delivered comment, in document order.
                # The discussion link advertises 50 comments; only 19 are in this file.
                comments = [
                    'I tend toward option 3 for my own work', 'flat is better than nested',
                    'I think this is a very bad idea', 'I do similar things',
                    'You stick important parameters', "Don't forget __doc__", "I've been trying to get my head around",
                    'Option 3 is definitely how this should work', 'You are writing an API to your package',
                    'I like importing key functions and classes', 'Nothing. Explicit is better than implicit',
                    'I recommend option 1 for most cases', "I'm personally a fan of how Werkzeug",
                    'Well that is rather clever', 'Any chance you could post/add', 'Hi, I edited them into the post',
                    'Exposing the internal package structure', 'a good writeup about the file structure',
                    'http://docs.python.org/2/tutorial/modules.html#packages']
                check(len(comments)==report['comment_nodes'], 'comment count changed')
                report['comment_left'] = []
                for i, query in enumerate(comments, 1):
                    box = locate(query, 'comment-%02d'%i)
                    report['comment_left'].append(box[0])
                    if i==1:
                        locate('from bigstuff import Stuffinator, Stuffinatrix', 'example')
                        shot('conversation')
                edges = report['comment_left']
                check(edges[1]-edges[0] >= round(16*dpi/96), 'missing reply indentation')
                replies = {2,3,4,6,7,9,14,16,19}
                check(edges == [edges[int(i in replies)] for i in range(1,20)], 'wrong comment levels: '+str(edges))
                locate('View entire discussion (50 comments)', 'end')
                check(text(edit) == url, 'unexpected navigation')
                # Only this thread was saved: test the real link and Back, without
                # supplying invented replies for the absent continuation.
                edge = locate('Continue this thread', 'thread-link')
                saved = reading.scroll_pos(hwnd,c.SB_VERT)
                click((edge[0]+edge[2])//2,(edge[1]+edge[3])//2)
                path = '/r/Python/comments/1bbbwk/whats_your_opinion_on_what_to_include_in_init_py/c95ey1k'
                row = visit(urljoin(url,path),'missing-continuation',False)
                check(row['status']==404, 'unexpected continuation response')
                gui.SendMessage(hwnd,c.WM_COMMAND,flow.BACK)
                row = visit(url,'restored',False)
                check(row['status']==200 and reading.scroll_pos(hwnd,c.SB_VERT)==saved, 'thread position lost')
        elif site == 'reddit':
            base = 'https://www.reddit.com/'
            report.update(replay=False, live_feed_verified=False, metadata_previews=0)
            for page, label in [('', 'home'), ('r/programming/', 'subreddit')]:
                row = visit(base+page, label)
                row['kind'] = {2:'verification', 1:'empty shell'}.get(row['state'], 'unverified content')
                check(row['status']>0, 'missing HTTP response: '+label)
            for community, path, title, author in [
                ('reddit', 'tqbf9w/bringing_back_rplace/', 'Bringing Back r/place', 'crowd__pleaser'),
                ('askscience', '6gbjny/what_happens_if_you_let_a_chess_ai_play_itself_is/',
                 'What happens if you let a chess AI play itself?', 'Exod124')]:
                url = base+'r/'+community+'/comments/'+path
                row = visit(url, community+'-post')
                row['kind'] = 'verification' if row['state']==2 else 'direct response'
                if row['state'] == 2:
                    # Only the browser's public preview link. Do not touch the verification form.
                    press('Open public Reddit preview', community+'-link')
                    row = visit(base+'oembed?url='+quote(url, safe=''), community+'-preview', False)
                    check(row['status'] == 200 and not row['state'], 'preview unavailable')
                    locate('Reddit public preview', community+'-metadata')
                    row['kind'] = 'oEmbed metadata'
                    report['metadata_previews'] += 1
                locate(title, community+'-title')
                locate('u/'+author, community+'-author')
                locate('r/'+community, community+'-community')
    except Exception:
        shot('failure')
        raise


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('site', choices=['diff', 'math', 'hn', 'reddit', 'reddit-archive', 'reddit-modern', 'pinterest', 'commonmark', 'markdown', 'json', 'caniuse'])
    p.add_argument('--capture', type=Path, default=Path('results/compat21/trafilatura-reddit.html'))
    p.add_argument('--exe', type=Path, default=Path('dist/brisa.exe'))
    p.add_argument('--out', type=Path, required=True)
    args = p.parse_args()
    args.exe, args.out, args.cycles = args.exe.resolve(), args.out.resolve(), 20
    args.out.mkdir(parents=True, exist_ok=False)
    os.environ['BRISA_PRIVATE'] = '1'
    user.SetProcessDpiAwarenessContext(ct.c_void_p(-4))
    report = dict(exe_sha256=sha256(args.exe.read_bytes()).hexdigest(),
                  js_sha256=sha256(args.exe.with_name('brisa-js.dll').read_bytes()).hexdigest(),
                  image_sha256=sha256(args.exe.with_name('brisa-image.dll').read_bytes()).hexdigest(),
                  net_sha256=sha256(args.exe.with_name('brisa-net.dll').read_bytes()).hexdigest(),
                  visits=[], errors=[])
    try:
        with (args.out/'external.csv').open('w', newline='', encoding='ascii') as f:
            writer = csv.writer(f)
            writer.writerow(bench.EXTERNAL)
            flow.run(args, args.site, report, writer, scenario=browse)
    except Exception as exc:
        report['errors'].append(repr(exc))
    report['ok'] = not report['errors']
    if args.site == 'reddit':
        report['scope'] = 'Check HTTP responses and public metadata only. A pass does not verify a live feed or comments.'
    (args.out/'summary.json').write_text(json.dumps(report, indent=2)+'\n', encoding='utf-8')
    print([v['title'] for v in report['visits']], report['errors'], report.get('lifetime'))
    return int(not report['ok'])


if __name__ == '__main__':
    raise SystemExit(main())
