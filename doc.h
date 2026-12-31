#pragma once
#include <windows.h>
#include <stdint.h>
#include "net.h"
#include "photo.h"
#include "script.h"

/* All offsets belong to the current page. No pointers into the HTTP body survive parsing. */
enum Kind { TEXT_RUN, GAP, ANCHOR, PICTURE, FLOAT_START, FLOAT_END, FIELD, RULE, CHECK_BOX, COLOR_BOX,
            GRID_START, GRID_END };
enum Format { STRONG=1, ITALIC=2, SMALL=4, MONO=8, HEAD=16, TITLE=32, PREFORMAT=64, UNDERLINE=128 };
enum { FONT_MIN=10, FONT_MAX=48, PAINT_LIMIT=512 };
typedef struct {
    COLORREF color, background; /* CLR_INVALID uses the reader default. */
    int size;                   /* CSS pixels, zero uses the semantic size. */
} Paint;
static inline int font_size(int format,int size) {
    return size?size:(format&TITLE)?30:(format&HEAD)?22:(format&SMALL)?13:(format&MONO)?15:17;
}
typedef struct {
    /* Pool offsets count 16-bit words within a 3 MiB arena. The largest
       value is a field name offset; TEXT_RUN uses a paint index. */
    unsigned long long text:21, link:21;
    signed long long value:22;
    int y;
    union { uint16_t count; struct { uint8_t left,right; } inset; };
    unsigned char kind, format;
} Node;

typedef struct {
    int src, alt, width, height, y, box_w, box_h;
    unsigned fallback:21, failed:1, tile:1; /* Optional img URL if a typed source fails. */
    Photo image; /* Loader converted BGRX to a top-down, DWORD-aligned BGR24 DIB. */
} Picture;

typedef struct {
    /* 65,536 nodes and at most 3,001 UTF-16 units per text node. */
    unsigned long long node:16, x:24, off:12, count:12;
    int y;
    uint16_t w, h;
} Run;
typedef struct { int top,bottom; } RunBounds;

/* Only present on pages with form controls. Store mutable state outside
   the compressed node arena; a toggle should never require layout. */
enum { CONTROL_CHECK=1, CONTROL_SUBMIT=2, CONTROL_HIDDEN=3, CONTROL_RADIO=4 };
typedef struct {
    int owner, action, name, value, link, id;
    unsigned char kind, checked, required, disabled, post;
} Control;

typedef struct {
    WCHAR title[240], base[URL_CAP];
    Node *nodes;
    WCHAR *pool;
    Picture *pics;
    Run *runs;
    RunBounds *bounds; /* Optional uncompressed index at the end of the run arena. */
    struct DocCache *cache; /* After layout, use the accessors below for reads. */
    Control *controls;
    int ncontrols;
    ScriptBox *boxes;
    int nboxes;
    int nn, used, np, nr, height, main_at, match_end;
    int node_bytes, pool_bytes, pic_bytes, run_bytes;
    BOOL limited, layout_limit, empty_shell, verification, numbered, recalled;
    COLORREF background;
    Paint paints[PAINT_LIMIT];
} Doc;

Doc *document(const char *bytes, int len, UINT cp, const WCHAR *base, BOOL plain);
/* First hidden payload of a completed streamed document, or NULL. */
const char *document_stream(const char *bytes,int len);
Doc *document_css(const char *s,int len,UINT cp,const WCHAR *base,const char *external,int extlen);
/* s must be the base of an exclusively owned VirtualAlloc reservation.
   Consumes HTML pages during parsing. Afterwards only VirtualFree(s,0,MEM_RELEASE)
   is permitted on the caller's reservation, including on failure. */
Doc *document_owned(const char *s,int len,UINT cp,const WCHAR *base,const char *external,int extlen);
/* Evaluate screen styles at load time; owned follows document_owned's contract. */
Doc *document_view(const char *s,int len,UINT cp,const WCHAR *base,const char *external,int extlen,BOOL owned,int width);
Doc *document_snapshot(const char *s,int len,const WCHAR *base,const char *external,int extlen,int width);
Doc *image_document(const WCHAR *base, Photo *img);
/* Append literal text before layout. Never parse metadata as HTML. */
BOOL doc_line(Doc *d,const WCHAR *label,int format,const WCHAR *url);
void doc_free(Doc *d);
BOOL doc_grow(void *ptr, int *capacity, int bytes, int limit);
/* Views expire at the next lookup of the same kind. Layout is single-threaded. */
const Node *doc_node(const Doc *d,int i);
const Run *doc_run(const Doc *d,int i);
BOOL doc_begin_layout(Doc *d);
void doc_end_layout(Doc *d,int index_bytes);
/* The returned UTF-16 view borrows the arena or the caller's scratch buffer. */
const WCHAR *doc_string(const Doc *d,int offset,WCHAR scratch[URL_CAP]);
const WCHAR *doc_textarea(const Doc *d,int offset,WCHAR scratch[SCRIPT_TEXT]);
int doc_anchor(const Doc *d, const WCHAR *id);
int doc_find(const Doc *d, const WCHAR *query, int after, int step);
int doc_find_range(const Doc *d,const WCHAR *query,int after,int step,int *last);
Control *doc_control(Doc *d,int link);
const WCHAR *doc_submit(Doc *d,Control *button,const WCHAR *origin,WCHAR url[URL_CAP],char data[FORM_LIMIT+1]);

typedef struct { HFONT fonts[(FONT_MAX-FONT_MIN+1)*16]; int scale; BOOL dark; } Type;
/* Release cached fonts and reset scale; keep the page theme across zoom/DPI changes. */
void type_free(Type *t);
void layout(Doc *d, Type *t, HDC dc, int width);
void draw_page(Doc *d, Type *t, HDC dc, RECT area, int scroll, int hover, int match);
int hit_test(Doc *d, int x, int y);
