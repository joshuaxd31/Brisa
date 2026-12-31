"""Read-only Brisa working-set snapshots. Run with x64 Python and pywin32 on Windows.

python -B tests/resident.py --exe dist/brisa.exe --url https://es.wikipedia.org/wiki/Tierra
All reports go to a new temporary directory unless --out specifies an empty directory.
No target pages are read or trimmed. Mapping metadata follows each live page snapshot.
"""
import argparse
from collections import defaultdict
import csv
import ctypes as ct
import hashlib
import json
import os
from pathlib import Path
import subprocess
import tempfile
import time
import uuid

import win32api
import win32con as c
import win32event
import win32gui as gui
import win32job as job
import win32process as proc
import win32service as service


TARGETS = (.2, 1, 4, 8)
PAGE = win32api.GetSystemInfo()[1]
TYPES = {0x20000: 'MEM_PRIVATE', 0x40000: 'MEM_MAPPED', 0x1000000: 'MEM_IMAGE'}
COUNTERS = ('resident_bytes', 'private_bytes', 'sharable_bytes', 'shared_multiple_bytes')
PTR, SIZE, DWORD = ct.c_void_p, ct.c_size_t, ct.c_uint32


class Region(ct.Structure):  # MEMORY_BASIC_INFORMATION (x64)
    _fields_ = [('base', PTR), ('allocation', PTR), ('allocation_protect', DWORD),
                ('partition', ct.c_ushort), ('size', SIZE), ('state', DWORD),
                ('protect', DWORD), ('kind', DWORD)]


kernel = ct.WinDLL('kernel32', use_last_error=True)
working_set = kernel.K32QueryWorkingSet
working_set.argtypes = [PTR, PTR, DWORD]
virtual_query = kernel.VirtualQueryEx
virtual_query.argtypes = [PTR, PTR, ct.POINTER(Region), SIZE]
virtual_query.restype = SIZE
mapped_name = kernel.K32GetMappedFileNameW
mapped_name.argtypes = [PTR, PTR, ct.c_wchar_p, DWORD]
mapped_name.restype = DWORD


def pages(handle):
    # PSAPI_WORKING_SET_INFORMATION: one ULONG_PTR count, then ULONG_PTR blocks.
    capacity = 16384
    while True:
        buf = (SIZE * (capacity + 1))()
        if working_set(handle, buf, ct.sizeof(buf)):
            return sorted(buf[1:buf[0] + 1])
        error = ct.get_last_error()
        if error != 24:  # ERROR_BAD_LENGTH: the buffer cannot hold the live set.
            raise ct.WinError(error)
        capacity = max(capacity * 2, buf[0] + 1024)
        if (capacity + 1) * ct.sizeof(SIZE) > 0xffffffff:
            raise OverflowError('working set exceeds QueryWorkingSet buffer limit')


def allocation_size(handle, base):
    """Follow the allocation across committed and reserved regions, including untouched tails."""
    address, info = base, Region()
    while virtual_query(handle, address, info, ct.sizeof(info)):
        if info.allocation != base:
            return address - base or None
        address += info.size
    return None


def mappings(handle, blocks):
    # Sorted pages need only one VirtualQueryEx per encountered region. Group
    # regions with different protections by their allocation base, not filename.
    by_base = {}
    info, name = Region(), ct.create_unicode_buffer(32768)
    end = 0
    for block in blocks:
        address = block & ~0xfff
        if address >= end:
            if (virtual_query(handle, address, info, ct.sizeof(info)) and info.state == 0x1000
                    and info.allocation and info.base <= address < info.base + info.size):
                base, end = info.allocation, info.base + info.size
                kind = TYPES.get(info.kind, 'UNKNOWN')
            else:  # The allocation may have disappeared since QueryWorkingSet.
                base, end, kind = 0, address + PAGE, 'UNRESOLVED'
            key = base, kind
            if key not in by_base:
                path = ''
                if kind in ('MEM_IMAGE', 'MEM_MAPPED'):
                    n = mapped_name(handle, address, name, len(name))
                    if 0 < n < len(name):
                        path = name.value
                label = Path(path).name if path else {
                    'MEM_PRIVATE': '[anonymous]', 'MEM_MAPPED': '[unnamed or unresolved mapping]',
                    'MEM_IMAGE': '[unresolved image]'}.get(kind, '[unresolved]')
                extent = allocation_size(handle, base) if kind == 'MEM_PRIVATE' else None
                by_base[key] = dict(base=hex(base) if base else '', type=kind, module=label,
                                    path=path, anonymous_extent_bytes=extent, **dict.fromkeys(COUNTERS, 0))
            row = by_base[key]
        # Shared bit = shareable even with just one current user. ShareCount is
        # three bits (saturates at 7). An image's copy-on-write pages can be private.
        row['resident_bytes'] += PAGE
        if block & (1 << 8):
            row['sharable_bytes'] += PAGE
            if ((block >> 5) & 7) > 1:
                row['shared_multiple_bytes'] += PAGE
        else:
            row['private_bytes'] += PAGE
    return sorted(by_base.values(), key=lambda r: -r['resident_bytes'])


def aggregate(rows, key):
    totals = defaultdict(lambda: dict.fromkeys(COUNTERS, 0))
    for row in rows:
        entry = totals[row[key]]
        for field in COUNTERS:
            entry[field] += row[field]
    return sorted(({key: k, **v} for k, v in totals.items()), key=lambda r: -r['resident_bytes'])


def snapshot(group, pid, start, target, details):
    pids = job.QueryInformationJobObject(group, job.JobObjectBasicProcessIdList)
    if pid not in pids:
        raise RuntimeError('Brisa exited before snapshot')
    data, processes = [], []
    for member in sorted(pids, key=lambda p: p != pid):
        h = None
        try:
            h = win32api.OpenProcess(c.PROCESS_QUERY_INFORMATION | c.PROCESS_VM_READ, False, member)
            if not job.IsProcessInJob(h, group):
                raise RuntimeError('PID left the private job')
            ms = round(1000 * (time.perf_counter() - start), 3)
            blocks = pages(int(h))
            os_ws = proc.GetProcessMemoryInfo(h)['WorkingSetSize']
            rows = mappings(int(h), blocks)
            processes.append(dict(pid=member, ms=ms, resident_bytes=len(blocks) * PAGE,
                                  os_ws_bytes=os_ws, os_minus_enumerated_bytes=os_ws - len(blocks) * PAGE))
            data.extend(dict(target_s=target, ms=ms, pid=member, **r) for r in rows)
        except (OSError, win32api.error, RuntimeError) as exc:
            if member == pid:
                raise
            processes.append(dict(pid=member, error=str(exc)))
        finally:
            if h:
                h.Close()
    details.extend(data)
    totals = {k: sum(r[k] for r in data) for k in COUNTERS}
    anonymous = sorted((r for r in data if r['type'] == 'MEM_PRIVATE'), key=lambda r: -r['resident_bytes'])
    return dict(target_s=target, ms=processes[0]['ms'], processes=processes, **totals,
                types=aggregate(data, 'type'), modules=aggregate(data, 'module'), largest_anonymous=anonymous[:10])


def run(args, report, details, temp):
    startup = proc.STARTUPINFO()
    startup.lpDesktop = 'BrisaResident' + uuid.uuid4().hex
    cmd = subprocess.list2cmdline([args.exe, '--csv', args.out / 'internal.csv', args.url])
    env = dict(os.environ, BRISA_PRIVATE='1', TEMP=temp, TMP=temp)
    original = service.GetThreadDesktop(win32api.GetCurrentThreadId())
    group = job.CreateJobObject(None, '')
    desktop = host = thread = None
    assigned = False
    try:
        limits = job.QueryInformationJobObject(group, job.JobObjectExtendedLimitInformation)
        limits['BasicLimitInformation']['LimitFlags'] = job.JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
        job.SetInformationJobObject(group, job.JobObjectExtendedLimitInformation, limits)
        desktop = service.CreateDesktop(startup.lpDesktop, 0, c.GENERIC_ALL, None)
        desktop.SetThreadDesktop()  # Never activate the desktop.
        host, thread, pid, _ = proc.CreateProcess(str(args.exe), cmd, None, None, False,
                                                 c.CREATE_SUSPENDED, env, str(args.exe.parent), startup)
        report['pid'] = pid
        job.AssignProcessToJobObject(group, host)
        assigned = True
        start = time.perf_counter()
        proc.ResumeThread(thread)
        for target in TARGETS + ((24,) if args.idle else ()):
            time.sleep(max(0, start + target - time.perf_counter()))
            snap = snapshot(group, pid, start, target, details)
            report['snapshots'].append(snap)
            if any('error' in p for p in snap['processes']):
                report['errors'].append(f'incomplete process coverage at {target}s')
            hwnd = gui.FindWindow('BrisaMain', None)
            if hwnd and proc.GetWindowThreadProcessId(hwnd)[1] == pid:
                snap['title'] = gui.GetWindowText(hwnd)
            else:
                hwnd = None
        if not hwnd or 'brisa' not in snap['title'].casefold():
            raise RuntimeError('missing Brisa window')
        gui.PostMessage(hwnd, c.WM_CLOSE, 0, 0)
        if win32event.WaitForSingleObject(host, 2000) != win32event.WAIT_OBJECT_0:
            raise RuntimeError('Brisa did not exit on WM_CLOSE')
        report['exit_code'] = proc.GetExitCodeProcess(host)
        if report['exit_code']:
            report['errors'].append(f"Brisa exit code {report['exit_code']}")
    finally:
        try:
            if host and not assigned:
                proc.TerminateProcess(host, 1)  # Only the still-suspended launch.
                win32event.WaitForSingleObject(host, 2000)
            if assigned:
                def active():
                    return job.QueryInformationJobObject(group, job.JobObjectBasicAccountingInformation)['ActiveProcesses']
                if active():
                    job.TerminateJobObject(group, 1)
                    win32event.WaitForSingleObject(group, 1500)
                report['remaining_processes'] = active()
                if report['remaining_processes']:
                    report['errors'].append('job still active after cleanup')
        finally:
            group.Close()
            if thread:
                thread.Close()
            if host:
                host.Close()
            if desktop:
                original.SetThreadDesktop()
                desktop.CloseDesktop()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--exe', type=Path, default=Path(__file__).resolve().parents[1] / 'dist/brisa.exe')
    parser.add_argument('--url', default='https://es.wikipedia.org/wiki/Tierra')
    parser.add_argument('--out', type=Path)
    parser.add_argument('--idle', action='store_true', help='take an additional snapshot at 24 s, after idle network release')
    args = parser.parse_args()
    args.exe = args.exe.resolve()
    if not args.exe.is_file() or ct.sizeof(PTR) != 8 or PAGE != 4096:
        parser.error('requires an existing executable, x64 Python and 4 KiB pages')
    if not args.out:
        args.out = Path(tempfile.mkdtemp(prefix='brisa-resident-'))
    args.out = args.out.resolve()
    args.out.mkdir(parents=True, exist_ok=True)
    if any(args.out.iterdir()):
        parser.error('use an empty output directory')
    print(args.out, flush=True)
    details = []
    report = dict(exe=str(args.exe), exe_sha256=hashlib.sha256(args.exe.read_bytes()).hexdigest(),
                  url=args.url, page_bytes=PAGE, snapshots=[], errors=[],
                  notes=['Totals count QueryWorkingSet pages per process; shared pages may occur in several processes.',
                         'shared_multiple_bytes is the sharable subset with reported ShareCount > 1.',
                         'Anonymous extent is virtual address space, including untouched reservations.'])
    try:
        with tempfile.TemporaryDirectory(dir=args.out) as temp:
            run(args, report, details, temp)
        with (args.out / 'internal.csv').open(encoding='utf-8-sig', newline='') as f:
            meter = list(csv.DictReader(f))
        ready = next((r for r in meter if r['phase'] == ('3' if args.url else '0')), None)
        if not ready or any(r['phase'] == '4' for r in meter):
            report['errors'].append('page did not reach ready or reported an error')
        else:
            report.update(ready_ms=int(ready['ms']), images=max(int(r['images']) for r in meter))
    except Exception as exc:
        report['errors'].append(str(exc))
    if details:
        with (args.out / 'mappings.csv').open('w', encoding='utf-8', newline='') as f:
            writer = csv.DictWriter(f, list(details[0]))
            writer.writeheader()
            writer.writerows(details)
    report['ok'] = not report['errors']
    (args.out / 'summary.json').write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8')
    for snap in report['snapshots']:
        print(f"{snap['ms']:9.3f} ms  {snap.get('title', '')}")
        print('   KiB private sharable multi   type / largest modules')
        for row in [snap] + snap['types'] + snap['modules'][:12]:
            print(*(f'{row[k] // 1024:6}' for k in COUNTERS), ' ', row.get('module', row.get('type', 'TOTAL')))
    for error in report['errors']:
        print('ERROR:', error)
    return 0 if report['ok'] else 1


if __name__ == '__main__':
    raise SystemExit(main())
