"""Windows + pywin32: python -B tests/home_input.py --exe dist/brisa.exe > home.json

Direct window messages only. WM_IME_CHAR represents committed text, not live composition.
"""
import argparse
from contextlib import contextmanager
import ctypes as ct
from ctypes import wintypes as w
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import uuid

import win32api as api
import win32clipboard as clip
import win32con as c
import win32event as event
import win32gui as gui
import win32process as proc
import win32service as service


U = ct.WinDLL('user32', use_last_error=True)
U.GetClipboardOwner.restype = U.GetOpenClipboardWindow.restype = w.HWND
HOME = 104
SAMPLE = '¡Órbita! ñ 東京 e\u0301 \U0002000b'


class GUIThreadInfo(ct.Structure):
    _fields_ = [('size', w.DWORD), ('flags', w.DWORD), ('active', w.HWND),
                ('focus', w.HWND), ('other', w.HWND * 4), ('caret', w.RECT)]


def require(ok, message):
    if not ok:
        raise AssertionError(message)


def name(obj):
    return service.GetUserObjectInformation(obj, c.UOI_NAME)


@contextmanager
def isolated(report):
    original = service.GetProcessWindowStation()
    thread = api.GetCurrentThreadId()
    old = service.GetThreadDesktop(thread)
    # A private desktop alone still shares WinSta0's clipboard. Use the system's
    # noninteractive station for this logon; never fall back to the original.
    station = service.CreateWindowStation(None, 0, c.GENERIC_ALL, None)
    sn, dn = name(station), 'BrisaInicio' + uuid.uuid4().hex
    desk = None

    def guard():
        current = service.GetProcessWindowStation()
        flags = service.GetUserObjectInformation(current, c.UOI_FLAGS)['Flags']
        require(api.GetCurrentThreadId() == thread and sn and
                sn.casefold() not in ('winsta0', name(original).casefold()) and
                name(current) == sn and flags == 0 and
                name(service.GetThreadDesktop(thread)) == dn, 'unsafe station or desktop')

    try:
        station.SetProcessWindowStation()
        desk = service.CreateDesktop(dn, 0, c.GENERIC_ALL, None)
        desk.SetThreadDesktop()
        guard()
        report.update(station=sn, desktop=dn, interactive=False)
        yield guard
    finally:
        original.SetProcessWindowStation()
        old.SetThreadDesktop()
        if desk:
            desk.CloseDesktop()
        station.CloseWindowStation()


@contextmanager
def payload(guard):
    guard()
    owner = gui.CreateWindow('STATIC', '', c.WS_POPUP, 0, 0, 0, 0, 0, 0, 0, None)
    claimed = False
    try:
        guard()
        clip.OpenClipboard(owner)
        try:
            ct.set_last_error(0)
            require(U.GetOpenClipboardWindow() == owner and not U.GetClipboardOwner() and
                    U.CountClipboardFormats() == 0 and not ct.get_last_error(),
                    'noninteractive clipboard already in use')
            clip.EmptyClipboard()
            claimed = True
            clip.SetClipboardText(SAMPLE, c.CF_UNICODETEXT)
            require(clip.GetClipboardData(c.CF_UNICODETEXT) == SAMPLE, 'clipboard round trip')
        finally:
            clip.CloseClipboard()
        yield
    finally:
        try:
            if claimed:
                guard()
                clip.OpenClipboard(owner)
                try:
                    require(U.GetClipboardOwner() == owner, 'clipboard owner changed')
                    clip.EmptyClipboard()
                    require(U.CountClipboardFormats() == 0, 'clipboard cleanup')
                finally:
                    clip.CloseClipboard()
        finally:
            gui.DestroyWindow(owner)


def send(hwnd, msg, wp=0, lp=0):
    gui.SendMessageTimeout(hwnd, msg, wp, lp, c.SMTO_ABORTIFHUNG, 2000)


def text(edit):
    buf = ct.create_unicode_buffer(512)
    require(U.SendMessageTimeoutW(w.HWND(edit), c.WM_GETTEXT, len(buf), buf,
                                  c.SMTO_ABORTIFHUNG, 1500, None), 'WM_GETTEXT')
    return buf.value


def exercise(exe, ime, action, guard, report, row):
    startup = proc.STARTUPINFO()
    startup.lpDesktop = report['station'] + '\\' + report['desktop']
    cmd = subprocess.list2cmdline([str(exe)] + (['--ime'] if ime else []))
    handle, thread, pid, tid = proc.CreateProcess(str(exe), cmd, None, None, False,
                                                  proc.CREATE_NO_WINDOW, None, str(exe.parent), startup)
    row['pid'] = pid
    main = None
    try:
        require(event.WaitForInputIdle(handle, 6000) == 0, 'startup timeout')
        guard()
        candidate = gui.FindWindow('BrisaMain', 'Home - Brisa')
        require(candidate and tuple(proc.GetWindowThreadProcessId(candidate)) == (tid, pid) and
                name(service.GetThreadDesktop(tid)) == report['desktop'], 'Brisa PID/desktop')
        main = candidate
        edit = gui.FindWindowEx(main, 0, 'EDIT', None)
        require(edit and tuple(proc.GetWindowThreadProcessId(edit)) == (tid, pid), 'address EDIT')

        def focus():
            info = GUIThreadInfo(size=ct.sizeof(GUIThreadInfo))
            require(U.GetGUIThreadInfo(tid, ct.byref(info)), 'GetGUIThreadInfo')
            require(info.focus in (main, edit), f'unexpected focus: {info.focus}')
            return info.focus

        def type_chars(value):
            data = value.encode('utf-16-le')
            for i in range(0, len(data), 2):
                send(focus(), c.WM_CHAR, int.from_bytes(data[i:i+2], 'little'), 1)

        row['initial_focus'] = gui.GetClassName(focus())
        require(focus() == (edit if ime else main) and text(edit) == '', 'initial state')
        if action == 'WM_CHAR':
            type_chars(SAMPLE)
        else:
            with payload(guard):
                if action == 'WM_PASTE':
                    send(focus(), c.WM_PASTE)
                else:
                    send(focus(), c.WM_CHAR, 0x16, 1)  # Ctrl+V after TranslateMessage
            row['clipboard'] = 'CF_UNICODETEXT: empty before and after'
        row.update(value=text(edit), focus=gui.GetClassName(focus()))
        require(row['value'] == SAMPLE and focus() == edit, 'text or focus after first input')
        type_chars('!')
        row['appended'] = text(edit)
        require(row['appended'] == SAMPLE + '!', 'caret after input')
        send(edit, c.WM_KEYDOWN, c.VK_ESCAPE, 1)
        row.update(escape=text(edit), escape_focus=gui.GetClassName(focus()))
        require(not row['escape'] and focus() == main, 'Escape')
        type_chars('\U0002000bñ')  # first code point spans the change of focus
        row['retyped'] = text(edit)
        require(row['retyped'] == '\U0002000bñ' and focus() == edit, 'first surrogate pair')
        send(main, c.WM_COMMAND, HOME)
        row['home_focus'] = gui.GetClassName(focus())
        require(focus() == (edit if ime else main) and text(edit) == '', 'return to Home')
        send(edit, c.WM_LBUTTONDOWN, c.MK_LBUTTON, 8 | (8 << 16))
        send(edit, c.WM_LBUTTONUP, 0, 8 | (8 << 16))
        row['click_focus'] = gui.GetClassName(focus())
        require(focus() == edit, 'address bar click did not focus editor')
        if ime:
            for ch in '漢字':
                send(focus(), c.WM_IME_CHAR, ord(ch), 1)
            row['synthetic_ime_char'] = text(edit)
            require(row['synthetic_ime_char'] == '漢字', 'WM_IME_CHAR on Home')
    finally:
        if main and gui.IsWindow(main) and proc.GetWindowThreadProcessId(main)[1] == pid:
            gui.PostMessage(main, c.WM_CLOSE, 0, 0)
        if event.WaitForSingleObject(handle, 2500) != event.WAIT_OBJECT_0:
            proc.TerminateProcess(handle, 1)
            event.WaitForSingleObject(handle, 2000)
        row['exit_code'] = proc.GetExitCodeProcess(handle)
        thread.Close()
        handle.Close()
    require(row['exit_code'] == 0, 'Brisa exit code')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--exe', type=Path, default=Path('dist/brisa.exe'))
    args = parser.parse_args()
    report = dict(sample=SAMPLE, runs=[])
    with tempfile.TemporaryDirectory(prefix='BrisaHome-') as tmp:
        exe = Path(tmp) / 'brisa.exe'
        shutil.copyfile(args.exe, exe)
        report.update(sha256=hashlib.sha256(exe.read_bytes()).hexdigest(), size=exe.stat().st_size)
        with isolated(report) as guard:
            for ime in (False, True):
                for action in ('WM_CHAR', 'WM_PASTE', 'WM_CHAR 0x16'):
                    row = dict(ime=ime, action=action)
                    report['runs'].append(row)
                    try:
                        exercise(exe, ime, action, guard, report, row)
                    except Exception as exc:
                        row['error'] = f'{type(exc).__name__}: {exc}'
    report['ok'] = all('error' not in r for r in report['runs'])
    print(json.dumps(report, indent=2))
    return int(not report['ok'])


if __name__ == '__main__':
    sys.exit(main())
