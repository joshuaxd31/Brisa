#ifndef BRISA_METER_H
#define BRISA_METER_H

#include <windows.h>

void meter_start(const WCHAR *csv_path);
void meter_stop(void);
/* Starts visible in light mode. Hiding the panel never stops CSV capture. */
void meter_display(BOOL visible, BOOL dark);
/* Optional background sampling, independent of the panel and CSV. */
void meter_monitor(BOOL enabled);
BOOL meter_recording(void);
/* On success, path receives the full name of the CSV opened or closed. */
BOOL meter_toggle(WCHAR path[MAX_PATH]);
void meter_draw(HDC dc, RECT rect, HFONT font);
/* 0 startup, 1 download, 2 layout, 3 reading or video, 4 error, 5 shutdown. */
void meter_phase(int phase, int images);
void meter_job(HANDLE resolver_job);

#endif
