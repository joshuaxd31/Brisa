"""Run against light.exe in a temporary directory. Requires Pillow."""
from io import BytesIO
from pathlib import Path
from subprocess import check_output
from tempfile import TemporaryDirectory

from PIL import Image, ImageChops, ImageStat


def encode(image, fmt, **options):
    out = BytesIO()
    image.save(out, fmt, **options)
    return out.getvalue()


def check(name, data, box, expected=None, jpeg=False):
    src.write_bytes(data)
    result = check_output([exe, src, *map(str, box), dst if expected else 'reject'], text=True)
    print(name, result.strip())
    if expected is None:
        return
    size = tuple(map(int, result.split()[:2]))
    assert size == expected.size
    raw = dst.read_bytes()
    assert len(raw) == 4 * size[0] * size[1] and set(raw[3::4]) == {255}
    actual = Image.frombytes('RGB', size, raw, 'raw', 'BGRX')
    diff = ImageChops.difference(expected, actual)
    if jpeg:  # IDCT rounding varies between libjpeg and stb.
        assert max(ImageStat.Stat(diff).mean) < 2
    else:
        assert diff.getbbox() is None


exe = Path('light.exe').resolve()
with TemporaryDirectory(dir='.') as tmp:
    src, dst = Path(tmp) / 'image', Path(tmp) / 'pixels'
    im = Image.new('RGBA', (3, 2))
    im.putdata([(255, 0, 0, 255), (0, 255, 0, 128), (0, 0, 255, 0),
                (255, 255, 0, 64), (0, 0, 255, 255), (0, 0, 0, 255)])
    white = Image.alpha_composite(Image.new('RGBA', im.size, 'white'), im).convert('RGB')
    png = encode(im, 'PNG')
    check('alpha', png, (300, 200), white)
    # Horizontal coverage is [2,1,0] then [0,1,2]; both rows have equal weight.
    scaled = Image.new('RGB', (2, 1))
    scaled.putdata([(191, 128, 127), (106, 128, 149)])
    check('area', png, (2, 1), scaled)
    check('vertical area', encode(im.transpose(Image.Transpose.TRANSPOSE), 'PNG'),
          (1, 2), scaled.transpose(Image.Transpose.TRANSPOSE))
    check('shrink', encode(Image.new('RGBA', (512, 256), (255, 0, 0, 128)), 'PNG'),
          (73, 50), Image.new('RGB', (73, 37), (255, 127, 127)))
    bmp = encode(white, 'BMP')
    check('BMP', bmp, (3, 2), white)
    pal = Image.new('P', (3, 2))
    pal.putpalette([0, 255, 0, 255, 0, 0])
    pal.putdata([0, 1, 0, 1, 1, 0])
    expected = Image.new('RGB', pal.size, 'white')
    expected.paste('red', (0, 0, 3, 2), pal.point(lambda x: 255 if x else 0, 'L'))
    for fmt in ('PNG', 'GIF'):
        check(fmt, encode(pal, fmt, transparency=0), (3, 2), expected)
    rgb = white.resize((101, 67))
    for subsampling in range(3):
        for progressive in (False, True):
            jpg = encode(rgb, 'JPEG', subsampling=subsampling, progressive=progressive)
            check(f'JPEG {subsampling=} {progressive=}', jpg, rgb.size,
                  Image.open(BytesIO(jpg)).convert('RGB'), True)
    gray = encode(rgb.convert('L'), 'JPEG')
    check('gray', gray, rgb.size, Image.open(BytesIO(gray)).convert('RGB'), True)
    check('JPEG downscale', encode(Image.new('RGB', (500, 225), 'blue'), 'JPEG'),
          (250, 250), Image.new('RGB', (250, 113), 'blue'), True)
    check('thin', encode(Image.new('RGB', (1, 1024), 'red'), 'PNG'), (5, 1),
          Image.new('RGB', (1, 1), 'red'))
    for i, invalid in enumerate([b'?', b'unknown' * 15, bmp[:-1], png[:33], jpg[:64],
                                 png + bytes(512 * 1024), encode(Image.new('L', (4097, 1)), 'PNG'),
                                 encode(Image.new('L', (1024, 1024)), 'PNG'),
                                 encode(Image.new('RGBA', (512, 512)), 'PNG'),
                                 encode(Image.new('RGB', (512, 512)), 'JPEG',
                                        progressive=True, subsampling=0)]):
        check(f'reject {i}', invalid, (64, 64))
    check('bad box', png, (0, 32))
