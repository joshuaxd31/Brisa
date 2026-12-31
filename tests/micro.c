#include "../net.h"
#include <psapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

static volatile LONG generation = 1;

#ifdef BRISA_NET_MODULE
static BOOL module_loaded(BOOL expected)
{
    return (GetModuleHandleW(L"brisa-net.dll") != NULL) == expected &&
           (net_idle_timeout() != INFINITE) == expected;
}
#endif

static DWORD WINAPI cancel(void *unused)
{
    (void)unused;
    Sleep(150);
    InterlockedIncrement(&generation);
    return 0;
}

static void memory(void)
{
    PROCESS_MEMORY_COUNTERS stats;
    if (GetProcessMemoryInfo(GetCurrentProcess(), &stats, sizeof stats))
        wprintf(L"working=%zu peak=%zu KiB\n", stats.WorkingSetSize / 1024, stats.PeakWorkingSetSize / 1024);
}

int wmain(int argc, WCHAR **argv)
{
    size_t limit = 4 * 1024 * 1024;
    int exit_code = 0;
    BOOL pattern = FALSE, document=FALSE, submit=FALSE;
    const WCHAR *save = NULL;
    HANDLE thread = NULL;
#ifdef BRISA_NET_MODULE
    if (!module_loaded(FALSE)) return 2;
#endif
    memory();
    for (int i = 1; i < argc; ++i) {
        if (!wcscmp(argv[i], L"--close")) {
            net_close();
#ifdef BRISA_NET_MODULE
            if (!module_loaded(FALSE)) return 2;
#endif
            continue;
        }
        if (!wcscmp(argv[i], L"--cancel")) { thread = CreateThread(NULL, 0, cancel, NULL, 0, NULL); continue; }
        if (!wcscmp(argv[i], L"--pattern")) { pattern = TRUE; continue; }
        if (!wcscmp(argv[i], L"--document")) { document=TRUE; continue; }
        if (!wcscmp(argv[i], L"--submit")) { document=submit=TRUE; continue; }
        if (!wcsncmp(argv[i], L"--save=", 7)) { save = argv[i] + 7; continue; }
        if (!wcsncmp(argv[i], L"--limit=", 8)) { limit = wcstoull(argv[i] + 8, NULL, 10); continue; }
        Response out;
        PageRequest page={.origin=argv[i],.form=submit?"sample=one":NULL};
        BOOL ok = document?net_document(argv[i],&page,limit,&generation,1,&out):
                           net_get(argv[i], limit, &generation, 1, &out);
        if (document) wprintf(L"verification=%d\n",page.verification);
        wprintf(L"%ls %d %zu %ls %ls %ls\n", ok ? L"OK" : L"FAIL", out.status, out.size, out.mime, out.url, out.error);
        if (!ok) {
            if (out.data || out.size || !out.error[0]) return 2;
            exit_code = 1;
        } else {
#ifdef BRISA_NET_MODULE
            if (!module_loaded(TRUE)) return 2;
#endif
            if (!out.data || out.size > limit || out.error[0]) return 2;
            for (size_t j = 0; j < 8; ++j) if (out.data[out.size + j]) return 2;
            if (pattern) for (size_t j = 0; j < out.size; ++j) if (out.data[j] != j % 251) return 2;
            if (!wcsncmp(out.mime, L"image/jpeg", 10) && memcmp(out.data, "\xff\xd8", 2)) return 2;
            if (save) {
                FILE *f = _wfopen(save, L"wb");
                if (!f || fwrite(out.data, 1, out.size, f) != out.size || fclose(f)) return 2;
                MEMORY_BASIC_INFORMATION info;
                if (!VirtualQuery(out.data, &info, sizeof info)) return 2;
                wprintf(L"committed=%zu bytes\n", info.RegionSize);
                save = NULL;
            }
        }
        memory();
        net_free(&out);
        if (out.data || out.size) return 2;
    }
    if (thread) { WaitForSingleObject(thread, INFINITE); CloseHandle(thread); }
    memory();
    net_close();
    memory();
    return exit_code;
}
