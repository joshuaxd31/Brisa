/* Cost of layout, full-document reads and reflow for one fixed HTML input. */
#include "../doc.h"
#include <assert.h>
#include <psapi.h>
#include <stdio.h>
#include <stdlib.h>

static ULONG64 cycles(void) {
    ULONG64 n;
    assert(QueryThreadCycleTime(GetCurrentThread(),&n));
    return n;
}
static double elapsed(LARGE_INTEGER a, LARGE_INTEGER b, LARGE_INTEGER freq) {
    return (b.QuadPart-a.QuadPart)*1000.0/freq.QuadPart;
}

int main(int argc,char **argv) {
    assert(argc==2);
    FILE *f=fopen(argv[1],"rb");
    assert(f);
    enum { LIMIT=4*1024*1024, PASSES=12 };
    char *s=VirtualAlloc(NULL,LIMIT+8,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE);
    assert(s);
    int n=(int)fread(s,1,LIMIT,f);
    assert(n>0 && !ferror(f) && fgetc(f)==EOF);
    fclose(f);
    Doc *d=document_owned(s,n,CP_UTF8,L"https://es.wikipedia.org/wiki/Tierra",NULL,0);
    assert(d && !d->limited);
    VirtualFree(s,0,MEM_RELEASE);
    HDC dc=CreateCompatibleDC(NULL);
    assert(dc);
    Type t={.scale=110};
    LARGE_INTEGER freq,a,b,c,e;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&a);
    ULONG64 start=cycles();
    layout(d,&t,dc,1155);
    ULONG64 first=cycles();
    QueryPerformanceCounter(&b);
    assert(d->cache && d->nr && !d->layout_limit);
    PROCESS_MEMORY_COUNTERS_EX mem={.cb=sizeof mem};
    assert(GetProcessMemoryInfo(GetCurrentProcess(),(PROCESS_MEMORY_COUNTERS *)&mem,sizeof mem));
    unsigned check=1;
    WCHAR scratch[URL_CAP];
    ULONG64 scan=cycles();
    for (int k=0;k<PASSES;k++) for (int i=0;i<d->nr;i++) {
        Run r=*doc_run(d,i);
        Node node=*doc_node(d,r.node);
        check=check*31+r.y+r.w+node.kind;
        if (node.kind==TEXT_RUN) {
            const WCHAR *p=doc_string(d,node.text,scratch);
            for (int j=0;j<(int)r.count;j++) check=check*31+p[r.off+j];
        }
    }
    ULONG64 after=cycles();
    QueryPerformanceCounter(&c);
    int height=d->height;
    for (int i=0;i<4;i++) layout(d,&t,dc,i%2?1155:750);
    ULONG64 end=cycles();
    QueryPerformanceCounter(&e);
    assert(d->height==height && !d->layout_limit);
    printf("{\"checksum\":%u,\"nodes\":%d,\"runs\":%d,\"arena_bytes\":%d,"
           "\"ws_bytes\":%zu,\"peak_ws_bytes\":%zu,\"commit_bytes\":%zu,\"peak_commit_bytes\":%zu,"
           "\"layout_ms\":%.4f,\"read_ms\":%.4f,\"reflow_ms\":%.4f,"
           "\"layout_cycles\":%llu,\"read_cycles\":%llu,\"reflow_cycles\":%llu}\n",
           check,d->nn,d->nr,d->pool_bytes+d->node_bytes+d->run_bytes,
           mem.WorkingSetSize,mem.PeakWorkingSetSize,mem.PrivateUsage,mem.PeakPagefileUsage,
           elapsed(a,b,freq),elapsed(b,c,freq)/PASSES,elapsed(c,e,freq)/4,
           first-start,(after-scan)/PASSES,(end-after)/4);
    doc_free(d); type_free(&t); DeleteDC(dc);
    return 0;
}
