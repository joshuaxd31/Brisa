#pragma once
#include <windows.h>

typedef struct Script Script;
/* Only startup borrows the file map. The UI receives a completed VM. */
enum { SCRIPT_FILES=6, SCRIPT_BYTES=768*1024, IMPORT_BYTES=8192,
       SCRIPT_HTML=512*1024, SCRIPT_APP=1152*1024, SCRIPT_TEXT=16384 };
typedef struct {
    WCHAR *request, *base;
    char *name, *source;
    unsigned slot, offset;
} ScriptFile;
typedef struct ScriptModules ScriptModules;
struct ScriptModules {
    const ScriptFile *(*lookup)(const ScriptModules *,const char *from,const char *name);
    WCHAR *base;
    unsigned count;
    ScriptFile file[SCRIPT_FILES];
    /* An oversized self-contained page can borrow one UTF-8 script body.
       Offsets refer to the original response, not to the compact DOM input. */
    unsigned inline_at, inline_len;
};
int script_imports(const char *source,int len,char names[IMPORT_BYTES]);

/* Borrowed UTF-8. External input: one classic source, or a table of
   [NUL, src ordinal (1..127), non-NUL UTF-8] records from resources.c.
   On NULL keep the original document. */
Script *script_open(const char *html,int len,const char *external,int extlen);
/* The document URL is a read-only input to the VM, independent of <base>. */
Script *script_open_at(const char *html,int len,const char *external,int extlen,const WCHAR *url,const ScriptModules *modules);
/* Borrowed UTF-8, NUL terminated; valid until the next operation. */
const char *script_html(Script *s,int *len);
/* Release the snapshot once copied into Doc. Keep event handlers alive. */
void script_consumed(Script *s);
/* Pass the ASCII data-brisa-click value or the element id. Reparse only on TRUE. */
BOOL script_click(Script *s,const char *id);
BOOL script_dblclick(Script *s,const char *id);
/* Commit one explicit edit to a standalone text control. */
BOOL script_input(Script *s,const char *id,const WCHAR *value);
/* Borrowed until response or VM shutdown. Non-NULL body means encoded POST. */
const WCHAR *script_request(const Script *s);
const char *script_body(const Script *s);
BOOL script_response(Script *s,int status,const char *data,size_t size,const WCHAR *url,const WCHAR *mime);
BOOL script_scroll(Script *s,int pos,int height,int extent,int width);
enum { SCRIPT_BOXES=128 };
typedef struct { int id,first,end; RECT bounds; } ScriptBox;
typedef struct {
    int pos,height,extent,width,scale,count;
    BOOL scrolled,dark;
    const ScriptBox *boxes;
} ScriptView;
BOOL script_view(Script *s,const ScriptView *view);
/* Consume one vertical scroll request, in CSS pixels. -1 means none. */
int script_take_scroll(Script *s);
BOOL script_tick(Script *s);
BOOL script_active(const Script *s);
UINT script_delay(Script *s);
void script_free(Script *s);
