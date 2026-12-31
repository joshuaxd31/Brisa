param([switch]$Tests, [switch]$Compare)
$ErrorActionPreference = 'Stop'
Push-Location $PSScriptRoot
try {
    New-Item -ItemType Directory -Force dist | Out-Null
    $flags = @('-std=c11','-Os','-Wall','-Wextra','-Werror','-DUNICODE','-D_UNICODE','-D_WIN32_WINNT=0x0A00','-finput-charset=UTF-8','-ffunction-sections','-fdata-sections','-Wl,--gc-sections,--no-insert-timestamp')
    & ./build-js.ps1 -Tests:$Tests
    & ./build-net.ps1 -Tests:$Tests
    & windres -i brisa.rc -O coff -o dist/brisa-res.o
    if ($LASTEXITCODE) { throw 'Failed to compile the Windows manifest' }
    # Some distributions of MinGW add a second manifest at link time. Keep
    # their original CRT end files and omit just the default manifest.
    $spec = (& gcc -dumpspecs | Select-String '^\*endfile:$' -Context 0,1).Context.PostContext[0]
    if (!$spec) { throw 'Could not determine the MinGW configuration' }
    $spec = $spec.Replace('%{!shared:%:if-exists(default-manifest.o%s)}','')
    Set-Content dist/app.specs "*endfile:`n$spec`n" -Encoding ascii
    $web = @('doc.c','layout.c','css.c','text.c','lightweight.c')
    $app = @('-specs=dist/app.specs','dist/brisa-res.o','-DBRISA_LIGHT','-municode','-mwindows','-s','main.c','tabs.c','chrome.c','loader.c','cookies.c','feed.c','pages.c','meter.c','resources.c','media.c','script_module.c') + $web
    $libs = @('-limm32','-lmfuuid','-luser32','-lgdi32')
    $net = @('dist/net.a','-lws2_32','-lbcrypt','-lnormaliz')
    & gcc @flags -shared -s stream.c mux.c -o dist/brisa-stream.dll -luuid -lwinhttp
    if ($LASTEXITCODE) { throw 'Failed to build the YouTube module' }
    & ./build-image.ps1
    # URL handling and the PNG decoder stay available while the network is idle.
    & gcc @flags @app -DBRISA_NET_MODULE net_module.c dist/net.a -o dist/brisa.exe @libs
    if ($LASTEXITCODE) { throw 'Failed to build Brisa' }
    if ($Compare) {
        # Only the PNG reader's zlib objects are needed from net.a here.
        & gcc @flags @app net.c dist/net.a -lwinhttp -o dist/brisa-winhttp.exe @libs
        if ($LASTEXITCODE) { throw 'Failed to build the WinHTTP comparison executable' }
    }
    if ($Tests) {
        & gcc @flags @app -DBRISA_CANVAS_PIXELS=0 -DBRISA_NET_MODULE net_module.c dist/net.a -o dist/bands.exe @libs
        if ($LASTEXITCODE) { throw 'Failed to build the banded repaint control executable' }
        & gcc @flags tests/nv12.c -o dist/nv12-test.exe
        if ($LASTEXITCODE) { throw 'Failed to build the NV12 test' }
        & ./dist/nv12-test.exe
        if ($LASTEXITCODE) { throw 'NV12 test failed' }
        New-Item -ItemType Directory -Force dist/isolated | Out-Null
        & gcc @flags tests/light.c lightweight.c -o dist/isolated/light.exe
        if ($LASTEXITCODE) { throw 'Failed to build the static decoder' }
        & gcc @flags -DBRISA_LIGHT tests/light.c lightweight.c dist/net.a -o dist/isolated/strips.exe
        if ($LASTEXITCODE) { throw 'Failed to build the strip decoding test' }
        Push-Location dist/isolated
        try {
            & python -B ../../tests/light.py
            if ($LASTEXITCODE) { throw 'Small image tests failed' }
            & python -B ../../tests/strips.py
            if ($LASTEXITCODE) { throw 'Strip decoding tests failed' }
        } finally { Pop-Location }
        & gcc @flags -DBRISA_LIGHT tests/light_large.c lightweight.c dist/net.a -o dist/light_large.exe
        if ($LASTEXITCODE) { throw 'Failed to build the image DLL test' }
        Push-Location dist
        try {
            & python -B ../tests/light_large.py
            if ($LASTEXITCODE) { throw 'Large image tests failed' }
        } finally { Pop-Location }
        & gcc @flags tests/mux.c mux.c -o dist/mux-test.exe
        if ($LASTEXITCODE) { throw 'Failed to build the MP4 test' }
        & ./dist/mux-test.exe
        if ($LASTEXITCODE) { throw 'MP4 fragment test failed' }
        & gcc @flags tests/ranges.c mux.c -o dist/ranges-test.exe -luuid -lwinhttp
        if ($LASTEXITCODE) { throw 'Failed to build the range test' }
        & ./dist/ranges-test.exe
        if ($LASTEXITCODE) { throw 'Read-ahead test failed' }
        & gcc @flags tests/photos.c photo.c -o dist/photos.exe -lole32 -lwindowscodecs
        if ($LASTEXITCODE) { throw 'Failed to build the image test' }
        foreach ($case in 'document','style','layout_dark','pages','post','feed','cookies') {
            $extra = @()
            if ($case -eq 'cookies') { $extra = @('cookies.c') }
            if ($case -eq 'pages') { $extra = @('pages.c') }
            if ($case -eq 'feed') { $extra = @('feed.c','-Wl,--wrap,net_post_json') }
            & gcc @flags "tests/$case.c" @extra @web @net @libs -o "dist/$case.exe"
            if ($LASTEXITCODE) { throw "Failed to build $case" }
            & "./dist/$case.exe"
            if ($LASTEXITCODE) { throw "$case test failed" }
        }
        & gcc @flags -DBRISA_NET_MODULE -municode tests/session.c tabs.c net_module.c -o dist/session.exe
        if ($LASTEXITCODE) { throw 'Failed to build session tests' }
        $scratch = New-Item -ItemType Directory -Path (Join-Path $PSScriptRoot "dist/session-$([guid]::NewGuid())")
        try {
            & ./dist/session.exe $scratch.FullName
            if ($LASTEXITCODE) { throw 'Session tests failed' }
        } finally { Remove-Item -LiteralPath $scratch.FullName -Recurse -Force }
        & gcc @flags -municode tests/spike.c meter.c -o dist/spike.exe -luser32 -lgdi32
        if ($LASTEXITCODE) { throw 'Failed to build the spike test' }
        & ./dist/spike.exe (Join-Path $PSScriptRoot "dist/spike-$([guid]::NewGuid()).csv")
        if ($LASTEXITCODE) { throw 'Spike test failed' }
    }
} finally { Pop-Location }
