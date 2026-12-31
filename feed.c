#include "feed.h"
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { WINDOW_SIZE = 120, TITLE_CAP = 1024, TOKEN_CAP = 8192, BODY_LIMIT = 4 * 1024 * 1024 };
static const char alphabet[] = "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_-";

typedef struct { char id[12]; char *title; } Video;
struct Feed {
    volatile LONG references;
    Video videos[WINDOW_SIZE];
    int count, dropped;
    char version[64], *token;
};

BOOL feed_has_more(const Feed *f) { return f && f->token && f->version[0]; }
int feed_count(const Feed *f) { return f ? f->count : 0; }
int feed_dropped(const Feed *f) { return f ? f->dropped : 0; }
const char *feed_id(const Feed *f, int index)
{
    return f && index >= 0 && index < f->count ? f->videos[index].id : NULL;
}

Feed *feed_retain(Feed *f)
{
    if (f) InterlockedIncrement(&f->references);
    return f;
}

void feed_free(Feed *f)
{
    if (!f || InterlockedDecrement(&f->references)) return;
    for (int i = 0; i < f->count; ++i) free(f->videos[i].title);
    free(f->token);
    free(f);
}

static BOOL append(Feed *f, const char *id, const char *title)
{
    if (f->count == WINDOW_SIZE) {
        if (f->dropped == INT_MAX) return FALSE;
        free(f->videos[0].title);
        memmove(f->videos, f->videos + 1, (WINDOW_SIZE - 1) * sizeof(Video));
        --f->count;
        ++f->dropped;
    }
    Video *v = f->videos + f->count;
    if (!(v->title = _strdup(title))) return FALSE;
    memcpy(v->id, id, sizeof v->id);
    ++f->count;
    return TRUE;
}

/* A bounded cursor over the response. Only the current renderer and the next
   result-list token need scratch space; no JSON tree survives a request. */
typedef struct {
    const char *p, *end;
    Feed *feed;
    const Feed *previous;
    const volatile LONG *generation;
    LONG expected;
    BOOL received;
    char id[12], title[TITLE_CAP], token[TOKEN_CAP];
} Reader;

static BOOL current(const Reader *r) { return !r->generation || *r->generation == r->expected; }

static void space(Reader *r)
{
    while (r->p < r->end && (*r->p == ' ' || *r->p == '\n' || *r->p == '\r' || *r->p == '\t')) ++r->p;
}

static BOOL take(Reader *r, char c)
{
    if (r->p == r->end || *r->p != c) return FALSE;
    ++r->p;
    return TRUE;
}

static int hex4(Reader *r)
{
    if (r->end - r->p < 4) return -1;
    int n = 0;
    for (int i = 0; i < 4; ++i) {
        int c = *r->p++;
        if (c >= '0' && c <= '9') n = n * 16 + c - '0';
        else if ((c | 32) >= 'a' && (c | 32) <= 'f') n = n * 16 + (c | 32) - 'a' + 10;
        else return -1;
    }
    return n;
}

/* Keys, IDs and request fields must fit in full. Only display text can be
   shortened. Escape after decoding, including JSON-escaped '<' and '&'. */
static BOOL string(Reader *r, char *dst, size_t cap, BOOL html)
{
    if (!take(r, '"')) return FALSE;
    size_t n = html ? strlen(dst) : 0;
    while (r->p < r->end) {
        int c = (unsigned char)*r->p++;
        if (c == '"') {
            if (dst) dst[n] = 0;
            return TRUE;
        }
        if (c < 32) return FALSE;
        BOOL unicode = FALSE;
        if (c == '\\') {
            if (r->p == r->end) return FALSE;
            c = (unsigned char)*r->p++;
            if (c == 'u') {
                unicode = TRUE;
                c = hex4(r);
                if (c < 0) return FALSE;
                if (c >= 0xd800 && c <= 0xdbff && r->end - r->p >= 6 && !memcmp(r->p, "\\u", 2)) {
                    r->p += 2;
                    int low = hex4(r);
                    if (low < 0) return FALSE;
                    if (low >= 0xdc00 && low <= 0xdfff) c = 0x10000 + (c - 0xd800) * 1024 + low - 0xdc00;
                    else r->p -= 6;
                }
                if (c >= 0xd800 && c <= 0xdfff) c = 0xfffd;
            } else if (!c || !strchr("\"\\/bfnrt", c)) return FALSE;
            else if (strchr("bfnrt", c)) c = ' ';
        }
        if (!dst) continue;
        if (!html && (c < 32 || c > 126 || n + 1 >= cap)) {
            *dst = 0;
            dst = NULL;
            continue;
        }
        char entity[16];
        const char *escaped = NULL;
        if (html) {
            if (c < 32) c = ' ';
            if (c == '<') escaped = "&lt;";
            else if (c == '>') escaped = "&gt;";
            else if (c == '&') escaped = "&amp;";
            else if (unicode && c > 127) {
                snprintf(entity, sizeof entity, "&#%d;", c);
                escaped = entity;
            }
        }
        size_t add = escaped ? strlen(escaped) : 1;
        if (n + add >= cap) {
            while (!escaped && n && (c & 0xc0) == 0x80) c = (unsigned char)dst[--n];
            dst[n] = 0;
            dst = NULL;
        } else if (escaped) {
            memcpy(dst + n, escaped, add);
            n += add;
        } else dst[n++] = (char)c;
    }
    return FALSE;
}

/* Search filters also contain continuationCommand tokens. Only the one
   inside a continuationItemRenderer advances the results. */
enum Part { SKIP, SEARCH, ITEMS, RICH, VIDEO, ID, LABEL, RUNS, WORDS, MORE, ENDPOINT, COMMAND, TOKEN };

static enum Part member(enum Part part, const char *key)
{
    switch (part) {
    case SEARCH: case ITEMS:
        if (!strcmp(key, "videoRenderer") || !strcmp(key, "compactVideoRenderer") ||
            !strcmp(key, "videoWithContextRenderer") || !strcmp(key, "gridVideoRenderer")) return VIDEO;
        if (!strcmp(key, "richItemRenderer")) return RICH;
        if (!strcmp(key, "continuationItemRenderer")) return MORE;
        if (!strcmp(key, "continuationItems")) return ITEMS;
        if (!strcmp(key, "contents") || !strcmp(key, "twoColumnSearchResultsRenderer") ||
            !strcmp(key, "singleColumnSearchResultsRenderer") || !strcmp(key, "richGridRenderer") ||
            !strcmp(key, "primaryContents") || !strcmp(key, "sectionListRenderer") ||
            !strcmp(key, "itemSectionRenderer") || !strcmp(key, "onResponseReceivedCommands") ||
            !strcmp(key, "onResponseReceivedActions") || !strcmp(key, "appendContinuationItemsAction") ||
            !strcmp(key, "reloadContinuationItemsCommand")) return SEARCH;
        break;
    case RICH: if (!strcmp(key, "content")) return SEARCH; break;
    case VIDEO:
        if (!strcmp(key, "videoId")) return ID;
        if (!strcmp(key, "title")) return LABEL;
        break;
    case LABEL:
        if (!strcmp(key, "runs")) return RUNS;
        if (!strcmp(key, "simpleText")) return WORDS;
        break;
    case RUNS: if (!strcmp(key, "text")) return WORDS; break;
    case MORE: if (!strcmp(key, "continuationEndpoint")) return ENDPOINT; break;
    case ENDPOINT: if (!strcmp(key, "continuationCommand")) return COMMAND; break;
    case COMMAND: if (!strcmp(key, "token")) return TOKEN; break;
    default: break;
    }
    return SKIP;
}

static BOOL video(Reader *r)
{
    Feed *f = r->feed;
    if (strspn(r->id, alphabet) != 11 || !r->title[0] ||
        !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, r->title, -1, NULL, 0)) return TRUE;
    for (int i = 0; i < f->count; ++i)
        if (!strcmp(f->videos[i].id, r->id)) return TRUE;
    /* An earlier row in this same response may already have displaced it. */
    const Feed *old = r->previous;
    if (old) for (int i = 0; i < old->count && i < f->dropped - old->dropped; ++i)
        if (!strcmp(old->videos[i].id, r->id)) return TRUE;
    return append(f, r->id, r->title);
}

static BOOL digits(Reader *r)
{
    const char *start = r->p;
    while (r->p < r->end && *r->p >= '0' && *r->p <= '9') ++r->p;
    return r->p != start;
}

static BOOL value(Reader *r, enum Part part, int depth)
{
    space(r);
    if (depth > 96 || r->p == r->end || !current(r)) return FALSE;
    if (part == TOKEN) {
        if (!string(r, r->token, sizeof r->token, FALSE)) return FALSE;
        if (strspn(r->token, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-.%+/=") != strlen(r->token))
            r->token[0] = 0;
        return !r->previous || r->token[0];
    }
    if (*r->p == '"') {
        if (part == ID) return string(r, r->id, sizeof r->id, FALSE);
        if (part == WORDS) return string(r, r->title, sizeof r->title, TRUE);
        return string(r, NULL, 0, FALSE);
    }
    if (*r->p == '{' || *r->p == '[') {
        BOOL object = *r->p++ == '{';
        char close = object ? '}' : ']';
        if (!object && part == ITEMS) r->received = TRUE;
        if (object && part == VIDEO) r->id[0] = r->title[0] = 0;
        space(r);
        if (take(r, close)) return TRUE;
        do {
            enum Part child = part;
            if (object) {
                char key[48];
                space(r);
                if (!string(r, part == SKIP ? NULL : key, sizeof key, FALSE)) return FALSE;
                space(r);
                if (!take(r, ':')) return FALSE;
                if (part != SKIP) child = member(part, key);
            }
            if (!value(r, child, depth + 1)) return FALSE;
            space(r);
        } while (take(r, ','));
        return take(r, close) && (!object || part != VIDEO || video(r));
    }
    if (r->end - r->p >= 4 && (!memcmp(r->p, "true", 4) || !memcmp(r->p, "null", 4))) { r->p += 4; return TRUE; }
    if (r->end - r->p >= 5 && !memcmp(r->p, "false", 5)) { r->p += 5; return TRUE; }
    take(r, '-');
    if (!take(r, '0') && !digits(r)) return FALSE;
    if (take(r, '.') && !digits(r)) return FALSE;
    if (take(r, 'e') || take(r, 'E')) {
        if (!take(r, '+')) take(r, '-');
        if (!digits(r)) return FALSE;
    }
    return TRUE;
}

static BOOL find(Reader *r, const char *start, const char *name, char separator)
{
    r->p = start;
    size_t n = strlen(name);
    while ((size_t)(r->end - r->p) >= n) {
        const char *p = memchr(r->p, *name, r->end - r->p - n + 1);
        if (!p) break;
        r->p = p + 1;
        if (memcmp(p, name, n)) continue;
        r->p = p + n;
        space(r);
        if (take(r, separator)) { space(r); return TRUE; }
    }
    return FALSE;
}

static Feed *parse(const Response *body, const Feed *old, const volatile LONG *generation, LONG expected)
{
    if (!body || !body->data || !body->size || body->size > BODY_LIMIT) return NULL;
    Feed *f = calloc(1, sizeof *f);
    if (!f) return NULL;
    f->references = 1;
    const char *start = (const char *)body->data;
    Reader r = { .p = start, .end = start + body->size, .feed = f, .previous = old,
                 .generation = generation, .expected = expected };
    if (old) {
        strcpy(f->version, old->version);
        f->dropped = old->dropped;
        for (int i = 0; i < old->count; ++i)
            if (!append(f, old->videos[i].id, old->videos[i].title)) goto fail;
    } else {
        if (find(&r, start, "\"INNERTUBE_CLIENT_VERSION\"", ':') ||
            find(&r, start, "\"INNERTUBE_CONTEXT_CLIENT_VERSION\"", ':')) {
            if (!string(&r, f->version, sizeof f->version, FALSE) ||
                strspn(f->version, "0123456789.") != strlen(f->version)) f->version[0] = 0;
        }
        r.p = start;
        space(&r);
        if (r.p == r.end || (*r.p != '{' && *r.p != '[' && !find(&r, start, "ytInitialData", '=') &&
            !find(&r, start, "[\"ytInitialData\"]", '='))) return f;
    }
    if (!value(&r, SEARCH, 0) || !current(&r)) goto fail;
    space(&r);
    if (old && (!r.received || r.p != r.end)) goto fail;
    if (r.token[0] && f->version[0] && (!old || strcmp(r.token, old->token)))
        if (!(f->token = _strdup(r.token))) goto fail;
    return f;
fail:
    feed_free(f);
    return NULL;
}

Feed *feed_start(const Response *page) { return parse(page, NULL, NULL, 0); }

Feed *feed_more(const Feed *previous, const volatile LONG *generation, LONG expected)
{
    static const WCHAR url[] = L"https://www.youtube.com/youtubei/v1/search?prettyPrint=false";
    if (!feed_has_more(previous) || (generation && *generation != expected)) return NULL;
    char request[TOKEN_CAP + 256];
    int n = snprintf(request, sizeof request,
        "{\"context\":{\"client\":{\"clientName\":\"WEB\",\"clientVersion\":\"%s\"}},\"continuation\":\"%s\"}",
        previous->version, previous->token);
    if (n < 0 || (size_t)n >= sizeof request) return NULL;
    Response body = {0};
    Feed *next = NULL;
    if (net_post_json(url, request, n, BODY_LIMIT, generation, expected, &body) &&
        body.status >= 200 && body.status < 300 && (!generation || *generation == expected))
        next = parse(&body, previous, generation, expected);
    net_free(&body);
    return next;
}

Doc *feed_document(const Feed *f, const WCHAR *url)
{
    static const char heading[] = "<title>YouTube · Results</title><h1>YouTube</h1>"
        "<form action='https://www.youtube.com/results'><input name='search_query' placeholder='Search videos'></form>";
    static const char row[] = "<p><a href='https://www.youtube.com/watch?v=%.11s'>"
        "<img width='120' height='90' src='https://i.ytimg.com/vi/%.11s/default.jpg'> %s</a></p>";
    static const char empty[] = "<p>No supported videos found. Press F5 to refresh or paste a video link.</p>";
    static const char loading[] = "<p><small>Loading more as you scroll…</small></p>";
    static const char end[] = "<p><small>End of results</small></p>";
    if (!f || !url) return NULL;
    size_t capacity = sizeof heading + sizeof empty + sizeof loading + sizeof end;
    for (int i = 0; i < f->count; ++i) capacity += sizeof row + 22 + strlen(f->videos[i].title);
    char *html = malloc(capacity);
    if (!html) return NULL;
    int used = sprintf(html, "%s", heading);
    for (int i = 0; i < f->count; ++i) {
        const Video *v = f->videos + i;
        used += sprintf(html + used, row, v->id, v->id, v->title);
    }
    if (!f->count) used += sprintf(html + used, "%s", empty);
    if (f->count || feed_has_more(f)) used += sprintf(html + used, "%s", feed_has_more(f) ? loading : end);
    Doc *doc = document(html, used, CP_UTF8, url, FALSE);
    free(html);
    if (doc && !f->count) doc->empty_shell=TRUE;
    if (doc && doc->np != f->count) { doc_free(doc); return NULL; }
    return doc;
}
