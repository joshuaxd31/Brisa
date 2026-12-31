"""python -B tests/media.py [https://media.w3.org/2010/05/sintel/trailer.mp4]
Windows 10 x64, MinGW-w64, pywin32. The default silent MP4 needs imageio-ffmpeg.
Only the worker on a new, never activated desktop creates windows or plays media.
"""
import ctypes as ct
import faulthandler
from ctypes.wintypes import HWND, RECT, BOOL, UINT, LPWSTR
import http.server
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import threading
import time
import uuid

import win32api
import win32con as c
import win32event
import win32gui as gui
import win32process as proc
import win32service as service


def worker(desktop, folder, url):
    desk = service.GetThreadDesktop(win32api.GetCurrentThreadId())
    assert service.GetUserObjectInformation(desk, c.UOI_NAME) == desktop
    dll = ct.CDLL(str(folder / 'media.dll'))
    dll.media_open.argtypes = HWND, RECT, ct.c_wchar_p
    dll.media_open.restype = BOOL
    dll.media_resize.argtypes = RECT,
    dll.media_resize.restype = dll.media_close.restype = dll.media_status.restype = None
    dll.media_key.argtypes = UINT,
    dll.media_key.restype = BOOL
    dll.media_status.argtypes = LPWSTR, ct.c_int
    buf = ct.create_unicode_buffer(200)

    def status():
        dll.media_status(buf, len(buf))
        return buf.value

    def wait(seconds, condition=None):
        end = time.monotonic() + seconds
        while True:
            gui.PumpWaitingMessages()
            title = status()
            if title.startswith('Media error'):
                raise AssertionError(title)
            if title and title != 'Loading media...':
                assert title.startswith(('Playing · ', 'Paused · ', 'End · ')), title
            if condition and title.startswith(condition + ' · '):
                break
            if time.monotonic() >= end:
                assert not condition, (condition, title)
                break
            time.sleep(.01)
        print(title, flush=True)
        return title

    def position():
        m = re.search(r'(\d+):(\d+\.\d) /', status())
        return int(m[1]) * 60 + float(m[2])

    def sample(child):
        dc = gui.GetDC(child)
        try:
            pixels = {gui.GetPixel(dc, x, y) for x in range(12, 640, 27) for y in range(10, 360, 19)}
            print('child DC colors:', len(pixels), flush=True)
            if url.startswith('http://127.0.0.1:'):
                top, bottom = gui.GetPixel(dc, 32, 16), gui.GetPixel(dc, 32, 342)
                assert top & 255 > 210 and bottom >> 16 > 210, (hex(top), hex(bottom))
            return pixels
        finally:
            gui.ReleaseDC(child, dc)

    parent = gui.CreateWindow('STATIC', 'Brisa media test', c.WS_OVERLAPPEDWINDOW | c.WS_CLIPCHILDREN,
                              0, 0, 750, 510, 0, 0, 0, None)
    gui.ShowWindow(parent, c.SW_SHOWNA)
    r = RECT(12, 34, 652, 394)
    process = win32api.GetCurrentProcess()
    baseline = proc.GetProcessMemoryInfo(process)['WorkingSetSize']
    try:
        for bad in (None, 'file:///C:/movie.mp4', r'C:\movie.mp4', r'\\server\share',
                    'https:///bad', 'http://user:pass@example.com/file'):
            assert not dll.media_open(parent, r, bad) and status().startswith('Media error')
        assert not ct.windll.kernel32.GetModuleHandleW('mfreadwrite.dll')
        assert dll.media_open(parent, r, url), status()
        child = gui.FindWindowEx(parent, 0, 'BrisaMedia', None)
        assert child and gui.IsWindowVisible(child)
        playing = wait(16, 'Playing')
        assert 'M 75%' in playing and 'H.264' in playing and re.search(r'[1-9]\d+x[1-9]\d+', playing)
        if url.startswith('http://127.0.0.1:'):
            assert 'H.264/AAC 640x360' in playing
        wait(.35)
        start = position()
        f1 = sample(child)
        wait(.75)
        assert position() > start + .4
        f2 = sample(child)
        assert f1 != f2 and len(f2) > 1, 'no moving picture'
        delta = proc.GetProcessMemoryInfo(process)['WorkingSetSize'] - baseline
        print('Worker working set change during playback (bytes):', delta)
        assert dll.media_key(c.VK_SPACE)
        wait(3, 'Paused')
        at = position()
        wait(.45)
        assert abs(position() - at) < .15
        assert dll.media_key(c.VK_DOWN) and 'M 70%' in status()
        assert dll.media_key(c.VK_UP) and 'M 75%' in status()
        assert not dll.media_key(c.VK_F5)
        dll.media_resize(RECT(5, 18, 485, 288))
        assert gui.GetClientRect(child) == (0, 0, 480, 270)
        assert gui.ClientToScreen(child, (0, 0)) == gui.ClientToScreen(parent, (5, 18))
        assert dll.media_key(c.VK_RIGHT)
        wait(1)
        assert position() > at + 3
        assert dll.media_key(c.VK_SPACE)
        wait(3, 'Playing')
        at = position()
        wait(.6)
        assert position() > at + .3
        assert dll.media_key(c.VK_LEFT)
        wait(1)
        assert position() < at - 2
        dll.media_close()
        assert not gui.IsWindow(child) and not status()
        if url.startswith('http://127.0.0.1:'):
            assert dll.media_open(parent, r, url.replace('test.mp4', 'audio.m4a'))
            assert 'AAC' in wait(3, 'Playing')
            wait(3, 'End')
            assert position() >= 1
            assert dll.media_key(c.VK_SPACE)
            wait(.4)
            assert .1 < position() < .9
            dll.media_close()
        assert dll.media_open(parent, r, url)
        dll.media_close()  # close with open pending
        wait(.2)
    finally:
        dll.media_close()
        gui.DestroyWindow(parent)


class Fixture(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        audio = self.path == '/audio.m4a'
        data = self.server.audio if audio else self.server.data
        req = self.headers.get('Range', '')
        m = re.fullmatch(r'bytes=(\d+)-(\d*)', req)
        lo = int(m[1]) if m else 0
        hi = min(len(data)-1, int(m[2])) if m and m[2] else len(data)-1
        self.send_response(206 if m else 200)
        if m:
            self.send_header('Content-Range', f'bytes {lo}-{hi}/{len(data)}')
        self.send_header('Accept-Ranges', 'bytes')
        self.send_header('Content-Type', 'audio/mp4' if audio else 'video/mp4')
        self.send_header('Content-Length', str(hi-lo+1))
        self.end_headers()
        if self.command == 'GET':
            try:
                self.wfile.write(data[lo:hi+1])
            except ConnectionError:
                pass

    do_HEAD = do_GET


def run(folder, url):
    startup = proc.STARTUPINFO()
    startup.lpDesktop = 'BrisaMedia' + uuid.uuid4().hex
    desktop = service.CreateDesktop(startup.lpDesktop, 0, c.GENERIC_ALL, None)
    args = [sys.executable, '-B', Path(__file__).resolve(), '--worker', startup.lpDesktop, folder, url]
    try:
        process, thread, _, _ = proc.CreateProcess(sys.executable, subprocess.list2cmdline(args), None,
                                                  None, False, c.CREATE_NO_WINDOW, None, str(folder), startup)
        thread.Close()
        try:
            if win32event.WaitForSingleObject(process, 35000) != win32event.WAIT_OBJECT_0:
                proc.TerminateProcess(process, 1)
                raise TimeoutError('media worker')
            print((folder / 'log.txt').read_text(encoding='utf8'))
            code = proc.GetExitCodeProcess(process)
            assert code == 0, hex(code)
        finally:
            process.Close()
    finally:
        desktop.CloseDesktop()


def main(folder):
    subprocess.run(['gcc', '-std=c11', '-Os', '-Wall', '-Wextra', '-Werror', '-DUNICODE', '-D_UNICODE',
                    '-D_WIN32_WINNT=0x0A00', '-DBRISA_MEDIA_TEST_MUTED',
                    *(['-DBRISA_TEST_NV12'] if os.getenv('BRISA_TEST_NV12') == '1' else []),
                    '-shared', '-s', 'media.c', '-o', folder / 'media.dll',
                    '-lole32', '-luser32', '-lgdi32', '-lmfuuid'], check=True,
                   cwd=Path(__file__).resolve().parents[1])
    if len(sys.argv) > 1:
        run(folder, sys.argv[1])
        return
    import imageio_ffmpeg
    mp4 = folder / 'test.mp4'
    audio = folder / 'audio.m4a'
    subprocess.run([imageio_ffmpeg.get_ffmpeg_exe(), '-loglevel', 'error', '-f', 'lavfi', '-i',
                    'testsrc2=size=640x360:rate=24,drawbox=0:0:64:32:red:fill,drawbox=0:328:64:32:blue:fill',
                    '-f', 'lavfi', '-i', 'anullsrc=r=48000:cl=stereo',
                    '-t', '16', '-movflags', '+faststart', '-c:v', 'libx264', '-preset', 'veryfast',
                    '-g', '24', '-threads', '2', '-c:a', 'aac', mp4], check=True)
    subprocess.run([imageio_ffmpeg.get_ffmpeg_exe(), '-loglevel', 'error', '-i', mp4, '-vn', '-t', '1.2',
                    '-c:a', 'copy', '-movflags', '+faststart', audio], check=True)
    with http.server.ThreadingHTTPServer(('127.0.0.1', 0), Fixture) as server:
        server.data = mp4.read_bytes()
        server.audio = audio.read_bytes()
        threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            run(folder, f'http://127.0.0.1:{server.server_port}/test.mp4')
        finally:
            server.shutdown()


if __name__ == '__main__':
    if sys.argv[1:2] == ['--worker']:
        sys.stdout = sys.stderr = (Path(sys.argv[3]) / 'log.txt').open('w', encoding='utf8', buffering=1)
        faulthandler.enable()
        worker(sys.argv[2], Path(sys.argv[3]), sys.argv[4])
    else:
        with tempfile.TemporaryDirectory(prefix='BrisaMedia-') as tmp:
            main(Path(tmp))
