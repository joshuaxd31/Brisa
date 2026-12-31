/* Control the range server's response and timing; exercise the real I/O loop,
   reader, refcounts and Win32 threads without requiring a cooperative CDN. */
#define COBJMACROS
#include <windows.h>
#include <winhttp.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

typedef struct { unsigned long long first,last; DWORD remaining,code; } Request;
static volatile LONG requests,fail_once,hold_once;
static LONG redirects,connections,status_once;
static const WCHAR *location,*range_text,*length_text;
static LONG body_size=-1;
static volatile LONG *cancel_on_read;
static HANDLE entered,proceed;

static BOOL send_range(Request *r,const wchar_t *header) {
    assert(swscanf(header,L"Range: bytes=%llu-%llu",&r->first,&r->last)==2);
    r->remaining=body_size<0?(DWORD)(r->last-r->first+1):(DWORD)body_size;
    InterlockedIncrement(&requests);
    if (InterlockedExchange(&hold_once,0)) {
        SetEvent(entered);
        assert(WaitForSingleObject(proceed,5000)==WAIT_OBJECT_0);
    }
    return !InterlockedExchange(&fail_once,0);
}
static BOOL headers(Request *r,DWORD type,void *out,DWORD *len) {
    if (type==WINHTTP_QUERY_LOCATION) return swprintf(out,*len/sizeof(WCHAR),L"%ls",location)>0;
    if (type==WINHTTP_QUERY_CONTENT_RANGE || type==WINHTTP_QUERY_CONTENT_LENGTH) {
        const WCHAR *text=type==WINHTTP_QUERY_CONTENT_RANGE?range_text:length_text;
        if (type==WINHTTP_QUERY_CONTENT_RANGE && !text && r->code==206)
            return swprintf(out,*len/sizeof(WCHAR),L"bytes %llu-%llu/*",r->first,r->last)>0;
        if (text && *text) return swprintf(out,*len/sizeof(WCHAR),L"%ls",text)>0;
        SetLastError(ERROR_WINHTTP_HEADER_NOT_FOUND);
        return FALSE;
    }
    assert(type==(WINHTTP_QUERY_STATUS_CODE|WINHTTP_QUERY_FLAG_NUMBER));
    LONG status=InterlockedExchange(&status_once,0);
    *(DWORD *)out=r->code=status?status:redirects>0 ? (redirects--,302) : 206;
    return TRUE;
}
static BYTE pattern(unsigned long long at) { return (BYTE)(at^(at>>14)); }
static BOOL receive(Request *r,BYTE *dst,DWORD count,DWORD *got) {
    *got=min(min(count,8191),r->remaining);
    r->remaining-=*got;
    for (DWORD i=0;i<*got;i++) dst[i]=pattern(r->first++);
    if (cancel_on_read && *got && !r->remaining) InterlockedIncrement(cancel_on_read);
    return TRUE;
}
static HINTERNET connect_mock(const WCHAR *host) {
    assert(!wcscmp(host,L"cdn.googlevideo.com"));
    connections++;
    return malloc(1);
}
#define WinHttpConnect(http,host,...) connect_mock(host)
#define WinHttpOpenRequest(...) calloc(1,sizeof(Request))
#define WinHttpSetTimeouts(...) TRUE
#define WinHttpSetOption(req,key,flags,len) ((void)*(flags),TRUE)
#define WinHttpSendRequest(req,h,...) send_range(req,h)
#define WinHttpReceiveResponse(...) TRUE
#define WinHttpQueryHeaders(req,key,name,out,len,idx) headers(req,key,out,len)
#define WinHttpReadData(req,dst,n,got) receive(req,dst,n,got)
#define WinHttpCloseHandle(req) free(req)
#include "../stream.c"

static void framing(Track *t) {
    static const struct {
        LONG code;
        U64 first;
        const WCHAR *range,*length;
        LONG body;
        DWORD accepted;
    } cases[]={
        {206,0,L"bytes 0-36/37",L"37",37,37},
        {206,10,L"BYTES 10-14/15",NULL,5,5},
        {206,4294967296ULL,L"bytes 4294967296-4294967296/4294967297",L"1",1,1},
        {206,0,L"bytes 0-393215/500000",L"393216",BLOCK,BLOCK},
        {206,0,L"",NULL,BLOCK,0},
        {206,0,L"bytes */37",NULL,37,0},
        {206,0,L"bytes -0-36/37",NULL,37,0},
        {206,0,L"bytes 1-36/37",NULL,36,0},
        {206,10,L"bytes 10-9/10",NULL,1,0},
        {206,0,L"bytes 0-393216/393217",NULL,BLOCK,0},
        {206,0,L"bytes 0-36/36",NULL,37,0},
        {206,0,L"bytes 0-36/38",NULL,37,0},
        {206,0,L"bytes 0-36/*",NULL,37,0},
        {206,0,L"bytes 0-36/37junk",NULL,37,0},
        {206,0,L"bytes 0-36/18446744073709551653",NULL,37,0},
        {206,0,L"bytes 0-36/37",L"36",37,0},
        {206,0,L"bytes 0-36/37",L"37x",37,0},
        {206,0,L"bytes 0-36/37",L"37",36,0},
        {206,0,L"bytes 0-36/37",NULL,38,0},
        {206,0,NULL,NULL,BLOCK-1,0},
        {200,0,NULL,L"37",37,37},
        {200,0,NULL,NULL,37,37},
        {200,0,NULL,L"37",36,0},
        {200,0,NULL,L"500000",500000,BLOCK},
        {200,1,NULL,L"37",37,0}
    };
    for (unsigned i=0;i<sizeof cases/sizeof cases[0];i++) {
        status_once=cases[i].code;
        range_text=cases[i].range; length_text=cases[i].length; body_size=cases[i].body;
        assert(fill(t,&t->cache,cases[i].first)==(cases[i].accepted!=0));
        assert(t->cache.bytes==cases[i].accepted);
        if (t->cache.bytes) assert(t->cache.data[t->cache.bytes-1]==pattern(cases[i].first+t->cache.bytes-1));
    }
    range_text=length_text=NULL; body_size=-1;
    t->cache.bytes=0;
}

static void cancel_start(Track *t) {
    volatile LONG generation=1;
    LONG before=requests;
    assert(demand(t,0,&generation,1));
    cancel_on_read=&generation;
    assert(!demand(t,0,&generation,1));
    cancel_on_read=NULL;
    assert(generation==2 && requests==before+2 && t->cache.bytes==BLOCK && !stream_problem(t->owner));
    t->cache.bytes=0;
}

static void verify(Stream *s,U64 from,unsigned count) {
    BYTE data[512];
    Segment part={.source=from,.size=count};
    assert(count<=sizeof data && read_part(s,&part,data));
    for (unsigned i=0;i<count;i++) assert(data[i]==pattern(from+i));
}

static DWORD WINAPI read_pending(void *arg) {
    Stream *s=arg;
    SetEvent(entered);
    BOOL ok=refill(s,s->tracks,BLOCK+15);
    release(&s->iface);
    return (DWORD)ok;
}

static HANDLE pending_reader(Stream *s) {
    retain(&s->iface);
    HANDLE reader=CreateThread(NULL,0,read_pending,s,0,NULL);
    assert(reader && WaitForSingleObject(entered,5000)==WAIT_OBJECT_0);
    return reader;
}

int main(void) {
    Stream *s=calloc(1,sizeof *s);
    assert(s);
    s->refs=1;
    Track *t=s->tracks;
    t->owner=s;
    t->cache.data=malloc(BLOCK);
    entered=CreateEventW(NULL,FALSE,FALSE,NULL);
    proceed=CreateEventW(NULL,FALSE,FALSE,NULL);
    assert(t->cache.data && entered && proceed);
    location=L"https://cdn.googlevideo.com/videoplayback?part=2";
    redirects=1;
    assert(fill(t,&t->cache,BLOCK) && connections==1 && requests==2);
    assert(t->cache.data[3]==pattern(BLOCK+3));
    redirects=4;
    assert(!fill(t,&t->cache,0) && connections==4 && requests==6);
    redirects=1; location=L"https://cdn.googlevideo.com.example.org/file";
    assert(!fill(t,&t->cache,0) && connections==4);
    redirects=1; location=L"http://cdn.googlevideo.com/file";
    assert(!fill(t,&t->cache,0) && connections==4);
    framing(t);
    cancel_start(t);
    t->end=6*BLOCK+37;
    requests=0; t->received=0;
    verify(s,0,100);
    prefetch(s,t);
    assert(t->worker && WaitForSingleObject(t->worker,5000)==WAIT_OBJECT_0);
    prefetch(s,t);
    verify(s,BLOCK-19,256);
    assert(requests==2 && t->received==2*BLOCK && !t->worker);

    fail_once=1;
    prefetch(s,t);
    verify(s,2*BLOCK+15,32);
    assert(requests==4 && t->received==3*BLOCK && !t->worker);

    /* Block the pending read, then seek elsewhere. The reader must be
       able to use the primary buffer without waiting on the old request. */
    hold_once=1;
    prefetch(s,t);
    assert(WaitForSingleObject(entered,5000)==WAIT_OBJECT_0);
    verify(s,5*BLOCK,128);
    prefetch(s,t);
    assert(requests==6);
    SetEvent(proceed);
    assert(WaitForSingleObject(t->worker,5000)==WAIT_OBJECT_0);
    prefetch(s,t);
    verify(s,6*BLOCK-15,52);
    prefetch(s,t);
    assert(!t->worker && t->cache.bytes==37 && requests==7);

    /* The demand falls inside the pending range. Keeping it blocked past
       the old 500 ms cutoff must not launch a duplicate download. */
    verify(s,0,1);
    hold_once=1;
    prefetch(s,t);
    assert(WaitForSingleObject(entered,5000)==WAIT_OBJECT_0);
    LONG before=requests;
    HANDLE reader=pending_reader(s);
    assert(WaitForSingleObject(reader,750)==WAIT_TIMEOUT && requests==before);
    SetEvent(proceed);
    DWORD result;
    assert(WaitForSingleObject(reader,5000)==WAIT_OBJECT_0 && GetExitCodeThread(reader,&result) && result);
    CloseHandle(reader);
    verify(s,BLOCK,512);
    assert(requests==before && !t->worker && !stream_problem(s));

    status_once=503;
    verify(s,2*BLOCK,1);
    assert(requests==before+2 && !stream_problem(s));
    const LONG denied[]={401,403,429};
    for (unsigned i=0;i<sizeof denied/sizeof denied[0];i++) {
        before=requests;
        status_once=denied[i];
        prefetch(s,t);
        assert(t->worker && WaitForSingleObject(t->worker,5000)==WAIT_OBJECT_0);
        assert(s->failure==denied[i] && stream_problem(s));
        if (denied[i]==403) assert(wcsstr(stream_problem(s),L"403"));
        if (denied[i]==429) assert(wcsstr(stream_problem(s),L"429"));
        BYTE byte; ULONG got;
        assert(fetch(&s->iface,&byte,1,&got)==STG_E_READFAULT && !got);
        assert(!refill(s,t,3*BLOCK) && !t->worker && requests==before+1);
        assert(!refill(s,t,5*BLOCK) && requests==before+1 && s->failure==denied[i]);
        s->failure=0;
        status_once=denied[i];
        assert(!refill(s,t,4*BLOCK) && requests==before+2 && s->failure==denied[i]);
        s->failure=0;
        verify(s,2*BLOCK,1);
    }

    /* Closing releases the waiting reader even while the worker is blocked.
       The worker keeps its own reference until the request finishes. */
    verify(s,0,1);
    hold_once=1;
    prefetch(s,t);
    assert(WaitForSingleObject(entered,5000)==WAIT_OBJECT_0 && s->refs==2);
    HANDLE done=NULL,me=GetCurrentProcess();
    assert(DuplicateHandle(me,t->worker,me,&done,SYNCHRONIZE,FALSE,0));
    before=requests;
    reader=pending_reader(s);
    stream_end(s);
    assert(WaitForSingleObject(reader,1000)==WAIT_OBJECT_0 && GetExitCodeThread(reader,&result) && !result);
    assert(requests==before && s->refs==1 && !stream_problem(s));
    CloseHandle(reader);
    SetEvent(proceed);
    assert(WaitForSingleObject(done,5000)==WAIT_OBJECT_0);
    CloseHandle(done); CloseHandle(entered); CloseHandle(proceed);
    puts("Ranges: framing, short EOF, redirects, retry, 401/403/429, shared prefetch, seek and cancellation OK");
    return 0;
}
