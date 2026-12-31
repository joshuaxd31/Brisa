#ifndef BRISA_NET_H
#define BRISA_NET_H

#include <windows.h>
#include <stdint.h>

#define URL_CAP 4096

typedef struct {
    unsigned char *data;
    size_t size;
    int status;
    WCHAR url[URL_CAP];
    WCHAR mime[128];
    WCHAR error[224];
} Response;

/* Optional document transport. The loader owns the cookie storage even
   while the networking DLL is unloaded. Ordinary net_get stays stateless. */
struct Cookies;
typedef struct {
    const WCHAR *origin;
    const char *form; /* UTF-8 application/x-www-form-urlencoded, or NULL for GET */
    struct Cookies **jar;
    size_t (*get)(struct Cookies *,const WCHAR *,char *,size_t);
    void (*set)(struct Cookies **,const WCHAR *,const char *);
    BOOL verification;
    int resource; /* FALSE: document, TRUE: subresource, PAGE_DATA: script data */
} PageRequest;
enum { PAGE_DATA=2, DATA_LIMIT=256*1024 };
#define FORM_LIMIT 16384
BOOL net_document(const WCHAR *url, PageRequest *page, size_t limit,
                  const volatile LONG *generation, LONG expected, Response *out);
BOOL net_get(const WCHAR *url, size_t limit, const volatile LONG *generation, LONG expected, Response *out);
/* Public YouTube search continuations only. size counts JSON bytes; limit bounds the response. */
BOOL net_post_json(const WCHAR *url, const char *json, size_t size, size_t limit,
                   const volatile LONG *generation, LONG expected, Response *out);
void net_free(Response *out);
void net_close(void);
#ifdef BRISA_NET_MODULE
DWORD net_idle_timeout(void);
#endif
BOOL url_join(const WCHAR *base, const WCHAR *ref, WCHAR out[URL_CAP]);
BOOL url_valid(const WCHAR *url);
BOOL url_same_origin(const WCHAR *a, const WCHAR *b);
BOOL url_form_target(const WCHAR *origin,const WCHAR *url);

#endif
