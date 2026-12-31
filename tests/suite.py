"""Repeat the Windows browsing measurements in a new folder, after build.ps1 -Tests -Compare."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import time


ROOT = Path(__file__).resolve().parents[1]
WIKI = 'https://es.wikipedia.org/wiki/'
WATCH = 'https://www.youtube.com/watch?v=aqz-KE-bpKQ'
BINARIES = ['brisa.exe', 'brisa-winhttp.exe', 'brisa-image.dll', 'brisa-stream.dll', 'brisa-js.dll', 'brisa-net.dll']


def hashes():
    return {name: hashlib.sha256((ROOT/'dist'/name).read_bytes()).hexdigest() for name in BINARIES}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--out', required=True, type=Path)
    parser.add_argument('--jobs', type=int, default=1, choices=range(1, 6))
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    image = '--require-images'
    typed = ('--address', '--scroll', '--interval-ms', '40')
    def profile(label, url, seconds, *switches):
        return ('profile', label, '--url', url, '--seconds', str(seconds), *switches)

    lanes = [
        [('reading', 'extendida', '--seconds', '145', '--pages', '62', '--dwell', '1.4'),
         ('live', 'enlaces'), ('resident', 'mapa', '--url', WIKI+'Tierra', '--idle'),
         ('pages', 'pages-en.txt', '--live'), ('pages', 'pages-es.txt', '--live-es')],
        [profile('youtube', WATCH, 120, '--drop-seconds', '14', '--video', '--mute', '--interval-ms', '20'),
         ('youtube', 'youtube-controles', '--address'), ('youtube', 'cancelar', '--cancel'), ('stream', 'stream.txt'),
         ('youtube', 'youtube-winhttp', '--address', '--exe', 'dist/brisa-winhttp.exe'), ('video_tabs', 'video-tabs'),
         ('idle_reload', 'modulos')],
        [profile('reposo', WIKI+'Tierra', 90, image), profile('barra', '!w Tierra', 24, '--address', image, '--drop-seconds', '8'),
         profile('deimos', WIKI+'Deimos_(sat%C3%A9lite)', 24, image),
         profile('winhttp', WIKI+'Tierra', 16, image, '--exe', 'dist/brisa-winhttp.exe'),
         ('sites', 'sites'), ('sites', 'sites-winhttp', '--exe', 'dist/brisa-winhttp.exe')],
        [profile('sol', WIKI+'Sol', 30, image), profile('rapida', WIKI+'Tierra', 90, '--scroll', image),
         profile('buscar', '!yt big buck bunny', 18, image), ('cross_site', 'sitios'),
         profile('hn', 'https://news.ycombinator.com/', 18, *typed),
         profile('python', 'https://www.python.org/', 18, *typed),
         profile('rfc', 'https://www.rfc-editor.org/rfc/rfc9110.html', 18, *typed)],
        [('window', 'window'), ('tabs', 'tabs', '--tabs', '24'), ('feed_window', 'feed-window.json'),
         ('scroll', 'rueda'), ('scroll', 'franjas', '--exe', 'dist/bands.exe'),
          ('dynamic', 'dom'), ('modules', 'modules'), ('modules', 'modules-winhttp', '--exe', 'dist/brisa-winhttp.exe'),
          ('controls', 'controles'), ('flow', 'navegacion'),
         ('form_window', 'form'), ('form_window', 'form-winhttp', '--exe', 'dist/brisa-winhttp.exe'),
         ('form_window', 'form-js', '--scripted'),
         ('form_window', 'form-js-winhttp', '--scripted', '--exe', 'dist/brisa-winhttp.exe'),
         ('pagination', 'pagination'), ('search_bar', 'search-bar'),
          ('home_input', 'entrada.json'), ('spike', 'pico.txt'), ('resident', 'inicio', '--url', ''),
         ('gallery', 'galerias'), ('gallery', 'galerias-rapidas', '--fast'),
          ('media', 'media-rgb.txt'), ('media', 'media-nv12.txt'), ('real_idle', 'barra-reposo'),
          ('sites', 'general', '--general')]
    ]
    start = time.perf_counter()
    def run(lane):
        records = []
        for test, name, *switches in lane:
            env = dict(os.environ, PYTHONIOENCODING='utf-8', BRISA_PRIVATE='1')
            env.pop('BRISA_TEST_NV12', None)
            if name == 'media-nv12.txt':
                env['BRISA_TEST_NV12'] = '1'
            cmd = [sys.executable, '-B', f'tests/{test}.py', *switches]
            if test == 'spike':
                cmd = ['dist/spike.exe', str(out/'pico.csv')]
            elif test == 'pages':
                cmd = ['dist/pages.exe', *switches]
            elif test == 'gallery':
                cmd += ['--out', str(out)]
            elif not Path(name).suffix:
                cmd += ['--out', str(out/name)]
            rec = dict(name=name, cmd=cmd, start_s=round(time.perf_counter()-start, 3))
            result = subprocess.run(cmd, cwd=ROOT, env=env, capture_output=True)
            rec.update(exit=result.returncode, end_s=round(time.perf_counter()-start, 3))
            if not result.returncode and name == 'youtube':
                evidence = json.loads((out/name/'summary.json').read_text())['video_evidence']
                rec['playback_360p'] = '640x360' in evidence['sizes'] and evidence['last_seconds'] >= 100
                if not rec['playback_360p']:
                    rec['exit'] = 1
            if Path(name).suffix:
                (out/name).write_bytes(result.stdout)
            if rec['exit']:
                (out/(name+'.log')).write_bytes(result.stderr + result.stdout)
            print(name, rec['exit'], flush=True)
            records.append(rec)
        return records

    report = dict(jobs=args.jobs, sha256=hashes())
    with ThreadPoolExecutor(max_workers=args.jobs) as pool:
        report['runs'] = [r for group in pool.map(run, lanes) for r in group]
    if all((out/k/'summary.json').exists() for k in ('rueda', 'franjas')):
        def frames(label):
            data = json.loads((out/label/'summary.json').read_text(encoding='utf-8'))
            return [(r['y'], r['sha256']) for r in data['frames']]
        report['same_scroll_pixels'] = bool(frames('rueda')) and frames('rueda') == frames('franjas')
    report['ok'] = (report['sha256'] == hashes() and report.get('same_scroll_pixels', False)
                    and not any(r['exit'] for r in report['runs']))
    (out/'suite.json').write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8')
    return int(not report['ok'])


if __name__ == '__main__':
    raise SystemExit(main())
