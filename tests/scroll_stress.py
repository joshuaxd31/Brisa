"""Compare repeated full-frame and banded scroll captures across fresh processes."""
import argparse
from hashlib import sha256
import json
from pathlib import Path
import subprocess
import sys


def sequence(report):
    if (not report['ok'] or report['errors'] or report['remaining_processes'] or report['children'] or
            report['print_window_flags'] != 'PW_CLIENTONLY' or report['hits'] != 1 or
            len(report['frames']) != 65 or report['scroll_frames'] != 63 or report['restored_diff']):
        raise ValueError('Incomplete scroll recording')
    return [(r['y'], r['sha256']) for r in report['frames']]


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--out', type=Path, required=True)
    out = ap.parse_args().out
    out.mkdir(parents=True, exist_ok=False)
    hashes = {p.name:sha256(p.read_bytes()).hexdigest() for p in (Path('dist/brisa.exe'), Path('dist/bands.exe'))}
    report = dict(sha256=hashes, runs=[], errors=[])
    baseline = None
    for i in range(20):
        binary = ('brisa.exe', 'bands.exe')[i%2]
        folder = out / str(i)
        run = subprocess.run([sys.executable, '-B', 'tests/scroll.py', '--exe', 'dist/'+binary,
                              '--out', folder], capture_output=True)
        try:
            if run.returncode:
                (out / f'{i}.log').write_bytes(run.stderr + run.stdout)
                raise ValueError('Scroll test failed')
            data = json.loads((folder/'summary.json').read_bytes())
            frames = sequence(data)
            if baseline is None:
                baseline = frames
            if frames != baseline or data['exe_sha256'] != hashes[binary]:
                raise ValueError('Frame sequence or binary differed')
            report['runs'].append(dict(index=i, binary=binary, frames=len(frames)))
        except (ValueError, OSError, KeyError) as exc:
            report['errors'].append(f'{i}: {exc}')
    report['ok'] = not report['errors']
    (out/'summary.json').write_text(json.dumps(report, indent=2)+'\n', encoding='utf-8')
    print(len(report['runs']), 'matching scroll sequences;', report['errors'])
    return int(not report['ok'])


if __name__ == '__main__':
    raise SystemExit(main())
