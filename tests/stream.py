"""One range and decoding check. --out records a separate attempt in a fresh directory."""
import argparse
import ctypes as c
from hashlib import sha256
import json
from pathlib import Path
import re
import subprocess
import sys


DLL = Path('dist/brisa-stream.dll')


def decode(prefix):
    import imageio_ffmpeg

    # framecrc reports a record for each decoded frame. Stream descriptors
    # alone do not prove that FFmpeg actually received any audio samples.
    run = subprocess.run([imageio_ffmpeg.get_ffmpeg_exe(), '-hide_banner', '-nostdin', '-xerror',
                          '-i', 'pipe:0', '-t', '4', '-map', '0:v:0', '-map', '0:a:0', '-f', 'framecrc', '-'],
                         timeout=30, capture_output=True, input=prefix)
    log = run.stderr.decode('utf-8', 'replace')
    if run.returncode:
        raise RuntimeError(f'FFmpeg exit {run.returncode}: {log}')
    lines = run.stdout.decode('ascii').splitlines()
    if not {'#codec_id 0: rawvideo', '#dimensions 0: 640x360', '#codec_id 1: pcm_s16le'} <= set(lines):
        raise AssertionError(log)
    video = audio = samples = 0
    for line in lines:
        if line.startswith('#'):
            continue
        index, _, _, duration, size, *_ = line.split(',')
        if int(duration) <= 0 or int(size) <= 0:
            raise AssertionError(line)
        if int(index) == 0:
            video += 1
        elif int(index) == 1:
            audio += 1
            samples += int(duration)
    info = [line.strip() for line in log.splitlines() if 'Stream #' in line or 'Lsize=' in line]
    info.append(f'FFmpeg exit {run.returncode}: {video} video frames, {audio} audio frames, {samples} samples')
    if not valid_decode(info):
        raise AssertionError('\n'.join(info) + '\n' + log)
    return info


def valid_decode(lines):
    if len(lines) != 8:
        return False
    video, audio, vmap, amap, raw, pcm, progress, totals = lines
    rate = re.fullmatch(r'Stream #0:1[^:]*: Audio: aac\b.*, (\d+) Hz, .*', audio)
    fps = re.fullmatch(r'Stream #0:0[^:]*: Video: rawvideo\b.*\b640x360\b.*, (\d+(?:\.\d+)?) fps\b.*', raw)
    frames = re.fullmatch(r'frame=\s*(\d+) .*Lsize=.* time=00:00:04\.00 .*', progress)
    counts = re.fullmatch(r'FFmpeg exit 0: (\d+) video frames, (\d+) audio frames, (\d+) samples', totals)
    # Allow for a small nonzero starting timestamp on either track. The final
    # timestamp alone can come from the longer of two uneven tracks.
    return bool(rate and fps and frames and counts and int(frames[1]) == int(counts[1])
                and 0 < float(fps[1])*3.9 <= int(frames[1]) <= float(fps[1])*4 + 1
                and int(counts[2]) > 0 and 0 < int(rate[1])*3.9 <= int(counts[3]) <= int(rate[1])*4
                and re.fullmatch(r'Stream #0:0[^:]*: Video: h264\b.*\b640x360\b.*', video)
                and re.fullmatch(r'Stream #0:0 -> #0:0 \(h264 .* -> rawvideo .*\)', vmap)
                and re.fullmatch(r'Stream #0:1 -> #0:1 \(aac .* -> pcm_s16le .*\)', amap)
                and re.fullmatch(rf'Stream #0:1[^:]*: Audio: pcm_s16le, {rate[1]} Hz, .*', pcm))


def valid_stream(output, digest):
    lines = output.splitlines()
    return bool(len(lines) == 12 and 'HTTP 4' not in output and 'HTTP 5' not in output
                and lines[0] == f'brisa-stream.dll SHA-256: {digest}'
                and re.fullmatch(r'Native tail probe and first 256 KiB reread: 0 additional HTTP bytes; initial [1-9]\d*', lines[1])
                and lines[2] == 'IStream seek: 8000000, read 4096 bytes, position 8004096; backward slices matched'
                and lines[3] == 'Range, seek, AVC + AAC: OK' and valid_decode(lines[4:]))


def probe():
    if not __debug__:
        raise RuntimeError('The range checks require Python assertions')
    dll = DLL.resolve()
    print('brisa-stream.dll SHA-256:', sha256(dll.read_bytes()).hexdigest(), flush=True)
    lib = c.CDLL(str(dll))
    callback = c.CFUNCTYPE(None, c.c_void_p)
    lib.stream_start.restype = c.c_void_p
    lib.stream_start.argtypes = [c.c_wchar_p] * 2 + [c.POINTER(c.c_long), c.c_long, callback]
    lib.stream_end.argtypes = [c.c_void_p]
    lib.stream_problem.argtypes = [c.c_void_p]
    lib.stream_problem.restype = c.c_wchar_p
    lib.stream_read.argtypes = [c.c_void_p, c.POINTER(c.c_long), c.POINTER(c.c_long), c.POINTER(c.c_longlong)]
    generation = c.c_long(1)
    jobs = []
    error = c.create_unicode_buffer(224)
    stream = lib.stream_start('aqz-KE-bpKQ', error, c.byref(generation), 1, callback(jobs.append))
    if not stream:
        raise RuntimeError(error.value)
    try:
        assert jobs[0] and not jobs[-1]

        vt = c.cast(stream, c.POINTER(c.POINTER(c.c_void_p)))[0]
        fetch = c.WINFUNCTYPE(c.c_long, c.c_void_p, c.c_void_p, c.c_ulong, c.POINTER(c.c_ulong))(vt[3])
        seek = c.WINFUNCTYPE(c.c_long, c.c_void_p, c.c_longlong, c.c_ulong, c.POINTER(c.c_ulonglong))(vt[5])
        end = c.c_ulonglong()
        assert seek(stream, 0, 2, c.byref(end)) == 0 and end.value - 262144 > 8004095
        assert seek(stream, -1, 0, None) < 0
        assert fetch(stream, c.create_string_buffer(1), 1, None) == 1

        position = c.c_ulonglong()

        def read(first, last):
            assert seek(stream, first, 0, c.byref(position)) == 0 and position.value == first
            data = c.create_string_buffer(last-first+1)
            got = c.c_ulong()
            hr = fetch(stream, data, len(data), c.byref(got))
            if hr or got.value != len(data):
                raise AssertionError(f'{first}..{last}: {got.value} bytes, HRESULT {hr & 0xffffffff:08x}, '
                                     f'{lib.stream_problem(stream) or "no stream error"}')
            return data.raw

        def counts():
            v, a, size = c.c_long(), c.c_long(), c.c_longlong()
            lib.stream_read(stream, c.byref(v), c.byref(a), c.byref(size))
            return v.value, a.value, size.value

        # Repeat the native reader's sequence. The trailing free box must not
        # require a network seek or evict initial video/audio fragments.
        head = read(0, 262143)
        before = counts()
        start = end.value - 262144
        trailer = (262144).to_bytes(4, 'big') + b'free' + bytes(262136)
        assert read(start, end.value - 1) == trailer
        assert read(start + 1, start + 9) == trailer[1:10]
        assert read(start + 5, start + 6) == b're'
        assert read(end.value - 2, end.value - 1) == bytes(2)
        assert counts() == before and read(0, 262143) == head and counts()[2] == before[2]
        print('Native tail probe and first 256 KiB reread: 0 additional HTTP bytes; initial', before[2])
        # Consecutive 256 KiB reads exercise read-ahead. Compare slices
        # spanning the virtual file's read boundaries after a distant seek.
        prefix = head + b''.join(read(i, i+262143) for i in range(262144, 1048576, 262144))
        assert b'avc1' in prefix and b'mp4a' in prefix
        assert read(520000, 650000) == prefix[520000:650001]
        distant = read(8000000, 8004095)
        offset = position.value
        assert distant != prefix[:4096] and seek(stream, 0, 1, c.byref(position)) == 0
        after = position.value
        assert after == offset + len(distant)
        assert read(261888, 262399) == prefix[261888:262400]
        assert read(786176, 786687) == prefix[786176:786688]
        print(f'IStream seek: {offset}, read {len(distant)} bytes, position {after}; backward slices matched')
        print('Range, seek, AVC + AAC: OK')
        # Feed complete ISO boxes only. FFmpeg is a test dependency, never part of the browser.
        at = 0
        while at+8 <= len(prefix):
            size = int.from_bytes(prefix[at:at+4], 'big')
            assert size >= 8
            if at+size > len(prefix):
                break
            at += size
        print('\n'.join(decode(prefix[:at])))
    finally:
        lib.stream_end(stream)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--out', type=Path, help='Record one run, e.g. RESULTS/stream.txt-reintento1')
    out = parser.parse_args().out
    if out is None:
        return probe()
    # Run exactly the suite command once, retaining its actual exit code and
    # both output streams (also on HTTP denial). Never reuse a recording.
    out.mkdir(parents=True, exist_ok=False)
    digest = sha256(DLL.read_bytes()).hexdigest()
    run = subprocess.run([sys.executable, '-B', __file__], capture_output=True)
    output = run.stdout.decode('utf-8', 'replace')
    errors = run.stderr.decode('utf-8', 'replace')
    ok = run.returncode == 0 and not errors and valid_stream(output, digest)
    record = dict(dll_sha256=digest, exit_code=run.returncode, stdout=output, stderr=errors, ok=ok)
    (out / 'summary.json').write_text(json.dumps(record, indent=2) + '\n', encoding='utf-8')
    sys.stdout.buffer.write(run.stdout)
    sys.stderr.buffer.write(run.stderr)
    return int(not ok)


if __name__ == '__main__':
    raise SystemExit(main())
