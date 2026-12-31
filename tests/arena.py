"""Compare only the compression routines, in new processes on identical captured HTML."""
import argparse
from hashlib import sha256
import json
from pathlib import Path
from statistics import median
import subprocess
from tempfile import TemporaryDirectory
from zipfile import ZipFile


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('html', type=Path)
    ap.add_argument('reference', type=Path, help='Brisa 2.0.3 source ZIP')
    ap.add_argument('--out', type=Path, required=True)
    args = ap.parse_args()
    args.out.mkdir(parents=True, exist_ok=False)
    current = Path('doc.c').read_text(encoding='utf-8')
    with ZipFile(args.reference) as z:
        old = z.read('doc.c').decode().replace('\r\n', '\n')
    start, end = '/* Keep one decoded page', 'const Node *doc_node('
    ref = current[:current.index(start)] + old[old.index(start):old.index(end)] + current[current.index(end):]
    result = dict(html_sha256=sha256(args.html.read_bytes()).hexdigest(),
                  reference_sha256=sha256(args.reference.read_bytes()).hexdigest(), trials={}, medians={})
    with TemporaryDirectory(dir=args.out.resolve()) as tmp:
        names = ['xpress', 'huffman']
        for label, source in zip(names, (ref, current)):
            doc = Path(tmp)/'doc.c'
            doc.write_text(source, encoding='utf-8')
            subprocess.run(['gcc', '-I.', '-std=c11', '-Os', '-Wall', '-Wextra', '-Werror', '-DUNICODE',
                            '-D_UNICODE', '-D_WIN32_WINNT=0x0A00', '-ffunction-sections', '-fdata-sections',
                            '-Wl,--gc-sections,--no-insert-timestamp', 'tests/arena.c', doc, 'layout.c',
                            'css.c', 'text.c', 'lightweight.c', 'dist/net.a', '-lws2_32', '-lbcrypt',
                            '-lnormaliz', '-luser32', '-lgdi32', '-lpsapi', '-o', Path(tmp)/(label+'.exe')], check=True)
            result['trials'][label] = []
        for i in range(10):
            for label in names[::1 if i%2==0 else -1]:
                trial = json.loads(subprocess.check_output([Path(tmp)/(label+'.exe'), args.html]))
                result['trials'][label].append(trial)
        for label, trials in result['trials'].items():
            result['medians'][label] = {k:median(r[k] for r in trials) for k in trials[0]}
    assert len({r['checksum'] for t in result['trials'].values() for r in t}) == 1
    (args.out/'summary.json').write_text(json.dumps(result, indent=2)+'\n')
    print(json.dumps(result['medians'], indent=2))


if __name__ == '__main__':
    main()
