QuickJS-ng [v0.19.0](https://github.com/quickjs-ng/quickjs/releases/tag/v0.19.0),
commit `1be9d97be830a174ac53ff64fa3d819d264c62df`.

`quickjs-amalgam.c` and `quickjs.h` come from the upstream
[amalgamation](https://github.com/quickjs-ng/quickjs/releases/download/v0.19.0/quickjs-amalgam.zip)
(zip SHA-256 `755a7a2f1c432402e31d7b7e903be09ce30d73a3be6ed4c9f219e1c0621946c7`).
[LICENSE](https://github.com/quickjs-ng/quickjs/blob/1be9d97be830a174ac53ff64fa3d819d264c62df/LICENSE)
is from the same release. Include it with distributions.

Brisa applies one local change to `lre_compile()` in `quickjs-amalgam.c`.
When a non-sticky RegExp begins with a mandatory `REOP_line_start`, the
compiler removes the loop that retries later start positions. The assertion
remains in place. Check alternatives, multiline anchors, captures and
`lastIndex` with `tests/scripts.c` when updating this file. The public
header is unchanged.

Build with `../../build-js.ps1`. Leave `QJS_BUILD_LIBC` undefined: Brisa uses
only the engine. No QuickJS shell, module loader, `std` or `os` bindings.
