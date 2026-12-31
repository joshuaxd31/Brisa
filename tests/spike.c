#include "../meter.h"
#include <psapi.h>
#include <stdio.h>
#include <string.h>

enum { MIB = 1024 * 1024, BURST = 32 * MIB, INTERVAL_MS = 50 };

typedef struct {
    LONGLONG ms, ws, peak_ws, private_ws, commit, peak_commit;
    int phase, images;
} Row;

static int fail(const char *reason)
{
    fprintf(stderr, "FAIL: %s\n", reason);
    return 1;
}

static int verify(char *csv, const PROCESS_MEMORY_COUNTERS_EX *live, double elapsed)
{
    const char *header = "ms,ws_bytes,peak_ws_bytes,private_ws_bytes,commit_bytes,peak_commit_bytes,phase,images";
    char *line = strtok(csv, "\r\n");
    if (!line || strcmp(line, header)) return fail("missing or incorrect CSV header");

    Row base = {0}, last = {0};
    int rows = 0, after = 0, hit = 0;
    while ((line = strtok(NULL, "\r\n")) != NULL) {
        Row r;
        char extra;
        if (sscanf(line, "%lld,%lld,%lld,%lld,%lld,%lld,%d,%d%c", &r.ms, &r.ws,
                   &r.peak_ws, &r.private_ws, &r.commit, &r.peak_commit,
                   &r.phase, &r.images, &extra) != 8)
            return fail("malformed CSV row");
        if (r.ms < last.ms || r.peak_ws < last.peak_ws || r.peak_commit < last.peak_commit ||
            r.ws > r.peak_ws || r.commit > r.peak_commit)
            return fail("inconsistent CSV counters");
        if (!rows++) base = r;
        /* Commitment covers the whole region even during the page-touch loop. */
        if (r.commit - base.commit >= BURST - MIB) hit = 1;
        if (r.phase == 2) {
            ++after;
            if (r.peak_ws < (LONGLONG)live->WorkingSetSize ||
                r.peak_commit < (LONGLONG)live->PrivateUsage)
                return fail("post-release CSV peaks missed the live counters");
        }
        last = r;
    }
    /* Require a periodic post-release row as well as meter_stop's final row. */
    if (base.phase != 0 || after < 2) return fail("missing baseline or post-release samples");

    LONGLONG live_ws = (LONGLONG)live->WorkingSetSize - base.ws;
    LONGLONG live_commit = (LONGLONG)live->PrivateUsage - base.commit;
    LONGLONG peak_ws = last.peak_ws - base.peak_ws;
    LONGLONG peak_commit = last.peak_commit - base.peak_commit;
    LONGLONG end_ws = last.ws - base.ws, end_commit = last.commit - base.commit;
    printf("32 MiB burst: %.3f ms (interval %d ms)\n", elapsed, INTERVAL_MS);
    printf("CSV rows: %d; sample hit burst: %s\n", rows, hit ? "yes" : "no");
    printf("Deltas in bytes          WS       commit\n");
    printf("Live           %+12lld %+12lld\n", live_ws, live_commit);
    printf("CSV peaks      %+12lld %+12lld\n", peak_ws, peak_commit);
    printf("After release  %+12lld %+12lld\n", end_ws, end_commit);

    if (elapsed >= INTERVAL_MS) return fail("burst lasted at least one sampling interval");
    /* Allow 1 MiB for startup, thread and working-set variation. */
    if (live_ws < BURST - MIB || live_commit < BURST - MIB ||
        peak_ws < BURST - MIB || peak_commit < BURST - MIB)
        return fail("resident or committed delta too small");
    if (live_ws - end_ws < BURST - MIB || live_commit - end_commit < BURST - MIB)
        return fail("current counters did not fall after release");
    puts("PASS");
    return 0;
}

int wmain(int argc, WCHAR **argv)
{
    if (argc != 2 || !*argv[1]) return fail("usage: spike.exe <new-scratch.csv>");
    /* Reserve a new path; meter_start opens it for writing with FILE_SHARE_READ. */
    HANDLE file = CreateFileW(argv[1], GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                              NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return fail("cannot create CSV; use a new writable path");

    SYSTEM_INFO sys;
    LARGE_INTEGER freq, start, end;
    PROCESS_MEMORY_COUNTERS_EX live = {0};
    GetSystemInfo(&sys);
    QueryPerformanceFrequency(&freq);
    meter_start(argv[1]); /* Synchronous baseline, then a 50 ms worker wait. */
    meter_phase(1, 0);
    QueryPerformanceCounter(&start);
    volatile BYTE *pages = VirtualAlloc(NULL, BURST, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    BOOL measured = FALSE, released = FALSE;
    if (pages) {
        for (SIZE_T i = 0; i < BURST; i += sys.dwPageSize) pages[i] = 1;
        measured = GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)&live, sizeof live);
        released = VirtualFree((void *)pages, 0, MEM_RELEASE);
    }
    QueryPerformanceCounter(&end);
    meter_phase(2, 0);
    Sleep(2 * INTERVAL_MS);
    meter_stop();

    char csv[4096];
    DWORD bytes = 0;
    BOOL read_ok = ReadFile(file, csv, sizeof csv - 1, &bytes, NULL);
    CloseHandle(file);
    if (!pages || !measured || !released) return fail("allocation, measurement or release failed");
    if (!read_ok || bytes == sizeof csv - 1) return fail("unreadable or oversized CSV");
    csv[bytes] = '\0';
    return verify(csv, &live, 1000.0 * (end.QuadPart - start.QuadPart) / freq.QuadPart);
}
