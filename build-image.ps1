param([string]$OutDir = "$PSScriptRoot/dist")
$ErrorActionPreference = 'Stop'
New-Item -ItemType Directory -Force $OutDir | Out-Null
# MinGW derives the DLL image base from the entire -o argument. Keep that
# argument identical in the release build and in isolated test directories.
Push-Location -LiteralPath $OutDir
try {
    $webp = "$PSScriptRoot/vendor/image/libwebp-1.6.0"
    # Static images only. Keep the decoder and its scalar DSP routines private
    # to the DLL; LTO drops unused APIs from libwebp's shared utility files.
    $sources = @(
        'dec/alpha_dec', 'dec/buffer_dec', 'dec/frame_dec', 'dec/io_dec', 'dec/quant_dec',
        'dec/tree_dec', 'dec/vp8_dec', 'dec/vp8l_dec', 'dec/webp_dec',
        'dsp/alpha_processing', 'dsp/cpu', 'dsp/dec', 'dsp/dec_clip_tables', 'dsp/filters',
        'dsp/lossless', 'dsp/rescaler', 'dsp/upsampling', 'dsp/yuv',
        'utils/bit_reader_utils', 'utils/color_cache_utils', 'utils/huffman_utils',
        'utils/quant_levels_dec_utils', 'utils/random_utils', 'utils/rescaler_utils',
        'utils/thread_utils', 'utils/utils'
    ) | ForEach-Object { "$webp/src/$_.c" }
    $flags = @('-std=c11','-Os','-Wall','-Wextra','-Werror','-DUNICODE','-D_UNICODE',
               '-D_WIN32_WINNT=0x0A00','-finput-charset=UTF-8','-ffunction-sections','-fdata-sections',
               '-Wl,--gc-sections,--no-insert-timestamp','-flto','-flto-partition=one','-fwhole-program',
               '-DNDEBUG','-DHAVE_CONFIG_H',"-I$webp")
    & gcc @flags -shared -static-libgcc -s "$PSScriptRoot/vendor/image/large.c" "$PSScriptRoot/photo.c" @sources -o brisa-image.dll -lole32 -lwindowscodecs
    if ($LASTEXITCODE) { throw 'Failed to build brisa-image.dll' }
} finally { Pop-Location }
