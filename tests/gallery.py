"""Exercise the actual browser with two local 24-image galleries, then check its CSVs."""
import argparse
from collections import Counter
import csv
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from io import BytesIO
import json
from pathlib import Path
import subprocess
import sys
import threading

from PIL import Image


def run(args, progressive):
    name = 'progresiva' if progressive else 'secuencial'
    folder = args.out / (name + ('_rapida' if args.fast else ''))
    hits = Counter()
    source = Image.linear_gradient('L').resize((1000, 1000))
    # 4:4:4 exercises full-width chroma in both sequential and progressive bands.
    image = Image.merge('RGB', (source, source.transpose(Image.Transpose.ROTATE_90),
                                source.transpose(Image.Transpose.FLIP_TOP_BOTTOM)))
    raw = BytesIO()
    image.save(raw, 'JPEG', quality=90, subsampling=0, progressive=progressive)
    jpeg = raw.getvalue()
    html = (f'<title>Galería {name}</title>' + ''.join(
        f'<p>Imagen {i} / 24</p><img width="400" height="400" src="/{i}.jpg">'
        for i in range(1, 25))).encode('utf-8')

    class Handler(BaseHTTPRequestHandler):
        def do_GET(self):
            hits[self.path] += 1
            picture = self.path.endswith('.jpg')
            body = jpeg if picture else html
            self.send_response(200)
            self.send_header('Content-Type', 'image/jpeg' if picture else 'text/html; charset=utf-8')
            self.send_header('Content-Length', str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def log_message(self, *args):
            pass

    with ThreadingHTTPServer(('127.0.0.1', 0), Handler) as server:
        thread = threading.Thread(target=server.serve_forever, args=(.05,), daemon=True)
        thread.start()
        try:
            result = subprocess.run([sys.executable, '-B', Path(__file__).with_name('bench.py'),
                                     '--exe', args.exe, '--out', folder, '--seconds', '16' if args.fast else '40',
                                     '--page-interval', '.16' if args.fast else '1.2',
                                     '--url', f'http://127.0.0.1:{server.server_port}/', '--require-images'],
                                    stdout=subprocess.PIPE)
        finally:
            server.shutdown()
            thread.join()
    summary = json.loads((folder / 'summary.json').read_text(encoding='utf-8'))
    with (folder / 'internal.csv').open(encoding='ascii') as f:
        max_images = max(int(r['images']) for r in csv.DictReader(f))
    distinct = len([p for p in hits if p.endswith('.jpg')])
    summary['gallery'] = dict(progressive=progressive, jpeg_bytes=len(jpeg), pixels=[1000, 1000],
                              distinct_requested=distinct, requests=hits, max_cached=max_images)
    if distinct != 24 or hits['/1.jpg'] < 2:
        summary['errors'].append('incomplete gallery scroll or no reload after Home')
    if max_images > 18:
        summary['errors'].append('image count exceeded cache capacity')
    summary['ok'] = not summary['errors'] and result.returncode == 0
    (folder / 'summary.json').write_text(json.dumps(summary, indent=2) + '\n', encoding='utf-8')
    print(name, distinct, max_images, summary['internal']['peak_ws_bytes'], summary['errors'], flush=True)
    return summary['ok']


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--out', type=Path, required=True)
    parser.add_argument('--fast', action='store_true', help='demand all 24 downloads even during fast scrolling')
    parser.add_argument('--exe', type=Path, default=Path('dist/brisa.exe'))
    options = parser.parse_args()
    results = [run(options, progressive) for progressive in (False, True)]
    raise SystemExit(0 if all(results) else 1)
