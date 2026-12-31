#ifndef BRISA_MEDIA_H
#define BRISA_MEDIA_H

#include <windows.h>

/* One player, on the parent's UI thread. TRUE means the asynchronous open
   started. Pass a public HTTP(S) media URL; poll media_status for errors.
   Call media_resize from WM_SIZE and media_close before leaving the page. */
BOOL media_open(HWND parent, RECT content, const WCHAR *url);
struct IStream;
BOOL media_stream(HWND parent, RECT content, struct IStream *source);
/* Save the ready player's position in ms and pause state before closing.
   Restore immediately after a successful media_open or media_stream. */
BOOL media_snapshot(LONGLONG *position, BOOL *paused);
void media_resume_at(LONGLONG position, BOOL paused);
void media_resize(RECT content);
void media_close(void);
/* Forward unmodified keys outside edit controls. Space: play/pause, Left/Right:
   -/+5 s, Home: restart, Down/Up: -/+5%, M: mute (also while opening). */
BOOL media_key(UINT vk);
void media_status(WCHAR *buf, int cap);

#endif
