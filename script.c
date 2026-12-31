#include "script.h"
#include "net.h"
#include "vendor/quickjs/quickjs.h"
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>
#include <bcrypt.h>

/* Only the trusted web wrapper receives the lazy bytecode reader. */
#include "bridge.h"

enum {
    OUTPUT_LIMIT=1024*1024, HEAP_LIMIT=16*1024*1024,
    STACK_LIMIT=384*1024, OPEN_MS=120, LARGE_OPEN_MS=420, EVENT_MS=35, PAGE_MS=750,
    RESPONSE_SLICE_MS=16, TURN_JOBS=128, PAGE_JOBS=2048, SCRIPT_LIMIT=128
};

struct Script {
    JSRuntime *rt;
    JSContext *ctx;
    JSValue dispatch;
    WCHAR *request;
    char *body;
    unsigned requests;
    BOOL web,observes_scroll,responding;
    char *html;
    int len, jobs, total_jobs, scroll_to;
    size_t consumed_len;
    uint64_t consumed_key;
    double start, deadline, remaining, due;
};

static double now_ms(void) {
    LARGE_INTEGER ticks,rate;
    QueryPerformanceFrequency(&rate);
    QueryPerformanceCounter(&ticks);
    return (double)ticks.QuadPart*1000.0/(double)rate.QuadPart;
}

static int interrupt(JSContext *ctx,void *opaque) {
    (void)ctx;
    return now_ms()>=((Script *)opaque)->deadline;
}

static void begin_turn(Script *s,int ms) {
    if (!s->responding) s->jobs=0;
    s->start=now_ms();
    s->deadline=s->start+(ms<s->remaining?ms:s->remaining);
    JS_UpdateStackTop(s->rt);
}

/* Stop a page permanently on exhaustion or when idle. The last complete UTF-8
   snapshot is independent of the VM and remains available to the renderer. */
static void clear_request(Script *s) {
    free(s->request); s->request=NULL;
    if (s->body) { SecureZeroMemory(s->body,strlen(s->body)); free(s->body); s->body=NULL; }
}
static void stop(Script *s) {
    if (s->ctx) {
        clear_request(s);
        JS_FreeValue(s->ctx,s->dispatch);
        JS_FreeContext(s->ctx);
        s->ctx=NULL;
    }
    if (s->rt) JS_FreeRuntime(s->rt);
    s->rt=NULL;
}

void script_free(Script *s) {
    if (!s) return;
    stop(s);
    script_consumed(s);
    free(s);
}

/* Retain a change detector instead of the entire previous frame. It only
   suppresses redundant reflows after a handler writes the same value. */
static uint64_t frame_key(const char *bytes,size_t len) {
    uint64_t key=UINT64_C(14695981039346656037);
    for (size_t i=0;i<len;i++) key=(key^(unsigned char)bytes[i])*UINT64_C(1099511628211);
    return key;
}
void script_consumed(Script *s) {
    if (s && s->html) {
        s->consumed_len=s->len;
        s->consumed_key=frame_key(s->html,s->len);
        VirtualFree(s->html,0,MEM_RELEASE);
        s->html=NULL; s->len=0;
    }
}

const char *script_html(Script *s,int *len) {
    if (len) *len=s?s->len:0;
    return s?s->html:NULL;
}

/* Skip the runtime entirely for static pages. False positives are filtered
   by the quote-aware tokenizer before any page code runs. */
static BOOL candidate(const char *p,int n) {
    for (int i=0;i+7<=n;i++) {
        if (p[i]=='<' && !_strnicmp(p+i+1,"script",6)) return TRUE;
        if ((p[i]=='o'||p[i]=='O') && (p[i+1]=='n'||p[i+1]=='N') &&
            (!_strnicmp(p+i,"onclick",7) || !_strnicmp(p+i,"onload",6) || !_strnicmp(p+i,"oninput",7) ||
             !_strnicmp(p+i,"onkeyup",7) || (i+8<=n && (!_strnicmp(p+i,"onchange",8) || !_strnicmp(p+i,"onsubmit",8))) ||
             (i+9<=n && !_strnicmp(p+i,"onkeydown",9)) || (i+10<=n && !_strnicmp(p+i,"ondblclick",10)))) return TRUE;
    }
    return FALSE;
}

static JSValue dispatch(Script *s,const char *op,const char *id,const WCHAR *value) {
    JSContext *ctx=s->ctx;
    JSValue args[]={JS_NewString(ctx,op),id?JS_NewString(ctx,id):JS_NULL,JS_NewFloat64(ctx,s->start),
                    value?JS_NewStringUTF16(ctx,value,wcslen(value)):JS_UNDEFINED};
    JSValue ret=JS_EXCEPTION;
    if (!JS_IsException(args[0]) && !JS_IsException(args[1]) && !JS_IsException(args[3]))
        ret=JS_Call(ctx,s->dispatch,JS_UNDEFINED,4,args);
    JS_FreeValue(ctx,args[0]);
    JS_FreeValue(ctx,args[1]);
    JS_FreeValue(ctx,args[3]);
    return ret;
}
static JSValue call(Script *s,const char *op,const char *id) { return dispatch(s,op,id,NULL); }

static BOOL recover(JSContext *ctx) {
    JSValue err=JS_GetException(ctx);
    BOOL ok=!JS_IsUncatchableError(err);
    JS_FreeValue(ctx,err);
    return ok;
}

/* A promise can perpetually enqueue short jobs without ever hitting an
   interpreter interrupt. Share both budgets across all scripts in a turn. */
static BOOL drain(Script *s) {
    while (JS_IsJobPending(s->rt)) {
        double now=now_ms();
        if (now>=s->deadline) return FALSE;
        if (s->responding && now-s->start>=RESPONSE_SLICE_MS) return TRUE;
        if (++s->jobs>TURN_JOBS || ++s->total_jobs>PAGE_JOBS) return FALSE;
        JSContext *ctx=NULL;
        if (JS_ExecutePendingJob(s->rt,&ctx)<0 && (!ctx || !recover(ctx))) return FALSE;
    }
    return !interrupt(NULL,s);
}

/* Ask the parser for real, static module requests, including re-exports.
   No DOM, evaluation, event loop or I/O in this temporary runtime. */
typedef struct { char *names; int used; } Imports;
static char *specifier(JSContext *ctx,const char *base,const char *name,void *opaque) {
    (void)base; (void)opaque;
    return js_strdup(ctx,name);
}
static int inert_module(JSContext *ctx,JSModuleDef *m) { (void)ctx; (void)m; return 0; }
static JSModuleDef *record_import(JSContext *ctx,const char *name,void *opaque) {
    Imports *list=opaque;
    int n=(int)strlen(name)+1;
    if (n>IMPORT_BYTES-list->used) {
        JS_ThrowRangeError(ctx,"import limit");
        return NULL;
    }
    memcpy(list->names+list->used,name,n);
    list->used+=n;
    return JS_NewCModule(ctx,name,inert_module);
}
int script_imports(const char *source,int len,char names[IMPORT_BYTES]) {
    if (!source || !names || len<1 || len>SCRIPT_BYTES || memchr(source,0,len)) return 0;
    Script scan={.rt=JS_NewRuntime(),.remaining=EVENT_MS,.dispatch=JS_UNDEFINED};
    if (!scan.rt) return 0;
    begin_turn(&scan,EVENT_MS);
    JS_SetMemoryLimit(scan.rt,HEAP_LIMIT);
    JS_SetMaxStackSize(scan.rt,STACK_LIMIT);
    JS_SetInterruptHandler(scan.rt,interrupt,&scan);
    Imports list={names,0};
    JS_SetModuleLoaderFunc(scan.rt,specifier,record_import,&list);
    JSContext *ctx=scan.ctx=JS_NewContext(scan.rt);
    if (ctx) {
        char *copy=js_strndup(ctx,source,(size_t)len);
        if (copy) {
            JSValue mod=JS_Eval(ctx,copy,len,"",JS_EVAL_TYPE_MODULE|JS_EVAL_FLAG_COMPILE_ONLY);
            if (JS_IsException(mod) || interrupt(NULL,&scan)) list.used=0;
            JS_FreeValue(ctx,mod);
            js_free(ctx,copy);
        }
    }
    stop(&scan);
    return list.used;
}

/* Only the startup turn can borrow the loader's immutable UTF-8 buffers. */
static char *module_name(JSContext *ctx,const char *from,const char *name,void *opaque) {
    const ScriptModules *files=opaque;
    const ScriptFile *f=files->lookup(files,from,name);
    if (f) return js_strdup(ctx,f->name);
    JS_ThrowReferenceError(ctx,"module unavailable");
    return NULL;
}
static JSModuleDef *load_module(JSContext *ctx,const char *name,void *opaque) {
    const ScriptModules *files=opaque;
    for (unsigned i=0;i<files->count;i++) {
        const ScriptFile *f=files->file+i;
        if (strcmp(f->name,name)) continue;
        JSValue code=JS_Eval(ctx,f->source,strlen(f->source),name,JS_EVAL_TYPE_MODULE|JS_EVAL_FLAG_COMPILE_ONLY);
        if (JS_IsException(code)) return NULL;
        JSModuleDef *module=JS_VALUE_GET_PTR(code);
        JSValue meta=JS_GetImportMeta(ctx,module);
        BOOL ok=!JS_IsException(meta) && JS_SetPropertyStr(ctx,meta,"url",JS_NewString(ctx,name))>=0;
        JS_FreeValue(ctx,meta);
        JS_FreeValue(ctx,code); /* retained by the context */
        return ok?module:NULL;
    }
    JS_ThrowReferenceError(ctx,"module unavailable");
    return NULL;
}
/* Hand the DOM small source ordinals, never a UTF-16 copy of the bundle.
   Entries borrow the worker's immutable, NUL-delimited UTF-8 allocation. */
typedef struct { const char *data; size_t size; } Source;
static JSValue sources(JSContext *ctx,const char *p,int len,Source table[SCRIPT_FILES]) {
    if (!len || *p) return JS_NewStringLen(ctx,p?p:"",len);
    JSValue map=JS_NewObjectProto(ctx,JS_NULL);
    if (JS_IsException(map)) return map;
    const char *end=p+len;
    unsigned count=0,previous=0;
    while (p<end) {
        if (*p++ || p==end) break;
        unsigned slot=(unsigned char)*p++;
        if (slot<=previous || slot>127 || count==SCRIPT_FILES) goto fail;
        previous=slot;
        const char *z=memchr(p,0,end-p);
        size_t n=(z?z:end)-p;
        if (!n) goto fail;
        table[count]=(Source){p,n};
        if (JS_SetPropertyUint32(ctx,map,slot,JS_NewInt32(ctx,++count))<0) goto fail;
        p+=n;
    }
    if (count) return map;
fail:
    JS_FreeValue(ctx,map);
    return JS_EXCEPTION;
}

static BOOL run_scripts(Script *s,const ScriptModules *modules,const Source table[SCRIPT_FILES],const char *end) {
    JSContext *ctx=s->ctx;
    for (int i=0;i<SCRIPT_LIMIT;i++) {
        JSValue source=call(s,"next",NULL);
        if (JS_IsNull(source)) return TRUE;
        size_t n=0;
        const char *p=NULL,*owned=NULL;
        if (JS_IsString(source)) p=owned=JS_ToCStringLen(ctx,&n,source);
        else if (JS_IsNumber(source)) {
            uint32_t index;
            if (!JS_ToUint32(ctx,&index,source) && index && index<=SCRIPT_FILES) {
                Source f=table[index-1];
                p=f.data; n=f.size;
            }
        }
        JS_FreeValue(ctx,source);
        if (!p) return FALSE;
        if (n>SCRIPT_APP || interrupt(NULL,s)) { JS_FreeCString(ctx,owned); return FALSE; }
        JSValue kind=call(s,"module",NULL);
        if (!JS_IsBool(kind)) { JS_FreeValue(ctx,kind); JS_FreeCString(ctx,owned); return FALSE; }
        BOOL module=JS_ToBool(ctx,kind);
        JS_FreeValue(ctx,kind);
        const char *entry=NULL;
        if (module && modules) {
            JSValue id=call(s,"slot",NULL);
            uint32_t slot=0;
            BOOL ok=JS_IsNumber(id) && !JS_ToUint32(ctx,&slot,id);
            JS_FreeValue(ctx,id);
            if (!ok) { JS_FreeCString(ctx,owned); return FALSE; }
            if (slot) for (unsigned j=0;j<modules->count;j++)
                if (modules->file[j].slot==slot) entry=modules->file[j].name;
        }
        char name[32];
        snprintf(name,sizeof name,"page-%d.js",i);
        char *copy=NULL;
        if (!owned && !entry && (p+n==end || !end)) {
            copy=js_strndup(ctx,p,n);
            if (!copy) return FALSE;
            p=copy;
        }
        JSValue result=entry ? JS_LoadModule(ctx,"",entry,JS_UNDEFINED) :
            JS_Eval(ctx,p,n,name,module?JS_EVAL_TYPE_MODULE:JS_EVAL_TYPE_GLOBAL);
        js_free(ctx,copy);
        JS_FreeCString(ctx,owned);
        if (JS_IsException(result) && !recover(ctx)) return FALSE;
        JS_FreeValue(ctx,result);
        if (!drain(s)) return FALSE;
    }
    return TRUE;
}

/* Commit atomically; negative means keep the previous snapshot. */
static int snapshot(Script *s) {
    JSContext *ctx=s->ctx;
    JSValue value=call(s,"render",NULL);
    if (JS_IsNull(value)) return 0;
    if (!JS_IsString(value)) { JS_FreeValue(ctx,value); return -1; }
    size_t len;
    const char *bytes=JS_ToCStringLen(ctx,&len,value);
    JS_FreeValue(ctx,value);
    if (!bytes) return -1;
    int changed=-1;
    if (len<=OUTPUT_LIMIT && !memchr(bytes,0,len) && !interrupt(NULL,s)) {
        if (s->html ? len==(size_t)s->len && !memcmp(bytes,s->html,len) :
            len==s->consumed_len && frame_key(bytes,len)==s->consumed_key) changed=0;
        else {
            char *next=VirtualAlloc(NULL,len+1,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE);
            if (next) {
                memcpy(next,bytes,len+1);
                if (s->html) VirtualFree(s->html,0,MEM_RELEASE);
                s->html=next;
                s->len=(int)len;
                changed=1;
            }
        }
    }
    JS_FreeCString(ctx,bytes);
    return changed;
}

static BOOL collect_request(Script *s) {
    if (!s->web || s->request) return TRUE;
    JSContext *ctx=s->ctx;
    JSValue ref=call(s,"request",NULL);
    if (JS_IsNull(ref)) return TRUE;
    size_t len=0;
    const WCHAR *raw=JS_IsString(ref)?JS_ToCStringLenUTF16(ctx,&len,ref):NULL;
    /* QuickJS wide strings have a length but no trailing NUL. */
    if (raw && len && len<URL_CAP && !wmemchr(raw,0,len) && ++s->requests<=16) {
        s->request=malloc((len+1)*sizeof(WCHAR));
        if (s->request) { wmemcpy(s->request,raw,len); s->request[len]=0; }
    }
    if (raw) JS_FreeCStringUTF16(ctx,raw);
    JS_FreeValue(ctx,ref);
    if (!s->request) return FALSE;
    ref=call(s,"body",NULL);
    if (JS_IsNull(ref)) return TRUE;
    const char *body=JS_IsString(ref)?JS_ToCStringLen(ctx,&len,ref):NULL;
    if (body && len && len<=FORM_LIMIT && strspn(body,"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789%*+_.=&-")==len)
        s->body=_strdup(body);
    JS_FreeCString(ctx,body);
    JS_FreeValue(ctx,ref);
    return s->body!=NULL;
}

static BOOL finish_turn(Script *s,JSValue ret) {
    JSContext *ctx=s->ctx;
    if (JS_IsException(ret)) { stop(s); return FALSE; }
    JS_FreeValue(ctx,ret);
    if (!drain(s)) { stop(s); return FALSE; }
    /* Yield only between response jobs. Keep the previous frame and the same
       job quota until the microtask queue is empty, before running timers. */
    if (s->responding && JS_IsJobPending(s->rt)) {
        s->remaining-=now_ms()-s->start;
        if (s->remaining<=0) stop(s);
        else s->due=0;
        return FALSE;
    }
    s->responding=FALSE;
    int changed=snapshot(s);
    if (changed<0) { stop(s); return FALSE; }
    JSValue due=call(s,"due",NULL);
    BOOL idle=JS_IsNull(due);
    BOOL ok=idle || (JS_IsNumber(due) && JS_ToFloat64(ctx,&s->due,due)==0);
    JS_FreeValue(ctx,due);
    JSValue position=call(s,"takeScroll",NULL);
    int32_t y=-1;
    if (!JS_IsNumber(position) || JS_ToInt32(ctx,&y,position)<0 || y< -1 || y>0x3ffffff) ok=FALSE;
    JS_FreeValue(ctx,position);
    if (!idle) {
        JSValue watches=call(s,"observesScroll",NULL);
        if (!JS_IsBool(watches)) ok=FALSE;
        else s->observes_scroll=JS_ToBool(ctx,watches);
        JS_FreeValue(ctx,watches);
    }
    s->remaining-=now_ms()-s->start;
    if (!ok || s->remaining<=0 || !collect_request(s) || interrupt(NULL,s)) stop(s);
    else {
        if (y>=0) s->scroll_to=y+1;
        if (!idle) return changed>0;
        /* Rendering can run getters after drain(). Wake up for their jobs. */
        if (JS_IsJobPending(s->rt)) s->due=0;
        else stop(s);
    }
    return changed>0;
}

/* Input or layout can beat the wake-up. Settle the response first, sharing
   the event deadline so that callbacks cannot overtake pending jobs. */
static BOOL begin_event(Script *s) {
    begin_turn(s,EVENT_MS);
    if (!s->responding) return TRUE;
    int previous=s->jobs;
    s->responding=FALSE;
    if (!drain(s)) { stop(s); return FALSE; }
    s->jobs-=previous; /* Only work done now counts against the new event. */
    return TRUE;
}

static BOOL event(Script *s,const char *op,const char *id,const WCHAR *value) {
    return finish_turn(s,dispatch(s,op,id,value));
}

const WCHAR *script_request(const Script *s) { return s?s->request:NULL; }
const char *script_body(const Script *s) { return s?s->body:NULL; }

BOOL script_scroll(Script *s,int pos,int height,int extent,int width) {
    return script_view(s,&(ScriptView){.pos=pos,.height=height,.extent=extent,.width=width,.scale=96,.scrolled=TRUE});
}
BOOL script_view(Script *s,const ScriptView *v) {
    if (!s || !s->rt || !v || (!s->observes_scroll && !v->count) || !v->scale || v->count<0 ||
        v->count>SCRIPT_BOXES || (v->count && !v->boxes)) return FALSE;
    if (!begin_event(s)) return FALSE;
    JSContext *ctx=s->ctx;
    int32_t data[1+5*SCRIPT_BOXES];
    data[0]=v->dark;
    for (int i=0;i<v->count;i++) {
        const ScriptBox *b=&v->boxes[i];
        int32_t *p=data+1+i*5;
        p[0]=b->id; p[1]=MulDiv(b->bounds.left,96,v->scale); p[2]=MulDiv(b->bounds.top,96,v->scale);
        p[3]=MulDiv(b->bounds.right,96,v->scale); p[4]=MulDiv(b->bounds.bottom,96,v->scale);
    }
    JSValue args[]={JS_NewString(ctx,v->scrolled?"scroll":"view"),JS_NewInt32(ctx,v->pos),JS_NewFloat64(ctx,s->start),
                    JS_NewInt32(ctx,v->height),JS_NewInt32(ctx,v->extent),JS_NewInt32(ctx,v->width),
                    JS_NewArrayBufferCopy(ctx,(uint8_t *)data,(1+v->count*5)*sizeof *data)};
    JSValue ret=JS_IsException(args[0]) || JS_IsException(args[6])?JS_EXCEPTION:JS_Call(ctx,s->dispatch,JS_UNDEFINED,ARRAYSIZE(args),args);
    JS_FreeValue(ctx,args[0]);
    JS_FreeValue(ctx,args[6]);
    return finish_turn(s,ret);
}

BOOL script_response(Script *s,int status,const char *data,size_t size,const WCHAR *url,const WCHAR *mime) {
    if (!s || !s->rt || !s->request) return FALSE;
    JSContext *ctx=s->ctx;
    begin_turn(s,EVENT_MS);
    s->responding=TRUE;
    clear_request(s);
    if (!data || !url || !mime || size>DATA_LIMIT || status<200 || status>599) status=0;
    if (status && size>=3 && !memcmp(data,"\xef\xbb\xbf",3)) { data+=3; size-=3; }
    JSValue args[]={JS_NewString(ctx,"response"),JS_NewInt32(ctx,status),JS_NewFloat64(ctx,s->start),
                    status?JS_NewStringLen(ctx,data,size):JS_NULL,
                    status?JS_NewStringUTF16(ctx,url,wcslen(url)):JS_NULL,
                    status?JS_NewStringUTF16(ctx,mime,wcslen(mime)):JS_NULL};
    BOOL ok=TRUE;
    for (unsigned i=0;i<ARRAYSIZE(args);i++) if (JS_IsException(args[i])) ok=FALSE;
    JSValue ret=ok?JS_Call(ctx,s->dispatch,JS_UNDEFINED,ARRAYSIZE(args),args):JS_EXCEPTION;
    for (unsigned i=0;i<ARRAYSIZE(args);i++) JS_FreeValue(ctx,args[i]);
    return finish_turn(s,ret);
}

Script *script_open(const char *html,int len,const char *external,int extlen) {
    return script_open_at(html,len,external,extlen,NULL,NULL);
}

/* No host handles or caller-supplied buffers. Only expose secure UUIDs on
   HTTPS documents; never fall back to Math.random for this API. */
static JSValue uuid(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv) {
    (void)self; (void)argc; (void)argv;
    static const char hex[]="0123456789abcdef";
    BYTE b[16];
    if (BCryptGenRandom(NULL,b,sizeof b,BCRYPT_USE_SYSTEM_PREFERRED_RNG)!=0)
        return JS_ThrowInternalError(ctx,"Random generator unavailable");
    b[6]=(b[6]&15)|64; b[8]=(b[8]&63)|128;
    char text[36]; int n=0;
    for (int i=0;i<16;i++) {
        if (i==4 || i==6 || i==8 || i==10) text[n++]='-';
        text[n++]=hex[b[i]>>4]; text[n++]=hex[b[i]&15];
    }
    return JS_NewStringLen(ctx,text,n);
}

/* Keep a large bundle out of the JS DOM string. The parser must encounter an
   empty inline body at this exact UTF-16 offset to claim the borrowed source.
   No attribute or string in downloaded markup serves as a source handle. */
static JSValue compact_page(JSContext *ctx,const char *html,int len,const ScriptModules *m,JSValue map,Source *source) {
    unsigned at=m->inline_at,n=m->inline_len;
    int pos=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,html,at,NULL,0);
    if (!pos || JS_SetPropertyStr(ctx,map,"inlineAt",JS_NewInt32(ctx,pos))<0) return JS_EXCEPTION;
    char *small=js_malloc(ctx,len-n);
    if (!small) return JS_EXCEPTION;
    memcpy(small,html,at);
    memcpy(small+at,html+at+n,len-at-n);
    JSValue page=JS_NewStringLen(ctx,small,len-n);
    js_free(ctx,small);
    *source=(Source){html+at,n};
    return page;
}

Script *script_open_at(const char *html,int len,const char *external,int extlen,const WCHAR *url,const ScriptModules *modules) {
    BOOL large=len>SCRIPT_HTML;
    if (!html || len<=0 || len>SCRIPT_APP || extlen<0 || extlen>SCRIPT_BYTES ||
        (extlen>SCRIPT_HTML && (!external || *external)) || (extlen && !external)) return NULL;
    if (large && (extlen || !modules || modules->count || !modules->inline_at || modules->inline_at>=(unsigned)len ||
        modules->inline_len<=SCRIPT_HTML || modules->inline_len>=(unsigned)len-modules->inline_at ||
        len-modules->inline_len>SCRIPT_HTML || memchr(html,0,len))) return NULL;
    if (!extlen && !candidate(html,len)) return NULL;
    Script *s=calloc(1,sizeof(*s));
    if (!s) return NULL;
    s->dispatch=JS_UNDEFINED;
    s->web=url && *url;
    s->remaining=PAGE_MS;
    s->rt=JS_NewRuntime();
    if (!s->rt) goto fail;
    begin_turn(s,large || extlen>384*1024?LARGE_OPEN_MS:OPEN_MS);
    JS_SetMemoryLimit(s->rt,HEAP_LIMIT);
    JS_SetMaxStackSize(s->rt,STACK_LIMIT);
    JS_SetCanBlock(s->rt,false);
    JS_SetInterruptHandler(s->rt,interrupt,s);
    JSContext *ctx=s->ctx=JS_NewContext(s->rt);
    if (!ctx) goto fail;
#ifdef BRISA_PRECOMPILED
    JSValue code=JS_ReadObject(ctx,bridge,sizeof bridge,JS_READ_OBJ_BYTECODE|JS_READ_OBJ_ROM_DATA);
    if (JS_IsException(code)) goto fail;
    JSValue init=JS_EvalFunction(ctx,code);
#else
    JSValue init=JS_Eval(ctx,bridge,sizeof(bridge)-1,"brisa-dom.js",JS_EVAL_TYPE_GLOBAL);
#endif
    if (JS_IsException(init)) goto fail;
    Source table[SCRIPT_FILES]={0};
    JSValue map=large?JS_NewObjectProto(ctx,JS_NULL):sources(ctx,external,extlen,table);
    JSValue page=JS_IsException(map)?JS_EXCEPTION:large?compact_page(ctx,html,len,modules,map,table):JS_NewStringLen(ctx,html,len);
    if (large) modules=NULL;
    JSValue args[]={page,map,
                    JS_NewFloat64(ctx,s->start),url?JS_NewStringUTF16(ctx,url,wcslen(url)):JS_UNDEFINED,
                    url?JS_NewCFunction(ctx,read_network,"",0):JS_UNDEFINED};
    if (!JS_IsException(args[0]) && !JS_IsException(args[1]) && !JS_IsException(args[3]) && !JS_IsException(args[4]))
        s->dispatch=JS_Call(ctx,init,JS_UNDEFINED,ARRAYSIZE(args),args);
    JS_FreeValue(ctx,args[4]);
    JS_FreeValue(ctx,args[0]);
    JS_FreeValue(ctx,args[1]);
    JS_FreeValue(ctx,args[3]);
    JS_FreeValue(ctx,init);
    if (!JS_IsFunction(ctx,s->dispatch) || snapshot(s)<0 || !s->html) goto fail;
    if (url && !_wcsnicmp(url,L"https://",8)) {
        JSValue global=JS_GetGlobalObject(ctx),crypto=JS_NewObject(ctx);
        JSValue generate=JS_NewCFunction(ctx,uuid,"randomUUID",0);
        BOOL ok=!JS_IsException(crypto) && !JS_IsException(generate) &&
            JS_SetPropertyStr(ctx,crypto,"randomUUID",JS_DupValue(ctx,generate))>=0 &&
            JS_SetPropertyStr(ctx,global,"crypto",JS_DupValue(ctx,crypto))>=0;
        JS_FreeValue(ctx,generate); JS_FreeValue(ctx,crypto); JS_FreeValue(ctx,global);
        if (!ok) goto fail;
    }
    if (modules) JS_SetModuleLoaderFunc(s->rt,module_name,load_module,(void *)modules);
    BOOL ran=run_scripts(s,modules,table,extlen?external+extlen:NULL);
    if (modules) JS_SetModuleLoaderFunc(s->rt,NULL,NULL,NULL);
    if (ran) event(s,"ready",NULL,NULL);
    else stop(s);
    return s;
fail:
    script_free(s);
    return NULL;
}

BOOL script_click(Script *s,const char *id) {
    if (!s || !s->rt || !id || !*id || strnlen(id,513)>512) return FALSE;
    return begin_event(s) && event(s,"click",id,NULL);
}
BOOL script_dblclick(Script *s,const char *id) {
    if (!s || !s->rt || !id || !*id || strnlen(id,513)>512) return FALSE;
    return begin_event(s) && event(s,"dblclick",id,NULL);
}

BOOL script_input(Script *s,const char *id,const WCHAR *value) {
    if (!s || !s->rt || !id || !*id || strnlen(id,32)>=32 || !value || wcsnlen(value,SCRIPT_TEXT)>=SCRIPT_TEXT) return FALSE;
    return begin_event(s) && event(s,"input",id,value);
}

BOOL script_tick(Script *s) {
    if (!s || !s->rt || s->due<0 || now_ms()<s->due) return FALSE;
    begin_turn(s,EVENT_MS);
    if (s->responding) return finish_turn(s,JS_UNDEFINED);
    return event(s,"tick",NULL,NULL);
}

BOOL script_active(const Script *s) {
    return s && (s->rt || s->scroll_to);
}

int script_take_scroll(Script *s) {
    if (!s) return -1;
    int pos=s->scroll_to-1;
    s->scroll_to=0;
    return pos;
}

UINT script_delay(Script *s) {
    if (!s || !s->rt || s->due<0) return 0;
    double delay=s->due-now_ms();
    return delay<16?16:delay>60000?60000:(UINT)delay+1;
}
