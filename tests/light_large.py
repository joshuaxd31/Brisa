"""Run light_large.exe beside brisa-image.dll, with fixtures in a temporary cwd."""
from pathlib import Path
from subprocess import run
from tempfile import TemporaryDirectory

from PIL import Image, ImageChops, ImageStat


def probe(name, size, plugin=True):
    run([exe, name, *map(str, size), str(int(plugin))], cwd=folder, check=True)


def test(name, image, size, plugin=True, **options):
    image.save(folder / name, **options)
    probe(name, size, plugin)
    if size == (0, 0):
        return
    raw = (folder / 'pixels.bgrx').read_bytes()
    actual = Image.frombytes('RGB', size, raw, 'raw', 'BGRX')
    if name.endswith('.webp') and not options.get('lossless'):
        # Compare to the encoded VP8 colors, including chroma subsampling.
        with Image.open(folder / name) as encoded:
            image = encoded.convert('RGBA')
    expected = Image.alpha_composite(Image.new('RGBA', image.size, 'white'), image.convert('RGBA'))
    diff = ImageChops.difference(expected.convert('RGB').resize(size), actual)
    if options.get('lossless') and size == image.size:
        assert diff.getbbox() is None, name
    assert max(ImageStat.Stat(diff).mean) < 2, name


exe = Path('light_large.exe').resolve()
with TemporaryDirectory(dir='.') as tmp:
    folder = Path(tmp)
    source = Image.linear_gradient('L').resize((1000, 1000))
    gallery = Image.merge('RGB', (source, source.transpose(Image.Transpose.ROTATE_90),
                                  source.transpose(Image.Transpose.FLIP_TOP_BOTTOM)))
    test('small.jpg', gallery.resize((220, 220)), (220, 220), False, quality=90)
    # Inflated scanlines plus a second raster would exceed 1536 KiB. Test
    # both row prediction and alpha compositing without loading the plugin.
    rows = gallery.resize((960, 238)).convert('RGBA')
    rows.putalpha(source.resize(rows.size))
    test('rows.png', rows, (400, 99), False)
    test('rgb.png', rows.convert('RGB'), (400, 99), False)
    test('odd-rgb.png', gallery.resize((823, 509)), (400, 247), False)
    test('transparent-rgb.png', rows.convert('RGB'), (400, 99), transparency=(17, 13, 99))
    for progressive in (False, True):
        test(f'gallery-{int(progressive)}.jpg', gallery, (400, 400), False, quality=90,
             subsampling=0, progressive=progressive)
    test('progressive-gray.jpg', source, (400, 400), False, quality=90, progressive=True)
    test('sequential-gray.jpg', source, (400, 400), False, quality=90, restart_marker_blocks=7)
    test('panorama.jpg', gallery.resize((3840, 312)), (400, 33), False, quality=91, subsampling=2)
    test('beyond-strips.jpg', gallery.resize((2500, 1700)), (400, 272), quality=89, subsampling=2)
    test('alpha.png', Image.new('RGBA', (1200, 800), (255, 0, 0, 128)), (400, 267), False)
    test('wide.png', Image.new('RGBA', (5000, 1500), (0, 0, 255, 128)), (400, 120))
    test('large-input.png', gallery, (400, 400), compress_level=0)
    test('over-input.png', gallery.resize((1100, 1100)), (0, 0), False, compress_level=0)
    test('over-cache.jpg', gallery.resize((1100, 1100)), (0, 0), False, progressive=True)

    # Static VP8, VP8X with metadata or ALPH, and VP8L. The synthetic banner
    # exercises the same fit as the 736x414 sample without shipping a photo.
    test('limit.webp', gallery, (400, 400), quality=90)
    metadata = Image.Exif()
    metadata[0x0112] = 1  # Orientation: top left
    test('banner.webp', gallery.resize((736, 414)), (400, 225), quality=90, exif=metadata)
    test('alpha.webp', rows, (400, 99), quality=95)
    test('lossless.webp', rows.transpose(Image.Transpose.TRANSPOSE), (99, 400), lossless=True)
    tiny = Image.new('RGBA', (3, 2))
    tiny.putdata([(19, 161, 210, 17), (120, 0, 200, 128), (255, 0, 0, 0),
                  (8, 165, 23, 255), (15, 15, 250, 255), (76, 22, 0, 88)])
    test('native.webp', tiny, tiny.size, lossless=True)
    test('animated.webp', tiny, (0, 0), lossless=True, save_all=True,
         append_images=[Image.new('RGBA', tiny.size, 'blue')])
    test('over-canvas.webp', Image.new('RGB', (1001, 1000)), (0, 0), lossless=True)
    test('over-input.webp', tiny, (0, 0), False, lossless=True, xmp=b'x' * (3 * 1024 * 1024))
    data = (folder / 'limit.webp').read_bytes()
    (folder / 'truncated.webp').write_bytes(data[:len(data) // 2])
    probe('truncated.webp', (0, 0))
