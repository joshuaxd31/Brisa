#include "chrome.h"
#include "meter.h"
#include <windowsx.h>
#include <wchar.h>

static int dip(Chrome *c,int n) { return MulDiv(n,c->dpi,96); }
static COLORREF face(Chrome *c) { return c->tabs->dark?RGB(41,43,46):GetSysColor(COLOR_BTNFACE); }
static COLORREF paper(Chrome *c) { return c->tabs->dark?RGB(27,29,31):RGB(255,255,255); }
static COLORREF edge(Chrome *c) { return c->tabs->dark?RGB(85,88,92):RGB(168,168,168); }
static COLORREF ink(Chrome *c) { return c->tabs->dark?RGB(227,229,231):RGB(26,26,26); }
static COLORREF dim(Chrome *c) { return c->tabs->dark?RGB(156,160,164):RGB(100,100,100); }
static COLORREF accent(Chrome *c) { return c->tabs->dark?RGB(126,184,234):RGB(16,87,158); }
static void fill(HDC dc,RECT r,COLORREF color) {
    SetDCBrushColor(dc,color); FillRect(dc,&r,GetStockObject(DC_BRUSH));
}
static void text(HDC dc,RECT r,const WCHAR *label,COLORREF color,UINT align) {
    SetTextColor(dc,color); SetBkMode(dc,TRANSPARENT);
    DrawTextW(dc,label,-1,&r,align|DT_SINGLELINE|DT_VCENTER|DT_NOPREFIX|DT_END_ELLIPSIS);
}
void chrome_button(Chrome *c,DRAWITEMSTRUCT *item) {
    WCHAR label[64]; GetWindowTextW(item->hwndItem,label,ARRAYSIZE(label));
    HDC dc=item->hDC; RECT r=item->rcItem;
    BOOL down=(item->itemState&ODS_SELECTED) || (item->CtlID==MENU_BUTTON && IsWindowVisible(c->popup));
    SelectObject(dc,c->font);
    fill(dc,r,edge(c)); InflateRect(&r,-1,-1);
    fill(dc,r,down?paper(c):face(c));
    if (down) OffsetRect(&r,1,1);
    text(dc,r,label,item->itemState&ODS_DISABLED?dim(c):ink(c),DT_CENTER);
}

/* One retained strip, no HWND per tab. Keep the selected tab in view even
   after a DPI change. Overflow arrows step through the entire tab list. */
typedef struct { int left,count,width; } Strip;
static Strip strip(Chrome *c) {
    int n=c->tabs->count,at=c->tabs->selected;
    int arrows=n*dip(c,108)>c->width?dip(c,29):0;
    int width=max(1,c->width-2*arrows);
    int count=arrows?max(1,width/dip(c,108)):n;
    c->first=max(0,min(n-count,min(at,max(c->first,at-count+1))));
    return (Strip){arrows,count,min(dip(c,204),width/max(count,1))};
}
int chrome_tab(Chrome *c,int x,int y,BOOL middle) {
    if (c->tabs->count<2 || y<dip(c,40) || y>=dip(c,70) || x<0 || x>=c->width) return 0;
    Strip s=strip(c);
    if (x<s.left) return middle?0:PREV_TAB;
    if (x>=c->width-s.left) return middle?0:NEXT_TAB;
    int i=(x-s.left)/s.width;
    if (i>=s.count) return 0;
    BOOL close=middle || (x-s.left)%s.width>=s.width-dip(c,23);
    return (close?TAB_CLOSE:TAB_SELECT)+c->first+i;
}
void chrome_bar(Chrome *c,HDC dc,RECT bar) {
    fill(dc,bar,face(c));
    fill(dc,(RECT){0,bar.bottom-1,bar.right,bar.bottom},edge(c));
    if (c->tabs->count<2) return;
    Strip s=strip(c);
    SelectObject(dc,c->font);
    RECT r={0,dip(c,40),s.left,bar.bottom-1};
    if (s.left) {
        text(dc,r,L"<",ink(c),DT_CENTER);
        OffsetRect(&r,c->width-s.left,0);
        text(dc,r,L">",ink(c),DT_CENTER);
    }
    for (int i=0;i<s.count;i++) {
        int idx=c->first+i;
        Tab *t=c->tabs->open[idx];
        BOOL on=idx==c->tabs->selected;
        r.left=s.left+s.width*i; r.right=r.left+s.width;
        if (on) {
            fill(dc,r,paper(c));
            fill(dc,(RECT){r.left,r.top,r.right,r.top+dip(c,2)},accent(c));
        }
        fill(dc,(RECT){r.right-1,r.top,r.right,r.bottom},edge(c));
        RECT close=r; close.left=r.right-dip(c,23);
        text(dc,close,L"×",dim(c),DT_CENTER);
        r.left+=dip(c,8); r.right=close.left;
        const WCHAR *name=t->label[0]?t->label:t->items[t->at].url;
        if (!_wcsnicmp(name,L"https://",8)) name+=8;
        else if (!_wcsnicmp(name,L"http://",7)) name+=7;
        SelectObject(dc,c->small);
        text(dc,r,*name?name:L"Home",ink(c),DT_LEFT);
        SelectObject(dc,c->font);
    }
}

typedef struct { int id; const WCHAR *label,*key; } Item;
static const Item menu[]={
    {NEW_TAB,L"New tab",L"Ctrl+T"}, {CLOSE_TAB,L"Close tab",L"Ctrl+W"},
    {UNDO_TAB,L"Reopen closed tab",L"Ctrl+Shift+T"},
    {NEXT_TAB,L"Next tab",L"Ctrl+Tab"}, {PREV_TAB,L"Previous tab",L"Ctrl+Shift+Tab"},
    {SEARCH_PAGE,L"Find on page",L"Ctrl+F"}, {ZOOM_IN,L"Zoom in",L"Ctrl++"},
    {ZOOM_OUT,L"Zoom out",L"Ctrl+-"}, {ZOOM_RESET,L"Reset zoom",L"Ctrl+0"},
    {THEME,L"Dark mode",L""}, {RAM,L"Show RAM meter",L""},
    {RECORD,L"Record RAM to CSV",L"F9"}, {RESTORE_TABS,L"Restore tabs on startup",L""}
};
enum { ROWS=ARRAYSIZE(menu) };
static BOOL enabled(Chrome *c,int id) {
    Tabs *s=c->tabs;
    switch (id) {
    case NEW_TAB: return s->count<TAB_LIMIT;
    case UNDO_TAB: return s->undo && s->count<TAB_LIMIT;
    case PREV_TAB: case NEXT_TAB: return s->count>1;
    case SEARCH_PAGE: return c->can_find;
    case RESTORE_TABS: return s->lock!=NULL;
    default: return TRUE;
    }
}
static void paint_menu(Chrome *c,HDC dc) {
    RECT r; GetClientRect(c->popup,&r);
    fill(dc,r,edge(c)); InflateRect(&r,-1,-1); fill(dc,r,face(c));
    SelectObject(dc,c->row<dip(c,21)?c->small:c->font);
    for (int i=0;i<ROWS;i++) {
        int id=menu[i].id;
        BOOL on=i==c->hot,ok=enabled(c,id);
        RECT row={1,1+c->row*i,r.right,1+c->row*(i+1)};
        if (on) fill(dc,row,c->tabs->dark?RGB(59,77,96):RGB(209,228,247));
        if (id==SEARCH_PAGE || id==THEME) fill(dc,(RECT){1,row.top,r.right,row.top+1},edge(c));
        COLORREF col=ok?ink(c):dim(c);
        if ((id==RAM && !c->tabs->hide_meter) || (id==THEME && c->tabs->dark) ||
            (id==RESTORE_TABS && c->tabs->restore) || (id==RECORD && meter_recording())) {
            RECT mark=row; mark.right=dip(c,26);
            text(dc,mark,L"✓",accent(c),DT_CENTER);
        }
        row.left+=dip(c,27); row.right-=dip(c,11);
        const WCHAR *label=menu[i].label;
        WCHAR buf[48];
        if (id==ZOOM_RESET) {
            swprintf(buf,48,L"Reset zoom (%d%%)",c->tabs->open[c->tabs->selected]->zoom);
            label=buf;
        } else if (id==RECORD && meter_recording()) label=L"Stop recording";
        text(dc,row,label,col,DT_LEFT); text(dc,row,menu[i].key,dim(c),DT_RIGHT);
    }
}
void chrome_menu(Chrome *c,BOOL open,BOOL can_find) {
    if (!c->popup || open==IsWindowVisible(c->popup)) return;
    c->can_find=can_find; c->hot=c->pressed=-1;
    if (!open) ShowWindow(c->popup,SW_HIDE);
    else {
        c->row=max(1,min(dip(c,26),(c->height-dip(c,42)-2)/ROWS));
        int width=min(c->width,dip(c,318));
        SetWindowPos(c->popup,HWND_TOP,max(0,c->width-width-dip(c,5)),dip(c,39),width,
                     c->row*ROWS+2,SWP_SHOWWINDOW|SWP_NOACTIVATE);
        InvalidateRect(c->popup,NULL,FALSE);
    }
    InvalidateRect(GetDlgItem(c->owner,MENU_BUTTON),NULL,FALSE);
}
static void invoke(Chrome *c,int row) {
    if (row>=0 && row<ROWS && enabled(c,menu[row].id))
        SendMessageW(c->owner,WM_COMMAND,menu[row].id,0);
}
BOOL chrome_key(Chrome *c,UINT key) {
    if (!IsWindowVisible(c->popup)) return FALSE;
    if (key==VK_ESCAPE) chrome_menu(c,FALSE,FALSE);
    else if (key==VK_RETURN || key==VK_SPACE) invoke(c,c->hot);
    else if (key==VK_UP || key==VK_DOWN || key==VK_HOME || key==VK_END || key==VK_TAB) {
        int dir=key==VK_UP || key==VK_END || (key==VK_TAB && GetKeyState(VK_SHIFT)<0)?-1:1;
        if (key==VK_HOME || key==VK_END || c->hot<0) c->hot=dir<0?0:-1;
        do c->hot=(c->hot+dir+ROWS)%ROWS; while (!enabled(c,menu[c->hot].id));
        InvalidateRect(c->popup,NULL,FALSE);
    } else return FALSE;
    return TRUE;
}
static LRESULT CALLBACK popup(HWND win,UINT msg,WPARAM w,LPARAM l) {
    Chrome *c=(Chrome *)GetWindowLongPtrW(win,GWLP_USERDATA);
    if (msg==WM_CREATE) {
        SetWindowLongPtrW(win,GWLP_USERDATA,(LONG_PTR)((CREATESTRUCTW *)l)->lpCreateParams); return 0;
    }
    if (c) switch (msg) {
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: { PAINTSTRUCT ps; HDC dc=BeginPaint(win,&ps); paint_menu(c,dc); EndPaint(win,&ps); return 0; }
    case WM_PRINTCLIENT: paint_menu(c,(HDC)w); return 0;
    case WM_MOUSEMOVE: case WM_LBUTTONDOWN: case WM_LBUTTONUP: {
        int i=(GET_Y_LPARAM(l)-1)/max(1,c->row);
        if (i<0 || i>=ROWS || !enabled(c,menu[i].id)) i=-1;
        if (c->hot!=i) { c->hot=i; InvalidateRect(win,NULL,FALSE); }
        if (msg==WM_LBUTTONDOWN) c->pressed=i;
        if (msg==WM_LBUTTONUP && c->pressed==i) invoke(c,i);
        return 0;
    }
    }
    return DefWindowProcW(win,msg,w,l);
}
BOOL chrome_init(Chrome *c,HWND win,Tabs *tabs) {
    c->owner=win; c->tabs=tabs;
    WNDCLASSW cls={.lpfnWndProc=popup,.hInstance=GetModuleHandleW(NULL),.hCursor=LoadCursorW(NULL,IDC_ARROW),
                   .lpszClassName=L"BrisaMenu"};
    if (!RegisterClassW(&cls)) return FALSE;
    c->popup=CreateWindowW(cls.lpszClassName,L"Menu",WS_CHILD|WS_CLIPSIBLINGS,0,0,0,0,win,NULL,cls.hInstance,c);
    return c->popup!=NULL;
}
void chrome_size(Chrome *c,int dpi,HFONT font,HFONT small,int width,int height) {
    chrome_menu(c,FALSE,FALSE);
    c->dpi=dpi; c->font=font; c->small=small; c->width=width; c->height=height;
}
