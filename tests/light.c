/* One fresh process per sample so the peak working set includes cold code. */
#include "../photo.h"
#include <psapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static PROCESS_MEMORY_COUNTERS_EX memory(void)
{
    PROCESS_MEMORY_COUNTERS_EX m = {0};
    if (!GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)&m, sizeof m))
        ExitProcess(2);
    return m;
}

int main(int argc, char **argv)
{
    if (argc != 5) {
        fprintf(stderr, "usage: light.exe image max_w max_h output.bgrx|reject\n");
        return 2;
    }
    int w = atoi(argv[2]), h = atoi(argv[3]);
    BOOL reject = !strcmp(argv[4], "reject");
    HANDLE file = CreateFileA(argv[1], GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (file == INVALID_HANDLE_VALUE) return 2;
    LARGE_INTEGER len;
    if (!GetFileSizeEx(file, &len) || len.QuadPart <= 0 || len.QuadPart > 4 * 1024 * 1024) return 2;
    BYTE *data = VirtualAlloc(NULL, len.LowPart, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    DWORD got;
    if (!data || !ReadFile(file, data, len.LowPart, &got, NULL) || got != len.LowPart) return 2;
    CloseHandle(file);

    Photo p = {-1, -1, data};
    PROCESS_MEMORY_COUNTERS_EX base = memory();
    BOOL ok = photo_decode(data, got, w, h, &p);
    PROCESS_MEMORY_COUNTERS_EX end = memory();
    if (ok == reject || (ok ? (!p.pixels || p.w <= 0 || p.h <= 0 || p.w > w || p.h > h)
                            : (p.pixels || p.w || p.h))) return 1;
    if (ok) {
        DWORD bytes = 4 * p.w * p.h, written;
        file = CreateFileA(argv[4], GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (file == INVALID_HANDLE_VALUE || !WriteFile(file, p.pixels, bytes, &written, NULL) ||
            written != bytes) return 2;
        CloseHandle(file);
    }
    int dw = p.w, dh = p.h;
    photo_free(&p);
    photo_free(&p);
    if (p.w || p.h || p.pixels) return 1;
    /* Repeat both successful and failed loads to check cleanup. */
    for (int i = 0; i < 4; ++i) {
        if (photo_decode(data, got, w, h, &p) != ok || p.w != dw || p.h != dh) return 1;
        photo_free(&p);
    }
    photo_close();
    PROCESS_MEMORY_COUNTERS_EX final = memory();
    VirtualFree(data, 0, MEM_RELEASE);
    printf("%d %d base=%zu peak=%zu delta=%zu commit_delta=%zu live_delta=%lld freed_delta=%lld KiB\n",
           dw, dh, base.WorkingSetSize / 1024, end.PeakWorkingSetSize / 1024,
           (end.PeakWorkingSetSize - base.WorkingSetSize) / 1024,
           (end.PeakPagefileUsage - base.PrivateUsage) / 1024,
           ((long long)end.PrivateUsage - (long long)base.PrivateUsage) / 1024,
           ((long long)final.PrivateUsage - (long long)base.PrivateUsage) / 1024);
    return final.PrivateUsage > base.PrivateUsage + 64 * 1024;
}
