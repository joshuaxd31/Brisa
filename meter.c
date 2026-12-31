#include "meter.h"
#include <psapi.h>
#include <winternl.h>
#include <stdio.h>
#include <wchar.h>

enum { SAMPLE_MS = 50, DISPLAY_MS = 200, HISTORY_MS = 30000, CAPACITY = HISTORY_MS / SAMPLE_MS + 2 };
#define UNKNOWN_WS ((SIZE_T)-1)
#define CPU_PENDING ((unsigned)-1)

/* PROCESS_MEMORY_COUNTERS_EX2 is missing from some MinGW headers. */
typedef struct {
    PROCESS_MEMORY_COUNTERS_EX base;
    SIZE_T private_ws;
    ULONGLONG shared_commit;
} Counters;

typedef struct { ULONGLONG ms; SIZE_T ws; BOOL peak_rose; } Reading;
typedef struct {
    Counters latest;
    Reading ring[CAPACITY];
    int next, count;
    unsigned cpu_tenths;
} History;

/* Serialize control changes, sampling and CSV writes. Drawing takes only
   the short history lock; never hold it during a system query or file I/O. */
static SRWLOCK lock = SRWLOCK_INIT;
static SRWLOCK csv_lock = SRWLOCK_INIT;
static WCHAR csv_name[MAX_PATH];
static History history;
static BOOL visible = TRUE, dark, monitoring, recording;
static volatile LONG64 activity;
static HANDLE stop_event, changed, worker, csv = INVALID_HANDLE_VALUE;
static LARGE_INTEGER start_time, frequency;
static SRWLOCK job_lock=SRWLOCK_INIT;
static HANDLE child_job;
static ULONGLONG child_ticks;

static ULONGLONG job_ticks(void) {
    JOBOBJECT_BASIC_ACCOUNTING_INFORMATION info;
    if (child_job && QueryInformationJobObject(child_job,JobObjectBasicAccountingInformation,&info,sizeof info,NULL))
        return info.TotalKernelTime.QuadPart+info.TotalUserTime.QuadPart;
    return 0;
}
void meter_job(HANDLE job) {
    AcquireSRWLockExclusive(&job_lock);
    child_ticks+=job_ticks();
    child_job=job;
    ReleaseSRWLockExclusive(&job_lock);
}


static ULONGLONG elapsed_ms(void)
{
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    ULONGLONG ticks = (ULONGLONG)(now.QuadPart - start_time.QuadPart);
    return ticks / frequency.QuadPart * 1000 + ticks % frequency.QuadPart * 1000 / frequency.QuadPart;
}

void meter_phase(int phase, int images)
{
    /* Publish both fields together even when several UI updates race a sample. */
    InterlockedExchange64(&activity, ((ULONGLONG)(DWORD)images << 32) | (DWORD)phase);
}

static SIZE_T private_fallback(HANDLE handle)
{
    /* ProcessVmCounters accepts VM_COUNTERS_EX2 on some systems whose
       PSAPI wrapper only returns EX. Check the returned size before use. */
    struct {
        VM_COUNTERS base;
        SIZE_T private_usage, private_ws;
        ULONGLONG shared_commit;
    } vm = {0};
    union {
        FARPROC address;
        NTSTATUS (NTAPI *query)(HANDLE, PROCESSINFOCLASS, PVOID, ULONG, PULONG);
    } fn;
    ULONG bytes = 0;
    fn.address = GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationProcess");
    if (fn.query && fn.query(handle, ProcessVmCounters, &vm, sizeof vm, &bytes) == 0
        && bytes == sizeof vm && vm.private_ws <= vm.base.WorkingSetSize)
        return vm.private_ws;
    return UNKNOWN_WS;
}

/* All file operations use csv_lock, never the history lock. */
static BOOL close_csv(void)
{
    HANDLE file = csv;
    csv = INVALID_HANDLE_VALUE;
    AcquireSRWLockExclusive(&lock);
    recording = FALSE;
    ReleaseSRWLockExclusive(&lock);
    return CloseHandle(file);
}

static BOOL write_csv(const char *data, DWORD length)
{
    DWORD written;
    BOOL ok = WriteFile(csv, data, length, &written, NULL);
    if (ok && written == length) return TRUE;
    DWORD error = ok ? ERROR_WRITE_FAULT : GetLastError();
    close_csv();
    SetLastError(error);
    return FALSE;
}

static BOOL open_csv(const WCHAR *name, DWORD mode)
{
    static const char header[] = "ms,ws_bytes,peak_ws_bytes,private_ws_bytes,commit_bytes,peak_commit_bytes,phase,images\r\n";
    csv = CreateFileW(name, GENERIC_WRITE, FILE_SHARE_READ, NULL, mode, FILE_ATTRIBUTE_NORMAL, NULL);
    if (csv == INVALID_HANDLE_VALUE || !write_csv(header, sizeof header - 1)) return FALSE;
    DWORD n = GetFullPathNameW(name, MAX_PATH, csv_name, NULL);
    if (!n || n >= MAX_PATH) csv_name[0] = 0;
    AcquireSRWLockExclusive(&lock);
    recording = TRUE;
    ReleaseSRWLockExclusive(&lock);
    return TRUE;
}

BOOL meter_recording(void)
{
    AcquireSRWLockShared(&lock);
    BOOL active = recording;
    ReleaseSRWLockShared(&lock);
    return active;
}

static BOOL new_csv(void)
{
    static unsigned serial;
    WCHAR name[MAX_PATH], leaf[48];
    DWORD n = GetModuleFileNameW(NULL, name, MAX_PATH);
    if (!n || n >= MAX_PATH) return FALSE;
    WCHAR *slash = wcsrchr(name, L'\\');
    if (!slash) { SetLastError(ERROR_BAD_PATHNAME); return FALSE; }
    SYSTEMTIME t;
    GetLocalTime(&t);
    for (int i = 0; i < 64; ++i) {
        unsigned id = (GetCurrentProcessId() + serial++) & 0xffff;
        int len = swprintf(leaf, 48, L"Brisa-%04u%02u%02u-%02u%02u%02u-%04x.csv",
                           t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, id);
        if (len < 0 || slash + 1 - name + len >= MAX_PATH) {
            SetLastError(ERROR_FILENAME_EXCED_RANGE);
            return FALSE;
        }
        wcscpy(slash + 1, leaf);
        if (open_csv(name, CREATE_NEW)) return TRUE;
        if (GetLastError() != ERROR_FILE_EXISTS) return FALSE;
    }
    return FALSE;
}

static BOOL counters(HANDLE handle,Counters *c) {
    PROCESS_MEMORY_COUNTERS_EX *p=&c->base;
    c->private_ws=UNKNOWN_WS;
    if (!GetProcessMemoryInfo(handle,(PROCESS_MEMORY_COUNTERS *)c,sizeof *c) &&
        !GetProcessMemoryInfo(handle,(PROCESS_MEMORY_COUNTERS *)p,sizeof *p)) return FALSE;
    if (p->cb<sizeof *c || c->private_ws>p->WorkingSetSize) c->private_ws=private_fallback(handle);
    return TRUE;
}

/* Never add independent process peaks. Count only simultaneous samples of
   the resolver tree, retaining the host's kernel peak between samples. */
static ULONGLONG include_children(Counters *c) {
    AcquireSRWLockShared(&job_lock);
    HANDLE group=child_job;
    ULONGLONG ticks=child_ticks+job_ticks();
    struct { DWORD total, count; ULONG_PTR pid[64]; } ids;
    if (group && QueryInformationJobObject(group,JobObjectBasicProcessIdList,&ids,sizeof ids,NULL)) {
        for (DWORD i=0;i<ids.count;i++) {
            if ((DWORD)ids.pid[i]==GetCurrentProcessId()) continue;
            HANDLE h=OpenProcess(PROCESS_QUERY_INFORMATION|PROCESS_VM_READ,FALSE,(DWORD)ids.pid[i]);
            if (!h) continue;
            BOOL member=FALSE;
            Counters sub={0};
            if (IsProcessInJob(h,group,&member) && member && counters(h,&sub)) {
                c->base.WorkingSetSize+=sub.base.WorkingSetSize;
                c->base.PrivateUsage+=sub.base.PrivateUsage;
                if (sub.private_ws==UNKNOWN_WS) c->private_ws=UNKNOWN_WS;
                else if (c->private_ws!=UNKNOWN_WS) c->private_ws+=sub.private_ws;
            }
            CloseHandle(h);
        }
    }
    ReleaseSRWLockShared(&job_lock);
    return ticks;
}
/* The caller holds csv_lock. A new trace follows a pause; lifetime peaks
   survive it, but neither the graph nor CPU should interpolate the gap. */
static void sample(BOOL new_trace)
{
    Counters c = {0};
    PROCESS_MEMORY_COUNTERS_EX *p = &c.base;
    ULONGLONG ms = elapsed_ms();
    ULONGLONG state = InterlockedCompareExchange64(&activity, 0, 0);
    if (!counters(GetCurrentProcess(),&c)) return;
    ULONGLONG ticks=include_children(&c);
    static ULONGLONG previous,prev_ticks;
    static BOOL baseline;
    if (new_trace) baseline = FALSE;
    unsigned cpu = baseline ? history.cpu_tenths : CPU_PENDING;
    if (!baseline || ms-previous>=1000) {
        FILETIME start,end,k,u;
        if (GetProcessTimes(GetCurrentProcess(),&start,&end,&k,&u)) {
            ticks+=((ULONGLONG)k.dwHighDateTime<<32)+k.dwLowDateTime+((ULONGLONG)u.dwHighDateTime<<32)+u.dwLowDateTime;
            if (baseline && ticks>=prev_ticks) {
                DWORD cores=GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
                ULONGLONG divisor = 10 * (ms-previous) * max(1u,cores);
                ULONGLONG tenths = (ticks-prev_ticks + divisor/2) / divisor;
                cpu = (unsigned)min(tenths, 1000);
            }
            baseline = TRUE;
            previous=ms; prev_ticks=ticks;
        } else cpu = CPU_PENDING;
    }
    AcquireSRWLockExclusive(&lock);
    history.cpu_tenths = cpu;
    p->PeakWorkingSetSize=max(p->PeakWorkingSetSize,p->WorkingSetSize);
    p->PeakPagefileUsage=max(p->PeakPagefileUsage,p->PrivateUsage);
    if (history.count) {
        p->PeakWorkingSetSize=max(p->PeakWorkingSetSize,history.latest.base.PeakWorkingSetSize);
        p->PeakPagefileUsage=max(p->PeakPagefileUsage,history.latest.base.PeakPagefileUsage);
    }
    if (new_trace) history.next = history.count = 0;
    BOOL rose = history.count && p->PeakWorkingSetSize > history.latest.base.PeakWorkingSetSize;
    history.latest = c;
    history.ring[history.next] = (Reading){ ms, p->WorkingSetSize, rose };
    history.next = (history.next + 1) % CAPACITY;
    if (history.count < CAPACITY) ++history.count;
    ReleaseSRWLockExclusive(&lock);

    /* Peaks are kernel high-water marks, including spikes between samples. */
    if (csv != INVALID_HANDLE_VALUE) {
        char row[192];
        int n = snprintf(row, sizeof row, "%llu,%zu,%zu,%lld,%zu,%zu,%d,%d\r\n",
                         ms, p->WorkingSetSize, p->PeakWorkingSetSize, (LONGLONG)c.private_ws,
                         p->PrivateUsage, p->PeakPagefileUsage, (int)state, (int)(state >> 32));
        if (n > 0 && (size_t)n < sizeof row) write_csv(row, (DWORD)n);
    }
}

static DWORD interval(void)
{
    if (csv != INVALID_HANDLE_VALUE || monitoring) return SAMPLE_MS;
    return visible ? DISPLAY_MS : INFINITE;
}

static void update_interval(DWORD previous)
{
    if (!worker || previous == interval()) return;
    if (previous == INFINITE) sample(TRUE);
    SetEvent(changed);
}

void meter_display(BOOL show, BOOL use_dark)
{
    AcquireSRWLockExclusive(&csv_lock);
    DWORD previous = interval();
    AcquireSRWLockExclusive(&lock);
    visible = show;
    dark = use_dark;
    ReleaseSRWLockExclusive(&lock);
    update_interval(previous);
    ReleaseSRWLockExclusive(&csv_lock);
}

void meter_monitor(BOOL enabled)
{
    AcquireSRWLockExclusive(&csv_lock);
    DWORD previous = interval();
    monitoring = enabled;
    update_interval(previous);
    ReleaseSRWLockExclusive(&csv_lock);
}

BOOL meter_toggle(WCHAR path[MAX_PATH])
{
    if (!path) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    path[0] = 0;
    AcquireSRWLockExclusive(&csv_lock);
    DWORD previous = interval();
    BOOL ok = FALSE;
    if (!worker) SetLastError(ERROR_INVALID_HANDLE);
    else if (csv != INVALID_HANDLE_VALUE) {
        sample(FALSE);
        if (csv != INVALID_HANDLE_VALUE) ok = close_csv();
    } else if (new_csv()) {
        /* Give even a short F9 recording a synchronous baseline. */
        sample(previous == INFINITE);
        ok = csv != INVALID_HANDLE_VALUE;
    }
    if (ok && !csv_name[0]) {
        if (csv != INVALID_HANDLE_VALUE) close_csv();
        SetLastError(ERROR_FILENAME_EXCED_RANGE);
        ok = FALSE;
    }
    if (ok) wcscpy(path, csv_name);
    DWORD error = ok ? ERROR_SUCCESS : GetLastError();
    if (previous != interval()) SetEvent(changed);
    ReleaseSRWLockExclusive(&csv_lock);
    if (!ok) SetLastError(error);
    return ok;
}

static DWORD WINAPI sampler(void *arg)
{
    (void)arg;
    HANDLE events[] = {stop_event, changed, NULL};
    DWORD previous = INFINITE;
    for (;;) {
        AcquireSRWLockShared(&csv_lock);
        DWORD delay = interval();
        ReleaseSRWLockShared(&csv_lock);
        /* Only recordings and explicit monitoring need a drift-free timer.
           A hidden, unrecorded panel waits indefinitely on the two events. */
        if (delay != previous) {
            if (events[2]) {
                CancelWaitableTimer(events[2]);
                CloseHandle(events[2]);
                events[2] = NULL;
            }
            if (delay == SAMPLE_MS) {
                LARGE_INTEGER due = {.QuadPart = -10000LL * SAMPLE_MS};
                HANDLE tick = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                                     TIMER_MODIFY_STATE | SYNCHRONIZE);
                if (tick && !SetWaitableTimer(tick, &due, SAMPLE_MS, NULL, NULL, FALSE)) {
                    CloseHandle(tick);
                    tick = NULL;
                }
                events[2] = tick;
            }
            previous = delay;
        }
        DWORD result = WaitForMultipleObjects(events[2] ? 3 : 2, events, FALSE, events[2] ? INFINITE : delay);
        if (result == WAIT_OBJECT_0 + 1) continue;
        if (result != WAIT_TIMEOUT && result != WAIT_OBJECT_0 + 2) break;
        AcquireSRWLockExclusive(&csv_lock);
        if (delay == interval()) sample(FALSE);
        ReleaseSRWLockExclusive(&csv_lock);
    }
    if (events[2]) CloseHandle(events[2]);
    return 0;
}

static void cleanup(void)
{
    if (csv != INVALID_HANDLE_VALUE) close_csv();
    if (changed) CloseHandle(changed);
    if (stop_event) CloseHandle(stop_event);
    changed = stop_event = NULL;
}

void meter_start(const WCHAR *csv_path)
{
    AcquireSRWLockExclusive(&csv_lock);
    if (stop_event) goto done;
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&start_time);
    stop_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    changed = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!stop_event || !changed) { cleanup(); goto done; }
    meter_phase(0, 0);
    monitoring = FALSE;
    AcquireSRWLockExclusive(&lock);
    visible = TRUE;
    dark = FALSE;
    history.next = history.count = 0;
    ReleaseSRWLockExclusive(&lock);
    if (csv_path && *csv_path) open_csv(csv_path, CREATE_ALWAYS);
    sample(TRUE);
    worker = CreateThread(NULL, 0, sampler, NULL, 0, NULL);
    if (!worker) cleanup();
done:
    ReleaseSRWLockExclusive(&csv_lock);
}

void meter_stop(void)
{
    AcquireSRWLockExclusive(&csv_lock);
    HANDLE thread = worker;
    if (!thread) { ReleaseSRWLockExclusive(&csv_lock); return; }
    worker = NULL;
    SetEvent(stop_event);
    ReleaseSRWLockExclusive(&csv_lock);
    WaitForSingleObject(thread, INFINITE);
    CloseHandle(thread);
    AcquireSRWLockExclusive(&csv_lock);
    if (interval() != INFINITE) sample(FALSE);
    cleanup();
    ReleaseSRWLockExclusive(&csv_lock);
}

static void format_mib(WCHAR out[32], SIZE_T tenths)
{
    swprintf(out, 32, L"%zu.%u MiB", tenths / 10, (unsigned)(tenths % 10));
}

static void mib(WCHAR out[32], SIZE_T bytes)
{
    format_mib(out, (bytes * 10 + (1u << 19)) >> 20);
}

static int text_width(HDC dc, const WCHAR *text)
{
    SIZE size = {0};
    GetTextExtentPoint32W(dc, text, lstrlenW(text), &size);
    return size.cx;
}

static const Reading *recent(const History *h, int i)
{
    return &h->ring[(h->next + CAPACITY - 1 - i) % CAPACITY];
}

typedef struct { COLORREF face, text, muted, rule, trace, peak; } Palette;

static void graph(HDC dc, RECT r, const History *h, int gap, const Palette *colors)
{
    POINT points[CAPACITY];
    SIZE_T low = recent(h, 0)->ws, high = low;
    int n = 0;
    ULONGLONG end = recent(h, 0)->ms;
    for (int i = 0; i < h->count; ++i) {
        const Reading *s = recent(h, i);
        if (end - s->ms > HISTORY_MS) break;
        if (s->ws < low) low = s->ws;
        if (s->ws > high) high = s->ws;
        ++n;
    }
    /* Round outward in tenths of MiB. Keep the labels and actual bounds identical. */
    low = (low * 10) >> 20;
    high = (high * 10 + (1u << 20) - 1) >> 20;
    if (high - low < 5) {
        SIZE_T extra = (5 - (high - low)) / 2;
        low = low > extra ? low - extra : 0;
        high = low + 5;
    }
    WCHAR hi[32], lo[32];
    format_mib(hi, high);
    format_mib(lo, low);
    int mid = (r.top + r.bottom) / 2;
    RECT scale = {r.left, r.top, r.left + max(text_width(dc, hi), text_width(dc, lo)), mid};
    r.left = scale.right + gap;
    if (r.right <= r.left + 2) return;
    UINT flags = DT_SINGLELINE | DT_VCENTER | DT_RIGHT | DT_NOPREFIX;
    SetTextColor(dc, colors->muted);
    DrawTextW(dc, hi, -1, &scale, flags);
    scale.top = mid;
    scale.bottom = r.bottom;
    DrawTextW(dc, lo, -1, &scale, flags);
    r.top += gap;
    r.bottom -= gap + gap / 2;
    if (r.bottom <= r.top + 1) return;
    SelectObject(dc, GetStockObject(DC_PEN));
    SetDCPenColor(dc, colors->rule);
    MoveToEx(dc, r.left, r.top, NULL);
    LineTo(dc, r.right, r.top);
    MoveToEx(dc, r.left, r.bottom - 1, NULL);
    LineTo(dc, r.right, r.bottom - 1);
    SetDCPenColor(dc, colors->peak);
    for (int i = 0; i < n; ++i) {
        const Reading *s = recent(h, i);
        points[i].x = r.right - 1 - MulDiv((int)(end - s->ms), r.right - r.left - 1, HISTORY_MS);
        SIZE_T offset = s->ws * 10 - (low << 20);
        points[i].y = r.bottom - 1 - (LONG)(offset * (r.bottom - r.top - 1) / ((high - low) << 20));
        /* A peak is known only within the interval. Mark its midpoint below the plot. */
        if (i && recent(h, i - 1)->peak_rose) {
            int x = (points[i - 1].x + points[i].x) / 2;
            MoveToEx(dc, x, r.bottom + 1, NULL);
            LineTo(dc, x, r.bottom + gap);
        }
    }
    SetDCPenColor(dc, colors->trace);
    /* Preserve both ends of each flat span and every peak marker. At idle
       this sends two points to GDI instead of the entire 30 s history. */
    int used=0;
    for (int i=0;i<n;i++) {
        if (used>=2 && points[used-2].y==points[i].y && points[used-1].y==points[i].y) --used;
        points[used++]=points[i];
    }
    n=used;
    if (n > 1) Polyline(dc, points, n);
    /* GDI excludes the last point of a solid one-pixel polyline. */
    SetPixelV(dc, points[n - 1].x, points[n - 1].y, colors->trace);
}

void meter_draw(HDC dc, RECT rect, HFONT font)
{
    int height = rect.bottom - rect.top;
    if (height <= 0 || rect.right <= rect.left) return;
    History h;
    AcquireSRWLockShared(&lock);
    if (!visible) { ReleaseSRWLockShared(&lock); return; }
    BOOL night = dark, writing = recording;
    h = history;
    ReleaseSRWLockShared(&lock);
    const Palette colors = night
        ? (Palette){RGB(38,38,38), RGB(235,235,235), RGB(192,192,192), RGB(78,78,78),
                    RGB(145,185,220), RGB(222,174,97)}
        : (Palette){GetSysColor(COLOR_BTNFACE), GetSysColor(COLOR_BTNTEXT), RGB(80,80,80),
                    RGB(190,190,190), RGB(46,88,136), RGB(156,99,16)};
    int saved = SaveDC(dc);
    if (!saved) return;
    IntersectClipRect(dc, rect.left, rect.top, rect.right, rect.bottom);
    SetDCBrushColor(dc, colors.face);
    FillRect(dc, &rect, (HBRUSH)GetStockObject(DC_BRUSH));
    SelectObject(dc, GetStockObject(DC_PEN));
    SetDCPenColor(dc, colors.rule);
    MoveToEx(dc, rect.left, rect.top, NULL);
    LineTo(dc, rect.right, rect.top);
    if (h.count) {
        WCHAR ws[32], peak[32], priv[32], commit[32], peak_commit[32], cpu[24], top[112], bottom[160];
        mib(ws, h.latest.base.WorkingSetSize);
        mib(peak, h.latest.base.PeakWorkingSetSize);
        mib(commit, h.latest.base.PrivateUsage);
        mib(peak_commit, h.latest.base.PeakPagefileUsage);
        BOOL has_private = h.latest.private_ws != UNKNOWN_WS;
        if (has_private) mib(priv, h.latest.private_ws);
        if (h.cpu_tenths == CPU_PENDING) wcscpy(cpu, L"--");
        else swprintf(cpu, 24, L"%u.%u%%", h.cpu_tenths / 10, h.cpu_tenths % 10);
        if (font) SelectObject(dc, font);
        SetTextAlign(dc, TA_LEFT | TA_TOP | TA_NOUPDATECP);
        SetBkMode(dc, TRANSPARENT);
        int pad = MulDiv(8, height, 44);
        int mid = rect.top + height / 2;
        int tag = text_width(dc, L"CSV"), time = text_width(dc, L"30 s");
        int room = rect.right - rect.left - 2 * pad;
        int label = max(tag, time) + pad;
        int available = room - (writing ? label : 0);
        swprintf(top, 112, L"RAM  %ls     Peak  %ls     CPU  %ls", ws, peak, cpu);
        swprintf(bottom, 160, L"%ls%ls%lsCommit  %ls     Peak  %ls",
                 has_private ? L"Private RAM  " : L"", has_private ? priv : L"",
                 has_private ? L"     " : L"", commit, peak_commit);
        if (text_width(dc, bottom) > available)
            swprintf(bottom, 160, L"%ls%ls%lsCommit %ls   Peak %ls",
                     has_private ? L"Private " : L"", has_private ? priv : L"",
                     has_private ? L"   " : L"", commit, peak_commit);
        if (text_width(dc, top) > available)
            swprintf(top, 112, L"RAM %ls  Peak %ls  CPU %ls", ws, peak, cpu);
        int a = text_width(dc, top), b = text_width(dc, bottom);
        int width = max(a, b) + 2;
        /* Drop the chart before clipping the counters. Keep CSV visible. */
        BOOL plot = room - width - label >= MulDiv(172, height, 44);
        if (!plot) width = max(0, available);
        RECT text = {rect.left + pad, rect.top, rect.left + pad + width, mid};
        UINT flags = DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS;
        SetTextColor(dc, colors.text);
        DrawTextW(dc, top, -1, &text, flags);
        text.top = mid;
        text.bottom = rect.bottom;
        SetTextColor(dc, colors.muted);
        DrawTextW(dc, bottom, -1, &text, flags);
        RECT side = {rect.right - label, rect.top, rect.right - pad, rect.bottom};
        if (plot) {
            RECT chart = {text.right + pad * 2, rect.top, side.left - pad, rect.bottom};
            graph(dc, chart, &h, MulDiv(6, height, 44), &colors);
            if (writing) side.bottom = mid;
            DrawTextW(dc, L"30 s", 4, &side, flags | DT_CENTER);
        }
        if (writing) {
            if (plot) side.top = mid;
            side.bottom = rect.bottom;
            SetTextColor(dc, colors.text);
            DrawTextW(dc, L"CSV", 3, &side, flags | DT_CENTER);
        }
    }
    RestoreDC(dc, saved);
}
