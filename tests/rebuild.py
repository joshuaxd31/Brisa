"""Rebuild an isolated copy of the release source files and compare all six binaries."""
import argparse
from hashlib import sha256
import json
from pathlib import Path
import subprocess
import tempfile
from zipfile import ZipFile

from package import PREFIX, archive, sources
from suite import BINARIES, hashes


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--out', type=Path, required=True)
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    expected = hashes()
    selected = sources()
    inputs = {k: sha256(p.read_bytes()).hexdigest() for k, p in selected.items()}
    with tempfile.TemporaryDirectory(prefix='rebuild-', dir=out) as temp:
        root = Path(temp)
        archive(root, 'fuentes', selected)
        with ZipFile(root / f'{PREFIX}-fuentes.zip') as z:
            z.extractall(root)
        with (out / 'offline.txt').open('wb') as log:
            subprocess.run(['pwsh', '-NoProfile', '-File', './build.ps1', '-Tests', '-Compare'],
                           cwd=root, stdout=log, stderr=subprocess.STDOUT, check=True)
        actual = {name: sha256((root / 'dist' / name).read_bytes()).hexdigest() for name in BINARIES}
    result = dict(ok=expected == actual == hashes(), expected=expected, actual=actual, inputs=inputs)
    (out / 'rebuild.json').write_text(json.dumps(result, indent=2) + '\n', encoding='utf-8')
    for name in BINARIES:
        print(name, actual[name], 'identical' if expected[name] == actual[name] else 'DIFFERS')
    return int(not result['ok'])


if __name__ == '__main__':
    raise SystemExit(main())
