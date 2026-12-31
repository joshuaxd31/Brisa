"""Profile a real Brisa run on a hidden Windows desktop (x64 Python, pywin32, Pillow).

python -B tests/profile.py --exe dist/brisa.exe --url https://es.wikipedia.org/wiki/Tierra --seconds 16 --out results/wiki --scroll

external.csv uses elapsed milliseconds since resume. CPU is job user + kernel
time / actual interval / logical CPUs. WS sums can count shared pages repeatedly.
Blank counters are unavailable, never estimates. internal.csv is Brisa's own clock.
"""
import argparse
import hashlib
from collections import deque
import csv
import ctypes as ct
from datetime import datetime, timezone
import json
import math
import os
from pathlib import Path
import re
import statistics
import subprocess
import tempfile
import threading
from time import perf_counter as clock
import uuid

import win32api
import win32con as c
import win32event
import win32gui as gui
import win32job as job
import win32process as proc
import win32service as service

import bench
from report import playback_timing
from flow import toolbar_edit


INTERVAL = .2
METRICS = ('cpu_pct', 'ws_bytes', 'private_ws_bytes', 'commit_bytes', 'tree_count')
SIZE = ct.c_size_t
DWORD = ct.c_uint32
FIELDS = [(key, SIZE) for key in ('peak_ws', 'ws', 'peak_paged', 'paged', 'peak_nonpaged',
                                    'nonpaged', 'pagefile', 'peak_commit', 'commit', 'private_ws')]


class Counters(ct.Structure):  # PROCESS_MEMORY_COUNTERS_EX2
    _fields_ = [('cb', DWORD), ('faults', DWORD), *FIELDS, ('shared_commit', ct.c_uint64)]


class VmCounters(ct.Structure):  # VM_COUNTERS_EX2 (ProcessVmCounters)
    _fields_ = [('peak_virtual', SIZE), ('virtual', SIZE), ('faults', DWORD),
                *FIELDS, ('shared_commit', ct.c_uint64)]


kernel = ct.WinDLL('kernel32', use_last_error=True)
get_memory = kernel.K32GetProcessMemoryInfo
get_memory.argtypes = [ct.c_void_p, ct.POINTER(Counters), DWORD]
query_vm = ct.windll.ntdll.NtQueryInformationProcess
query_vm.argtypes = [ct.c_void_p, DWORD, ct.POINTER(VmCounters), DWORD, ct.POINTER(DWORD)]
image_name = kernel.QueryFullProcessImageNameW
image_name.argtypes = [ct.c_void_p, DWORD, ct.c_wchar_p, ct.POINTER(DWORD)]


def memory(handle):
    m = Counters(private_ws=SIZE(-1).value)
    if not (get_memory(handle, m, ct.sizeof(m)) or get_memory(handle, m, Counters.private_ws.offset)):
        raise ct.WinError(ct.get_last_error())
    if m.cb >= ct.sizeof(m) and m.private_ws <= m.ws:
        return m, m.private_ws, 'EX2'
    vm, size = VmCounters(), DWORD()
    if (query_vm(handle, 3, vm, ct.sizeof(vm), size) == 0 and size.value == ct.sizeof(vm)
            and vm.private_ws <= vm.ws):
        # Use one coherent snapshot even if the working set changed during fallback.
        return vm, vm.private_ws, 'ProcessVmCounters'
    return m, None, 'unavailable'


def accounting(group):
    return job.QueryInformationJobObject(group, job.JobObjectBasicAccountingInformation)


def sample_tree(group, handles, report):
    # Membership includes nested jobs. Never walk a system-wide process list by parent PID.
    pids = set(job.QueryInformationJobObject(group, job.JobObjectBasicProcessIdList))
    host = report['pid']
    for pid in handles.keys() - pids:
        handles.pop(pid).Close()
    ws = private = commit = 0
    missing, unknown = [], []
    peak_ws = peak_commit = None
    for pid in sorted(pids):
        try:
            if pid not in handles:
                h = win32api.OpenProcess(c.PROCESS_QUERY_LIMITED_INFORMATION, False, pid)
                if not job.IsProcessInJob(h, group):  # PID may already have been reused.
                    h.Close()
                    missing.append(pid)
                    continue
                handles[pid] = h
                buf, n = ct.create_unicode_buffer(32768), DWORD(32768)
                report['processes'][pid] = Path(buf.value).name if image_name(int(h), 0, buf, n) else None
            m, resident, source = memory(int(handles[pid]))
            sources = report['private_ws_sources']
            sources[source] = sources.get(source, 0) + 1
            ws += m.ws
            commit += m.commit
            if resident is None:
                unknown.append(pid)
            else:
                private += resident
            if pid == host:
                peak_ws, peak_commit = m.peak_ws, m.peak_commit
        except (OSError, win32api.error):  # Exited during snapshot or inaccessible.
            missing.append(pid)
    limits = job.QueryInformationJobObject(group, job.JobObjectExtendedLimitInformation)
    return dict(tree_count=len(pids), pids=' '.join(map(str, sorted(pids))),
                missing_pids=' '.join(map(str, missing)), private_unknown_pids=' '.join(map(str, unknown)),
                ws_bytes=None if missing else ws, private_ws_bytes=None if missing or unknown else private,
                commit_bytes=None if missing else commit, host_peak_ws_bytes=peak_ws,
                host_peak_commit_bytes=peak_commit, job_peak_commit_bytes=limits.get('PeakJobMemoryUsed') or None)


def observe(desktop, name, args, start, stop, report):
    """Keep synchronous window capture off the sampling thread. Never switch desktops."""
    original = service.GetThreadDesktop(win32api.GetCurrentThreadId())
    pid = report['pid']
    hwnd = None
    next_page = args.drop_seconds

    def owned(window):
        return gui.IsWindow(window) and proc.GetWindowThreadProcessId(window)[1] == pid

    def shot(label):
        try:
            at = round((clock() - start) * 1000, 3)
            image, method = bench.capture(hwnd)
            image.save(args.out / (label + '.png'), compress_level=1)
            report['screenshots'][label] = dict(ms=at, method=method, size=image.size)
        except Exception as exc:
            report['warnings'].append(f'{label} capture: {exc}')

    try:
        desktop.SetThreadDesktop()
        while not stop.is_set():
            if not hwnd:
                candidate = gui.FindWindow('BrisaMain', None)
                if not candidate or not gui.IsWindowVisible(candidate):
                    stop.wait(.05)
                    continue
                tid, owner = proc.GetWindowThreadProcessId(candidate)
                actual = service.GetUserObjectInformation(service.GetThreadDesktop(tid), c.UOI_NAME)
                if owner != pid or actual != name:
                    raise RuntimeError('window PID or desktop mismatch')
                hwnd = candidate
                report['window_ms'] = round((clock() - start) * 1000, 3)
            if not owned(hwnd):
                break
            elapsed = clock() - start
            title = gui.GetWindowText(hwnd)
            if args.address and 'submitted_ms' not in report and elapsed >= 1.0:
                edit = toolbar_edit(hwnd)
                if not edit or not owned(edit):
                    raise RuntimeError('missing Brisa address field')
                # Start with a character addressed to Home. Confirm the UI
                # thread focused EDIT before sending the rest of the text.
                units = args.url.encode('utf-16-le')
                for offset in range(0, len(units), 2):
                    target = hwnd if offset == 0 else edit
                    gui.SendMessageTimeout(target, c.WM_CHAR, int.from_bytes(units[offset:offset+2], 'little'),
                                           1, c.SMTO_ABORTIFHUNG, 1500)
                    if offset == 0:
                        class GuiInfo(ct.Structure):
                            _fields_ = [('cb', DWORD), ('flags', DWORD), ('windows', ct.c_void_p * 6),
                                        ('rect', ct.c_long * 4)]
                        focus = GuiInfo(cb=ct.sizeof(GuiInfo))
                        if not ct.windll.user32.GetGUIThreadInfo(tid, ct.byref(focus)) or focus.windows[1] != edit:
                            raise RuntimeError('Home did not focus the address field')
                        report['address_focused'] = True
                gui.PostMessage(edit, c.WM_KEYDOWN, c.VK_RETURN, 1)
                report['submitted_ms'] = round(elapsed * 1000, 3)
            if title != report.get('title'):
                report['titles'].append(dict(ms=round(elapsed * 1000, 3), title=title))
                report['title'] = title
            # Brisa's own player accepts M even while loading. Never send a global volume key.
            if args.mute and 'media_mute_key_ms' not in report:
                media = gui.FindWindowEx(hwnd, 0, 'BrisaMedia', None)
                if media and owned(media) and not re.search(r'\bM \d+%', title):
                    gui.PostMessage(hwnd, c.WM_KEYDOWN, ord('M'), 1)
                    report['media_mute_key_ms'] = round(elapsed * 1000, 3)
            if (args.scroll and next_page <= elapsed < args.seconds - .3
                    and bench.latest_phase(args.out / 'internal.csv') in (None, 3)):
                if not report['page_down_ms']:
                    shot('top')
                if owned(hwnd) and not stop.is_set():
                    gui.PostMessage(hwnd, c.WM_KEYDOWN, c.VK_NEXT, 1)
                    report['page_down_ms'].append(round((clock() - start) * 1000, 3))
                next_page = clock() - start + .5
            delay = .1 if args.video else INTERVAL
            if args.scroll and next_page > elapsed:
                delay = min(delay, max(0, next_page - (clock() - start)))
            stop.wait(delay)
        if hwnd and owned(hwnd):
            shot('final')  # Outside the measured interval.
    except Exception as exc:
        report['errors'].append(f'window: {exc}')
    finally:
        try:
            if hwnd and owned(hwnd):
                gui.PostMessage(hwnd, c.WM_CLOSE, 0, 0)
        finally:
            original.SetThreadDesktop()


def measure(args, group, host, thread, desktop, name, report, rows):
    handles = {report['pid']: host}
    interval = args.interval_ms / 1000
    stop = threading.Event()
    report['started_utc'] = datetime.now(timezone.utc).isoformat()
    start = previous = clock()
    ui = threading.Thread(target=observe, daemon=True, args=(desktop, name, args, start, stop, report))
    try:
        proc.ResumeThread(thread)
        ui.start()
        previous_cpu = 0
        end = start + args.seconds
        tick = start + interval
        while True:
            if tick > end - interval / 2:
                tick = end
            wait_ms = math.ceil(max(0, tick - clock()) * 1000)
            if win32event.WaitForSingleObject(host, wait_ms) == win32event.WAIT_OBJECT_0:
                report['errors'].append('Brisa exited before the deadline')
                break
            info = accounting(group)
            now = clock()
            # Job totals are in 100 ns units, including children that exited between reads.
            cpu = info['TotalUserTime'] + info['TotalKernelTime']
            dt = now - previous
            pct = (cpu - previous_cpu) / (dt * 1e5 * report['logical_cpus'])
            rows.append(dict(ms=round((now - start) * 1000, 3), interval_ms=round(dt * 1000, 3),
                             cpu_100ns=cpu, cpu_pct=round(pct, 6), total_processes=info['TotalProcesses'],
                             **sample_tree(group, handles, report), phase=bench.latest_phase(args.out / 'internal.csv'),
                             title=report.get('title', '')))
            previous_cpu, previous = cpu, now
            if tick == end or now >= end:
                break
            tick += interval
            if tick < clock():
                tick = clock() + interval
    finally:
        stop.set()
        for pid, handle in handles.items():
            if pid != report['pid']:
                handle.Close()
        if ui.ident:
            ui.join(2)
            if ui.is_alive():
                report['warnings'].append('window capture timeout')
        if win32event.WaitForSingleObject(host, 2000) == win32event.WAIT_OBJECT_0:
            report['exit_code'] = proc.GetExitCodeProcess(host)
            if report['exit_code']:
                report['errors'].append(f"Brisa exit code {report['exit_code']}")
        else:
            report['errors'].append('Brisa did not close within timeout')


def run(args, report, rows, temp):
    startup = proc.STARTUPINFO()
    startup.lpDesktop = 'BrisaProfile' + uuid.uuid4().hex
    argv = [args.exe, '--csv', args.out / 'internal.csv']
    if args.fresh_profile:
        argv.extend(['--profile', Path(temp) / 'profile'])
    cmd = subprocess.list2cmdline(argv + ([] if args.address else [args.url]))
    env = dict(os.environ, BRISA_PRIVATE='1', TEMP=temp, TMP=temp)
    group = job.CreateJobObject(None, '')
    desktop = host = thread = None
    assigned = False
    try:
        limits = job.QueryInformationJobObject(group, job.JobObjectExtendedLimitInformation)
        limits['BasicLimitInformation']['LimitFlags'] = job.JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
        job.SetInformationJobObject(group, job.JobObjectExtendedLimitInformation, limits)
        desktop = service.CreateDesktop(startup.lpDesktop, 0, c.GENERIC_ALL, None)
        host, thread, pid, _ = proc.CreateProcess(str(args.exe), cmd, None, None, False,
                                                 c.CREATE_SUSPENDED, env, str(args.exe.parent), startup)
        report['pid'] = pid
        report['processes'][pid] = args.exe.name
        job.AssignProcessToJobObject(group, host)
        assigned = True
        measure(args, group, host, thread, desktop, startup.lpDesktop, report, rows)
        if args.fresh_profile:
            session = Path(temp) / 'profile' / 'tabs.bin'
            report['session_bytes'] = session.stat().st_size if session.exists() else 0
            if report['session_bytes'] <= 16:
                report['errors'].append('session was not persisted')
    finally:
        try:
            if host and not assigned:  # Only our own still-suspended launch handle.
                proc.TerminateProcess(host, 1)
                win32event.WaitForSingleObject(host, 2000)
            if assigned:
                info = accounting(group)
                report['children'] = info['TotalProcesses'] - 1
                if info['ActiveProcesses']:
                    report['terminated_job_members'] = info['ActiveProcesses']
                    job.TerminateJobObject(group, 1)
                    win32event.WaitForSingleObject(group, 1500)
                report['remaining_processes'] = accounting(group)['ActiveProcesses']
                if report['remaining_processes']:
                    report['errors'].append('job still active after termination')
        finally:
            group.Close()
            if thread:
                thread.Close()
            if host:
                host.Close()
            if desktop:
                desktop.CloseDesktop()


def stats(values):
    data = sorted(x for x in values if x is not None)
    if not data:
        return dict(samples=0)
    return dict(samples=len(data), min=data[0], median=statistics.median(data),
                mean=round(statistics.fmean(data), 6), p95=data[math.ceil(.95 * len(data)) - 1], max=data[-1])


def describe(rows):
    result = {key: stats(r[key] for r in rows) for key in METRICS}
    if rows:
        result['cpu_pct']['mean'] = round(sum(r['cpu_pct'] * r['interval_ms'] for r in rows)
                                          / sum(r['interval_ms'] for r in rows), 6)
    return result


def video_evidence(titles):
    # Native Brisa: H.264/AAC 1280x720 · 0:01.2 / 1:30 · M 80%. Other titles remain verbatim.
    sizes, positions = set(), []
    for event in titles:
        title = event['title']
        sizes.update(re.findall(r'\b\d{2,5}[x×]\d{2,5}\b', title))
        pos = re.search(r'\b(\d+):([0-5]\d(?:[.,]\d+)?)\s*/\s*\d+:\d\d', title)
        if pos:
            positions.append(60 * int(pos[1]) + float(pos[2].replace(',', '.')))
    return dict(sizes=sorted(sizes), position_samples=len(positions),
                first_seconds=positions[0] if positions else None, last_seconds=positions[-1] if positions else None,
                advanced=any(b > a for a, b in zip(positions, positions[1:])),
                mute_in_title=any(re.search(r'\bM \d+%', t['title']) for t in titles))


def results(args, report, rows):
    cutoff = args.drop_seconds * 1000
    steady = [r for r in rows if r['ms'] - r['interval_ms'] >= cutoff - .001]
    # Trailing whole intervals after warmup; no partial memory sums enter an average.
    window = deque()
    for row in steady:
        window.append(row)
        while window[0]['ms'] <= row['ms'] - args.rolling_seconds * 1000:
            window.popleft()
        for key in METRICS:
            if key == 'cpu_pct':
                mean = sum(r[key] * r['interval_ms'] for r in window) / sum(r['interval_ms'] for r in window)
            elif any(r[key] is None for r in window):
                mean = None
            else:
                mean = statistics.fmean(r[key] for r in window)
            row['rolling_' + key] = round(mean, 6) if mean is not None else None
    if rows:
        fields = list(rows[0]) + ['rolling_' + k for k in METRICS if 'rolling_' + k not in rows[0]]
        with (args.out / 'external.csv').open('w', newline='', encoding='utf-8') as f:
            writer = csv.DictWriter(f, fields)
            writer.writeheader()
            writer.writerows(rows)
        report.update(samples=len(rows), duration_ms=rows[-1]['ms'], interval_ms=stats(r['interval_ms'] for r in rows),
                      all=describe(rows), steady=describe(steady), steady_samples=len(steady),
                      rolling={k: stats(r['rolling_' + k] for r in steady) for k in METRICS})
        for key in ('host_peak_ws_bytes', 'host_peak_commit_bytes', 'job_peak_commit_bytes'):
            report[key] = max((r[key] for r in rows if r[key] is not None), default=None)
        if any(r['missing_pids'] or r['private_unknown_pids'] for r in rows):
            report['warnings'].append('incomplete memory snapshots; see PID columns in external.csv')
        if not any(r['private_ws_bytes'] is not None for r in rows):
            report['errors'].append('no complete private resident snapshots')
    else:
        report['errors'].append('no external samples')
    if not steady:
        report['warnings'].append('no full intervals after warmup')
    report['brisa_title'] = any('brisa' in t['title'].casefold() for t in report['titles'])
    if not report['brisa_title']:
        report['errors'].append('no Brisa window title observed')
    if args.video:
        report['video_evidence'] = video_evidence(report['titles'])
        timing = playback_timing(report['titles'], report.get('duration_ms', 0))
        report['playback_timing'] = timing
        if any('media error' in t['title'].casefold() for t in report['titles']):
            report['errors'].append('media error in Brisa title')
        elif not report['video_evidence']['advanced']:
            report['errors'].append('title did not establish advancing playback')
        elif timing and 'Playing' in report.get('title', '') and timing['after_last_title_ms'] > 3000:
            report['errors'].append('playback clock stopped for over 3 s before the end of the test')
        elif timing and timing['gaps_over_600ms']:
            report['warnings'].append('playback clock gaps; see playback_timing')
    if args.address and 'submitted_ms' not in report:
        report['errors'].append('no address submitted')
    if args.scroll and not report['page_down_ms']:
        report['errors'].append('no Page Down sent')
    meter = args.out / 'internal.csv'
    phases = report['phases'] = []
    report['images'] = 0
    if meter.is_file():
        with meter.open(encoding='utf-8-sig', newline='') as f:
            for line in csv.DictReader(f):
                if not line.get('phase') or not line.get('ms'):
                    continue
                phase = int(line['phase'])
                report['images'] = max(report['images'], int(line['images']))
                if not phases or phases[-1]['phase'] != phase:
                    phases.append(dict(ms=int(line['ms']), phase=phase))
    if not phases:
        report['warnings'].append('no meter phase evidence')
    elif any(p['phase'] == 4 for p in phases) or not any(p['phase'] == 3 for p in phases):
        report['errors'].append('Brisa reported an error page or did not reach ready')
    if args.require_images and not report['images']:
        report['errors'].append('no images decoded')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--exe', type=Path, default=Path('dist/brisa.exe'))
    parser.add_argument('--url', required=True)
    parser.add_argument('--address', action='store_true', help='start at Home, then submit through the address field')
    parser.add_argument('--fresh-profile', action='store_true', help='enable session saving in a disposable profile')
    parser.add_argument('--require-images', action='store_true', help='fail unless Brisa decodes images')
    parser.add_argument('--out', required=True, type=Path, help='fresh output directory')
    parser.add_argument('--seconds', type=float, default=16)
    parser.add_argument('--interval-ms', type=int, default=int(INTERVAL * 1000),
                        help='external process-tree sampling period, 10 to 1000 ms (default 200)')
    parser.add_argument('--scroll', action='store_true', help='Page Down every 0.5 s after warmup and ready')
    parser.add_argument('--video', action='store_true', help='observe title every 100 ms; no playback control')
    parser.add_argument('--mute', action='store_true', help='request mute from the native media player')
    parser.add_argument('--drop-seconds', type=float, help='exclude initial intervals (default min(5, seconds/3))')
    parser.add_argument('--rolling-seconds', type=float, default=3, help='trailing average window (default 3)')
    args = parser.parse_args()
    if not 10 <= args.interval_ms <= 1000:
        parser.error('require 10 <= interval-ms <= 1000')
    if args.drop_seconds is None:
        args.drop_seconds = min(5, args.seconds / 3)
    if not math.isfinite(args.seconds) or not 0 <= args.drop_seconds < args.seconds:
        parser.error('require finite 0 <= drop-seconds < seconds')
    if not math.isfinite(args.rolling_seconds) or args.rolling_seconds <= 0:
        parser.error('--rolling-seconds must be positive and finite')
    args.exe, args.out = args.exe.resolve(), args.out.resolve()
    if not args.exe.is_file():
        parser.error(f'executable not found: {args.exe}')
    args.out.mkdir(parents=True, exist_ok=True)
    if any(args.out.iterdir()):
        parser.error('use an empty --out directory to isolate runs')
    ct.windll.user32.SetProcessDpiAwarenessContext(ct.c_void_p(-4))
    report = dict(exe=str(args.exe), url=args.url, seconds=args.seconds, video=args.video, scroll=args.scroll,
                  exe_sha256=hashlib.sha256(args.exe.read_bytes()).hexdigest(),
                  dll_sha256={p.name:hashlib.sha256(p.read_bytes()).hexdigest()
                              for p in args.exe.parent.glob('brisa-*.dll')},
                  target_interval_ms=args.interval_ms,
                  address=args.address, require_images=args.require_images, fresh_profile=args.fresh_profile,
                  mute_requested=args.mute, drop_seconds=args.drop_seconds, rolling_seconds=args.rolling_seconds,
                  logical_cpus=kernel.GetActiveProcessorCount(0xffff), processes={}, private_ws_sources={},
                  titles=[], page_down_ms=[], screenshots={}, warnings=[], errors=[])
    rows = []
    try:
        with tempfile.TemporaryDirectory(prefix='BrisaProfile-') as temp:
            run(args, report, rows, temp)
    except Exception as exc:
        report['errors'].append(f'run: {exc}')
    try:
        results(args, report, rows)
    except Exception as exc:
        report['errors'].append(f'results: {exc}')
    report['ok'] = not report['errors']
    text = json.dumps(report, indent=2)
    (args.out / 'summary.json').write_text(text + '\n', encoding='utf-8')
    print(text)
    return 0 if report['ok'] else 1


if __name__ == '__main__':
    raise SystemExit(main())
