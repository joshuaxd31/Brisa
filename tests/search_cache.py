"""Check Previous, Back and F5 with a contradictory display counter on loopback."""
import argparse
import csv
import ctypes as ct
from hashlib import sha256
from http.server import HTTPServer
import json
import os
from pathlib import Path
import shutil
import subprocess
from tempfile import TemporaryDirectory
from threading import Thread
from urllib.parse import parse_qs, urlsplit

import win32con as c
import win32gui as gui

import bench
from controls import check, user
from feed_window import Fixture, TRANSPORT
import flow
import pagination
from youtube import send


def page(offset):
    def form(direction, start, count):
        fields = dict(q=pagination.WEB, s=start, dc=count, kl='wt-wt')
        inputs = ''.join(f'<input type=hidden name="{k}" value="{v}">' for k,v in fields.items())
        return f'<form class="{direction}_form" action="/lite/" method=post>{inputs}</form>'

    controls = {0: form('next', 10, 12), 10: form('prev', 0, 1) + form('next', 25, 27),
                25: form('prev', 10, 11) + form('next', 40, 42)}[offset]
    links = ''.join(f'<p><a href="https://example.org/{i}">Result {i}</a></p>'
                    for i in range(offset, offset+48))
    body = f'<title>{pagination.WEB} at DuckDuckGo</title><body>{links}{controls}</body>'.encode()
    return body.ljust(48 * 1024, b' ')


class Results(Fixture):
    def do_GET(self):
        parsed = urlsplit(self.path)
        query = parse_qs(parsed.query)
        if parsed.path != '/lite/' or query.get('q') != [pagination.WEB]:
            return self.send_error(404)
        offset = int(query.get('s', ['0'])[0])
        self.server.offsets.append(offset)
        self.reply('text/html; charset=utf-8', page(offset))


def exercise(hwnd, handle, args, server, report):
    pagination.browse(hwnd, handle, args, None, report)
    check(not report['errors'] and server.offsets == [0, 10, 25], 'unexpected requests on Previous or Back')
    send(hwnd, c.WM_KEYDOWN, c.VK_F5, 1)
    flow.wait(lambda: len(server.offsets) == 4 and pagination.WEB in gui.GetWindowText(hwnd)
              and gui.SendMessage(hwnd, c.WM_APP+43, 0, 0) == 200, 'reload did not refetch page 3')
    check(server.offsets[-1] == 25 and not gui.SendMessage(hwnd, c.WM_APP+45, 0, 0), 'F5 reused memory')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--exe', type=Path, default=Path('dist/brisa.exe'))
    parser.add_argument('--out', type=Path, required=True)
    args = parser.parse_args()
    os.environ['BRISA_PRIVATE'] = '1'
    args.out = args.out.resolve()
    args.out.mkdir(parents=True, exist_ok=False)
    args.web_only, args.youtube_only, args.cycles = True, False, 0
    user.SetProcessDpiAwarenessContext(ct.c_void_p(-4))
    report = dict(loopback=True, exe_sha256=sha256(args.exe.read_bytes()).hexdigest(),
                  offsets=[], screenshots={}, errors=[], response_bytes=len(page(0)))
    with TemporaryDirectory(dir=args.out) as tmp, HTTPServer(('127.0.0.1', 0), Results) as server:
        args.exe = shutil.copyfile(args.exe, Path(tmp)/'brisa.exe')
        subprocess.run(['gcc', '-std=c11', '-Os', '-shared', '-I', Path(__file__).resolve().parents[1],
                        f'-DPORT={server.server_port}', '-x', 'c', '-', '-o', 'brisa-net.dll', '-lwinhttp'],
                       cwd=tmp, input=TRANSPORT, text=True, check=True)
        server.offsets = report['offsets']
        thread = Thread(target=server.serve_forever, args=(.05,), daemon=True)
        thread.start()
        try:
            with (args.out/'external.csv').open('w', newline='') as f:
                writer = csv.writer(f)
                writer.writerow(bench.EXTERNAL)
                flow.run(args, server, report, writer, exercise)
        except Exception as exc:
            report['errors'].append(repr(exc))
        finally:
            server.shutdown()
            thread.join()
    report['ok'] = not report['errors']
    (args.out/'summary.json').write_text(json.dumps(report, indent=2)+'\n', encoding='utf-8')
    print('Received offsets:', report['offsets'], 'errors:', report['errors'])
    return int(not report['ok'])


if __name__ == '__main__':
    raise SystemExit(main())
