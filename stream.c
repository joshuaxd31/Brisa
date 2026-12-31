/* A seekable, read-only MP4 in memory. On sequential IStream reads we can
   overlap one upcoming HTTPS range per track with playback. */
#define COBJMACROS
#include <windows.h>
#include <objidl.h>
#include <winhttp.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include "stream.h"
#include "mux.h"

#ifdef BRISA_TRACE_STREAM
#include <stdarg.h>
/* Test builds only: report ranges and offsets, never URLs or headers. */
static void trace(const char *fmt,...) {
    FILE *f=fopen("stream.log","a");
    if (!f) return;
    va_list args;
    va_start(args,fmt);
    vfprintf(f,fmt,args);
    va_end(args);
    fclose(f);
}
#else
#define trace(...) ((void)0)
#endif

typedef unsigned long long U64;
enum { CAP=8192, BLOCK=384*1024, TRAILER=256*1024 };
enum { BAD_FRAGMENT=-2, NO_MEMORY=-3 };
typedef struct {
    BYTE *data;
    DWORD bytes,status;
} Buffer;
typedef struct {
    HINTERNET connection;
    WCHAR *target;
    Buffer cache,next;
    U64 from,end;
    U64 next_from;
    Stream *owner;
    HANDLE worker;
    BYTE *fragment;
    unsigned cached;
    volatile LONG64 received;
} Track;
struct Stream {
    IStream iface;
    volatile LONG refs;
    SRWLOCK lock;
    U64 pos,last_read_end;
    HINTERNET http;
    Track tracks[2];
    Mux mux;
    volatile LONG stop, delivered[2],failure;
};

static BOOL resolver(WCHAR *out) {
    /* Explicit PATH, no current-directory or shell command lookup. */
    DWORD n=GetModuleFileNameW(NULL,out,MAX_PATH);
    if (n && n<MAX_PATH-12) {
        WCHAR *slash=wcsrchr(out,L'\\');
        if (slash) {
            wcscpy(slash+1,L"yt-dlp.exe");
            if (GetFileAttributesW(out)!=INVALID_FILE_ATTRIBUTES) return TRUE;
        }
    }
    const WCHAR *p=_wgetenv(L"PATH");
    if (!p) return FALSE;
    while (*p) {
        size_t len=wcscspn(p,L";");
        if (len>2 && len<MAX_PATH-12 && p[1]==':' && p[2]=='\\') {
            wmemcpy(out,p,len); wcscpy(out+len,L"\\yt-dlp.exe");
            if (GetFileAttributesW(out)!=INVALID_FILE_ATTRIBUTES) return TRUE;
        }
        p+=len; if (*p) ++p;
    }
    return FALSE;
}

static BOOL resolve(const WCHAR *id,WCHAR *output,WCHAR *error,const volatile LONG *gen,LONG token,void (*observe)(HANDLE)) {
    WCHAR exe[MAX_PATH],cmd[1024],dir[MAX_PATH];
    if (!resolver(exe)) { wcscpy(error,L"YouTube playback requires yt-dlp.exe in the Brisa folder or on PATH."); return FALSE; }
    if (wcslen(id)!=11 || wcsspn(id,L"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-")!=11) return FALSE;
    swprintf(cmd,1024,L"\"%ls\" --ignore-config --no-plugin-dirs --no-playlist --no-cache-dir --no-js-runtimes "
             L"--socket-timeout 8 --retries 1 --no-warnings -g -f \"134,(140/ba[format_id^=140-][protocol=https])\" "
             L"https://www.youtube.com/watch?v=%ls",exe,id);
    DWORD n=GetSystemDirectoryW(dir,MAX_PATH);
    if (!n || n>=MAX_PATH) return FALSE;
    SECURITY_ATTRIBUTES sa={sizeof sa,NULL,TRUE};
    HANDLE read=NULL,write=NULL,nul=INVALID_HANDLE_VALUE,job=CreateJobObjectW(NULL,NULL);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits={0};
    limits.BasicLimitInformation.LimitFlags=JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    STARTUPINFOW si={.cb=sizeof si,.dwFlags=STARTF_USESTDHANDLES};
    PROCESS_INFORMATION pi={0};
    BOOL ok=FALSE;
    if (!job || !SetInformationJobObject(job,JobObjectExtendedLimitInformation,&limits,sizeof limits) ||
        !CreatePipe(&read,&write,&sa,2*CAP) || !SetHandleInformation(read,HANDLE_FLAG_INHERIT,0)) goto done;
    nul=CreateFileW(L"NUL",GENERIC_READ|GENERIC_WRITE,FILE_SHARE_READ|FILE_SHARE_WRITE,&sa,OPEN_EXISTING,0,NULL);
    if (nul==INVALID_HANDLE_VALUE) goto done;
    si.hStdInput=si.hStdError=nul; si.hStdOutput=write;
    if (!CreateProcessW(exe,cmd,NULL,NULL,TRUE,CREATE_NO_WINDOW|CREATE_SUSPENDED,NULL,dir,&si,&pi)) goto done;
    CloseHandle(write); write=NULL;
    if (!AssignProcessToJobObject(job,pi.hProcess)) { TerminateProcess(pi.hProcess,1); goto done; }
    observe(job);
    if (ResumeThread(pi.hThread)==(DWORD)-1) goto done;
    char data[CAP*2]; DWORD used=0;
    ULONGLONG deadline=GetTickCount64()+35000;
    while (*gen==token && GetTickCount64()<deadline) {
        DWORD avail=0,got=0;
        if (PeekNamedPipe(read,NULL,0,NULL,&avail,NULL) && avail) {
            if (avail>=sizeof data-used || !ReadFile(read,data+used,avail,&got,NULL)) break;
            used+=got; continue;
        }
        if (WaitForSingleObject(pi.hProcess,35)==WAIT_OBJECT_0) {
            if (PeekNamedPipe(read,NULL,0,NULL,&avail,NULL) && avail) continue;
            DWORD status;
            if (GetExitCodeProcess(pi.hProcess,&status) && !status && used) {
                data[used]=0;
                ok=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,data,-1,output,2*CAP)>0;
            }
            break;
        }
    }
done:
    observe(NULL);
    if (job) CloseHandle(job);
    if (pi.hThread) CloseHandle(pi.hThread);
    if (pi.hProcess) CloseHandle(pi.hProcess);
    if (read) CloseHandle(read);
    if (write) CloseHandle(write);
    if (nul!=INVALID_HANDLE_VALUE) CloseHandle(nul);
    if (!ok) wcscpy(error,L"YouTube: could not get both public tracks (360p AVC video and AAC audio). Check your connection and yt-dlp version.");
    return ok;
}

static const WCHAR *track_path(const WCHAR *url,WCHAR host[256]) {
    if (_wcsnicmp(url,L"https://",8) || wcsnlen(url,CAP)>=CAP) return NULL;
    const WCHAR *start=url+8,*p=wcschr(start,'/');
    if (!p || p-start<=16 || p-start>250 || _wcsnicmp(p-16,L".googlevideo.com",16) ||
        wcsspn(start,L"0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ.-")!=(size_t)(p-start)) return NULL;
    for (const WCHAR *q=p;*q;q++) if (*q<33 || *q==127 || *q=='\\' || *q=='#') return NULL;
    wmemcpy(host,start,p-start); host[p-start]=0;
    return p;
}

static BOOL connect_track(Track *t,Stream *s,const WCHAR *url) {
    WCHAR host[256];
    const WCHAR *p=track_path(url,host);
    if (!p) return FALSE;
    t->owner=s;
    t->target=_wcsdup(p);
    t->connection=WinHttpConnect(s->http,host,443,0);
    t->cache.data=malloc(BLOCK);
    return t->connection && t->target && t->cache.data;
}

static BOOL decimal(const WCHAR **cursor,U64 *value) {
    const WCHAR *p=*cursor;
    U64 n=0;
    while (*p>='0' && *p<='9') {
        unsigned digit=*p++-'0';
        if (n>(UINT64_MAX-digit)/10) return FALSE;
        n=n*10+digit;
    }
    if (p==*cursor) return FALSE;
    *cursor=p; *value=n;
    return TRUE;
}

/* A shorter 206 must end at the advertised EOF. The file may extend past
   the last indexed fragment, so its total need not equal the track end. */
static BOOL response_length(HINTERNET req,DWORD code,U64 first,DWORD requested,U64 *length) {
    WCHAR text[128];
    DWORD len=sizeof text;
    U64 span=0;
    if (WinHttpQueryHeaders(req,WINHTTP_QUERY_CONTENT_RANGE,NULL,text,&len,NULL)) {
        const WCHAR *p=text+6;
        U64 start,last,total;
        if (code!=206 || _wcsnicmp(text,L"bytes ",6) || !decimal(&p,&start) || start!=first ||
            *p++!='-' || !decimal(&p,&last) || last<first || last-first>=requested || *p++!='/') return FALSE;
        span=last-first+1;
        if (*p=='*') {
            if (p[1] || span!=requested) return FALSE;
        } else if (!decimal(&p,&total) || *p || total<=last || (span<requested && last!=total-1)) return FALSE;
    } else if (code==206 || GetLastError()!=ERROR_WINHTTP_HEADER_NOT_FOUND) return FALSE;

    len=sizeof text;
    if (WinHttpQueryHeaders(req,WINHTTP_QUERY_CONTENT_LENGTH,NULL,text,&len,NULL)) {
        const WCHAR *p=text;
        U64 n;
        if (!decimal(&p,&n) || *p || !n || (span && n!=span)) return FALSE;
        span=n;
    } else if (GetLastError()!=ERROR_WINHTTP_HEADER_NOT_FOUND) return FALSE;
    *length=span; /* Zero only for a full response without Content-Length. */
    return TRUE;
}

static BOOL fill(Track *t,Buffer *b,U64 first) {
    Stream *s=t->owner;
    DWORD bytes=BLOCK;
    b->bytes=b->status=0;
    if (s->stop || s->failure) return FALSE;
    if (t->end) {
        if (first>=t->end) return FALSE;
        bytes=(DWORD)min(bytes,t->end-first);
    }
    if (first>UINT64_MAX-(bytes-1)) return FALSE;
    WCHAR range[96];
    swprintf(range,96,L"Range: bytes=%llu-%llu\r\n",first,first+bytes-1);
    /* A CDN handoff belongs to this request. A simultaneous seek and the
       read-ahead worker may still be using the original connection. */
    HINTERNET req=NULL,redirect=NULL;
    const WCHAR *target=t->target;
    WCHAR *location=NULL;
    DWORD flags=WINHTTP_DISABLE_REDIRECTS|WINHTTP_DISABLE_COOKIES|WINHTTP_DISABLE_AUTHENTICATION;
    DWORD code=0,len;
    BOOL ok=FALSE;
    for (int hops=0;!s->stop && !s->failure;hops++) {
        req=WinHttpOpenRequest(redirect?redirect:t->connection,L"GET",target,NULL,NULL,NULL,WINHTTP_FLAG_SECURE);
        len=sizeof code;
        if (!req || (b==&t->next && !WinHttpSetTimeouts(req,3000,3000,3000,3000)) ||
            !WinHttpSetOption(req,WINHTTP_OPTION_DISABLE_FEATURE,&flags,sizeof flags) ||
            !WinHttpSendRequest(req,range,(DWORD)-1,NULL,0,0,0) || !WinHttpReceiveResponse(req,NULL) ||
            !WinHttpQueryHeaders(req,WINHTTP_QUERY_STATUS_CODE|WINHTTP_QUERY_FLAG_NUMBER,NULL,&code,&len,NULL)) break;
        if (code==401 || code==403 || code==429) {
            /* A denial is terminal even when read-ahead sees it first. */
            if (!s->stop) InterlockedCompareExchange(&s->failure,(LONG)code,0);
            break;
        }
        if (code==206 || (!first && code==200)) { ok=TRUE; break; }
        if (hops>=3 || (code!=301 && code!=302 && code!=303 && code!=307 && code!=308)) break;
        len=CAP*sizeof(WCHAR);
        if (!location) location=malloc(len);
        WCHAR host[256];
        if (!location || !WinHttpQueryHeaders(req,WINHTTP_QUERY_LOCATION,NULL,location,&len,NULL) ||
            !(target=track_path(location,host))) break;
        WinHttpCloseHandle(req); req=NULL;
        if (redirect) WinHttpCloseHandle(redirect);
        redirect=WinHttpConnect(t->owner->http,host,443,0);
        if (!redirect) break;
    }
    U64 length=0;
    if (ok) ok=response_length(req,code,first,bytes,&length);
    if (length && length<bytes) bytes=(DWORD)length;
    while (ok && !s->stop && !s->failure && b->bytes<bytes) {
        DWORD n=0;
        ok=WinHttpReadData(req,b->data+b->bytes,bytes-b->bytes,&n);
        if (!ok || !n) break;
        b->bytes+=n;
        InterlockedAdd64(&t->received,n);
    }
    if (ok && length && !s->stop && !s->failure) {
        ok=b->bytes==bytes;
        /* WinHTTP removes transfer framing. Check for excess payload too,
           except when deliberately reading only a prefix of a large 200. */
        if (ok && length==bytes) {
            BYTE extra; DWORD n=0;
            ok=WinHttpReadData(req,&extra,1,&n) && !n;
        }
    }
    trace("HTTP %lu from %llu + %lu = %lu, ok %d\n",code,first,bytes,b->bytes,ok);
    if (req) WinHttpCloseHandle(req);
    if (redirect) WinHttpCloseHandle(redirect);
    free(location);
    b->status=code;
    if (!ok || s->stop || s->failure) b->bytes=0;
    return b->bytes>0;
}

static BOOL retryable(DWORD status) {
    return !status || status==200 || status==206 || status==408 || status==500 ||
           status==502 || status==503 || status==504;
}

/* At startup the generation can change during either download, including
   the last successful read. During playback stream_end sets stop instead. */
static BOOL demand(Track *t,U64 at,const volatile LONG *gen,LONG token) {
    for (int attempt=0;attempt<2 && *gen==token && !t->owner->failure;attempt++) {
        t->from=at;
        if (fill(t,&t->cache,at)) return *gen==token;
        if (!retryable(t->cache.status)) break;
    }
    return FALSE;
}

static const WCHAR *problem(DWORD code) {
    if (code==(DWORD)BAD_FRAGMENT) return L"YouTube: invalid or unsupported MP4 fragment.";
    if (code==(DWORD)NO_MEMORY) return L"Not enough memory for the next media fragment.";
    if (code==403) return L"YouTube denied access to the video or audio (HTTP 403). Go back to the results and choose another video.";
    if (code==429) return L"YouTube received too many requests (HTTP 429). Wait a while and try again.";
    if (code==401 || code==404 || code==410) return L"This YouTube track is no longer public. Go back to the results.";
    return L"The YouTube stream was interrupted. Check your connection and press F5 to reload the video.";
}

__declspec(dllexport) const WCHAR *stream_problem(Stream *s) {
    LONG code=s->failure;
    return code?problem((DWORD)code):NULL;
}

static ULONG STDMETHODCALLTYPE retain(IStream *self);
static ULONG STDMETHODCALLTYPE release(IStream *self);

/* The reader owns cache and the thread handle under s->lock. The worker
   never takes that lock and owns next until its handle is signalled. Its
   stream reference keeps WinHTTP and both buffers alive across Back/Close. */
static DWORD WINAPI ahead(void *arg) {
    Track *t=arg;
    Stream *s=t->owner;
    fill(t,&t->next,t->next_from);
    release(&s->iface);
    return 0;
}

static void prefetch(Stream *s,Track *t) {
    U64 first=t->from+t->cache.bytes;
    if (s->stop || s->failure || !t->cache.bytes || first>=t->end) return;
    if (t->worker) {
        /* A seek can leave an unrelated range in flight. Never wait on it. */
        if (first==t->next_from || WaitForSingleObject(t->worker,0)!=WAIT_OBJECT_0) return;
        CloseHandle(t->worker);
        t->worker=NULL;
    }
    if (!t->next.data && !(t->next.data=malloc(BLOCK))) return;
    t->next_from=first;
    retain(&s->iface);
    t->worker=CreateThread(NULL,0,ahead,t,0,NULL);
    if (!t->worker) release(&s->iface);
}

static BOOL refill(Stream *s,Track *t,U64 at) {
    /* Join only the request covering this read. Keep cancellation responsive
       without racing the worker with a second request for the same bytes. */
    if (t->worker && at>=t->next_from && at-t->next_from<BLOCK) {
        DWORD state;
        while ((state=WaitForSingleObject(t->worker,50))==WAIT_TIMEOUT)
            if (s->stop || s->failure) return FALSE;
        if (state!=WAIT_OBJECT_0) return FALSE;
        CloseHandle(t->worker);
        t->worker=NULL;
        if (s->stop || s->failure) return FALSE;
        if (at-t->next_from<t->next.bytes) {
            Buffer old=t->cache;
            t->cache=t->next; t->next=old; t->from=t->next_from;
            return TRUE;
        }
        if (!retryable(t->next.status)) {
            InterlockedCompareExchange(&s->failure,(LONG)t->next.status,0);
            return FALSE;
        }
    }
    if (demand(t,at,&s->stop,0)) return TRUE;
    if (!s->stop) InterlockedCompareExchange(&s->failure,t->cache.status?(LONG)t->cache.status:-1,0);
    return FALSE;
}
static BOOL read_part(Stream *s,const Segment *seg,BYTE *buf) {
    Track *t=&s->tracks[seg->track];
    U64 at=seg->source;
    DWORD left=seg->size;
    while (left && !s->stop && !s->failure) {
        if ((at<t->from || at>=t->from+t->cache.bytes) && !refill(s,t,at)) return FALSE;
        DWORD skip=(DWORD)(at-t->from),n=min(left,t->cache.bytes-skip);
        memcpy(buf,t->cache.data+skip,n);
        at+=n; buf+=n; left-=n;
    }
    return !left;
}

static ULONG STDMETHODCALLTYPE retain(IStream *self) {
    return InterlockedIncrement(&((Stream *)self)->refs);
}
static HRESULT STDMETHODCALLTYPE query(IStream *self,REFIID iid,void **obj) {
    if (!obj) return E_POINTER;
    *obj=NULL;
    if (!IsEqualIID(iid,&IID_IUnknown) && !IsEqualIID(iid,&IID_IStream) && !IsEqualIID(iid,&IID_ISequentialStream)) return E_NOINTERFACE;
    retain(self); *obj=self; return S_OK;
}
static ULONG STDMETHODCALLTYPE release(IStream *self) {
    Stream *s=(Stream *)self;
    LONG left=InterlockedDecrement(&s->refs);
    if (left) return left;
    for (unsigned i=0;i<2;i++) {
        Track *t=&s->tracks[i];
        if (t->connection) WinHttpCloseHandle(t->connection);
        if (t->worker) CloseHandle(t->worker);
        free(t->next.data); free(t->cache.data); free(t->target); free(t->fragment);
    }
    if (s->http) WinHttpCloseHandle(s->http);
    mux_free(&s->mux); free(s); return 0;
}
static HRESULT STDMETHODCALLTYPE fetch(IStream *self,void *data,ULONG n,ULONG *got) {
    Stream *s=(Stream *)self;
    Mux *m=&s->mux;
    BYTE *dst=data;
    if (got) *got=0;
    if (!dst && n) return E_POINTER;
    AcquireSRWLockExclusive(&s->lock);
    if (s->failure) { ReleaseSRWLockExclusive(&s->lock); return STG_E_READFAULT; }
    U64 pos=s->pos;
    U64 end=m->size+TRAILER;
    ULONG left=pos>=end?0:(ULONG)min(n,end-pos);
    if (pos<m->head_size && left) {
        ULONG k=(ULONG)min(left,m->head_size-pos);
        memcpy(dst,m->header+pos,k);
        pos+=k; dst+=k; left-=k;
    }
    unsigned low=0,hi=m->count;
    while (low<hi) {
        unsigned mid=(low+hi)/2;
        Segment *p=m->parts+mid;
        if (p->offset+p->size<=pos) low=mid+1; else hi=mid;
    }
    for (unsigned i=low;left && i<m->count && !s->stop && !s->failure;i++) {
        Segment *p=m->parts+i;
        Track *t=s->tracks+p->track;
        if (p->offset>pos || p->size>MUX_FRAGMENT_LIMIT) {
            InterlockedCompareExchange(&s->failure,BAD_FRAGMENT,0); break;
        }
        if (t->cached!=i+1) {
            t->cached=0;
            free(t->fragment); t->fragment=malloc(p->size);
            if (!t->fragment) { InterlockedCompareExchange(&s->failure,NO_MEMORY,0); break; }
            if (!read_part(s,p,t->fragment)) { trace("read error %u\n",i); break; }
            if (!mux_fragment(m,t->fragment,p->size,p->track,i+1)) {
                InterlockedCompareExchange(&s->failure,BAD_FRAGMENT,0);
                trace("fragment error %u\n",i); break;
            }
            t->cached=i+1;
            InterlockedIncrement(s->delivered+p->track);
        }
        unsigned skip=(unsigned)(pos-p->offset),k=min(left,p->size-skip);
        memcpy(dst,t->fragment+skip,k);
        pos+=k; dst+=k; left-=k;
    }
    /* Media Foundation probes the last 256 KiB at open to look for an mfra.
       Our sidx tables are at the front. A standard trailing ISO BMFF free
       box keeps that probe local and the first fragments in both caches.
       Generate only the bytes requested, including reads crossing EOF. */
    if (left && !s->stop && !s->failure && pos>=m->size) {
        static const BYTE box[]={TRAILER>>24,(TRAILER>>16)&255,(TRAILER>>8)&255,TRAILER&255,'f','r','e','e'};
        size_t off=(size_t)(pos-m->size);
        memset(dst,0,left);
        if (off<sizeof box) memcpy(dst,box+off,min(left,sizeof box-off));
        pos+=left; left=0;
    }
    ULONG total=(ULONG)(pos-s->pos);
    /* Skip startup head/tail probes, rereads, individual seeks and EOF. */
    if (total && !left && s->pos && s->pos==s->last_read_end && pos>TRAILER && pos<m->size) {
        for (unsigned i=0;i<2;i++) prefetch(s,s->tracks+i);
    }
    if (total) s->last_read_end=pos;
    trace("%lu read %llu + %lu = %lu left %lu\n",GetCurrentThreadId(),s->pos,n,total,left);
    s->pos=pos;
    ReleaseSRWLockExclusive(&s->lock);
    if (got) *got=total;
    return left?STG_E_READFAULT:total<n?S_FALSE:S_OK;
}
static HRESULT STDMETHODCALLTYPE seek(IStream *self,LARGE_INTEGER by,DWORD origin,ULARGE_INTEGER *at) {
    Stream *s=(Stream *)self;
    if (origin>STREAM_SEEK_END) return STG_E_INVALIDFUNCTION;
    AcquireSRWLockExclusive(&s->lock);
    U64 base=origin==STREAM_SEEK_CUR?s->pos:origin==STREAM_SEEK_END?s->mux.size+TRAILER:0;
    U64 next=base+(U64)by.QuadPart;
    BOOL ok=next<=INT64_MAX;
    trace("%lu seek %llu -> %llu (%lu)\n",GetCurrentThreadId(),s->pos,next,origin);
    if (ok) { s->pos=next; if (at) at->QuadPart=next; }
    ReleaseSRWLockExclusive(&s->lock);
    return ok?S_OK:STG_E_INVALIDFUNCTION;
}
static HRESULT STDMETHODCALLTYPE info(IStream *self,STATSTG *st,DWORD flags) {
    (void)flags;
    if (!st) return E_POINTER;
    *st=(STATSTG){.type=STGTY_STREAM,.grfMode=STGM_READ};
    st->cbSize.QuadPart=((Stream *)self)->mux.size+TRAILER;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE write_ro(IStream *i,const void *p,ULONG n,ULONG *w) {
    (void)i; (void)p; (void)n; if (w) *w=0; return STG_E_ACCESSDENIED;
}
static HRESULT STDMETHODCALLTYPE resize_ro(IStream *i,ULARGE_INTEGER n) { (void)i; (void)n; return STG_E_ACCESSDENIED; }
static HRESULT STDMETHODCALLTYPE copy_to(IStream *i,IStream *d,ULARGE_INTEGER n,ULARGE_INTEGER *r,ULARGE_INTEGER *w) {
    (void)i; (void)d; (void)n; (void)r; (void)w; return E_NOTIMPL;
}
static HRESULT STDMETHODCALLTYPE commit_ro(IStream *i,DWORD f) { (void)i; (void)f; return S_OK; }
static HRESULT STDMETHODCALLTYPE revert_ro(IStream *i) { (void)i; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE region(IStream *i,ULARGE_INTEGER n,ULARGE_INTEGER k,DWORD f) {
    (void)i; (void)n; (void)k; (void)f; return STG_E_INVALIDFUNCTION;
}
static HRESULT STDMETHODCALLTYPE clone_ro(IStream *i,IStream **out) { (void)i; if (out) *out=NULL; return E_NOTIMPL; }
static IStreamVtbl methods={query,retain,release,fetch,write_ro,seek,resize_ro,copy_to,commit_ro,revert_ro,region,region,info,clone_ro};

__declspec(dllexport) void stream_end(Stream *s) {
    if (s) { InterlockedExchange(&s->stop,1); release(&s->iface); }
}
__declspec(dllexport) void stream_read(Stream *s,LONG *v,LONG *a,LONG64 *bytes) {
    *v=s->delivered[0]; *a=s->delivered[1]; *bytes=s->tracks[0].received+s->tracks[1].received;
}
__declspec(dllexport) Stream *stream_start(const WCHAR *id,WCHAR *error,
    const volatile LONG *gen,LONG token,void (*observe)(HANDLE)) {
    WCHAR urls[2*CAP];
    if (!resolve(id,urls,error,gen,token,observe) || *gen!=token) return NULL;
    WCHAR *sep=urls+wcscspn(urls,L"\r\n");
    if (!*sep) { wcscpy(error,L"YouTube: the AAC audio or 360p video track is missing."); return NULL; }
    *sep++=0; sep+=wcsspn(sep,L"\r\n"); sep[wcscspn(sep,L"\r\n")]=0;
    if (!*sep) { wcscpy(error,L"YouTube: the AAC audio or 360p video track is missing."); return NULL; }
    Stream *s=calloc(1,sizeof *s);
    if (!s) return NULL;
    s->iface.lpVtbl=&methods; s->refs=1;
    wcscpy(error,L"YouTube: the video and audio tracks are unavailable or the connection failed.");
    s->http=WinHttpOpen(L"Brisa/2.1",WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,NULL,NULL,0);
    if (!s->http || !WinHttpSetTimeouts(s->http,4000,5000,5000,8000)) goto fail;
    for (int i=0;i<2;i++) {
        Track *t=s->tracks+i;
        if (*gen!=token || !connect_track(t,s,i?sep:urls)) goto fail;
        if (!demand(t,0,gen,token)) {
            if (*gen==token) wcscpy(error,problem(t->cache.status));
            goto fail;
        }
    }
    wcscpy(error,L"YouTube: unsupported MP4 fragment format.");
    Buffer *v=&s->tracks[0].cache,*a=&s->tracks[1].cache;
    if (!mux_start(&s->mux,v->data,v->bytes,a->data,a->bytes)) goto fail;
    for (unsigned i=0;i<s->mux.count;i++) {
        const Segment *part=s->mux.parts+i;
        s->tracks[part->track].end=part->source+part->size;
    }
    if (*gen!=token) goto fail;
    trace("total %llu parts %u header %u\n",s->mux.size,s->mux.count,s->mux.head_size);
    error[0]=0; return s;
fail:
    release(&s->iface); return NULL;
}
