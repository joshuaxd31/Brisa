#pragma once
#include "tabs.h"

enum { BACK=101, NEXT, RELOAD, HOME, GO, ADDRESS, MENU_BUTTON, NEW_TAB, CLOSE_TAB,
       UNDO_TAB, NEXT_TAB, PREV_TAB, THEME, RAM, RESTORE_TABS, SEARCH_PAGE,
       ZOOM_IN, ZOOM_OUT, ZOOM_RESET, RECORD };
enum { TAB_SELECT=1000, TAB_CLOSE=2000 };
typedef struct {
    HWND owner,popup;
    Tabs *tabs;
    HFONT font,small;
    int dpi,width,height,first,row,hot,pressed;
    BOOL can_find;
} Chrome;
BOOL chrome_init(Chrome *c,HWND win,Tabs *tabs);
void chrome_size(Chrome *c,int dpi,HFONT font,HFONT small,int width,int height);
void chrome_bar(Chrome *c,HDC dc,RECT bar);
void chrome_button(Chrome *c,DRAWITEMSTRUCT *item);
int chrome_tab(Chrome *c,int x,int y,BOOL middle);
void chrome_menu(Chrome *c,BOOL open,BOOL can_find);
BOOL chrome_key(Chrome *c,UINT key);
