"""python -B tests/feed_window.py --exe dist/brisa.exe

Exercise the production Windows host, loader, feed and renderer on flow's
private desktop. Only the network DLL is replaced, beside a temporary copy
of the executable. All HTTP traffic stays on an ephemeral loopback server.
"""
import argparse
import csv
import ctypes as ct
from hashlib import sha256
from http.server import BaseHTTPRequestHandler, HTTPServer
from io import BytesIO
import json
from pathlib import Path
from queue import Queue, Empty
import re
import shutil
import subprocess
from tempfile import TemporaryDirectory
from threading import Event, Thread

from PIL import Image
import win32con as c
import win32gui as gui

import bench
from controls import check, text, user
import flow
from pagination import blue, title_rows
from youtube import send


SEARCH = 'https://www.youtube.com/results?search_query=fixture'
# The first eviction drops just five rows; later ones drop a whole batch.
BATCH, WINDOW, TOTAL = 25, 120, 200

# Keep the host's URL checks and module ABI. Use the existing WinHTTP client
# with an explicit direct session and restore the logical URL on the way out.
TRANSPORT = r'''
#include "net_module.h"
#define net_post_json unused_post
#include "net.c"
#undef net_post_json

static BOOL local(const WCHAR *url, const char *body, size_t size, size_t limit,
                  const volatile LONG *gen, LONG expected, Response *out) {
    WCHAR target[URL_CAP];
    const WCHAR *path = wcschr(url + 8, L'/');
    ZeroMemory(out, sizeof *out);
    if (!path || swprintf(target, URL_CAP, L"http://127.0.0.1:%d%ls", PORT, path) < 0) return FALSE;
    BOOL ok = net_request(target, NULL, body, size, limit, gen, expected, out);
    wcscpy(out->url, url);
    return ok;
}
static BOOL get(const WCHAR *url, size_t limit, const volatile LONG *gen, LONG expected, Response *out) {
    return local(url, NULL, 0, limit, gen, expected, out);
}
__declspec(dllexport) BOOL net_post_json(const WCHAR *url, const char *body, size_t size, size_t limit,
                                        const volatile LONG *gen, LONG expected, Response *out) {
    /* Deliver even a stale success. It is the host's job to reject it. */
    (void)gen; (void)expected;
    return local(url, body, size, limit, NULL, 0, out);
}
__declspec(dllexport) const NetApi *brisa_net_v1(PDNS_QUERY_COMPLETION_ROUTINE done) {
    static const NetApi api = {get, net_free, net_close};
    (void)done;
    session = WinHttpOpen(L"Brisa fixture", WINHTTP_ACCESS_TYPE_NO_PROXY, NULL, NULL, 0);
    return session && WinHttpSetTimeouts(session, 2000, 2000, 2000, 8000) ? &api : NULL;
}
'''


def page(start):
    end = start + BATCH
    items = [{'videoRenderer': {'videoId': f'{i:011d}', 'title': {'simpleText': f'{i:03d} fixture'}}}
             for i in range(start + 1, end + 1)]
    if end < TOTAL:
        items.append({'continuationItemRenderer': {'continuationEndpoint': {
            'continuationCommand': {'token': str(end)}}}})
    if start:
        return json.dumps({'continuationItems': items}).encode()
    data = json.dumps({'contents': items})
    return ('<script>ytcfg.set({"INNERTUBE_CLIENT_VERSION":"2.20260101.00.00"});'
            f'var ytInitialData = {data};</script>').encode()


class Fixture(BaseHTTPRequestHandler):
    def reply(self, mime, data):
        self.send_response(200)
        self.send_header('Content-Type', mime)
        self.send_header('Content-Length', str(len(data)))
        self.end_headers()
        try:
            self.wfile.write(data)
        except ConnectionError:  # Navigation can cancel thumbnail requests.
            pass

    def do_GET(self):
        thumb = re.fullmatch(r'/vi/(\d{11})/default.jpg', self.path)
        if self.path == '/results?search_query=fixture':
            self.server.searches += 1
            self.reply('text/html', page(0))
        elif thumb:
            # Encode the video number in the red channel for GUI assertions.
            buf = BytesIO()
            Image.new('RGB', (120, 90), (int(thumb[1]), 171, 73)).save(buf, 'PNG')
            self.reply('image/png', buf.getvalue())
        else:
            self.send_error(404)

    def do_POST(self):
        if self.path != '/youtubei/v1/search?prettyPrint=false':
            return self.send_error(404)
        token = int(json.loads(self.rfile.read(int(self.headers['Content-Length'])))['continuation'])
        release = Event()
        self.server.tokens.append(token)
        self.server.pending.put((token, release))
        if not release.wait(6):
            return self.send_error(408)
        self.reply('application/json', page(token))

    def log_message(self, *args):
        pass


def exercise(hwnd, handle, args, server, report):
    edit = flow.wait(lambda: flow.toolbar_edit(hwnd), 'address field')
    dpi = user.GetDpiForWindow(ct.c_void_p(hwnd))

    def px(n):
        return (n * dpi + 48) // 96

    def scroll():
        _, _, maximum, view, y, _ = gui.GetScrollInfo(hwnd, c.SB_VERT, c.SIF_RANGE | c.SIF_PAGE | c.SIF_POS)
        return y, maximum + 1 - view

    def capture():
        image, _ = bench.capture(hwnd)
        return image.crop((0, px(40), image.width, image.height - px(44)))

    def titles():
        image = capture()
        # Include vertical placement in the hash, excluding the thumbnails.
        ink = blue(image.crop((0, 0, image.width // 2 - px(62), image.height)))
        return title_rows(image, px), sha256(ink.tobytes()).digest()

    def thumbnail(i, expected_y=None):
        def visible():
            image = capture()
            x = image.width // 2
            pixels = image.load()
            rows = [y for y in range(image.height) if pixels[x, y] == (i, 171, 73)]
            return rows if len(rows) > px(40) else None
        rows = flow.wait(visible, f'expected thumbnail {i}, scroll={scroll()}')
        if expected_y is not None:
            check(rows[0] == expected_y, f'thumbnail {i} at {rows[0]}, expected {expected_y}')
        return rows[0]

    def pending(expected):
        try:
            token, release = server.pending.get(timeout=4)
        except Empty:
            raise AssertionError(f'missing POST {expected}, scroll={scroll()}') from None
        check(token == expected, f'expected POST {expected}, got {token}')
        return release

    def back():
        send(hwnd, c.WM_COMMAND, flow.HOME)
        check(gui.GetWindowText(hwnd) == 'Home - Brisa' and not text(edit), 'Home failed')
        send(hwnd, c.WM_COMMAND, flow.BACK)
        check(text(edit) == SEARCH and gui.GetWindowText(hwnd) == 'YouTube · Results - Brisa',
              'Back failed to recall the search')

    gui.SendMessage(edit, c.WM_SETTEXT, 0, SEARCH)
    send(edit, c.WM_KEYDOWN, c.VK_RETURN, 1)
    flow.wait(lambda: gui.GetWindowText(hwnd) == 'YouTube · Results - Brisa', 'initial results')
    top_y = thumbnail(1)
    first_limit = scroll()[1]
    seen = set()
    for start in range(BATCH, TOTAL, BATCH):
        send(hwnd, c.WM_KEYDOWN, c.VK_END, 1)
        release = pending(start)
        old = scroll()
        check(old[0] == old[1] > 0, f'End missed the bottom: {old}')
        anchor = titles()
        check(seen.isdisjoint(anchor[0]), f'repeated titles at {start}')
        seen.update(anchor[0])
        total = start + BATCH
        if start < WINDOW < total:
            # The first five rows are about to be evicted. Returning to the
            # top must preserve them and leave the same cursor available.
            send(hwnd, c.WM_KEYDOWN, c.VK_HOME, 1)
            release.set()
            thumbnail(1, top_y)
            check(scroll() == (0, old[1]), 'pending eviction displaced the top of the list')
            send(hwnd, c.WM_KEYDOWN, c.VK_END, 1)
            release = pending(start)
            check(scroll() == old and titles() == anchor, 'retry lost the original bottom')
        if start == TOTAL - 2 * BATCH:
            # Restore the same URL while the old worker is still blocked.
            # Back must retry the same cursor and ignore the late reply.
            back()
            release.set()
            release = pending(start)
            check(scroll() == old and titles() == anchor, 'stale POST changed the restored list')
        release.set()
        flow.wait(lambda: scroll() != old, f'continuation {start} did not update the view')
        y, limit = scroll()
        if start == BATCH:
            row_height, remainder = divmod(limit - first_limit, BATCH)
            check(row_height > 0 and not remainder, 'expected uniform fixture row heights')
        expected_limit = first_limit + (min(total, WINDOW) - BATCH) * row_height
        check((y, limit) == (expected_limit - BATCH * row_height, expected_limit),
              f'{total} results: wrong scroll or window size: {(y, limit)}, expected limit {expected_limit}')
        thumbnail(start)
        check(titles() == anchor, f'{total} results: visible titles moved or changed on append')
        first = max(1, total - WINDOW + 1)
        if total > WINDOW:
            send(hwnd, c.WM_KEYDOWN, c.VK_HOME, 1)
            thumbnail(first, top_y)
        report['windows'].append(dict(first=first, total=total, y=y, limit=limit))

    send(hwnd, c.WM_KEYDOWN, c.VK_END, 1)
    bottom_y = thumbnail(TOTAL)
    saved = scroll(), titles()
    back()
    thumbnail(TOTAL, bottom_y)
    check((scroll(), titles()) == saved, 'Back lost the final window or anchor')
    check(server.searches == 1 and server.pending.empty(), 'unexpected refetch or extra continuation')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--exe', type=Path, default=Path('dist/brisa.exe'))
    args = parser.parse_args()
    args.cycles = 0
    user.SetProcessDpiAwarenessContext(ct.c_void_p(-4))
    report = dict(windows=[], errors=[], tokens=[])
    with TemporaryDirectory(prefix='BrisaFeed-') as tmp, HTTPServer(('127.0.0.1', 0), Fixture) as server:
        args.out = Path(tmp)
        args.exe = shutil.copyfile(args.exe, args.out / 'brisa.exe')
        binary = args.exe.read_bytes()
        check('brisa-net.dll'.encode('utf-16le') in binary, 'requires the DLL transport build')
        report['sha256'] = sha256(binary).hexdigest()
        subprocess.run(['gcc', '-std=c11', '-Os', '-shared', '-I', Path(__file__).resolve().parents[1],
                        f'-DPORT={server.server_port}', '-x', 'c', '-', '-o', 'brisa-net.dll', '-lwinhttp'],
                       input=TRANSPORT, text=True, cwd=tmp, check=True)
        server.pending, server.tokens, server.searches = Queue(), report['tokens'], 0
        worker = Thread(target=server.serve_forever, args=(.05,), daemon=True)
        worker.start()
        try:
            with (args.out / 'external.csv').open('w', newline='') as output:
                flow.run(args, server, report, csv.writer(output), scenario=exercise)
        except Exception as exc:
            report['errors'].append(f'{type(exc).__name__}: {exc}')
        finally:
            server.shutdown()
            worker.join()
    report['ok'] = not report['errors']
    print(json.dumps(report, indent=2))
    return int(not report['ok'])


if __name__ == '__main__':
    raise SystemExit(main())
