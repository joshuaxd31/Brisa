#include "../doc.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr,"%s:%d: %s\n",__func__,__LINE__,#x); exit(1); } } while (0)
enum { W=480,H=300 };
static const RECT area={13,7,W-9,H-5};

static COLORREF background(HDC dc,Run r) {
    return GetPixel(dc,area.left+r.x,area.top+r.y+r.h-1);
}
static void check_ink(HDC dc,Run r) {
    for (int y=0;y<r.h;y++) for (int x=0;x<r.w;x++) {
        COLORREF c=GetPixel(dc,area.left+r.x+x,area.top+r.y+y);
        if (c!=CLR_INVALID && 3*GetRValue(c)+6*GetGValue(c)+GetBValue(c)>1650) return;
    }
    CHECK(0);
}
int main(void) {
    static const char html[]="<body style='background:#fff'><b>Normal</b><code>Code</code><br>"
        "<b style='background:#ff0;color:#000080'>Styled</b><br>"
        "<a href='link' style='color:#000'><b>Linked</b></a><hr>"
        "<form><input name=q></form><img src=a width=120 height=32>"
        "<img src=b width=4 height=2></body>";
    Doc *d=document(html,sizeof html-1,CP_UTF8,L"https://example.org/",FALSE);
    CHECK(d && d->np==2);
    unsigned char pixels[24];
    for (int i=0;i<24;i+=3) { pixels[i]=24; pixels[i+1]=70; pixels[i+2]=222; }
    d->pics[1].image=(Photo){4,2,pixels};
    Type t={.scale=96};
    HDC dc=CreateCompatibleDC(NULL);
    BITMAPINFO bi={.bmiHeader={.biSize=sizeof(BITMAPINFOHEADER),.biWidth=W,.biHeight=-H,
        .biPlanes=1,.biBitCount=32,.biCompression=BI_RGB}};
    void *bits=NULL;
    HBITMAP bmp=CreateDIBSection(dc,&bi,DIB_RGB_COLORS,&bits,NULL,0);
    CHECK(dc && bmp && bits);
    HGDIOBJ old=SelectObject(dc,bmp);
    layout(d,&t,dc,area.right-area.left);
    CHECK(d->nr==8 && !d->layout_limit);
    Run normal=*doc_run(d,0),code=*doc_run(d,1),css=*doc_run(d,2),link=*doc_run(d,3);
    Run rule=*doc_run(d,4),field=*doc_run(d,5),placeholder=*doc_run(d,6),image=*doc_run(d,7);
    int hover=doc_node(d,link.node)->link;
    draw_page(d,&t,dc,area,0,0,-1);
    CHECK(background(dc,normal)==RGB(255,255,255) && background(dc,css)==RGB(255,255,0));
    CHECK(background(dc,image)==RGB(222,70,24));
    t.dark=TRUE;
    draw_page(d,&t,dc,area,0,0,-1);
    COLORREF page=GetPixel(dc,area.left,area.top),field_bg=background(dc,field);
    CHECK(page==background(dc,normal) && page!=background(dc,css) && page!=background(dc,code));
    CHECK(GetGValue(page)<80 && GetGValue(background(dc,css))<100 && GetGValue(field_bg)<100);
    CHECK(GetGValue(background(dc,rule))<128 && GetGValue(background(dc,placeholder))<100);
    CHECK(background(dc,image)==RGB(222,70,24));
    check_ink(dc,normal); check_ink(dc,css); check_ink(dc,link); check_ink(dc,field);
    draw_page(d,&t,dc,area,0,hover,css.node);
    COLORREF hot=background(dc,link),mark=background(dc,css);
    CHECK(hot!=page && mark!=page && hot!=mark);
    check_ink(dc,link); check_ink(dc,css);
    draw_page(d,&t,dc,area,0,doc_node(d,field.node)->link,-1);
    CHECK(background(dc,field)!=field_bg);

    /* Repaint scrolled content in bands, including cuts through glyphs and images. */
    static DWORD expected[W*H];
    GdiFlush(); memset(bits,0x55,sizeof expected);
    draw_page(d,&t,dc,area,9,hover,css.node);
    GdiFlush(); memcpy(expected,bits,sizeof expected);
    CHECK(expected[0]==0x55555555 && expected[area.top*W+area.left-1]==0x55555555);
    memset(bits,0x55,sizeof expected);
    for (int y=area.top;y<area.bottom;y+=17) {
        RECT band={area.left,y,area.right,min(area.bottom,y+17)};
        draw_page(d,&t,dc,band,9+y-area.top,hover,css.node);
    }
    GdiFlush(); CHECK(!memcmp(expected,bits,sizeof expected));
    int saved=SaveDC(dc);
    CHECK(saved && IntersectClipRect(dc,0,0,5,5)>NULLREGION);
    draw_page(d,&t,dc,area,0,0,-1);
    RECT clip;
    CHECK(GetClipBox(dc,&clip)>NULLREGION && clip.right==5 && clip.bottom==5);
    RestoreDC(dc,saved);
    GdiFlush(); CHECK(!memcmp(expected,bits,sizeof expected));
    type_free(&t);
    CHECK(t.dark && !t.scale);
    t.dark=FALSE; t.scale=96;
    draw_page(d,&t,dc,area,0,0,-1);
    CHECK(background(dc,css)==RGB(255,255,0) && background(dc,normal)==RGB(255,255,255));
    type_free(&t);
    SelectObject(dc,old); DeleteObject(bmp); DeleteDC(dc);
    d->pics[1].image=(Photo){0}; doc_free(d);
    puts("Dark page rendering, theme changes and clipped bands passed.");
    return 0;
}
