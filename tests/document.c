#include "../doc.h"
#include "../net.h"
#include "../text.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s: %s\n", __FILE__, __LINE__, __func__, #expr); \
    exit(EXIT_FAILURE); \
} } while (0)
#define SAME(a,b) CHECK(wcscmp((a),(b)) == 0)

static const WCHAR base[] = L"https://example.org/docs/start.html?old=1#top";

static void addresses(void) {
    WCHAR url[URL_CAP], next[URL_CAP];
    CHECK(address_url(L"  example.org/docs/start.html?old=1#top\t", url));
    SAME(url, base);
    CHECK(url_join(url, L"../a/./b?x=1#part", next));
    SAME(next, L"https://example.org/a/b?x=1#part");
    CHECK(url_join(url, L"#here", next));
    SAME(next, L"https://example.org/docs/start.html?old=1#here");
    CHECK(url_join(url, L"?new=2", next));
    SAME(next, L"https://example.org/docs/start.html?new=2");
    CHECK(url_join(url, L"//cdn.example.org/img.png", next));
    SAME(next, L"https://cdn.example.org/img.png");
    CHECK(address_url(L"localhost:8080/a b", url));
    SAME(url, L"http://localhost:8080/a%20b");
    CHECK(address_url(L"caf\u00e9 & tea", url));
    SAME(url, L"https://lite.duckduckgo.com/lite/?q=caf%C3%A9%20%26%20tea");
    CHECK(address_url(L"!w R\u00edo Negro", url));
    SAME(url, L"https://es.wikipedia.org/wiki/R%C3%ADo_Negro");
    CHECK(address_url(L"!yt big buck bunny",url));
    SAME(url,L"https://www.youtube.com/results?search_query=big%20buck%20bunny");
    CHECK(address_url(L" 4Chan /g/ ",url));
    SAME(url,L"https://boards.4chan.org/g/");
    CHECK(address_url(L"4chan /3/",url));
    SAME(url,L"https://boards.4chan.org/3/");
    CHECK(address_url(L"4chan /g/ wiki",url));
    SAME(url,L"https://lite.duckduckgo.com/lite/?q=4chan%20%2Fg%2F%20wiki");
    CHECK(address_url(L"4chan /g/thread/42",url));
    SAME(url,L"https://lite.duckduckgo.com/lite/?q=4chan%20%2Fg%2Fthread%2F42");
    CHECK(address_url(L" YoUTuBe ",url));
    SAME(url,L"https://www.youtube.com/");
    CHECK(address_url(L"youtube.com",url));
    SAME(url,L"https://www.youtube.com/");
    CHECK(address_url(L"!yt",url));
    SAME(url,L"https://www.youtube.com/");
    CHECK(address_url(L"YouTube   café + té",url));
    SAME(url,L"https://www.youtube.com/results?search_query=caf%C3%A9%20%2B%20t%C3%A9");
    CHECK(address_url(L"yt big buck bunny",url));
    SAME(url,L"https://www.youtube.com/results?search_query=big%20buck%20bunny");
    CHECK(address_url(L"m.youtube.com café & té",url));
    SAME(url,L"https://www.youtube.com/results?search_query=caf%C3%A9%20%26%20t%C3%A9");
    CHECK(address_url(L"youtube.com/watch?v=aqz-KE-bpKQ&t=1",url));
    SAME(url,L"https://youtube.com/watch?v=aqz-KE-bpKQ&t=1");
    CHECK(address_url(L"youtubers de ciencia",url));
    SAME(url,L"https://lite.duckduckgo.com/lite/?q=youtubers%20de%20ciencia");
    CHECK(address_url(L"site:python.org tutorial",url));
    SAME(url,L"https://lite.duckduckgo.com/lite/?q=site%3Apython.org%20tutorial");
    CHECK(address_url(L"clima: Madrid",url));
    SAME(url,L"https://lite.duckduckgo.com/lite/?q=clima%3A%20Madrid");
    CHECK(address_url(L"[ejemplo]",url));
    SAME(url,L"https://lite.duckduckgo.com/lite/?q=%5Bejemplo%5D");
    CHECK(url_same_origin(L"https://ES.wikipedia.org:443/a",L"https://es.wikipedia.org/b"));
    CHECK(!url_same_origin(L"https://es.wikipedia.org:8443/a",L"https://es.wikipedia.org/b"));
    CHECK(!url_same_origin(L"https://es.wikipedia.org",L"http://es.wikipedia.org"));
    CHECK(!url_same_origin(L"https://es.wikipedia.org",L"https://es.wikipedia.org.example.org"));
    CHECK(!address_url(L"javascript:alert(1)", url));
    CHECK(!address_url(L"https://a:b@example.org/", url));
    CHECK(!url_join(base, L"file:///local", next));
    CHECK(!url_join(base, L"//user@example.org/", next));
    wmemset(url, 'x', URL_CAP - 1);
    url[URL_CAP - 1] = 0;
    CHECK(!url_join(base, url, next));
}

/* Verify the committed storage and all references before inspecting content. */
static const WCHAR *stored(const Doc *d, int offset) {
    static WCHAR scratch[URL_CAP];
    CHECK(offset >= 0 && offset < d->used);
    int length = d->pool[offset] & 0x7fff;
    int words = (d->pool[offset] & 0x8000) ? (length + 1) / 2 : length + 1;
    CHECK(!offset || (length && length < URL_CAP && offset + 1 + words <= d->used));
    const WCHAR *value = doc_string(d, offset, scratch);
    CHECK(!value[length] && wcslen(value) == (size_t)length);
    return value;
}

static Doc *parse(const char *s, int len, BOOL plain) {
    UINT cp = page_encoding((const unsigned char *)s, len, plain ? L"text/plain" : L"text/html");
    Doc *d = document(s, len, cp, base, plain);
    CHECK(d != NULL);
    CHECK(d->pool_bytes > 0 && d->pool_bytes <= 3 * 1024 * 1024);
    CHECK(d->node_bytes >= 0 && d->node_bytes <= 65536 * (int)sizeof(Node));
    CHECK(d->pic_bytes >= 0 && d->pic_bytes <= 2048 * (int)sizeof(Picture));
    CHECK(d->used > 0 && d->used <= d->pool_bytes / (int)sizeof(WCHAR));
    CHECK(d->nn >= 0 && d->nn <= d->node_bytes / (int)sizeof(Node));
    CHECK(d->np >= 0 && d->np <= d->pic_bytes / (int)sizeof(Picture));
    CHECK(!d->pool[0] && !d->nr && !d->run_bytes);
    for (int i = 0; i < d->nn; ++i) {
        const Node *n = &d->nodes[i];
        stored(d, n->link);
        const WCHAR *text = stored(d, n->text);
        if (n->kind == TEXT_RUN) CHECK(n->count && wcslen(text) == n->count);
        if (n->kind == FIELD) stored(d, n->value<0?-n->value:n->value);
        if (n->kind == PICTURE) CHECK(n->value >= 0 && n->value < d->np);
    }
    for (int i = 0; i < d->np; ++i) {
        stored(d, d->pics[i].src);
        stored(d, d->pics[i].alt);
    }
    return d;
}

static Doc *html(const char *s) {
    Doc *d = parse(s, (int)strlen(s), FALSE);
    CHECK(!d->limited);
    return d;
}

static void text_and_markup(void) {
    Doc *d = html("<head><title>Caf\xc3\xa9 &amp; t&eacute;</title></head><body>"
                  "<!-- <img src=comment>comment -->"
                  "<ScRiPt>if (a < b) x = '<img src=script>secret';</sCrIpT>"
                  "<style>p:before{content:'<img src=style>hidden'}</style>"
                  "<p>Ni&ntilde;o&nbsp;  &amp; caf\xc3\xa9 &#241; &#x1F642; &unknown;</p>");
    SAME(d->title, L"Caf\u00e9 & t\u00e9");
    CHECK(!d->np);
    int i = doc_find(d, L"NI", -1, 1);
    CHECK(i >= 0);
    SAME(stored(d,d->nodes[i].text), L"Ni\u00f1o & caf\u00e9 \u00f1 \xd83d\xde42 &unknown;");
    for (int j = 0; j < d->nn; ++j) CHECK(j == i || d->nodes[j].kind == GAP);
    doc_free(d);

    d = html("<meta charset=windows-1252>caf\xe9 \x80");
    CHECK(d->nn == 1);
    SAME(stored(d,d->nodes[0].text), L"caf\u00e9 \u20ac");
    doc_free(d);
    d = html("<b>caf&eacute;</b><i>ni&ntilde;o!</i><b>&#256;</b>");
    CHECK(d->nn==3 && d->used==11);
    SAME(stored(d,d->nodes[0].text), L"caf\u00e9");
    SAME(stored(d,d->nodes[1].text), L"ni\u00f1o!");
    SAME(stored(d,d->nodes[2].text), L"\u0100");
    doc_free(d);
}

static void links_and_images(void) {
    char body[] = "<head><base href='../assets/'></head><body>"
                  "<a name='old'></a><span id='a&amp;b'></span>"
                  "<a href='next?a=1&amp;b=2'><b>go</b>"
                  "<img src='img/a.png' width=120 height='80' alt='A > B &amp; C'></a>"
                  "<img data-src='lazy.jpg' width='50%' height='99999'>";
    Doc *d = html(body);
    memset(body, 0, sizeof body);
    SAME(d->base, L"https://example.org/assets/");
    CHECK(d->nn == 5 && d->np == 2);
    CHECK(d->nodes[0].kind == ANCHOR && d->nodes[1].kind == ANCHOR);
    /* Layout normally assigns these positions. */
    d->nodes[0].y = 12;
    d->nodes[1].y = 34;
    CHECK(doc_anchor(d, L"old") == 12 && doc_anchor(d, L"a&b") == 34);
    CHECK(doc_anchor(d, L"absent") == -1);
    CHECK(d->nodes[2].kind == TEXT_RUN && d->nodes[2].format == STRONG);
    CHECK(d->nodes[3].kind == PICTURE && d->nodes[3].value == 0);
    CHECK(d->nodes[2].link && d->nodes[2].link == d->nodes[3].link);
    WCHAR url[URL_CAP];
    CHECK(url_join(d->base, stored(d,d->nodes[2].link), url));
    SAME(url, L"https://example.org/assets/next?a=1&b=2");
    const Picture *p = d->pics;
    CHECK(p->width == 120 && p->height == 80);
    SAME(stored(d,p->alt), L"A > B & C");
    CHECK(url_join(d->base, stored(d,p->src), url));
    SAME(url, L"https://example.org/assets/img/a.png");
    CHECK(d->nodes[4].kind == PICTURE && !d->nodes[4].link);
    SAME(stored(d,p[1].src), L"lazy.jpg");
    CHECK(!p[1].width && !p[1].height);
    doc_free(d);
}

static void responsive_images(void) {
    Doc *d=html("<img src=' data:image/gif;base64,AAAA ' data-lazy-src=' small.jpg ' alt='A &amp; B'>"
                "<img src='about:blank' data-srcset='data:image/png;base64,AA 1x, img?a=2&amp;b=3 2x'>"
                "<img srcset='a,b.png 240w, large.png 800w'>"
                "<picture><source srcset='optional.webp'><img src='normal.jpg' srcset='big.png 2x'></picture>"
                "<img src='#' data-lazy-srcset='first.jpg, second.jpg 2x'>"
                "<picture><source type='image/avif' srcset='unsupported.avif'><source type='image/png' "
                "srcset='//cdn.example.org/still.png 1x'><img src='blob:unavailable'></picture>"
                "<img width=1 data-src='pixel.gif'><img srcset='data:image/gif,AA 1x' alt='No image'>");
    CHECK(d->np==6 && doc_find(d,L"No image",-1,1)>=0);
    SAME(stored(d,d->pics[0].src),L"small.jpg");
    SAME(stored(d,d->pics[0].alt),L"A & B");
    SAME(stored(d,d->pics[1].src),L"img?a=2&b=3");
    SAME(stored(d,d->pics[2].src),L"a,b.png");
    SAME(stored(d,d->pics[3].src),L"normal.jpg");
    SAME(stored(d,d->pics[4].src),L"first.jpg");
    SAME(stored(d,d->pics[5].src),L"//cdn.example.org/still.png");
    doc_free(d);
    d=html("<picture><source type='IMAGE/WEBP' srcset='card.webp 1x, big.webp 2x'><img src=card.jpg></picture>"
           "<picture><source type='image/webp' srcset='data:,x'><img src=normal.jpg></picture>"
           "<picture><source type='image/webp' srcset='only.webp'><img src=only.webp></picture>");
    CHECK(d->np==3 && d->pics[0].fallback && !d->pics[1].fallback && !d->pics[2].fallback);
    SAME(stored(d,d->pics[0].src),L"card.webp");
    SAME(stored(d,d->pics[0].fallback),L"card.jpg");
    SAME(stored(d,d->pics[1].src),L"normal.jpg");
    doc_free(d);
}

static void fallback_pages(void) {
    Doc *d=html("<html><head><title>Noticias &amp; m&#xe1;s</title>"
                "<meta name='description' content='Con&#xe9;ctate &amp; comparte.'></head>"
                "<body><noscript><meta http-equiv='refresh' content='0; URL=/?_fb_noscript=1' /></noscript>"
                "<main id='root'><div hidden>secret</div></main><script>boot()</script></body></html>");
    CHECK(doc_find(d,L"Noticias & m\u00e1s",-1,1)>=0 && doc_find(d,L"Con\u00e9ctate & comparte.",-1,1)>=0);
    CHECK(doc_find(d,L"secret",-1,1)<0 && doc_find(d,L"boot",-1,1)<0);
    int i=doc_find(d,L"Open without JavaScript",-1,1);
    CHECK(i>=0);
    SAME(stored(d,d->nodes[i].link),L"https://example.org/?_fb_noscript=1");
    doc_free(d);

    d=html("<head><meta name=description content='unused'><noscript>"
           "<meta HTTP-EQUIV=Refresh content='0 ; url = &quot;../lite?a=1&amp;b=2&quot; '></noscript>"
           "<noscript><p>Enable JavaScript and cookies to continue</p></noscript>");
    CHECK(doc_find(d,L"Enable JavaScript and cookies to continue",-1,1)>=0 && doc_find(d,L"unused",-1,1)<0);
    i=doc_find(d,L"Open without JavaScript",-1,1);
    CHECK(i>=0);
    SAME(stored(d,d->nodes[i].link),L"https://example.org/lite?a=1&b=2");
    doc_free(d);

    d=html("<meta http-equiv=refresh content='0;url=/ordinary'><noscript>"
           "<meta http-equiv=refresh content='0;url=javascript:bad()'>"
           "<meta http-equiv=refresh content='0;url=//other.example/path'>"
           "<meta http-equiv=refresh content='0;url=?old=1#again'>"
           "<meta http-equiv=refresh content='10;url=/later'></noscript>"
           "<template><meta name=description content='unused'><base href='/other/'><style>*{display:none}</style>"
           "<template><img src='hidden'></template></template><div id=empty></div>");
    CHECK(!d->np && doc_find(d,L"Open without JavaScript",-1,1)<0);
    CHECK(doc_find(d,L"no displayable content",-1,1)>=0);
    SAME(d->base,base);
    doc_free(d);

    d=html("<head><title>Directory</title><meta name=description content='unneeded'>"
           "<template><style>*{display:none}</style></template><ol><li><a href='/one'><b>First<li>Second</ol>"
           "<table><tr><th>Header<td><a href='/two'>Cell<tr><td>Next row</table>");
    CHECK(doc_find(d,L"unneeded",-1,1)<0 && doc_find(d,L"2. ",-1,1)>=0);
    i=doc_find(d,L"Second",-1,1);
    CHECK(i>=0 && !d->nodes[i].link && !d->nodes[i].format);
    i=doc_find(d,L"Next row",-1,1);
    CHECK(i>=0 && !d->nodes[i].link && !d->nodes[i].format);
    doc_free(d);

    d=html("<head><title>Title only</title>Body without tags");
    CHECK(doc_find(d,L"Body without tags",-1,1)>=0 && doc_find(d,L"Title only",-1,1)<0);
    doc_free(d);
    d=html("<title>Site</title><form method=post><input type=hidden name=js_challenge></form>");
    CHECK(d->verification && d->empty_shell && doc_find(d,L"browser verification",-1,1)>=0);
    doc_free(d);
    d=html("<title>Site</title><form hidden method=post><input type=hidden name=js_challenge></form>");
    CHECK(d->verification && d->empty_shell && !d->ncontrols);
    doc_free(d);
    d=html("<form><input type=hidden name=js_challenge></form><p>Real content</p>");
    CHECK(!d->verification && !d->empty_shell);
    doc_free(d);
}

static void owned_fallback(void) {
    /* The second pass decommits early input pages before reaching the img or
       deciding whether an empty application needs the metadata fallback. */
    enum { SIZE=320*1024 };
    static const char head[]="<meta property='og:description' content='Public information'>"
                             "<noscript><meta http-equiv=refresh content='0;url=/lite'></noscript>"
                             "<picture><source data-srcset='saved.png 1x, large.png 2x'><!--";
    for (int image=0;image<2;image++) {
        char *buf=VirtualAlloc(NULL,SIZE,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE);
        CHECK(buf);
        memset(buf,' ',SIZE);
        memcpy(buf,head,sizeof head-1);
        const char *tail=image?"--><img></picture>":"--></picture>";
        memcpy(buf+SIZE-strlen(tail),tail,strlen(tail));
        Doc *d=document_owned(buf,SIZE,CP_UTF8,base,NULL,0);
        CHECK(VirtualFree(buf,0,MEM_RELEASE));
        CHECK(d && !d->limited && d->np==image);
        if (image) SAME(stored(d,d->pics[0].src),L"saved.png");
        CHECK((doc_find(d,L"Public information",-1,1)>=0)==!image);
        int i=doc_find(d,L"Open without JavaScript",-1,1);
        CHECK(i>=0);
        SAME(stored(d,d->nodes[i].link),L"https://example.org/lite");
        doc_free(d);
    }
}

static void search_results(void) {
    const char html[]="<a href='//duckduckgo.com/l/?uddg=https%3A%2F%2Fexample.org%2Fcaf%25C3%25A9%3Fx%3D1%26y%3D2%23top&amp;rut=abc'>1</a>"
        "<a href='https://duckduckgo.com/l/?a=1&amp;uddg=https%3A%2F%2Fexample.org%2F%C3%B1'>2</a>"
        "<a href='//duckduckgo.com/l/?uddg=javascript%3Aalert(1)'>3</a>"
        "<a href='//duckduckgo.com/l/?uddg=https%3A%2F%2Fa.org%00x'>4</a>"
        "<a href='//duckduckgo.com/l/?uddg=https%3A%2F%2Fa.org%'>5</a>"
        "<a href='https://example.org/direct'>6</a>"
        "<a href='//duckduckgo.com/l/?uddg=https%3A%2F%2Fduckduckgo.com%2Fy.js%3Fad_domain%3Da.org'>7</a>"
        "<a href='//duckduckgo.com.example.org/l/?uddg=https%3A%2F%2Fa.org'>8</a>";
    Doc *d=document(html,sizeof html-1,CP_UTF8,L"https://lite.duckduckgo.com/lite/?q=cafe",FALSE);
    CHECK(d && d->nn==8);
    SAME(stored(d,d->nodes[0].link),L"https://example.org/caf%C3%A9?x=1&y=2#top");
    SAME(stored(d,d->nodes[1].link),L"https://example.org/\u00f1");
    CHECK(!d->nodes[2].link && !d->nodes[3].link && !d->nodes[4].link);
    SAME(stored(d,d->nodes[5].link),L"https://example.org/direct");
    CHECK(!d->nodes[6].link);
    SAME(stored(d,d->nodes[7].link),L"//duckduckgo.com.example.org/l/?uddg=https%3A%2F%2Fa.org");
    doc_free(d);
    d=parse(html,sizeof html-1,FALSE);
    CHECK(wcsstr(stored(d,d->nodes[0].link),L"/l/?uddg="));
    doc_free(d);
    const char form[]="<form action='/lite/' method=post><input name=q><input name=other></form>"
        "<form action='/other' method=post><input name=q></form>";
    d=document(form,sizeof form-1,CP_UTF8,L"https://lite.duckduckgo.com/lite/?q=python",FALSE);
    CHECK(d);
    int count=0;
    for (int i=0;i<d->nn;i++) if (d->nodes[i].kind==FIELD) {
        SAME(stored(d,d->nodes[i].text),L"Search the web");
        SAME(stored(d,d->nodes[i].link),L"https://lite.duckduckgo.com/lite/");
        SAME(stored(d,d->nodes[i].value),L"q");
        count++;
    }
    CHECK(count==1);
    doc_free(d);
}

static void formats_and_plain(void) {
    Doc *d = html("<strong>A<em>B</em>C</strong><code>D</code><small>E</small>"
                  "<span style='font-style: italic; font-weight: 700'>F</span>G");
    const int formats[] = {STRONG, STRONG|ITALIC, STRONG, MONO, SMALL, ITALIC|STRONG, 0};
    CHECK(d->nn == (int)(sizeof formats / sizeof formats[0]));
    for (int i = 0; i < d->nn; ++i) {
        Node *n = &d->nodes[i];
        CHECK(n->kind == TEXT_RUN && n->format == formats[i]);
        CHECK(n->count == 1 && stored(d,n->text)[0] == 'A' + i);
    }
    doc_free(d);

    const char raw[] = "  <b>&amp;</b>\r\n  <img src=x>";
    d = parse(raw, sizeof raw - 1, TRUE);
    CHECK(!d->np && d->nn == 3 && d->nodes[1].kind == GAP);
    CHECK(d->nodes[0].format == (MONO|PREFORMAT));
    SAME(stored(d,d->nodes[0].text), L"  <b>&amp;</b>");
    SAME(stored(d,d->nodes[2].text), L"  <img src=x>");
    doc_free(d);

    d=html("<video src='clip.mp4'></video><audio><source src='sound.mp3'></audio>"
           "<p>Reproducir audio</p>");
    int i=doc_find(d,L"Play video",-1,1),j=doc_find(d,L"Play audio",-1,1);
    CHECK(i>=0 && j>=0 && doc_find(d,L"Reproducir audio",-1,1)>=0);
    SAME(stored(d,d->nodes[i].link),L"clip.mp4");
    SAME(stored(d,d->nodes[j].link),L"sound.mp3");
    doc_free(d);
}

static void forms(void) {
    Doc *d = html("<form action='../find' method=GET><input type=hidden name=h>"
                  "<input type=search name=q placeholder='A &amp; B'></form>"
                  "<form method=post><input name=post></form><input name=outside>");
    int fields = 0;
    for (int i = 0; i < d->nn; ++i) {
        const Node *n = &d->nodes[i];
        if (n->kind != FIELD) continue;
        ++fields;
        SAME(stored(d,n->text), L"A & B");
        SAME(stored(d,n->value), L"q");
        WCHAR action[URL_CAP], value[32];
        CHECK(url_join(d->base, stored(d,n->link), action));
        SAME(action, L"https://example.org/find");
        CHECK(encode_query(stored(d,n->text), value, 32));
        SAME(value, L"A%20%26%20B");
    }
    CHECK(fields == 1);
    doc_free(d);
    d=html("<input data-brisa-input=8 placeholder='New task'><input type=search data-brisa-input=9 value='A &amp; B'>"
           "<input type=password data-brisa-input=3><input disabled data-brisa-input=4>"
           "<input readonly data-brisa-input=5><input form=other data-brisa-input=6>");
    fields=0;
    for (int i=0;i<d->nn;i++) {
        const Node *n=d->nodes+i;
        if (n->kind!=FIELD) continue;
        SAME(stored(d,n->link),fields?L"9":L"8");
        SAME(stored(d,n->text),fields?L"A & B":L"New task");
        CHECK(n->value==(fields?-(int)n->text:0));
        ++fields;
    }
    CHECK(fields==2);
    doc_free(d);
}

static int text_link(const Doc *d,const WCHAR *text) {
    int i=doc_find(d,text,-1,1);
    CHECK(i>=0);
    return d->nodes[i].link;
}

static Control *submit_button(Doc *d,const WCHAR *text) {
    Control *c=doc_control(d,text_link(d,text));
    CHECK(c && c->kind==CONTROL_SUBMIT && c->owner);
    return c;
}

static void native_controls(void) {
    Doc *d=html("<form method=POST action='../save?rev=2'>"
                "<input type=hidden name=page value='a&amp;b'><input type=hidden name=empty>"
                "<label for=terms>Accept <a href='/terms'>details</a></label>"
                "<input type=checkbox id=terms name=agree required><label for=terms>Agreement</label>"
                "<label>Also <input type=checkbox name=color value=blue checked>Blue</label>"
                "<input type=checkbox name=optional><input type=checkbox id=off name=off disabled required>"
                "<label for=off>Unavailable</label><fieldset disabled><input type=checkbox name=old checked>"
                "<input type=hidden name=skip value=1><button>Disabled</button><textarea name=x>a</textarea></fieldset>"
                "<textarea name=y disabled>b</textarea>"
                "<button name=op value=keep>Save</button><input type=submit name=op value=Preview></form>"
                "<form action='?old=2'><input type=hidden name='n +' value='caf&eacute; &amp;=+%~*-._&#x1F642;'>"
                "<button>Find</button></form>");
    WCHAR url[URL_CAP];
    char data[FORM_LIMIT+1];
    int boxes=0;
    for (int i=0;i<d->nn;i++) if (d->nodes[i].kind==CHECK_BOX) {
        const Node *n=d->nodes+i;
        CHECK(n->value>=0 && n->value<d->ncontrols);
        const Control *c=d->controls+n->value;
        CHECK(c->kind==CONTROL_CHECK);
        if (c->disabled) CHECK(!n->link);
        else CHECK(doc_control(d,n->link)==c);
        boxes++;
    }
    CHECK(boxes==5 && !text_link(d,L"Unavailable") && !text_link(d,L"Disabled"));
    CHECK(d->ncontrols>0 && d->controls[0].kind==CONTROL_HIDDEN && !d->controls[0].link);
    CHECK(!doc_control(d,0) && doc_find(d,L"a&b",-1,1)<0);
    Control *terms=doc_control(d,text_link(d,L"Accept"));
    Control *blue=doc_control(d,text_link(d,L"Blue"));
    CHECK(terms && terms->kind==CONTROL_CHECK && terms->required && !terms->checked);
    CHECK(text_link(d,L"Agreement")==terms->link);
    SAME(stored(d,text_link(d,L"details")),L"/terms");
    CHECK(blue && blue->kind==CONTROL_CHECK && blue->checked && text_link(d,L"Also")==blue->link);
    Control *save=submit_button(d,L"Save"),*preview=submit_button(d,L"Preview"),*find=submit_button(d,L"Find");
    CHECK(save->post && preview->post && !find->post && save->owner!=find->owner);
    const WCHAR *error=doc_submit(d,save,base,url,data);
    CHECK(error && wcsstr(error,L"required"));

    /* The other form's required checkbox must not affect this GET. */
    CHECK(!doc_submit(d,find,base,url,data));
    SAME(url,L"https://example.org/docs/start.html?n+%2B=caf%C3%A9+%26%3D%2B%25%7E*-._%F0%9F%99%82");
    terms->checked=TRUE;
    CHECK(doc_submit(d,terms,base,url,data));
    CHECK(!doc_submit(d,save,base,url,data));
    SAME(url,L"https://example.org/save?rev=2");
    CHECK(!strcmp(data,"page=a%26b&empty=&agree=on&color=blue&op=keep"));
    blue->checked=FALSE;
    CHECK(!doc_submit(d,preview,base,url,data));
    CHECK(!strcmp(data,"page=a%26b&empty=&agree=on&op=Preview"));
    d->limited=TRUE;
    CHECK(doc_submit(d,preview,base,url,data));
    doc_free(d);
}

static void submit_limits(void) {
    /* Each '+' becomes %2B. With both fields filled, replacing ok with
       one more %2B takes the POST from exactly FORM_LIMIT to one byte over. */
    enum { N=(FORM_LIMIT-(sizeof "a=&b=&c=ok"-1))/6 };
    char plus[URL_CAP+1],markup[3*N+URL_CAP+512],data[FORM_LIMIT+1];
    WCHAR url[URL_CAP];
    memset(plus,'+',URL_CAP);
    plus[URL_CAP]=0;
    int len=snprintf(markup,sizeof markup,
        "<form method=post><input type=hidden name=a value='%.*s'><input type=hidden name=b value='%.*s'>"
        "<button name=c value=ok>Fits</button><button name=c value='+'>Excess</button></form>"
        "<form><input type=hidden name=q value='%.*s'><button>Query</button></form>"
        "<form><button>Partial</button><input type=hidden name=x value='%s'></form>",N,plus,N,plus,N,plus,plus);
    CHECK(len>0 && len<(int)sizeof markup);
    Doc *d=html(markup);
    CHECK(!doc_submit(d,submit_button(d,L"Fits"),base,url,data));
    CHECK(!memcmp(data+FORM_LIMIT-5,"&c=ok",6) && strlen(data)==FORM_LIMIT);
    const WCHAR *error=doc_submit(d,submit_button(d,L"Excess"),base,url,data);
    CHECK(error && wcsstr(error,L"size"));
    error=doc_submit(d,submit_button(d,L"Query"),base,url,data);
    CHECK(error && wcsstr(error,L"size"));
    Control *partial=submit_button(d,L"Partial");
    CHECK(partial->disabled && doc_submit(d,partial,base,url,data));
    doc_free(d);
}

static void blocked_forms(void) {
    /* A field discovered after the first button must retire that button too. */
    static const char *const fields[]={
        "<input name=q>", "<select name=s></select>", "<textarea name=t></textarea>",
        "<input type=checkbox name=x checked style='display:none'>",
        "<button formaction='/other'>Override</button>", "<input type=password name=p>"
    };
    WCHAR url[URL_CAP];
    char data[FORM_LIMIT+1];
    for (size_t i=0;i<ARRAYSIZE(fields);i++) {
        char markup[256];
        int len=snprintf(markup,sizeof markup,
            "<form method=post><button>Early</button>%s<button>Late</button></form>",fields[i]);
        CHECK(len>0 && len<(int)sizeof markup);
        Doc *d=html(markup);
        Control *early=submit_button(d,L"Early");
        CHECK(early->disabled && doc_submit(d,early,base,url,data));
        CHECK(!text_link(d,L"Late"));
        doc_free(d);
    }
    Doc *d=html("<base href='https://other.example/'>"
                "<form method=post action='save'><button>Relative</button></form>"
                "<form action='https://example.org:8443/find'><button>Port</button></form>"
                "<form enctype='multipart/form-data'><button>Multipart</button></form>");
    Control *relative=submit_button(d,L"Relative"),*port=submit_button(d,L"Port");
    CHECK(!relative->disabled && doc_submit(d,relative,base,url,data));
    CHECK(!port->disabled && doc_submit(d,port,base,url,data));
    CHECK(!text_link(d,L"Multipart"));
    doc_free(d);

    const char form[]="<form method=post action='/save'><button>Send</button></form>";
    const WCHAR *origins[]={L"http://example.org/",L"http://127.0.0.1:8080/"};
    for (size_t i=0;i<ARRAYSIZE(origins);i++) {
        d=document(form,sizeof form-1,CP_UTF8,origins[i],FALSE);
        CHECK(d && !d->limited);
        const WCHAR *error=doc_submit(d,submit_button(d,L"Send"),origins[i],url,data);
        if (!i) CHECK(error);
        else CHECK(!error && !*data && !wcscmp(url,L"http://127.0.0.1:8080/save"));
        doc_free(d);
    }
}

static void read_only_forms(void) {
    Doc *d=html("<form method=post><label>Email<input name=email value='unused-email'></label>"
                "<label>Password<input type=PASSWORD name=pass value='unused-password' placeholder='unused-hint'></label>"
                "<label>Confirm<input type=password value='unused-confirmation'></label><input type=hidden value='unused-hidden'>"
                "<button id=submit>Continue</button>"
                "<a href='/help'>Get help</a></form>"
                "<form><div><input name=before></div><a href='/other'><b style='color:white'>"
                "<input type=password></b></a><input name=after></form>"
                "<form action='/search'><input name=q type=search></form>");
    int notices=0,fields=0;
    for (int i=0;i<d->nn;i++) {
        const Node *n=d->nodes+i;
        if (n->kind==FIELD) {
            fields++;
            SAME(stored(d,n->value),L"q");
            SAME(stored(d,n->link),L"/search");
        }
        if (n->kind==TEXT_RUN && wcsstr(stored(d,n->text),L"read-only")) {
            notices++;
            CHECK(!n->link && !n->format && !n->value);
            CHECK(i && i+1<d->nn && d->nodes[i-1].kind==GAP && d->nodes[i+1].kind==GAP);
        }
    }
    CHECK(notices==2 && fields==1);
    int email=doc_find(d,L"Email",-1,1),confirm=doc_find(d,L"Confirm",-1,1),button=doc_find(d,L"Continue",-1,1);
    CHECK(email>=0 && email+1<d->nn && d->nodes[email+1].kind==GAP);
    CHECK(confirm>=0 && button>confirm && d->nodes[confirm+1].kind==GAP && !d->nodes[button].link);
    for (int at=1;at<d->used;) {
        CHECK(!wcsstr(stored(d,at),L"unused-"));
        int h=d->pool[at];
        at+=1+((h&0x8000)?((h&0x7fff)+1)/2:h+1);
    }
    int i=doc_find(d,L"Get help",-1,1);
    CHECK(i>=0);
    SAME(stored(d,d->nodes[i].link),L"/help");
    doc_free(d);

    d=html("<form method=post><input hidden type=password><input type=password class=off>"
           "<span style='visibility:hidden'><input type=password></span>"
           "<template><input type=password></template><input type=hidden name=password></form>"
           "<style>.off{display:none}</style><input type=password><p>Public page</p>");
    CHECK(doc_find(d,L"read-only",-1,1)<0 && doc_find(d,L"Public page",-1,1)>=0);
    doc_free(d);
}

static BOOL separated(const Doc *d,const WCHAR *first,const WCHAR *second) {
    int a=doc_find(d,first,-1,1),b=doc_find(d,second,-1,1);
    CHECK(a>=0 && b>a);
    for (int i=a+1;i<b;i++) if (d->nodes[i].kind==GAP) return TRUE;
    return FALSE;
}

static void navigation_lists(void) {
    Doc *d=html("<div role=contentinfo><div><div><span><a href='/en'>English</a></span></div>"
                "<div><a href='/fr'>French</a></div></div><div role=list>"
                "<div role=listitem><span><a href='/one'>About</a></span></div>\n"
                "<div role=listitem id=two><a href='/two'><b>Privacy</b> policy</a></div>"
                "<div role=listitem><a href='/long'>A detailed description that is too long for a compact navigation link</a></div>"
                "<div role=listitem><a href='/end'>Terms</a></div></div></div>"
                "<nav><ul><li><a href='/a'>Alpha</a><li><a href='/b'>Beta</a></ul></nav>"
                "<div role=navigation><div><a href='/c'>News</a></div><br><div><a href='/d'>Sports</a></div></div>"
                "<footer><ol><li><a href='/x'>First</a><li><a href='/y'>Second</a></ol></footer>"
                "<ul><li><a href='/c'>Gamma</a><li><a href='/d'>Delta</a></ul>");
    CHECK(!separated(d,L"English",L"French") && separated(d,L"French",L"About"));
    CHECK(!separated(d,L"About",L"Privacy") && !separated(d,L"Alpha",L"Beta"));
    CHECK(separated(d,L"News",L"Sports"));
    CHECK(separated(d,L"Privacy",L"detailed") && separated(d,L"detailed",L"Terms"));
    CHECK(separated(d,L"First",L"Second") && doc_find(d,L"2. ",-1,1)>=0);
    CHECK(separated(d,L"Gamma",L"Delta") && doc_find(d,L"\x2022",-1,1)>=0);
    int a=doc_find(d,L"About",-1,1),b=doc_find(d,L"Privacy",-1,1);
    SAME(stored(d,d->nodes[a].link),L"/one");
    SAME(stored(d,d->nodes[b].link),L"/two");
    CHECK(d->nodes[b].format==STRONG && doc_anchor(d,L"two")>=0);
    CHECK(d->nodes[a+1].kind==TEXT_RUN && !d->nodes[a+1].link);
    doc_free(d);

    d=html("<body class='mediawiki ltr'><div role=navigation><ul><li><a href='/a'>Entry A</a>"
           "<li><a href='/b'>Entry B</a></ul></div><footer><ul><li><a href='/c'>Contact</a>"
           "<li><a href='/d'>Legal</a></ul></footer></body>");
    CHECK(separated(d,L"Entry A",L"Entry B") && separated(d,L"Contact",L"Legal"));
    doc_free(d);
}

#define PLACE "<suspense-placeholder id='s_1'>Waiting</suspense-placeholder>"
#define REPLACE "<suspense-replace target='#s_1' template='template[for=s_1]'></suspense-replace>"
#define FRAGMENT "<template for='s_1'>Delivered</template>"
#define BOUNDARY "<!--$?--><template id=\"B:0\"></template>Waiting<!--/$-->"
#define PAYLOAD "<div hidden id=\"S:0\">Delivered</div>"
#define COMPLETE "<script>$RC(\"B:0\",\"S:0\")</script>"

static void deferred_html(void) {
    Doc *d=html("<p>Before</p>" PLACE "<p>After</p><template for='s_1'>"
        "<base href='/discard/'><style>*{display:none}</style><script>Hidden script</script>"
        "<a href='/discussion'>Delivered</a><a href='javascript:void(0)'>Bad link</a>"
        "<img src='unused.jpg'><form><input name=q><button>Hidden submit</button></form>"
        "<template id=deferred-comments>Hidden outside tree</template>"
        "<shreddit-comment-tree><template id=deferred-comments>Second batch"
        "<template>Hidden inside tree</template></template></shreddit-comment-tree>"
        "</template>" REPLACE);
    int before=doc_find(d,L"Before",-1,1),mid=doc_find(d,L"Delivered",-1,1),after=doc_find(d,L"After",-1,1);
    CHECK(before>=0 && mid>before && after>mid && doc_find(d,L"Second batch",-1,1)>mid);
    CHECK(doc_find(d,L"Waiting",-1,1)<0 && doc_find(d,L"Hidden",-1,1)<0 && !d->np && !d->ncontrols);
    SAME(stored(d,d->nodes[mid].link),L"/discussion");
    CHECK(!text_link(d,L"Bad link")); SAME(d->base,base);
    doc_free(d);
    const char *invalid[]={PLACE FRAGMENT, PLACE REPLACE FRAGMENT, PLACE PLACE FRAGMENT REPLACE,
        PLACE FRAGMENT FRAGMENT REPLACE,PLACE FRAGMENT REPLACE REPLACE,
        PLACE FRAGMENT "<suspense-replace target='#s_1' template='template[for=s_2]'>",
        PLACE "<template><template for=s_1>Delivered</template>" REPLACE "</template>",
        PLACE "<template for=s_1 for=s_1>Delivered</template>" REPLACE,
        "<form>" PLACE "</form>" FRAGMENT REPLACE};
    for (size_t i=0;i<ARRAYSIZE(invalid);i++) {
        d=html(invalid[i]);
        CHECK(doc_find(d,L"Waiting",-1,1)>=0 && doc_find(d,L"Delivered",-1,1)<0);
        doc_free(d);
    }
}

static void react_stream(void) {
    static const char page[]="<title>Stream</title><p>Before</p>" BOUNDARY "<p>After</p>"
        "<div hidden id=\"S:0\"><p>Delivered</p><!--$?--><template id=\"B:1\"></template>"
        "Waiting again<!--/$--><div><template id=\"P:a\"></template></div></div>" COMPLETE
        "<div hidden id=\"S:1\"><a href='next'>Nested link</a><img src='view.png'>"
        "<form><button>Hidden form</button></form><style>p{display:none}</style>"
        "<base href='/hidden/'><script>Hidden script</script><template>Hidden UI</template></div>"
        "<script>$RC(\"B:1\",\"S:1\")</script><div hidden id=\"S:a\">Inserted</div>"
        "<script>$RS(\"S:a\",\"P:a\")</script>";
    CHECK(document_stream(page,sizeof page-1)==strstr(page,"<div hidden"));
    Doc *d=html(page);
    int before=doc_find(d,L"Before",-1,1),mid=doc_find(d,L"Delivered",-1,1),nested=doc_find(d,L"Nested link",-1,1);
    int insert=doc_find(d,L"Inserted",-1,1),after=doc_find(d,L"After",-1,1);
    CHECK(before>=0 && mid>before && nested>mid && insert>nested && after>insert);
    CHECK(doc_find(d,L"Waiting",-1,1)<0 && doc_find(d,L"Hidden",-1,1)<0 && d->np==1 && !d->ncontrols);
    SAME(stored(d,d->nodes[nested].link),L"next"); SAME(stored(d,d->pics[0].src),L"view.png");
    SAME(d->base,base); SAME(d->title,L"Stream");
    doc_free(d);
    const char *invalid[]={BOUNDARY PAYLOAD,BOUNDARY COMPLETE PAYLOAD,BOUNDARY BOUNDARY PAYLOAD COMPLETE,
        BOUNDARY PAYLOAD PAYLOAD COMPLETE,BOUNDARY PAYLOAD COMPLETE COMPLETE,
        BOUNDARY PAYLOAD "<script>$RC(\"B:0\",\"S:1\")</script>",
        BOUNDARY PAYLOAD "<script type='application/json'>$RC(\"B:0\",\"S:0\")</script>",
        BOUNDARY PAYLOAD "<script>if(ok)$RC(\"B:0\",\"S:0\")</script>",
        BOUNDARY PAYLOAD "<template>" COMPLETE "</template>",
        BOUNDARY "<div hidden id=\"S:0\">Delivered" COMPLETE "</div>",
        "<!--$?--><template id=\"B:0\"></template>Waiting" PAYLOAD COMPLETE,
        "<template id=\"B:0\"></template>Waiting<!--/$-->" PAYLOAD COMPLETE,
        "<template>" BOUNDARY "</template>Waiting" PAYLOAD COMPLETE};
    for (size_t i=0;i<ARRAYSIZE(invalid);i++) {
        CHECK(!document_stream(invalid[i],(int)strlen(invalid[i])));
        d=html(invalid[i]);
        CHECK(doc_find(d,L"Waiting",-1,1)>=0 && doc_find(d,L"Delivered",-1,1)<0);
        doc_free(d);
    }
    static const char full[]=BOUNDARY PAYLOAD COMPLETE;
    for (int n=0;n<(int)sizeof full-1;n++) CHECK(!document_stream(full,n));
}

static void owned_fragments(void) {
    const char *starts[]={PLACE "<template for=s_1>",BOUNDARY "<div hidden id=\"S:0\">"};
    const char *ends[]={"</template>" REPLACE,"</div>" COMPLETE};
    for (int stream=0;stream<2;stream++) for (int large=0;large<2;large++) {
        int bytes=768*1024+large,head=(int)strlen(starts[stream]),tail=(int)strlen(ends[stream]);
        int size=head+bytes+tail;
        char *buf=VirtualAlloc(NULL,size,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE);
        CHECK(buf);
        memcpy(buf,starts[stream],head); memset(buf+head,' ',bytes);
        memcpy(buf+head,"Delivered<!--",13); memcpy(buf+head+bytes-3,"-->",3);
        memcpy(buf+head+bytes,ends[stream],tail);
        CHECK(!!document_stream(buf,size)==(stream && !large));
        Doc *d=document_owned(buf,size,CP_UTF8,base,NULL,0);
        MEMORY_BASIC_INFORMATION info;
        CHECK(VirtualQuery(buf,&info,sizeof info) && info.State==MEM_RESERVE);
        CHECK(VirtualFree(buf,0,MEM_RELEASE));
        CHECK(d && !d->limited && (doc_find(d,L"Waiting",-1,1)>=0)==large);
        CHECK((doc_find(d,L"Delivered",-1,1)>=0)==!large);
        doc_free(d);
    }
}

#define TILE "<div data-grid-item=true role=listitem>"
static void gallery(void) {
    Doc *d=html("<div role=list>"
        TILE "<div style='padding-bottom:177.54237288135593%'><img src='small.jpg' "
        "srcset='mid.jpg 2x, big.jpg?x=1&amp;y=2 3x, original.jpg 4x'></div></div>"
        TILE "<a href='/article'><img src='a.jpg' srcset='b.jpg 2x'></a></div>"
        TILE "<img src='c.jpg' srcset='https://other.example/large.jpg 3x'></div>"
        TILE "<div style='padding-bottom:999%'><img src='d.jpg'></div></div>"
        TILE "<div style='padding-bottom:80%'><img src='e.jpg' width=100 height=50></div></div>"
        TILE "<img src='f.jpg'></div></div><img src='lone.png'>");
    CHECK(d->np==7 && d->pics[0].width==310 && d->pics[0].height==550);
    CHECK(!d->pics[3].height && d->pics[4].height==50 && !d->pics[6].tile);
    SAME(stored(d,d->pics[0].src),L"small.jpg");
    const WCHAR *targets[]={L"https://example.org/docs/big.jpg?x=1&y=2",L"/article",L"c.jpg",L"d.jpg",L"e.jpg",L"f.jpg"};
    Type t={.scale=96}; HDC dc=CreateCompatibleDC(NULL); CHECK(dc);
    int widths[]={1180,680,330,920},columns[]={5,3,1,4};
    for (size_t k=0;k<ARRAYSIZE(widths);k++) {
        layout(d,&t,dc,widths[k]);
        CHECK(!d->layout_limit && d->nr==7);
        int end=0;
        for (int i=0;i<7;i++) {
            Run r=*doc_run(d,i); Node n=*doc_node(d,r.node);
            CHECK(n.kind==PICTURE && n.value==i && r.w==d->pics[i].box_w && r.h==d->pics[i].box_h);
            CHECK(r.y==d->pics[i].y && (int)r.x+r.w<=widths[k]);
            int hit=hit_test(d,r.x+r.w/2,r.y+r.h/2);
            if (i==6) { CHECK(hit<0 && r.y>=end); break; }
            CHECK(hit==(int)r.node && d->pics[i].tile);
            SAME(stored(d,n.link),targets[i]);
            if (i<columns[k]) {
                CHECK(r.y==d->pics[0].y);
                if (i) { Run prev=*doc_run(d,i-1); CHECK(prev.x+prev.w<r.x && hit_test(d,r.x-1,r.y)<0); }
            } else if (!(i%columns[k])) CHECK(r.y>end);
            end=max(end,r.y+r.h);
        }
    }
    type_free(&t); DeleteDC(dc); doc_free(d);
    const char page[]="<div data-test-id='gestalt-avatar-svg' class='parentContainer_a sm_a'><div><img src=a></div></div>"
        "<div style='width:640px;height:360px'><div><img class='img_A scaledImg_G' src=b></div></div>";
    d=document(page,sizeof page-1,CP_UTF8,L"https://co.pinterest.com/example/",FALSE);
    CHECK(d && d->np==2 && d->pics[0].width==32 && d->pics[0].height==32);
    CHECK(d->pics[1].width==420 && d->pics[1].height==236);
    doc_free(d);
    d=html(page);
    CHECK(d->np==2 && !d->pics[0].width && !d->pics[1].width);
    doc_free(d);
}

static void malformed(void) {
    const char input[] = "ok<a href='x>y'>link</a><!-- note --><script>1 < 2</script>"
                         "<b><i>text</b>tail</i><img alt='unfinished";
    /* Each prefix is an independent response, often ending inside a token. */
    for (int n = 0; n < (int)sizeof input; ++n) {
        Doc *d = parse(input, n, FALSE);
        CHECK(!d->limited && !d->np);
        if (n >= 2) CHECK(d->nn && !wcscmp(stored(d,d->nodes[0].text), L"ok"));
        doc_free(d);
    }
    char deep[4096];
    for (int i = 0; i < 1024; ++i) memcpy(deep + 3*i, "<b>", 3);
    memcpy(deep + 3072, "tail", 4);
    Doc *d = parse(deep, 3076, FALSE);
    CHECK(doc_find(d, L"tail", -1, 1) >= 0);
    doc_free(d);
}

static void long_input(void) {
    const int size = 4 * 1024 * 1024;
    char *s = malloc(size);
    CHECK(s != NULL);
    memset(s, 'x', size);
    /* Split a UTF-8 character and then an entity across the 3000-byte chunks. */
    memcpy(s + 2999, "\xf0\x9f\x99\x82", 4);
    memcpy(s + 5997, "&amp;z", 6);
    Doc *d = parse(s, 6003, FALSE);
    WCHAR joined[6004];
    int count = 0;
    for (int i = 0; i < d->nn; ++i) {
        Node *n = &d->nodes[i];
        CHECK(n->kind == TEXT_RUN && count + n->count <= 6003);
        wmemcpy(joined + count, stored(d,n->text), n->count);
        count += n->count;
    }
    CHECK(count == 5997 && joined[2999] == 0xd83d && joined[3000] == 0xde42);
    CHECK(joined[count-2] == '&' && joined[count-1] == 'z');
    doc_free(d);

    memset(s,'x',3004);
    memcpy(s+2968,"&#000000000000000000000000000065;end",36);
    d=parse(s,3004,FALSE);
    CHECK(doc_find(d,L"Aend",-1,1)>=0);
    doc_free(d);

    d = parse(s, size/2, FALSE);
    CHECK(!d->limited && d->pool_bytes < 2150000);
    doc_free(d);
    d = parse(s, size, FALSE);
    CHECK(d->limited && d->used > 1500000);
    doc_free(d);
    for (int i = 0; i < 70000; ++i) memcpy(s + 5*i, "x<br>", 5);
    d = parse(s, 70000 * 5, FALSE);
    CHECK(d->limited && d->nn == 65536);
    doc_free(d);
    const char image[] = "<img src=x>";
    int len = 0;
    for (int i = 0; i < 2100; ++i) {
        memcpy(s + len, image, sizeof image - 1);
        len += sizeof image - 1;
    }
    d = parse(s, len, FALSE);
    CHECK(d->limited && d->np == 2048 && d->nn == d->np);
    doc_free(d);
    free(s);
}

int main(void) {
    addresses();
    text_and_markup();
    links_and_images();
    responsive_images();
    fallback_pages();
    owned_fallback();
    search_results();
    formats_and_plain();
    forms();
    native_controls();
    submit_limits();
    blocked_forms();
    read_only_forms();
    navigation_lists();
    deferred_html();
    react_stream();
    owned_fragments();
    gallery();
    malformed();
    long_input();
    puts("Document integration tests passed.");
    return EXIT_SUCCESS;
}
