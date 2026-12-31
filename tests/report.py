"""Summarize counter samples and embed the memory recordings in an offline viewer."""
import argparse
import csv
import hashlib
import json
import re
import statistics as stats
from pathlib import Path
from urllib.parse import parse_qs, urlsplit


def context(meta):
    if meta.get('loopback'):
        return 'Test · local'
    if meta.get('exe', '').endswith('-winhttp.exe') and 'visits' in meta:
        return 'Comparison · WinHTTP'
    if 'continuations' in meta or 'web' in meta or 'visits' in meta:
        return 'Internet · address bar'
    if str(meta.get('query', '')).startswith('https://www.youtube.com/watch?'):
        return 'Internet · embedded YouTube'
    if 'video_links' in meta and 'tutorial_click' in meta:
        return 'Internet · address bar and YouTube' + (' · WinHTTP' if meta.get('exe', '').endswith('-winhttp.exe') else '')
    url = meta.get('url') or ''
    if not url:
        return 'Home · local' if meta.get('snapshots') else 'Test · local'
    parsed = urlsplit(url)
    if parsed.hostname in ('127.0.0.1', 'localhost', '::1'):
        return 'Test · local'
    if 'render' in parse_qs(parsed.query).get('action', []):
        return 'Comparison · action=render'
    if Path(meta.get('exe', '')).name == 'brisa-winhttp.exe':
        return 'Comparison · WinHTTP'
    if url.startswith('!yt ') or parsed.hostname in ('www.youtube.com', 'youtu.be', 'youtube.com', 'm.youtube.com'):
        return 'Internet · embedded YouTube'
    if parsed.scheme in ('http', 'https') or url.startswith('!w '):
        return 'Internet · address bar' if meta.get('address') or meta.get('visits') else 'Internet'
    return 'Other'


def transfer(titles):
    # Media payload reported by Brisa, rounded down to KiB. Preserve the
    # observation time separately from the playback time and network counter.
    changes = []
    for event in titles:
        m = re.search(r'YouTube · (?:Playing|Reproduciendo) · .*? (\d+:\d+\.\d+) / (\d+:\d+).*? · (\d+) KiB - Brisa$',
                      event['title'])
        if not m:
            continue
        sample = dict(ms=event['ms'], position=m[1], duration=m[2], received_kib=int(m[3]))
        if not changes or changes[-1]['received_kib'] != sample['received_kib']:
            changes.append(sample)
    return changes


def playback_timing(titles, duration_ms):
    # The title updates twice per second; these are clock differences, not
    # measured decoder stalls. Include the tail if the final title froze.
    positions = []
    for event in titles:
        m = re.search(r'(?:Playing|Reproduciendo) · .*? (\d+):(\d+\.\d+) / ', event['title'])
        if m:
            positions.append((event['ms'], 60 * int(m[1]) + float(m[2])))
    if not positions:
        return None
    first_ms, start = positions[0]
    last_ms, end = positions[-1]
    gaps = []
    for (a, x), (b, y) in zip(positions, positions[1:]):
        delta = round(b - a - 1000 * (y - x), 3)
        if delta > 600:
            gaps.append(dict(ms=b, position_s=y, excess_ms=delta))
    return dict(first_ms=first_ms, last_ms=last_ms, positions=len(positions),
                elapsed_minus_advance_ms=round(last_ms - first_ms - 1000 * (end - start), 3),
                after_last_title_ms=round(duration_ms - last_ms, 3), gaps_over_600ms=gaps)


def validate_means(folder, rows, meta):
    cutoff = meta['drop_seconds'] * 1000 - .001
    steady = [r for r in rows if float(r['ms']) - float(r['interval_ms']) >= cutoff]
    for label, samples in [('all', rows), ('steady', steady)]:
        for key in ('ws_bytes', 'private_ws_bytes', 'commit_bytes', 'tree_count', 'cpu_pct'):
            expected = meta[label][key]
            values = [float(r[key]) for r in samples if r[key]]
            if len(values) != expected['samples']:
                raise ValueError(f'{folder}: incorrect sample count for {label}.{key}')
            if not values:
                continue
            if key == 'cpu_pct':
                weights = [float(r['interval_ms']) for r in samples if r[key]]
                mean = sum(x * w for x, w in zip(values, weights)) / sum(weights)
            else:
                mean = stats.fmean(values)
            if round(mean, 6) != expected['mean']:
                raise ValueError(f'{folder}: incorrect mean for {label}.{key}')


def metrics(rows):
    result = {'samples': len(rows)}
    for key in ('ws_bytes', 'private_ws_bytes', 'commit_bytes'):
        values = [r[key] for r in rows if r[key] >= 0]
        if values:
            result[key] = dict(min=min(values), median=stats.median(values), max=max(values),
                               average=round(stats.mean(values), 1), span=max(values) - min(values))
    return result


def describe(folder):
    log = folder / 'internal.csv'
    with log.open(encoding='utf-8-sig', newline='') as f:
        rows = [{key: int(value) for key, value in line.items()} for line in csv.DictReader(f)]
    meta = json.loads((folder / 'summary.json').read_text(encoding='utf-8'))
    gaps = [b['ms'] - a['ms'] for a, b in zip(rows, rows[1:])]
    for a, b in zip(rows, rows[1:]):
        for key in ('ms', 'peak_ws_bytes', 'peak_commit_bytes'):
            if a[key] > b[key]:
                raise ValueError(f'{folder}: non-monotonic {key}')
    if any(r['ws_bytes'] > r['peak_ws_bytes'] or r['commit_bytes'] > r['peak_commit_bytes'] for r in rows):
        raise ValueError(f'{folder}: inconsistent peak counters')
    result = dict(ok=meta['ok'], errors=meta['errors'], url=meta.get('url'), context=context(meta),
                  children=meta.get('children'), remaining=meta.get('remaining_processes'),
                  sha256_csv=hashlib.sha256(log.read_bytes()).hexdigest(),
                  total=metrics(rows), peak_ws_bytes=rows[-1]['peak_ws_bytes'],
                  peak_commit_bytes=rows[-1]['peak_commit_bytes'],
                  peak_below_8_MB=rows[-1]['peak_ws_bytes'] < 8_000_000,
                  max_images=max(r['images'] for r in rows),
                  interval_ms=dict(average=round(stats.mean(gaps), 3), median=stats.median(gaps),
                                   p95=stats.quantiles(gaps, n=100)[94], maximum=max(gaps)))
    if 'steady' in meta:
        with (folder / 'external.csv').open(encoding='utf-8-sig', newline='') as f:
            outside = list(csv.DictReader(f))
        if len(outside) != meta['samples']:
            raise ValueError(f'{folder}: external sample count does not match summary')
        validate_means(folder, outside, meta)
        for key, expected in [('ws_bytes', meta['all']['ws_bytes'].get('max')),
                              ('host_peak_ws_bytes', meta['host_peak_ws_bytes'])]:
            if max((int(r[key]) for r in outside if r[key]), default=None) != expected:
                raise ValueError(f'{folder}: external {key} does not match summary')
        result.update(steady=meta['steady'], all=meta['all'], drop_seconds=meta['drop_seconds'],
                      host_peak_ws_bytes=meta['host_peak_ws_bytes'], warnings=meta['warnings'])
        # The two clocks are independent. Compare their complete maxima;
        # never add high-water marks of processes that may not coexist.
        result['observed_peak_ws_bytes'] = max(result['peak_ws_bytes'], meta['all']['ws_bytes'].get('max', 0),
                                               meta['host_peak_ws_bytes'] or 0)
        result['peak_below_8_MB'] = result['observed_peak_ws_bytes'] < 8_000_000
        if meta.get('video'):
            result.update(video=meta['video_evidence'], last_title=meta.get('title'))
            result['media_transfer'] = transfer(meta['titles'])
            result['playback_timing'] = playback_timing(meta['titles'], meta['duration_ms'])
            if result['playback_timing']:
                first = result['playback_timing']['first_ms']
                last = result['playback_timing']['last_ms']
                playing = [r for r in outside if float(r['ms']) - float(r['interval_ms']) >= first
                           and float(r['ms']) <= last]
                ws = [int(r['ws_bytes']) for r in playing if r['ws_bytes']]
                if ws:
                    result['during_playback'] = dict(first_ms=first, last_ms=last,
                        samples=len(playing), ws_samples=len(ws), mean_ws_bytes=round(stats.fmean(ws), 1),
                        max_sampled_ws_bytes=max(ws), cpu_pct=round(
                            sum(float(r['cpu_pct']) * float(r['interval_ms']) for r in playing)
                            / sum(float(r['interval_ms']) for r in playing), 6))
    if 'visits' in meta:
        with (folder / 'external.csv').open(encoding='utf-8-sig', newline='') as f:
            outside = list(csv.DictReader(f))
        if len(outside) != meta['samples']:
            raise ValueError(f'{folder}: external sample count does not match summary')
        result['observed_peak_ws_bytes'] = max(result['peak_ws_bytes'], meta.get('host_peak_ws_bytes', 0),
                                               max(int(r['peak_ws_bytes']) for r in outside))
        result['peak_below_8_MB'] = result['observed_peak_ws_bytes'] < 8_000_000
    if 'external' in meta:
        with (folder / 'external.csv').open(encoding='utf-8-sig', newline='') as f:
            outside = list(csv.DictReader(f))
        result['external'] = meta['external']
        for k in ('peak_ws_bytes', 'peak_commit_bytes'):
            if max(int(r[k]) for r in outside) != meta['external'][k]:
                raise ValueError(f'{folder}: external {k} does not match summary')
            result['external_minus_internal_' + k] = meta['external'][k] - result[k]
        result['observed_peak_ws_bytes'] = max(result['peak_ws_bytes'], meta['external']['peak_ws_bytes'],
                                               meta.get('host_peak_ws_bytes') or 0)
        result['peak_below_8_MB'] = result['observed_peak_ws_bytes'] < 8_000_000
    if meta.get('page_downs') and 'steps' in meta and meta['ok']:
        steps = meta['steps']
        low = steps[0]['internal_through_ms']
        high = next(s['internal_through_ms'] for s in reversed(steps) if 'page' in s)
        interval = [r for r in rows if low < r['ms'] <= high]
        result['scroll'] = metrics(interval)
        result['scroll']['peak_ws_through_end_bytes'] = interval[-1]['peak_ws_bytes']
    if folder.name == 'reposo' and meta['ok']:
        result['from_10_to_40s'] = metrics([r for r in rows if 10000 <= r['ms'] < 40000])
    if 'steady' in meta and meta['ok']:
        # Older builds did not mark WM_DESTROY. meter_stop always appends a
        # final sample after document release. Keep it for the lifetime peak.
        late = [r for r in rows[:-1] if 20000 <= r['ms'] < meta['seconds']*1000 and r['phase'] == 3]
        if late:
            result['ready_from_20s'] = metrics(late)
            result['ready_from_20s']['below_8_MB_samples'] = sum(r['ws_bytes'] < 8000000 for r in late)
    return result


def recordings(folder, demo):
    # F9 captures and standalone traces need no summary.json. Keep --demo first.
    prefixes = (b'ms,ws_bytes,peak_ws_bytes,', b'ms,interval_ms,cpu_100ns,cpu_pct,')
    result = {}
    for path in dict.fromkeys([demo, *sorted(folder.rglob('*.csv'))]):
        if path.relative_to(folder).parts[0] == 'anteriores':
            continue
        with path.open('rb') as f:
            header = f.readline().removeprefix(b'\xef\xbb\xbf')
            if header.startswith(prefixes):
                result[path.relative_to(folder).as_posix()] = (header + f.read()).decode('utf-8')
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('folder', type=Path)
    parser.add_argument('--demo', default='lectura')
    args = parser.parse_args()
    out = args.folder
    summary = {p.parent.name: describe(p.parent) for p in sorted(out.glob('*/internal.csv'))
               if p.parent.name != 'anteriores' and (p.parent / 'summary.json').is_file()}
    (out / 'resumen.json').write_text(json.dumps(summary, indent=2) + '\n', encoding='utf-8')
    for test, info in summary.items():
        print(f"{test:20} {info['total']['samples']:5} samples  "
              f"{info.get('observed_peak_ws_bytes', info['peak_ws_bytes'])/1e6:7.3f} MB peak WS   OK={info['ok']}")
    template = Path(__file__).resolve().parent.parent / 'visor.html'
    log = (out / args.demo / 'internal.csv')
    if not log.is_file():
        parser.error(f'cannot embed {log}: specify an existing test folder with --demo')
    # Insert CSV as a string literal; a less-than sign may never end the script element.
    encoded = json.dumps(recordings(out, log)).replace('<', r'\u003c')
    labels = {name: ('' if info['ok'] else 'Failed · ') + info['context'] for name, info in summary.items()}
    labels.update({'pico.csv': 'Test · local', 'controles': 'Test · local'})
    html = template.read_text(encoding='utf-8').replace('/*LABELS*/{}', json.dumps(labels).replace('<', r'\u003c'))
    html = html.replace('/*RECORDINGS*/{}', encoded, 1)
    (out / 'grafica.html').write_text(html, encoding='utf-8')


if __name__ == '__main__':
    main()
