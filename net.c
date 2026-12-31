#include "net.h"
#include <winhttp.h>
#include <wchar.h>

/* Only the network worker touches the synchronous session. */
#ifndef BRISA_MICRO
static HINTERNET session;
#endif

typedef struct {
    const WCHAR *host, *path;
    size_t host_len;
    INTERNET_PORT port;
    BOOL secure;
} Url;

static BOOL parse_url(const WCHAR *s, Url *u)
{
    if (!s || wcsnlen(s, URL_CAP) == URL_CAP) return FALSE;
    u->secure = !_wcsnicmp(s, L"https://", 8);
    if (!u->secure && _wcsnicmp(s, L"http://", 7)) return FALSE;
    const WCHAR *host = s + (u->secure ? 8 : 7);
    const WCHAR *end = host + wcscspn(host, L"/?#");
    for (const WCHAR *p = host; *p; ++p) {
        if (*p < 32 || *p == 127 || *p == L'\\') return FALSE;
        if (p < end && wcschr(L" @%\"<>{}|^`", *p)) return FALSE;
    }
    const WCHAR *port = host;
    if (*host == L'[') {
        ++host;
        const WCHAR *close = wcschr(host, L']');
        if (!close || close >= end || wmemchr(host, L':', close - host) == NULL ||
            wcsspn(host, L"0123456789abcdefABCDEF:.") != (size_t)(close - host)) return FALSE;
        u->host_len = close - host;
        port = close + 1;
    } else {
        while (port < end && *port != L':') {
            if (*port == L'[' || *port == L']') return FALSE;
            ++port;
        }
        u->host_len = port - host;
    }
    if (!u->host_len || u->host_len > 255) return FALSE;
    u->host = host;
    u->path = end;
    u->port = u->secure ? INTERNET_DEFAULT_HTTPS_PORT : INTERNET_DEFAULT_HTTP_PORT;
    if (port < end) {
        if (*port++ != L':') return FALSE;
        unsigned n = 0;
        for (; port < end; ++port) {
            if (*port < L'0' || *port > L'9') return FALSE;
            n = n * 10 + (*port - L'0');
            if (n > 65535) return FALSE;
        }
        if (!n) return FALSE;
        u->port = (INTERNET_PORT)n;
    }
    return TRUE;
}

BOOL url_valid(const WCHAR *url)
{
    Url u;
    return parse_url(url, &u);
}

BOOL url_same_origin(const WCHAR *a, const WCHAR *b)
{
    Url x, y;
    return parse_url(a, &x) && parse_url(b, &y) && x.secure == y.secure && x.port == y.port &&
        x.host_len == y.host_len && !_wcsnicmp(x.host, y.host, x.host_len);
}

BOOL url_form_target(const WCHAR *origin,const WCHAR *url)
{
    Url u;
    if (!url_same_origin(origin,url) || !parse_url(url,&u)) return FALSE;
    return u.secure || (u.host_len==9 && (!_wcsnicmp(u.host,L"localhost",9) ||
           !wcsncmp(u.host,L"127.0.0.1",9))) || (u.host_len==3 && !wcsncmp(u.host,L"::1",3));
}

/* Remove literal dot segments only, preserving empty segments, query and hash. */
static void normalize(WCHAR *path)
{
    WCHAR *src = path, *dst = path;
    while (*src == L'/') {
        WCHAR *segment = src + 1;
        size_t n = wcscspn(segment, L"/?#");
        src = segment + n;
        if ((n == 1 && *segment == L'.') || (n == 2 && !wcsncmp(segment, L"..", 2))) {
            if (n == 2) while (dst > path && *--dst != L'/') {}
            if (*src != L'/') *dst++ = L'/';
        } else {
            *dst++ = L'/';
            wmemmove(dst, segment, n);
            dst += n;
        }
    }
    wmemmove(dst, src, wcslen(src) + 1);
}

BOOL url_join(const WCHAR *base, const WCHAR *ref, WCHAR out[URL_CAP])
{
    WCHAR buf[URL_CAP];
    Url u;
    if (!ref || !out) return FALSE;
    size_t len = wcsnlen(ref, URL_CAP), prefix = 0;
    if (len == URL_CAP) return FALSE;
    if (ref[wcscspn(ref, L":/?#")] != L':') {
        if (!parse_url(base, &u)) return FALSE;
        const WCHAR *cut = u.path;
        BOOL slash = FALSE;
        if (ref[0] == L'/' && ref[1] == L'/') cut = wcschr(base, L':') + 1;
        else if (!*ref || *ref == L'#') cut += wcscspn(cut, L"#");
        else if (*ref == L'?') cut += wcscspn(cut, L"?#");
        else if (*ref != L'/') {
            cut += wcscspn(cut, L"?#");
            while (cut > u.path && cut[-1] != L'/') --cut;
            slash = cut == u.path;
        }
        prefix = cut - base;
        if (prefix + slash + len >= URL_CAP) return FALSE;
        wmemcpy(buf, base, prefix);
        if (slash) buf[prefix++] = L'/';
    }
    wmemcpy(buf + prefix, ref, len + 1);
    if (!parse_url(buf, &u)) return FALSE;
    normalize(buf + (u.path - buf));
    wmemcpy(out, buf, wcslen(buf) + 1);
    return TRUE;
}

/* Shared by WinHTTP, the static transport and the DLL loader. */
static BOOL net_request(const WCHAR *url, PageRequest *page, const char *json, size_t size, size_t limit,
                        const volatile LONG *generation, LONG expected, Response *out);

BOOL net_get(const WCHAR *url, size_t limit, const volatile LONG *generation, LONG expected, Response *out)
{
    if (!out) return FALSE;
    return net_request(url, NULL, NULL, 0, limit, generation, expected, out);
}

#ifdef BRISA_NET_DLL
__declspec(dllexport)
#endif
BOOL net_document(const WCHAR *url, PageRequest *page, size_t limit,
                  const volatile LONG *generation, LONG expected, Response *out)
{
    if (!out || !page) return FALSE;
    page->verification = FALSE;
    if (page->resource==PAGE_DATA && (page->jar || page->get || page->set || limit>DATA_LIMIT ||
        !url_form_target(page->origin,url))) {
        ZeroMemory(out,sizeof *out);
        return FALSE;
    }
    if (page->form && ((page->resource && page->resource!=PAGE_DATA) || !url_form_target(page->origin,url) ||
                       strnlen(page->form,FORM_LIMIT+1)>FORM_LIMIT || (page->resource==PAGE_DATA &&
                       (!*page->form || page->form[strspn(page->form,"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789%*+_.=&-")])))) {
        ZeroMemory(out,sizeof *out);
        wcscpy(out->error,L"This form needs a secure, same-origin destination.");
        return FALSE;
    }
    return net_request(url,page,NULL,0,limit,generation,expected,out);
}

/* The loader requires the new export for data requests. An older DLL may
   follow cross-origin redirects and must never act as a fallback here. */
#ifdef BRISA_NET_DLL
__declspec(dllexport) BOOL net_data(const WCHAR *url,PageRequest *page,size_t limit,
                                    const volatile LONG *generation,LONG expected,Response *out) {
    return net_document(url,page,limit,generation,expected,out);
}
#endif

static inline BOOL first_party(const PageRequest *page, const WCHAR *url)
{
    return page && page->jar && url_same_origin(page->origin,url);
}

#ifdef BRISA_NET_DLL
__declspec(dllexport)
#endif
BOOL net_post_json(const WCHAR *url, const char *json, size_t size, size_t limit,
                   const volatile LONG *generation, LONG expected, Response *out)
{
    static const WCHAR search[] = L"https://www.youtube.com/youtubei/v1/search?prettyPrint=false";
    if (!out) return FALSE;
    if (!url || wcscmp(url, search) || !json || !size || size > 64 * 1024) {
        ZeroMemory(out, sizeof *out);
        wcscpy(out->error, L"Invalid YouTube search request.");
        return FALSE;
    }
    return net_request(search, NULL, json, size, limit, generation, expected, out);
}

static inline BOOL check_status(Response *out, BOOL post, BOOL verification, PageRequest *page)
{
    if (page && page->resource==PAGE_DATA && !verification) return out->status>=200 && out->status<=599;
    if (page && !page->resource) {
        page->verification = verification;
        /* Error documents are pages too. Never interpret an image, script or
           opaque error payload as a page, even with the challenge header. */
        size_t n=wcscspn(out->mime,L"; \t");
        if ((verification || out->status>=400) &&
            ((n==9 && !_wcsnicmp(out->mime,L"text/html",9)) ||
             (n==21 && !_wcsnicmp(out->mime,L"application/xhtml+xml",21)))) return TRUE;
    }
    if (verification)
        swprintf(out->error, 224, L"HTTP %d: the site requires browser verification but supplied no usable HTML.", out->status);
    else if (post && out->status >= 300 && out->status < 400)
        wcscpy(out->error, L"Blocked a redirect for the YouTube search request.");
    else if (out->status == 403)
        wcscpy(out->error, L"HTTP 403: the server denied access. Check the address or the site's access requirements.");
    else if (out->status == 429)
        wcscpy(out->error, L"HTTP 429: too many requests. Wait before reloading this page.");
    else if (out->status >= 400)
        swprintf(out->error, 224, L"The server returned HTTP error %d.", out->status);
    else return TRUE;
    return FALSE;
}

static inline size_t page_limit(PageRequest *page, Response *out, size_t limit)
{
    return page && (page->verification || out->status>=400) ? min(limit,512u*1024) : limit;
}

#ifndef BRISA_MICRO
static BOOL fail(Response *out, const WCHAR *message)
{
    wcscpy(out->error, message);
    return FALSE;
}

static BOOL network_error(Response *out)
{
    DWORD code = GetLastError();
    switch (code) {
    case ERROR_WINHTTP_TIMEOUT: return fail(out, L"The request timed out.");
    case ERROR_WINHTTP_NAME_NOT_RESOLVED: return fail(out, L"Server not found.");
    case ERROR_WINHTTP_CANNOT_CONNECT: return fail(out, L"Could not connect to the server.");
    case ERROR_WINHTTP_SECURE_FAILURE: return fail(out, L"Could not verify the secure connection.");
    default:
        swprintf(out->error, 224, L"Network error (WinHTTP %lu).", code);
        return FALSE;
    }
}

void net_close(void)
{
    if (session) WinHttpCloseHandle(session);
    session = NULL;
}

void net_free(Response *out)
{
    if (!out) return;
    if (out->data) VirtualFree(out->data, 0, MEM_RELEASE);
    out->data = NULL;
    out->size = 0;
}

static BOOL open_session(Response *out)
{
    if (session) return TRUE;
    session = WinHttpOpen(L"Mozilla/5.0 (Windows NT 10.0; Win64; x64) Brisa/2.1",
                          WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, NULL, NULL, 0);
    if (!session) return network_error(out);
    DWORD tls = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 | WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
    BOOL configured = WinHttpSetOption(session, WINHTTP_OPTION_SECURE_PROTOCOLS, &tls, sizeof tls);
    if (!configured) {
        tls = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
        configured = WinHttpSetOption(session, WINHTTP_OPTION_SECURE_PROTOCOLS, &tls, sizeof tls);
    }
    if (!configured || !WinHttpSetTimeouts(session, 4000, 5000, 5000, 8000)) {
        network_error(out);
        net_close();
        return FALSE;
    }
    return TRUE;
}

static BOOL cancelled(const volatile LONG *generation, LONG expected, Response *out)
{
    if (!generation || *generation == expected) return FALSE;
    fail(out, L"Request canceled.");
    return TRUE;
}

static BOOL read_body(HINTERNET request, size_t limit, const volatile LONG *generation,
                      LONG expected, Response *out, BOOL *retry)
{
    /* Reserve once. Commit only the next 32 KiB of decompressed output. */
    const size_t chunk = 32768;
    if (limit > SIZE_MAX - 8) return fail(out, L"Invalid download limit.");
    out->data = VirtualAlloc(NULL, limit + 8, MEM_RESERVE, PAGE_READWRITE);
    if (!out->data) return fail(out, L"Not enough memory.");
    size_t committed = 0;
    for (;;) {
        if (cancelled(generation, expected, out)) return FALSE;
        if (committed == out->size) {
            size_t add = limit + 8 - committed;
            if (add > chunk) add = chunk;
            if (!VirtualAlloc(out->data + committed, add, MEM_COMMIT, PAGE_READWRITE))
                return fail(out, L"Not enough memory.");
            committed += add;
        }
        DWORD got;
        if (!WinHttpReadData(request, out->data + out->size, (DWORD)(committed - out->size), &got)) {
            /* Some WinHTTP versions expect raw deflate and abort on a zlib wrapper. */
            if (GetLastError() == (DWORD)E_ABORT) {
                *retry = TRUE;
                return fail(out, L"Could not decompress the response.");
            }
            return network_error(out);
        }
        if (!got) break;
        out->size += got;
        if (out->size > limit) return fail(out, L"The download exceeds the size limit.");
    }
    if (committed - out->size < 8 &&
        !VirtualAlloc(out->data + out->size, 8, MEM_COMMIT, PAGE_READWRITE))
        return fail(out, L"Not enough memory.");
    ZeroMemory(out->data + out->size, 8);
    return !cancelled(generation, expected, out);
}

static BOOL page_headers(HINTERNET request,PageRequest *page,const WCHAR *url,BOOL form)
{
    if (form) {
        const WCHAR *host=wcschr(url,L':')+3;
        WCHAR line[384];
        int n=swprintf(line,ARRAYSIZE(line),L"Content-Type: application/x-www-form-urlencoded\r\nOrigin: %.*ls\r\n",
                       (int)(host-url+wcscspn(host,L"/?#")),url);
        if (n<=0 || !WinHttpAddRequestHeaders(request,line,n,WINHTTP_ADDREQ_FLAG_ADD)) return FALSE;
    }
    if (first_party(page,url) && *page->jar && page->get) {
        char pairs[4097];
        if (page->get(*page->jar,url,pairs,sizeof pairs)) {
            WCHAR line[4112]=L"Cookie: ";
            if (!MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,pairs,-1,line+8,4097) ||
                !WinHttpAddRequestHeaders(request,line,(DWORD)-1,WINHTTP_ADDREQ_FLAG_ADD)) return FALSE;
        }
    }
    return TRUE;
}

static void receive_cookies(HINTERNET request,PageRequest *page,const WCHAR *url,WCHAR *scratch)
{
    if (!first_party(page,url) || !page->set) return;
    DWORD index=0;
    for (unsigned i=0;i<64;i++) {
        DWORD bytes=(URL_CAP+1)*sizeof(WCHAR);
        if (!WinHttpQueryHeaders(request,WINHTTP_QUERY_SET_COOKIE,NULL,scratch,&bytes,&index)) break;
        char line[4097];
        if (WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,scratch,-1,line,sizeof line,NULL,NULL))
            page->set(page->jar,url,line);
    }
}

static BOOL net_request(const WCHAR *url, PageRequest *page, const char *json, size_t size, size_t limit,
                        const volatile LONG *generation, LONG expected, Response *out)
{
    WCHAR host[256], target[URL_CAP + 1];
    HINTERNET connection = NULL, request = NULL;
    BOOL success = FALSE;
    DWORD decompress = WINHTTP_DECOMPRESSION_FLAG_GZIP;
    const char *form=page?page->form:NULL;
    if (!json && !form) decompress |= WINHTTP_DECOMPRESSION_FLAG_DEFLATE;
    const WCHAR *headers = json ?
        L"Content-Type: application/json\r\nOrigin: https://www.youtube.com\r\nAccept-Language: es,en;q=0.6\r\n" :
        L"Accept: */*\r\nAccept-Language: es,en;q=0.6\r\n";
    Url u;
    ZeroMemory(out, sizeof *out);
    if (!parse_url(url, &u)) return fail(out, L"Invalid web address.");
    wcscpy(out->url, url);
    if (cancelled(generation, expected, out) || !open_session(out)) return FALSE;

    unsigned redirects = 0;
    for (;;) {
        if (cancelled(generation, expected, out)) break;
        out->status = 0;
        wmemcpy(host, u.host, u.host_len);
        host[u.host_len] = 0;
        size_t n = wcscspn(u.path, L"#");
        size_t start = *u.path != L'/';
        target[0] = L'/';
        wmemcpy(target + start, u.path, n);
        target[start + n] = 0;
        connection = WinHttpConnect(session, host, u.port, 0);
        if (!connection) goto error;
        request = WinHttpOpenRequest(connection, json || form ? L"POST" : L"GET", target, NULL, NULL, NULL,
                                     u.secure ? WINHTTP_FLAG_SECURE : 0);
        if (!request) goto error;
        DWORD disabled = WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_AUTHENTICATION | WINHTTP_DISABLE_REDIRECTS;
        if (!WinHttpSetOption(request, WINHTTP_OPTION_DISABLE_FEATURE, &disabled, sizeof disabled) ||
            !WinHttpSetOption(request, WINHTTP_OPTION_DECOMPRESSION, &decompress, sizeof decompress)) goto error;
        if (cancelled(generation, expected, out)) break;
        DWORD total=form?(DWORD)strlen(form):(DWORD)size;
        if (page && !page_headers(request,page,out->url,form!=NULL)) goto error;
        if (!WinHttpSendRequest(request, headers, (DWORD)-1, (LPVOID)(form?form:json), total, total, 0)) goto error;
        if (cancelled(generation, expected, out)) break;
        if (!WinHttpReceiveResponse(request, NULL)) goto error;
        if (cancelled(generation, expected, out)) break;
        DWORD status, bytes = sizeof status;
        if (!WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                 NULL, &status, &bytes, NULL)) goto error;
        out->status = (int)status;
        receive_cookies(request,page,out->url,target);
        if (!json && (status == 301 || status == 302 || status == 303 || status == 307 || status == 308)) {
            if (form && status>=307) { fail(out,L"Blocked a redirect that would resend the form."); break; }
            form=NULL;
            if (redirects++ >= 8) {
                fail(out, L"Too many redirects.");
                break;
            }
            BOOL secure = u.secure;
            bytes = URL_CAP * sizeof(WCHAR);
            if (!WinHttpQueryHeaders(request, WINHTTP_QUERY_LOCATION, NULL, target, &bytes, NULL) ||
                !*target || !url_join(out->url, target, target)) {
                fail(out, L"Invalid redirect.");
                break;
            }
            if (page && page->resource==PAGE_DATA && !url_form_target(page->origin,target)) {
                fail(out,L"Blocked a cross-origin data redirect.");
                break;
            }
            if (secure && !_wcsnicmp(target, L"http://", 7)) {
                fail(out, L"Blocked an insecure redirect to HTTP.");
                break;
            }
            wcscpy(out->url, target);
            parse_url(out->url, &u);
        } else {
            bytes = sizeof out->mime;
            if (!WinHttpQueryHeaders(request, WINHTTP_QUERY_CONTENT_TYPE, NULL, out->mime, &bytes, NULL))
                out->mime[0] = 0;
            bytes = sizeof target;
            BOOL verification = WinHttpQueryHeaders(request, WINHTTP_QUERY_CUSTOM, L"cf-mitigated", target, &bytes, NULL)
                                && !_wcsicmp(target, L"challenge");
            if (!check_status(out, json != NULL, verification, page)) break;
            bytes = sizeof target;
            if (WinHttpQueryHeaders(request, WINHTTP_QUERY_CONTENT_ENCODING, NULL, target, &bytes, NULL)
                && *target && _wcsicmp(target, L"identity")) {
                fail(out, L"The server used an unsupported compression method.");
                break;
            }
            BOOL retry = FALSE;
            success = read_body(request, page_limit(page,out,limit), generation, expected, out, &retry);
            if (json || form || !retry || decompress == WINHTTP_DECOMPRESSION_FLAG_GZIP) break;
            decompress = WINHTTP_DECOMPRESSION_FLAG_GZIP;
            net_free(out);
            out->error[0] = out->mime[0] = 0;
        }
        WinHttpCloseHandle(request);
        WinHttpCloseHandle(connection);
        request = connection = NULL;
    }
    goto done;
error:
    network_error(out);
done:
    if (request) WinHttpCloseHandle(request);
    if (connection) WinHttpCloseHandle(connection);
    if (!success) net_free(out);
    return success;
}
#endif
