# Brisa 2.1 experimental · Windows x64 measurements

**Historical measurements:** The profiles below predate the current JavaScript, gallery and WebP changes. They describe the earlier build only. For current results, use the reports that match the executable and DLL hashes.

Open `grafica.html` from the extracted measurements ZIP in a modern browser. It works offline. Choose a recording and drag across the chart to zoom. External profiles also provide CPU and process count. `suite.json` lists commands, exit codes and SHA-256 hashes for the two executables and four DLLs. `resumen.json` summarizes the recordings. Each test directory retains its original results. Earlier builds and engine experiments under `anteriores/` are excluded from the chart.

## Live Wikipedia

Brisa fetched [Tierra](https://es.wikipedia.org/wiki/Tierra) over HTTPS, rendered the article and decoded two images in each 40-second run. The page was still open at the last capture. The profile run wrote a 202-byte session. Neither run created a child process. The external sampler collected 1,589 observations with the profile and 1,600 in private mode. The table uses internal samples in the reading phase from 20 to 40 seconds, plus the highest working set observed across the entire run, including startup and shutdown. All memory values are bytes.

| Recording | Median working set | Median private resident | Median private commit | Samples under 8 MB | Peak working set |
| --- | ---: | ---: | ---: | ---: | ---: |
| `wiki-profile` · fresh profile | 7,962,624 | 1,613,824 | 2,105,344 | 395 / 395 | 9,031,680 |
| `wiki-private` · private session | 7,993,344 | 1,640,448 | 2,123,776 | 198 / 396 | 9,138,176 |

The 8 MB target applies to steady reading. The private run reached 8,007,680 bytes during this interval. Both runs exceeded 8 MB at startup. The article title appeared after 2.34 and 1.88 seconds respectively. Mean normalized CPU from second 5 onward was 0.0335% and 0.0186%. The network module and worker normally unload after 15 idle seconds. Images load near the viewport. A new page or a scroll can bring the network module back.

## Tabs, navigation and scrolling

The `tabs-128` loopback test held the same document in view. Going from one tab to 128 raised the median working set from 7,340,032 to 7,704,576 bytes (+364,544) and private commitment by 360,448 bytes. Only the selected document was resident. In `restart-128`, a 15,200-byte session preserved every address and scroll position across a restart. Only tab 128 was fetched at startup. The measured peaks were 7,909,376 bytes while filling the tabs and 7,188,480 on restart.

In `flow-100`, 100 loopback navigation cycles increased the median Home working set by 16,384 bytes and private commitment by zero. Reload after an error restored the scroll position to 656 px. No processes survived either test.

`scroll-stress/` contains ten fresh runs per paint mode. Each produced the same sequence of 65 position and pixel hashes, including the initial view, 63 wheel steps and Home. The test checks every overlapping RGB row. On this desktop the `PW_RENDERFULLCONTENT` capture flag sometimes returned parts of different frames during a banded update. The pixel test uses `PrintWindow` with `PW_CLIENTONLY` for a synchronous repaint. Prior captures and the comparison on the previous binary are in `anteriores/paint/`. This change affects the test harness. It does not establish how a physical monitor presents intermediate frames.

## Compression and JavaScript

`arena/summary.json` isolates the cache change in ten fresh processes per variant, alternating order. Both variants used the same 1,269,796-byte Tierra capture. They produced identical checksums over 7,371 text and layout runs. Here only the layout test uses saved input. Its memory excludes the browser window, live networking and decoded photos.

| Median | XPRESS | XPRESS Huffman with byte deltas |
| --- | ---: | ---: |
| Committed document arenas, bytes | 311,296 | 253,952 |
| Process working set after layout, bytes | 5,953,536 | 5,890,048 |
| Process peak through layout, bytes | 8,476,672 | 8,474,624 |
| First layout | 32.90 ms | 37.94 ms |
| Complete read of all runs and text | 1.42 ms | 2.74 ms |
| Reflow at alternating widths | 27.85 ms | 30.91 ms |

The x64 build keeps Huffman for large documents. It saved 56 KiB of document storage and 62 KiB of resident memory here, at a cost of about 5 ms on first layout and 3 ms per reflow. Its temporary compression workspace grows from 61,223 to 166,495 bytes on this machine. A full scan costs more CPU. Ordinary painting uses the visible run index and one decoded block per arena. These figures do not establish a reduction in startup peaks on other inputs.

`javascript/summary.json` compares three runs per case per build on identical loopback HTML with 900 paragraphs. Median working set on the interactive page went from 9,019,392 bytes in 2.0.3 to 8,548,352 in 2.1. After three clicks it went from 9,347,072 to 8,638,464. On the page with no eligible script the median peak fell from 8,929,280 to 6,905,856 bytes. The tests check the page title and whether the JavaScript DLL is loaded.

## Engine comparisons

These are separate Windows experiments with different scopes. See `anteriores/engines/` and `anteriores/webview-cost/` for the individual records.

- An earlier Brisa prototype using WebView2 on minimal local HTML reached a median summed working set of 323,526,656 bytes over seven processes, including shared pages. Private residency was 81,188,864 bytes. Native rendering on the same test used 6,639,616 bytes in one process. WebView2 is absent from this release.
- [NetSurf Windows CI 7611](https://ci.netsurf-browser.org/builds/windows/) measured 16.98 MiB median working set on local HTML and 58.13 MiB on live Tierra. The local module did not run.
- [Lexbor 3.0.0](https://github.com/lexbor/lexbor/releases/tag/v3.0.0) added 11,660 KiB during parsing of the Tierra capture. Brisa's compact document parser added 652 KiB. Lexbor builds a more complete DOM. Both figures exclude layout and the browser window.
- [Soie 0.2.1](https://github.com/SliTazOS/soie/tree/0cca51b69b8bd775c99db4aedc45265e607cc400) reached a median cumulative peak of 42.70 MiB through layout and 47.40 MiB through software paint on the same capture, without downloaded resources or a window.

## Method and limits

- Windows 10 x64 build 19044, 12 logical CPUs, MinGW-w64 UCRT GCC 16.2.0, PowerShell 7. Browser GUI tests run on private desktops. Tests use private sessions or disposable profiles. The suite uses five concurrent lanes, so scheduling, page content and service limits can affect comparisons.
- MB = 1,000,000 bytes. The toolbar uses MiB = 1,048,576 bytes. Working set includes resident shared pages. Private residency counts resident private pages. Private commit can be backed by RAM or the paging file. These values overlap; do not add them.
- Internal CSV recording targets 50 ms. The visible meter updates at 200 ms. External profiles independently sample the Windows job, including descendants. CPU is the time-weighted process-tree share of all 12 CPUs. Incomplete snapshots are marked in the PID columns. The job's sum of working sets can count shared pages more than once.
- The operating system tracks lifetime peaks for Brisa. The combined working-set peak of several processes is sampled, so fast concurrent spikes can escape it. Individual process peaks can occur at different times. The `pico.txt` control allocates and frees 32 MiB between observations to test the lifetime counters. No forced working-set trimming is used.
- `sites/` and `sites-winhttp/` test a fresh window per URL. Each comparison checks the final address, HTTP status, title, document state and visible pixels, then attempts scrolling where applicable. The suite exit code for these groups indicates test integrity. Individual site outcomes and screenshots establish what was visible. A matching title and visible content cannot prove full fidelity or account functionality. A verification page counts separately even on HTTP 200.
- The static and scripted form tests use a local server, with a required checkbox, a label, an explicit submission, two cookies and a 303 redirect. A separate test checks that a cookie survives a network DLL unload. The tests never answer a live site's verification. Physical display flicker and hardware IME composition were not measured.
- The local search cache test substitutes a loopback transport in a temporary directory. Each result is exactly 48 KiB. The server receives offsets 0, 10, 25 and 25: the last request is F5. Previous and Back reuse the two stored pages, including when a result counter differs by one. A maximum of 96 KiB of HTML plus two URLs, padding and bookkeeping is retained. Addresses and search terms can be present in saved history.

## Reproduction

The test environment used Python 3.12.10 x64, pywin32 312, Pillow 13.0.0, imageio-ffmpeg 0.8.2, Node 26.13.0 and an external `yt-dlp` 2026.12.06. Extract the sources and start from their root. Use new output directories. FFmpeg is only used by tests. The full suite makes live requests; outcomes can change.

```powershell
pwsh -NoProfile -File ./build.ps1 -Tests -Compare
python -B tests/suite.py --out results/run --jobs 5
python -B tests/links.py --out results/run/links
python -B tests/flow.py --cycles 100 --out results/run/flow-100
python -B tests/tabs.py --tabs 128 --out results/run/tabs-128
python -B tests/restart_tabs.py --out results/run/restart-128
python -B tests/sites.py --communities --out results/run/communities
python -B tests/board.py --address '4chan /g/' --out results/run/thread
python -B tests/search_cache.py --out results/run/search-cache
python -B tests/profile.py --url https://es.wikipedia.org/wiki/Tierra --seconds 40 --interval-ms 25 --require-images --fresh-profile --out results/run/wiki-profile
python -B tests/profile.py --url https://es.wikipedia.org/wiki/Tierra --seconds 40 --interval-ms 25 --require-images --out results/run/wiki-private
python -B tests/report.py results/run --demo extendida
node tests/viewer.js results/run
python -B tests/rebuild.py --out results/run/verify
```

For the controlled comparisons, `tests/js_memory.py --reference` accepts the historical 2.0.3 executable with its DLLs. `tests/arena.py` accepts a saved UTF-8 Tierra HTML file and the 2.0.3 source archive as positional arguments. Supply `--out` for both. The HTML digest is recorded in the measurements; the browser includes no article snapshot.
