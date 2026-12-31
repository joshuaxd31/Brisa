/* Compile the trusted, local DOM bridge with the very same QuickJS object as
   the DLL. No page or downloaded bytecode is ever passed to JS_ReadObject. */
#include "vendor/quickjs/quickjs.h"
#include <stdio.h>

#define BRISA_COMPILER
#include "bridge.h"

static int compile(JSContext *ctx,const char *source,size_t length,const char *name,const char *path) {
    JSValue code=JS_Eval(ctx,source,length,name,JS_EVAL_TYPE_GLOBAL|JS_EVAL_FLAG_COMPILE_ONLY);
    size_t n=0;
    uint8_t *bytes=JS_IsException(code)?NULL:JS_WriteObject(ctx,&n,code,
        JS_WRITE_OBJ_BYTECODE|JS_WRITE_OBJ_STRIP_SOURCE|JS_WRITE_OBJ_STRIP_DEBUG);
    int status=1;
    FILE *file=bytes && n?fopen(path,"wb"):NULL;
    if (file) {
        size_t written=fwrite(bytes,1,n,file);
        if (!fclose(file) && written==n) status=0;
    }
    js_free(ctx,bytes);
    JS_FreeValue(ctx,code);
    return status;
}

int main(void) {
    JSRuntime *rt=JS_NewRuntime();
    if (!rt) return 1;
    JSContext *ctx=JS_NewContext(rt);
    int status=1;
    if (ctx) {
        status=compile(ctx,bridge,sizeof bridge-1,"brisa-dom.js","dist/dom.bin") ||
            compile(ctx,network_bridge,sizeof network_bridge-1,"brisa-network.js","dist/network.bin");
        JS_FreeContext(ctx);
    }
    JS_FreeRuntime(rt);
    return status;
}
