#pragma once
#include "doc.h"
#include "resources.h"
#include "stream.h"
#include "feed.h"

#define WM_RESULT (WM_APP+17)
enum { LOAD_DATA=-3 };

typedef struct {
    LONG generation;
    int index, max_w, max_h, css_width;
    int status;
    Doc *doc;
    Feed *feed;
    Resources resources;
    Script *script;
    Stream *stream;
    BOOL media, verification, recall;
    char *form;
    char *data;
    size_t data_size;
    WCHAR mime[128];
    WCHAR *origin;
    Photo image;
    WCHAR url[URL_CAP], error[224];
} Result;

BOOL loader_init(HWND hwnd);
LONG loader_image(const WCHAR *url, const WCHAR *origin, int index, int max_w, int max_h);
LONG loader_page(const WCHAR *url,const WCHAR *origin,const char *form,BOOL recall,int css_width);
LONG loader_more(const WCHAR *url,Feed *feed);
LONG loader_data(const WCHAR *url,const WCHAR *origin,const char *form);
void loader_cancel(void);
void loader_free(Result *r);
void loader_stop(void);
void stream_close(Stream *s);
const WCHAR *stream_failure(Stream *s);
void stream_counts(Stream *s,LONG *video,LONG *audio,LONG64 *bytes);
