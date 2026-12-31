"""Exercise the release checks against retained live recordings and altered copies."""
import argparse
from copy import deepcopy
import json
from pathlib import Path
import shutil
from tempfile import TemporaryDirectory

from package import blocked_search, checked_retry, valid_retry


def rejected(root, name, digests):
    try:
        checked_retry(root, name, digests)
    except (OSError, ValueError):
        return
    raise AssertionError(f'Accepted altered recording: {name}')


def pager_checks(folder):
    report = json.loads((folder/'summary.json').read_bytes())
    digest = report['exe_sha256']
    assert valid_retry(report, 'pagination', digest, folder)
    assert not valid_retry(report, 'pagination', '0'*64)
    assert not valid_retry(report, 'stream.txt', digest)
    for path, value in [
            (('loopback',), True), (('children',), 1), (('remaining_processes',), 1),
            (('web',), report['web'][:3]), (('web', 1, 'offset'), 25), (('web', 2, 'clicked'), 'Next'),
            (('web', 3, 'results_sha256'), '0'*64), (('screenshots', 'web-1', 'http_status'), 202),
            (('screenshots', 'web-previous', 'from_memory'), False), (('screenshots', 'web-back', 'y'), 0),
            (('screenshots', 'web-back', 'document_state'), 2), (('screenshots', 'youtube-top', 'limit'), 0),
            (('continuations',), report['continuations'][:2]), (('continuations', 0, 'end', 'y'), 0),
            (('continuations', 1, 'extended', 'y'), 0), (('continuations', 2, 'new_rows'), 1),
            (('screenshots', 'youtube-extended-2', 'title_ink_sha256'), '0'*64),
            (('screenshots', 'youtube-1', 'url'), ''), (('screenshots', 'youtube-back', 'http_status'), 200),
            (('screenshots', 'youtube-back', 'rows'), []), (('youtube_back', 'restored', 'y'), 0)]:
        bad = deepcopy(report)
        target = bad
        for key in path[:-1]:
            target = target[key]
        target[path[-1]] = value
        assert not valid_retry(bad, 'pagination', digest), path
    repeated = deepcopy(report)
    repeated['continuations'][1]['rows'] = repeated['screenshots']['youtube-2']['rows'] = report['continuations'][0]['rows']
    assert not valid_retry(repeated, 'pagination', digest)
    with TemporaryDirectory() as tmp:
        root = Path(tmp)
        digests = {'brisa.exe': digest}
        retry = root/'pagination-reintento1'
        retry.mkdir()
        for path in [folder/'summary.json', *folder.glob('*.png')]:
            shutil.copyfile(path, retry/path.name)
        rejected(root, 'pagination', digests)  # Cannot discard the first failure.
        (root/'pagination').mkdir()
        failure = json.dumps(dict(ok=False, errors=['fixture'], exe_sha256=digest))
        (root/'pagination'/'summary.json').write_text(failure, encoding='utf-8')
        (root/'pagination.log').write_text(failure, encoding='utf-8')
        assert checked_retry(root, 'pagination', digests) == retry/'summary.json'
        (retry/'youtube-back.png').write_bytes(b'changed')
        rejected(root, 'pagination', digests)


def stream_checks(previous):
    # Synthetic parser fixture only. Never use a release digest or contact a server.
    digest = 'a'*64
    lines = [f'brisa-stream.dll SHA-256: {digest}',
             'Native tail probe and first 256 KiB reread: 0 additional HTTP bytes; initial 786432',
             'IStream seek: 8000000, read 4096 bytes, position 8004096; backward slices matched',
             'Range, seek, AVC + AAC: OK',
             'Stream #0:0[0x1](und): Video: h264 (Main), yuv420p, 640x360, 30 fps',
             'Stream #0:1[0x2](und): Audio: aac (LC), 44100 Hz, stereo, fltp',
             'Stream #0:0 -> #0:0 (h264 (native) -> rawvideo (native))',
             'Stream #0:1 -> #0:1 (aac (native) -> pcm_s16le (native))',
             'Stream #0:0(und): Video: rawvideo, yuv420p, 640x360, 30 fps',
             'Stream #0:1(und): Audio: pcm_s16le, 44100 Hz, stereo, s16',
             'frame=  120 fps=0.0 Lsize=17KiB time=00:00:04.00 bitrate=34kbits/s',
             'FFmpeg exit 0: 120 video frames, 173 audio frames, 176400 samples']
    output = '\n'.join(lines) + '\n'
    report = dict(ok=True, exit_code=0, dll_sha256=digest, stdout=output, stderr='')
    name = 'stream.txt'
    assert valid_retry(report, name, digest)
    assert not valid_retry(report, name, 'b'*64) and not valid_retry(report, 'youtube', digest)
    for key, value in [('exit_code', 1), ('ok', False), ('dll_sha256', '0'*64), ('stderr', 'HTTP 403'),
                       ('stdout', (previous/name).read_text(encoding='utf-8')), ('stdout', output+'HTTP 403\n')]:
        assert not valid_retry({**report, key: value}, name, digest)
    for line in lines:
        assert not valid_retry(dict(report, stdout=output.replace(line+'\n', '')), name, digest), line
    for before, after in [(digest, 'b'*64), ('8004096', '8004095'), ('0 additional', '1 additional'),
                          ('640x360', '320x180'), ('Audio: aac', 'Audio: mp3'), ('04.00', '00.01'),
                          ('exit 0', 'exit 1'), ('120 video', '0 video'), ('120', '1'), ('173 audio', '0 audio'),
                          ('176400', '1024'), ('(Main)', '(Main) HTTP 403')]:
        assert not valid_retry(dict(report, stdout=output.replace(before, after)), name, digest), before
    with TemporaryDirectory() as tmp:
        root = Path(tmp)
        digests = {'brisa-stream.dll': digest, 'brisa.exe': 'b'*64}
        initial = lines[0]+'\n'
        (root/name).write_text(initial, encoding='utf-8')
        (root/(name+'.log')).write_text('RuntimeError: HTTP 403\n'+initial, encoding='utf-8')
        rejected(root, name, digests)
        retry = root/(name+'-reintento1')
        retry.mkdir()
        (retry/'summary.json').write_text(json.dumps(report), encoding='utf-8')
        assert checked_retry(root, name, digests) == retry/'summary.json'
        rejected(root, name, {**digests, 'brisa-stream.dll': 'b'*64})
        (root/(name+'-reintento2')).mkdir()
        rejected(root, name, digests)  # Never fall back to an older success.


def main():
    if not __debug__:
        raise RuntimeError('Evidence checks require Python assertions')
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('previous', type=Path, help='Measurements directory containing the initial HTTP 202 and controls retry')
    parser.add_argument('--pagination', type=Path, help='Successful full pager directory with title and PNG hashes')
    args = parser.parse_args()
    d = args.previous
    name = 'pages-en.txt'
    assert blocked_search(d, name) and not blocked_search(d, 'franjas')
    original = (d/name).read_text(encoding='utf-8')
    log = (d/(name+'.log')).read_text(encoding='utf-8')
    with TemporaryDirectory() as tmp:
        root = Path(tmp)
        for altered in (original.replace('HTTP 202', 'HTTP 403'), original+'another error\n',
                        original.replace('Request 1', 'Request 2'), 'failure\n'+original,
                        original.replace('Request 1', 'Request 1: HTTP 500, 12 bytes\nRequest 1')):
            (root/name).write_text(altered, encoding='utf-8')
            (root/(name+'.log')).write_text(log.replace(original, altered), encoding='utf-8')
            assert not blocked_search(root, name)
        (root/name).write_text(original, encoding='utf-8')
        assert not blocked_search(root, name)
    digest = json.loads((d/'suite.json').read_bytes())['sha256']['brisa.exe']
    for case in ('youtube', 'youtube-controles', 'sitios', 'enlaces'):
        folder = case+'-reintento1' if case == 'youtube-controles' else case
        report = json.loads((d/folder/'summary.json').read_bytes())
        assert valid_retry(report, case, digest), case
        assert not valid_retry(report, case, 'wrong') and not valid_retry(report, 'franjas', digest)
        for k, v in [('remaining_processes', 1), ('ok', False), ('errors', ['failure']), ('exit_code', 1)]:
            assert not valid_retry({**report, k:v}, case, digest)
        if case == 'youtube-controles':
            for k in ('back', 'motion', 'clicks', 'seek', 'held', 'resumed', 'watch_url'):
                bad = deepcopy(report)
                del bad[k]
                assert not valid_retry(bad, case, digest)
            assert not valid_retry({**report, 'navigation':'fallback'}, case, digest)
            assert not valid_retry({**report, 'seek_delta_s':0}, case, digest)
            assert not valid_retry({**report, 'seek':report['held']}, case, digest)
            assert not valid_retry({**report, 'seek':dict(report['seek'], title=report['held']['title'])}, case, digest)
        elif case == 'youtube':
            video = deepcopy(report)
            video['video_evidence']['last_seconds'] = 99
            assert not valid_retry(video, case, digest)
            assert not valid_retry({**report, 'titles':report['titles'][:5]}, case, digest)
        else:
            assert not valid_retry({**report, 'visits':report['visits'][:4]}, case, digest)
    stream_checks(d)
    if args.pagination:
        pager_checks(args.pagination)
        print('Full pager: cached navigation, three anchored continuations and altered recordings passed.')
    print('Release evidence: live search, playback, controls, navigation and offline stream checks passed.')


if __name__ == '__main__':
    main()
