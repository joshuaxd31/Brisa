/* Run in a new process for each sample so peak WS includes first use of WIC. */
#include "../photo.h"
#include <psapi.h>
#include <stdio.h>
#include <stdlib.h>

static SIZE_T working_set(BOOL peak)
{
    PROCESS_MEMORY_COUNTERS m = {0};
    if (!GetProcessMemoryInfo(GetCurrentProcess(), &m, sizeof m)) ExitProcess(2);
    return peak ? m.PeakWorkingSetSize : m.WorkingSetSize;
}

int main(int argc, char **argv)
{
    if (argc != 5) return 2;
    const WCHAR *dll = L"brisa-image.dll";
    int w = atoi(argv[2]), h = atoi(argv[3]), expect_dll = atoi(argv[4]);
    HANDLE file = CreateFileA(argv[1], GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (file == INVALID_HANDLE_VALUE || GetModuleHandleW(dll)) return 2;
    DWORD size = GetFileSize(file, NULL), got;
    if (!size || size > 4 * 1024 * 1024) return 2;
    BYTE *input = VirtualAlloc(NULL, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!input || !ReadFile(file, input, size, &got, NULL) || got != size) return 2;
    CloseHandle(file);
    SIZE_T base = working_set(FALSE), cold = 0;
    for (int i = 0; i < 5; ++i) {
        Photo p;
        BOOL ok = photo_decode(input, size, 400, 400, &p);
        if (ok != (w > 0) || p.w != w || p.h != h || !!p.pixels != !!w ||
            !!GetModuleHandleW(dll) != expect_dll) return 1;
        if (!i) cold = working_set(TRUE);
        if (i == 4) photo_close(); /* An outstanding Photo must survive unload. */
        if (p.pixels) {
            const BYTE *pixels = p.pixels;
            for (int j = 0; j < w * h; ++j) if (pixels[4*j+3] != 255) return 1;
            if (!i) {
                FILE *out = fopen("pixels.bgrx", "wb");
                if (!out || fwrite(pixels, 4, w*h, out) != (size_t)(w*h) || fclose(out)) return 2;
            }
        }
        photo_free(&p);
    }
    photo_close();
    if (GetModuleHandleW(dll)) return 1;
    VirtualFree(input, 0, MEM_RELEASE);
    printf("%s %dx%d base=%zu cold=%zu delta=%zu peak5=%zu KiB\n", argv[1], w, h,
           base / 1024, cold / 1024, (cold - base) / 1024, working_set(TRUE) / 1024);
    return 0;
}
