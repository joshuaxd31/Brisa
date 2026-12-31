# Brisa 2.1 · Experimental · Third-party notices

When redistributing Brisa binaries or source code, include this file in full, including the Unicode and MinGW-w64 notices. Keep the license files and patent grant linked below at their original paths under `vendor/`. In source distributions, also retain the original notices in each file.

| Component and source | Use in Brisa 2.1 | License |
| --- | --- | --- |
| [QuickJS-ng 0.19.0](https://github.com/quickjs-ng/quickjs/releases/tag/v0.19.0) | JavaScript engine in `brisa-js.dll` | [MIT](vendor/quickjs/LICENSE) |
| [stb_image 2.34](https://github.com/nothings/stb/blob/21866938dc8288aec83f31bb02e655a0d3847cd7/stb_image.h) · Sean Barrett and contributors | Decodes JPEG, PNG, BMP, and the first frame of GIF images in both executables | [MIT](vendor/image/LICENSE) (alternative A; also available in the public domain) |
| [libwebp 1.6.0](https://chromium.googlesource.com/webm/libwebp/+/refs/tags/v1.6.0) · Google Inc. and contributors | Static WebP decoder compiled into the on-demand `brisa-image.dll` | [BSD-3-Clause](vendor/image/libwebp-1.6.0/LICENSE) · [Additional IP Rights Grant (Patents)](vendor/image/libwebp-1.6.0/PATENTS) |
| [Mbed TLS 3.6.8 LTS](https://github.com/Mbed-TLS/mbedtls/releases/tag/mbedtls-3.6.8) · The Mbed TLS Contributors | TLS client in `brisa-net.dll` | [Apache-2.0](vendor/net/mbedtls-3.6.8/LICENSE) (Brisa’s choice; also available under GPL-2.0-or-later) |
| [zlib 1.4](https://github.com/madler/zlib/releases/tag/v1.4) · Jean-loup Gailly and Mark Adler | HTTP decompression in `brisa-net.dll` and row-by-row PNG decoding in both executables | [Zlib](vendor/net/zlib-1.4/LICENSE) |
| [Mozilla root certificates distributed by curl](https://curl.se/docs/caextract.html) · 2026-12-03 | TLS certificate verification in `brisa-net.dll` | [MPL-2.0](vendor/net/MPL-2.0.txt) |

**Networking and certificates.** `brisa.exe` loads `brisa-net.dll` on the first web request. At build time, `build-net.ps1` converts all 113 root certificates to DER and indexes them by subject name. The [original PEM bundle dated 2026-12-03](https://curl.se/ca/cacert-2026-12-03.pem) is available as a free download under [MPL-2.0](vendor/net/MPL-2.0.txt). The source archive includes it at `vendor/net/cacert.pem`. The comparison build, `brisa-winhttp.exe`, uses WinHTTP and the Windows certificate store for browsing.

**QuickJS-ng.** Both executables load `brisa-js.dll` on demand. `build-js.ps1` builds the engine and Brisa’s DOM bridge into that library. In addition to the [MIT](vendor/quickjs/LICENSE) notice by Fabrice Bellard, Charlie Gordon, Ben Noordhuis, and Saúl Ibarra Corretgé, `quickjs-amalgam.c` includes these credits: Copyright (c) 2016-2017 Fabrice Bellard; Copyright (c) 2017-2025 Charlie Gordon; Copyright (c) 2023 Marcin Kolny. The [Unicode 17.0.0](https://github.com/quickjs-ng/quickjs/blob/v0.19.0/unicode_download.sh) tables have their own license.

<details>
<summary>QuickJS-ng tables · Unicode License v3</summary>

```text
UNICODE LICENSE V3

COPYRIGHT AND PERMISSION NOTICE

Copyright © 1991-2026 Unicode, Inc.

NOTICE TO USER: Carefully read the following legal agreement. BY
DOWNLOADING, INSTALLING, COPYING OR OTHERWISE USING DATA FILES, AND/OR
SOFTWARE, YOU UNEQUIVOCALLY ACCEPT, AND AGREE TO BE BOUND BY, ALL OF THE
TERMS AND CONDITIONS OF THIS AGREEMENT. IF YOU DO NOT AGREE, DO NOT
DOWNLOAD, INSTALL, COPY, DISTRIBUTE OR USE THE DATA FILES OR SOFTWARE.

Permission is hereby granted, free of charge, to any person obtaining a
copy of data files and any associated documentation (the "Data Files") or
software and any associated documentation (the "Software") to deal in the
Data Files or Software without restriction, including without limitation
the rights to use, copy, modify, merge, publish, distribute, and/or sell
copies of the Data Files or Software, and to permit persons to whom the
Data Files or Software are furnished to do so, provided that either (a)
this copyright and permission notice appear with all copies of the Data
Files or Software, or (b) this copyright and permission notice appear in
associated Documentation.

THE DATA FILES AND SOFTWARE ARE PROVIDED "AS IS", WITHOUT WARRANTY OF ANY
KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT OF
THIRD PARTY RIGHTS.

IN NO EVENT SHALL THE COPYRIGHT HOLDER OR HOLDERS INCLUDED IN THIS NOTICE
BE LIABLE FOR ANY CLAIM, OR ANY SPECIAL INDIRECT OR CONSEQUENTIAL DAMAGES,
OR ANY DAMAGES WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS,
WHETHER IN AN ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION,
ARISING OUT OF OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THE DATA
FILES OR SOFTWARE.

Except as contained in this notice, the name of a copyright holder shall
not be used in advertising or otherwise to promote the sale, use or other
dealings in these Data Files or Software without prior written
authorization of the copyright holder.
```

</details>

**Windows libraries.** Windows provides `dnsapi.dll` and `iphlpapi.dll`, which the primary transport loads during name resolution and connection attempts. Windows also provides Windows Imaging Component for `brisa-image.dll`, WinHTTP for `brisa-stream.dll` and the comparison build, and Media Foundation for playback.

**Video.** `brisa-stream.dll` runs [yt-dlp](https://github.com/yt-dlp/yt-dlp) as a separate program to retrieve YouTube track URLs. Brisa does not distribute yt-dlp or the sample video linked from Home: [Big Buck Bunny](https://peach.blender.org/about/), © 2008 Blender Foundation / www.bigbuckbunny.org ([CC BY 3.0](https://creativecommons.org/licenses/by/3.0/)).

**Windows binaries.** The reference build uses WinLibs x64 UCRT r3 with GCC 16.2.0 ([GCC Runtime Library Exception, version 3.1](https://github.com/gcc-mirror/gcc/blob/releases/gcc-16.2.0/COPYING.RUNTIME)) and [MinGW-w64 14.0.0](https://github.com/mingw-w64/mingw-w64/blob/v14.0.0/COPYING.MinGW-w64-runtime/COPYING.MinGW-w64-runtime.txt).

<details>
<summary>MinGW-w64 · Runtime library notices</summary>

General notice ([ZPL-2.1](https://github.com/mingw-w64/mingw-w64/blob/v14.0.0/COPYING)) and credits for math, string, memory, and time conversion functions:

```text
Copyright (c) 2009, 2010, 2011, 2012, 2013 by the mingw-w64 project

This license has been certified as open source. It has also been designated
as GPL compatible by the Free Software Foundation (FSF).

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are met:

   1. Redistributions in source code must retain the accompanying copyright
      notice, this list of conditions, and the following disclaimer.
   2. Redistributions in binary form must reproduce the accompanying
      copyright notice, this list of conditions, and the following disclaimer
      in the documentation and/or other materials provided with the
      distribution.
   3. Names of the copyright holders must not be used to endorse or promote
      products derived from this software without prior written permission
      from the copyright holders.
   4. The right to distribute this software or to use it for any purpose does
      not give you the right to use Servicemarks (sm) or Trademarks (tm) of
      the copyright holders.  Use of them is covered by separate agreement
      with the copyright holders.
   5. If any files are modified, you must cause the modified files to carry
      prominent notices stating that you changed the files and the date of
      any change.

Disclaimer

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS ``AS IS'' AND ANY EXPRESSED
OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES
OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO
EVENT SHALL THE COPYRIGHT HOLDERS BE LIABLE FOR ANY DIRECT, INDIRECT,
INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA,
OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF
LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING
NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE,
EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

Parts of the math library

Copyright (C) 1993 by Sun Microsystems, Inc. All rights reserved.

Developed at SunSoft, a Sun Microsystems, Inc. business.
Permission to use, copy, modify, and distribute this
software is freely granted, provided that this notice
is preserved.

Copyright (C) 1993 by Sun Microsystems, Inc. All rights reserved.

Developed at SunPro, a Sun Microsystems, Inc. business.
Permission to use, copy, modify, and distribute this
software is freely granted, provided that this notice
is preserved.

Cephes math lib
Copyright (C) 1984-1998 Stephen L. Moshier

Some string, memory and time conversion functions

Copyright © 2005-2020 Rich Felker, et al.

Permission is hereby granted, free of charge, to any person obtaining
a copy of this software and associated documentation files (the
"Software"), to deal in the Software without restriction, including
without limitation the rights to use, copy, modify, merge, publish,
distribute, sublicense, and/or sell copies of the Software, and to
permit persons to whom the Software is furnished to do so, subject to
the following conditions:

The above copyright notice and this permission notice shall be
included in all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY
CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,
TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE
SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
```

</details>
