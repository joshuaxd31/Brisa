#pragma once
#include "net.h"

enum { TAB_LIMIT=128, HISTORY=64, UNDO_LIMIT=12 };
typedef struct {
    WCHAR *url;
    int scroll;
    BOOL paused;
    LONGLONG position;
    unsigned batch; /* In-process result list ID. Never persisted. */
} Entry;
typedef struct {
    Entry items[HISTORY];
    int at,count,zoom;
    WCHAR label[96],find[160];
    /* Only kept during this process. Never persist unsubmitted input. */
    WCHAR *draft,*form;
    int mode;
} Tab;
typedef struct {
    Tab *open[TAB_LIMIT],*closed[UNDO_LIMIT];
    int count,selected,undo;
    BOOL dark,hide_meter,restore;
    HANDLE lock;
    WCHAR path[MAX_PATH];
} Tabs;

BOOL tab_visit(Tab *tab,const WCHAR *url,int index);
Tab *tab_append(Tabs *tabs,const WCHAR *url);
void tab_remove(Tabs *tabs,int index);
BOOL tab_reopen(Tabs *tabs);
BOOL tabs_load(Tabs *tabs,const WCHAR *folder);
BOOL tabs_store(const Tabs *tabs);
void tabs_free(Tabs *tabs);
