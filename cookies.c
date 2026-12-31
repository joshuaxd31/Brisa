#include "cookies.h"
#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

enum { COOKIE_MAX = 4096, JAR_MAX = 24 * 1024, SLOTS = 64, SESSION_SECONDS = 3600 };

typedef struct {
    ULONGLONG until;
    WORD bytes, origin_len, path_len, pair_len;
    WCHAR data[]; /* NUL-terminated origin, counted path, then ASCII name=value */
} Cookie;

struct Cookies {
    size_t bytes, count;
    Cookie *items[SLOTS]; /* oldest first, including after replacement */
};

typedef struct {
    const WCHAR *host, *path;
    size_t host_len, path_len, origin_len;
    BOOL secure;
} Target;

static BOOL target(const WCHAR *url, Target *t)
{
    if (!url_valid(url)) return FALSE;
    t->secure = !_wcsnicmp(url, L"https://", 8);
    t->host = url + (t->secure ? 8 : 7);
    t->host_len = *t->host == L'[' ? wcscspn(t->host, L"]") + 1 : wcscspn(t->host, L":/?#");
    if (!t->secure && !(t->host_len == 9 && (!_wcsnicmp(t->host, L"localhost", 9) ||
        !wcsncmp(t->host, L"127.0.0.1", 9))) &&
        !(t->host_len == 5 && !wcsncmp(t->host, L"[::1]", 5))) return FALSE;
    t->path = t->host + wcscspn(t->host, L"/?#");
    t->origin_len = t->path - url;
    if (*t->path != L'/') t->path = L"/";
    t->path_len = wcscspn(t->path, L"?#");
    return TRUE;
}

/* Views into the input header; no working copy of the field or URL. */
typedef struct { const char *p; size_t n; } Field;

static Field take(Field *s, char sep)
{
    const char *end = memchr(s->p, sep, s->n);
    Field part = {s->p, end ? (size_t)(end - s->p) : s->n};
    size_t used = part.n + (end != NULL);
    s->p += used;
    s->n -= used;
    return part;
}

static Field trim(Field s)
{
    while (s.n && (*s.p == ' ' || *s.p == '\t')) { ++s.p; --s.n; }
    while (s.n && (s.p[s.n - 1] == ' ' || s.p[s.n - 1] == '\t')) --s.n;
    return s;
}

static BOOL equals(Field s, const char *word)
{
    return s.n == strlen(word) && !_strnicmp(s.p, word, s.n);
}

static BOOL prefix(Field s, const char *word)
{
    size_t n = strlen(word);
    return s.n >= n && !_strnicmp(s.p, word, n);
}

static BOOL exact_host(const Target *t, Field domain)
{
    if (domain.n && *domain.p == '.') { ++domain.p; --domain.n; }
    if (domain.n != t->host_len) return FALSE;
    for (size_t i = 0; i < domain.n; ++i)
        if (t->host[i] > 127 || tolower(t->host[i]) != tolower(domain.p[i])) return FALSE;
    return TRUE;
}

static BOOL valid_pair(Field name, Field value)
{
    if (!name.n) return FALSE;
    for (size_t i = 0; i < name.n; ++i)
        if (!isalnum(name.p[i]) && !strchr("!#$%&'*+-.^_`|~", name.p[i])) return FALSE;
    if (value.n >= 2 && *value.p == '"' && value.p[value.n - 1] == '"') {
        ++value.p;
        value.n -= 2;
    }
    for (size_t i = 0; i < value.n; ++i)
        if (value.p[i] <= ' ' || strchr("\",;\\", value.p[i])) return FALSE;
    return TRUE;
}

/* Saturate without accepting trailing junk, even for very long Max-Age. */
static int number(Field s, int limit)
{
    if (!s.n) return -1;
    int n = 0;
    for (size_t i = 0; i < s.n; ++i) {
        if (!isdigit(s.p[i])) return -1;
        n = n * 10 + s.p[i] - '0';
        if (n > limit) n = limit;
    }
    return n;
}

static ULONGLONG ticks(FILETIME f)
{
    return ((ULONGLONG)f.dwHighDateTime << 32) | f.dwLowDateTime;
}

/* HTTP dates are UTC. Recognize the RFC 6265 date tokens in wire order,
   including RFC 850 and asctime. Convert once to the monotonic clock. */
static int expires_ms(Field s)
{
    static const char months[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
    SYSTEMTIME date = {0};
    BOOL have_time = FALSE;
    int day = -1, year = -1;
    while (s.n) {
        if (!isalnum(*s.p) && *s.p != ':') { ++s.p; --s.n; continue; }
        Field token = {s.p, 0};
        while (s.n && (isalnum(*s.p) || *s.p == ':')) { ++s.p; --s.n; ++token.n; }
        if (!have_time && memchr(token.p, ':', token.n)) {
            Field h = take(&token, ':'), m = take(&token, ':');
            if (h.n > 2 || m.n > 2 || token.n > 2) return -1;
            int hour = number(h, 99), minute = number(m, 99), second = number(token, 99);
            if (hour < 0 || hour > 23 || minute < 0 || minute > 59 || second < 0 || second > 59) return -1;
            date.wHour = (WORD)hour;
            date.wMinute = (WORD)minute;
            date.wSecond = (WORD)second;
            have_time = TRUE;
        } else if (isdigit(*token.p)) {
            if (day < 0 && token.n <= 2) day = number(token, 99);
            else if (year < 0 && token.n >= 2 && token.n <= 4) year = number(token, 9999);
        } else if (!date.wMonth && token.n >= 3) {
            for (int i = 0; i < 12; ++i)
                if (!_strnicmp(token.p, months + i * 3, 3)) date.wMonth = (WORD)(i + 1);
        }
    }
    if (!have_time || day < 1 || year < 0 || !date.wMonth) return -1;
    if (year < 100) year += year < 70 ? 2000 : 1900;
    date.wYear = (WORD)year;
    date.wDay = (WORD)day;
    FILETIME end, now;
    if (!SystemTimeToFileTime(&date, &end)) return -1;
    GetSystemTimeAsFileTime(&now);
    if (ticks(end) <= ticks(now)) return 0;
    ULONGLONG ms = (ticks(end) - ticks(now)) / 10000;
    return ms > SESSION_SECONDS * 1000 ? SESSION_SECONDS * 1000 : (int)ms;
}

typedef struct {
    Field name, value, path;
    int lifetime;
} Parsed;

static BOOL parse(const Target *t, const char *line, Parsed *p)
{
    Field rest = {line, strnlen(line, COOKIE_MAX + 1)};
    if (rest.n > COOKIE_MAX) return FALSE;
    for (size_t i = 0; i < rest.n; ++i)
        if ((line[i] < ' ' && line[i] != '\t') || (unsigned char)line[i] > 126) return FALSE;
    Field pair = take(&rest, ';');
    if (!memchr(pair.p, '=', pair.n)) return FALSE;
    p->name = trim(take(&pair, '='));
    p->value = trim(pair);
    if (!valid_pair(p->name, p->value)) return FALSE;

    BOOL secure = FALSE, http_only = FALSE, domain = FALSE;
    int age = -1, expires = SESSION_SECONDS * 1000;
    while (rest.n) {
        Field arg = take(&rest, ';');
        Field key = trim(take(&arg, '='));
        arg = trim(arg);
        if (equals(key, "Secure")) secure = TRUE;
        else if (equals(key, "HttpOnly")) http_only = TRUE;
        else if (equals(key, "Domain")) {
            if (!exact_host(t, arg)) return FALSE;
            domain = TRUE;
        } else if (equals(key, "Path")) {
            if (memchr(arg.p, '\t', arg.n)) return FALSE;
            p->path = arg.n && *arg.p == '/' ? arg : (Field){0};
        } else if (equals(key, "Max-Age")) {
            BOOL negative = arg.n && *arg.p == '-';
            if (negative) { ++arg.p; --arg.n; }
            int n = number(arg, SESSION_SECONDS);
            if (n >= 0) age = negative ? 0 : n;
        } else if (equals(key, "Expires") && age < 0) {
            int ms = expires_ms(arg);
            if (ms >= 0) expires = ms;
        }
    }
    BOOL host = prefix(p->name, "__Host-");
    BOOL http = prefix(p->name, "__Http-") || prefix(p->name, "__Host-Http-");
    if (secure && !t->secure) return FALSE;
    if ((host || http || prefix(p->name, "__Secure-")) && !secure) return FALSE;
    if (host && (domain || p->path.n != 1)) return FALSE;
    if (http && !http_only) return FALSE;
    p->lifetime = age < 0 ? expires : age * 1000;
    return TRUE;
}

static const WCHAR *path_of(const Cookie *c)
{
    return c->data + c->origin_len + 1;
}

static const char *pair_of(const Cookie *c)
{
    return (const char *)(path_of(c) + c->path_len);
}

static void drop(Cookies *jar, size_t i)
{
    jar->bytes -= jar->items[i]->bytes;
    free(jar->items[i]);
    --jar->count;
    memmove(jar->items + i, jar->items + i + 1, (jar->count - i) * sizeof *jar->items);
}

static void purge(Cookies *jar, ULONGLONG now)
{
    for (size_t i = jar->count; i; --i)
        if (jar->items[i - 1]->until <= now) drop(jar, i - 1);
}

void cookies_set(Cookies **jar, const WCHAR *url, const char *set_cookie)
{
    Target t;
    Parsed p = {0};
    if (!jar || !set_cookie || !target(url, &t) || !parse(&t, set_cookie, &p)) return;
    size_t path_len = p.path.n;
    if (!path_len) {
        /* Default to the directory, excluding its final slash except at root. */
        path_len = t.path_len;
        while (path_len > 1 && t.path[--path_len] != L'/') {}
    }
    size_t pair_len = p.name.n + 1 + p.value.n;
    size_t bytes = sizeof(Cookie) + (t.origin_len + 1 + path_len) * sizeof(WCHAR) + pair_len;
    if (bytes > JAR_MAX - sizeof(Cookies)) return;
    Cookies *j = *jar;
    if (!j) {
        if (!p.lifetime || !(j = calloc(1, sizeof *j))) return;
        j->bytes = sizeof *j;
    }
    ULONGLONG now = GetTickCount64();
    purge(j, now);
    size_t pos = 0;
    for (; pos < j->count; ++pos) {
        const Cookie *old = j->items[pos];
        const char *pair = pair_of(old);
        if (old->path_len != path_len || old->pair_len <= p.name.n || pair[p.name.n] != '=' ||
            memcmp(pair, p.name.p, p.name.n) || !url_same_origin(old->data, url)) continue;
        size_t i = 0;
        while (i < path_len && path_of(old)[i] == (p.path.n ? p.path.p[i] : t.path[i])) ++i;
        if (i == path_len) { drop(j, pos); break; }
    }
    if (!p.lifetime) return;
    /* Reclaim before allocating so that even replacements stay in budget. */
    while (j->count == SLOTS || j->bytes + bytes > JAR_MAX) {
        drop(j, 0);
        if (pos) --pos;
    }
    Cookie *c = malloc(bytes);
    if (!c) {
        if (!*jar) free(j);
        return;
    }
    c->until = now + p.lifetime;
    c->bytes = (WORD)bytes;
    c->origin_len = (WORD)t.origin_len;
    c->path_len = (WORD)path_len;
    c->pair_len = (WORD)pair_len;
    wmemcpy(c->data, url, t.origin_len);
    c->data[t.origin_len] = 0;
    WCHAR *path = c->data + t.origin_len + 1;
    for (size_t i = 0; i < path_len; ++i) path[i] = p.path.n ? p.path.p[i] : t.path[i];
    char *pair = (char *)(path + path_len);
    memcpy(pair, p.name.p, p.name.n);
    pair[p.name.n] = '=';
    memcpy(pair + p.name.n + 1, p.value.p, p.value.n);
    memmove(j->items + pos + 1, j->items + pos, (j->count - pos) * sizeof *j->items);
    j->items[pos] = c;
    ++j->count;
    j->bytes += bytes;
    *jar = j;
}

size_t cookies_get(Cookies *jar, const WCHAR *url, char *out, size_t cap)
{
    if (!out || !cap) return 0;
    *out = 0;
    Target t;
    if (!jar || !target(url, &t)) return 0;
    purge(jar, GetTickCount64());
    const Cookie *matches[SLOTS];
    size_t count = 0, used = 0;
    for (size_t i = 0; i < jar->count; ++i) {
        const Cookie *c = jar->items[i];
        size_t n = c->path_len;
        if (n > t.path_len || wmemcmp(path_of(c), t.path, n) ||
            (n < t.path_len && t.path[n - 1] != '/' && t.path[n] != '/') ||
            !url_same_origin(c->data, url)) continue;
        /* Longest path first; preserve creation order for ties. */
        size_t k = count++;
        while (k && matches[k - 1]->path_len < n) { matches[k] = matches[k - 1]; --k; }
        matches[k] = c;
    }
    for (size_t i = 0; i < count; ++i) {
        const Cookie *c = matches[i];
        if (used + (used ? 2 : 0) + c->pair_len >= cap) break;
        if (used) { out[used++] = ';'; out[used++] = ' '; }
        memcpy(out + used, pair_of(c), c->pair_len);
        used += c->pair_len;
    }
    out[used] = 0;
    return used;
}

void cookies_free(Cookies *jar)
{
    if (!jar) return;
    while (jar->count) free(jar->items[--jar->count]);
    free(jar);
}
