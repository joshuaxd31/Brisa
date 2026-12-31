#include "../doc.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr,"%s:%d: %s\n",__func__,__LINE__,#x); exit(1); } } while (0)
static const WCHAR base[]=L"https://example.org/start";

static Doc *html(const char *s) {
    Doc *d=document(s,(int)strlen(s),CP_UTF8,base,FALSE);
    CHECK(d && !d->limited);
    return d;
}
static Doc *live(const char *s) {
    Doc *d=document_snapshot(s,(int)strlen(s),base,NULL,0,800);
    CHECK(d && !d->limited && !d->empty_shell);
    return d;
}
static Node find(Doc *d,const WCHAR *s) {
    int i=doc_find(d,s,-1,1);
    CHECK(i>=0);
    Node node=*doc_node(d,i);
    CHECK(node.kind==TEXT_RUN && node.value>=0 && node.value<PAINT_LIMIT);
    return node;
}
static void link(Doc *d,const WCHAR *s,const WCHAR *target) {
    Node n=find(d,s);
    WCHAR scratch[URL_CAP];
    CHECK(n.link && !wcscmp(doc_string(d,n.link,scratch),target));
}
static void cascade(void) {
    char ext[]="\xef\xbb\xbf@charset 'UTF-8';p{color:red;font-weight:bold} .item {color:navy}"
               "html body #root p.item{color:blue} #root .item{font-style:italic!important}"
               "#tail{color:green} .other{color:yellow}";
    char s[]="<html><head><style>/* } */body{font-size:20px;background:#abc}"
             "#root p.a.item{color:#123456;text-decoration:underline} .item{color:purple}"
             "main>p{background-color:rgb(42, 56, 77)} .other{color:gray}</style></head>"
             "<body><main id=root><p class='item a' style='font-style:normal'>first"
             "<span>child</span><b style='color:#c41;font-weight:normal;font-size:1.5em;"
             "text-decoration:none'>custom</b></p><section><p class=item style='color:red;"
             "font-style:normal !important'>second</p></section></main>"
             "<p class=other>third</p><p id=tail>fourth</p></body></html>"
             "<style>.other{color:teal}#tail{color:orange}</style>";
    Doc *d=document_css(s,sizeof s-1,CP_UTF8,base,ext,sizeof ext-1);
    CHECK(d && !d->limited);
    memset(s,0,sizeof s); memset(ext,0,sizeof ext);
    Node a=find(d,L"first"),child=find(d,L"child"),b=find(d,L"custom"),second=find(d,L"second");
    CHECK(d->background==RGB(170,187,204));
    CHECK(a.format==(STRONG|ITALIC|UNDERLINE) && child.format==a.format && child.value==a.value);
    CHECK(d->paints[a.value].color==RGB(18,52,86) && d->paints[a.value].background==RGB(42,56,77));
    CHECK(d->paints[a.value].size==20 && d->paints[b.value].size==30);
    CHECK(b.format==ITALIC && d->paints[b.value].color==RGB(204,68,17));
    CHECK(second.format==STRONG && d->paints[second.value].background==d->background);
    CHECK(d->paints[second.value].color==RGB(255,0,0));
    CHECK(d->paints[find(d,L"third").value].color==RGB(0,128,128));
    CHECK(d->paints[find(d,L"fourth").value].color==RGB(255,165,0));
    doc_free(d);
    d=html("<ul style='list-style:none'><li><strong>2</strong> items <em>left</em></li><li>Other</li></ul>");
    int last,first=doc_find_range(d,L"2 items left",-1,1,&last);
    CHECK(first>=0 && last==first+2 && doc_find(d,L"2 items left",0,-1)==first);
    CHECK(doc_find(d,L"leftOther",-1,1)<0 && doc_find(d,L"\x2022",-1,1)<0);
    doc_free(d);
}
static void embedded(void) {
    Doc *d=html("<!-- <style>*{display:none}</style> --><script>'<style>*{display:none}</style>'</script>"
                "<style media=print>*{display:none}</style><style>@media print{body{display:none}}"
                "p:hover{display:none} p{font-weight:600;unknown:';display:none;'}"
                "#gone, .off{display:none} .invisible{visibility:hidden}"
                "img.icon{width:64px;height:2em} p{display:inline}</style>"
                "<div id=gone><span style='display:block'>absent</span><img src=x></div>"
                "<p class=off>hidden</p><i class=invisible>unseen</i>"
                "<p>visible</p><img class=icon src=icon width=88 height=99>"
                "<img class=icon src=icon2 style='width:33px;height:auto'>");
    CHECK(d->nn==3 && d->np==2 && find(d,L"visible").format==STRONG);
    CHECK(d->pics[0].width==64 && d->pics[0].height==34);
    CHECK(d->pics[1].width==33 && !d->pics[1].height);
    doc_free(d);
}
static void shadow(void) {
    Doc *panel=html("<x-panel><template shadowrootmode=open><details><summary><slot></slot></summary>"
                    "<slot name=other>None</slot></details></template>Header</x-panel>");
    CHECK(find(panel,L"Header").count && find(panel,L"None").count);
    doc_free(panel);
    const char page[]="<style>.private,news-card>.suppressed{display:none}news-card>.byline{color:blue}</style>"
        "<news-card><!--start--><TEMPLATE data-note='a > b' SHADOWROOTMODE='OpEn'>"
        "<h2><slot name='heading'>unused title</slot></h2><div class=private>From the desk</div>"
        "<slot>unused body</slot><slot name=heading>Second outlet</slot>"
        "<slot name=credit><i>Staff writer</i></slot><a href='/more'>Read more</a>"
        "<style>.byline,.outside,.secret{display:none}.private{color:red}</style>"
        "<span class=secret>unused secret</span></TEMPLATE>"
        "Report text <b class=byline>Editor</b><span class=suppressed>unused hidden</span>"
        "<span slot=heading>Headline</span><span slot=heading>Update</span>"
        "<span slot=Heading>unused wrong case</span><img slot=absent src=unused.png>"
        "</news-card><p class=outside>After</p>";
    Doc *d=html(page);
    const WCHAR *order[]={L"Headline",L"Update",L"From the desk",L"Report text",L"Editor",L"Second outlet",
                          L"Staff writer",L"Read more",L"After"};
    int count=0;
    for (int i=0;i<d->nn;i++) if (d->nodes[i].kind==TEXT_RUN) {
        CHECK(count<(int)ARRAYSIZE(order) && doc_find(d,order[count],-1,1)==i);
        count++;
    }
    CHECK(count==(int)ARRAYSIZE(order) && !d->np && doc_find(d,L"unused",-1,1)<0);
    CHECK((find(d,L"Headline").format&HEAD) && (find(d,L"Staff writer").format&ITALIC));
    CHECK(d->paints[find(d,L"From the desk").value].color==RGB(255,0,0));
    CHECK(d->paints[find(d,L"Editor").value].color==RGB(0,0,255));
    link(d,L"Read more",L"/more");
    doc_free(d);

    d=html("<section><template shadowrootmode=closed><slot><b>Default text</b></slot>"
           "<script src='/never.js'>'</template><img src=bad>'</script>"
           "<title>unused title</title><base href='/bad/'><link rel=stylesheet href='/never.css'>"
           "<template><style>*{display:none}</style><input type=checkbox>unused nested</template>"
           "<img src='/never' srcset='/never2 1x' alt='Photo caption'>"
           "<span id=inside data-brisa-click=inside>Static text</span><a href='brisa-click:bad'>Passive</a>"
           "</template></section><div><template shadowrootmode=open>First only</template>"
           "<template shadowrootmode=closed>unused second</template>unused light</div>"
           "<div><template shadowrootmode=open><slot>unused fallback</slot></template><span hidden>unused assigned</span></div>"
           "<x-box hidden><template shadowrootmode=open>unused host</template></x-box>"
           "<div>\n<template shadowrootmode=open><slot>unused whitespace</slot><slot name=icon></slot></template>"
           "<img slot=icon src=light.png></div>");
    WCHAR scratch[URL_CAP];
    CHECK(d->np==1 && !wcscmp(doc_string(d,d->pics[0].src,scratch),L"light.png"));
    CHECK(!d->ncontrols && !*d->title && !wcscmp(d->base,base) && doc_anchor(d,L"inside")==-1);
    CHECK((find(d,L"Default text").format&STRONG) && find(d,L"Photo caption").count);
    CHECK(!find(d,L"Static text").link && !find(d,L"Passive").link);
    CHECK(find(d,L"First only").count && doc_find(d,L"unused",-1,1)<0);
    doc_free(d);
}
static void shadow_fallback(void) {
    Doc *d=html("<template><x-host><template shadowrootmode=open>unused nested</template></x-host></template>"
        "<button><template shadowrootmode=open>unused button</template>Button</button>"
        "<font-face><template shadowrootmode=open>unused reserved</template>Reserved</font-face>"
        "<div>Before<template shadowrootmode=open>unused late</template></div>"
        "<div><template shadowrootmode=other>unused mode</template>Invalid</div>"
        "<div><template shadowrootmode=open shadowrootmode=closed>unused duplicate</template>Duplicate</div>"
        "<div><div/><template shadowrootmode=open>unused self</template>Outer</div>"
        "<div><template shadowrootmode=open><span><template shadowrootmode=closed>unused inner</template>"
        "unused nested light</span></template>Nested host</div>"
        "<div><template shadowrootmode=open><slot name='x&amp;y'>unused slot</slot></template>Entity</div>"
        "<x-card><template shadowrootmode=open><b>unused broken</i></template>Original</x-card>"
        "<div><template shadowrootmode=open><form>unused form<input type=checkbox></form></template>Safe</div>"
        "<form action='/search'><x-box><template shadowrootmode=open>unused control</template>"
        "<input type=search name=q></x-box></form>"
        "<div><template shadowrootmode=open>unused partial</template>Unclosed");
    CHECK(doc_find(d,L"unused",-1,1)<0 && !d->ncontrols && !d->np);
    CHECK(find(d,L"Button").count && find(d,L"Reserved").count && find(d,L"Before").count);
    CHECK(find(d,L"Invalid").count && find(d,L"Duplicate").count && find(d,L"Original").count);
    CHECK(find(d,L"Outer").count && find(d,L"Nested host").count && find(d,L"Entity").count);
    CHECK(find(d,L"Safe").count && find(d,L"Unclosed").count);
    int fields=0;
    for (int i=0;i<d->nn;i++) fields+=d->nodes[i].kind==FIELD;
    CHECK(fields==1);
    doc_free(d);
    char page[4096];
    for (int k=0;k<2;k++) {
        int n=sprintf(page,"<div><template shadowrootmode=open>unused");
        for (int i=0;i<(k?200:17);i++) n+=sprintf(page+n,k?"<br>":"<b>");
        if (!k) for (int i=0;i<17;i++) n+=sprintf(page+n,"</b>");
        strcpy(page+n,"</template>Bounded</div>After");
        d=html(page);
        CHECK(find(d,L"Bounded").count && find(d,L"After").count && doc_find(d,L"unused",-1,1)<0);
        doc_free(d);
    }
}
static void shadow_owned(void) {
    enum { SIZE=320*1024 };
    const char prefix[]="<style>.outer x-news>.credit{color:blue}</style><div class=outer><x-news>"
        "<template shadowrootmode=open><style media='(min-width:700px)'>.tail{color:red}</style>"
        "<slot name=last></slot><span class=tail>Local</span><slot></slot></template>"
        "<a class=credit href='/credit' aria-label='Byline'></a><!--";
    const char tail[]="--><span slot=last>Heading</span></x-news><p>After</p></div>";
    for (int k=0;k<3;k++) {
        char *bytes=VirtualAlloc(NULL,SIZE,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE);
        CHECK(bytes);
        memset(bytes,' ',SIZE);
        memcpy(bytes,prefix,sizeof prefix-1);
        memcpy(bytes+(k==2?80000:45000),tail,sizeof tail-1);
        Doc *d=k?document_view(bytes,SIZE,CP_UTF8,base,NULL,0,TRUE,960):document_owned(bytes,SIZE,CP_UTF8,base,NULL,0);
        CHECK(VirtualFree(bytes,0,MEM_RELEASE) && d && !d->limited);
        link(d,L"Byline",L"/credit");
        CHECK(d->paints[find(d,L"Byline").value].color==RGB(0,0,255) && find(d,L"After").count);
        int h=doc_find(d,L"Heading",-1,1),b=doc_find(d,L"Byline",-1,1);
        CHECK(h>=0 && (k==2?h>b:h<b));
        if (k==2) CHECK(doc_find(d,L"Local",-1,1)<0);
        else CHECK(d->paints[find(d,L"Local").value].color==(k?RGB(255,0,0):CLR_INVALID));
        doc_free(d);
    }
}
static void responsive(void) {
    Doc *panel=live("<style>.shell>aside{position:absolute;width:272px}</style><body class=shell>"
        "<aside><a href='/help'>Help</a><p>Second</p><p>Third</p></aside><section>Editor</section>"
        "<aside style='position:relative'>Inline</aside><aside style='width:500px'>Wide</aside></body>");
    int sides=0;
    for (int i=0;i<panel->nn;i++) if (doc_node(panel,i)->kind==FLOAT_START) sides++;
    CHECK(sides==1);
    HDC dc=GetDC(NULL);
    Type type={.scale=96};
    layout(panel,&type,dc,960);
    CHECK(find(panel,L"Editor").y<find(panel,L"Third").y);
    link(panel,L"Help",L"/help");
    layout(panel,&type,dc,430);
    CHECK(find(panel,L"Editor").y>find(panel,L"Third").y);
    type_free(&type); ReleaseDC(NULL,dc); doc_free(panel);
    Doc *overlay=html("<style>.off{pointer-events:none;opacity:0%}.dim{opacity:.01!important}</style>"
        "<div class=off><a href='/hidden'>Duplicate</a><img src=hidden></div>"
        "<div style='opacity:0.0;pointer-events:none'>Clipped</div>"
        "<div class='off dim' style='opacity:0'>Dimmed</div>"
        "<div class=off style='pointer-events:auto'>Clickable</div><div style='pointer-events:none'>Static</div>");
    CHECK(!overlay->np && doc_find(overlay,L"Duplicate",-1,1)<0 && doc_find(overlay,L"Clipped",-1,1)<0);
    CHECK(find(overlay,L"Dimmed").count && find(overlay,L"Clickable").count && find(overlay,L"Static").count);
    doc_free(overlay);
    const char page[]="<base href=' /assets/ '><base href='/wrong/'>"
        "<style media='print, only screen and (min-width: 37.5em)'>.small{display:none}</style>"
        "<style>@media screen{ @media (max-width:599.99px){.large{display:none}} }"
        "@media not print{p{color:blue}}@media not screen and (unsupported:1){p{display:none}}"
        "@media (min-width:999999.999rem){p{display:none}}</style>"
        "<p class=small>Narrow</p><p class=large>Wide</p>"
        "<picture><source type='image/png' media='(max-width:599px)' srcset='narrow.png'>"
        "<source type='image/jpeg' media='(min-width:37.5rem)' srcset='huge.jpg 1920w, wide.jpg 640w, tiny.jpg 160w'>"
        "<img src=fallback.png></picture>"
        "<img width=140 src=fallback.jpg srcset='large.jpg 960w, tiny.jpg 80w, fit.jpg 160w'>"
        "<a href='/docs' aria-label='Read &amp; learn'><svg></svg></a>"
        "<button id=tip title='Open menu'></button><a href='/a' title='duplicate'>actual</a>";
    for (int w=599;w<=600;w++) {
        Doc *d=document_view(page,sizeof page-1,CP_UTF8,base,NULL,0,FALSE,w);
        CHECK(d && !d->limited && d->np==2 && !wcscmp(d->base,L"https://example.org/assets/"));
        CHECK(doc_find(d,w==599?L"Wide":L"Narrow",-1,1)<0 && doc_find(d,L"duplicate",-1,1)<0);
        CHECK(d->paints[find(d,w==599?L"Narrow":L"Wide").value].color==RGB(0,0,255));
        WCHAR tmp[URL_CAP];
        CHECK(!wcscmp(doc_string(d,d->pics[0].src,tmp),w==599?L"narrow.png":L"wide.jpg"));
        CHECK(!wcscmp(doc_string(d,d->pics[1].src,tmp),L"fit.jpg"));
        link(d,L"Read & learn",L"/docs"); link(d,L"Open menu",L"brisa-click:tip");
        doc_free(d);
    }
    const int n=300*1024;
    char *bytes=VirtualAlloc(NULL,n,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE);
    CHECK(bytes);
    memset(bytes,' ',n);
    const char prefix[]="<a href='first' aria-label='Later'><svg>";
    memcpy(bytes,prefix,sizeof prefix-1);
    memcpy(bytes+n-10,"</svg></a>",10);
    Doc *d=document_view(bytes,n,CP_UTF8,base,NULL,0,TRUE,960);
    CHECK(d); link(d,L"Later",L"first");
    doc_free(d); VirtualFree(bytes,0,MEM_RELEASE);
}
static void shorthands(void) {
    Doc *d=html("<style>body{font:13px/1.231 arial,helvetica,clean,sans-serif;"
                "background:#ffe url('tile #abc.png') repeat-x;color:maroon}"
                ".banner{background:url('red blue') no-repeat #800;color:white;"
                "font:italic 700 150% / 1.2 'Sans Serif',sans-serif}"
                ".item{display:inline-flex;font-weight:bold!important;font:14px Arial}"
                "</style><body>plain<span class=banner>banner</span>"
                "<div class=item>item</div><span style='font:italic 40px/2;"
                "background:linear-gradient(red, blue)'>untouched</span></body>");
    Node a=find(d,L"plain"),b=find(d,L"banner"),c=find(d,L"item"),e=find(d,L"untouched");
    CHECK(d->nn==4 && d->background==RGB(255,255,238));
    CHECK(d->paints[a.value].size==13 && d->paints[a.value].color==RGB(128,0,0));
    CHECK(b.format==(STRONG|ITALIC) && d->paints[b.value].size==20);
    CHECK(d->paints[b.value].color==RGB(255,255,255) && d->paints[b.value].background==RGB(136,0,0));
    CHECK(c.format==STRONG && d->paints[c.value].size==14);
    CHECK(!e.format && e.value==a.value);
    doc_free(d);
}
static void palette(void) {
    const char css[]=".label{color:var(--secondary-text)}.button{color:var(--Ink,#111);"
                     "background-color:var(--action)}.warning{color:var(--cycle,#c30)}";
    const char page[]="<html><body><span class=label>label</span><span class=button>button</span>"
                      "<span class=warning>warning</span><span style='color:var(--ink)'>lower</span>"
                      "<style>:root, .light:root, .light{--secondary-text:#65676B;--Ink:#fff!important;"
                      "--ink:#222;--action:var(--blue);--cycle:var(--cycle);background:var(--paper)}"
                      ":root{--Ink:red;--blue:#216FDB;--paper:#eee}.dark:root,.dark{--ink:white}"
                      "@media (prefers-color-scheme:dark){:root{--secondary-text:white}}"
                      "</style></body></html>";
    Doc *d=document_css(page,sizeof page-1,CP_UTF8,base,css,sizeof css-1);
    CHECK(d && !d->limited && d->background==RGB(238,238,238));
    Paint button=d->paints[find(d,L"button").value];
    CHECK(button.color==RGB(255,255,255) && button.background==RGB(33,111,219));
    CHECK(d->paints[find(d,L"label").value].color==RGB(101,103,107));
    CHECK(d->paints[find(d,L"warning").value].color==RGB(204,51,0));
    CHECK(d->paints[find(d,L"lower").value].color==RGB(34,34,34));
    doc_free(d);
    d=html("<span style='color:var(--absent, rgb(12,34,56))'>fallback</span>");
    CHECK(d->paints[find(d,L"fallback").value].color==RGB(12,34,56));
    doc_free(d);
}
static void actions(void) {
    Doc *d=html("<button>plain</button><button id='one&amp;two'><b>pressed</b></button>"
                "<a href='brisa-click:wrapper'><button id=inner>nested</button></a>"
                "<a href='/real'><button id=another>ordinary</button></a>"
                "<span data-brisa-click=other>marked</span><div id=mine data-brisa-click='1'>withid</div>"
                "<video src='movie.mp4?a=1&amp;b=2'><source src=extra>fallback</video>"
                "<audio><source src=song.mp3><source src=extra></audio><picture><source src=still></picture>");
    CHECK(!find(d,L"plain").link);
    link(d,L"pressed",L"brisa-click:one&two");
    link(d,L"nested",L"brisa-click:wrapper");
    link(d,L"ordinary",L"/real");
    link(d,L"marked",L"brisa-click:other");
    link(d,L"withid",L"brisa-click:mine");
    link(d,L"Play video",L"movie.mp4?a=1&b=2");
    link(d,L"Play audio",L"song.mp3");
    CHECK(doc_find(d,L"fallback",-1,1)<0);
    int media=0;
    WCHAR scratch[URL_CAP];
    for (int i=0;i<d->nn;i++) {
        const Node *n=doc_node(d,i);
        if (n->kind==TEXT_RUN && wcsstr(doc_string(d,n->text,scratch),L"Play ")) media++;
    }
    CHECK(media==2);
    doc_free(d);
    d=html("<source type='audio/mp3' src='song'><video><source src='clip'></video>");
    link(d,L"audio",L"song"); link(d,L"deo",L"clip");
    doc_free(d);
}
static void rendering(void) {
    Doc *d=html("<style>body{background:#234} button{display:block;margin:11px 4px 13px 21px;"
                "font-size:30px;text-decoration:underline;color:#fff;background:#d04}</style>"
                "<body><button id=go>Click</button>after</body>");
    Type t={.scale=96};
    HDC dc=CreateCompatibleDC(NULL);
    HBITMAP bitmap=CreateBitmap(400,240,1,32,NULL);
    CHECK(dc && bitmap);
    HGDIOBJ previous=SelectObject(dc,bitmap);
    layout(d,&t,dc,400);
    CHECK(d->nr==2 && !d->layout_limit);
    Run r=*doc_run(d,0),after=*doc_run(d,1);
    CHECK(r.x==43 && r.y==19 && r.h>after.h && after.x==22 && after.y==r.y+r.h+13);
    CHECK(hit_test(d,r.x+1,r.y+1)==r.node && hit_test(d,after.x,after.y)==-1);
    draw_page(d,&t,dc,(RECT){0,0,400,240},0,0,-1);
    CHECK(GetPixel(dc,0,0)==RGB(34,51,68));
    CHECK(GetPixel(dc,r.x,r.y+r.h-1)==RGB(221,0,68));
    type_free(&t);
    SelectObject(dc,previous);
    DeleteObject(bitmap); DeleteDC(dc);
    doc_free(d);
}
static void primer(void) {
    const char s[]="<main><div data-hidden-regular=true>Mobile actions</div>"
        "<div data-hidden-narrow=true>Wide actions</div><div class='hide-lg hide-xl'>Toggle</div>"
        "<div class='hide-sm hide-md'>Heading</div><div class=stickyContainerHidden__abc>Duplicate</div>"
        "<div class=styled-input-container><div aria-hidden=true class=styled-input-content>Query</div>"
        "<div><div aria-hidden=true>Measure</div></div></div><div aria-hidden=true>Graphic</div>"
        "<ul class=stateFilters__ABC><li><a href='/open'><div>Open</div></a></li><li>Closed</li></ul>"
        "<table><tr class=diff-line-row><td class=diff-line-number>1561</td>"
        "<td class=diff-text-cell data-line-anchor=diff-abcL4><code class='diff-text deletion'>"
        "<span>-</span><div class=diff-text-inner>  <span>old</span> &lt;x&gt;</div></code></td></tr>"
        "<tr class=diff-line-row><td class=diff-text-cell><code class='diff-text addition'>"
        "<span>+</span><div class=diff-text-inner>  new</div></code></td></tr></table></main>";
    for (int wide=0;wide<=1;wide++) {
        Doc *d=document_view(s,sizeof s-1,CP_UTF8,L"https://github.com/org/repo",NULL,0,FALSE,wide?1100:460);
        CHECK(d && !d->limited && (doc_find(d,L"Mobile actions",-1,1)<0)==wide);
        CHECK((doc_find(d,L"Wide actions",-1,1)>=0)==wide && (doc_find(d,L"Heading",-1,1)>=0)==wide);
        CHECK((doc_find(d,L"Toggle",-1,1)<0)==wide && doc_find(d,L"Duplicate",-1,1)<0);
        CHECK(find(d,L"Graphic").count && find(d,L"Query").count && doc_find(d,L"Measure",-1,1)<0);
        CHECK(doc_find(d,L"1561",-1,1)<0 && doc_find(d,L"\x2022",-1,1)<0);
        link(d,L"Open",L"/open");
        Node a=find(d,L"-  old <x>"),b=find(d,L"+  new");
        CHECK(a.format==(MONO|PREFORMAT) && d->paints[a.value].background==RGB(255,235,233));
        CHECK(b.format==a.format && d->paints[b.value].background==RGB(218,251,225));
        CHECK(doc_anchor(d,L"diff-abcL4")>=0);
        doc_free(d);
    }
    Doc *d=html(s);
    CHECK(find(d,L"Duplicate").count && find(d,L"Measure").count && find(d,L"1561").count);
    doc_free(d);
}
static void github(void) {
    const char s[]="<table><tr><td class='blob-code blob-code-hunk'>@@ -1 +1 @@</td></tr>"
        "<tr><td class=blob-num id=diff-abcL1 data-line-number=1></td>"
        "<td class=blob-num id=diff-abcR1 data-line-number=1></td><td class=blob-code>"
        "<span class='blob-code-inner blob-code-marker' data-code-marker=' '>  context</span></td></tr>"
        "<tr><td class=blob-code><span class=blob-code-marker data-code-marker='-'>  old</span></td></tr>"
        "<tr><td class=blob-code><span class=blob-code-marker data-code-marker='+'>  new</span></td></tr></table>"
        "<span class=blob-code-marker data-code-marker='+'>Plain</span>"
        "<include-fragment src='/org/repo/releases/expanded_assets/v1'>Loading</include-fragment>"
        "<include-fragment src='https://example.org/releases/expanded_assets/v2'></include-fragment>"
        "<include-fragment src='/other?next=/releases/expanded_assets/v3'></include-fragment>"
        "<include-fragment src='/other#/releases/expanded_assets/v4'></include-fragment>"
        "<form><include-fragment src='/org/repo/releases/expanded_assets/v5'></include-fragment></form>";
    Doc *d=document(s,sizeof s-1,CP_UTF8,L"https://github.com/org/repo",FALSE);
    CHECK(d && !d->limited && !d->np && !find(d,L"Plain").format);
    Node row=find(d,L"context"),a=find(d,L"-  old"),b=find(d,L"+  new");
    CHECK(row.format==(MONO|PREFORMAT) && row.count==10 && a.format==row.format && b.format==row.format);
    CHECK(d->paints[a.value].background==RGB(255,235,233) && d->paints[b.value].background==RGB(218,251,225));
    CHECK(d->paints[find(d,L"@@").value].background==RGB(221,244,255));
    link(d,L"View release assets",L"https://github.com/org/repo/releases/expanded_assets/v1");
    int at=doc_find(d,L"View release assets",-1,1);
    CHECK(doc_find(d,L"View release assets",at,1)==at && doc_find(d,L"Loading",-1,1)<0);
    Type t={.scale=96}; HDC dc=CreateCompatibleDC(NULL); CHECK(dc);
    layout(d,&t,dc,700);
    int y=find(d,L"context").y;
    CHECK(y>0 && doc_anchor(d,L"diff-abcL1")==y && doc_anchor(d,L"diff-abcR1")==y);
    type_free(&t); DeleteDC(dc); doc_free(d);
    d=html(s);
    CHECK(!find(d,L"context").format && find(d,L"Loading").count && doc_find(d,L"View release assets",-1,1)<0);
    doc_free(d);
}
static void source_rows(void) {
    Doc *d=html("<main><p>Overview</p><div aria-hidden=true data-tab-size=4>"
                "<div class=line-number data-line-number=1>1</div>"
                "<div class=line-number data-line-number=2>2</div>"
                "<div id=LC1 data-line-number=1><span>static</span> <span>int</span> f()</div>"
                "<div id=LC2 data-line-number=2>\n</div>"
                "<div id=LC3 data-line-number=3>\treturn <span>a</span> &lt; b;</div></div>"
                "<table><tr><td colspan=2><div><a href='/src'>src</a></div></td>"
                "<td colspan=1><div><a href='/src'>src</a></div></td>"
                "<td colspan=2><a href='/other'>src</a></td></tr></table></main>");
    CHECK(doc_find(d,L"1",-1,1)<0 && find(d,L"static int f()").format==(MONO|PREFORMAT));
    CHECK(find(d,L"    return a < b;").count==17);
    int a=doc_find(d,L"src",-1,1),b=doc_find(d,L"src",a,1);
    CHECK(a>=0 && a!=b && doc_find(d,L"src",b,1)==a);
    Type t={.scale=96};
    HDC dc=CreateCompatibleDC(NULL);
    CHECK(dc);
    layout(d,&t,dc,500);
    CHECK(doc_anchor(d,L"L1")==doc_node(d,d->main_at)->y);
    CHECK(doc_anchor(d,L"L3")==doc_anchor(d,L"LC3") && doc_anchor(d,L"L3")>doc_anchor(d,L"L2"));
    CHECK(doc_anchor(d,L"L2")>doc_anchor(d,L"LC1"));
    type_free(&t); DeleteDC(dc); doc_free(d);
}
static void live_snapshot(void) {
    static const char snapshot[]="<style>.delete{display:none}li:hover .delete{display:block}"
        ".delete:after{content:'×'}</style><ul><li>Task<button class=delete data-brisa-click=remove></button>"
        "<button class=delete style='display:none' data-brisa-click=hidden>Unused</button></li></ul>"
        "<x-list data-brisa-root=live><template shadowrootmode=open><x-item data-brisa-root=live>"
        "<template shadowrootmode=closed><button data-brisa-click=edit>Rename</button></template></x-item>"
        "</template></x-list><div style='width:53px;height:37px;background-color:#17563b'></div>"
        "<input type=radio name=unit checked id=cm data-brisa-click=metric><label for=cm>Metric</label>"
        "<textarea data-brisa-input=42>Caf&eacute;\n&lt;img src=bad&gt;</textarea>";
    Doc *d=live(snapshot);
    CHECK(!d->np && d->ncontrols==1);
    link(d,L"×",L"brisa-click:remove"); link(d,L"Rename",L"brisa-click:edit");
    CHECK(doc_find(d,L"Unused",-1,1)<0);
    link(d,L"Metric",L"brisa-click:cm");
    CHECK(d->controls[0].kind==CONTROL_RADIO && d->controls[0].checked);
    int box=-1,field=-1;
    for (int i=0;i<d->nn;i++) {
        Node n=d->nodes[i];
        if (n.kind==COLOR_BOX) {
            CHECK(n.text==53 && n.count==37 && d->paints[n.value].background==RGB(23,86,59)); box=i;
        } else if (n.kind==FIELD) {
            WCHAR buf[URL_CAP];
            CHECK(n.count==1 && n.value<0 && !wcscmp(doc_string(d,-n.value,buf),L"Café\n<img src=bad>"));
            CHECK(!wcscmp(doc_string(d,n.link,buf),L"42")); field=i;
        }
    }
    CHECK(box>=0 && field>box);
    Type t={.scale=96}; HDC dc=CreateCompatibleDC(NULL); CHECK(dc);
    layout(d,&t,dc,800);
    BOOL clicked=FALSE;
    for (int i=0;i<d->nr;i++) {
        Run r=*doc_run(d,i);
        if ((int)r.node==field) {
            CHECK(r.h==76 && hit_test(d,r.x+5,r.y+60)==field); clicked=TRUE;
        }
    }
    CHECK(clicked); type_free(&t); DeleteDC(dc); doc_free(d);
}
static void live_slots(void) {
    Doc *d=live("<style>x-feed>.body{color:red}.byline{display:none}</style>"
        "<x-feed data-brisa-root=live><template shadowrootmode=open>"
        "<style>x-item>.byline{color:blue}.body{display:none}</style>"
        "<x-item data-brisa-root=live><template shadowrootmode=closed>"
        "<style>.byline,.body{display:none}slot{font-style:italic}</style>"
        "<slot name=title>unused inner</slot><slot>unused body</slot>"
        "<slot name=title>Second</slot><slot name=missing><b>Default</b></slot></template>"
        "<slot>unused outer</slot><span slot=title class=byline data-brisa-click=credit>Editor</span>"
        "<span slot=other>unused item</span></x-item>"
        "<slot name=title>unused title</slot><slot>Last</slot></template>"
        "<span class=body>First</span><b>Final</b><span slot=title>Headline</span>"
        "<span slot=Title>unused case</span></x-feed>");
    const WCHAR *order[]={L"Editor",L"First",L"Final",L"Second",L"Default",L"Headline",L"Last"};
    CHECK(d->nn==(int)ARRAYSIZE(order));
    for (int i=0;i<d->nn;i++) CHECK(doc_find(d,order[i],-1,1)==i);
    link(d,L"Editor",L"brisa-click:credit");
    CHECK(d->paints[find(d,L"Editor").value].color==RGB(0,0,255));
    CHECK(d->paints[find(d,L"First").value].color==RGB(255,0,0));
    CHECK(find(d,L"Final").format==(STRONG|ITALIC) && find(d,L"Default").format==(STRONG|ITALIC));
    CHECK(!find(d,L"Headline").format);
    doc_free(d);

    d=live("<x-shell data-brisa-root=live><template shadowrootmode=open>"
        "<x-child data-brisa-root=live><template shadowrootmode=closed>"
        "<slot name=in>unused inner</slot><slot name=out>Separate</slot>"
        "<slot>unused default</slot><slot name=extra>unused extra</slot></template>"
        "<slot slot=in name=out>unused outer</slot><slot name=more>unused more</slot>"
        "<slot slot=extra>Fallback</slot></x-child><slot name=out>Last</slot></template>"
        "<span slot=more>Footer</span><span slot=out>Forwarded</span><img slot=missing src=unused.png></x-shell>");
    CHECK(!d->np && d->nn==5 && doc_find(d,L"Forwarded",-1,1)==0);
    CHECK(doc_find(d,L"Separate",-1,1)==1 && doc_find(d,L"Footer",-1,1)==2);
    CHECK(doc_find(d,L"Fallback",-1,1)==3 && doc_find(d,L"Last",-1,1)==4);
    doc_free(d);

    d=live("<x-card data-brisa-root=live><template shadowrootmode=open>"
        "<input type=checkbox checked data-brisa-click=toggle><img src=private.png alt=Icon><slot></slot>"
        "</template><img src=public.png data-brisa-box=23></x-card>"
        "<form action='/search'><x-field data-brisa-root=live><template shadowrootmode=open>"
        "<button data-brisa-click=go>unused</button></template><input type=search name=q></x-field></form>");
    WCHAR scratch[URL_CAP];
    CHECK(d->ncontrols==1 && d->controls[0].kind==CONTROL_CHECK && d->controls[0].checked);
    CHECK(d->np==1 && !wcscmp(doc_string(d,d->pics[0].src,scratch),L"public.png") && find(d,L"Icon").count);
    CHECK(d->nboxes==1 && d->boxes[0].id==23 && doc_find(d,L"unused",-1,1)<0);
    int fields=0;
    for (int i=0;i<d->nn;i++) fields+=d->nodes[i].kind==FIELD;
    CHECK(fields==1);
    doc_free(d);
}
static void live_growth(void) {
    /* Keep the enclosing host open across several reallocations. Each row
       uses the same private sheet and projects its own light child once. */
    enum { ROWS=400 };
    const char row[]="<x-row data-brisa-root=live><template shadowrootmode=closed>"
        "<style data-brisa-css=1>%s</style><span class=tag>Row</span><slot name=value>unused</slot>"
        "</template><b slot=value>%03d</b></x-row>";
    char *s=malloc(ROWS*sizeof row+1024);
    CHECK(s);
    int n=sprintf(s,"<x-list data-brisa-root=live><template shadowrootmode=open><section>");
    for (int i=0;i<ROWS;i++) n+=sprintf(s+n,row,i?"":".tag{color:#246}b{display:none}",i);
    strcpy(s+n,"</section></template>unused list</x-list>");
    Doc *d=live(s);
    free(s);
    WCHAR scratch[URL_CAP],label[16];
    CHECK(d->nn==2*ROWS+2 && d->nodes[0].kind==GAP && d->nodes[d->nn-1].kind==GAP);
    for (int i=0;i<ROWS;i++) {
        Node a=d->nodes[2*i+1],b=d->nodes[2*i+2];
        CHECK(a.kind==TEXT_RUN && b.kind==TEXT_RUN && b.format==STRONG);
        CHECK(!wcscmp(doc_string(d,a.text,scratch),L"Row") && d->paints[a.value].color==RGB(34,68,102));
        wsprintfW(label,L"%03d",i);
        CHECK(!wcscmp(doc_string(d,b.text,scratch),label) && !b.value);
    }
    doc_free(d);
}
static void live_limits(void) {
    static const struct { int depth,breaks,bytes; BOOL basic,vm; } cases[]={
        {16,0,0,TRUE,TRUE},{17,0,0,FALSE,TRUE},{32,0,0,FALSE,TRUE},{33,0,0,FALSE,FALSE},
        {0,189,0,TRUE,TRUE},{0,200,0,FALSE,TRUE},{0,4093,0,FALSE,TRUE},{0,4097,0,FALSE,FALSE},
        {0,0,64*1024,TRUE,TRUE},{0,0,64*1024+1,FALSE,TRUE},
        {0,0,512*1024,FALSE,TRUE},{0,0,512*1024+1,FALSE,FALSE}
    };
    const char tail[]="--></template>Original</x-panel>";
    char *s=malloc(512*1024+1024);
    CHECK(s);
    /* Neither a marker in ordinary HTML nor a snapshot alone raises the limits. */
    for (int k=0;k<(int)ARRAYSIZE(cases);k++) for (int mode=0;mode<3;mode++) {
        int start=sprintf(s,"<x-panel%s>",mode==1?"":" data-brisa-root=live");
        int n=start+sprintf(s+start,"<template shadowrootmode=open>");
        for (int i=0;i<cases[k].breaks;i++) n+=sprintf(s+n,"<br>");
        for (int i=0;i<cases[k].depth;i++) n+=sprintf(s+n,"<b>");
        n+=sprintf(s+n,"Projected");
        for (int i=0;i<cases[k].depth;i++) n+=sprintf(s+n,"</b>");
        n+=sprintf(s+n,"<!--");
        if (cases[k].bytes) {
            int end=start+cases[k].bytes-(int)(sizeof tail-1);
            CHECK(end>=n);
            memset(s+n,'x',end-n); n=end;
        }
        sprintf(s+n,"%sAfter",tail);
        Doc *d=mode?live(s):html(s);
        BOOL projected=mode==2?cases[k].vm:cases[k].basic;
        CHECK((doc_find(d,L"Projected",-1,1)>=0)==projected);
        CHECK((doc_find(d,L"Original",-1,1)<0)==projected && find(d,L"After").count);
        doc_free(d);
    }
    free(s);
}
static void live_styles(void) {
    Doc *d=live("<x-list data-brisa-root=live><template shadowrootmode=open>"
        "<style>.chip{display:none}x-item{background:rgb(20,40,60)}</style>"
        "<x-item data-brisa-root=live><template shadowrootmode=open>"
        "<style data-brisa-css=32>.chip{background:var(--stripe);color:var(--ink)}</style>"
        "<span class=chip>First</span></template></x-item>"
        "<x-item data-brisa-root=live><template shadowrootmode=closed>"
        "<style data-brisa-css=32></style><style>.chip{color:blue}</style>"
        "<span class=chip>Mixed</span></template></x-item>"
        "<x-item style='background:rgb(100,40,140)' data-brisa-root=live><template shadowrootmode=open>"
        "<style data-brisa-css=32></style><span class=chip>Reused"
        "<b style='background:rgba(1,2,3,0)'>Clear</b></span></template></x-item>"
        "</template></x-list><span class=chip>Outside</span>"
        "<style>:root{--stripe:repeating-linear-gradient(45deg, var(--wash) 0 4px, red 4px 8px);"
        "--wash:rgba(220,120,20,.5);--ink:rgba(40,80,200,0.25)}.chip{color:lime}</style>");
    Paint first=d->paints[find(d,L"First").value],mixed=d->paints[find(d,L"Mixed").value];
    Paint reused=d->paints[find(d,L"Reused").value];
    CHECK(first.background==RGB(120,80,40) && first.color==RGB(100,80,80));
    CHECK(mixed.background==first.background && mixed.color==RGB(0,0,255));
    CHECK(reused.background==RGB(160,80,80) && reused.color==RGB(130,80,110));
    CHECK(find(d,L"Clear").value==find(d,L"Reused").value);
    CHECK(d->paints[find(d,L"Outside").value].color==RGB(0,255,0));
    doc_free(d);
}
static void live_invalid(void) {
    static const char *const bad[]={"<style data-brisa-css=0>b{color:red}</style>",
        "<style data-brisa-css=33>b{color:red}</style>","<style data-brisa-css=1x>b{color:red}</style>",
        "<style data-brisa-css=''></style>","<style data-brisa-css>b{color:red}</style>",
        "<style data-brisa-css=1 DATA-BRISA-CSS=2>b{color:red}</style>",
        "<slot name=out slot=in slot=other></slot>","<slot slot='in&amp;out'></slot>",
        "<style data-brisa-css=1></style>",
        "<style data-brisa-css=2></style><style data-brisa-css=2>b{color:red}</style>",
        "<style data-brisa-css=3>b{color:red}</style><style data-brisa-css=3>b{color:blue}</style>"};
    for (int i=0;i<(int)ARRAYSIZE(bad);i++) {
        char s[1024];
        sprintf(s,"<x-one data-brisa-root=live><template shadowrootmode=open>"
            "<style data-brisa-css=1>b{color:red}</style><b>Valid</b></template></x-one>"
            "<x-two data-brisa-root=live><template shadowrootmode=open>"
            "<input type=checkbox checked><button data-brisa-click=go data-brisa-box=7>unused</button>"
            "<x-bad data-brisa-root=live><template shadowrootmode=closed>%s</template></x-bad>"
            "</template><a href='/original'>Original</a></x-two><b>After</b>",bad[i]);
        Doc *d=live(s);
        CHECK(!d->ncontrols && !d->nboxes && doc_find(d,L"unused",-1,1)<0);
        CHECK(d->paints[find(d,L"Valid").value].color==RGB(255,0,0) && !find(d,L"After").value);
        link(d,L"Original",L"/original");
        doc_free(d);
    }
}
static RECT measured(Doc *d,int id) {
    int i=0;
    while (i<d->nboxes && d->boxes[i].id!=id) i++;
    CHECK(i<d->nboxes);
    return d->boxes[i].bounds;
}
static void live_boxes(void) {
    const char s[]="<p>Before</p><x-panel data-brisa-root=live data-brisa-box=10><template shadowrootmode=open>"
        "<div data-brisa-box=11 style='width:61px;height:29px;"
        "background:repeating-linear-gradient(rgba(12, 34, 56, 1) 0, red 4px)'></div>"
        "<span data-brisa-click=go data-brisa-box=12><slot>Unused</slot></span>"
        "<span data-brisa-box=13></span><span data-brisa-box=14 hidden>Unused</span></template>"
        "<span data-brisa-box=7>Several words that wrap at the narrow width</span>"
        "<span data-brisa-box=8 slot=missing>Unused</span></x-panel>"
        "<p><template shadowrootmode=closed><span data-brisa-box=15 data-brisa-click=no>After</span></template></p>";
    Doc *d=html(s);
    CHECK(!d->nboxes && !find(d,L"Several").link);
    doc_free(d);
    d=live(s);
    CHECK(d->nboxes==5 && !find(d,L"After").link && doc_find(d,L"Unused",-1,1)<0);
    link(d,L"Several",L"brisa-click:go");
    int node=doc_find(d,L"Several",-1,1);
    Type t={.scale=96}; HDC dc=CreateCompatibleDC(NULL); CHECK(dc);
    for (int narrow=0;narrow<=1;narrow++) {
        layout(d,&t,dc,narrow?160:800);
        CHECK(!d->layout_limit && (narrow?d->nr>4:d->nr==4));
        Run r=*doc_run(d,1);
        Node chip=*doc_node(d,r.node);
        CHECK(chip.kind==COLOR_BOX && d->paints[chip.value].background==RGB(12,34,56));
        RECT fill={r.x,r.y,r.x+61,r.y+29},text={0},both;
        for (int i=2;i<d->nr-1;i++) {
            r=*doc_run(d,i);
            CHECK((int)r.node==node && hit_test(d,r.x+1,r.y+1)==node);
            RECT line={r.x,r.y,r.x+r.w,r.y+r.h};
            UnionRect(&text,&text,&line);
        }
        UnionRect(&both,&fill,&text);
        RECT host=measured(d,10),color=measured(d,11),label=measured(d,12),empty=measured(d,13);
        RECT projected=measured(d,7);
        CHECK(EqualRect(&projected,&text));
        CHECK(EqualRect(&color,&fill) && EqualRect(&label,&text) && EqualRect(&host,&both));
        CHECK(!empty.left && !empty.top && !empty.right && !empty.bottom);
    }
    type_free(&t); DeleteDC(dc); doc_free(d);
}

static void embedded_rows(void) {
    static const char head[]="<script type=application/json data-target=react-app.embeddedData>"
        "{\"codeViewBlobLayoutRoute.StyledBlob\":{\"rawLines\":[\"first\",";
    static const char body[]="}}</script><div data-tab-size=4><div id=LC1 data-line-number=1>first</div>"
        "<div class='viewRemainderLink__Z'>More</div><div class='viewRemainderLink__Z'>Again</div></div>";
    static const char *const rows[]={"\"\\t\\u003cimg src=never> &amp; \\\"quoted\\\" \\\\end\",\"\",\"final\\r\"]",
        "\"final\",false]","\"final\",\"\\uZZZZ\"]","\"final\",\"\\uD800\"]","\"final\",]","\"final\""};
    for (int k=-1;k<(int)ARRAYSIZE(rows);k++) {
        BOOL owned=k==-1;
        int size=owned?320*1024:2048;
        char *s=VirtualAlloc(NULL,size,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE);
        CHECK(s);
        int n=sprintf(s,"%s%s",head,rows[max(k,0)]);
        memcpy(s+n,body,strlen(body));
        n+=(int)strlen(body);
        if (owned) {
            char *at=strstr(s,"<div data-tab");
            CHECK(at);
            memmove(at+180000,at,n-(at-s));
            memset(at,' ',180000); n+=180000;
            memset(s+n,' ',size-n); n=size;
        }
        Doc *d=owned?document_owned(s,n,CP_UTF8,base,NULL,0):document(s,n,CP_UTF8,base,FALSE);
        CHECK(d && !d->np && !d->limited);
        if (owned) {
            MEMORY_BASIC_INFORMATION mbi;
            CHECK(VirtualQuery(s+65536,&mbi,sizeof mbi) && mbi.State==MEM_RESERVE);
        }
        CHECK(VirtualFree(s,0,MEM_RELEASE));
        int first=doc_find(d,L"first",-1,1),last=doc_find(d,L"final",-1,1);
        CHECK(first>=0 && doc_find(d,L"first",first,1)==first);
        if (k>0) CHECK(last<0);
        else {
            CHECK(find(d,L"    <img src=never> &amp; \"quoted\" \\end").format==(MONO|PREFORMAT));
            CHECK(last>first && doc_find(d,L"final",last,1)==last);
            Type t={.scale=96}; HDC dc=CreateCompatibleDC(NULL);
            CHECK(dc); layout(d,&t,dc,650);
            CHECK(doc_anchor(d,L"L4")>doc_anchor(d,L"L3") && doc_anchor(d,L"L3")>doc_anchor(d,L"L2"));
            CHECK(doc_anchor(d,L"L2")>doc_anchor(d,L"L1") && doc_anchor(d,L"L5")==-1);
            type_free(&t); DeleteDC(dc);
        }
        doc_free(d);
    }
}
static void compression(void) {
    /* 59 pool words per row: both encodings straddle 8 KiB pages, including
       headers in the last word. Leave a partial page in all three arenas. */
    enum { ROWS=2305, WORDS=8192/sizeof(WCHAR) };
    static const char row[]="<a id='row%04d' href='/entry/%04d'>Latin%04d abcdefghijklmnopqrstuvwxyz</a>"
                            "<i>Wide%04d &#x20ac; abcdefghijklmno</i><br>";
    char *s=malloc(ROWS*sizeof row);
    CHECK(s);
    int len=0;
    for (int i=0;i<ROWS;i++) len+=sprintf(s+len,row,i,i,i,i);
    Doc *d=html(s);
    free(s);
    CHECK(d->nn==4*ROWS && !d->cache);
    int pool=d->pool_bytes,nodes=d->node_bytes;
    HDC dc=CreateCompatibleDC(NULL);
    CHECK(dc);
    Type t={.scale=96};
    layout(d,&t,dc,1100);
    CHECK(d->cache && d->bounds && !d->layout_limit && d->nr==2*ROWS);
    CHECK(d->pool_bytes<pool && d->node_bytes<nodes && d->run_bytes<d->nr*(int)sizeof(Run));
    int height=d->height,split=0,header=0;
    WCHAR scratch[URL_CAP],expected[80];
    for (int i=ROWS-1;i>=0;i--) {
        Node a=*doc_node(d,4*i+1),b=*doc_node(d,4*i+2);
        CHECK(a.kind==TEXT_RUN && a.link && b.kind==TEXT_RUN && b.format==ITALIC);
        int x=a.text%WORDS,y=b.text%WORDS;
        if (x==WORDS-1) header|=1;
        else if (x+1+(a.count+1)/2>WORDS) split|=1;
        if (y==WORDS-1) header|=2;
        else if (y+1+b.count>WORDS) split|=2;
        wsprintfW(expected,L"Latin%04d abcdefghijklmnopqrstuvwxyz",i);
        CHECK(!wcscmp(doc_string(d,a.text,scratch),expected));
        wsprintfW(expected,L"Wide%04d \u20ac abcdefghijklmno",i);
        CHECK(!wcscmp(doc_string(d,b.text,scratch),expected));
        wsprintfW(expected,L"/entry/%04d",i);
        CHECK(!wcscmp(doc_string(d,a.link,scratch),expected));
        Run r=*doc_run(d,2*i);
        CHECK(r.node==4*i+1 && r.y==a.y && r.count==a.count);
        CHECK(hit_test(d,r.x+1,r.y+1)==r.node);
    }
    CHECK(split==3 && header==3);
    CHECK(doc_find(d,L"Wide2221",-1,1)==4*2221+2);
    CHECK(doc_find(d,L"Latin0694",0,-1)==4*694+1);
    layout(d,&t,dc,210);
    CHECK(!d->layout_limit && d->nr>2*ROWS && d->height>height);
    layout(d,&t,dc,1100);
    CHECK(!d->layout_limit && d->nr==2*ROWS && d->height==height);
    Run last=*doc_run(d,d->nr-2);
    CHECK(last.node==d->nn-3 && doc_anchor(d,L"row2304")==last.y);
    CHECK(hit_test(d,last.x+1,last.y+1)==last.node);
    link(d,L"Latin2304",L"/entry/2304");
    type_free(&t);
    DeleteDC(dc);
    doc_free(d);
}
static void bounds(void) {
    const char s[]="<p>bounded</p><style>p{color:#def}</style>";
    const char rule[]=".irrelevant{display:none}";
    int n=sizeof rule-1;
    char *css=malloc(30000*n);
    CHECK(css);
    for (int i=0;i<30000;i++) memcpy(css+i*n,rule,n);
    Doc *d=document_css(s,sizeof s-1,CP_UTF8,base,css,30000*n);
    free(css);
    CHECK(d && !d->limited && d->paints[find(d,L"bounded").value].color==RGB(221,238,255));
    doc_free(d);
    char vars[16384];
    int used=sprintf(vars,":root{--first:#123;");
    for (int i=0;i<800;i++) used+=sprintf(vars+used,"--key%d:#eee;",i);
    used+=sprintf(vars+used,"}span{color:var(--first);background:var(--absent,#456)}");
    const char text[]="<span>full</span>";
    d=document_css(text,sizeof text-1,CP_UTF8,base,vars,used);
    CHECK(d && !d->limited);
    Paint full=d->paints[find(d,L"full").value];
    CHECK(full.color==RGB(17,34,51) && full.background==RGB(68,85,102));
    doc_free(d);
    const char partial[]=":root{--key:#def}/*x*/p,div.test>i{color:var(--key,rgb(1,2,3));"
                         "background:url(';}') #fff;font:bold 14px/1.2 Arial;margin:1em 2px!important}/*";
    for (int i=0;i<(int)sizeof partial;i++) {
        d=document_css(s,sizeof s-1,CP_UTF8,base,partial,i);
        CHECK(d && !d->limited && find(d,L"bounded").count);
        doc_free(d);
    }
}
int main(void) {
    shadow(); shadow_fallback(); shadow_owned(); source_rows(); embedded_rows(); primer(); github();
    live_snapshot(); live_slots(); live_growth(); live_limits(); live_styles(); live_invalid(); live_boxes();
    cascade(); embedded(); responsive(); shorthands(); palette(); actions(); rendering(); compression(); bounds();
    puts("Style, layout and interaction tests passed.");
    return 0;
}
