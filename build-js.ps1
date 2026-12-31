param([switch]$Tests)
$ErrorActionPreference = 'Stop'
Push-Location $PSScriptRoot
try {
    New-Item -ItemType Directory -Force dist | Out-Null
    $flags = @('-Os','-D_WIN32_WINNT=0x0A00','-ffunction-sections','-fdata-sections','-finput-charset=UTF-8')
    $strict = @('-std=c11','-Wall','-Wextra','-Werror','-DUNICODE','-D_UNICODE')
    $vm = 'vendor/quickjs/quickjs-amalgam.c'
    if (!(Test-Path dist/quickjs.o) -or (Get-Item $vm).LastWriteTimeUtc -gt (Get-Item dist/quickjs.o).LastWriteTimeUtc -or
        (Get-Item $PSCommandPath).LastWriteTimeUtc -gt (Get-Item dist/quickjs.o).LastWriteTimeUtc) {
        # Keep the UI and bridge small. Optimize the interpreter's hot path
        # for throughput so large apps can finish inside the event deadline.
        & gcc @flags -O2 -std=gnu11 -DNDEBUG -c $vm -o dist/quickjs.o
        if ($LASTEXITCODE) { throw 'Failed to compile QuickJS-ng' }
    }
    & gcc @flags @strict build-dom.c dist/quickjs.o -o dist/build-dom.exe
    if ($LASTEXITCODE) { throw 'Failed to build the DOM compiler' }
    & ./dist/build-dom.exe
    if ($LASTEXITCODE) { throw 'Failed to precompile the DOM bridge' }
    & gcc @flags @strict -DBRISA_PRECOMPILED -c script.c -o dist/script.o
    if ($LASTEXITCODE) { throw 'Failed to compile the DOM bridge' }
    & ar rcs dist/script.a dist/script.o dist/quickjs.o
    if ($LASTEXITCODE) { throw 'Failed to create script.a' }
    & gcc -shared -static-libgcc -s script.def dist/script.o dist/quickjs.o -lbcrypt '-Wl,--gc-sections,--no-insert-timestamp' -o dist/brisa-js.dll
    if ($LASTEXITCODE) { throw 'Failed to create brisa-js.dll' }
    if ($Tests) {
        & gcc @flags @strict tests/dom_lean.c dist/quickjs.o -o dist/dom-lean.exe
        if ($LASTEXITCODE) { throw 'Failed to build the DOM heap test' }
        & ./dist/dom-lean.exe
        if ($LASTEXITCODE) { throw 'DOM heap regression' }
        & gcc @flags @strict -DBRISA_PRECOMPILED tests/response_turns.c dist/quickjs.o -lbcrypt -o dist/response-turns.exe
        if ($LASTEXITCODE) { throw 'Failed to build the scheduling tests' }
        & ./dist/response-turns.exe
        if ($LASTEXITCODE) { throw 'Response scheduling regression' }
        & gcc @flags @strict -DTRACK_VM tests/scripts.c dist/script.a -lbcrypt '-Wl,--wrap=JS_FreeRuntime,--gc-sections,--no-insert-timestamp' -s -o dist/scripts.exe
        if ($LASTEXITCODE) { throw 'Failed to build the JavaScript tests' }
        & ./dist/scripts.exe
        if ($LASTEXITCODE) { throw 'JavaScript tests failed' }
        & gcc @flags @strict -DTEST_JS_MODULE tests/scripts.c script_module.c -o dist/scripts-module.exe
        if ($LASTEXITCODE) { throw 'Failed to build the brisa-js.dll test' }
        & ./dist/scripts-module.exe
        if ($LASTEXITCODE) { throw 'brisa-js.dll tests failed' }
        & gcc @flags @strict tests/script.c script_module.c -o dist/checkbox.exe
        if ($LASTEXITCODE) { throw 'Failed to build checkbox tests' }
        & ./dist/checkbox.exe
        if ($LASTEXITCODE) { throw 'Checkbox event tests failed' }
    }
} finally { Pop-Location }
