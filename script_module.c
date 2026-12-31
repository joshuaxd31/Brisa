#include "script.h"

/* The loader owns startup, then hands a completed VM to the UI exactly once.
   Pin the DLL before leaving this lock. Never hold it while running JS. */
static SRWLOCK module_lock=SRWLOCK_INIT;
static struct {
    HMODULE dll;
    unsigned pages;
    __typeof__(&script_open) open;
    __typeof__(&script_open_at) open_at;
    __typeof__(&script_html) html;
    __typeof__(&script_consumed) consumed;
    __typeof__(&script_click) click;
    __typeof__(&script_dblclick) dblclick;
    __typeof__(&script_input) input;
    __typeof__(&script_request) request;
    __typeof__(&script_body) body;
    __typeof__(&script_response) response;
    __typeof__(&script_scroll) scroll;
    __typeof__(&script_view) view;
    __typeof__(&script_take_scroll) take_scroll;
    __typeof__(&script_tick) tick;
    __typeof__(&script_active) active;
    __typeof__(&script_delay) delay;
    __typeof__(&script_free) destroy;
} vm;

static void unload_idle(void) {
    if (vm.dll && !vm.pages) {
        FreeLibrary(vm.dll);
        ZeroMemory(&vm,sizeof vm);
    }
}
static void unpin(void) {
    AcquireSRWLockExclusive(&module_lock);
    --vm.pages;
    unload_idle();
    ReleaseSRWLockExclusive(&module_lock);
}

/* Independent worker reference: no interaction with UI-owned vm or pages. */
int script_imports(const char *source,int len,char names[IMPORT_BYTES]) {
    HMODULE dll=LoadLibraryExW(L"brisa-js.dll",NULL,LOAD_LIBRARY_SEARCH_APPLICATION_DIR|LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!dll) return 0;
    __typeof__(&script_imports) scan=(void *)GetProcAddress(dll,"script_imports");
    int bytes=scan?scan(source,len,names):0;
    FreeLibrary(dll);
    return bytes;
}
Script *script_open(const char *html,int len,const char *external,int extlen) {
    return script_open_at(html,len,external,extlen,NULL,NULL);
}
static BOOL pin_locked(void) {
    if (!vm.dll) {
        vm.dll=LoadLibraryExW(L"brisa-js.dll",NULL,LOAD_LIBRARY_SEARCH_APPLICATION_DIR|LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!vm.dll) return FALSE;
        vm.open=(void *)GetProcAddress(vm.dll,"script_open");
        vm.open_at=(void *)GetProcAddress(vm.dll,"script_open_at");
        vm.html=(void *)GetProcAddress(vm.dll,"script_html");
        vm.consumed=(void *)GetProcAddress(vm.dll,"script_consumed");
        vm.click=(void *)GetProcAddress(vm.dll,"script_click");
        vm.dblclick=(void *)GetProcAddress(vm.dll,"script_dblclick");
        vm.input=(void *)GetProcAddress(vm.dll,"script_input");
        vm.request=(void *)GetProcAddress(vm.dll,"script_request");
        vm.body=(void *)GetProcAddress(vm.dll,"script_body");
        vm.response=(void *)GetProcAddress(vm.dll,"script_response");
        vm.scroll=(void *)GetProcAddress(vm.dll,"script_scroll");
        vm.view=(void *)GetProcAddress(vm.dll,"script_view");
        vm.take_scroll=(void *)GetProcAddress(vm.dll,"script_take_scroll");
        vm.tick=(void *)GetProcAddress(vm.dll,"script_tick");
        vm.active=(void *)GetProcAddress(vm.dll,"script_active");
        vm.delay=(void *)GetProcAddress(vm.dll,"script_delay");
        vm.destroy=(void *)GetProcAddress(vm.dll,"script_free");
        if (!vm.open || !vm.html || !vm.click || !vm.tick || !vm.active || !vm.delay || !vm.destroy) {
            unload_idle();
            return FALSE;
        }
    }
    ++vm.pages;
    return TRUE;
}
Script *script_open_at(const char *html,int len,const char *external,int extlen,const WCHAR *url,const ScriptModules *modules) {
    AcquireSRWLockExclusive(&module_lock);
    BOOL pinned=pin_locked();
    ReleaseSRWLockExclusive(&module_lock);
    if (!pinned) return NULL;
    Script *s=vm.open_at?vm.open_at(html,len,external,extlen,url,modules):vm.open(html,len,external,extlen);
    if (!s) unpin();
    return s;
}
const char *script_html(Script *s,int *len) {
    if (s) return vm.html(s,len);
    if (len) *len=0;
    return NULL;
}
BOOL script_click(Script *s,const char *id) { return s && vm.click(s,id); }
BOOL script_dblclick(Script *s,const char *id) { return s && (vm.dblclick?vm.dblclick(s,id):vm.click(s,id)); }
BOOL script_input(Script *s,const char *id,const WCHAR *value) { return s && vm.input && vm.input(s,id,value); }
const WCHAR *script_request(const Script *s) { return s && vm.request && vm.response?vm.request(s):NULL; }
const char *script_body(const Script *s) { return s && vm.body?vm.body(s):NULL; }
BOOL script_scroll(Script *s,int pos,int height,int extent,int width) {
    return s && vm.scroll && vm.scroll(s,pos,height,extent,width);
}
BOOL script_view(Script *s,const ScriptView *v) {
    if (!s || !v) return FALSE;
    return vm.view?vm.view(s,v):v->scrolled && script_scroll(s,v->pos,v->height,v->extent,v->width);
}
int script_take_scroll(Script *s) { return s && vm.take_scroll?vm.take_scroll(s):-1; }
BOOL script_response(Script *s,int status,const char *data,size_t size,const WCHAR *url,const WCHAR *mime) {
    return s && vm.response && vm.response(s,status,data,size,url,mime);
}
void script_consumed(Script *s) { if (s && vm.consumed) vm.consumed(s); }
BOOL script_tick(Script *s) { return s && vm.tick(s); }
BOOL script_active(const Script *s) { return s && vm.active(s); }
UINT script_delay(Script *s) { return s?vm.delay(s):0; }
void script_free(Script *s) {
    if (!s) return;
    vm.destroy(s);
    unpin();
}
