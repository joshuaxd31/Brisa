#define BRISA_MICRO
#include "net_module.h"
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include "net.c"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <mbedtls/ssl.h>
#include <mbedtls/platform.h>
#include <mbedtls/psa_util.h>
#include <psa/crypto.h>
#include <zlib.h>

/* WinLibs ships DNS_QUERY_RESULT and the import library, but omits the
   SDK's DNS_QUERY_REQUEST v1, DNS_QUERY_CANCEL and function declarations. */
typedef struct {
    ULONG Version;
    PCWSTR QueryName;
    WORD QueryType;
    ULONG64 QueryOptions;
    PVOID pDnsServerList;
    ULONG InterfaceIndex;
    PDNS_QUERY_COMPLETION_ROUTINE pQueryCompletionCallback;
    PVOID pQueryContext;
} QueryRequest;
typedef struct { CHAR Reserved[32]; } QueryCancel;
DNS_STATUS WINAPI DnsQueryEx(QueryRequest *, PDNS_QUERY_RESULT, QueryCancel *);
DNS_STATUS WINAPI DnsCancelQuery(QueryCancel *);

/* The address records and sorted pairs are needed only while dialing. Keep
   their DLLs out of the HTTP/decompress/parse part of a request. */
typedef struct {
    HMODULE dns, ip;
    __typeof__(&DnsQueryEx) query;
    __typeof__(&DnsCancelQuery) cancel;
    __typeof__(&DnsFree) release;
    __typeof__(&CreateSortedAddressPairs) sort;
    __typeof__(&FreeMibTable) free_pairs;
} Resolver;

static BOOL resolver_open(Resolver *a)
{
    a->dns = LoadLibraryExW(L"dnsapi.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    a->ip = LoadLibraryExW(L"iphlpapi.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!a->dns || !a->ip) return FALSE;
    a->query = (void *)GetProcAddress(a->dns, "DnsQueryEx");
    a->cancel = (void *)GetProcAddress(a->dns, "DnsCancelQuery");
    a->release = (void *)GetProcAddress(a->dns, "DnsFree");
    a->sort = (void *)GetProcAddress(a->ip, "CreateSortedAddressPairs");
    a->free_pairs = (void *)GetProcAddress(a->ip, "FreeMibTable");
    return a->query && a->cancel && a->release && a->sort && a->free_pairs;
}

/* Present in WinLibs' import library but missing from its ws2tcpip.h. */
WINSOCK_API_LINKAGE int WSAAPI GetAddrInfoExCancel(LPHANDLE);
WINSOCK_API_LINKAGE int WSAAPI GetAddrInfoExOverlappedResult(LPOVERLAPPED);

enum { IO_SIZE = 8192, LINE_SIZE = 16384, HEADER_LIMIT = 65536 };
typedef struct {
    SOCKET fd;
    BOOL secure;
    mbedtls_ssl_context ssl;
    char host[256];
    INTERNET_PORT port;
    ULONGLONG idle_since;
} Connection;

typedef struct {
    Response *out;
    const volatile LONG *generation;
    LONG expected;
    const char *json;
    size_t json_size;
    PageRequest *page;
    const char *form;
    Connection *conn;
    BOOL reused;
    size_t pos, end;
    unsigned char buf[IO_SIZE];
} Request;

/* Single network worker. Both the TLS context and its BIO target live here,
   never in a caller's stack frame. Discard the old socket before dialing. */
static Connection connection = { .fd = INVALID_SOCKET };
static BOOL winsock_ready, tls_ready;
static mbedtls_ssl_config config;

/* TLS and inflate buffers never outlive the network worker's session. A
   separate heap lets Windows release their pages on idle shutdown. Response
   bodies still use VirtualAlloc and can be handed to the UI independently. */
static HANDLE scratch;
static void *net_calloc(size_t count, size_t size)
{
    if (count && size > SIZE_MAX / count) return NULL;
    if (!scratch) scratch = HeapCreate(0, 0, 0);
    return scratch ? HeapAlloc(scratch, HEAP_ZERO_MEMORY, count * size) : NULL;
}
static void net_release(void *p)
{
    if (p) HeapFree(scratch, 0, p);
}
static voidpf inflate_alloc(voidpf opaque, uInt count, uInt size)
{
    (void)opaque;
    return net_calloc(count, size);
}
static void inflate_free(voidpf opaque, voidpf p)
{
    (void)opaque;
    net_release(p);
}

static void disconnect(Connection *c)
{
    if (c->fd == INVALID_SOCKET) return;
    mbedtls_ssl_free(&c->ssl);
    closesocket(c->fd);
    c->fd = INVALID_SOCKET;
}

/* Reject queued data, EOF and socket errors both on return and before reuse.
   MSG_PEEK is nonblocking, including when the server has gone away. */
static BOOL quiet(Connection *c)
{
    if (c->secure && mbedtls_ssl_check_pending(&c->ssl)) return FALSE;
    char byte;
    return recv(c->fd, &byte, 1, MSG_PEEK) == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK;
}

void net_close(void)
{
    disconnect(&connection);
    if (tls_ready) {
        mbedtls_ssl_config_free(&config);
        mbedtls_psa_crypto_free();
        tls_ready = FALSE;
    }
    if (winsock_ready) WSACleanup();
    winsock_ready = FALSE;
    if (scratch) HeapDestroy(scratch);
    scratch = NULL;
}

void net_free(Response *out)
{
    if (!out) return;
    if (out->data) VirtualFree(out->data, 0, MEM_RELEASE);
    out->data = NULL;
    out->size = 0;
}

static const WCHAR timeout_error[] = L"The request timed out.";
static const WCHAR secure_error[] = L"Could not verify the secure connection.";
static const WCHAR memory_error[] = L"Not enough memory.";
static const WCHAR response_error[] = L"Invalid or incomplete HTTP response.";
static const WCHAR compression_error[] = L"Could not decompress the response.";
static const WCHAR size_error[] = L"The download exceeds the size limit.";

static BOOL fail(Request *r, const WCHAR *message)
{
    if (!r->out->error[0]) wcscpy(r->out->error, message);
    return FALSE;
}

static BOOL active(Request *r)
{
    return !r->generation || *r->generation == r->expected || fail(r, L"Request canceled.");
}

static int wait_ms(Request *r, ULONGLONG deadline)
{
    if (!active(r)) return 0;
    ULONGLONG now = GetTickCount64();
    if (now >= deadline) return fail(r, timeout_error);
    int ms = (int)(deadline - now);
    return r->generation && ms > 75 ? 75 : ms;
}

static ADDRINFOEXW *resolve(Request *r, const WCHAR *name, unsigned port, ULONGLONG until)
{
    WCHAR service[6];
    swprintf(service, 6, L"%u", port);
    ADDRINFOEXW hints = {0}, *addresses = NULL;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    OVERLAPPED op = {0};
    op.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!op.hEvent) { fail(r, memory_error); return NULL; }
    HANDLE cancel = NULL;
    int rc = GetAddrInfoExW(name, service, NS_DNS, NULL, &hints, &addresses, NULL, &op, NULL, &cancel);
    if (rc == WSA_IO_PENDING) {
        DWORD result = WAIT_TIMEOUT;
        int ms;
        while ((ms = wait_ms(r, until)) && (result = WaitForSingleObject(op.hEvent, ms)) == WAIT_TIMEOUT) {}
        if (result != WAIT_OBJECT_0) {
            GetAddrInfoExCancel(&cancel);
            /* Completion owns the overlapped structure until signalled. */
            WaitForSingleObject(op.hEvent, INFINITE);
            fail(r, timeout_error);
        }
        rc = GetAddrInfoExOverlappedResult(&op);
    }
    CloseHandle(op.hEvent);
    if (rc || !addresses || r->out->error[0]) {
        if (addresses) FreeAddrInfoExW(addresses);
        fail(r, L"Server not found.");
        return NULL;
    }
    return addresses;
}

#ifdef BRISA_NET_DLL
static PDNS_QUERY_COMPLETION_ROUTINE dns_done;

__declspec(dllexport) const NetApi *brisa_net_v1(PDNS_QUERY_COMPLETION_ROUTINE done)
{
    static const NetApi api = { net_get, net_free, net_close };
    if (!done) return NULL;
    dns_done = done;
    return &api;
}
#else
static void WINAPI dns_done(void *ctx, PDNS_QUERY_RESULT result)
{
    (void)result;
    SetEvent(ctx);
}
#endif

/* Let the Windows DNS client resolve both families with the system policy.
   NULL without an error asks Winsock to handle the name within the same budget. */
static SOCKADDR_IN6_PAIR *dns_pairs(Resolver *a, Request *r, const WCHAR *name, ULONGLONG until,
                                   SOCKADDR_IN6 **storage, ULONG *count)
{
    const WCHAR *suffix = wcsrchr(name, L'.');
    if (!suffix || !suffix[1] || wcschr(name, L':') || !_wcsicmp(suffix, L".local") ||
        (suffix[1] >= L'0' && suffix[1] <= L'9') || !resolver_open(a)) return NULL;
    QueryRequest q[2] = {0};
    QueryCancel cancel[2] = {0};
    DNS_QUERY_RESULT reply[2] = {0};
    HANDLE done[2] = {0};
    DNS_STATUS status[2] = {0};
    for (int i = 0; i < 2; ++i) {
        done[i] = CreateEventW(NULL, TRUE, FALSE, NULL);
        if (!done[i]) {
            if (i) CloseHandle(done[0]);
            fail(r, memory_error);
            return NULL;
        }
        q[i].Version = DNS_QUERY_REQUEST_VERSION1;
        q[i].QueryName = name;
        q[i].QueryType = i ? DNS_TYPE_AAAA : DNS_TYPE_A;
        q[i].pQueryCompletionCallback = dns_done;
        q[i].pQueryContext = done[i];
        reply[i].Version = DNS_QUERY_RESULTS_VERSION1;
    }
    for (int i = 0; i < 2; ++i) {
        status[i] = a->query(q + i, reply + i, cancel + i);
        if (status[i] != DNS_REQUEST_PENDING) SetEvent(done[i]);
    }
    int ms;
    DWORD rc = WAIT_TIMEOUT;
    while ((ms = wait_ms(r, until)) &&
           (rc = WaitForMultipleObjects(2, done, TRUE, ms)) == WAIT_TIMEOUT) {}
    if (rc != WAIT_OBJECT_0) {
        for (int i = 0; i < 2; ++i)
            if (status[i] == DNS_REQUEST_PENDING && WaitForSingleObject(done[i], 0) == WAIT_TIMEOUT)
                a->cancel(cancel + i);
        /* Cancellation is asynchronous. Keep both requests alive through completion. */
        WaitForMultipleObjects(2, done, TRUE, INFINITE);
        fail(r, timeout_error);
    }
    /* Accept only address records from the answer section for this name or
       its CNAME chain. Leave unusual replies and local aliases to Winsock. */
    ULONG n = 0;
    BOOL fallback = FALSE;
    for (int i = 0; i < 2; ++i) {
        CloseHandle(done[i]);
        if (status[i] == DNS_REQUEST_PENDING) status[i] = reply[i].QueryStatus;
        const WCHAR *owner = name;
        if (!status[i]) for (PDNS_RECORD p = reply[i].pQueryRecords; p; p = p->pNext) {
            if (p->Flags.S.Section != DnsSectionAnswer) continue;
            if (!p->pName || !owner || _wcsicmp(owner, p->pName)) fallback = TRUE;
            if (p->wType == DNS_TYPE_CNAME) owner = p->Data.CNAME.pNameHost;
            if (p->wType == q[i].QueryType) ++n;
        }
    }
    /* CreateSortedAddressPairs accepts up to 500 destinations; IPv4 must
       be represented in IPv4-mapped form while Windows orders the list. */
    SOCKADDR_IN6 *dest = NULL;
    if (active(r) && !r->out->error[0] && n && n <= 500 && !fallback) {
        dest = calloc(n, sizeof *dest);
        if (!dest) fail(r, memory_error);
    }
    ULONG used = 0;
    for (int i = 0; i < 2; ++i) {
        if (!status[i] && dest) for (PDNS_RECORD p = reply[i].pQueryRecords; p; p = p->pNext) {
            if (p->Flags.S.Section != DnsSectionAnswer || p->wType != q[i].QueryType) continue;
            SOCKADDR_IN6 *item = dest + used++;
            item->sin6_family = AF_INET6;
            if (i) memcpy(&item->sin6_addr, &p->Data.AAAA.Ip6Address, sizeof(IN6_ADDR));
            else {
                item->sin6_addr.s6_words[5] = 0xffff;
                memcpy(item->sin6_addr.s6_addr + 12, &p->Data.A.IpAddress, 4);
            }
        }
        if (reply[i].pQueryRecords) a->release(reply[i].pQueryRecords, DnsFreeRecordList);
    }
    if (!dest) return NULL;
    SOCKADDR_IN6_PAIR *pairs = NULL;
    DWORD error = a->sort(NULL, 0, dest, used, 0, &pairs, count);
    if (error || !*count) {
        if (pairs) a->free_pairs(pairs);
        free(dest);
        return NULL;
    }
    *storage = dest;
    return pairs;
}

static BOOL ready(Request *r, BOOL writing, ULONGLONG until)
{
    int ms;
    while ((ms = wait_ms(r, until))) {
        fd_set fds, errors;
        FD_ZERO(&fds);
        FD_SET(r->conn->fd, &fds);
        errors = fds;
        struct timeval timeout = { ms / 1000, (ms % 1000) * 1000 };
        int rc = select(0, writing ? NULL : &fds, writing ? &fds : NULL, &errors, &timeout);
        if (rc) return rc > 0 && !FD_ISSET(r->conn->fd, &errors);
    }
    return FALSE;
}

static BOOL try_address(Request *r, const SOCKADDR *addr, int len, ULONGLONG until)
{
    Connection *c = r->conn;
    c->fd = socket(addr->sa_family, SOCK_STREAM, IPPROTO_TCP);
    if (c->fd == INVALID_SOCKET) return FALSE;
    u_long on = 1;
    if (!ioctlsocket(c->fd, FIONBIO, &on) &&
        (!connect(c->fd, addr, len) ||
         (WSAGetLastError() == WSAEWOULDBLOCK && ready(r, TRUE, until)))) return TRUE;
    closesocket(c->fd);
    c->fd = INVALID_SOCKET;
    return FALSE;
}

static BOOL dial(Request *r, const WCHAR *name, unsigned port)
{
    ULONGLONG until = GetTickCount64() + 4000;
    ULONG count = 0;
    SOCKADDR_IN6 *storage = NULL;
    Resolver api = {0};
    SOCKADDR_IN6_PAIR *pairs = dns_pairs(&api, r, name, until, &storage, &count);
    BOOL fallback = !pairs;
    if (pairs) {
        until = GetTickCount64() + 5000;
        for (ULONG i = 0; i < count && wait_ms(r, until); ++i) {
            SOCKADDR_IN6 to = *pairs[i].DestinationAddress;
            if (IN6_IS_ADDR_V4MAPPED(&to.sin6_addr)) {
                SOCKADDR_IN v4 = { .sin_family = AF_INET, .sin_port = htons((u_short)port) };
                memcpy(&v4.sin_addr, to.sin6_addr.s6_addr + 12, 4);
                if (try_address(r, (SOCKADDR *)&v4, sizeof v4, until)) break;
            } else {
                to.sin6_port = htons((u_short)port);
                if (try_address(r, (SOCKADDR *)&to, sizeof to, until)) break;
            }
        }
        api.free_pairs(pairs);
        free(storage);
    }
    if (api.ip) FreeLibrary(api.ip);
    if (api.dns) FreeLibrary(api.dns);
    if (fallback) {
        if (r->out->error[0] || !wait_ms(r, until)) return FALSE;
        ADDRINFOEXW *addresses = resolve(r, name, port, until);
        if (!addresses) return FALSE;
        until = GetTickCount64() + 5000;
        for (ADDRINFOEXW *a = addresses; a && wait_ms(r, until); a = a->ai_next)
            if (try_address(r, a->ai_addr, (int)a->ai_addrlen, until)) break;
        FreeAddrInfoExW(addresses);
    }
    return r->conn->fd != INVALID_SOCKET || fail(r, L"Could not connect to the server.");
}

/* This only selects candidates from the embedded Mozilla trust store. Mbed TLS
   owns the returned list and performs all chain, time and hostname checks. */
static int find_roots(void *unused, const mbedtls_x509_crt *child, mbedtls_x509_crt **list)
{
    static const struct {
        const unsigned char *name;
        size_t name_len;
        const unsigned char *der;
        size_t der_len;
    } roots[] = {
#include "roots.inc"
    };
    (void)unused;
    *list = NULL;
    for (size_t i = 0; i < sizeof roots / sizeof *roots; ++i) {
        if (child->issuer_raw.len != roots[i].name_len ||
            memcmp(child->issuer_raw.p, roots[i].name, roots[i].name_len)) continue;
        if (!*list) {
            *list = mbedtls_calloc(1, sizeof **list);
            if (!*list) return MBEDTLS_ERR_X509_ALLOC_FAILED;
            mbedtls_x509_crt_init(*list);
        }
        int rc = mbedtls_x509_crt_parse_der_nocopy(*list, roots[i].der, roots[i].der_len);
        if (rc) return rc;
    }
    return 0;
}

static int send_raw(void *ctx, const unsigned char *buf, size_t size)
{
    int n = send(((Connection *)ctx)->fd, (const char *)buf, (int)size, 0);
    if (n > 0) return n;
    return n < 0 && WSAGetLastError() == WSAEWOULDBLOCK ? MBEDTLS_ERR_SSL_WANT_WRITE : MBEDTLS_ERR_SSL_INTERNAL_ERROR;
}

static int recv_raw(void *ctx, unsigned char *buf, size_t size)
{
    int n = recv(((Connection *)ctx)->fd, (char *)buf, (int)size, 0);
    if (n >= 0) return n;
    return WSAGetLastError() == WSAEWOULDBLOCK ? MBEDTLS_ERR_SSL_WANT_READ : MBEDTLS_ERR_SSL_INTERNAL_ERROR;
}

static BOOL retry_io(Request *r, int rc, ULONGLONG until)
{
    return (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE) &&
           ready(r, rc == MBEDTLS_ERR_SSL_WANT_WRITE, until);
}

static BOOL handshake(Request *r, const char *host)
{
    if (!tls_ready) {
        if (mbedtls_platform_set_calloc_free(net_calloc, net_release)) return fail(r, memory_error);
        mbedtls_ssl_config_init(&config);
        if (psa_crypto_init() != PSA_SUCCESS || mbedtls_ssl_config_defaults(&config,
                MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT)) {
            mbedtls_ssl_config_free(&config);
            mbedtls_psa_crypto_free();
            return fail(r, secure_error);
        }
        mbedtls_ssl_conf_rng(&config, mbedtls_psa_get_random, NULL);
        mbedtls_ssl_conf_authmode(&config, MBEDTLS_SSL_VERIFY_REQUIRED);
        mbedtls_ssl_conf_ca_cb(&config, find_roots, NULL);
        tls_ready = TRUE;
    }
    Connection *c = r->conn;
    if (mbedtls_ssl_setup(&c->ssl, &config) || mbedtls_ssl_set_hostname(&c->ssl, host))
        return fail(r, secure_error);
    mbedtls_ssl_set_bio(&c->ssl, c, send_raw, recv_raw, NULL);
    ULONGLONG until = GetTickCount64() + 8000;
    int rc;
    do rc = mbedtls_ssl_handshake(&c->ssl); while (retry_io(r, rc, until));
    if (rc || mbedtls_ssl_get_verify_result(&c->ssl)) return fail(r, secure_error);
    return active(r);
}

static BOOL send_request(Request *r, const unsigned char *request, size_t used)
{
    Connection *c = r->conn;
    ULONGLONG until = GetTickCount64() + 5000;
    for (size_t sent = 0; sent < used;) {
        if (!wait_ms(r, until)) return FALSE;
        const unsigned char *p = request + sent;
        int rc = c->secure ? mbedtls_ssl_write(&c->ssl, p, used - sent) : send_raw(c, p, used - sent);
        if (rc > 0) sent += rc;
        else if (!retry_io(r, rc, until)) return fail(r, L"Could not send the request.");
    }
    return TRUE;
}

static BOOL send_http(Request *r, const Url *url, const char *host, BOOL ipv6)
{
    char utf8[3 * URL_CAP], port[8] = "", post[448] = "", pairs[4097];
    size_t cookies=0;
    PageRequest *page=r->page;
    if (first_party(page,r->out->url) && *page->jar && page->get)
        cookies=page->get(*page->jar,r->out->url,pairs,sizeof pairs);
    int len = (int)wcscspn(url->path, L"#");
    int n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, url->path, len, utf8, sizeof utf8, NULL, NULL);
    if (!n && len) return fail(r, L"Invalid web address.");
    /* The receive buffer is idle until the request has been completely sent. */
    size_t cap = 3 * (size_t)n + 1024 + cookies;
    char *request = cap <= sizeof r->buf ? (char *)r->buf : malloc(cap);
    if (!request) return fail(r, memory_error);
    const char *payload=r->form?r->form:r->json;
    size_t bytes=r->form?strlen(r->form):r->json_size;
    size_t used = payload ? 5 : 4;
    memcpy(request, payload ? "POST " : "GET ", used);
    if (*url->path != L'/') request[used++] = '/';
    static const char hex[] = "0123456789ABCDEF";
    for (int i = 0; i < n; ++i) {
        unsigned char c = utf8[i];
        if (c <= ' ' || c >= 127 || strchr("\"<>`{}|^", c) ||
            (c == '%' && (i + 2 >= n || !isxdigit((unsigned char)utf8[i + 1]) || !isxdigit((unsigned char)utf8[i + 2])))) {
            request[used++] = '%';
            request[used++] = hex[c >> 4];
            request[used++] = hex[c & 15];
        } else request[used++] = (char)c;
    }
    if (url->port != (url->secure ? 443 : 80)) snprintf(port, sizeof port, ":%u", (unsigned)url->port);
    if (r->form) snprintf(post,sizeof post,
        "Content-Type: application/x-www-form-urlencoded\r\nOrigin: %s://%s%s%s%s\r\nContent-Length: %u\r\n",
        url->secure?"https":"http",ipv6?"[":"",host,ipv6?"]":"",port,(unsigned)bytes);
    if (r->json) snprintf(post, sizeof post,
        "Content-Type: application/json\r\nOrigin: https://www.youtube.com\r\nContent-Length: %u\r\n",
        (unsigned)r->json_size);
    int suffix = snprintf(request + used, cap - used,
        " HTTP/1.1\r\nHost: %s%s%s%s\r\nUser-Agent: Mozilla/5.0 (Windows NT 10.0; Win64; x64) Brisa/2.1\r\n"
        "%s%s%s%sAccept: */*\r\nAccept-Language: es,en;q=0.6\r\nAccept-Encoding: gzip, deflate\r\nConnection: keep-alive\r\n\r\n",
        ipv6 ? "[" : "", host, ipv6 ? "]" : "", port, post,
        cookies?"Cookie: ":"",cookies?pairs:"",cookies?"\r\n":"");
    BOOL ok = suffix < 0 || (size_t)suffix >= cap - used ? fail(r, L"Invalid web address.") :
        send_request(r, (unsigned char *)request, used + suffix);
    if (request != (char *)r->buf) free(request);
    return ok && (!payload || send_request(r, (const unsigned char *)payload, bytes));
}

static BOOL open_request(Request *r, const Url *url)
{
    WCHAR name[256];
    char host[256];
    BOOL ipv6 = wmemchr(url->host, L':', url->host_len) != NULL;
    int n = (int)url->host_len;
    if (ipv6) wmemcpy(name, url->host, n);
    else n = IdnToAscii(IDN_USE_STD3_ASCII_RULES, url->host, n, name, 255);
    if (!n) return fail(r, L"Invalid web address.");
    name[n] = 0;
    for (int i = 0; i <= n; ++i) host[i] = (char)name[i];
    Connection *c = r->conn;
    r->reused = c->fd != INVALID_SOCKET && c->secure == url->secure && c->port == url->port &&
                !_stricmp(c->host, host) && GetTickCount64() - c->idle_since < NET_IDLE_MS && quiet(c);
    if (!r->reused) {
        disconnect(c);
        c->secure = url->secure;
        c->port = url->port;
        strcpy(c->host, host);
        if (!dial(r, name, url->port)) return FALSE;
        mbedtls_ssl_init(&c->ssl);
        if (c->secure && !handshake(r, host)) return FALSE;
    }
    return send_http(r, url, host, ipv6);
}

/* Return 0 only for orderly EOF. Unframed TLS bodies require close_notify. */
static int fill(Request *r)
{
    if (!active(r)) return -1;
    if (r->pos < r->end) return (int)(r->end - r->pos);
    Connection *c = r->conn;
    ULONGLONG until = GetTickCount64() + 8000;
    int rc;
    do {
        rc = c->secure ? mbedtls_ssl_read(&c->ssl, r->buf, sizeof r->buf) : recv_raw(c, r->buf, sizeof r->buf);
    } while (retry_io(r, rc, until));
    if (rc == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY || (!rc && !c->secure)) return 0;
    if (rc <= 0) { fail(r, response_error); return -1; }
    r->pos = 0;
    r->end = rc;
    return rc;
}

static BOOL read_line(Request *r, char *line, size_t *budget)
{
    size_t n = 0;
    while (n < LINE_SIZE - 1 && *budget) {
        if (r->pos == r->end && fill(r) <= 0) break;
        --*budget;
        unsigned char c = r->buf[r->pos++];
        if (n && line[n - 1] == '\r') {
            if (c != '\n') break;
            line[n - 1] = 0;
            return TRUE;
        }
        if ((c < 32 && c != '\r' && c != '\t') || c == 127) break;
        line[n++] = (char)c;
    }
    return fail(r, response_error);
}

static BOOL number(const char *s, unsigned base, size_t *out)
{
    size_t n = 0;
    const char *p = s;
    for (; *p; ++p) {
        unsigned d;
        if (*p >= '0' && *p <= '9') d = *p - '0';
        else if (base == 16 && *p >= 'A' && *p <= 'F') d = *p - 'A' + 10;
        else if (base == 16 && *p >= 'a' && *p <= 'f') d = *p - 'a' + 10;
        else break;
        if (n > (SIZE_MAX - d) / base) return FALSE;
        n = n * base + d;
    }
    if (p == s) return FALSE;
    p += strspn(p, " \t");
    if (*p && !(base == 16 && *p == ';')) return FALSE;
    *out = n;
    return TRUE;
}

typedef struct {
    BOOL chunked, sized, close;
    size_t length;
    int window;
    WCHAR location[URL_CAP];
} Headers;

static BOOL redirect(int code)
{
    return code == 301 || code == 302 || code == 303 || code == 307 || code == 308;
}

static BOOL headers(Request *r, Headers *h)
{
    Response *out = r->out;
    BOOL verification = FALSE;
    size_t budget = HEADER_LIMIT;
    char line[LINE_SIZE];
    do {
        if (!read_line(r, line, &budget)) return FALSE;
        if ((strncmp(line, "HTTP/1.1 ", 9) && strncmp(line, "HTTP/1.0 ", 9)) ||
            strspn(line + 9, "0123456789") != 3 || (line[12] && line[12] != ' ')) return fail(r, response_error);
        out->status = atoi(line + 9);
        if (line[7] != '1') h->close = TRUE;
        if (out->status < 100 || out->status == 101 || out->status > 599) return fail(r, response_error);
        for (;;) {
            if (!read_line(r, line, &budget)) return FALSE;
            if (!*line) break;
            char *value = strchr(line, ':');
            if (!value || value == line || strcspn(line, " \t") < (size_t)(value - line)) return fail(r, response_error);
            *value++ = 0;
            value += strspn(value, " \t");
            size_t len = strlen(value);
            while (len && (value[len - 1] == ' ' || value[len - 1] == '\t')) value[--len] = 0;
            /* Also decline unknown options and mixed lists containing close. */
            if (!_stricmp(line, "Connection") && _stricmp(value, "keep-alive")) h->close = TRUE;
            if (out->status < 200) continue;
            if (!_stricmp(line, "Content-Type")) {
                if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value, -1, out->mime, 128)) out->mime[0] = 0;
            } else if (!_stricmp(line, "Location") && redirect(out->status)) {
                if (*h->location || !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value, -1, h->location, URL_CAP))
                    return fail(r, L"Invalid redirect.");
            } else if (!_stricmp(line, "cf-mitigated") && !_stricmp(value, "challenge")) verification = TRUE;
            else if (!_stricmp(line,"Set-Cookie") && first_party(r->page,out->url) && r->page->set) {
                if (len<=4096 && active(r)) r->page->set(r->page->jar,out->url,value);
            } else if (redirect(out->status) || (out->status >= 400 && (!r->page || r->page->resource==TRUE))) continue;
            else if (!_stricmp(line, "Content-Length")) {
                if (h->sized || h->chunked || !number(value, 10, &h->length)) return fail(r, response_error);
                h->sized = TRUE;
            } else if (!_stricmp(line, "Transfer-Encoding")) {
                if (h->chunked || h->sized || _stricmp(value, "chunked")) return fail(r, response_error);
                h->chunked = TRUE;
            } else if (!_stricmp(line, "Content-Encoding")) {
                if (h->window) return fail(r, response_error);
                if (!_stricmp(value, "gzip") || !_stricmp(value, "x-gzip")) h->window = 15 + 16;
                else if (!_stricmp(value, "deflate")) h->window = 15;
                else if (_stricmp(value, "identity")) return fail(r, L"The server used an unsupported compression method.");
            }
        }
    } while (out->status < 200);
    if (!check_status(out, r->json != NULL, verification, r->page)) return FALSE;
    if (out->status == 204 || out->status == 304) {
        h->close = TRUE;
        h->sized = TRUE;
        h->length = h->window = h->chunked = 0;
    }
    return TRUE;
}

typedef struct {
    size_t limit, committed;
    z_stream z;
    BOOL complete;
    enum { GIF_OFF, GIF_SCREEN, GIF_BLOCK, GIF_EXT, GIF_DESC, GIF_CODE, GIF_FIRST, GIF_DATA, GIF_DONE } gif;
    size_t next;
} Body;

/* Stop copying at GIF record boundaries, even when split across HTTP chunks.
   next is the end of the next field we need. Leave LZW decoding to photo_decode. */
static unsigned gif_word(const BYTE *p) { return p[0] + 256u * p[1]; }

static BOOL gif_step(Body *b, const Response *out)
{
    const BYTE *p = out->data;
    BYTE c = p[out->size - 1];
    size_t more = 1;
    switch (b->gif) {
    case GIF_SCREEN:
        if (memcmp(p, "GIF87a", 6) && memcmp(p, "GIF89a", 6)) return FALSE;
        if (!gif_word(p + 6) || !gif_word(p + 8)) return FALSE;
        if (p[10] & 128) more += 6u << (p[10] & 7); /* global palette */
        b->gif = GIF_BLOCK;
        break;
    case GIF_BLOCK:
        if (c == 0x21) { b->gif = GIF_EXT; more = 2; } /* label, first size */
        else if (c == 0x2c) { b->gif = GIF_DESC; more = 9; }
        else return FALSE;
        break;
    case GIF_DESC: {
        const BYTE *d = p + out->size - 9;
        unsigned w = gif_word(d + 4), h = gif_word(d + 6);
        if (!w || !h || gif_word(d) + w > gif_word(p + 6) || gif_word(d + 2) + h > gif_word(p + 8))
            return FALSE;
        if (c & 128) more += 6u << (c & 7); /* local palette */
        b->gif = GIF_CODE;
        break;
    }
    case GIF_CODE:
        if (c < 2 || c > 8) return FALSE;
        b->gif = GIF_FIRST;
        break;
    case GIF_FIRST:
        if (!c) return FALSE;
        b->gif = GIF_DATA;
        more += c;
        break;
    case GIF_EXT:
    case GIF_DATA:
        if (!c) b->gif = b->gif == GIF_EXT ? GIF_BLOCK : GIF_DONE;
        more += c;
        break;
    default: return FALSE;
    }
    b->next += more;
    return TRUE;
}

/* Inflate straight into the reserved Response. The extra bytes also let zlib
   process an end marker arriving after exactly 'limit' bytes of output. */
static BOOL consume(Request *r, Body *b, size_t count)
{
    Response *out = r->out;
    z_stream *z = &b->z;
    z->next_in = r->buf + r->pos;
    z->avail_in = (uInt)count;
    r->pos += count;
    while (z->avail_in) {
        if (!active(r)) return FALSE;
        if (b->gif == GIF_DONE) return TRUE; /* r->pos already includes the discarded tail */
        if (out->size == b->committed) {
            size_t add = b->limit + 8 - b->committed;
            if (add > 32768) add = 32768;
            if (!VirtualAlloc(out->data + out->size, add, MEM_COMMIT, PAGE_READWRITE)) return fail(r, memory_error);
            b->committed += add;
        }
        z->next_out = out->data + out->size;
        z->avail_out = (uInt)(b->committed - out->size);
        if (z->state) {
            if (b->complete) return fail(r, compression_error);
            int rc = inflate(z, Z_NO_FLUSH);
            if (rc == Z_STREAM_END) b->complete = TRUE;
            else if (rc != Z_OK) return fail(r, compression_error);
            out->size = b->committed - z->avail_out;
        } else {
            uInt copy = z->avail_in < z->avail_out ? z->avail_in : z->avail_out;
            if (b->gif && copy > b->next - out->size) copy = (uInt)(b->next - out->size);
            memcpy(z->next_out, z->next_in, copy);
            z->next_in += copy;
            z->avail_in -= copy;
            out->size += copy;
            if (b->gif && out->size == b->next && !gif_step(b, out)) return fail(r, response_error);
        }
        if (out->size > b->limit) return fail(r, size_error);
    }
    return TRUE;
}

static BOOL transfer(Request *r, Headers *h, Body *b)
{
    char line[LINE_SIZE];
    size_t remaining = h->length, budget_left = b->limit;
    do {
        size_t budget = HEADER_LIMIT;
        if (h->chunked) {
            if (!read_line(r, line, &budget) || !number(line, 16, &remaining)) return fail(r, response_error);
            if (!remaining) {
                do {
                    if (!read_line(r, line, &budget)) return FALSE;
                    if (*line && (!strchr(line, ':') || !_strnicmp(line, "Connection:", 11))) h->close = TRUE;
                } while (*line);
                break;
            }
        }
        BOOL framed = h->chunked || h->sized;
        if (framed && !h->window && remaining > budget_left) return fail(r, size_error);
        while (!framed || remaining) {
            int n = fill(r);
            if (!n && !framed) break;
            if (n <= 0) return fail(r, response_error);
            size_t take = framed && remaining < (size_t)n ? remaining : (size_t)n;
            if (!h->window) { /* Discarded GIF bytes still count against the download limit. */
                if (take > budget_left) return fail(r, size_error);
                budget_left -= take;
            }
            if (!consume(r, b, take)) return FALSE;
            if (framed) remaining -= take;
        }
        if (h->chunked && (!read_line(r, line, &budget) || *line)) return fail(r, response_error);
    } while (h->chunked);
    if (h->window && !b->complete) return fail(r, compression_error);
    if (b->gif && b->gif != GIF_DONE) return fail(r, response_error);
    return active(r);
}

static BOOL read_body(Request *r, Headers *h, size_t limit)
{
    Response *out = r->out;
    if (limit > SIZE_MAX - 8) return fail(r, L"Invalid download limit.");
    out->data = VirtualAlloc(NULL, limit + 8, MEM_RESERVE, PAGE_READWRITE);
    if (!out->data) return fail(r, memory_error);
    Body b = { .limit = limit, .z = { .zalloc = inflate_alloc, .zfree = inflate_free } };
    if ((!r->page || r->page->resource!=PAGE_DATA) && !h->window && out->status == 200 && !_wcsnicmp(out->mime, L"image/gif", 9)) {
        const WCHAR *end = out->mime + 9;
        end += wcsspn(end, L" \t");
        if (!*end || *end == L';') { b.gif = GIF_SCREEN; b.next = 13; }
    }
    if (h->window && inflateInit2(&b.z, h->window) != Z_OK) return fail(r, memory_error);
    BOOL ok = transfer(r, h, &b);
    if (h->window) inflateEnd(&b.z);
    if (!ok) return FALSE;
    if (b.committed - out->size < 8 && !VirtualAlloc(out->data + out->size, 8, MEM_COMMIT, PAGE_READWRITE))
        return fail(r, memory_error);
    ZeroMemory(out->data + out->size, 8);
    return active(r);
}

static BOOL net_request(const WCHAR *url, PageRequest *page, const char *json, size_t size, size_t limit,
                        const volatile LONG *generation, LONG expected, Response *out)
{
    ZeroMemory(out, sizeof *out);
    Request r = { .out = out, .generation = generation, .expected = expected, .conn = &connection,
                  .json = json, .json_size = size, .page=page, .form=page?page->form:NULL };
    Url u;
    if (!parse_url(url, &u)) return fail(&r, L"Invalid web address.");
    wcscpy(out->url, url);
    if (!active(&r)) return FALSE;
    if (!winsock_ready) {
        WSADATA data;
        if (WSAStartup(MAKEWORD(2, 2), &data)) return fail(&r, L"Could not initialize networking.");
        winsock_ready = TRUE;
    }
    for (unsigned hops = 0; active(&r); ++hops) {
        Headers h = {0};
        out->status = out->mime[0] = 0;
        r.pos = r.end = 0;
        r.reused = FALSE;
        BOOL ok = open_request(&r, &u) && headers(&r, &h);
        /* The server can retire a connection between MSG_PEEK and the GET.
           Replay once, only before receiving even a partial response. */
        if (!json && !r.form && !ok && r.reused && !r.end && active(&r)) {
            disconnect(r.conn);
            out->error[0] = 0;
            ok = open_request(&r, &u) && headers(&r, &h);
        }
        BOOL follow = ok && !json && redirect(out->status);
        if (ok && !follow) ok = read_body(&r, &h, page_limit(page,out,limit));
        if (ok && !follow && !h.close && (h.sized || h.chunked) && r.pos == r.end && quiet(r.conn))
            r.conn->idle_since = GetTickCount64();
        else disconnect(r.conn);
        if (!ok) { net_free(out); return FALSE; }
        if (!follow) return TRUE;
        if (r.form && out->status>=307) return fail(&r,L"Blocked a redirect that would resend the form.");
        r.form=NULL;
        if (hops >= 8) return fail(&r, L"Too many redirects.");
        if (!*h.location || !url_join(out->url, h.location, h.location)) return fail(&r, L"Invalid redirect.");
        if (page && page->resource==PAGE_DATA && !url_form_target(page->origin,h.location))
            return fail(&r,L"Blocked a cross-origin data redirect.");
        if (u.secure && !_wcsnicmp(h.location, L"http://", 7))
            return fail(&r, L"Blocked an insecure redirect to HTTP.");
        wcscpy(out->url, h.location);
        if (!parse_url(out->url, &u)) return fail(&r, L"Invalid redirect.");
    }
    return FALSE;
}
