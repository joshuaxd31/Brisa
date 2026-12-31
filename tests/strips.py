"""Compare the app's strip decoder to the standalone full-plane reference."""
from pathlib import Path
from random import Random
from struct import pack, unpack_from
from subprocess import check_output
from tempfile import TemporaryDirectory
from zlib import crc32

from PIL import Image, ImageFile


def fragment(png, *, truncate=False):
    # Even the zlib header and checksum can span several IDAT chunks.
    pos = 8
    payload = bytearray()
    while pos < len(png):
        n, tag = unpack_from('>I4s', png, pos)
        if tag == b'IDAT':
            payload.extend(png[pos + 8:pos + 8 + n])
        pos += n + 12
    if truncate:
        # Keep chunk lengths, CRCs and IEND valid so inflate sees the short stream.
        del payload[len(payload) // 2:]
    out = bytearray(png[:33])
    stops = [0, 0, 1, 2, *range(3, len(payload) - 4, 509), *range(len(payload) - 4, len(payload)+1)]
    for a, b in zip(stops, stops[1:]):
        data = b'IDAT' + payload[a:b]
        out.extend(pack('>I', b - a) + data + pack('>I', crc32(data)))
    return out + png[-12:]


def compare(src, w, h):
    dest = src.with_suffix('.bgrx')
    raw = []
    for exe in ('light.exe', 'strips.exe'):
        check_output([Path(exe).resolve(), src, str(w), str(h), dest])
        raw.append(dest.read_bytes())
    assert raw[0] and raw[0] == raw[1], (src, w, h)
    return len(raw[0]) // 4


def incomplete(root):
    exe = Path('strips.exe').resolve()
    assert not exe.with_name('brisa-image.dll').exists(), 'run in dist/isolated without WIC'
    # Above the full-plane limit, both complete controls require strips.
    im = Image.linear_gradient('L').resize((1024, 768)).convert('RGB')
    im.save(root / 'full.jpg', restart_marker_blocks=7)
    im.save(root / 'full-progressive.jpg', progressive=True, restart_marker_blocks=7)
    im.convert('L').save(root / 'gray.jpg', restart_marker_blocks=7)
    im.convert('L').save(root / 'gray-progressive.jpg', progressive=True, restart_marker_blocks=7)
    im.save(root / 'full.png')
    rejected = 0
    controls = [('full.jpg', 2), ('full-progressive.jpg', 2), ('full.png', 12),
                ('gray.jpg', 2), ('gray-progressive.jpg', 2)]
    for name, end in controls:
        src = root / name
        ext = src.suffix[1:]
        dest = src.with_suffix('.bgrx')
        info = check_output([exe, src, '256', '256', dest], text=True)
        assert info.split()[:2] == ['256', '192'] and dest.stat().st_size == 256 * 192 * 4, info
        # Invalid boxes and native output above the isolated 256 KiPixel cap.
        for w, h in ((0, 256), (256, 0), im.size):
            check_output([exe, src, str(w), str(h), 'reject'])
            rejected += 1
        data = src.read_bytes()
        cuts = {'half': data[:len(data) // 2], 'no-end': data[:-end]}
        if ext == 'png':
            cuts['short-idat'] = fragment(data, truncate=True)
        for name, sample in cuts.items():
            path = root / f'{name}.{ext}'
            path.write_bytes(sample)
            check_output([exe, path, '256', '256', 'reject'])
            rejected += 1
    print(f'JPEG/PNG strips: {len(controls)} size controls, {rejected} rejections')


def grayscale(root):
    rng = Random(921)
    pixels = cases = 0
    for w, h in ((257, 257), (402, 235), (1027, 79), (4096, 16)):
        image = Image.frombytes('L', (w, h), rng.randbytes(w*h))
        for interval in (0, 1, 7, 40):
            # As for color, use a sequential reference: stb's full-plane
            # progressive reader can skip buffered bits after marker lookahead.
            src, dest = root / 'gray.jpg', root / 'gray.bgrx'
            outputs = []
            for exe, progressive in [('light.exe', False), ('strips.exe', False), ('strips.exe', True)]:
                image.save(src, quality=83, progressive=progressive, restart_marker_blocks=interval)
                results = []
                for x, y in ((w, h), (199, 173)):
                    check_output([Path(exe).resolve(), src, str(x), str(y), dest])
                    results.append(dest.read_bytes())
                outputs.append(results)
            assert all(outputs[0]) and outputs[0] == outputs[1] == outputs[2], (w, h, interval)
            pixels += sum(len(data) // 4 for data in outputs[0]) * 2
            cases += 4
    print(f'Grayscale JPEG: {cases} comparisons, {pixels} identical pixels')


def progressive(root):
    # Both encodings have the same quantized DCT coefficients. Use sequential
    # full-plane reconstruction as a reference, including at restart markers.
    rng = Random(874)
    pixels = cases = 0
    old = ImageFile.MAXBLOCK
    try:
        ImageFile.MAXBLOCK = 4 << 20
        for w, h in ((257, 257), (402, 235), (1027, 79), (512, 160), (4096, 16)):
            image = Image.frombytes('RGB', (w, h), rng.randbytes(w*h*3))
            src, dest = root/'img.jpg', root/'img.raw'
            for sub in range(3):
                for restart in (0, 1, 7, 40):
                    raw = []
                    for index, exe in enumerate(('light.exe', 'strips.exe')):
                        image.save(src, quality=84, subsampling=sub, progressive=bool(index),
                                   restart_marker_blocks=restart)
                        assert (b'\xff\xc2' if index else b'\xff\xc0') in src.read_bytes()
                        check_output([Path(exe).resolve(), src, '400', '400', dest])
                        raw.append(dest.read_bytes())
                    assert raw[0] and raw[0] == raw[1], (w, h, sub, restart)
                    cases += 1
                    pixels += len(raw[0]) // 4
    finally:
        ImageFile.MAXBLOCK = old
    print(f'Progressive JPEG: {cases} comparisons, {pixels} identical pixels')


def main():
    rng = Random(301)
    count = pixels = 0
    with TemporaryDirectory(dir='.') as tmp:
        root = Path(tmp)
        for width, height in ((193, 171), (321, 223), (387, 224), (257, 225), (1025, 33), (4096, 8)):
            im = Image.frombytes('RGB', (width, height), rng.randbytes(width * height * 3))
            for sub in range(3):
                for restart in (0, 7):
                    src = root / f'photo-{width}-{sub}-{restart}.jpg'
                    im.save(src, quality=85, subsampling=sub, restart_marker_blocks=restart)
                    if restart:
                        assert b'\xff\xdd' in src.read_bytes(), 'restart marker tests need Pillow 10.2+'
                    for box in ((width, height), (width // 3, max(1, height // 3))):
                        pixels += compare(src, *box)
                        count += 1
        for mode in ('RGB', 'RGBA'):
            im = Image.frombytes(mode, (391, 193), rng.randbytes(391 * 193 * len(mode)))
            src = root / f'{mode}.png'
            im.save(src)
            src.write_bytes(fragment(src.read_bytes()))
            for box in (im.size, (246, 139), (1, 1)):
                pixels += compare(src, *box)
                count += 1
        # tRNS does not use the scanline path. Verify the retry via stb.
        Image.new('RGB', (391, 193), (12, 24, 36)).save(src, transparency=(12, 24, 36))
        pixels += compare(src, 120, 60)
        incomplete(root)
        grayscale(root)
        progressive(root)
    print(f'JPEG/PNG: {count + 1} comparisons, {pixels} identical pixels')


if __name__ == '__main__':
    main()
