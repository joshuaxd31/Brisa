/* Standalone: gcc -Os -std=c11 tests/dom_lean.c dist/quickjs.o -o <scratch>/dom_lean.exe */
#include "../vendor/quickjs/quickjs.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BRISA_PRECOMPILED
#include "../bridge.h"
static JSRuntime *rt;
static JSContext *ctx;
static JSValue dispatch;

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr,"dom_lean:%d: %s\n",__LINE__,#expr); exit(EXIT_FAILURE); \
} } while (0)

static JSValue eval(const char *js) {
    JSValue v=JS_Eval(ctx,js,strlen(js),"test.js",JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(v)) {
        JSValue err=JS_GetException(ctx);
        fprintf(stderr,"%.120s: %s\n",js,JS_ToCString(ctx,err));
        exit(EXIT_FAILURE);
    }
    return v;
}

static void run(const char *js) { JS_FreeValue(ctx,eval(js)); }

static void send(const char *op,int bytes) {
    JSValue args[]={JS_NewString(ctx,op),JS_NULL,JS_NewInt32(ctx,0)};
    JSValue v=JS_Call(ctx,dispatch,JS_UNDEFINED,3,args);
    JS_FreeValue(ctx,args[0]);
    CHECK(!JS_IsException(v));
    if (bytes>0) {
        size_t n;
        CHECK(JS_IsString(v));
        const char *s=JS_ToCStringLen(ctx,&n,v);
        CHECK(s && n==(size_t)bytes);
        JS_FreeCString(ctx,s);
    }
    JS_FreeValue(ctx,v);
}

static long long heap(void) {
    JSMemoryUsage m;
    JS_ComputeMemoryUsage(rt,&m);
    return m.malloc_size;
}

int main(void) {
    rt=JS_NewRuntime();
    CHECK(rt);
    JS_SetMemoryLimit(rt,16*1024*1024);
    JS_SetMaxStackSize(rt,384*1024);
    ctx=JS_NewContext(rt);
    CHECK(ctx);
    /* Measure the deployed ROM bridge, including the data APIs on an actual
       web origin. Compiling the test source retains debug strings. */
    JSValue code=JS_ReadObject(ctx,bridge,sizeof bridge,JS_READ_OBJ_BYTECODE|JS_READ_OBJ_ROM_DATA);
    CHECK(!JS_IsException(code));
    JSValue start=JS_EvalFunction(ctx,code);
    /* A retained text or attribute slice would also pin the large inline script. */
    JSValue args[]={eval("'<body><p title=\"'+'a'.repeat(1200)+'\">'+'b'.repeat(1200)+"
                         "'</p><script>'+' '.repeat(180000)+'1</script></body>'"),
                     eval("' '.repeat(220000)+'2'"),JS_NewInt32(ctx,0),JS_NewString(ctx,"https://example.org/"),
                     JS_NewCFunction(ctx,read_network,"",0)};
    dispatch=JS_Call(ctx,start,JS_UNDEFINED,5,args);
    JS_FreeValue(ctx,args[4]);
    JS_FreeValue(ctx,args[3]);
    JS_FreeValue(ctx,args[0]);
    JS_FreeValue(ctx,args[1]);
    JS_FreeValue(ctx,start);
    CHECK(JS_IsFunction(ctx,dispatch));
    JS_RunGC(rt);
    JS_SetGCThreshold(rt,SIZE_MAX); /* Probe prompt release without a cycle collection. */
    long long loaded=heap();
    send("next",180001);
    long long first=heap();
    send("next",220001);
    long long drained=heap();
    printf("Brisa bridge: %lld loaded, %lld after inline, %lld drained bytes\n",loaded,first,drained);
    CHECK(loaded-first>170000 && first-drained>210000 && drained<320*1024);
    send("ready",0);
    run("const box=document.body;if(box.firstElementChild.textContent.length!==1200 || "
        "box.firstElementChild.getAttribute('title').length!==1200)throw Error('slices');box.textContent='';"
        "for(let i=0;i<2000;i++)box.appendChild(document.createElement('p'))");
    long long empty=heap();
    run("for(const p of box.children){p.textContent='Hello';p.classList.add('card');p.style.color='red'}");
    send("render",0);
    long long styled=heap();
    run("for(let i=0;i<8;i++){if(box.querySelectorAll('p').length!==2000 || "
        "box.innerHTML!=='<p class=\"card\" style=\"color:red\">Hello</p>'.repeat(2000))throw Error('rows')}");
    CHECK(heap()-styled<64*1024);
    CHECK(empty<1024*1024 && styled<4*1024*1024);
    run("const row=box.children[10], nodes=row.childNodes, first=nodes.item(0);"
        "if(first!==row.firstChild || first!==row.lastChild || first.data!=='Hello')throw Error('identity');"
        "for(let i=0;i<10000;i++)if(row.childNodes!==nodes || nodes[0]!==first)throw Error('live list')");
    CHECK(heap()-styled<64*1024);
    run("const p=box.firstElementChild, list=p.classList, css=p.style, add=list.add, set=css.setProperty;"
        "add('x');set('backgroundColor','blue');p.append('!',document.createElement('b'));"
        "p.lastElementChild.remove();if(p.textContent!=='Hello!' || p.childElementCount || "
        "p.style!==css || p.classList!==list || [...list].join()!=='card,x' || "
        "css.removeProperty('background-color')!=='blue' || css.cssText!=='color:red')throw Error('views');"
        "p.removeAttribute('class');p.removeAttribute('style');add('back');css.color='green';"
        "if(p.className!=='back'||p.getAttribute('style')!=='color:green')throw Error('recreate');"
        "let calls='';setTimeout(()=>{calls+='A';clearTimeout(b);setTimeout(()=>calls+='C',0)},0);"
        "const b=setTimeout(()=>calls+='B',0)");
    send("tick",0);
    run("if(calls!=='A')throw Error('timer cancellation')");
    send("tick",0);
    run("if(calls!=='AC')throw Error('next turn')");
    printf("Brisa DOM: 2000 empty %lld bytes, styled %lld bytes: OK\n",empty,styled);
    long long before=heap();
    run("if (new URL('rel',document.baseURI).href!=='https://example.org/rel'||typeof fetch!=='function')throw Error('lazy network')");
    printf("Brisa network API: %lld bytes on first use\n",heap()-before);
    JS_FreeValue(ctx,dispatch);
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
    return 0;
}
