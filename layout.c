#include "doc.h"
#include <wchar.h>

static int px(const Type *t,int x) { return MulDiv(x,t->scale,96); }
static HFONT face(Type *t,int f,int explicit_size) {
    int size=font_size(f,explicit_size);
    int index=(size-FONT_MIN)*16+(f&(STRONG|ITALIC|MONO))+((f&UNDERLINE)?4:0);
    if (!t->fonts[index]) {
        t->fonts[index]=CreateFontW(-px(t,size),0,0,0,(f&STRONG)?FW_BOLD:FW_NORMAL,!!(f&ITALIC),!!(f&UNDERLINE),0,
            DEFAULT_CHARSET,0,0,CLEARTYPE_QUALITY,0,(f&MONO)?L"Consolas":L"Segoe UI");
    }
    return t->fonts[index];
}
void type_free(Type *t) {
    for (size_t i=0;i<ARRAYSIZE(t->fonts);i++) if (t->fonts[i]) DeleteObject(t->fonts[i]);
    *t=(Type){.dark=t->dark};
}

typedef struct { int left,right,x,y,lh,side_left,side_end; HFONT selected; } Flow;
static int edge(const Flow *f) { return f->y<f->side_end?min(f->side_left,f->right):f->right; }
static void newline(Flow *f) {
    f->y+=f->lh;
    f->x=f->left;
    f->lh=0;
}
static void run(Doc *d,int i,int x,int y,int w,int h,int off,int count) {
    int size=(int)sizeof(Run);
    if (!doc_grow(d->runs,&d->run_bytes,(d->nr+1)*size,98304*size)) {
        d->layout_limit=TRUE;
        return;
    }
    d->runs[d->nr++]=(Run){.node=i,.x=x,.y=y,.w=w,.h=h,.off=off,.count=count};
}
static void paragraph(Doc *d,Type *t,HDC dc,int i,Flow *f,WCHAR *scratch) {
    Node *n=d->nodes+i;
    const WCHAR *s=doc_string(d,n->text,scratch);
    HFONT font=face(t,n->format,d->paints[n->value].size);
    if (font!=f->selected) { SelectObject(dc,font); f->selected=font; }
    int at=0;
    while (at<n->count && !d->layout_limit) {
        if (f->x==f->left && !(n->format&PREFORMAT)) while (at<n->count && s[at]==' ') at++;
        if (at==n->count) return;
        int available=edge(f)-f->x;
        if (available<=0 && f->x>f->left) { newline(f); continue; }
        SIZE dim={0}; int fits=0;
        /* Limit the measurement span as well as the draw span. Long code
           samples otherwise cause a quadratic series of GDI measurements. */
        int total=min(768,n->count-at);
        if (total>1 && IS_HIGH_SURROGATE(s[at+total-1])) total--;
        if (!GetTextExtentExPointW(dc,s+at,total,max(1,available),&fits,NULL,&dim)) return;
        if (fits<total) {
            int cut=fits;
            if (!(n->format&PREFORMAT)) while (cut>0 && s[at+cut]!=' ' && s[at+cut-1]!='-') cut--;
            if (cut>0) fits=cut;
            else if (f->x!=f->left) { newline(f); continue; }
            if (!fits) fits=1;
            if (fits<total && IS_HIGH_SURROGATE(s[at+fits-1])) fits++;
            GetTextExtentPoint32W(dc,s+at,fits,&dim);
        }
        int h=dim.cy+px(t,(n->format&SMALL)?3:5);
        if (f->lh && h>f->lh) {
            for (int j=d->nr-1;j>=0 && d->runs[j].y>=f->y;j--) {
                Run *r=&d->runs[j];
                if (r->x>=f->left && r->x<f->x) r->y+=(h-f->lh)/2;
            }
        }
        f->lh=max(f->lh,h);
        run(d,i,f->x,f->y+(f->lh-h)/2,dim.cx,h,at,fits);
        f->x+=dim.cx;
        at+=fits;
        if (at<n->count && fits<total) newline(f);
    }
}

static void flow(Doc *d,Type *t,HDC dc,Flow *f,int start,int stop,BOOL sidebar) {
    WCHAR scratch[URL_CAP];
    int left=f->left,right=f->right,cap=(right-left)/4;
    for (int i=start;i<stop && !d->layout_limit;i++) {
        Node *n=&d->nodes[i];
        n->y=f->y;
        switch (n->kind) {
        case TEXT_RUN: paragraph(d,t,dc,i,f,scratch); break;
        case ANCHOR:
            /* Numbered source rows use the anchor's otherwise unused value.
               Give even empty lines height, and indent wrapped continuations. */
            if (n->value>0) {
                newline(f);
                n->y=f->y;
                int gutter=min(px(t,64),max(0,(edge(f)-f->left)/3));
                f->lh=px(t,22);
                if (gutter>=px(t,32)) {
                    run(d,i,f->left,f->y,gutter,f->lh,0,0);
                    f->left+=gutter;
                    f->x=f->left;
                }
            }
            break;
        case GAP:
            newline(f);
            f->y+=px(t,n->value);
            f->left=left+min(cap,px(t,n->inset.left));
            f->right=right-min(cap,px(t,n->inset.right));
            f->x=f->left;
            break;
        case COLOR_BOX: {
            newline(f);
            int w=min(px(t,(int)n->text),max(1,edge(f)-f->left)),h=px(t,min(800,(int)n->count));
            run(d,i,f->left,f->y,w,h,0,0);
            f->y+=h;
            break;
        }
        case RULE:
            newline(f);
            run(d,i,f->left,f->y,edge(f)-f->left,1,0,0);
            f->y++;
            break;
        case FIELD: {
            int height=px(t,n->count?76:33);
            newline(f);
            run(d,i,f->x,f->y,min(px(t,n->count?640:410),edge(f)-f->x),height,0,0);
            f->y+=height;
            break;
        }
        case CHECK_BOX: {
            int side=px(t,20);
            if (f->x+side>edge(f)) newline(f);
            run(d,i,f->x,f->y,side,side,0,0);
            f->x+=side+px(t,6);
            f->lh=max(f->lh,side+px(t,4));
            break;
        }
        case GRID_START: {
            /* Reflow explicit list tiles as rows. Keep document order for
               Find, box measurement and hit testing. Nested lists and side
               columns take the normal single-column path. */
            if (sidebar || n->value<=i || n->value>=stop) break;
            newline(f);
            int space=px(t,12),width=edge(f)-f->left;
            int cols=min(5,(width+space)/max(1,px(t,202)));
            if (cols<2) break;
            int y=f->y,base=f->left;
            for (int col=0;col<cols;col++) {
                Node *start=d->nodes+i;
                int end=start->value;
                if (end<=i || end>=stop || d->nodes[end].kind!=GRID_END) break;
                int l=base+col*(width+space)/cols,r=base+(col+1)*(width+space)/cols-space;
                Flow cell={.left=l,.right=r,.x=l,.y=y};
                start->y=y;
                flow(d,t,dc,&cell,i+1,end,TRUE);
                f->selected=NULL;
                f->y=max(f->y,cell.y);
                d->nodes[end].y=cell.y;
                i=end;
                if (col+1==cols || i+1>=stop || d->nodes[i+1].kind!=GRID_START) break;
                i++;
            }
            f->y+=space;
            break;
        }
        case FLOAT_START:
            if (sidebar || f->right-f->left<px(t,645) || n->value<=i || n->value>=stop) break;
            newline(f);
            f->side_left=f->right-px(t,310);
            int l=f->side_left+px(t,24),y=max(f->y,f->side_end);
            Flow side={.left=l,.right=f->right,.x=l,.y=y};
            flow(d,t,dc,&side,i+1,n->value,TRUE);
            f->selected=NULL;
            run(d,i,l-px(t,12),y,1,min(64000,side.y-y),0,0);
            f->side_end=side.y+px(t,6);
            i=n->value;
            break;
        case PICTURE: {
            Picture *q=&d->pics[n->value];
            int w=q->width,h=q->height;
            if (!w) w=(h && h<=32)?h:310;
            if (!h) h=(w<=32)?w:w*2/3;
            BOOL icon=w<=40 && h<=40;
            if (!icon || f->x+px(t,w)>edge(f)) newline(f);
            int avail=max(1,edge(f)-f->x),maxh=px(t, q->src?420:800);
            int rw=min(px(t,w),avail),rh=max(1,MulDiv(rw,h,w));
            if (rh>maxh) { rw=max(1,MulDiv(rw,maxh,rh)); rh=maxh; }
            if (!icon) f->y+=px(t,5);
            q->box_w=rw; q->box_h=rh; q->y=f->y;
            run(d,i,f->x+(icon?0:(avail-rw)/2),f->y,rw,rh,0,0);
            f->x+=rw+px(t,3);
            f->lh=max(f->lh,rh+px(t,icon?2:5));
            if (!icon) newline(f);
            break;
        }
        default: break;
        }
    }
    newline(f);
    f->y=max(f->y,f->side_end);
}

/* Inline baseline adjustments and floated tables can reverse the run order
   in Y. Index exact bounds after layout, keeping the original paint order.
   If the run arena is full, painting and hit testing use the linear path. */
enum { GROUP=64 };
static void index_runs(Doc *d) {
    if (d->nr<2*GROUP) return;
    int groups=(d->nr+GROUP-1)/GROUP;
    int bytes=d->nr*sizeof(Run)+groups*sizeof(RunBounds);
    if (!doc_grow(d->runs,&d->run_bytes,bytes,98304*sizeof(Run))) return;
    d->bounds=(RunBounds *)(d->runs+d->nr);
    for (int i=0;i<d->nr;i+=GROUP) {
        int top=d->runs[i].y,bottom=top;
        for (int j=i;j<min(i+GROUP,d->nr);j++) {
            Run *r=d->runs+j;
            top=min(top,r->y);
            bottom=max(bottom,r->y+r->h);
        }
        d->bounds[i/GROUP]=(RunBounds){top,bottom};
    }
}
static int visible_group(const Doc *d,int i,int top,int bottom) {
    if (!d->bounds) return i;
    while (i<d->nr) {
        RunBounds b=d->bounds[i/GROUP];
        if (b.bottom>top && b.top<bottom) break;
        i+=GROUP;
    }
    return i;
}

void layout(Doc *d,Type *t,HDC dc,int width) {
    if (!doc_begin_layout(d)) return;
    d->bounds=NULL;
    d->nr=0;
    d->layout_limit=FALSE;
    int pad=max(px(t,22),(width-px(t,1080))/2);
    Flow f={.left=pad,.x=pad,.right=max(width-pad,pad+16),.y=px(t,8)};
    int saved=SaveDC(dc);
    flow(d,t,dc,&f,0,d->nn,FALSE);
    d->height=f.y+px(t,45);
    /* Runs follow node order unless a sidebar was painted out of order.
       Skip unrelated runs on long pages with many measured click targets. */
    for (int i=0;i<d->nboxes;i++) {
        ScriptBox *box=&d->boxes[i];
        RECT b={INT_MAX,INT_MAX,0,0};
        int first=0,hi=d->nr;
        if (!f.side_end) while (first<hi) {
            int mid=(first+hi)/2;
            if ((int)d->runs[mid].node<box->first) first=mid+1;
            else hi=mid;
        }
        for (int j=first;j<d->nr;j++) {
            Run r=d->runs[j];
            if (!f.side_end && (int)r.node>=box->end) break;
            if ((int)r.node<box->first || (int)r.node>=box->end) continue;
            b.left=min(b.left,(int)r.x); b.top=min(b.top,r.y);
            b.right=max(b.right,(int)r.x+r.w); b.bottom=max(b.bottom,r.y+r.h);
        }
        box->bounds=b.left==INT_MAX?(RECT){0}:b;
    }
    index_runs(d);
    RestoreDC(dc,saved);
    doc_end_layout(d,d->bounds?((d->nr+GROUP-1)/GROUP)*sizeof(RunBounds):0);
}

static void fill(HDC dc,RECT r,COLORREF color) {
    SetDCBrushColor(dc,color);
    FillRect(dc,&r,GetStockObject(DC_BRUSH));
}

/* Keep readable CSS colors. Otherwise reflect lightness while retaining
   hue, then compress into separate ranges for surfaces and text. */
static COLORREF dark_color(COLORREF c,BOOL ink) {
    int r=GetRValue(c),g=GetGValue(c),b=GetBValue(c);
    int hi=max(r,max(g,b)),lo=min(r,min(g,b));
    if (ink) {
        if (3*r+6*g+b>=1900) return c;
        return RGB(232-(hi+lo-r)/4,237-(hi+lo-g)/4,242-(hi+lo-b)/4);
    }
    if (hi<=64) return c;
    int shift=255-hi-lo;
    return RGB(22+(shift+r)/6,29+(shift+g)/6,34+(shift+b)/6);
}

static int brightness(COLORREF c) {
    return 3*GetRValue(c)+6*GetGValue(c)+GetBValue(c);
}

static void draw_image(HDC dc, Type *t,Picture *q,RECT r) {
    Photo *pic=&q->image;
    int width=r.right-r.left,height=r.bottom-r.top;
    if (!pic->pixels) {
        fill(dc,r,t->dark?RGB(38,49,57):RGB(239,243,245));
        return;
    }
    int w=width,h=MulDiv(pic->h,w,pic->w);
    if (h>height) { h=height; w=MulDiv(pic->w,h,pic->h); }
    if (!q->tile && w>px(t,pic->w)) { w=px(t,pic->w); h=px(t,pic->h); }
    int x=r.left+(width-w)/2,y=r.top+(height-h)/2;
    BITMAPINFO bi={.bmiHeader={.biSize=sizeof(BITMAPINFOHEADER),.biWidth=pic->w,.biHeight=-pic->h,
        .biPlanes=1,.biBitCount=24,.biCompression=BI_RGB}};
    SetStretchBltMode(dc,HALFTONE);
    SetBrushOrgEx(dc,0,0,NULL);
    StretchDIBits(dc,x,y,w,h,0,0,pic->w,pic->h,pic->pixels,&bi,DIB_RGB_COLORS,SRCCOPY);
}

void draw_page(Doc *d,Type *t,HDC dc,RECT area,int scroll,int hover,int match) {
    WCHAR scratch[URL_CAP];
    const WCHAR *text=NULL;
    int last=-1;
    int saved=SaveDC(dc);
    if (!saved) return;
    RECT clip;
    if (IntersectClipRect(dc,area.left,area.top,area.right,area.bottom)<=NULLREGION ||
        GetClipBox(dc,&clip)<=NULLREGION) {
        RestoreDC(dc,saved);
        return;
    }
    COLORREF page=t->dark?dark_color(d->background,FALSE):d->background;
    fill(dc,clip,page);
    SetBkMode(dc,TRANSPARENT);
    int offset=area.top-scroll;
    HFONT selected=NULL;
    COLORREF color=CLR_INVALID;
    for (int i=0;i<d->nr;i++) {
        if (!(i%GROUP)) {
            i=visible_group(d,i,clip.top-offset,clip.bottom-offset);
            if (i>=d->nr) break;
        }
        const Run *r=doc_run(d,i);
        int y=r->y+offset;
        if (y+r->h<=clip.top || y>=clip.bottom) continue;
        const Node *n=doc_node(d,r->node);
        int x=area.left+(int)r->x;
        RECT box={x,y,x+r->w,y+r->h};
        BOOL hot=n->link && n->link==hover;
        if (n->kind==ANCHOR) {
            WCHAR label[16];
            int count=wsprintfW(label,L"%d",(int)n->value);
            selected=face(t,MONO|SMALL,0);
            SelectObject(dc,selected);
            color=t->dark?RGB(157,174,185):RGB(91,105,119);
            SetTextColor(dc,color);
            box.right-=px(t,12);
            DrawTextW(dc,label,count,&box,DT_RIGHT|DT_VCENTER|DT_SINGLELINE|DT_NOPREFIX);
        } else if (n->kind==PICTURE) {
            Picture *q=&d->pics[n->value];
            draw_image(dc,t,q,box);
            if (!q->image.pixels && r->w>px(t,50)) {
                selected=NULL; color=CLR_INVALID;
                SelectObject(dc,face(t,SMALL,0));
                SetTextColor(dc,t->dark?RGB(185,201,211):RGB(84,102,110));
                last=-1;
                DrawTextW(dc,q->alt?doc_string(d,q->alt,scratch):q->failed?L"Image unavailable":L"Loading image...",
                    -1,&box,DT_CENTER|DT_SINGLELINE|DT_VCENTER|DT_NOPREFIX|DT_END_ELLIPSIS);
            }
            if (hot) {
                SetDCBrushColor(dc,t->dark?RGB(136,209,255):RGB(1,97,160));
                FrameRect(dc,&box,GetStockObject(DC_BRUSH));
            }
        } else if (n->kind==COLOR_BOX) {
            COLORREF bg=d->paints[n->value].background;
            fill(dc,box,t->dark?dark_color(bg,FALSE):bg);
        } else if (n->kind==CHECK_BOX) {
            Control *c=d->controls+n->value;
            COLORREF ink=c->disabled?RGB(135,144,148):t->dark?RGB(136,209,255):RGB(1,87,174);
            if (c->kind==CONTROL_RADIO) {
                HGDIOBJ oldpen=SelectObject(dc,GetStockObject(DC_PEN));
                HGDIOBJ oldbrush=SelectObject(dc,GetStockObject(DC_BRUSH));
                SetDCPenColor(dc,ink); SetDCBrushColor(dc,t->dark?RGB(37,55,67):RGB(245,250,253));
                Ellipse(dc,box.left,box.top,box.right,box.bottom);
                if (c->checked) {
                    int inset=px(t,5); SetDCBrushColor(dc,ink);
                    Ellipse(dc,box.left+inset,box.top+inset,box.right-inset,box.bottom-inset);
                }
                SelectObject(dc,oldpen); SelectObject(dc,oldbrush);
                continue;
            }
            fill(dc,box,t->dark?RGB(37,55,67):RGB(245,250,253));
            SetDCBrushColor(dc,ink);
            FrameRect(dc,&box,GetStockObject(DC_BRUSH));
            if (hot) { InflateRect(&box,-1,-1); FrameRect(dc,&box,GetStockObject(DC_BRUSH)); }
            if (c->checked) {
                int unit=max(1,px(t,2));
                POINT tick[]={{x+2*unit,y+5*unit},{x+4*unit,y+7*unit},{x+8*unit,y+3*unit}};
                HPEN pen=CreatePen(PS_SOLID,unit,ink);
                if (pen) {
                    HGDIOBJ prev=SelectObject(dc,pen); Polyline(dc,tick,3);
                    SelectObject(dc,prev); DeleteObject(pen);
                }
            }
        } else if (n->kind==FIELD) {
            selected=NULL; color=CLR_INVALID;
            if (t->dark) fill(dc,box,hot?RGB(34,74,94):RGB(37,55,67));
            else fill(dc,box,hot?RGB(201,237,242):RGB(229,239,244));
            SelectObject(dc,face(t,0,0)); SetTextColor(dc,t->dark?RGB(174,222,255):RGB(10,80,130));
            box.left+=px(t,9);
            if (n->count) { box.top+=px(t,5); box.right-=px(t,9); }
            last=-1;
            DrawTextW(dc,n->text?doc_string(d,n->text,scratch):n->value>0?L"Search this site...":L"Enter text...",-1,&box,
                      (n->count?DT_WORDBREAK|DT_EDITCONTROL:DT_SINGLELINE|DT_VCENTER)|DT_END_ELLIPSIS|DT_NOPREFIX);
        } else if (n->kind==TEXT_RUN) {
            BOOL found=match>=0 && (int)r->node>=match && (int)r->node<=max(match,d->match_end);
            Paint paint=d->paints[n->value];
            COLORREF bg=paint.background,fg=paint.color;
            if (t->dark) {
                if (found) { bg=RGB(100,73,16); fg=RGB(255,239,173); }
                else if (hot) { bg=RGB(34,74,94); fg=RGB(190,231,255); }
                else {
                    if (bg==CLR_INVALID || bg==d->background) bg=(n->format&MONO)?RGB(38,49,57):page;
                    else bg=dark_color(bg,FALSE);
                    if (n->link) fg=RGB(136,209,255);
                    else if (fg!=CLR_INVALID) fg=dark_color(fg,TRUE);
                    else fg=(n->format&SMALL)?RGB(185,201,211):RGB(232,237,242);
                }
            } else {
                if (found) bg=RGB(255,227,124);
                else if (hot) bg=RGB(218,239,253);
                else if (bg==CLR_INVALID && (n->format&MONO)) bg=RGB(243,246,249);
                if (bg==CLR_INVALID) bg=page;
                /* Page text may depend on a missing image or panel surface. */
                if (fg==CLR_INVALID || hot || found || (bg==page && abs(brightness(fg)-brightness(bg))<780)) {
                    BOOL dark=brightness(bg)<1200;
                    if (dark) fg=n->link?RGB(136,209,255):RGB(243,246,249);
                    else fg=n->link?RGB(1,87,174):(n->format&SMALL)?RGB(60,72,80):RGB(25,32,38);
                }
            }
            if (bg!=page) fill(dc,box,bg);
            HFONT font=face(t,n->format,paint.size);
            if (font!=selected) { SelectObject(dc,font); selected=font; }
            if (fg!=color) { SetTextColor(dc,fg); color=fg; }
            if (last!=(int)n->text) { last=n->text; text=doc_string(d,last,scratch); }
            TextOutW(dc,x,y,text+r->off,r->count);
        } else fill(dc,box,t->dark?RGB(75,94,106):RGB(207,218,224));
    }
    if (!d->nr || d->limited || d->layout_limit) {
        SelectObject(dc,face(t,0,0)); SetTextColor(dc,t->dark?RGB(255,189,133):RGB(136,68,26));
        const WCHAR *msg=d->nr?L"Document truncated due to the memory limit.":L"No visible HTML content. This site may require JavaScript.";
        TextOutW(dc,area.left+px(t,20),offset+(d->nr?d->height-px(t,36):px(t,18)),msg,lstrlenW(msg));
    }
    RestoreDC(dc,saved);
}
int hit_test(Doc *d,int x,int y) {
    if (y<0 || y>=d->height) return -1;
    for (int i=0;i<d->nr;i++) {
        if (!(i%GROUP)) {
            i=visible_group(d,i,y,y+1);
            if (i>=d->nr) break;
        }
        const Run *r=doc_run(d,i);
        if (x>=r->x && x<r->x+r->w && y>=r->y && y<r->y+r->h && doc_node(d,r->node)->link) return r->node;
    }
    return -1;
}
