/* Run once per file: process peak counters cannot be reset between images.
   gcc -std=c11 -Os tests/photos.c photo.c -o photos.exe -lole32 -lwindowscodecs */
#include "../photo.h"
#include <psapi.h>
#include <stdio.h>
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
    if (argc < 2 || argc > 3 || (argc == 3 && strcmp(argv[2], "reject"))) {
        fprintf(stderr, "usage: photos.exe image [reject]\n");
        return 2;
    }
    HANDLE file = CreateFileA(argv[1], GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (file == INVALID_HANDLE_VALUE) return 2;
    LARGE_INTEGER len;
    if (!GetFileSizeEx(file, &len) || len.QuadPart <= 0 || len.QuadPart > 64 * 1024 * 1024) return 2;
    BYTE *input = VirtualAlloc(NULL, len.LowPart, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    DWORD got;
    if (!input || !ReadFile(file, input, len.LowPart, &got, NULL) || got != len.LowPart) return 2;
    CloseHandle(file);
    if (FAILED(CoInitializeEx(NULL, COINIT_MULTITHREADED))) return 2;

    Photo p;
    PROCESS_MEMORY_COUNTERS_EX base = memory();
    BOOL ok = photo_decode(input, got, 320, 320, &p);
    PROCESS_MEMORY_COUNTERS_EX end = memory();
    double bytes = 4.0 * p.w * p.h;
    double commit = (double)end.PeakPagefileUsage - base.PrivateUsage;
    double ws = (double)end.PeakWorkingSetSize - base.WorkingSetSize;
    double live = (double)end.PrivateUsage - base.PrivateUsage;
    const double mib = 1048576.0;
    printf("%-20s %3dx%-3d MiB: private=%5.2f peakWS=%6.2f peakCommit=%6.2f overhead=%6.2f\n",
           argv[1], p.w, p.h, live / mib, ws / mib, commit / mib, (commit - bytes) / mib);
    BOOL valid = ok ? p.pixels && p.w > 0 && p.h > 0 && p.w <= 320 && p.h <= 320
                    : !p.pixels && !p.w && !p.h;
    photo_free(&p);
    photo_close();
    CoUninitialize();
    VirtualFree(input, 0, MEM_RELEASE);
    return !valid || ok != (argc == 2) || p.pixels || p.w || p.h;
}
