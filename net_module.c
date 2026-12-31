#include "net_module.h"
#define BRISA_MICRO
#include "net.c"  /* URL helpers must also be available before the first request. */

/* Only the loader worker enters this module. An idle timeout is possible
   only between jobs, once all their Response objects have been released. */
static HMODULE module;
static const NetApi *api;
static ULONGLONG last_use;

/* The DNS completion thread can still be returning from SetEvent when the
   worker shuts down. Its return address must stay in the executable. */
static void WINAPI dns_done(void *ctx, PDNS_QUERY_RESULT result)
{
    (void)result;
    SetEvent(ctx);
}

static BOOL open_module(void)
{
    if (module) return TRUE;
    HMODULE dll = LoadLibraryExW(L"brisa-net.dll", NULL,
        LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!dll) return FALSE;
    union { FARPROC proc; NetOpen open; } fn;
    fn.proc = GetProcAddress(dll, "brisa_net_v1");
    if (!fn.open || !(api = fn.open(dns_done))) {
        FreeLibrary(dll);
        return FALSE;
    }
    module = dll;
    return TRUE;
}

static BOOL net_request(const WCHAR *url, PageRequest *page, const char *json, size_t size, size_t limit,
                        const volatile LONG *generation, LONG expected, Response *out)
{
    if (!open_module()) {
        ZeroMemory(out, sizeof *out);
        wcscpy(out->error, L"Could not initialize networking. Check brisa-net.dll.");
        return FALSE;
    }
    BOOL ok;
    if (json) {
        union { FARPROC proc; NetPost post; } fn;
        fn.proc = GetProcAddress(module, "net_post_json");
        if (fn.post) ok = fn.post(url, json, size, limit, generation, expected, out);
        else {
            ZeroMemory(out, sizeof *out);
            wcscpy(out->error, L"Update brisa-net.dll to load more YouTube search results.");
            ok = FALSE;
        }
    } else if (page) {
        union { FARPROC proc; __typeof__(&net_document) document; } fn;
        BOOL data=page->resource==PAGE_DATA;
        fn.proc=GetProcAddress(module,data?"net_data":"net_document");
        if (fn.document) ok=fn.document(url,page,limit,generation,expected,out);
        else if (!page->form && !data) ok=api->get(url,limit,generation,expected,out);
        else {
            ZeroMemory(out,sizeof *out);
            wcscpy(out->error,L"Update brisa-net.dll to use this feature.");
            ok=FALSE;
        }
    } else ok = api->get(url, limit, generation, expected, out);
    last_use = GetTickCount64();
    return ok;
}

void net_free(Response *out)
{
    if (api) api->release(out);
}

DWORD net_idle_timeout(void)
{
    if (!module) return INFINITE;
    ULONGLONG age = GetTickCount64() - last_use;
    return age >= NET_IDLE_MS ? 0 : NET_IDLE_MS - (DWORD)age;
}

void net_close(void)
{
    if (!module) return;
    api->close();
    api = NULL;
    FreeLibrary(module);
    module = NULL;
}
