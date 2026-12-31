"""python -B tests/controls.py --exe dist/brisa.exe --out results/controles"""
import argparse
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
import csv
import ctypes as ct
import json
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import time
import uuid

import pythoncom
import win32api
import win32com.client
import win32con as c
import win32event
import win32file
import win32gui as gui
import win32job as job
import win32process as proc
import win32service as service

import bench
import flow


TOLERANCE = 512 * 1024
user = ct.windll.user32
user.GetScrollPos.argtypes = [ct.c_void_p, ct.c_int]


def check(condition, reason):
    if not condition:
        raise AssertionError(reason)


def records(path):
    data = path.read_bytes()
    complete = data[:data.rfind(b'\n') + 1].decode('ascii').splitlines()
    if not complete:
        return []
    reader = csv.DictReader(complete, strict=True)
    check(reader.fieldnames == bench.INTERNAL, 'F9 CSV header mismatch')
    return [{k: int(v) for k, v in row.items()} for row in reader]


def compare(path, pid, report):
    # Compare the latest complete sample at query return, without searching for a best match.
    pythoncom.CoInitializeEx(pythoncom.COINIT_MULTITHREADED)
    try:
        wmi = win32com.client.GetObject('winmgmts:')
        query = ('SELECT IDProcess,WorkingSetPrivate,PrivateBytes FROM '
                 f'Win32_PerfRawData_PerfProc_Process WHERE IDProcess={pid}')
        time.sleep(1.2)
        before = records(path)[-1]
        start = time.perf_counter()
        rows = [dict(IDProcess=int(r.IDProcess), WorkingSetPrivate=int(r.WorkingSetPrivate),
                     PrivateBytes=int(r.PrivateBytes)) for r in wmi.ExecQuery(query)]
        elapsed = round((time.perf_counter() - start) * 1000, 2)
        after = records(path)[-1]
    finally:
        pythoncom.CoUninitialize()
    check(len(rows) == 1 and rows[0]['IDProcess'] == pid, 'expected one WMI row for Brisa PID')
    raw = rows[0]
    deltas = dict(private_ws_bytes=abs(after['private_ws_bytes'] - raw['WorkingSetPrivate']),
                  commit_bytes=abs(after['commit_bytes'] - raw['PrivateBytes']))
    report['memory'] = dict(wmi=raw, csv_before=before, csv_after=after, query_ms=elapsed,
                            abs_delta_bytes=deltas, tolerance_bytes=TOLERANCE)
    for row in (before, after):
        check(row['phase'] == 3 and row['images'] > 0, 'page or decoded image missing during WMI query')
    for key, delta in deltas.items():
        if after[key] <= 0 or delta > TOLERANCE:
            report['errors'].append(f'{key}: invalid counter or delta {delta} exceeds tolerance')


def text(hwnd):
    # GetWindowText cannot retrieve another process's EDIT contents.
    buf = ct.create_unicode_buffer(2048)
    if not user.SendMessageTimeoutW(ct.c_void_p(hwnd), c.WM_GETTEXT, len(buf), buf,
                                    c.SMTO_ABORTIFHUNG, 1500, None):
        raise TimeoutError('WM_GETTEXT')
    return buf.value


def controls(hwnd, pid, folder, url, report):
    def key(target, vk):
        gui.SendMessageTimeout(target, c.WM_KEYDOWN, vk, 1, c.SMTO_ABORTIFHUNG, 2000)

    def scroll():
        return user.GetScrollPos(hwnd, c.SB_VERT)

    edit = flow.wait(lambda: flow.toolbar_edit(hwnd), 'address EDIT')
    go = gui.GetDlgItem(hwnd, flow.GO)
    flow.wait(lambda: gui.GetWindowText(hwnd) == flow.ONE + ' - Brisa' and report['hits']['/foto.png'],
              'local article and image request')
    check(not list(folder.glob('*.csv')), 'recording active before F9')
    key(hwnd, c.VK_F9)
    path = flow.wait(lambda: next(folder.glob('*.csv'), None), 'F9 did not create a CSV')
    report['filename'] = path.name
    check(re.fullmatch(r'Brisa-\d{8}-\d{6}-[0-9a-f]{4}\.csv', path.name), 'unexpected F9 filename')
    flow.wait(lambda: any(r['phase'] == 3 and r['images'] for r in records(path)), 'decoded image')
    flow.wait(lambda: len(records(path)) >= 5, 'F9 CSV did not grow')
    report['f9_started'] = True
    compare(path, pid, report)

    key(hwnd, c.VK_F3)
    check(text(go) == 'Search' and not text(edit), 'F3 did not enter Find mode')
    gui.SendMessage(edit, c.WM_SETTEXT, 0, 'valle')
    key(edit, c.VK_RETURN)
    first = scroll()
    key(edit, c.VK_F3)
    second = scroll()
    check(second > first > 0, 'Find did not advance through two matches')
    key(edit, c.VK_ESCAPE)
    check(text(go) == 'Go' and text(edit) == url, 'Escape did not restore address mode')
    report['find'] = dict(first_y=first, second_y=second, escape_restored_url=True)

    key(hwnd, c.VK_END)
    old = scroll()
    x, y, right, bottom = gui.GetWindowRect(hwnd)
    width = right - x
    gui.SetWindowPos(hwnd, 0, x, y, int(width * .57), bottom - y, c.SWP_NOACTIVATE | c.SWP_NOZORDER)
    flow.wait(lambda: scroll() > old, 'narrowing window did not increase document height')
    report['reflow'] = dict(old_width=width, new_width=gui.GetWindowRect(hwnd)[2] - x,
                            old_bottom=old, new_bottom=scroll())
    key(hwnd, c.VK_HOME)
    check(scroll() == 0, 'Home key did not scroll to top')
    gui.SendMessageTimeout(hwnd, c.WM_COMMAND, flow.HOME, 0, c.SMTO_ABORTIFHUNG, 2000)
    flow.wait(lambda: gui.GetWindowText(hwnd) == 'Home - Brisa' and bench.latest_phase(path) == 0,
              'Home command did not return to the start page')
    report['home'] = True
    for char in '¡Órbita!':
        gui.SendMessage(hwnd if char == '¡' else edit, c.WM_CHAR, ord(char), 1)
    check(text(edit) == '¡Órbita!', 'typing on Home lost the first character or Unicode')
    key(edit, c.VK_ESCAPE)
    check(not text(edit), 'Home address was not cleared')
    report['home_typing'] = True

    key(hwnd, c.VK_F9)
    # Exclusive access proves the writer has closed before browser shutdown.
    file = win32file.CreateFile(str(path), c.GENERIC_READ, 0, None, c.OPEN_EXISTING, 0, None)
    file.Close()
    saved = path.read_bytes()
    time.sleep(.35)
    check(gui.IsWindow(hwnd) and path.read_bytes() == saved, 'recording continued or browser exited')
    check(list(folder.glob('*.csv')) == [path], 'F9 stop created another recording')
    rows = records(path)
    check(saved.endswith(b'\n') and rows[-1]['images'] == 0, 'incomplete CSV or Home retained images')
    check(all(a['ms'] < b['ms'] for a, b in zip(rows, rows[1:])), 'invalid sample timestamps')
    report.update(f9_stopped=True, samples=len(rows), csv_bytes=len(saved))


def exercise(desktop, name, pid, folder, url, report):
    original = service.GetThreadDesktop(win32api.GetCurrentThreadId())
    desktop.SetThreadDesktop()
    hwnd = None
    try:
        candidate = flow.wait(lambda: gui.FindWindow('BrisaMain', None), 'BrisaMain window')
        tid, owner = proc.GetWindowThreadProcessId(candidate)
        actual = service.GetUserObjectInformation(service.GetThreadDesktop(tid), c.UOI_NAME)
        check(owner == pid and actual == name, 'PID or private desktop mismatch')
        report['desktop'] = actual
        hwnd = candidate
        controls(hwnd, pid, folder, url, report)
    finally:
        try:
            if hwnd and gui.IsWindow(hwnd) and proc.GetWindowThreadProcessId(hwnd)[1] == pid:
                gui.PostMessage(hwnd, c.WM_CLOSE, 0, 0)
        finally:
            original.SetThreadDesktop()


def run(exe, url, report):
    startup = proc.STARTUPINFO()
    startup.lpDesktop = 'BrisaControls' + uuid.uuid4().hex
    desktop = service.CreateDesktop(startup.lpDesktop, 0, c.GENERIC_ALL, None)
    group = job.CreateJobObject(None, '')
    handle = thread = None
    try:
        limits = job.QueryInformationJobObject(group, job.JobObjectExtendedLimitInformation)
        limits['BasicLimitInformation']['LimitFlags'] = job.JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
        job.SetInformationJobObject(group, job.JobObjectExtendedLimitInformation, limits)
        cmd = subprocess.list2cmdline([exe, url])
        handle, thread, pid, _ = proc.CreateProcess(str(exe), cmd, None, None, False,
                                                   c.CREATE_SUSPENDED, None, str(exe.parent), startup)
        report['pid'] = pid
        job.AssignProcessToJobObject(group, handle)
        proc.ResumeThread(thread)
        with ThreadPoolExecutor(max_workers=1) as pool:
            pool.submit(exercise, desktop, startup.lpDesktop, pid, exe.parent, url, report).result()
    finally:
        if thread:
            thread.Close()
        if handle:
            if win32event.WaitForSingleObject(handle, 2500) != win32event.WAIT_OBJECT_0:
                report['errors'].append('Brisa required forced termination')
                proc.TerminateProcess(handle, 1)
                win32event.WaitForSingleObject(handle, 2000)
            report['exit_code'] = proc.GetExitCodeProcess(handle)
            if report['exit_code']:
                report['errors'].append('nonzero Brisa exit code')
            handle.Close()
        try:
            stats = job.QueryInformationJobObject(group, job.JobObjectBasicAccountingInformation)
            report['children'] = max(0, stats['TotalProcesses'] - 1)
            report['remaining_processes'] = stats['ActiveProcesses']
            if report['children'] or report['remaining_processes']:
                report['errors'].append('unexpected child or surviving process')
        finally:
            group.Close()
            desktop.CloseDesktop()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--exe', type=Path, default=Path('dist/brisa.exe'))
    parser.add_argument('--out', type=Path, default=Path('results/controles'))
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    report = dict(hits=Counter(), errors=[])
    user.SetProcessDpiAwarenessContext(ct.c_void_p(-4))
    try:
        with tempfile.TemporaryDirectory(prefix='BrisaControls-', dir=args.out.resolve()) as tmp:
            exe = Path(tmp) / 'brisa.exe'
            shutil.copyfile(args.exe, exe)
            transport = args.exe.with_name('brisa-net.dll')
            if transport.exists():
                shutil.copyfile(transport, exe.with_name(transport.name))
            try:
                with flow.site(report['hits']) as base:
                    run(exe, base + '/uno', report)
            finally:
                for path in exe.parent.glob('*.csv'):
                    shutil.copyfile(path, args.out / path.name)
    except Exception as exc:
        report['errors'].append(f'{type(exc).__name__}: {exc}')
    report['ok'] = not report['errors']
    summary = json.dumps(report, indent=2)
    (args.out / 'summary.json').write_text(summary + '\n', encoding='utf-8')
    print(summary)
    return 0 if report['ok'] else 1


if __name__ == '__main__':
    raise SystemExit(main())
