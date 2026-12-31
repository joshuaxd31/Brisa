"""Create and verify three local Brisa archives from a tested build and its report."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import tempfile
from urllib.parse import parse_qs, urlsplit
from zipfile import ZipFile, ZipInfo, ZIP_DEFLATED

from stream import valid_stream
from suite import BINARIES, ROOT, WATCH, hashes


PREFIX = 'Brisa-2.1-experimental'
DOCS = ['README.md', 'MEDICIONES.md', 'NOTICES.md', 'visor.html']
LICENSES = ['vendor/quickjs/LICENSE', 'vendor/image/LICENSE',
            'vendor/image/libwebp-1.6.0/LICENSE', 'vendor/image/libwebp-1.6.0/PATENTS',
            'vendor/net/mbedtls-3.6.8/LICENSE', 'vendor/net/zlib-1.4/LICENSE', 'vendor/net/MPL-2.0.txt']


def files(root, folder, extensions=None):
    result = {}
    for p in (root / folder).rglob('*'):
        if p.is_symlink() or '__pycache__' in p.parts or not p.is_file():
            continue
        if extensions and p.suffix not in extensions:
            continue
        result[p.relative_to(root).as_posix()] = p
    return result


def sources():
    selected = {p.name: p for p in ROOT.iterdir() if p.is_file() and
                (p.name in DOCS or p.name in ('.gitignore', '.gitattributes') or
                 p.suffix in ('.c', '.h', '.js', '.ps1', '.rc', '.manifest', '.def'))}
    selected.update(files(ROOT, 'vendor'))
    selected.update(files(ROOT, 'tests', {'.py', '.js', '.c', '.h'}))
    return selected


def archive(out, label, contents):
    path = out / f'{PREFIX}-{label}.zip'
    with ZipFile(path, 'x') as z:
        for name, src in sorted(contents.items()):
            # Fixed timestamps and file attributes make repeated packs comparable.
            entry = ZipInfo(name, date_time=(1980, 1, 1, 0, 0, 0))
            entry.create_system = 0
            entry.external_attr = 32
            z.writestr(entry, src.read_bytes(), compress_type=ZIP_DEFLATED, compresslevel=9)
    with ZipFile(path) as z, tempfile.TemporaryDirectory(dir=out) as tmp:
        if sorted(z.namelist()) != sorted(contents) or z.testzip():
            raise ValueError(f'Invalid ZIP: {path}')
        z.extractall(tmp)
        for name, src in contents.items():
            if (Path(tmp) / name).read_bytes() != src.read_bytes():
                raise ValueError(f'Extracted file differs: {path} / {name}')
    digest = hashlib.sha256(path.read_bytes()).hexdigest()
    print(path, len(contents), 'files,', path.stat().st_size, 'bytes')
    return f'{digest}  {path.name}\n'


def blocked_search(data, name):
    if name not in ('pages-en.txt', 'pages-es.txt'):
        return False
    output = (data / name).read_text(encoding='utf-8')
    log = (data / (name+'.log')).read_text(encoding='utf-8')
    lines = output.splitlines()
    if (not lines or lines.pop(0) != 'Lite forms, navigation, hit testing and organic links passed.' or
            not re.fullmatch(r'live:\d+: r.status==200\n'+re.escape(output), log)):
        return False
    for i, page in enumerate((1, 2, 3, 4, 3), 1):
        if len(lines) == 1:
            return bool(re.fullmatch(fr'Request {i}: HTTP 202, [1-9]\d* bytes', lines[0]))
        if (len(lines) < 2 or not re.fullmatch(fr'Request {i}: HTTP 200, [1-9]\d* bytes', lines[0]) or
                not re.fullmatch(fr'Page {page}: [1-9]\d* organic links absent from preceding view', lines[1])):
            return False
        del lines[:2]
    return False


def scroll_state(record):
    state = {k: record[k] for k in ('y', 'view', 'limit', 'remaining')}
    if (not all(type(v) is int and v >= 0 for v in state.values()) or not state['view'] or
            state['y'] + state['remaining'] != state['limit']):
        raise ValueError('Invalid scroll data')
    return state


def pagination_evidence(check, folder):
    # A partial --web-only or --youtube-only check cannot clear a failed run.
    if check.get('loopback') or check['children'] != 0 or check['samples'] <= 0 or check['dpi'] <= 0:
        return False
    shots = check['screenshots'].copy()

    def shot(label, url, status=200, cached=False):
        s = shots.pop(label)
        if (s['url'] != url or s['http_status'] != status or s['from_memory'] is not cached or
                s['phase'] != (3 if url else 0) or s['document_state'] not in ((0, 1) if label == 'youtube-short' else (0,)) or
                s['method'] not in ('PrintWindow', 'WM_PRINTCLIENT') or not re.fullmatch('[0-9a-f]{64}', s['png_sha256'])):
            raise ValueError(label)
        if folder is not None:
            path = folder / (label + '.png')
            if path.is_symlink() or hashlib.sha256(path.read_bytes()).hexdigest() != s['png_sha256']:
                raise ValueError(label)
        if label.startswith('web-') and ('DuckDuckGo' not in s['title'] or 'python tutorial' not in s['title'].casefold()):
            raise ValueError(label)
        return s

    pages = check['web']
    if (len(pages) != 4 or len({p['results_sha256'] for p in pages[:3]}) != 3 or
            pages[3] != {k: pages[1][k] for k in ('page', 'url', 'offset', 'results_sha256')}):
        return False
    for i, (offset, link) in enumerate(((0, 2), (10, 3), (25, 'Previous')), 1):
        page = pages[i-1]
        url = page['url']
        parsed = urlsplit(url)
        params = parse_qs(parsed.query, keep_blank_values=True)
        top = scroll_state(shot(f'web-{i}', url))
        bottom = scroll_state(shot(f'web-{i}-bottom', url))
        if ((parsed.scheme, parsed.netloc, parsed.path) != ('https', 'lite.duckduckgo.com', '/lite/') or
                params.get('q') != ['python tutorial'] or params.get('s', ['0']) != [str(offset)] or
                (page['page'], page['offset'], page['clicked']) != (i, offset, link) or
                len(page['point']) != 2 or not all(type(n) is int and n > 0 for n in page['point']) or
                not re.fullmatch('[0-9a-f]{64}', page['results_sha256']) or top['y'] or
                not top['limit'] or bottom != page['bottom'] or bottom != dict(top, y=top['limit'], remaining=0)):
            return False
    previous = scroll_state(shot('web-previous', pages[1]['url'], cached=True))
    back = scroll_state(shot('web-back', pages[2]['url'], cached=True))
    if (previous['y'] or not previous['limit'] or
            not back['y'] == min(pages[2]['bottom']['y'], back['limit']) > 0):
        return False

    def titles(label, state, status=200):
        s = shot('youtube-' + label, 'https://www.youtube.com/results?search_query=minecraft', status)
        if (s['title'] != 'YouTube · Results - Brisa' or scroll_state(s) != state or
                not re.fullmatch('[0-9a-f]{64}', s['title_ink_sha256']) or not isinstance(s['rows'], list) or
                len(set(s['rows'])) < 2 or not all(re.fullmatch('[0-9a-f]{64}', row) for row in s['rows'])):
            raise ValueError(label)
        return s['rows'], s['title_ink_sha256']

    initial = check['youtube_initial']
    first, last = scroll_state(initial['first']), scroll_state(initial['scrollable'])
    if first['y'] or last['y'] or not last['limit'] or initial['wait_ms'] < 0:
        return False
    if not first['limit']:
        short = shot('youtube-short', 'https://www.youtube.com/results?search_query=minecraft')
        if scroll_state(short)['y'] or short['title'] != 'YouTube · Results - Brisa':
            return False
    elif first != last:
        return False
    seen = set(titles('top', last)[0])
    batches = check['continuations']
    if len(batches) != 3:
        return False
    for i, batch in enumerate(batches, 1):
        before, end, more, visible = (scroll_state(batch[k]) for k in ('before', 'end', 'extended', 'visible'))
        # A Page Down near the end can start another append before the next End.
        if (before['y'] != last['y'] or before['limit'] < last['limit'] or not before['remaining'] or
                (before != last and (not last['y'] or last['remaining'] > last['view'])) or
                len({s['view'] for s in (last, before, end, more, visible)}) != 1 or
                end != dict(before, y=before['limit'], remaining=0) or more['y'] != end['y'] or
                more['remaining'] < more['view'] or visible['limit'] < more['limit'] or
                visible['y'] != end['y'] + max(1, end['view'] - (45 * check['dpi'] + 48) // 96) or
                titles(f'end-{i}', end) != titles(f'extended-{i}', more)):
            return False
        rows, ink = titles(str(i), visible)
        if rows != batch['rows'] or not batch['new_rows'] == len(set(rows) - seen) >= 2:
            return False
        seen.update(rows)
        last = visible
    home = shot('youtube-home', '', 0)
    back = check['youtube_back']
    return (home['title'] == 'Home - Brisa' and back['saved'] == last == back['restored'] and
            titles('back', last, 0) == (rows, ink) and not shots)


def valid_retry(check, name, digest, folder=None):
    try:
        return bool(retry_evidence(check, name, digest, folder))
    except (KeyError, IndexError, TypeError, AttributeError, ValueError, OSError, OverflowError):
        return False


def playback(title):
    match = re.search(r'(Playing|Paused) · H\.264/AAC 640x360 · (\d+):([0-5]\d\.\d+) / '
                      r'\d+:\d+ · (?:M )?\d+% · V ([1-9]\d*) A ([1-9]\d*)\b', title)
    if match:
        return match[1], 60 * int(match[2]) + float(match[3]), int(match[4]), int(match[5])


def retry_evidence(check, name, digest, folder=None):
    if (check.get('ok') is not True or type(check.get('exit_code')) is not int or check['exit_code'] != 0 or
            not re.fullmatch('[0-9a-f]{64}', digest)):
        return False
    if name == 'stream.txt':
        return (set(check) == {'ok', 'exit_code', 'dll_sha256', 'stdout', 'stderr'} and
                check['dll_sha256'] == digest and check['stderr'] == '' and valid_stream(check['stdout'], digest))
    if (check.get('errors') != [] or check.get('remaining_processes') != 0 or check.get('exe_sha256') != digest):
        return False
    if name == 'pagination':
        return pagination_evidence(check, folder)
    if name in ('youtube-controles', 'youtube-winhttp'):
        motion = check.get('motion', {})
        back = check.get('back', {})
        for key in ('playing', 'advanced', 'paused', 'held', 'seek', 'resumed'):
            sample = check[key]
            state = 'Paused' if key in ('paused', 'held', 'seek') else 'Playing'
            if playback(sample['title']) != (state, sample['position'], sample['V'], sample['A']):
                return False
        return (check.get('address') and not check.get('cancel') and check.get('navigation') == 'result_click'
                and check.get('watch_url') == WATCH and any(c['url'] == WATCH for c in check['clicks'])
                and motion['total_pixels'] > 0 and motion['changed_pixels'] > motion['total_pixels']*.001
                and check['search_url'].startswith('https://www.youtube.com/results?search_query=')
                and check['advanced']['position'] >= check['playing']['position']+1
                and abs(check['held']['position']-check['paused']['position']) <= .1
                and check['seek_delta_s'] == round(check['seek']['position']-check['held']['position'], 2)
                and abs(check['seek_delta_s']-5) <= .5
                and check['resumed']['position'] >= check['seek']['position']+.7
                and back.get('child_destroyed') and back.get('url') == check['search_url'])
    if name == 'youtube':
        evidence = check['video_evidence']
        positions = [p[1] for event in check['titles'] if (p := playback(event['title'])) and p[0] == 'Playing']
        return (check['url'] == WATCH and check['video'] and check['seconds'] >= 120 and
                '640x360' in evidence['sizes'] and evidence['advanced'] is True and
                positions[0] < positions[-1] == evidence['last_seconds'] and positions[-1] >= 100 and
                all(p['phase'] != 4 for p in check['phases']))
    if name in ('sitios', 'enlaces'):
        visits = check['visits']
        labels = (['teclado', 'enlace', 'atras', 'adelante', 'barra'] if name == 'sitios' else
                  ['teclado', 'lectura', 'enlace', 'atras', 'adelante'])
        return ([r['label'] for r in visits] == labels and all(r['phase'] == 3 for r in visits)
                and visits[0]['url'] == visits[labels.index('atras')]['url']
                and visits[labels.index('enlace')]['url'] == visits[labels.index('adelante')]['url'])
    return False


def checked_retry(data, name, digests):
    """Read the last separately numbered attempt. Never start or repeat a live test."""
    attempts = {int(m[1]): p for p in data.glob(name + '-reintento*')
                if (m := re.fullmatch(re.escape(name) + r'-reintento([1-9]\d*)', p.name))}
    if not attempts:
        raise ValueError(f'Unresolved failure: {name}')
    folder = attempts[max(attempts)]
    retry = folder / 'summary.json'
    if folder.is_symlink() or retry.is_symlink():
        raise ValueError(f'Expected a separate recording: {retry}')
    binary = {'stream.txt': 'brisa-stream.dll', 'youtube-winhttp': 'brisa-winhttp.exe'}.get(name, 'brisa.exe')
    digest = digests[binary]
    if name in ('pagination', 'stream.txt'):
        # suite.py retains stderr + stdout alongside the unmodified first run.
        log = (data / (name + '.log')).read_text(encoding='utf-8')
        if name == 'pagination':
            original = (data / name / 'summary.json').read_text(encoding='utf-8')
            failed = json.loads(original)
            if (not log.endswith(original) or failed.get('ok') is not False or not failed.get('errors') or
                    failed.get('exe_sha256') != digest):
                raise ValueError('Missing or inconsistent initial pagination failure')
        else:
            original = (data / name).read_text(encoding='utf-8')
            if (not log.endswith(original) or not log.removesuffix(original).strip() or valid_stream(original, digest) or
                    (original.startswith('brisa-stream.dll') and not original.startswith(f'brisa-stream.dll SHA-256: {digest}\n'))):
                raise ValueError('Missing or inconsistent initial stream failure')
    if not valid_retry(json.loads(retry.read_bytes()), name, digest, folder):
        raise ValueError(f'Invalid retry: {name}')
    return retry


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('results', type=Path)
    parser.add_argument('--out', required=True, type=Path)
    parser.add_argument('--allow-live-202', action='store_true',
                        help='Retain a failed standalone live search with a recorded HTTP 202')
    args = parser.parse_args()
    data = args.results.resolve()
    suite = json.loads((data / 'suite.json').read_bytes())
    if not suite['same_scroll_pixels'] or suite['sha256'] != hashes():
        parser.error('Check the scroll comparison and the six binary hashes')
    # Keep the original run, including every failure, in the archive and graph.
    # A live site can be retried separately using the same tested executable.
    failed = [r['name'] for r in suite['runs'] if r['exit']]
    if bool(failed) == suite['ok']:
        parser.error('Inconsistent suite status')
    for name in failed:
        if args.allow_live_202 and blocked_search(data, name):
            print(f'Live pagination unresolved: {name} returned HTTP 202. Keeping failure evidence.')
            continue
        try:
            retry = checked_retry(data, name, suite['sha256'])
        except (ValueError, OSError) as exc:
            parser.error(str(exc))
        print(f'Initial run failed: {name}; keeping all attempts. Successful retry: {retry}')
    for name in ('grafica.html', 'resumen.json'):
        if not (data / name).is_file():
            parser.error(f'Generate {name} with tests/report.py first')
    for name in ('thread', 'communities', 'search-cache', 'restart-128', 'wiki-profile', 'wiki-private',
                 'tabs-128', 'flow-100', 'general', 'sites', 'sites-winhttp'):
        result = json.loads((data / name / 'summary.json').read_bytes())
        exe = 'brisa-winhttp.exe' if name == 'sites-winhttp' else 'brisa.exe'
        if (not result['ok'] or result.get('remaining_processes', 0) or
                result['exe_sha256'] != suite['sha256'][exe]):
            parser.error(f'Check supplemental recording: {name}')
    # A grouped site test may finish cleanly even when an individual site fails.
    # Keep those outcomes distinct from harness or regression failures.
    for name in ('sites', 'sites-winhttp', 'general', 'communities'):
        result = json.loads((data/name/'summary.json').read_bytes())
        print(name, result['counts'])
    binary = {name: ROOT / 'dist' / name for name in BINARIES}
    binary.update({name: ROOT / name for name in DOCS + LICENSES})
    source = sources()
    verified = json.loads((data / 'verify' / 'rebuild.json').read_bytes())
    if (not verified['ok'] or verified['expected'] != suite['sha256'] or verified['actual'] != suite['sha256']
            or verified['inputs'] != {k: hashlib.sha256(p.read_bytes()).hexdigest() for k, p in source.items()}):
        parser.error('Rebuild the exact source set with tests/rebuild.py before packaging')
    records = files(data, '.', {'.csv', '.json', '.txt', '.html', '.png', '.log', '.md', '.py', '.c'})
    records['MEDICIONES.md'] = ROOT / 'MEDICIONES.md'
    records.update({name: ROOT / name for name in ['NOTICES.md', *LICENSES]})
    args.out.mkdir(parents=True, exist_ok=False)
    lines = [archive(args.out, label, selected) for label, selected in
             [('win64', binary), ('fuentes', source), ('mediciones', records)]]
    (args.out / 'SHA256SUMS.txt').write_bytes(''.join(lines).encode('ascii'))
    print(''.join(lines), end='')


if __name__ == '__main__':
    main()
