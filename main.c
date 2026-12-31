#include "loader.h"
#include "pages.h"
#include "text.h"
#include "meter.h"
#include "script.h"
#include "media.h"
#include "chrome.h"
#include <windowsx.h>
#include <uxtheme.h>
#include <stdlib.h>
#include <wchar.h>

enum { METER_TICK=1, LOAD_TICK, SIZE_TICK, HINT_TICK, JS_TICK, MEDIA_TICK, SAVE_TICK, DATA_FAILED };
enum { START, FETCHING, LAYOUT, READY, ERROR_PAGE };
enum { NORMAL, FIND, FORM, EDIT_VALUE };
enum { CACHE_BYTES=1536*1024, CACHE_COUNT=18 };
static Tabs tabs;
static Tab *tab;
static Chrome chrome;
/* Only parsed video IDs, titles and a continuation cursor survive Back or a
   tab switch. No bitmap, document, script, network handle or active player. */
typedef struct { unsigned id; Feed *feed; } Batch;
static Batch recent[3];
static unsigned serial;
static void resize(void);
static void command(int id);
static struct {
    HWND win, edit, multiline, buttons[7];
    HBRUSH dark_edit;
    WNDPROC edit_proc;
    HFONT ui,small;
    RECT page, meter;
    int dpi,width,height,wheel,pressed_tab;
    BOOL double_click;
    int phase,mode,field,hover,pressed,match,scroll,restore,status;
    LONG generation;
    Type type;
    WCHAR url[URL_CAP],error[256],hint[URL_CAP];
    Doc *doc;
    Batch batch;
    BOOL more_failed,alt,shift,chord,loading_data,scroll_event,layout_event;
    int empty_batches;
    Script *script;
    char input_id[32];
    Stream *stream;
    BOOL playing,ime;
    char *css;
    int css_len,css_width;
    HDC canvas;
    HBITMAP bitmap;
    HGDIOBJ original;
    int painted_y, canvas_rows;
    BOOL valid;
} app;

static const char welcome[]=
    "<title>Home</title><h1>Brisa</h1>"
    "<p>Type a search or an address and press <b>Enter</b>.</p>"
    "<p><a href='https://www.youtube.com/'>YouTube</a> · "
    "<a href='https://en.wikipedia.org/wiki/Main_Page'>Wikipedia</a> · "
    "<a href='https://news.ycombinator.com/'>Hacker News</a> · "
    "<a href='https://www.rfc-editor.org/'>RFC Editor</a></p>"
    "<hr><p><b>Alt+Shift</b>  Menu   ·   <b>Ctrl+L</b>  Address   ·   <b>Ctrl+F</b>  Find on page</p>"
    "<p><b>Ctrl+T</b>  New tab   ·   <b>Ctrl+Tab</b>  Next tab   ·   <b>Ctrl+Shift+T</b>  Reopen tab</p>"
    "<p>Middle-click a link to open it in the background. Inactive tabs reload when selected.</p>"
    "<hr><p>Try <b>youtube big buck bunny</b>, paste a video link or open "
    "<a href='https://www.youtube.com/watch?v=aqz-KE-bpKQ'>Big Buck Bunny (360p)</a>.</p>"
    "<p>Space pauses playback. Use the arrow keys to seek or adjust volume. Press M to mute.</p>"
    "<p><small>Brisa 2.1 · Experimental · Partial JavaScript and CSS support · YouTube requires yt-dlp.</small></p>";

static int px(int v) { return MulDiv(v,app.dpi,96); }
static void dirty(void) { if (tabs.lock && tabs.restore) SetTimer(app.win,SAVE_TICK,1250,NULL); }
static void strip_changed(void) {
    RECT r={0,px(40),app.width,px(70)};
    if (tabs.count>1) InvalidateRect(app.win,&r,FALSE);
}
static int view(void) { return max(1,app.page.bottom-app.page.top); }
static int limit(void) { return app.doc?max(0,app.doc->height-view()):0; }
static void invalidate(void) { app.valid=FALSE; InvalidateRect(app.win,&app.page,FALSE); }
static void release_canvas(void) {
    if (!app.canvas) return;
    SelectObject(app.canvas,app.original);
    DeleteObject(app.bitmap); DeleteDC(app.canvas);
    app.canvas=NULL; app.valid=FALSE; app.canvas_rows=0;
}
static void show_hint(const WCHAR *msg) {
    KillTimer(app.win,HINT_TICK);
    lstrcpynW(app.hint,msg,URL_CAP);
    RECT strip=app.page;
    strip.top=strip.bottom-px(24);
    InvalidateRect(app.win,&strip,FALSE);
    if (*msg && !app.hover) SetTimer(app.win,HINT_TICK,4500,NULL);
}
static void title(const WCHAR *str) {
    WCHAR name[256];
    lstrcpynW(name,str,244);
    wcscat(name,L" - Brisa");
    SetWindowTextW(app.win,name);
}
static void phase(int id) {
    app.phase=id;
    int n=0;
    if (app.doc) for (int i=0;i<app.doc->np;i++) n+=app.doc->pics[i].image.pixels!=NULL;
    meter_phase(id,n);
}
static void save_position(void) {
    /* An error page reached via Back must not replace the saved position on F5. */
    Entry *e=tab->items+tab->at;
    if (app.doc && app.phase!=ERROR_PAGE && !app.doc->verification) e->scroll=app.scroll;
    if (app.playing) {
        LONGLONG pos; BOOL paused;
        if (media_snapshot(&pos,&paused)) { e->position=pos; e->paused=paused; }
    }
}
static void save_session(void) {
    KillTimer(app.win,SAVE_TICK);
    if (!tabs.lock) return;
    save_position();
    if (!tabs_store(&tabs)) show_hint(L"Could not save tabs and settings. Check the profile folder.");
}
static void history_buttons(void) {
    EnableWindow(app.buttons[0],tab->at>0);
    EnableWindow(app.buttons[1],tab->at+1<tab->count);
}

static void edit_mode(int mode,BOOL focus) {
    if (app.multiline && IsWindowVisible(app.multiline)) {
        ShowWindow(app.multiline,SW_HIDE);
        SetWindowTextW(app.multiline,L"");
        EnableWindow(app.edit,TRUE);
    }
    app.mode=mode;
    SetWindowTextW(app.buttons[4],mode==NORMAL?L"Go":mode==EDIT_VALUE?L"Apply":L"Search");
    SetWindowTextW(app.edit,mode==NORMAL?app.url:mode==FIND?tab->find:L"");
    if (focus) {
        if (!app.ime) ImmAssociateContextEx(app.edit,NULL,0);
        SetFocus(app.edit);
        SendMessageW(app.edit,EM_SETSEL,0,-1);
    } else SetFocus(app.win);
    show_hint(mode==FIND?L"Find on page  ·  Enter: next  ·  Esc: close":
              mode==EDIT_VALUE?L"Edit page text  ·  Enter: apply  ·  Esc: cancel":
              mode==FORM?L"Search this site  ·  Enter: submit  ·  Esc: cancel":L"");
}
static void clear_hover(void) {
    if (app.hover) {
        app.hover=0;
        show_hint(L"");
        invalidate();
    }
}
static void set_scroll(int pos) {
    if (app.more_failed && pos>=limit() && pos>=app.scroll) {
        app.more_failed=FALSE; app.empty_batches=0; SetTimer(app.win,LOAD_TICK,55,NULL);
    }
    pos=max(0,min(limit(),pos));
    if (app.valid && pos==app.scroll) return;
    if (pos!=app.scroll) { dirty(); app.scroll_event=app.script!=NULL; }
    app.scroll=pos;
    SCROLLINFO si={.cbSize=sizeof si,.fMask=SIF_RANGE|SIF_PAGE|SIF_POS|SIF_DISABLENOSCROLL,
        .nMin=0,.nMax=app.doc?max(0,app.doc->height-1):0,.nPage=(UINT)view(),.nPos=app.scroll};
    SetScrollInfo(app.win,SB_VERT,&si,TRUE);
    clear_hover();
    InvalidateRect(app.win,&app.page,FALSE);
    if (app.phase==READY) SetTimer(app.win,LOAD_TICK,55,NULL);
}
static void reflow(BOOL keep_position) {
    if (!app.doc || app.width<1) return;
    int old=limit(), pos=app.scroll;
    HDC dc=GetDC(app.win);
    layout(app.doc,&app.type,dc,app.width);
    app.layout_event=app.script!=NULL;
    app.valid=FALSE;
    ReleaseDC(app.win,dc);
    if (keep_position) set_scroll(old?MulDiv(pos,limit(),old):0);
}
static void zoom(int delta) {
    int z=delta?max(60,min(200,tab->zoom+delta)):100;
    if (tab->zoom==z) return;
    tab->zoom=z; dirty();
    type_free(&app.type);
    app.type.scale=MulDiv(app.dpi,z,100);
    reflow(TRUE);
}

/* Keep only images near the viewport. Select by visibility and area so the
   first article photo is not stalled behind a line of tiny icons. */
static int distance_to_view(const Picture *q) {
    return max(0,max(app.scroll-q->y-q->box_h,q->y-app.scroll-view()));
}
/* A typed picture source can exceed the decoder limits. Try its ordinary
   img once through the same URL checks and visible-image budget. */
static void image_failed(Picture *q) {
    if (!q->fallback) q->failed=TRUE;
    else { q->src=q->fallback; q->fallback=0; }
}
static void schedule(void) {
    Doc *d=app.doc;
    if (app.phase!=READY || !d) return;
    if (!app.generation && script_request(app.script)) {
        app.generation=app.doc->verification?0:loader_data(script_request(app.script),app.url,script_body(app.script));
        app.loading_data=app.generation!=0;
        if (!app.loading_data) SetTimer(app.win,DATA_FAILED,16,NULL);
        return;
    }
    if (!app.generation && app.batch.feed && !app.more_failed && feed_has_more(app.batch.feed) &&
        limit()-app.scroll<=view() && (app.scroll || !limit())) {
        app.generation=loader_more(app.url,app.batch.feed);
        if (app.generation) return;
        app.more_failed=TRUE;
        show_hint(L"Could not load more videos. Scroll down to retry.");
    }
    if (!d->np) return;
    int best=-1,rank=INT_MAX,count=0,bytes=0,tiles=0;
    for (int i=0;i<d->np;i++) {
        Picture *q=d->pics+i;
        if (!q->src || !q->box_w) continue;
        int dist=distance_to_view(q);
        if (dist>view()*2 && q->image.pixels) photo_free(&q->image);
        if (q->image.pixels) { bytes+=(q->image.w*q->image.h*4+4095)&~4095; count++; continue; }
        if (q->failed || dist>0) continue;
        if (q->tile) ++tiles;
        int score=q->box_w<px(48)?1:0;
        if (score<rank) { rank=score; best=i; }
    }
    int w=0,h=0,needed=0;
    if (best>=0) {
        w=min(d->pics[best].box_w,580); h=min(d->pics[best].box_h,400);
        needed=(w*h*4+4095)&~4095;
    }
    /* Reserve room before the next decode. Evict only non-visible images. */
    while (count+(best>=0)>CACHE_COUNT || bytes+needed>CACHE_BYTES) {
        int furthest=0,which=-1;
        for (int i=0;i<d->np;i++) {
            Picture *q=d->pics+i;
            if (q->src && q->image.pixels && distance_to_view(q)>furthest) {
                furthest=distance_to_view(q); which=i;
            }
        }
        if (which<0) break;
        Photo *pic=&d->pics[which].image;
        bytes-=(pic->w*pic->h*4+4095)&~4095;
        photo_free(pic); count--;
    }
    phase(READY);
    if (best<0 || app.generation || count>=CACHE_COUNT) return;
    Picture *q=d->pics+best;
    /* Share the remaining space between visible gallery cells. Giving the
       first few pictures the full cache can leave the final row blank. */
    int budget=CACHE_BYTES-bytes;
    if (q->tile && tiles>1) budget/=min(tiles,CACHE_COUNT-count);
    while (needed>budget && w>1 && h>1) {
        if (q->tile) { w=max(1,w*7/8); h=max(1,h*7/8); }
        else { w=(w+1)/2; h=(h+1)/2; }
        needed=(w*h*4+4095)&~4095;
    }
    if (bytes+needed>CACHE_BYTES) return;
    WCHAR url[URL_CAP],scratch[URL_CAP];
    if (url_join(d->base,doc_string(d,q->src,scratch),url) &&
        (_wcsnicmp(app.url,L"https://",8) || !_wcsnicmp(url,L"https://",8))) {
        app.generation=loader_image(url,app.url,best,w,h);
    }
    if (!app.generation) {
        image_failed(q);
        SetTimer(app.win,LOAD_TICK,20,NULL);
    }
}
static int hex(WCHAR c) {
    if (c>='0' && c<='9') return c-'0';
    c|=32;
    return (c>='a' && c<='f')?c-'a'+10:-1;
}
static int target_y(void) {
    Doc *d=app.doc;
    const WCHAR *hash=wcschr(app.url,L'#');
    if (app.restore>=0) return app.restore;
    if (hash && *++hash) {
        int y=doc_anchor(d,hash);
        if (y<0) {
            char utf8[URL_CAP*3]; WCHAR id[URL_CAP];
            int n=WideCharToMultiByte(CP_UTF8,0,hash,-1,utf8,sizeof utf8,NULL,NULL);
            int used=0;
            for (int i=0;i<n;i++) {
                if (utf8[i]=='%' && i+2<n && hex(utf8[i+1])>=0 && hex(utf8[i+2])>=0) {
                    utf8[used++]=(char)(hex(utf8[i+1])*16+hex(utf8[i+2])); i+=2;
                } else utf8[used++]=utf8[i];
            }
            if (used && MultiByteToWideChar(CP_UTF8,0,utf8,used,id,URL_CAP)) y=doc_anchor(d,id);
        }
        if (y>=0) return y;
    }
    return d->main_at>0 && d->main_at<d->nn?max(0,doc_node(d,d->main_at)->y-px(8)):0;
}
static void failed(const WCHAR *msg) {
    lstrcpynW(app.error,msg && *msg?msg:L"Could not open this page.",256);
    phase(ERROR_PAGE); title(L"Error"); set_scroll(0);
}
static void display(Doc *d,int state) {
    app.doc=d;
    if (!d) { failed(L"Out of memory."); return; }
    if (state==READY && app.status>=400 && !d->verification) state=ERROR_PAGE;
    phase(LAYOUT);
    reflow(FALSE);
    title(d->title[0]?d->title:app.url);
    lstrcpynW(tab->label,d->title,ARRAYSIZE(tab->label));
    strip_changed();
    phase(state);
    set_scroll(target_y());
    schedule();
}
static BOOL same_page(const WCHAR *a,const WCHAR *b) {
    size_t n=wcscspn(a,L"#");
    return n==wcscspn(b,L"#") && !wcsncmp(a,b,n);
}
static void reset_content(void) {
    app.status=0;
    KillTimer(app.win,DATA_FAILED); app.loading_data=app.scroll_event=app.layout_event=FALSE;
    KillTimer(app.win,LOAD_TICK); KillTimer(app.win,JS_TICK); KillTimer(app.win,MEDIA_TICK);
    KillTimer(app.win,SIZE_TICK);
    if (app.playing) { app.playing=FALSE; media_close(); }
    stream_close(app.stream); app.stream=NULL;
    script_free(app.script); app.script=NULL;
    free(app.css); app.css=NULL; app.css_len=0;
    doc_free(app.doc); app.doc=NULL; app.valid=FALSE;
    if (app.batch.feed) {
        feed_free(recent[ARRAYSIZE(recent)-1].feed);
        memmove(recent+1,recent,sizeof recent-sizeof recent[0]);
        recent[0]=app.batch; app.batch=(Batch){0};
    }
    app.more_failed=FALSE; app.empty_batches=0;
}

static void media_title(void) {
    WCHAR text[168]={0},name[240];
    media_status(text,168);
    if (app.stream) {
        const WCHAR *error=stream_failure(app.stream);
        if (error) { reset_content(); failed(error); return; }
        LONG v=0,a=0; LONG64 bytes=0; stream_counts(app.stream,&v,&a,&bytes);
        swprintf(name,240,L"YouTube · %ls · V %ld A %ld · %lld KiB",text,v,a,bytes/1024);
        title(name);
    } else title(text);
}

static void arm_script(void) {
    KillTimer(app.win,JS_TICK);
    script_consumed(app.script);
    int pos=script_take_scroll(app.script);
    if (pos>=0 && app.doc && !app.doc->verification && app.phase==READY)
        set_scroll(MulDiv(pos,app.type.scale,96));
    /* The parser has copied the last snapshot. Idle pages need neither
       another serialized document nor the stylesheet for future mutations. */
    if (!script_active(app.script)) {
        script_free(app.script); app.script=NULL;
        free(app.css); app.css=NULL; app.css_len=0;
        return;
    }
    UINT delay=script_delay(app.script);
    if (delay) SetTimer(app.win,JS_TICK,delay,NULL);
    if (app.doc && !app.generation && script_request(app.script)) schedule();
}
static void changed_dom(void) {
    Doc *old=app.doc;
    int len; const char *html=script_html(app.script,&len);
    if (!old || !html) return;
    Doc *d=document_snapshot(html,len,app.url,app.css,app.css_len,app.css_width);
    if (!d) return;
    d->verification|=old->verification;
    /* A result carries a picture index in the old DOM. Never attach it to
       a different element. Transfer already decoded images by source. */
    if (!wcscmp(d->base,old->base)) {
        WCHAR original[URL_CAP],candidate[URL_CAP];
        for (int i=0;i<old->np;i++) {
            Picture *p=old->pics+i;
            if (!p->image.pixels || !p->src) continue;
            const WCHAR *src=doc_string(old,p->src,original);
            for (int j=0;j<d->np;j++) {
                Picture *q=d->pics+j;
                if (!q->image.pixels && q->src && !wcscmp(src,doc_string(d,q->src,candidate))) {
                    q->image=p->image; p->image=(Photo){0}; break;
                }
            }
        }
    }
    /* A data promise belongs to the VM, not an image index. A timer may
       repaint the document while the same request is still in flight. */
    if (!app.loading_data) { loader_cancel(); app.generation=0; }
    /* Async components can repaint between Find and the next WM_PAINT. Keep
       the hit if its text survived; never reuse an index in a different DOM. */
    app.match=app.mode==FIND && app.match>=0 ?
        doc_find_range(d,tab->find,min(app.match,d->nn)-1,1,&d->match_end):-1;
    app.pressed=app.field=-1; app.hover=0;
    if (app.mode==FORM) edit_mode(NORMAL,FALSE);
    else show_hint(L"");
    app.restore=app.scroll; doc_free(old);
    display(d,READY);
}
static BOOL deliver_view(void) {
    if ((!app.scroll_event && !app.layout_event) || !app.script || !app.doc) return FALSE;
    int scale=app.type.scale, height=MulDiv(view(),96,scale);
    ScriptView v={.pos=MulDiv(app.scroll,96,scale),.height=height,.extent=height+MulDiv(limit(),96,scale),
        .width=MulDiv(app.width,96,scale),.scale=scale,.count=app.doc->nboxes,.boxes=app.doc->boxes,
        .dark=tabs.dark,.scrolled=app.scroll_event};
    app.scroll_event=app.layout_event=FALSE;
    BOOL replaced=script_view(app.script,&v);
    if (replaced) changed_dom();
    arm_script();
    return replaced;
}
static BOOL recall_feed(void) {
    unsigned id=tab->items[tab->at].batch;
    if (!id) return FALSE;
    for (size_t i=0;i<ARRAYSIZE(recent);i++) if (recent[i].id==id) {
        Doc *d=feed_document(recent[i].feed,app.url);
        if (!d) return FALSE;
        app.batch=recent[i]; recent[i]=(Batch){0};
        display(d,READY); return TRUE;
    }
    return FALSE;
}
static void clear_draft(void);
/* history_index: -1 new navigation, otherwise destination in the back list. */
static void navigate_request(const WCHAR *url,int history_index,BOOL force,const WCHAR *origin,const char *form) {
    WCHAR next[URL_CAP];
    lstrcpynW(next,url,URL_CAP);
    if (next[0] && !url_valid(next)) { show_hint(L"Invalid address."); return; }
    BOOL moving=history_index!=tab->at;
    if (moving) clear_draft();
    save_position();
    if (!tab_visit(tab,next,history_index)) { show_hint(L"Could not save this address."); return; }
    history_buttons(); dirty();
    app.restore=tab->items[tab->at].scroll;
    BOOL fragment=!force && app.doc && *next && same_page(app.url,next);
    wcscpy(app.url,next);
    app.match=app.pressed=app.field=-1;
    app.hover=0;
    app.wheel=0;
    edit_mode(NORMAL,FALSE);
    if (fragment) { app.valid=FALSE; set_scroll(target_y()); return; }
    if (moving) tab->label[0]=0;
    strip_changed();
    loader_cancel();
    app.generation=0;
    reset_content();
    if (*next && recall_feed()) return;
    if (!*next) {
        display(document(welcome,sizeof welcome-1,CP_UTF8,L"https://es.wikipedia.org/",FALSE),START);
        if (app.ime) edit_mode(NORMAL,TRUE);
    } else {
        title(L"Loading..."); phase(FETCHING); set_scroll(0);
        app.generation=loader_page(next,origin,form,!force,MulDiv(app.width,96,app.type.scale));
        if (!app.generation) failed(L"Could not start the download.");
    }
}
static void navigate(const WCHAR *url,int history_index,BOOL force) {
    navigate_request(url,history_index,force,NULL,NULL);
}
static void restore_draft(void);
static void append_results(Result *r) {
    Doc *old=app.doc,*d=r->doc;
    Feed *before=app.batch.feed;
    if (!old || !before) return;
    if (!d || !r->feed) {
        app.more_failed=TRUE;
        show_hint(L"Could not load more videos. Scroll down at the end to retry.");
        schedule(); return;
    }
    /* Keep the same thumbnail at the same screen pixel if old rows were
       evicted. The user may have scrolled back while the POST was pending. */
    int removed=feed_dropped(r->feed)-feed_dropped(before);
    if (removed<0 || (removed && removed>=old->np) || old->np!=feed_count(before) || d->np!=feed_count(r->feed)) {
        app.more_failed=TRUE; show_hint(L"Could not update this list. Press F5 to reload."); return;
    }
    if (removed && app.scroll<old->pics[removed].y) { schedule(); return; }
    for (int i=removed;i<old->np && i-removed<d->np;i++) {
        if (strcmp(feed_id(before,i),feed_id(r->feed,i-removed))) continue;
        d->pics[i-removed].image=old->pics[i].image; old->pics[i].image=(Photo){0};
    }
    int anchor=removed?old->pics[removed].y:0,scroll=app.scroll;
    app.empty_batches=(d->np==old->np && !removed)?app.empty_batches+1:0;
    app.doc=d; r->doc=NULL;
    app.batch.feed=r->feed; r->feed=NULL;
    feed_free(before); doc_free(old);
    app.match=app.pressed=-1; app.hover=0; show_hint(L"");
    if (app.mode==FORM) {
        app.field=-1;
        for (int i=0;i<d->nn;i++) if (doc_node(d,i)->kind==FIELD) { app.field=i; break; }
        if (app.field<0) edit_mode(NORMAL,FALSE);
    }
    reflow(FALSE);
    set_scroll(removed?scroll+d->pics[0].y-anchor:scroll);
    /* A continuation can contain only shelves, ads or duplicates. Don't let
       a series of empty responses keep the worker busy indefinitely. */
    if (app.empty_batches>=3 && feed_has_more(app.batch.feed)) {
        app.more_failed=TRUE; show_hint(L"No new videos in this batch. Scroll down to continue.");
    }
    phase(READY); schedule(); dirty();
}
static void data_ready(Result *r) {
    app.loading_data=FALSE;
    KillTimer(app.win,DATA_FAILED);
    if (script_response(app.script,r?r->status:0,r?r->data:NULL,r?r->data_size:0,
                        r?r->url:NULL,r?r->mime:NULL)) changed_dom();
    arm_script(); schedule();
}
static void completed(Result *r) {
    if (!r || !app.generation || r->generation!=app.generation) { loader_free(r); return; }
    app.generation=0;
    if (r->index==LOAD_DATA) data_ready(r);
    else if (r->index==-2) append_results(r);
    else if (r->index==-1) {
        app.status=r->status;
        wcscpy(app.url,r->url);
        tab_visit(tab,app.url,tab->at); dirty();
        if (app.mode==NORMAL && GetFocus()!=app.edit) SetWindowTextW(app.edit,app.url);
        if (r->script) {
            app.script=r->script; r->script=NULL;
            app.css_width=r->css_width;
            app.css=r->resources.css; app.css_len=r->resources.css_len; r->resources.css=NULL;
        }
        if (r->media) {
            release_canvas();
            app.stream=r->stream; r->stream=NULL;
            app.playing=app.stream?media_stream(app.win,app.page,(struct IStream *)app.stream):media_open(app.win,app.page,app.url);
            if (app.playing) {
                Entry *e=tab->items+tab->at;
                if (e->position>=0 || e->paused) media_resume_at(max(0,e->position),e->paused);
                wcscpy(tab->label,app.stream?L"YouTube · Video":L"Media"); strip_changed();
                phase(READY); SetTimer(app.win,MEDIA_TICK,500,NULL); media_title();
                if (GetFocus()!=app.edit) SetFocus(app.win);
            } else {
                stream_close(app.stream); app.stream=NULL;
                failed(L"Could not start the Windows media player.");
            }
        } else if (!r->doc) failed(r->error);
        else {
            r->doc->verification|=r->verification;
            if (r->doc->verification && !r->form) reddit_offer(r->doc,r->url);
            if (r->doc->verification || app.status>=400) app.restore=0;
            if (r->feed) {
                if (!++serial) ++serial;
                tab->items[tab->at].batch=serial;
                app.batch=(Batch){serial,r->feed}; r->feed=NULL;
            }
            display(r->doc,READY); r->doc=NULL;
            if (app.script) arm_script();
            if (app.doc->verification && !app.doc->empty_shell && !app.doc->ncontrols && !app.script)
                show_hint(L"Browser verification  ·  No interactive control was rendered.");
            else if (app.phase==ERROR_PAGE) {
                WCHAR info[64];
                swprintf(info,ARRAYSIZE(info),L"HTTP %d  ·  Server error page",app.status);
                show_hint(info);
            }
        }
        restore_draft();
    } else if (app.doc && r->index>=0 && r->index<app.doc->np) {
        Picture *q=&app.doc->pics[r->index];
        q->image=r->image; r->image=(Photo){0};
        if (!q->image.pixels) image_failed(q);
        schedule();
        if (!distance_to_view(q)) invalidate();
    }
    loader_free(r);
}
static void find(int dir) {
    if (!app.doc || !tab->find[0]) return;
    app.valid=FALSE;
    app.match=doc_find_range(app.doc,tab->find,app.match<0?(dir<0?0:-1):app.match,dir,&app.doc->match_end);
    if (app.match>=0) {
        set_scroll(doc_node(app.doc,app.match)->y-px(48));
        /* While Find is open, changed_dom() can revalidate the match.
           Deliver the jump before painting a result that may be clicked. */
        if (app.mode==FIND && app.scroll_event) deliver_view();
        if (app.match<0) { show_hint(L"No matches."); invalidate(); return; }
        show_hint(L"F3: next  ·  Shift+F3: previous  ·  Esc: close");
    } else { show_hint(L"No matches."); invalidate(); }
}
static BOOL form_url(WCHAR *url,const WCHAR *input) {
    if (!app.doc || app.field<0 || app.field>=app.doc->nn) return FALSE;
    Doc *d=app.doc;
    const Node *n=doc_node(d,app.field);
    WCHAR scratch[URL_CAP];
    if (n->kind!=FIELD || n->value<=0 || !url_join(d->base,doc_string(d,n->link,scratch),url)) return FALSE;
    int len=(int)wcscspn(url,L"?#");
    if (len>=URL_CAP-3) return FALSE;
    url[len++]=L'?';
    if (!encode_query(doc_string(d,n->value,scratch),url+len,URL_CAP-len)) return FALSE;
    len=lstrlenW(url);
    if (len>=URL_CAP-2) return FALSE;
    url[len++]=L'=';
    return encode_query(input,url+len,URL_CAP-len);
}
static void submit(void) {
    WCHAR input[URL_CAP],url[URL_CAP];
    HWND editor=app.multiline && IsWindowVisible(app.multiline)?app.multiline:app.edit;
    if (editor!=app.edit) {
        int n=GetWindowTextLengthW(editor);
        if (n>=2*SCRIPT_TEXT) { show_hint(L"Text is too long to apply."); return; }
        WCHAR *lines=malloc((n+1)*sizeof *lines);
        if (!lines) { show_hint(L"Could not read the editor."); return; }
        n=GetWindowTextW(editor,lines,n+1);
        int used=0;
        for (int i=0;i<n;i++) if (lines[i]!='\r' || lines[i+1]!='\n') lines[used++]=lines[i];
        lines[used]=0;
        if (used>=SCRIPT_TEXT) { free(lines); show_hint(L"Text is too long to apply."); return; }
        edit_mode(NORMAL,FALSE);
        if (script_input(app.script,app.input_id,lines)) changed_dom();
        free(lines);
        arm_script();
        return;
    }
    GetWindowTextW(editor,input,URL_CAP);
    if (app.mode==EDIT_VALUE) {
        edit_mode(NORMAL,FALSE);
        if (script_input(app.script,app.input_id,input)) changed_dom();
        arm_script();
        return;
    }
    if (app.mode==FIND) {
        if (wcscmp(input,tab->find)) app.match=-1;
        lstrcpynW(tab->find,input,160);
        find(1); return;
    }
    if (!input[0]) return;
    if (app.mode==FORM?form_url(url,input):address_url(input,url)) navigate(url,-1,TRUE);
    else show_hint(L"Invalid address or search too long.");
}
static void clear_draft(void) {
    free(tab->draft); tab->draft=NULL;
    free(tab->form); tab->form=NULL;
}
static void suspend_tab(void) {
    save_position();
    WCHAR input[URL_CAP],form[URL_CAP];
    GetWindowTextW(app.edit,input,URL_CAP);
    /* A reloaded page gets a fresh VM and unrelated node IDs. */
    if (app.mode!=EDIT_VALUE && (app.mode!=NORMAL || wcscmp(input,app.url))) {
        clear_draft();
        tab->draft=_wcsdup(input); tab->mode=app.mode;
        if (app.mode==FORM && form_url(form,L"")) tab->form=_wcsdup(form);
    }
    loader_cancel(); app.generation=0; reset_content();
}
static void restore_draft(void) {
    if (!tab->draft) return;
    WCHAR input[URL_CAP]; GetWindowTextW(app.edit,input,URL_CAP);
    if (app.mode==NORMAL && !wcscmp(input,app.url)) {
        int mode=tab->mode;
        if (mode==FORM) {
            /* A fresh response can reorder or remove fields. Only restore
               to a form with exactly the same action and input name. */
            mode=NORMAL;
            if (app.doc && tab->form) for (int i=0;i<app.doc->nn;i++) {
                if (doc_node(app.doc,i)->kind!=FIELD) continue;
                WCHAR action[URL_CAP]; app.field=i;
                if (form_url(action,L"") && !wcscmp(tab->form,action)) { mode=FORM; break; }
            }
        }
        edit_mode(mode,TRUE); SetWindowTextW(app.edit,tab->draft);
        SendMessageW(app.edit,EM_SETSEL,(WPARAM)-1,-1);
    }
    clear_draft();
}
static void activate(int index) {
    if (index<0 || index>=tabs.count || tab==tabs.open[index]) return;
    if (tab) suspend_tab();
    tabs.selected=index; tab=tabs.open[index];
    int scale=MulDiv(app.dpi,tab->zoom,100);
    if (scale!=app.type.scale) { type_free(&app.type); app.type.scale=scale; app.type.dark=tabs.dark; }
    if (app.page.top!=px(tabs.count>1?70:40)) resize();
    navigate(tab->items[tab->at].url,tab->at,TRUE);
    if (tab->mode!=FORM || app.phase!=FETCHING) restore_draft();
}
static void open_tab(const WCHAR *url,BOOL background) {
    if (!tab_append(&tabs,url)) {
        show_hint(tabs.count==TAB_LIMIT?L"Tab limit reached (128). Close a tab first.":L"Could not create a tab.");
        return;
    }
    if (!background) activate(tabs.count-1);
    else {
        if (tabs.count==2) resize();
        strip_changed(); dirty();
    }
}
static void close_tab(int index) {
    if (index<0 || index>=tabs.count) return;
    /* Create the replacement first so allocation failure never loses a tab. */
    if (tabs.count==1 && !tab_append(&tabs,L"")) return;
    if (tab==tabs.open[index]) { suspend_tab(); tab=NULL; }
    tab_remove(&tabs,index);
    if (!tab) activate(tabs.selected);
    else if (tabs.count==1) resize();
    strip_changed(); dirty();
}
static void link_tab(int index,BOOL background) {
    if (!app.doc || index<0 || index>=app.doc->nn) return;
    const Node *n=doc_node(app.doc,index);
    WCHAR url[URL_CAP],scratch[URL_CAP];
    if (!n->link || n->kind==FIELD || doc_control(app.doc,n->link)) return;
    const WCHAR *link=doc_string(app.doc,n->link,scratch);
    if (wcsncmp(link,L"brisa-click:",12) && url_join(app.doc->base,link,url) && url_valid(url)) open_tab(url,background);
}
static void send_form(Doc *d,Control *c) {
    WCHAR url[URL_CAP],origin[URL_CAP];
    char body[FORM_LIMIT+1];
    wcscpy(origin,app.url);
    const WCHAR *error=doc_submit(d,c,origin,url,body);
    if (error) show_hint(error);
    else navigate_request(url,-1,TRUE,origin,c->post?body:NULL);
    SecureZeroMemory(body,sizeof body);
}
static void position_multiline(void) {
    MoveWindow(app.multiline,px(8),app.page.top+px(6),max(1,app.width-px(16)),
               max(1,min(px(154),view()-px(52))),TRUE);
}
/* Create a single Windows editor on demand. The document and its history
   never own an HWND. Windows edits CRLF; the DOM exposes LF. */
static void edit_lines(const Doc *d,int offset) {
    if (!app.multiline) {
        app.multiline=CreateWindowExW(WS_EX_CLIENTEDGE,L"EDIT",NULL,
            WS_CHILD|WS_VSCROLL|ES_MULTILINE|ES_AUTOVSCROLL|ES_WANTRETURN,
            0,0,0,0,app.win,NULL,NULL,NULL);
        if (!app.multiline) { show_hint(L"Could not open the editor."); return; }
        SendMessageW(app.multiline,WM_SETFONT,(WPARAM)app.ui,FALSE);
        SendMessageW(app.multiline,EM_SETLIMITTEXT,2*SCRIPT_TEXT-1,0);
        if (!app.ime) ImmAssociateContextEx(app.multiline,NULL,0);
    }
    WCHAR *lines=malloc(3*SCRIPT_TEXT*sizeof *lines);
    if (!lines) { show_hint(L"Could not open the editor."); return; }
    const WCHAR *value=doc_textarea(d,offset,lines+2*SCRIPT_TEXT);
    int used=0;
    for (;*value;value++) {
        if (*value=='\n' && (!used || lines[used-1]!='\r')) lines[used++]='\r';
        lines[used++]=*value;
    }
    lines[used]=0;
    edit_mode(EDIT_VALUE,FALSE);
    SetWindowTextW(app.edit,app.url);
    EnableWindow(app.edit,FALSE);
    position_multiline();
    SetWindowTextW(app.multiline,lines);
    free(lines);
    ShowWindow(app.multiline,SW_SHOW);
    SetFocus(app.multiline);
    SendMessageW(app.multiline,EM_SETSEL,0,-1);
    show_hint(L"Enter: new line  ·  Ctrl+Enter: apply  ·  Esc: cancel");
}
static void follow(int idx,BOOL twice) {
    Doc *d=app.doc;
    if (!d || idx<0 || idx>=d->nn) return;
    const Node *n=doc_node(d,idx);
    WCHAR scratch[URL_CAP];
    if (n->kind==FIELD) {
        if (n->value>0) { app.field=idx; edit_mode(FORM,TRUE); return; }
        if (!script_active(app.script) || !WideCharToMultiByte(CP_UTF8,0,doc_string(d,n->link,scratch),-1,
                                                              app.input_id,sizeof app.input_id,NULL,NULL)) return;
        int value=-n->value;
        if (n->count) { edit_lines(d,value); return; }
        edit_mode(EDIT_VALUE,TRUE);
        if (value) {
            SetWindowTextW(app.edit,doc_string(d,value,scratch));
            SendMessageW(app.edit,EM_SETSEL,0,-1);
        }
        return;
    }
    const WCHAR *link=doc_string(d,n->link,scratch);
    Control *c=doc_control(d,n->link);
    if (c && c->disabled) { show_hint(L"This control is unavailable."); return; }
    if (c && c->kind==CONTROL_SUBMIT) { send_form(d,c); return; }
    if (c && c->kind==CONTROL_CHECK && wcsncmp(link,L"brisa-click:",12)) {
        c->checked=!c->checked; show_hint(L""); invalidate(); return;
    }
    if (n->link && !wcsncmp(link,L"brisa-click:",12)) {
        char id[513];
        if (!app.script) { show_hint(L"This control requires an unsupported JavaScript feature."); return; }
        if (!WideCharToMultiByte(CP_UTF8,0,link+12,-1,id,sizeof id,NULL,NULL)) return;
        /* A click may beat the coalesced viewport timer. A replacement DOM
           can reuse the old target's ID, so cancel the stale activation. */
        if (deliver_view() || !app.script) return;
        if (twice?script_dblclick(app.script,id):script_click(app.script,id)) changed_dom();
        arm_script();
        return;
    }
    WCHAR url[URL_CAP];
    if (n->link && url_join(d->base,link,url)) navigate(url,-1,FALSE);
    else show_hint(L"Only HTTP and HTTPS links are supported.");
}
static void theme(void) {
    app.type.dark=tabs.dark;
    meter_display(!tabs.hide_meter,tabs.dark);
    if (tabs.hide_meter) KillTimer(app.win,METER_TICK);
    else SetTimer(app.win,METER_TICK,200,NULL);
    if (tabs.dark && !app.dark_edit) app.dark_edit=CreateSolidBrush(RGB(27,29,31));
    app.valid=FALSE;
    RedrawWindow(app.win,NULL,NULL,RDW_INVALIDATE|RDW_ALLCHILDREN|RDW_FRAME);
}
static void recording(void) {
    WCHAR path[MAX_PATH],msg[MAX_PATH+40];
    if (meter_toggle(path)) {
        wcscpy(msg,meter_recording()?L"Recording to ":L"Recording saved to ");
        wcscat(msg,path); show_hint(msg);
    } else show_hint(L"Could not open or close the CSV. Check folder permissions.");
}
static void command(int id) {
    if (id==MENU_BUTTON) {
        chrome_menu(&chrome,!IsWindowVisible(chrome.popup),app.doc!=NULL); return;
    }
    chrome_menu(&chrome,FALSE,FALSE);
    if (id>=TAB_CLOSE && id<TAB_CLOSE+TAB_LIMIT) { close_tab(id-TAB_CLOSE); return; }
    if (id>=TAB_SELECT && id<TAB_SELECT+TAB_LIMIT) { activate(id-TAB_SELECT); return; }
    switch (id) {
    case ADDRESS: edit_mode(NORMAL,TRUE); break;
    case BACK: if (tab->at>0) navigate(tab->items[tab->at-1].url,tab->at-1,FALSE); break;
    case NEXT: if (tab->at+1<tab->count) navigate(tab->items[tab->at+1].url,tab->at+1,FALSE); break;
    case RELOAD:
        tab->items[tab->at].batch=0;
        navigate(app.url,tab->at,TRUE); break;
    case HOME: navigate(L"",-1,FALSE); break;
    case GO: submit(); break;
    case NEW_TAB: open_tab(L"",FALSE); break;
    case CLOSE_TAB: close_tab(tabs.selected); break;
    case UNDO_TAB: if (tab_reopen(&tabs)) activate(tabs.count-1); break;
    case NEXT_TAB: activate((tabs.selected+1)%tabs.count); break;
    case PREV_TAB: activate((tabs.selected+tabs.count-1)%tabs.count); break;
    case THEME: tabs.dark=!tabs.dark; theme(); save_session();
        if (app.script) { app.layout_event=TRUE; SetTimer(app.win,LOAD_TICK,55,NULL); }
        break;
    case RAM: tabs.hide_meter=!tabs.hide_meter; theme(); resize(); save_session(); break;
    case RESTORE_TABS: if (tabs.lock) { tabs.restore=!tabs.restore; save_session(); } break;
    case SEARCH_PAGE: if (app.doc) edit_mode(FIND,TRUE); break;
    case ZOOM_IN: zoom(10); break;
    case ZOOM_OUT: zoom(-10); break;
    case ZOOM_RESET: zoom(0); break;
    case RECORD: recording(); break;
    }
}
static BOOL key(UINT code,BOOL edit) {
    BOOL ctrl=GetKeyState(VK_CONTROL)<0, alt=GetKeyState(VK_MENU)<0,shift=GetKeyState(VK_SHIFT)<0;
    if (chrome_key(&chrome,code)) return TRUE;
    if (code==VK_SHIFT || code==VK_MENU || code==VK_CONTROL) return FALSE;
    chrome_menu(&chrome,FALSE,FALSE);
    if (ctrl && code=='T') command(shift?UNDO_TAB:NEW_TAB);
    else if (ctrl && code=='W') command(CLOSE_TAB);
    else if (ctrl && code==VK_TAB) command(shift?PREV_TAB:NEXT_TAB);
    else if (ctrl && code>='1' && code<='9') activate(code=='9'?tabs.count-1:(int)code-'1');
    else if (ctrl && code==VK_NEXT) command(NEXT_TAB);
    else if (ctrl && code==VK_PRIOR) command(PREV_TAB);
    else if (ctrl && (code=='L' || code=='K')) edit_mode(NORMAL,TRUE);
    else if (ctrl && code=='F' && app.doc) edit_mode(FIND,TRUE);
    else if (ctrl && code=='A' && edit) SendMessageW(GetFocus()==app.multiline?app.multiline:app.edit,EM_SETSEL,0,-1);
    else if (ctrl && (code==VK_OEM_PLUS || code==VK_ADD)) zoom(10);
    else if (ctrl && (code==VK_OEM_MINUS || code==VK_SUBTRACT)) zoom(-10);
    else if (ctrl && code=='0') zoom(0);
    else if (alt && code==VK_LEFT) command(BACK);
    else if (alt && code==VK_RIGHT) command(NEXT);
    else if (alt && code==VK_HOME) command(HOME);
    else if (code==VK_F5 || (ctrl && code=='R')) command(RELOAD);
    else if (code==VK_F9) recording();
    else if (code==VK_F3) { if (!tab->find[0]) edit_mode(FIND,TRUE); else find(shift?-1:1); }
    else if (code==VK_ESCAPE) {
        if (app.phase==FETCHING && !edit) {
            loader_cancel(); app.generation=0; failed(L"Loading canceled.");
        }
        app.match=-1; edit_mode(NORMAL,FALSE); invalidate();
    } else if (code==VK_RETURN && edit) submit();
    else if (edit) return FALSE;
    else if (app.playing) return media_key(code);
    else if (code==VK_NEXT || code==VK_SPACE) set_scroll(app.scroll+max(1,view()-px(45)));
    else if (code==VK_PRIOR) set_scroll(app.scroll-max(1,view()-px(45)));
    else if (code==VK_HOME) set_scroll(0);
    else if (code==VK_END) set_scroll(limit());
    else if (code==VK_UP || code==VK_DOWN) set_scroll(app.scroll+px(code==VK_UP?-40:40));
    else return FALSE;
    return TRUE;
}
static LRESULT CALLBACK edit_proc(HWND hwnd,UINT msg,WPARAM w,LPARAM l) {
    static BOOL first_click;
    if ((msg==WM_KEYDOWN||msg==WM_SYSKEYDOWN) && key((UINT)w,TRUE)) return 0;
    if (msg==WM_CHAR && (w==VK_RETURN || w==VK_ESCAPE || w==1 || w==6 || w==12 || w==18 || w==20 || w==23 || w==9)) return 0;
    if (msg==WM_LBUTTONDOWN) {
        first_click=GetFocus()!=hwnd && app.mode==NORMAL;
        if (first_click && !app.ime) ImmAssociateContextEx(hwnd,NULL,0);
    } else if (msg==WM_LBUTTONUP && first_click) {
        first_click=FALSE;
        LRESULT ret=CallWindowProcW(app.edit_proc,hwnd,msg,w,l);
        /* One click replaces the previous URL. Keep drag selections intact. */
        DWORD sel=(DWORD)SendMessageW(hwnd,EM_GETSEL,0,0);
        if (LOWORD(sel)==HIWORD(sel)) SendMessageW(hwnd,EM_SETSEL,0,-1);
        return ret;
    }
    return CallWindowProcW(app.edit_proc,hwnd,msg,w,l);
}

static void fonts(void) {
    HFONT old=app.ui;
    if (app.small) DeleteObject(app.small);
    app.ui=CreateFontW(-px(15),0,0,0,400,0,0,0,DEFAULT_CHARSET,0,0,CLEARTYPE_QUALITY,0,L"Segoe UI");
    app.small=CreateFontW(-px(12),0,0,0,400,0,0,0,DEFAULT_CHARSET,0,0,CLEARTYPE_QUALITY,0,L"Segoe UI");
    for (int i=0;i<7;i++) SendMessageW(app.buttons[i],WM_SETFONT,(WPARAM)app.ui,TRUE);
    SendMessageW(app.edit,WM_SETFONT,(WPARAM)app.ui,TRUE);
    if (app.multiline) SendMessageW(app.multiline,WM_SETFONT,(WPARAM)app.ui,TRUE);
    if (old) DeleteObject(old);
    type_free(&app.type);
    app.type.scale=MulDiv(app.dpi,tab->zoom,100);
    app.type.dark=tabs.dark;
}
static void resize(void) {
    release_canvas();
    RECT r; GetClientRect(app.win,&r);
    app.width=r.right; app.height=r.bottom;
    chrome_size(&chrome,app.dpi,app.ui,app.small,app.width,app.height);
    int top=px(tabs.count>1?70:40),bottom=max(top,r.bottom-(tabs.hide_meter?0:px(44)));
    app.page=(RECT){0,top,r.right,bottom};
    app.meter=(RECT){0,bottom,r.right,r.bottom};
    for (int i=0;i<4;i++) MoveWindow(app.buttons[i],px(5+36*i),px(5),px(i==3?54:34),px(30),TRUE);
    MoveWindow(app.buttons[4],r.right-px(159),px(5),px(59),px(30),TRUE);
    MoveWindow(app.buttons[5],r.right-px(61),px(5),px(56),px(30),TRUE);
    MoveWindow(app.buttons[6],r.right-px(97),px(5),px(33),px(30),TRUE);
    MoveWindow(app.edit,px(172),px(7),max(1,r.right-px(336)),px(27),TRUE);
    if (app.multiline && IsWindowVisible(app.multiline)) position_multiline();
    if (app.doc) SetTimer(app.win,SIZE_TICK,65,NULL);
    if (app.playing) media_resize(app.page);
    InvalidateRect(app.win,NULL,FALSE);
}
/* For very large windows or a failed full-size allocation, reuse a small
   band. Paint both the background and the text before copying each band. */
#ifndef BRISA_CANVAS_PIXELS
#define BRISA_CANVAS_PIXELS 10000000
#endif
static void create_canvas(HDC dc,int w,int h) {
    if (w<=0 || h<=0) return;
    HDC mem=CreateCompatibleDC(dc);
    if (!mem) return;
    int rows=(long long)w*h<=BRISA_CANVAS_PIXELS?h:min(128,h);
    for (;;) {
        HBITMAP bmp=CreateCompatibleBitmap(dc,w,rows);
        if (bmp) {
            HGDIOBJ old=SelectObject(mem,bmp);
            if (old) {
                app.canvas=mem; app.bitmap=bmp; app.original=old; app.canvas_rows=rows;
                return;
            }
            DeleteObject(bmp);
        }
        if (rows<=16) break;
        rows=min(128,rows/2);
    }
    DeleteDC(mem);
}
/* A wheel movement reuses the overlapping rows of a full-size canvas. */
static void paint_document(HDC dc) {
    int w=app.width,h=view();
    if (!app.canvas) create_canvas(dc,w,h);
    if (!app.canvas) {
        draw_page(app.doc,&app.type,dc,app.page,app.scroll,app.hover,app.match); return;
    }
    if (app.canvas_rows<h) {
        RECT clip;
        GetClipBox(dc,&clip);
        int bottom=min(h,clip.bottom-app.page.top);
        for (int y=max(0,clip.top-app.page.top);y<bottom;y+=app.canvas_rows) {
            RECT band={0,0,w,min(app.canvas_rows,bottom-y)};
            draw_page(app.doc,&app.type,app.canvas,band,app.scroll+y,app.hover,app.match);
            if (!BitBlt(dc,0,app.page.top+y,w,band.bottom,app.canvas,0,0,SRCCOPY)) {
                draw_page(app.doc,&app.type,dc,app.page,app.scroll,app.hover,app.match);
                break;
            }
        }
        return;
    }
    RECT r={0,0,w,h};
    int delta=app.scroll-app.painted_y;
    if (!app.valid || delta) {
        int saved=SaveDC(app.canvas);
        if (saved && app.valid && abs(delta)<h &&
            BitBlt(app.canvas,0,max(0,-delta),w,h-abs(delta),app.canvas,0,max(0,delta),SRCCOPY)) {
            IntersectClipRect(app.canvas,0,delta>0?h-delta:0,w,delta>0?h:-delta);
        }
        draw_page(app.doc,&app.type,app.canvas,r,app.scroll,app.hover,app.match);
        if (saved) RestoreDC(app.canvas,saved);
        app.valid=TRUE; app.painted_y=app.scroll;
    }
    if (!BitBlt(dc,0,app.page.top,w,h,app.canvas,0,0,SRCCOPY))
        draw_page(app.doc,&app.type,dc,app.page,app.scroll,app.hover,app.match);
}
static void paint(HDC dc) {
    RECT clip; GetClipBox(dc,&clip);
    RECT hint=app.page;
    hint.top=hint.bottom-px(24);
    BOOL show=app.hint[0] && clip.top<hint.bottom && clip.bottom>hint.top;
    if (clip.top<app.page.top) {
        RECT bar={0,0,app.width,app.page.top};
        chrome_bar(&chrome,dc,bar);
    }
    if (!app.playing && clip.bottom>app.page.top && clip.top<app.page.bottom) {
        /* A hovered link covers the bottom strip. Never flash the moving
           page through it before redrawing the destination text. */
        int saved=show?SaveDC(dc):0;
        if (saved) ExcludeClipRect(dc,hint.left,hint.top,hint.right,hint.bottom);
        if (app.doc) paint_document(dc);
        else {
            RECT area=app.page;
            FillRect(dc,&area,tabs.dark?app.dark_edit:GetStockObject(WHITE_BRUSH));
            InflateRect(&area,-px(24),-px(20));
            SetBkMode(dc,TRANSPARENT); SelectObject(dc,app.ui);
            SetTextColor(dc,app.phase==ERROR_PAGE?(tabs.dark?RGB(255,168,139):RGB(152,52,23)):
                                                 (tabs.dark?RGB(215,223,228):RGB(39,70,85)));
            DrawTextW(dc,app.phase==ERROR_PAGE?app.error:L"Loading...",-1,&area,DT_NOPREFIX|DT_WORDBREAK);
        }
        if (saved) RestoreDC(dc,saved);
    }
    if (!tabs.hide_meter && clip.bottom>app.meter.top) meter_draw(dc,app.meter,app.small);
    if (show) {
        SetDCBrushColor(dc,RGB(22,29,34)); FillRect(dc,&hint,GetStockObject(DC_BRUSH));
        hint.left+=px(10); hint.right-=px(5);
        SetTextColor(dc,RGB(217,238,240)); SelectObject(dc,app.small); SetBkMode(dc,TRANSPARENT);
        DrawTextW(dc,app.hint,-1,&hint,DT_VCENTER|DT_SINGLELINE|DT_NOPREFIX|DT_END_ELLIPSIS);
    }
}
static int hit(LPARAM l) {
    int y=GET_Y_LPARAM(l);
    return app.doc && y>=app.page.top && y<app.page.bottom?
        hit_test(app.doc,GET_X_LPARAM(l),y-app.page.top+app.scroll):-1;
}
static void hover(LPARAM l) {
    int idx=hit(l);
    int link=idx<0?0:doc_node(app.doc,idx)->link;
    if (link!=app.hover) {
        app.hover=link;
        WCHAR ref[URL_CAP],scratch[URL_CAP];
        Control *control=link?doc_control(app.doc,link):NULL;
        if (idx>=0 && doc_node(app.doc,idx)->kind==FIELD && doc_node(app.doc,idx)->value<=0)
            show_hint(L"Edit text on this page");
        else if (control && control->disabled) show_hint(L"This control is unavailable.");
        else if (control && control->kind==CONTROL_CHECK) show_hint(control->required?L"Required checkbox":L"Checkbox");
        else {
            int target=control?control->action:link;
            show_hint(target>0 && url_join(app.doc->base,doc_string(app.doc,target,scratch),ref)?ref:L"");
        }
        invalidate();
        if (link) {
            TRACKMOUSEEVENT event={sizeof event,TME_LEAVE,app.win,0};
            TrackMouseEvent(&event);
        }
    }
    SetCursor(LoadCursorW(NULL,link?IDC_HAND:IDC_ARROW));
}
static LRESULT CALLBACK window(HWND hwnd,UINT msg,WPARAM w,LPARAM l) {
    switch (msg) {
    case WM_CREATE: {
        app.win=hwnd;
        app.dpi=GetDpiForWindow(hwnd);
        if (!chrome_init(&chrome,hwnd,&tabs)) return -1;
        const WCHAR *labels[]={L"<",L">",L"F5",L"Home",L"Go",L"Menu",L"+"};
        for (int i=0;i<7;i++) {
            app.buttons[i]=CreateWindowW(L"BUTTON",labels[i],WS_CHILD|WS_VISIBLE|BS_OWNERDRAW,
                0,0,0,0,hwnd,(HMENU)(INT_PTR)(i<5?BACK+i:MENU_BUTTON+i-5),NULL,NULL);
            if (!app.buttons[i]) return -1;
        }
        app.edit=CreateWindowExW(WS_EX_CLIENTEDGE,L"EDIT",NULL,WS_CHILD|WS_VISIBLE|ES_AUTOHSCROLL,
            0,0,0,0,hwnd,(HMENU)(INT_PTR)ADDRESS,NULL,NULL);
        if (!app.edit) return -1;
        app.edit_proc=(WNDPROC)SetWindowLongPtrW(app.edit,GWLP_WNDPROC,(LONG_PTR)edit_proc);
        SendMessageW(app.edit,EM_SETLIMITTEXT,URL_CAP-1,0);
        SendMessageW(app.edit,EM_SETMARGINS,EC_LEFTMARGIN|EC_RIGHTMARGIN,MAKELPARAM(5,5));
        fonts(); resize(); theme();
        return loader_init(hwnd)?0:-1;
    }
    case WM_GETMINMAXINFO:
        ((MINMAXINFO *)l)->ptMinTrackSize=(POINT){px(540),px(280)}; return 0;
    case WM_SIZE: if (w!=SIZE_MINIMIZED && app.edit) resize(); return 0;
    case WM_DPICHANGED: {
        app.dpi=LOWORD(w); fonts(); RECT *r=(RECT *)l;
        SetWindowPos(hwnd,NULL,r->left,r->top,r->right-r->left,r->bottom-r->top,SWP_NOZORDER|SWP_NOACTIVATE);
        resize(); return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_CTLCOLOREDIT:
        if (tabs.dark && app.dark_edit) {
            SetTextColor((HDC)w,RGB(231,233,235)); SetBkColor((HDC)w,RGB(27,29,31)); return (LRESULT)app.dark_edit;
        }
        break;
    case WM_DRAWITEM: chrome_button(&chrome,(DRAWITEMSTRUCT *)l); return TRUE;
    case WM_ACTIVATE:
        if (LOWORD(w)==WA_INACTIVE) {
            app.alt=app.shift=app.chord=FALSE;
            chrome_menu(&chrome,FALSE,FALSE);
        }
        break;
    case WM_PAINT: {
        PAINTSTRUCT ps; HDC dc=BeginPaint(hwnd,&ps); paint(dc); EndPaint(hwnd,&ps); return 0;
    }
    case WM_PRINTCLIENT: paint((HDC)w); return 0;
    case WM_RESULT: completed((Result *)l); return 0;
    case WM_APP+43: return app.status; /* Last main-document HTTP status, excluding images. */
    case WM_APP+44: return app.doc ? (app.doc->verification?2:app.doc->empty_shell) :
                             (app.phase==ERROR_PAGE && wcsstr(app.error,L"browser verification")?2:0);
    case WM_APP+45: return app.doc && app.doc->recalled;
    case WM_TIMER:
        if (w==METER_TICK && !tabs.hide_meter) InvalidateRect(hwnd,&app.meter,FALSE);
        else if (w==SAVE_TICK) save_session();
        else if (w==LOAD_TICK) {
            KillTimer(hwnd,w);
            deliver_view();
            schedule();
        }
        else if (w==DATA_FAILED) {
            KillTimer(hwnd,w);
            if (!app.generation && script_request(app.script)) data_ready(NULL);
        }
        else if (w==SIZE_TICK) { KillTimer(hwnd,w); reflow(TRUE); }
        else if (w==HINT_TICK) show_hint(L"");
        else if (w==MEDIA_TICK && app.playing) media_title();
        else if (w==JS_TICK && app.script) {
            if (script_tick(app.script)) changed_dom();
            arm_script();
        }
        return 0;
    case WM_COMMAND:
        if (!HIWORD(w)) {
            if (l && GetFocus()==(HWND)l) SetFocus(hwnd);
            command(LOWORD(w));
        }
        return 0;
    case WM_CHAR: case WM_PASTE:
        if (app.phase==READY && app.mode==NORMAL && app.doc && !wcscmp(app.url,L"https://www.youtube.com/") &&
            (msg==WM_PASTE || w==22 || (w>32 && w!=127))) {
            for (int i=0;i<app.doc->nn;i++) if (doc_node(app.doc,i)->kind==FIELD) {
                follow(i,FALSE);
                return SendMessageW(app.edit,msg,w,l);
            }
        }
        /* Keep Windows text services lazy until the first keystroke on Home.
           WM_CHAR 22 is Ctrl+V. Let the real EDIT handle Unicode and paste. */
        if (app.phase==START && app.mode==NORMAL &&
            (msg==WM_PASTE || w==22 || (w>=32 && w!=127))) {
            if (GetFocus()!=app.edit) edit_mode(NORMAL,TRUE);
            return SendMessageW(app.edit,msg,w,l);
        }
        break;
    case WM_KEYDOWN:
        if (app.phase==START && app.mode==NORMAL && w==VK_INSERT && GetKeyState(VK_SHIFT)<0) {
            edit_mode(NORMAL,TRUE);
            return SendMessageW(app.edit,WM_PASTE,0,0);
        }
        if (key((UINT)w,FALSE)) return 0;
        break;
    case WM_SYSKEYDOWN: if (key((UINT)w,FALSE)) return 0; break;
    case WM_XBUTTONUP: command(HIWORD(w)==XBUTTON1?BACK:NEXT); return TRUE;
    case WM_MBUTTONUP: {
        int id=chrome_tab(&chrome,GET_X_LPARAM(l),GET_Y_LPARAM(l),TRUE);
        if (id) command(id); else link_tab(hit(l),TRUE);
        return 0;
    }
    case WM_LBUTTONDBLCLK: case WM_LBUTTONDOWN:
        app.double_click=msg==WM_LBUTTONDBLCLK;
        if (IsWindowVisible(chrome.popup)) { chrome_menu(&chrome,FALSE,FALSE); app.pressed=-1; return 0; }
        app.pressed_tab=chrome_tab(&chrome,GET_X_LPARAM(l),GET_Y_LPARAM(l),FALSE);
        if (app.pressed_tab) return 0;
        if (app.mode==FORM || app.mode==EDIT_VALUE) edit_mode(NORMAL,FALSE);
        SetFocus(hwnd); app.pressed=hit(l); return 0;
    case WM_LBUTTONUP: {
        if (app.pressed_tab) {
            int id=app.pressed_tab; app.pressed_tab=0;
            if (chrome_tab(&chrome,GET_X_LPARAM(l),GET_Y_LPARAM(l),FALSE)==id) command(id);
            return 0;
        }
        int target=hit(l);
        if (target>=0 && target==app.pressed) {
            if (w&MK_CONTROL) link_tab(target,!(w&MK_SHIFT)); else follow(target,app.double_click);
        }
        app.pressed=-1; return 0;
    }
    case WM_MOUSELEAVE: clear_hover(); return 0;
    case WM_MOUSEMOVE: hover(l); return 0;
    case WM_MOUSEWHEEL: {
        int z=GET_WHEEL_DELTA_WPARAM(w);
        POINT point={GET_X_LPARAM(l),GET_Y_LPARAM(l)};
        if (l && tabs.count>1 && ScreenToClient(hwnd,&point) && point.y>=px(40) && point.y<px(70)) {
            command(z>0?PREV_TAB:NEXT_TAB); return 0;
        }
        if (LOWORD(w)&MK_CONTROL) { zoom(z>0?10:-10); return 0; }
        app.wheel+=z*px(78);
        set_scroll(app.scroll-app.wheel/WHEEL_DELTA); app.wheel%=WHEEL_DELTA;
        return 0;
    }
    case WM_VSCROLL: {
        SCROLLINFO si={.cbSize=sizeof si,.fMask=SIF_TRACKPOS};
        GetScrollInfo(hwnd,SB_VERT,&si);
        switch (LOWORD(w)) {
        case SB_TOP: set_scroll(0); break;
        case SB_BOTTOM: set_scroll(limit()); break;
        case SB_LINEUP: case SB_LINEDOWN: set_scroll(app.scroll+px(LOWORD(w)==SB_LINEUP?-36:36)); break;
        case SB_PAGEUP: case SB_PAGEDOWN: set_scroll(app.scroll+(LOWORD(w)==SB_PAGEUP?-view():view())); break;
        case SB_THUMBTRACK: case SB_THUMBPOSITION: set_scroll(si.nTrackPos); break;
        }
        return 0;
    }
    case WM_ENDSESSION: if (w) save_session(); return 0;
    case WM_DESTROY:
        save_session();
        meter_phase(5,0); /* Keep shutdown in the peak, out of reading statistics. */
        reset_content(); loader_stop(); release_canvas();
        for (size_t i=0;i<ARRAYSIZE(recent);i++) feed_free(recent[i].feed);
        tabs_free(&tabs); DeleteObject(app.dark_edit);
        type_free(&app.type); DeleteObject(app.ui); DeleteObject(app.small);
        PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(hwnd,msg,w,l);
}

/* Keep the shortcut local to this message queue, including child controls.
   Windows can also use Alt+Shift to select a keyboard layout. */
static BOOL shortcut(const MSG *m) {
    if (m->message==WM_LBUTTONDOWN || m->message==WM_RBUTTONDOWN || m->message==WM_MBUTTONDOWN) {
        if (m->hwnd!=chrome.popup && m->hwnd!=app.buttons[5] && m->hwnd!=app.win)
            chrome_menu(&chrome,FALSE,FALSE);
    }
    BOOL down=m->message==WM_SYSKEYDOWN || m->message==WM_KEYDOWN;
    if (!down && m->message!=WM_SYSKEYUP && m->message!=WM_KEYUP) return FALSE;
    UINT vk=(UINT)m->wParam;
    if (vk==VK_MENU || vk==VK_SHIFT) {
        if (down && !(m->lParam&(1L<<30))) {
            if (vk==VK_MENU) { app.alt=TRUE; app.shift=app.shift || GetKeyState(VK_SHIFT)<0; }
            else { app.shift=TRUE; app.alt=app.alt || GetKeyState(VK_MENU)<0 || (m->lParam&(1L<<29)); }
            if (app.alt && app.shift && !app.chord && GetKeyState(VK_CONTROL)>=0) { command(MENU_BUTTON); app.chord=TRUE; }
        }
        BOOL consumed=app.chord;
        if (!down) {
            if (vk==VK_MENU) app.alt=FALSE; else app.shift=FALSE;
            if (!app.alt && !app.shift) app.chord=FALSE;
        }
        return consumed;
    }
    if (down && app.multiline && m->hwnd==app.multiline && !IsWindowVisible(chrome.popup)) {
        if (vk==VK_RETURN && GetKeyState(VK_CONTROL)>=0) return FALSE;
        return key(vk,TRUE);
    }
    if (down && (IsWindowVisible(chrome.popup) || GetKeyState(VK_CONTROL)<0 || GetKeyState(VK_MENU)<0 ||
                 (m->hwnd!=app.win && m->hwnd!=app.edit)))
        return key(vk,m->hwnd==app.edit);
    return FALSE;
}

int wmain(int argc,WCHAR **argv) {
    const WCHAR *csv=NULL,*input=NULL,*profile=NULL;
    BOOL ime=FALSE,private_mode=GetEnvironmentVariableW(L"BRISA_PRIVATE",NULL,0)>0;
    for (int i=1;i<argc;i++) {
        if (!wcscmp(argv[i],L"--csv") && i+1<argc) csv=argv[++i];
        else if (!wcscmp(argv[i],L"--ime")) ime=TRUE;
        else if (!wcscmp(argv[i],L"--private")) private_mode=TRUE;
        else if (!wcscmp(argv[i],L"--profile") && i+1<argc) { profile=argv[++i]; private_mode=FALSE; }
        else input=argv[i];
    }
    BOOL loaded=!private_mode && tabs_load(&tabs,profile);
    WCHAR url[URL_CAP]={0};
    if (input && !address_url(input,url)) url[0]=0;
    if (!tabs.count || (*url && tabs.count<TAB_LIMIT)) {
        if (!tab_append(&tabs,url)) { tabs_free(&tabs); return 1; }
        tabs.selected=tabs.count-1;
    }
    tab=tabs.open[tabs.selected];
    meter_start(csv);
    /* Process-local only. The IME is optional for composed input; normal
       Unicode keyboard input and paste work with classic controls. */
    app.ime=ime;
    if (!ime) ImmDisableIME((DWORD)-1);
    HMODULE theme=LoadLibraryExW(L"uxtheme.dll",NULL,LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (theme) {
        union { FARPROC proc; void (WINAPI *set)(DWORD); } fn;
        fn.proc=GetProcAddress(theme,"SetThemeAppProperties");
        if (fn.set) fn.set(0);
    }
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    app.dpi=GetDpiForSystem();
    WNDCLASSW wc={.style=CS_DBLCLKS,.lpfnWndProc=window,.hInstance=GetModuleHandleW(NULL),.hCursor=LoadCursorW(NULL,IDC_ARROW),
        .hIcon=LoadIconW(NULL,IDI_APPLICATION),.lpszClassName=L"BrisaMain"};
    if (!RegisterClassW(&wc)) { tabs_free(&tabs); meter_stop(); return 1; }
    RECT work={0}; SystemParametersInfoW(SPI_GETWORKAREA,0,&work,0);
    HWND win=CreateWindowW(wc.lpszClassName,L"Home - Brisa",WS_OVERLAPPEDWINDOW|WS_CLIPCHILDREN|WS_VSCROLL,
        CW_USEDEFAULT,CW_USEDEFAULT,min(px(1040),work.right-work.left),min(px(740),work.bottom-work.top),
        NULL,NULL,wc.hInstance,NULL);
    if (!win) { tabs_free(&tabs); meter_stop(); return 2; }
    ShowWindow(win,SW_SHOWNORMAL);
    navigate(tab->items[tab->at].url,tab->at,TRUE);
    if (!private_mode && !loaded) show_hint(L"Profile busy or unreadable. This window will not save tabs or settings.");
    if (csv && !meter_recording()) show_hint(L"Could not create the requested CSV.");
    MSG m;
    while (GetMessageW(&m,NULL,0,0)>0) {
        if (shortcut(&m)) continue;
        TranslateMessage(&m); DispatchMessageW(&m);
    }
    meter_stop();
    return 0;
}
