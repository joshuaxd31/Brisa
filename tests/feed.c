/* Offline, with Brisa's real document parser. From pestanas:
   gcc -std=c11 -Os tests/feed.c feed.c net.c doc.c layout.c css.c text.c lightweight.c
       -Wl,--wrap,net_post_json -lwinhttp -luser32 -lgdi32 -o feed-test.exe */
#include "../feed.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

#define MORE(token) "{\"continuationItemRenderer\":{\"continuationEndpoint\":{" \
                    "\"continuationCommand\":{\"token\":\"" token "\"}}}}"
static const WCHAR base[] = L"https://www.youtube.com/results?search_query=test";
static const char *reply, *wanted = "A%3D=";
static volatile LONG generation = 5;
static int posts;

BOOL __wrap_net_post_json(const WCHAR *url, const char *json, size_t size, size_t limit,
                          const volatile LONG *gen, LONG expected, Response *out)
{
    ++posts;
    assert(!wcscmp(url, L"https://www.youtube.com/youtubei/v1/search?prettyPrint=false"));
    assert(gen == &generation && *gen == expected && size == strlen(json));
    char request[256];
    snprintf(request, sizeof request, "{\"context\":{\"client\":{\"clientName\":\"WEB\","
             "\"clientVersion\":\"2.20260101.00.00\"}},\"continuation\":\"%s\"}", wanted);
    assert(!strcmp(json, request));
    if (!reply) return FALSE;
    out->status = 200;
    out->size = strlen(reply);
    assert(out->size && out->size <= limit);
    out->data = VirtualAlloc(NULL, out->size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    assert(out->data);
    memcpy(out->data, reply, out->size);
    return TRUE;
}

static void check_document(const Feed *f, const WCHAR *text)
{
    Doc *d = feed_document(f, base);
    assert(d && !d->limited && d->np == feed_count(f) && !wcscmp(d->title, L"YouTube · Results"));
    int fields = 0, pics = 0;
    WCHAR scratch[URL_CAP], url[128];
    for (int i = 0; i < d->nn; ++i) {
        const Node *n = doc_node(d, i);
        if (n->kind == FIELD) {
            assert(!wcscmp(doc_string(d, n->text, scratch), L"Search videos"));
            assert(!wcscmp(doc_string(d, n->value, scratch), L"search_query"));
            assert(!wcscmp(doc_string(d, n->link, scratch), L"https://www.youtube.com/results"));
            ++fields;
        } else if (n->kind == PICTURE) {
            assert(n->value == pics && pics < d->np);
            const char *id = feed_id(f, pics);
            const Picture *p = d->pics + pics++;
            assert(strlen(id) == 11 && p->width == 120 && p->height == 90);
            swprintf(url, 128, L"https://i.ytimg.com/vi/%hs/default.jpg", id);
            assert(!wcscmp(doc_string(d, p->src, scratch), url));
            swprintf(url, 128, L"https://www.youtube.com/watch?v=%hs", id);
            assert(!wcscmp(doc_string(d, n->link, scratch), url));
        }
    }
    assert(pics == d->np && fields == 1);
    assert(doc_find(d, text, -1, 1) >= 0);
    assert(doc_find(d, feed_has_more(f) ? L"Loading more as you scroll…" : L"End of results", -1, 1) >= 0);
    doc_free(d);
}

int main(void)
{
    char variants[] = "{\"contents\":{\"singleColumnSearchResultsRenderer\":{\"contents\":["
        "{\"richItemRenderer\":{\"content\":{\"videoWithContextRenderer\":{\"videoId\":\"01234567891\","
        "\"title\":{\"runs\":[{\"text\":\"Mobile item\"}]}}}}},"
        "{\"compactVideoRenderer\":{\"videoId\":\"01234567892\",\"title\":{\"simpleText\":\"Second\"}}},"
        "{\"adSlotRenderer\":{\"videoRenderer\":{\"videoId\":\"01234567893\",\"title\":{\"simpleText\":\"Ignore\"}}}}]}}}";
    Response alt = { .data=(BYTE *)variants, .size=sizeof variants-1 };
    Feed *mobile=feed_start(&alt);
    assert(mobile && feed_count(mobile)==2);
    check_document(mobile,L"Mobile item");
    feed_free(mobile);
    alt.data=(BYTE *)"<html></html>"; alt.size=13;
    mobile=feed_start(&alt);
    Doc *empty=feed_document(mobile,base);
    assert(empty && empty->empty_shell && !empty->np && doc_find(empty,L"F5",-1,1)>=0);
    doc_free(empty); feed_free(mobile);
    char html[] = "<script>ytcfg.set({\"INNERTUBE_CLIENT_VERSION\" : \"2.20260101.00.00\"});"
        "var ytInitialData = {\n \"contents\" : [ {\"videoRenderer\" : {\"title\": {\"runs\": ["
        "{\"text\":\"\\u003cimg src='x'> & \\uD83D\\uDE80\"},{\"text\":\" café\"}]},\"videoId\":\"aBCdefG-_01\"}},"
        "{\"videoRenderer\":{\"videoId\":\"aBCdefG-_01\",\"title\":{\"simpleText\":\"duplicate\"}}},"
        "{\"videoRenderer\":{\"videoId\":\"aBCdefG-_012\",\"title\":{\"simpleText\":\"too long\"}}},"
        "{\"videoRenderer\":{\"videoId\":\"aBCdefG-'<1\",\"title\":{\"simpleText\":\"invalid\"}}},"
        "{\"videoRenderer\":{\"videoId\":\"aBCdefG-_02\"}}," MORE("A%3D\\u003d") "],"
        "\"header\":{\"continuationCommand\":{\"token\":\"filter\"}}};</script>";
    Response body = { .data = (BYTE *)html, .size = sizeof html - 1 };
    Feed *f = feed_start(&body);
    memset(html, 'x', sizeof html);
    assert(f && feed_count(f) == 1 && feed_has_more(f) && !strcmp(feed_id(f, 0), "aBCdefG-_01"));
    assert(!feed_id(f, -1) && !feed_id(f, 1) && !feed_retain(NULL));
    feed_free(NULL);
    assert(feed_retain(f) == f);
    feed_free(f);
    check_document(f, L"<img src='x'> & \U0001f680 café");
    assert(!feed_more(f, &generation, 4) && posts == 0);
    assert(!feed_more(f, &generation, 5) && posts == 1);
    reply = "{\"error\":{}}";
    assert(!feed_more(f, &generation, 5));
    reply = "{\"continuationItems\":[{\"videoRenderer\":{\"videoId\":\"aBCdefG-_03\"}}]";
    assert(!feed_more(f, &generation, 5));
    reply = "{\"continuationItems\":[" MORE("bad\\\"token") "]}";
    assert(!feed_more(f, &generation, 5));
    reply = "{\"continuationItems\":[" MORE("A%3D=") "]}";
    Feed *end = feed_more(f, &generation, 5);
    assert(end && !feed_has_more(end) && feed_has_more(f));
    feed_free(end);
    reply = "{\"continuationItems\":[" MORE("B") "]}";
    Feed *next = feed_more(f, &generation, 5);
    assert(next && next != f && feed_has_more(next) && feed_count(next) == 1);
    feed_free(f);
    f = next;
    check_document(f, L"café");
    wanted = "B";

    char page[12000];
    for (int batch = 0; batch < 4; ++batch) {
        int n = sprintf(page, "{\"onResponseReceivedCommands\":[{\"appendContinuationItemsAction\":{\n"
                        "\"continuationItems\" : [{\"itemSectionRenderer\":{\"contents\":[");
        for (int i = batch * 50; i <= (batch + 1) * 50; ++i)
            n += sprintf(page + n, "%s{\"videoRenderer\":{\"videoId\":\"%011d\",\"title\":{\"simpleText\":\"row %d\"}}}",
                         i == batch * 50 ? "" : ",", i, i);
        sprintf(page + n, "]}}%s]}}]}", batch == 3 ? "" : batch % 2 ? "," MORE("B") : "," MORE("C"));
        reply = page;
        next = feed_more(f, &generation, 5);
        assert(next && next != f && feed_has_more(f) && feed_has_more(next) == (batch != 3));
        assert(feed_count(f) + feed_dropped(f) == (batch ? batch * 50 + 2 : 1));
        feed_free(f);
        f = next;
        wanted = batch % 2 ? "B" : "C";
        int total = (batch + 1) * 50 + 2;
        assert(feed_count(f) == min(total, 120) && feed_dropped(f) == max(0, total - 120));
        check_document(f, L"row");
    }
    assert(!strcmp(feed_id(f, 0), "00000000081") && !strcmp(feed_id(f, 119), "00000000200"));
    assert(!feed_more(f, &generation, 5));
    feed_free(f);
    puts("feed: OK");
    return 0;
}
