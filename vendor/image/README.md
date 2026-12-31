# Experimental Photo decoder

Both `brisa.exe` and `brisa-winhttp.exe` use `lightweight.c` with the
existing `photo.h`. `-DBRISA_LIGHT` skips the loader's COM setup and adds
JPEG strips and PNG rows alongside the full-plane decoders. The executables
link zlib from `dist/net.a` for PNG rows, independently of `brisa-net.dll`.
The standalone full-plane decoder needs only Kernel32 and the compiler runtime.

For large JPEG/PNG and [static WebP](WEBP.md) support, place `brisa-image.dll`
beside the executable. Build it with `build-image.ps1`, which links the vendored
libwebp decoder and the WIC path. Keep the worker's `photo_close()` call.

## Build and test (MinGW-w64, PowerShell)

From `brisa/lab/pestanas`, run `./build.ps1 -Tests` in PowerShell 7. The complete
build needs MinGW-w64 UCRT x64 with GCC 15+ (for `#embed` in `script.c`),
`ar` and `windres` on PATH. The image tests use Python 3 and Pillow 10.2+
with WebP support for JPEG restart markers and WebP fixtures. `-Compare` adds the WinHTTP executable.

To build and run just the image probes after `./build-net.ps1`:

```powershell
$lab = (Get-Location).Path
$tmp = Join-Path ([System.IO.Path]::GetTempPath()) ("brisa-image-" + [guid]::NewGuid().ToString())
New-Item -ItemType Directory -Path "$tmp\standalone","$tmp\plugin" | Out-Null
$flags = @('-std=c11','-Os','-Wall','-Wextra','-Werror','-DUNICODE','-D_UNICODE','-D_WIN32_WINNT=0x0A00','-finput-charset=UTF-8','-ffunction-sections','-fdata-sections','-Wl,--gc-sections,--no-insert-timestamp','-s')
Push-Location "$tmp\standalone"
gcc @flags "$lab\tests\light.c" "$lab\lightweight.c" -o light.exe
gcc @flags -DBRISA_LIGHT "$lab\tests\light.c" "$lab\lightweight.c" "$lab\dist\net.a" -o strips.exe
python -B "$lab\tests\light.py"
python -B "$lab\tests\strips.py"
objdump -p light.exe | Select-String 'DLL Name'
Pop-Location
Push-Location "$tmp\plugin"
& "$lab\build-image.ps1" -OutDir "$tmp\plugin"
gcc @flags -DBRISA_LIGHT "$lab\tests\light_large.c" "$lab\lightweight.c" "$lab\dist\net.a" -o light_large.exe
python -B "$lab\tests\light_large.py"
objdump -p brisa-image.dll | Select-String 'brisa_image|DLL Name'
Pop-Location
```

For one sample, run `./strips.exe image.jpg 250 250 pixels.bgrx` from the
isolated probe directory. Use `./light.exe` for the full-plane reference.
Pass `reject` as the last argument to expect failure. The probe reads the
encoded file before the baseline, then measures process working set (including
shared pages) and private commit. Peak deltas include the returned Photo. Each invocation uses
a fresh process. Both `light.exe` and `strips.exe` check five decodes per
sample, an empty Photo on failure and a final private commit increase of at
most 64 KiB after cleanup.

## JPEG strips and PNG rows (`BRISA_LIGHT`)

`photo_decode()` requires at least 13 bytes of input and a positive width and
height for the requested box. The fast paths accept up to 512 KiB of encoded
input, 4096 pixels per side and 262,144 fitted output pixels. The 1536 KiB
budget includes input, output and live scratch. Source pixel ranges are
inclusive:

| Path | Source pixels | When the decoder tries it |
| --- | ---: | --- |
| Sequential JPEG | 32,768–4,194,304 | One scan containing all components (grayscale or three-component color) |
| Progressive JPEG | 65,536–1,048,576 | Grayscale or three-component color; up to 12 scans, all components in each DC scan and one per AC scan |
| PNG | Up to 1,048,576 | Noninterlaced RGB8 or RGBA8; estimated full buffers reach 128 KiB or exceed the remaining budget |

Both JPEG strip readers require 1×1 sampling for grayscale. Each minimum
coded unit (MCU) then contains one 8×8 block, including for restart counting.
Color sampling factors can be 1 or 2 on each axis. Two alternating MCU rows
keep neighboring chroma samples available across strip boundaries. For
progressive JPEG, the reader first indexes the complete input through EOI.
Each scan keeps its own bit reader, Huffman tables and restart state. The
reader applies all scans and refinements to one MCU row of coefficients
before the inverse DCT, then reuses that storage for the next row.

Small JPEGs and layouts that fail strip selection (such as unusual grayscale
sampling, separate color DC scans or more than 12 scans) use the full-plane
decoder when its 524,288-pixel limit and memory budget allow. Larger eligible
images, progressive row failures and a missing EOI after a sequential strip
decode can trigger WIC. A sequential block decode error fails directly.
Progressive JPEGs and interlaced PNGs above 1,048,576 source pixels are
rejected before either the fast path or WIC decodes the image.

The **128 KiB** PNG threshold applies to the estimated full buffers: a
four-byte-per-pixel raster plus the inflated scanlines (three or four bytes
per pixel and one filter byte per row), each buffer rounded up to 4 KiB.
The encoded file size counts separately against the memory budget.

The PNG reader checks chunk CRCs and feeds consecutive IDAT chunks directly
to zlib, keeping the current and previous scanlines. It requires IEND, the
zlib checksum and the exact decompressed length. If the row path fails or
encounters an unsupported chunk such as `tRNS` or `acTL`, the decoder releases
its scratch and resets the filter. It retries with stb when the estimated
full buffers fit, or requests WIC when they exceed the available budget.

Strips and rows use the same integer area filter as the standalone decoder.
WIC Fant sampling and rounding can produce different pixels.
The loader packs the opaque BGRX result into a top-down, DWORD-aligned
24-bit DIB in place and decommits unused pages before handoff to layout.
The standalone decoder API and cache scheduling still use the BGRX cost.

## Optional large-image path

The first WebP or JPEG/PNG selected for fallback (including eligible images over
the fast path's size or allocation limits) triggers `LoadLibraryExW` with
`LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32`.
The worker frees the decoder scratch before loading the DLL. It caches either
the module or a failed lookup until `photo_close()`. WebP decoding skips COM.
For JPEG/PNG the DLL initializes COM
as MTA on that worker, reuses the WIC factory across images, and releases the
factory before balancing COM and unloading. The default loader calls
`photo_close()` at shutdown and when it retires the network worker between
jobs after 15 seconds of network inactivity. Outstanding Photos remain valid.

Through `lightweight.c`, the optional path accepts up to 3 MiB encoded,
16,384 pixels per side, 64 MiPixels for single-scan baseline JPEG or
noninterlaced PNG, 1 MiPixel for cached frames (including progressive JPEG
and Adam7 PNG), and 1 MiPixel of fitted output. The loader enforces the
3 MiB image limit. These limits apply to Brisa's JPEG/PNG handoff; the
standalone `photo.c` test has wider limits. WIC allocations are outside
the fast path's 1536 KiB budget. GIF and BMP never trigger this DLL.

## Regression results and compatibility

Recorded results from `results/v2-opt2/compilacion.txt` for
[`tests/strips.py`](../../tests/strips.py) with `light.exe` and `strips.exe`
isolated from `brisa-image.dll`:

- **Grayscale JPEG:** 64 byte-for-byte comparisons, 2,907,080 identical
  output pixels. Both sequential and progressive strips match the sequential
  full-plane reference at native and reduced sizes, with restart intervals
  of 1, 7 and 40 and with no restarts.
- **Progressive color JPEG:** 60 byte-for-byte comparisons, 2,674,188 identical
  output pixels. The reference decodes a sequential encoding of the same
  source with matching quantization and subsampling. Cases cover 4:4:4,
  4:2:2 and 4:2:0, odd dimensions, widths up to 4096, and restart intervals
  of 1, 7 and 40 as well as no restarts.
- **Sequential color JPEG and PNG:** 79 comparisons, 2,310,454 identical output
  pixels. These include native and reduced sizes, fragmented IDAT data
  (including the zlib header and checksum) and the `tRNS` retry through stb.
- **Size and truncation:** all five 1024×768 controls decoded to 256×192
  (sequential and progressive JPEG in color and grayscale, plus PNG).
  The 26 expected rejections cover 15 size requests (zero width, zero
  height or native output above the limit), five files cut in half, five
  missing end markers (JPEG EOI or PNG IEND) and a short PNG deflate stream
  with valid chunk CRCs and IEND.

The rejection counts apply to the isolated probes. In an earlier local
check with `light_large.exe`, WIC returned 400×300 output for the 1024×768
progressive JPEG cut in half or missing EOI, both with and without restart
markers. A successful fallback does not guarantee a complete image.

[`tests/light_large.py`](../../tests/light_large.py) checks pixels, DLL loading
and unloading, and whether a Photo survives `photo_close()`. These are
process peak working sets over five decodes (`peak5`, including shared pages)
from the same build:

| Input | Output | Decoder | Peak (KiB) |
| --- | --- | --- | ---: |
| 1000×1000 progressive grayscale JPEG | 400×400 | Strips | 3,772 |
| 1000×1000 sequential grayscale JPEG | 400×400 | Strips | 3,660 |
| 1000×1000 progressive JPEG, 4:4:4 | 400×400 | Strips | 3,952 |
| 1000×1000 sequential JPEG, 4:4:4 | 400×400 | Strips | 3,724 |
| 1200×800 RGBA PNG | 400×267 | Rows | 3,448 |
| 2500×1700 sequential JPEG | 400×272 | WIC | 7,200 |

Before grayscale strips, the 1000×1000 progressive grayscale JPEG used WIC
and peaked at 9,200 KiB (`results/build-progressive.txt`). The 1100×1100
progressive JPEG exceeded the cached-frame limit in both runs and was
rejected without loading the DLL.

## Standalone limits and memory (without `BRISA_LIGHT` or the DLL)

- One decode at a time; a concurrent call fails with an empty Photo. Any thread
  can release a returned Photo. Pixels are opaque, top-down BGRX over white.
  Integer area filtering preserves aspect ratio and never upscales.
- 512 KiB encoded input, 4096 pixels per side, 524,288 source pixels and
  262,144 output pixels. Each decode has a 1536 KiB budget for the input
  length and all live image allocations, including output, rounded to 4 KiB
  pages. Reallocation charges both blocks. Code, stack, previous Photos and
  network buffer spare capacity are separate.
- Baseline/progressive grayscale and three-component JPEG retain the source
  planes, release progressive coefficients after IDCT and convert one row at
  a time. Standard PNG up to 8 bits/channel, first-frame GIF and ordinary
  bottom-up BMP shrink in place and decommit unused pages. Some valid images
  exceed the allocation budget. CMYK, 16-bit PNG and WebP are unsupported.

Historical cold probe measurements before adding the DLL path, in KiB,
on Wikimedia thumbnails:

| Source | Output | Peak working set | Increase | Live private increase |
| --- | --- | ---: | ---: | ---: |
| [Cat03, 330 px](https://upload.wikimedia.org/wikipedia/commons/thumb/3/3a/Cat03.jpg/330px-Cat03.jpg) | 220×220 | 3320 | 420 | 192 |
| [Cat03, 500 px](https://upload.wikimedia.org/wikipedia/commons/thumb/3/3a/Cat03.jpg/500px-Cat03.jpg) | 250×250 | 3616 | 680 | 248 |
| [Fronalpstock, 500 px](https://upload.wikimedia.org/wikipedia/commons/thumb/3/3f/Fronalpstock_big.jpg/500px-Fronalpstock_big.jpg) | 250×113 | 3268 | 356 | 112 |
| [Wikipedia logo, 250 px](https://upload.wikimedia.org/wikipedia/commons/thumb/8/80/Wikipedia-logo-v2.svg/250px-Wikipedia-logo-v2.svg.png) | 250×229 | 3416 | 472 | 232 |

These figures cover the standalone probe. Measure the complete application
separately with its document, network stack and image cache loaded.

## Source and license

Unmodified [stb_image.h v2.34](https://github.com/nothings/stb/blob/21866938dc8288aec83f31bb02e655a0d3847cd7/stb_image.h)
and [LICENSE](https://github.com/nothings/stb/blob/21866938dc8288aec83f31bb02e655a0d3847cd7/LICENSE)
from `nothings/stb` by Sean Barrett and contributors, including Jean-Marc
Lienher (GIF). Brisa uses the [MIT option](LICENSE) (alternative A; the
public domain option is also available). Header SHA-256:
`dfc2aadda6295f67f677587773f25e5bf8c8ad427ed0db7c518525c91e72e020`.
The JPEG readers use internal stb structures and functions. Review scan
state, restart handling, component sizing and allocation assumptions on
version bumps. The PNG row reader uses [zlib 1.4](../net/zlib-1.4/LICENSE)
by Jean-loup Gailly and Mark Adler. See [NOTICES.md](../../NOTICES.md)
for redistribution and credits.
