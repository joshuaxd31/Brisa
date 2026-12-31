# Static WebP in brisa-image.dll

## Source and verification

- Official [libwebp 1.6.0 source archive](https://storage.googleapis.com/downloads.webmproject.org/releases/webp/libwebp-1.6.0.tar.gz), 4,296,070 bytes.
- [Tag v1.6.0](https://chromium.googlesource.com/webm/libwebp/+/refs/tags/v1.6.0), commit `4fa21912338357f89e4fd51cf2368325b59e9bd9`.
- Archive SHA-256: `e4ab7009bf0629fd11982d4c2aa83964cf244cffba7347ecd39019a9e38c4564`. Checked before extraction against [Buildroot 2026.02](https://github.com/buildroot/buildroot/blob/2026.02/package/webp/webp.hash) and [Homebrew](https://github.com/Homebrew/homebrew-core/blob/0bc75cb1da589c6e435aa3dcbc1d5ceea00cf066/Formula/w/webp.rb).
- Google Inc., [BSD-3-Clause](libwebp-1.6.0/LICENSE) and [additional patent grant](libwebp-1.6.0/PATENTS). Upstream `COPYING` is stored verbatim as `LICENSE`. `AUTHORS` and `PATENTS` retain their upstream names.

`libwebp-1.6.0/` contains 26 upstream C files, their 28 required headers and the three files above, compared byte-for-byte with the archive. The only local addition there is [src/webp/config.h](libwebp-1.6.0/src/webp/config.h). For updates, review the decoder and common source lists in `src/{dec,dsp,utils}/Makefile.am` and the explicit list in [build-image.ps1](../../build-image.ps1). Use `gcc -MM` with the build flags to identify required headers. Shared utilities include `encode.h` and `mux_types.h` for type declarations. The build omits the encoder, muxer, demuxer, incremental decoder, SIMD variants and worker threads. Whole-program LTO discards unused public APIs in the common files.

## Offline build and limits

Run `& ./build-image.ps1` in the project directory with PowerShell and MinGW-w64 x64. `-OutDir <directory>` selects an isolated output directory. The script builds `brisa-image.dll` entirely from local sources. Only `brisa_image_decode` and `brisa_image_close` are exported.

`lightweight.c` forwards RIFF/WEBP to the existing on-demand module. The DLL checks the features before allocating output and handles WebP before COM initialization. It accepts static VP8 and VP8L, including VP8X metadata and transparency. Input is limited to 3 MiB, 16,384 pixels per side and 1,000,000 canvas pixels. Animated images are rejected. Metadata such as ICC profiles and EXIF orientation is ignored.

libwebp scales into a `VirtualAlloc` buffer fitted to the requested box without enlarging. The DLL composites BGRA over white in place. The resulting opaque BGRX pixels survive DLL unload. VP8L can still allocate a full internal raster. `WEBP_MAX_ALLOCABLE_MEMORY` caps each internal allocation at 8 MiB; simultaneous allocations can exceed that amount.

[tests/light_large.py](../../tests/light_large.py) generates its own fixtures with Pillow including WebP support. Run it from the directory containing `light_large.exe` and the DLL. For a separate 736×414 sample, run `./light_large.exe path/to/banner.webp 400 225 1` there. This checks five decodes, DLL lifetime, output dimensions and opacity, and writes `pixels.bgrx` for comparison.
