# Brisa default transport

From the source root in PowerShell 7 with MinGW-w64 UCRT x64 GCC and `ar` on PATH:

```powershell
./build-net.ps1          # serial, offline; builds dist/net.a and dist/brisa-net.dll
./build-net.ps1 -Tests   # also runs the Python 3 loopback tests against both builds
# Optional live requests after -Tests:
& (Join-Path ([System.IO.Path]::GetTempPath()) 'brisa-micro/micro.exe') https://wikipedia.org/
& ./dist/micro-module.exe https://wikipedia.org/ --close https://wikipedia.org/
```

`./build.ps1` builds the application and its four DLLs. It also needs `windres` and GCC 15 or later for `#embed` in the JavaScript bridge. The build uses local sources and trust data. Remove `dist/net-obj` when switching toolchains.

* `brisa.exe` uses `-DBRISA_NET_MODULE net_module.c dist/net.a`. The executable contains the URL helpers from `net.c` and pulls in zlib for PNG rows. Ship `brisa-net.dll` beside it for HTTP, TLS, the embedded roots and HTTP decompression. The first `net_get` loads the DLL and calls `brisa_net_v1`. The DNS completion callback stays in the executable so its return path remains mapped during shutdown.
* For the static transport, omit `net_module.c` and `BRISA_NET_MODULE` and link `dist/net.a -lws2_32 -lbcrypt -lnormaliz`. Both builds use `micro_net.c` and load the DNS and IP Helper APIs at run time. Neither needs WinHTTP for page requests.
* `./build.ps1 -Compare` adds `brisa-winhttp.exe`, which uses `net.c` and WinHTTP for browsing. `brisa-stream.dll` also uses WinHTTP for media ranges. Both executables load `brisa-image.dll` for [WIC fallback](../image/README.md) on demand.

`build-js.ps1` builds `dist/brisa-js.dll` and a static archive, `dist/script.a`, for tests. Both executables use `script_module.c` to load [QuickJS-ng](../quickjs/README.md) on the UI thread when a page needs scripting. The last `script_free()` releases the DLL, independently of the network worker. If the module cannot load, Brisa renders the original HTML.

## Worker and connection lifetime

Home starts without a network worker in the default build. Between jobs, once 15 seconds have elapsed since the last request returned from the DLL, the worker calls `net_close()` and `photo_close()`. This releases the connection, transport DLL and any WIC module. The worker exits unless another job arrived during cleanup. A later request can start a new worker.

Use one worker. Call `net_free` for each response before `net_close`. Brisa/2.1 uses direct HTTP/1.1 without proxy discovery, pipelining or a disk cache. The worker owns one socket and its TLS context. The TLS BIO points to that same persistent connection, never to a request or response. An origin change closes the old connection before opening another. Ordinary GETs reuse the receive buffer for request formatting. The client follows up to eight redirects and blocks HTTPS-to-HTTP redirects.

The separate `net_document` export adds optional first-party cookie callbacks, a main-document verification flag and a maximum of 512 KiB of HTML for HTTP errors. The application owns its in-memory cookie jar across DLL unloads. `net_get` remains stateless. Forms require a same-origin HTTPS or loopback destination, with a 16 KiB URL-encoded body limit. Redirects that would repeat a form POST are rejected.

Reuse requires the same scheme, case-insensitive ASCII/IDNA hostname and effective port, and less than 15 seconds idle. The worker checks age on the next request; `net_close` releases the socket even if no further requests arrive. Only fully consumed, successful HTTP/1.1 responses framed by Content-Length or chunked encoding qualify. The client checks the input buffer, Mbed TLS pending data and the nonblocking socket. HTTP/1.0, `Connection: close`, unknown connection options, redirects, errors and unframed bodies retire the connection. If a reused connection fails before the first response byte, the client retries the GET once on a fresh connection. Cancellation and partial responses prevent replay.

## DNS, TLS and response limits

DNS/connect/send timeouts are 4/5/5 seconds, with separate 8-second deadlines for the TLS handshake and each receive buffer refill. Cancellable waits check the request generation at intervals of up to 75 ms. Mbed TLS requires certificate verification using the hostname, system clock and default certificate profile. It uses TLS 1.2/1.3 with ephemeral key exchange and AEAD. Entropy comes from BCrypt through Mbed TLS.

For ordinary DNS names, `dial` loads `dnsapi.dll` and `iphlpapi.dll` from System32. The Windows DNS client resolves A and AAAA concurrently via [DnsQueryEx](https://learn.microsoft.com/windows/win32/api/windns/nf-windns-dnsqueryex). Both queries must finish within one DNS budget. Only answer records for the requested owner or its CNAME chain qualify. Windows orders up to 500 destinations with [CreateSortedAddressPairs](https://learn.microsoft.com/windows/win32/api/netioapi/nf-netioapi-createsortedaddresspairs). Brisa releases its DLL references after trying the sorted addresses or before falling back to Winsock.

Literals, single-label names, `.local` names, trailing dots and final labels starting with a digit go directly to `GetAddrInfoExW`. Missing DLLs or exports, unusual or empty answers, more than 500 addresses and ordering failures also use Winsock within the remaining DNS budget. On cancellation or timeout, Brisa calls [DnsCancelQuery](https://learn.microsoft.com/windows/win32/api/windns/nf-windns-dnscancelquery) for outstanding DNS requests or `GetAddrInfoExCancel` for Winsock. It waits for completion before releasing request storage; cancellation cleanup can outlast the deadline.

The trusted CA callback matches exact DER subject names, so a differently encoded equivalent issuer can fail closed. There are no Windows enterprise roots, automatic root updates, AIA fetches, CRL or OCSP lookups. The [PEM conversion](https://curl.se/docs/caextract.html) omits browser-specific trust constraints.

HTTP accepts one gzip stream, zlib-wrapped deflate or identity, with chunked, fixed-length or close-delimited framing. Unframed HTTPS requires an authenticated TLS shutdown. Header blocks are limited to 64 KiB and individual lines to just under 16 KiB. The requested body limit applies after decompression. The loader allows 4 MiB for pages and 3 MiB for images. All failures release the body.

Both the static and DLL clients return only the first frame through the image-data terminator for an HTTP 200 `image/gif` with identity encoding. They drain and validate the HTTP framing of the entire response, charging even the discarded tail against the download limit. HTTP-compressed GIFs and the WinHTTP comparison use the full response. The decoder displays still frames only.

## Sources and redistribution

Vendored files are unmodified selections. The build uses the local `brisa_tls.h` configuration. Ship [NOTICES.md](../../NOTICES.md) and the five license files listed there with Brisa.

* [Mbed TLS 3.6.8 LTS](https://github.com/Mbed-TLS/mbedtls/releases/tag/mbedtls-3.6.8) by The Mbed TLS Contributors, `mbedtls-3.6.8.tar.bz2`, SHA-256 `bc54b818e87f49c0b3281dd85d24adaede0e63b4e822e3fbd49c005a38b9595b`. Public headers, library headers and selected client/crypto sources. [Apache-2.0 OR GPL-2.0-or-later](mbedtls-3.6.8/LICENSE); Brisa uses the Apache-2.0 option.
* [zlib 1.4](https://github.com/madler/zlib/releases/tag/v1.4) by Jean-loup Gailly and Mark Adler, `zlib-1.4.tar.gz`, SHA-256 `02dd159783677a749c04adbdd02b55b8a2bcc7e054f51b76b549199a916ad584`. Inflate, checksums, utilities and headers. [zlib license](zlib-1.4/LICENSE).
* [Mozilla CA data via curl](https://curl.se/docs/caextract.html), [2026-12-03 PEM](https://curl.se/ca/cacert-2026-12-03.pem), 113 roots. SHA-256 `e356a5219f234da64b8589947e3a6f1ed9fc0906358c8d354d804bf3c0ff2f12`. [MPL-2.0](MPL-2.0.txt). Provide the [original source bundle](cacert.pem) or its dated source link with the license. The script converts PEM to DER and indexes subjects at build time.

Check [curl's CA revisions](https://curl.se/docs/caextract.html) monthly, before shipping and immediately on CA distrust notices. Fetch the dated PEM and corresponding `.sha256` over HTTPS, verify `Get-FileHash`, review additions and removals, replace `cacert.pem` byte-for-byte and update the pinned hash in `build-net.ps1`. Update the date, count, links and checksums in the documentation. Rebuild and redistribute `brisa-net.dll` and relink any static clients. Installed copies retain their embedded trust set until replaced.

Monitor Mbed TLS and zlib releases and refresh the source selections and licenses as needed. A zlib update also requires relinking both application executables for PNG decoding. After updates, repeat loopback and live tests, including rejection of expired, mismatched and untrusted certificates.
