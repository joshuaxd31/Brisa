param([switch]$Tests)
$ErrorActionPreference = 'Stop'
Push-Location $PSScriptRoot
try {
    $obj = 'dist/net-obj'
    $tls = 'vendor/net/mbedtls-3.6.8'
    $zlib = 'vendor/net/zlib-1.4'
    New-Item -ItemType Directory -Force $obj | Out-Null
    $flags = @('-std=c11','-Os','-D_WIN32_WINNT=0x0A00','-DUNICODE','-D_UNICODE',
               '-ffunction-sections','-fdata-sections','-finput-charset=UTF-8',
               '-DMBEDTLS_CONFIG_FILE=<brisa_tls.h>','-Ivendor/net',"-I$tls/include","-I$zlib","-I$obj")
    $strict = @('-Wall','-Wextra','-Werror')

    # Compile serially. Header/config changes invalidate the whole vendor build.
    $headers = Get-ChildItem vendor/net -Recurse -Filter *.h
    $stamp = (@($headers) + (Get-Item $PSCommandPath) | Sort-Object LastWriteTimeUtc -Descending)[0].LastWriteTimeUtc
    $objects = foreach ($file in Get-ChildItem "$tls/library/*.c","$zlib/*.c") {
        $o = "$obj/$($file.BaseName).o"
        if (!(Test-Path $o) -or (Get-Item $o).LastWriteTimeUtc -lt $stamp -or
            (Get-Item $o).LastWriteTimeUtc -lt $file.LastWriteTimeUtc) {
            & gcc @flags -DNDEBUG -c $file.FullName -o $o
            if ($LASTEXITCODE) { throw "Failed to compile $file" }
        }
        $o
    }

    # Keep DER in read-only image pages. A compact index of subject DNs lets
    # Mbed TLS load only candidate trust anchors during each verification.
    $bundle = 'vendor/net/cacert.pem'
    if ((Get-FileHash $bundle).Hash -ne 'e356a5219f234da64b8589947e3a6f1ed9fc0906358c8d354d804bf3c0ff2f12') {
        throw 'CA bundle checksum mismatch; review vendor/net/README.md'
    }
    $pem = Get-Content $bundle -Raw
    $certs = [regex]::Matches($pem, '(?s)-----BEGIN CERTIFICATE-----(.*?)-----END CERTIFICATE-----')
    if (!$certs.Count) { throw 'Empty CA bundle' }
    $roots = foreach ($entry in $certs) {
        $der = [Convert]::FromBase64String($entry.Groups[1].Value)
        $cert = [System.Security.Cryptography.X509Certificates.X509Certificate2]::new($der)
        $name = $cert.SubjectName.RawData
        $cert.Dispose()
        '{ (const unsigned char *)"\x' + [BitConverter]::ToString($name).Replace('-','\x') + '", ' + $name.Length +
            ', (const unsigned char *)"\x' + [BitConverter]::ToString($der).Replace('-','\x') + '", ' + $der.Length + ' },'
    }
    Set-Content "$obj/roots.inc" $roots -Encoding ascii
    & gcc @flags @strict -c micro_net.c -o "$obj/micro_net.o"
    if ($LASTEXITCODE) { throw 'Failed to compile micro_net.c' }
    if (Test-Path "$obj/net.a") { Remove-Item "$obj/net.a" }
    & ar rcs "$obj/net.a" "$obj/micro_net.o" @objects
    if ($LASTEXITCODE) { throw 'Failed to create net.a' }
    Move-Item -Force "$obj/net.a" dist/net.a
    & gcc @flags @strict -shared -static-libgcc -s -DBRISA_NET_DLL micro_net.c dist/net.a '-Wl,--gc-sections,--no-insert-timestamp' -o dist/brisa-net.dll -lws2_32 -lbcrypt -lnormaliz
    if ($LASTEXITCODE) { throw 'Failed to build brisa-net.dll' }
    if ($Tests) {
        $tempDir = Join-Path ([System.IO.Path]::GetTempPath()) 'brisa-micro'
        New-Item -ItemType Directory -Force $tempDir | Out-Null
        $exe = Join-Path $tempDir 'micro.exe'
        & gcc @flags @strict -municode tests/micro.c dist/net.a '-Wl,--gc-sections,--no-insert-timestamp' -s -o $exe -lws2_32 -lbcrypt -lnormaliz
        if ($LASTEXITCODE) { throw 'Failed to build the network test' }
        & python tests/micro.py $exe
        if ($LASTEXITCODE) { throw 'Network tests failed' }
        & gcc @flags @strict -municode -DBRISA_NET_MODULE tests/micro.c net_module.c -o dist/micro-module.exe
        if ($LASTEXITCODE) { throw 'Failed to build the network module test' }
        & python -B tests/micro.py dist/micro-module.exe
        if ($LASTEXITCODE) { throw 'Network module tests failed' }
    }
} finally { Pop-Location }
