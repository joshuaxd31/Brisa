/* Advance a deterministic clock only from the fixtures below. Test the same
   precompiled bridge as the DLL, including its private job and time budgets. */
#include "../script.h"
static int clock_ms=10000;
#define QueryPerformanceFrequency(rate) ((rate)->QuadPart=1000)
#define QueryPerformanceCounter(ticks) ((ticks)->QuadPart=clock_ms)
#include "../script.c"

#define CHECK(test) do { if (!(test)) { fprintf(stderr,"%s:%d: %s\n",__FILE__,__LINE__,#test); exit(1); } } while (0)

static JSValue advance(JSContext *ctx,JSValueConst self,int argc,JSValueConst *args) {
    (void)self;
    int32_t ms;
    CHECK(argc==1 && !JS_ToInt32(ctx,&ms,args[0]));
    clock_ms+=ms;
    return JS_UNDEFINED;
}

static Script *load(const char *handler) {
    char html[4096];
    int len=snprintf(html,sizeof html,"<title>before</title><button id=b onclick=\"document.title+='C'\">B</button>"
        "<script>addEventListener('scroll',()=>document.title+='S');fetch('/first').then(()=>{%s})</script>",handler);
    CHECK(len>0 && len<(int)sizeof html);
    Script *s=script_open_at(html,len,NULL,0,L"https://example.org/",NULL);
    CHECK(s && s->rt && script_request(s));
    JSValue global=JS_GetGlobalObject(s->ctx);
    CHECK(JS_SetPropertyStr(s->ctx,global,"advance",JS_NewCFunction(s->ctx,advance,"advance",1))>=0);
    JS_FreeValue(s->ctx,global);
    CHECK(!script_response(s,200,"ok",2,L"https://example.org/first",L"text/plain"));
    CHECK(strstr(script_html(s,NULL),"<title>before</title>") && !script_request(s));
    return s;
}

static void ordering(void) {
    const char *chain="document.title='A';setTimeout(()=>document.title+='T',0);fetch('/next');advance(16);"
                      "queueMicrotask(()=>{document.title+='B';advance(17);queueMicrotask(()=>document.title+='D')});";
    Script *s=load(chain);
    CHECK(s->remaining==734 && script_delay(s)==16 && s->jobs==1);
    CHECK(!script_tick(s) && s->remaining==717 && s->jobs==2 && !script_request(s));
    CHECK(strstr(script_html(s,NULL),"<title>before</title>"));
    CHECK(script_tick(s) && s->jobs==3 && strstr(script_html(s,NULL),"<title>ABD</title>"));
    CHECK(script_request(s) && !wcscmp(script_request(s),L"https://example.org/next"));
    CHECK(script_tick(s) && strstr(script_html(s,NULL),"<title>ABDT</title>"));
    script_free(s);

    s=load(chain);
    CHECK(script_click(s,"b") && strstr(script_html(s,NULL),"<title>ABDC</title>"));
    script_free(s);
    s=load(chain);
    CHECK(script_scroll(s,10,400,700,600) && strstr(script_html(s,NULL),"<title>ABDS</title>"));
    script_free(s);
    script_free(load(chain)); /* Navigation can cancel a suspended response. */
    s=load("document.querySelector('button').onclick=()=>queueMicrotask(()=>document.title+='C');"
           "let n=0;function step(){if(++n===127)advance(16);if(n===128)document.title='D';else queueMicrotask(step)}step()");
    CHECK(s->jobs==127 && script_click(s,"b") && strstr(script_html(s,NULL),"<title>DC</title>"));
    script_free(s);
}

static void limits(void) {
    Script *s=load("document.title='bad';advance(35);queueMicrotask(()=>document.title='later')");
    CHECK(!script_active(s));
    script_free(s);
    s=load("document.title='bad';function step(){advance(16);queueMicrotask(step)}step()");
    int n=1;
    while (script_active(s) && n<50) { ++n; CHECK(!script_tick(s)); }
    CHECK(n==47 && !script_active(s) && strstr(script_html(s,NULL),"<title>before</title>"));
    script_free(s);
    s=load("document.title='bad';function step(){advance(1);queueMicrotask(step)}step()");
    n=1;
    while (script_active(s) && n<10) { ++n; CHECK(!script_tick(s)); }
    CHECK(n==9 && s->total_jobs==128 && !script_active(s) && strstr(script_html(s,NULL),"<title>before</title>"));
    script_free(s);
    s=load("document.title='bad';advance(16);queueMicrotask(()=>advance(35))");
    CHECK(!script_click(s,"b") && !script_active(s) && strstr(script_html(s,NULL),"<title>before</title>"));
    script_free(s);
}

int main(void) {
    ordering();
    limits();
    puts("Brisa response job order, snapshot atomicity, deadlines and quotas: OK");
    return 0;
}
