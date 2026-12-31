#include "../net.h"
#include <assert.h>
#include <string.h>
#include <wchar.h>

#define SEARCH L"https://www.youtube.com/youtubei/v1/search?prettyPrint=false"

/* A stale generation keeps the test offline even if validation regresses. */
static void check(const WCHAR *url, const char *json, size_t size, BOOL valid)
{
    volatile LONG generation = 2;
    Response out;
    memset(&out, 0xa5, sizeof out);
    assert(!net_post_json(url, json, size, 4096, &generation, 1, &out));
    assert(!out.data && !out.size && !out.status && !out.mime[0] && out.error[0]);
    if (valid) {
        assert(!wcscmp(out.url, SEARCH));
        assert(!wcscmp(out.error, L"Request canceled."));
    } else assert(!out.url[0] && wcsstr(out.error, L"Invalid"));
    net_free(&out);
}

int main(void)
{
    assert(url_form_target(SEARCH, L"https://www.youtube.com:443/form"));
    assert(url_form_target(L"http://localhost/",L"http://localhost/save"));
    assert(url_form_target(L"http://[::1]:85/",L"http://[::1]:85/save"));
    assert(!url_form_target(SEARCH,L"https://www.youtube.com:444/form"));
    assert(!url_form_target(L"http://localhost.site/",L"http://localhost.site/save"));
    assert(!url_form_target(L"http://example.org/",L"http://example.org/save"));
    assert(!url_form_target(SEARCH,L"http://127.0.0.1:8080/"));
    static const WCHAR *const blocked[] = {
        NULL, L"", L"http://www.youtube.com/youtubei/v1/search?prettyPrint=false",
        L"https://user@www.youtube.com/youtubei/v1/search?prettyPrint=false",
        L"https://www.youtube.com:443/youtubei/v1/search?prettyPrint=false",
        L"https://www.youtube.com/youtubei/v1/search?prettyprint=false",
        L"https://www.youtube.com/youtubei/v1/browse?prettyPrint=false",
        SEARCH L"#x", SEARCH L"&extra=true"
    };
    static char body[65537];
    memset(body, ' ', sizeof body);
    memcpy(body, "{}", 2);
    for (size_t i = 0; i < sizeof blocked / sizeof *blocked; ++i) check(blocked[i], body, 2, FALSE);
    check(SEARCH, NULL, 2, FALSE);
    check(SEARCH, body, 0, FALSE);
    check(SEARCH, body, sizeof body, FALSE);
    check(SEARCH, body, sizeof body - 1, TRUE);
    net_close();
    check(SEARCH, body, 2, TRUE);
    net_close();
    return 0;
}
