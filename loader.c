#include "loader.h"
#include "text.h"
#include "meter.h"
#include "pages.h"
#include "cookies.h"
#include <objbase.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

enum { IMAGE_LIMIT = 3 * 1024 * 1024, DOC_LIMIT = 4 * 1024 * 1024 };
enum Content { UNSUPPORTED, HTML, PLAIN, IMAGE, JSON_DATA };

/* The lock protects the single command slot and the window's posting lifetime.
   Only the generation is read outside it, including by synchronous WinHTTP. */
static SRWLOCK lock = SRWLOCK_INIT;
static CONDITION_VARIABLE changed = CONDITION_VARIABLE_INIT;
static HWND destination;
static HANDLE thread;
static BOOL starting, active;
static volatile LONG generation;
static Result *pending;
static EndStream end_stream;
static ReadStream read_stream;
static StreamProblem problem_stream;
static Cookies *cookies;

void stream_close(Stream *s) { if (s) end_stream(s); }
const WCHAR *stream_failure(Stream *s) { return s && problem_stream?problem_stream(s):NULL; }
void stream_counts(Stream *s,LONG *v,LONG *a,LONG64 *bytes) { if (s) read_stream(s,v,a,bytes); }

static LONG advance(void)
{
    LONG next = InterlockedIncrement(&generation);
    return next ? next : InterlockedIncrement(&generation);
}

static BOOL current(const Result *r)
{
    return r->generation == InterlockedCompareExchange(&generation, 0, 0);
}

void loader_free(Result *r)
{
    if (!r) return;
    doc_free(r->doc);
    feed_free(r->feed);
    script_free(r->script);
    resources_free(&r->resources);
    stream_close(r->stream);
    photo_free(&r->image);
    if (r->data) VirtualFree(r->data,0,MEM_RELEASE);
    if (r->form) { SecureZeroMemory(r->form,strlen(r->form)); free(r->form); }
    free(r->origin);
    free(r);
}

static enum Content content(const WCHAR *mime)
{
    mime += wcsspn(mime, L" \t");
    size_t n = wcscspn(mime, L"; \t");
    const WCHAR *end = mime + n;
    end += wcsspn(end, L" \t");
    if (*end && *end != L';') return UNSUPPORTED;
    if (n == 9 && !_wcsnicmp(mime, L"text/html", n)) return HTML;
    if (n == 21 && !_wcsnicmp(mime, L"application/xhtml+xml", n)) return HTML;
    if (n == 10 && !_wcsnicmp(mime, L"text/plain", n)) return PLAIN;
    if (n == 16 && !_wcsnicmp(mime, L"application/json", n)) return JSON_DATA;
    if (n > 6 && !_wcsnicmp(mime, L"image/", 6)) return IMAGE;
    return UNSUPPORTED;
}

static const WCHAR *youtube_path(const WCHAR *url)
{
    if (!url_same_origin(url,L"https://www.youtube.com") && !url_same_origin(url,L"https://youtube.com") &&
        !url_same_origin(url,L"https://m.youtube.com")) return NULL;
    const WCHAR *host=url+8;
    return host+wcscspn(host,L"/?#");
}

/* Both views use a GET form and the same live search endpoint. The start
   view is Brisa's own UI; it doesn't fetch the JavaScript application. */
static const char video_form[]="<h1>YouTube</h1>"
    "<form action='https://www.youtube.com/results'><input name='search_query' placeholder='Search videos'></form>";

static BOOL youtube(const WCHAR *url,WCHAR id[12]);

static BOOL video_home(Result *r)
{
    const WCHAR *path=youtube_path(r->url);
    if (!path) return FALSE;
    size_t n=wcscspn(path,L"?#");
    BOOL home=!n || (n==1 && *path=='/') || (n==8 && !_wcsnicmp(path,L"/results",8)) ||
              (n==9 && !_wcsnicmp(path,L"/results/",9));
    if (home && path[n]=='?') {
        /* Preserve the encoded query (including '+' and '%26') across mobile
           and bare-host links. A fragment is never part of a search term. */
        for (const WCHAR *p=path+n+1;*p && *p!='#';) {
            size_t len=wcscspn(p,L"&#");
            if (len>13 && !wcsncmp(p,L"search_query=",13)) {
                static const WCHAR base[]=L"https://www.youtube.com/results";
                size_t end=wcscspn(path+n,L"#");
                if (ARRAYSIZE(base)+end>URL_CAP) {
                    wcscpy(r->error,L"Your YouTube search is too long.");
                    return TRUE;
                }
                wmemmove(r->url+ARRAYSIZE(base)-1,path+n,end);
                wmemcpy(r->url,base,ARRAYSIZE(base)-1);
                r->url[ARRAYSIZE(base)-1+end]=0;
                return FALSE;
            }
            p+=len;
            if (*p=='&') ++p;
        }
    }
    if (home) wcscpy(r->url,L"https://www.youtube.com/");
    else {
        WCHAR id[12];
        if (youtube(r->url,id) || !_wcsnicmp(path,L"/redirect?",10)) return FALSE;
    }
    char html[1024];
    int len=snprintf(html,sizeof html,"<title>YouTube · Search</title>%s%s"
        "<p>Type a video title and press <b>Enter</b>.</p>"
        "<p>On any page, type <b>youtube</b> followed by your search terms in the address bar, "
        "or paste a video link.</p>"
        "<p><small>Brisa search · Supported public videos play at 360p.</small></p>",video_form,
        home?"":"<p>Brisa can't display this section of YouTube yet. You can search for videos here.</p>");
    if (len>0 && (size_t)len<sizeof html) r->doc=document(html,len,CP_UTF8,r->url,FALSE);
    if (!r->doc) wcscpy(r->error,L"Could not open YouTube search.");
    return TRUE;
}

static BOOL youtube(const WCHAR *url,WCHAR id[12])
{
    const WCHAR *host=wcsstr(url,L"://")+3;
    const WCHAR *path=host+wcscspn(host,L"/?#");
    if (*path!='/') return FALSE;
    const WCHAR *v=NULL;
    if (url_same_origin(url,L"https://youtu.be")) v=path+1;
    else if (youtube_path(url) || url_same_origin(url,L"https://www.youtube-nocookie.com")) {
        if (!_wcsnicmp(path,L"/watch?",7)) {
            for (const WCHAR *p=path+7;*p && *p!='#';) {
                if (p[0]=='v' && p[1]=='=') { v=p+2; break; }
                p+=wcscspn(p,L"&#"); if (*p=='&') p++;
            }
        } else if (!_wcsnicmp(path,L"/shorts/",8)) v=path+8;
        else if (!_wcsnicmp(path,L"/embed/",7)) v=path+7;
        else if (!_wcsnicmp(path,L"/live/",6)) v=path+6;
    }
    if (!v || wcscspn(v,L"?&#/")!=11 || wcsspn(v,L"0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_-")!=11) return FALSE;
    wmemcpy(id,v,11); id[11]=0;
    return TRUE;
}

static BOOL play_url(Result *r)
{
    WCHAR id[12];
    if (youtube(r->url,id)) {
        static HMODULE dll;
        if (!dll) dll=LoadLibraryExW(L"brisa-stream.dll",NULL,LOAD_LIBRARY_SEARCH_APPLICATION_DIR|LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (dll) {
            union { FARPROC p; StartStream start; EndStream end; ReadStream read; StreamProblem problem; } fn;
            if (!end_stream) { fn.p=GetProcAddress(dll,"stream_end"); end_stream=fn.end; }
            if (!read_stream) { fn.p=GetProcAddress(dll,"stream_read"); read_stream=fn.read; }
            if (!problem_stream) { fn.p=GetProcAddress(dll,"stream_problem"); problem_stream=fn.problem; }
            fn.p=GetProcAddress(dll,"stream_start");
            if (fn.start && end_stream && read_stream)
                r->stream=fn.start(id,r->error,&generation,r->generation,meter_job);
        }
        r->media=r->stream!=NULL;
        if (!r->media && !r->error[0]) wcscpy(r->error,L"Could not start the YouTube module. Check brisa-stream.dll.");
        return TRUE;
    }
    const WCHAR *path=wcschr(wcsstr(r->url,L"://")+3,L'/');
    if (!path) return FALSE;
    size_t n=wcscspn(path,L"?#");
    const WCHAR *ext[]={L".mp4",L".m4v",L".mp3",L".m4a",L".wav",L".wmv",L".aac"};
    for (unsigned i=0;i<sizeof ext/sizeof *ext;i++) {
        if (n>4 && !_wcsnicmp(path+n-4,ext[i],4)) { r->media=TRUE; return TRUE; }
    }
    return FALSE;
}

static BOOL web_search(const WCHAR *url) {
    static const WCHAR prefix[]=L"https://lite.duckduckgo.com/lite/?";
    return !_wcsnicmp(url,prefix,ARRAYSIZE(prefix)-1);
}

/* Two recent numbered result pages, only for following links or history.
   An address bar submission or F5 always fetches a fresh response. */
typedef struct {
    ULONGLONG time;
    UINT cp;
    size_t size;
    WCHAR *url;
    unsigned char *html;
} SearchPage;
static SearchPage recent[2];

static void forget(SearchPage *s) {
    free(s->url); free(s->html); *s=(SearchPage){0};
}
static BOOL recall_search(Result *r) {
    for (size_t i=0;i<ARRAYSIZE(recent);i++) {
        SearchPage *s=recent+i;
        if (!s->url) continue;
        if (GetTickCount64()-s->time>120000) { forget(s); continue; }
        if (!web_same_page(s->url,r->url)) continue;
        if (!r->recall) { forget(s); return FALSE; }
        Response body={.status=200,.size=s->size,.data=s->html};
        wcscpy(body.url,s->url);
        r->doc=web_results(&body,s->cp);
        if (r->doc) {
            wcscpy(r->url,s->url);
            r->doc->recalled=TRUE; r->status=200; return TRUE;
        }
        forget(s);
    }
    return FALSE;
}
static void keep_search(const Response *body,UINT cp,Doc *d) {
    if (!d || d->verification || d->empty_shell || !d->numbered || d->limited ||
        !body->size || body->size>48*1024 || body->status!=200) return;
    SearchPage *s=&recent[recent[0].time>recent[1].time];
    forget(s);
    s->url=_wcsdup(body->url); s->html=malloc(body->size+8);
    if (!s->url || !s->html) { forget(s); return; }
    memcpy(s->html,body->data,body->size);
    memset(s->html+body->size,0,8);
    s->time=GetTickCount64(); s->cp=cp; s->size=body->size;
}

/* Decoders return opaque BGRX. The document keeps DWORD-aligned 24-bit DIBs.
   Write forward: the destination never overtakes the unread source. Keep the
   scheduler's original 32-bit charge so eviction and decode sizes are stable. */
static void pack_dib(Photo *p)
{
    size_t stride = (3u * p->w + 3u) & ~3u;
    BYTE *src = p->pixels, *dst = src;
    for (int y = 0; y < p->h; ++y) {
        BYTE *end = dst + stride;
        for (int x = 0; x < p->w; ++x, src += 4, dst += 3) {
            dst[0] = src[0]; dst[1] = src[1]; dst[2] = src[2];
        }
        while (dst < end) *dst++ = 0;
    }
    size_t keep = (stride * p->h + 4095) & ~(size_t)4095;
    size_t bytes = 4u * p->w * p->h;
    if (keep < bytes) VirtualFree((BYTE *)p->pixels + keep, bytes - keep, MEM_DECOMMIT);
}

/* Execute and parse the first frame on the existing worker. After the post,
   only the UI can access this VM; cancelled results die on their owner. */
static void dynamic_page(Result *r) {
    Resources *res=&r->resources;
    Script *s=r->script=script_open_at(res->html,res->html_len,res->js,res->js_len,r->url,res->modules);
    free(res->js); res->js=NULL;
    if (!current(r)) return;
    int len; const char *html=script_html(s,&len);
    if (html) r->doc=document_snapshot(html,len,r->url,res->css,res->css_len,r->css_width);
    script_consumed(s);
    /* Preserve the author's static fallback when the app did not mount. */
    if (!r->doc || (!script_active(s) && ((r->verification && !r->doc->ncontrols) ||
        (r->doc->empty_shell && !r->doc->verification)))) {
        Doc *fallback=document_view(res->html,res->html_len,CP_UTF8,r->url,res->css,res->css_len,TRUE,r->css_width);
        if (fallback && (!r->doc || !fallback->empty_shell || fallback->verification)) {
            doc_free(r->doc); r->doc=fallback;
        } else doc_free(fallback);
    }
    if (!script_active(s) || !r->doc) { script_free(s); r->script=NULL; }
    char *css=r->script?res->css:NULL;
    int css_len=res->css_len;
    if (css) res->css=NULL;
    resources_free(res);
    if (css) { res->css=css; res->css_len=css_len; }
}

static void load(Result *r)
{
    if (r->index==-2) {
        Feed *previous=r->feed;
        r->feed=feed_more(previous,&generation,r->generation);
        feed_free(previous);
        if (r->feed && current(r)) r->doc=feed_document(r->feed,r->url);
        return;
    }
    Response body;
    if (r->index==LOAD_DATA) {
        PageRequest read={.origin=r->origin,.resource=PAGE_DATA,.form=r->form};
        if (net_document(r->url,&read,DATA_LIMIT,&generation,r->generation,&body) && current(r) &&
            url_form_target(r->origin,body.url)) {
            r->status=body.status;
            wcscpy(r->url,body.url); wcscpy(r->mime,body.mime);
            r->data=(char *)body.data; r->data_size=body.size; body.data=NULL;
        }
        net_free(&body);
        return;
    }
    BOOL page = r->index == -1;
    if (page && !r->form && (video_home(r) || play_url(r) || (web_search(r->url) && recall_search(r)))) return;
    PageRequest request={.origin=r->origin?r->origin:r->url, .form=r->form, .resource=!page,
        .jar=&cookies,.get=cookies_get,.set=cookies_set};
    BOOL preview=page && !r->form && reddit_endpoint(r->url);
    size_t limit=preview?REDDIT_LIMIT:page?DOC_LIMIT:IMAGE_LIMIT;
    BOOL ok = net_document(r->url,&request,limit,&generation,r->generation,&body);
    r->verification=request.verification;
    BOOL regular=ok && !r->verification && body.status<400 && !r->form;
    if (page) r->status=body.status;
    enum Content type = content(body.mime);
    if (!current(r)) goto done;
    if (body.url[0]) {
        const WCHAR *hash = wcschr(r->url, L'#');
        if (hash && !wcschr(body.url, L'#') && wcslen(body.url) + wcslen(hash) < URL_CAP)
            wcscat(body.url, hash);
        BOOL redirected=wcscmp(r->url,body.url)!=0;
        wcscpy(r->url, body.url);
        if (page && regular && type==HTML && redirected && youtube_path(r->url)) {
            WCHAR id[12];
            if (video_home(r)) goto done;
            if (youtube(r->url,id)) {
                net_free(&body);
                play_url(r);
                return;
            }
        }
    }
    if (page && body.status>=200 && body.status<300 &&
        (!_wcsnicmp(body.mime,L"video/",6) || !_wcsnicmp(body.mime,L"audio/",6))) {
        r->media=TRUE;
    } else if (!ok) {
        wcscpy(r->error, body.error[0] ? body.error : L"Could not complete the download.");
    } else if (preview && type==JSON_DATA) {
        if (regular) r->doc=reddit_preview(&body);
        if (!r->doc) wcscpy(r->error,L"Reddit did not return a matching public post preview.");
    } else if (type == IMAGE) {
        if (body.size > IMAGE_LIMIT) {
            wcscpy(r->error, L"The image exceeds the 3 MiB limit.");
            goto done;
        }
        ok = photo_decode(body.data, body.size, r->max_w, r->max_h, &r->image);
        net_free(&body);
        if (ok) pack_dib(&r->image);
        if (!ok) {
            wcscpy(r->error, L"Could not open the image. It may be damaged or in an unsupported format.");
        } else if (page && current(r)) {
            r->doc = image_document(r->url, &r->image);
            if (!r->doc) {
                photo_free(&r->image);
                wcscpy(r->error, L"Not enough memory to display the image.");
            }
        }
        return;
    } else if (page && (type == HTML || type == PLAIN)) {
        UINT cp = page_encoding(body.data, body.size, body.mime);
        if (!current(r)) goto done;
        const WCHAR *path=youtube_path(r->url);
        if (regular && type==HTML && path && (!_wcsnicmp(path,L"/results?",9) || !_wcsnicmp(path,L"/results/?",10))) {
            r->feed=feed_start(&body);
            if (r->feed) r->doc=feed_document(r->feed,r->url);
        } else if (regular && type==HTML && web_search(r->url)) {
            r->doc=web_results(&body,cp);
            keep_search(&body,cp,r->doc);
        } else if (type==HTML) {
            Resources *res=&r->resources;
            request.origin=r->url; request.resource=TRUE; request.form=NULL;
            resources_get(res,&body,cp,&request,&generation,r->generation,r->css_width);
            if (!current(r)) goto done;
            if (res->html) dynamic_page(r);
            else {
                r->doc=document_view((const char *)body.data,(int)body.size,cp,r->url,res->css,res->css_len,TRUE,r->css_width);
                resources_free(res);
            }
        } else r->doc=document((const char *)body.data,(int)body.size,cp,r->url,TRUE);
        if (!r->doc) wcscpy(r->error, L"Could not prepare the page for display.");
    } else {
        wcscpy(r->error, page ? L"Brisa can't display this file type."
                              : L"The server did not return a supported image.");
    }
done:
    net_free(&body);
}

static DWORD WINAPI worker(void *arg)
{
    (void)arg;
#ifndef BRISA_LIGHT
    HRESULT hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
#else
    HRESULT hr = S_OK;
#endif
    AcquireSRWLockExclusive(&lock);
    if (FAILED(hr)) destination = NULL;
    starting = FALSE;
    WakeAllConditionVariable(&changed);
    while (destination) {
        if (!pending) {
            DWORD timeout = INFINITE;
#ifdef BRISA_NET_MODULE
            timeout = net_idle_timeout();
            if (!timeout) {
                ReleaseSRWLockExclusive(&lock);
                net_close();
                photo_close();
                AcquireSRWLockExclusive(&lock);
                /* A request arriving during teardown still belongs to us.
                   Otherwise retire the stack and thread-local allocations.
                   The UI owns the thread handle and can start a fresh worker. */
                if (destination && !pending) {
                    active = FALSE;
                    ReleaseSRWLockExclusive(&lock);
                    return 0;
                }
                continue;
            }
#endif
            SleepConditionVariableSRW(&changed, &lock, timeout, 0);
            continue;
        }
        Result *r = pending;
        pending = NULL;
        ReleaseSRWLockExclusive(&lock);
        if (current(r)) load(r);
        AcquireSRWLockExclusive(&lock);
        if (destination && current(r) && IsWindow(destination) &&
            PostMessageW(destination, WM_RESULT, 0, (LPARAM)r)) continue;
        ReleaseSRWLockExclusive(&lock);
        loader_free(r);
        AcquireSRWLockExclusive(&lock);
    }
    ReleaseSRWLockExclusive(&lock);
    if (SUCCEEDED(hr)) {
        net_close();
        photo_close();
#ifndef BRISA_LIGHT
        CoUninitialize();
#endif
    }
    AcquireSRWLockExclusive(&lock);
    active = FALSE;
    ReleaseSRWLockExclusive(&lock);
    return 0;
}

/* Called with the command slot locked. The old worker never touches the
   slot after clearing active and releasing this lock. */
static BOOL start_locked(void)
{
    if (thread) CloseHandle(thread);
    active = starting = TRUE;
    thread = CreateThread(NULL, 0, worker, NULL, 0, NULL);
    if (!thread) {
        active = starting = FALSE;
        return FALSE;
    }
    while (starting) SleepConditionVariableSRW(&changed, &lock, INFINITE, 0);
    if (!destination) {
        if (thread) CloseHandle(thread);
        thread = NULL;
        return FALSE;
    }
    return TRUE;
}

BOOL loader_init(HWND hwnd)
{
    if (!IsWindow(hwnd)) return FALSE;
    AcquireSRWLockExclusive(&lock);
    if (destination || active || thread) {
        ReleaseSRWLockExclusive(&lock);
        return FALSE;
    }
    destination = hwnd;
#ifdef BRISA_NET_MODULE
    BOOL ok = TRUE;  /* Home does not need a network thread. */
#else
    BOOL ok = start_locked();
    if (!ok) destination = NULL;
#endif
    ReleaseSRWLockExclusive(&lock);
    return ok;
}

static LONG request(const WCHAR *url, int index, int max_w, int max_h,Feed *feed,
                    const WCHAR *origin,const char *form,BOOL recall,int css_width)
{
    if ((index==-2 && !feed) || index<LOAD_DATA || !url_valid(url)) return 0;
    /* Allocate before accepting the command so success always has a result slot. */
    Result *r = calloc(1, sizeof *r);
    if (!r) return 0;
    if ((origin && !(r->origin=_wcsdup(origin))) || (form && !(r->form=_strdup(form)))) {
        loader_free(r); return 0;
    }
    r->recall=recall;
    r->css_width=css_width;
    wcscpy(r->url, url);
    r->index = index;
    r->max_w = max_w;
    r->max_h = max_h;
    AcquireSRWLockExclusive(&lock);
    if (!destination || starting || (!active && !start_locked())) {
        ReleaseSRWLockExclusive(&lock);
        loader_free(r);
        return 0;
    }
    LONG id = advance();
    r->generation = id;
    r->feed=feed_retain(feed);
    loader_free(pending);
    pending = r;
    WakeConditionVariable(&changed);
    ReleaseSRWLockExclusive(&lock);
    return id;
}

LONG loader_image(const WCHAR *url,const WCHAR *origin,int index,int max_w,int max_h) {
    return request(url,index,max_w,max_h,NULL,origin,NULL,FALSE,0);
}
LONG loader_page(const WCHAR *url,const WCHAR *origin,const char *form,BOOL recall,int css_width) {
    return request(url,-1,1000,800,NULL,origin,form,recall,css_width);
}
LONG loader_more(const WCHAR *url,Feed *feed) {
    return request(url,-2,0,0,feed,NULL,NULL,FALSE,0);
}
LONG loader_data(const WCHAR *url,const WCHAR *origin,const char *form) {
    return url_form_target(origin,url)?request(url,LOAD_DATA,0,0,NULL,origin,form,FALSE,0):0;
}

static void cancel_locked(void)
{
    advance();
    loader_free(pending);
    pending = NULL;
}

void loader_cancel(void)
{
    AcquireSRWLockExclusive(&lock);
    cancel_locked();
    ReleaseSRWLockExclusive(&lock);
}

void loader_stop(void)
{
    AcquireSRWLockExclusive(&lock);
    HWND hwnd = destination;
    HANDLE handle = thread;
    destination = NULL;
    thread = NULL;
    cancel_locked();
    WakeAllConditionVariable(&changed);
    ReleaseSRWLockExclusive(&lock);

    /* No more posts can race WM_DESTROY. Reclaim any already in the UI queue. */
    MSG msg;
    while (hwnd && PeekMessageW(&msg, hwnd, WM_RESULT, WM_RESULT, PM_REMOVE)) {
        if (msg.message == WM_QUIT) {
            PostQuitMessage((int)msg.wParam);
            break;
        }
        loader_free((Result *)msg.lParam);
    }
    if (handle) {
        /* A synchronous call may outlast the window. All its state stays alive. */
        DWORD result=WaitForSingleObject(handle, 350);
        CloseHandle(handle);
        if (result!=WAIT_OBJECT_0) return;
    }
    cookies_free(cookies); cookies=NULL;
    for (size_t i=0;i<ARRAYSIZE(recent);i++) forget(recent+i);
}
