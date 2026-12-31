/* Both factories are fixed, local resources. No caller-supplied bytes are
   accepted by the lazy reader. Use the same bridge in the heap test. */
#ifdef BRISA_PRECOMPILED
static const uint8_t bridge[]={
#embed "dist/dom.bin"
};
static const uint8_t network_bridge[]={
#embed "dist/network.bin"
};
#else
static const char bridge[]={
#embed "script-web.js" suffix(,)
'(',
#embed "script-dom.js" suffix(,)
')',0
};
static const char network_bridge[]={
#embed "script-network.js" suffix(,)
0};
#endif

#ifndef BRISA_COMPILER
static JSValue read_network(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv) {
    (void)self; (void)argc; (void)argv;
#ifdef BRISA_PRECOMPILED
    JSValue code=JS_ReadObject(ctx,network_bridge,sizeof network_bridge,JS_READ_OBJ_BYTECODE|JS_READ_OBJ_ROM_DATA);
    return JS_IsException(code)?code:JS_EvalFunction(ctx,code);
#else
    return JS_Eval(ctx,network_bridge,sizeof network_bridge-1,"brisa-network.js",JS_EVAL_TYPE_GLOBAL);
#endif
}
#endif
