#include "../pages.h"
#include "../text.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr,"%s:%d: %s\n",__func__,__LINE__,#x); exit(1); } } while (0)
#define LITE L"https://lite.duckduckgo.com/lite/?"

static int label(Doc *d,const WCHAR *text) {
    WCHAR scratch[URL_CAP];
    for (int i=d->nn-1;i>=0;i--) {
        const Node *n=doc_node(d,i);
        if (n->kind==TEXT_RUN && !wcscmp(doc_string(d,n->text,scratch),text)) return i;
    }
    return -1;
}

/* Use the same link lookup as a click in the UI. */
static void link(Doc *d,const WCHAR *text,WCHAR *url) {
    int i=label(d,text);
    CHECK(i>=0);
    const Node *n=doc_node(d,i);
    if (!url) { CHECK(!n->link); return; }
    WCHAR scratch[URL_CAP];
    CHECK(n->link && url_join(d->base,doc_string(d,n->link,scratch),url) && url_valid(url));
    for (int j=d->nr-1;j>=0;j--) {
        Run r=*doc_run(d,j);
        if ((int)r.node==i) {
            CHECK(hit_test(d,r.x+r.w/2,r.y+r.h/2)==i);
            return;
        }
    }
    CHECK(0);
}

static Doc *render(Response *r,const WCHAR *current) {
    Doc *d=web_results(r,page_encoding(r->data,r->size,r->mime));
    CHECK(d && !d->limited);
    Type t={.scale=96};
    HDC dc=CreateCompatibleDC(NULL);
    CHECK(dc);
    layout(d,&t,dc,720);
    type_free(&t);
    DeleteDC(dc);
    CHECK(!d->layout_limit);
    if (current) {
        link(d,current,NULL);
        CHECK(doc_node(d,label(d,current))->format & STRONG);
        BOOL search=FALSE;
        for (int i=0;i<d->nn;i++) if (doc_node(d,i)->kind==FIELD) search=TRUE;
        CHECK(search);
    } else CHECK(label(d,L"Next")==-1 && label(d,L"Previous")==-1);
    return d;
}

#define SEARCH "<form method='post' action='/lite/'><input name=q></form>"
#define FORM(dir,s,dc) "<form class='" dir "_form' action='/lite/' method=post>" \
    "<input type=hidden name=q value='café &amp; c++'><input name=s type=hidden value='" s "'>" \
    "<input type=hidden name=dc value=" dc "><input value='' name=nextParams type=hidden>" \
    "<input name=kl value=us-en type=hidden><input type=hidden name=df value=m>" \
    "<input name=vqd value='4-abc' type=hidden><input name=other value=no type=hidden></form>"

static void reddit(void) {
    static const WCHAR url[]=L"https://www.reddit.com/r/Example/comments/abc123/one/";
    static const char head[]="<title>Verification</title>";
    Doc *d=document(head,sizeof head-1,CP_UTF8,url,FALSE);
    CHECK(d && d->empty_shell);
    reddit_offer(d,url);
    d->verification=TRUE;
    int before=d->nn;
    reddit_offer(d,L"https://www.reddit.com/r/Example/");
    reddit_offer(d,L"https://www.reddit.com.invalid/r/Example/comments/abc123/one/");
    reddit_offer(d,L"https://www.reddit.com/r/Example/comments/abc123/one/other/");
    reddit_offer(d,L"https://www.reddit.com/r/Example/comments/abc123/../");
    CHECK(d->nn==before && label(d,L"Open public Reddit preview")==-1);
    reddit_offer(d,L"https://www.reddit.com/r/Example/comments/abc123/one/?utm_source=x#test");
    Type t={.scale=96}; HDC dc=CreateCompatibleDC(NULL);
    CHECK(dc && d->verification && d->empty_shell);
    layout(d,&t,dc,820);
    char json[]="{\"provider_name\":\"reddit\",\"type\":\"rich\",\"height\":316,\"author_name\":\"AB-12\","
        "\"provider_url\":\"https://www.reddit.com\",\"title\":\"caf\\u00e9 & \\u003cimg src=x> \\uD83D\\uDC36\","
        "\"html\":\"\\u003ca href=\\\"https://www.reddit.com/r/Example/comments/abc123/one/\\\">X\\n<script>bad()</script>\"}";
    Response r={.data=(BYTE *)json,.size=sizeof json-1,.status=200};
    link(d,L"Open public Reddit preview",r.url);
    CHECK(reddit_endpoint(r.url) && !wcsstr(r.url,L"utm") && !wcsstr(r.url,L"test"));
    doc_free(d);
    d=reddit_preview(&r);
    CHECK(d && !d->verification && !d->empty_shell && !d->np && !d->ncontrols);
    CHECK(label(d,L"café & <img src=x> \xd83d\xdc36")>=0 && doc_find(d,L"bad()",-1,1)<0);
    layout(d,&t,dc,820);
    WCHAR target[URL_CAP];
    link(d,L"Open original post",target); CHECK(!wcscmp(target,url));
    link(d,L"u/AB-12",target); CHECK(!wcscmp(target,L"https://www.reddit.com/user/AB-12/"));
    link(d,L"r/Example",target); CHECK(!wcscmp(target,L"https://www.reddit.com/r/Example/"));
    doc_free(d); type_free(&t); DeleteDC(dc);
    r.status=403; CHECK(!reddit_preview(&r)); r.status=200;
    r.size=REDDIT_LIMIT+1; CHECK(!reddit_preview(&r));
    for (r.size=0;r.size<sizeof json-1;r.size++) CHECK(!reddit_preview(&r));
    *strstr(json,"abc123")='b'; CHECK(!reddit_preview(&r));
    *strstr(json,"bbc123")='a'; *strstr(json,"AB-12")='/'; CHECK(!reddit_preview(&r));
    puts("Reddit post previews, literal metadata, canonical links and rejected responses passed.");
}

static void fixtures(void) {
    const WCHAR *second=LITE L"q=coffee&s=10&dc=12&kl=wt-wt";
    CHECK(web_same_page(second,second));
    CHECK(web_same_page(second,LITE L"q=coffee&s=10&dc=11&kl=wt-wt"));
    CHECK(!web_same_page(second,LITE L"q=coffee&s=25&dc=11&kl=wt-wt"));
    CHECK(!web_same_page(second,LITE L"q=coffee&s=10&dc=11&kl=us-en"));
    CHECK(!web_same_page(second,LITE L"q=Coffee&s=10&dc=11&kl=wt-wt"));
    CHECK(!web_same_page(second,LITE L"q=coffee&s=10&dc=&kl=wt-wt"));
    CHECK(!web_same_page(second,LITE L"q=coffee&s=10&dc=11&dc=12&kl=wt-wt"));
    CHECK(!web_same_page(LITE L"q=x&dc=1",LITE L"q=x&dc=2"));
    char html[]="<body>" SEARCH FORM("next","10","11")
        "<a href='//duckduckgo.com/l/?uddg=https%3A%2F%2Fexample.org%2F'>Organic</a>"
        "<!--" FORM("next","90","91") "--><script>" FORM("next","75","76") "</script></body>";
    Response r={.data=(BYTE *)html,.size=sizeof html-1,.status=200,.url=LITE L"q=caf%C3%A9%20%26%20c%2B%2B"};
    WCHAR url[URL_CAP],other[URL_CAP];
    Doc *d=render(&r,L"1");
    link(d,L"Organic",url);
    CHECK(!wcscmp(url,L"https://example.org/"));
    link(d,L"Previous",NULL);
    link(d,L"Next",url);
    link(d,L"2",other);
    CHECK(!wcscmp(url,other) && !wcscmp(url,LITE L"q=caf%C3%A9%20%26%20c%2B%2B&s=10&nextParams=&dc=11&vqd=4-abc&kl=us-en&df=m"));
    link(d,L"3",url);
    CHECK(wcsstr(url,L"&s=25&nextParams=&dc=26&"));
    doc_free(d);
    char middle[]=SEARCH FORM("prev","10","11") FORM("next","40","42");
    r.data=(BYTE *)middle; r.size=sizeof middle-1;
    wcscpy(r.url,url);
    d=render(&r,L"3");
    link(d,L"Previous",url);
    link(d,L"2",other);
    CHECK(!wcscmp(url,other) && wcsstr(url,L"&s=10&"));
    link(d,L"Next",url);
    link(d,L"4",other);
    CHECK(!wcscmp(url,other) && wcsstr(url,L"&s=40&nextParams=&dc=42&"));
    doc_free(d);
    char last[]=SEARCH FORM("prev","25","26");
    r.data=(BYTE *)last; r.size=sizeof last-1;
    wcscpy(r.url,url);
    d=render(&r,L"4");
    link(d,L"Next",NULL);
    CHECK(label(d,L"5")==-1);
    doc_free(d);
    char invalid[]=SEARCH FORM("next","40","42") FORM("prev","-1","1");
    r.data=(BYTE *)invalid; r.size=sizeof invalid-1;
    doc_free(render(&r,NULL));
    r.status=202; r.data=(BYTE *)middle; r.size=sizeof middle-1;
    doc_free(render(&r,NULL));
    char challenge[]="<p>Please complete the following challenge to confirm this search was made by a human.</p>";
    r.data=(BYTE *)challenge; r.size=sizeof challenge-1;
    d=render(&r,NULL); CHECK(d->verification); doc_free(d);
    puts("Lite forms, navigation, hit testing and organic links passed.");
}

/* Optional live check. Compare unwrapped destinations, ignoring Lite's own
   controls, sponsored redirects and positions in the results table. */
static int organic(Doc *d,Doc *previous) {
    WCHAR scratch[URL_CAP],old[URL_CAP];
    int count=0;
    for (int i=0;i<d->nn;i++) {
        const Node *n=doc_node(d,i);
        if (n->kind!=TEXT_RUN || !n->link) continue;
        const WCHAR *url=doc_string(d,n->link,scratch);
        if (!url_valid(url) || url_same_origin(url,d->base) || url_same_origin(url,L"https://duckduckgo.com")) continue;
        BOOL found=FALSE;
        if (previous) for (int j=0;j<previous->nn;j++) {
            const Node *p=doc_node(previous,j);
            if (p->link && !wcscmp(url,doc_string(previous,p->link,old))) { found=TRUE; break; }
        }
        if (!found) count++;
    }
    return count;
}

static void live(const WCHAR *query) {
    volatile LONG generation=1;
    WCHAR url[URL_CAP],third[URL_CAP];
    CHECK(address_url(query,url));
    Doc *prev=NULL;
    const WCHAR *pages[]={L"1",L"2",L"3",L"4",L"3"};
    for (size_t i=0;i<ARRAYSIZE(pages);i++) {
        Response r;
        CHECK(net_get(url,4*1024*1024,&generation,1,&r));
        printf("Request %zu: HTTP %d, %zu bytes\n",i+1,r.status,r.size);
        CHECK(r.status==200);
        Doc *d=render(&r,pages[i]);
        net_free(&r);
        int count=organic(d,prev);
        printf("Page %ls: %d organic links absent from preceding view\n",pages[i],count);
        CHECK(count>0);
        if (!i) link(d,L"3",third);
        if (i==1) wcscpy(url,third);
        else if (i+1<ARRAYSIZE(pages)) link(d,i==3?L"Previous":L"Next",url);
        doc_free(prev);
        prev=d;
    }
    doc_free(prev);
    net_close();
}

int main(int argc,char **argv) {
    if (argc==1) reddit();
    fixtures();
    if (argc>1 && !strcmp(argv[1],"--live")) live(L"python tutorial");
    if (argc>1 && !strcmp(argv[1],"--live-es")) live(L"cómo preparar café");
    return 0;
}
