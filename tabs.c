#include "tabs.h"
#include <stdlib.h>
#include <wchar.h>
#include <stdio.h>

static void discard(Tab *t) {
    if (!t) return;
    for (int i=0;i<t->count;i++) free(t->items[i].url);
    free(t->draft); free(t->form); free(t);
}

BOOL tab_visit(Tab *t,const WCHAR *url,int index) {
    if (index>=t->count) return FALSE;
    if (index>=0 && !wcscmp(url,t->items[index].url)) { t->at=index; return TRUE; }
    WCHAR *copy=_wcsdup(url);
    if (!copy) return FALSE;
    if (index<0) {
        while (t->count>t->at+1) free(t->items[--t->count].url);
        if (t->count==HISTORY) {
            free(t->items[0].url);
            memmove(t->items,t->items+1,sizeof(Entry)*(HISTORY-1));
            t->count--;
        }
        index=t->count++;
        t->items[index]=(Entry){.url=copy,.scroll=-1,.position=-1};
    } else {
        free(t->items[index].url);
        t->items[index].url=copy;
    }
    t->at=index;
    return TRUE;
}

Tab *tab_append(Tabs *s,const WCHAR *url) {
    if (s->count>=TAB_LIMIT) return NULL;
    Tab *t=calloc(1,sizeof *t);
    if (!t) return NULL;
    t->zoom=100; t->at=-1;
    if (!tab_visit(t,url,-1)) { discard(t); return NULL; }
    s->open[s->count++]=t;
    return t;
}

void tab_remove(Tabs *s,int i) {
    if (i<0 || i>=s->count) return;
    if (s->undo==UNDO_LIMIT) {
        discard(s->closed[0]);
        memmove(s->closed,s->closed+1,sizeof(Tab *)*(--s->undo));
    }
    s->closed[s->undo++]=s->open[i];
    --s->count;
    memmove(s->open+i,s->open+i+1,sizeof(Tab *)*(s->count-i));
    if (s->selected>i || s->selected>=s->count) s->selected=max(0,s->selected-1);
}

BOOL tab_reopen(Tabs *s) {
    if (!s->undo || s->count==TAB_LIMIT) return FALSE;
    s->open[s->count++]=s->closed[--s->undo];
    return TRUE;
}

void tabs_free(Tabs *s) {
    while (s->count) discard(s->open[--s->count]);
    while (s->undo) discard(s->closed[--s->undo]);
    if (s->lock) CloseHandle(s->lock);
    *s=(Tabs){0};
}

/* Local, versioned format. No pointers or raw structures; validate even a
   partial last record before ever loading a URL. Only one window writes. */
enum { MAGIC=0x31545242, DARK=1, HIDDEN=2, RESTORE=4 };
static BOOL read_tabs(Tabs *s,FILE *f) {
    DWORD head[4];
    if (fread(head,sizeof head,1,f)!=1 || head[0]!=MAGIC || (head[1]&~7u) || head[2]>TAB_LIMIT ||
        head[3]>=max(1u,head[2]) || (!(head[1]&RESTORE) && head[2])) return FALSE;
    for (DWORD i=0;i<head[2];i++) {
        DWORD fields[4];
        if (fread(fields,sizeof fields,1,f)!=1 || !fields[0] || fields[0]>HISTORY || fields[1]>=fields[0] ||
            fields[2]<60 || fields[2]>200 || fields[3]>=ARRAYSIZE(s->open[0]->label)) return FALSE;
        Tab *t=tab_append(s,L"");
        if (!t || fread(t->label,sizeof(WCHAR),fields[3],f)!=fields[3] || wcslen(t->label)!=fields[3]) return FALSE;
        t->zoom=(int)fields[2];
        for (DWORD j=0;j<fields[0];j++) {
            WCHAR url[URL_CAP]; DWORD n; int scroll; LONGLONG position;
            if (fread(&n,sizeof n,1,f)!=1 || n>=URL_CAP || fread(url,sizeof(WCHAR),n,f)!=n ||
                fread(&scroll,sizeof scroll,1,f)!=1 || scroll< -1 || scroll>100000000 ||
                fread(&position,sizeof position,1,f)!=1 || position< -1 || position>31536000000LL) return FALSE;
            url[n]=0;
            if (wcslen(url)!=n || (n && !url_valid(url)) || !tab_visit(t,url,j?-1:0)) return FALSE;
            t->items[j].scroll=scroll; t->items[j].position=position;
            t->items[j].paused=TRUE; /* Restarting Brisa must not start audio. */
        }
        t->at=(int)fields[1];
    }
    if (fgetc(f)!=EOF || ferror(f)) return FALSE;
    s->selected=(int)head[3]; s->dark=!!(head[1]&DARK);
    s->hide_meter=!!(head[1]&HIDDEN); s->restore=!!(head[1]&RESTORE);
    return TRUE;
}

BOOL tabs_load(Tabs *s,const WCHAR *folder) {
    WCHAR path[MAX_PATH];
    if (!folder) {
        DWORD n=GetEnvironmentVariableW(L"LOCALAPPDATA",path,MAX_PATH);
        if (!n || n>MAX_PATH-40) return FALSE;
        wcscat(path,L"\\Brisa");
    } else {
        if (!*folder || wcslen(folder)>MAX_PATH-32) return FALSE;
        wcscpy(path,folder);
    }
    if (!CreateDirectoryW(path,NULL) && GetLastError()!=ERROR_ALREADY_EXISTS) return FALSE;
    wcscpy(s->path,path); wcscat(s->path,L"\\tabs.bin"); wcscat(path,L"\\tabs.lock");
    HANDLE h=CreateFileW(path,GENERIC_WRITE,0,NULL,OPEN_ALWAYS,FILE_FLAG_DELETE_ON_CLOSE,NULL);
    if (h==INVALID_HANDLE_VALUE) return FALSE;
    s->lock=h; s->restore=TRUE;
    FILE *f=_wfopen(s->path,L"rb");
    if (!f) {
        if (GetFileAttributesW(s->path)==INVALID_FILE_ATTRIBUTES && GetLastError()==ERROR_FILE_NOT_FOUND) return TRUE;
        tabs_free(s); return FALSE;
    }
    BOOL ok=read_tabs(s,f);
    fclose(f);
    if (!ok) tabs_free(s); /* Do not overwrite unreadable sessions. */
    return ok;
}

static BOOL write_tabs(const Tabs *s,FILE *f) {
    DWORD flags=(s->dark?DARK:0)|(s->hide_meter?HIDDEN:0)|(s->restore?RESTORE:0);
    DWORD head[]={MAGIC,flags,s->restore?s->count:0,s->restore?s->selected:0};
    if (fwrite(head,sizeof head,1,f)!=1) return FALSE;
    for (DWORD i=0;i<head[2];i++) {
        Tab *t=s->open[i];
        DWORD fields[]={t->count,t->at,t->zoom,(DWORD)wcslen(t->label)};
        if (fwrite(fields,sizeof fields,1,f)!=1 || fwrite(t->label,sizeof(WCHAR),fields[3],f)!=fields[3]) return FALSE;
        for (int j=0;j<t->count;j++) {
            Entry *e=t->items+j; DWORD n=(DWORD)wcslen(e->url);
            if (fwrite(&n,sizeof n,1,f)!=1 || fwrite(e->url,sizeof(WCHAR),n,f)!=n ||
                fwrite(&e->scroll,sizeof e->scroll,1,f)!=1 || fwrite(&e->position,sizeof e->position,1,f)!=1) return FALSE;
        }
    }
    return TRUE;
}

BOOL tabs_store(const Tabs *s) {
    if (!s->lock) return FALSE;
    WCHAR temp[MAX_PATH]; wcscpy(temp,s->path); wcscat(temp,L".tmp");
    FILE *f=_wfopen(temp,L"wb");
    if (!f) return FALSE;
    BOOL ok=write_tabs(s,f);
    if (fclose(f) || !ok || !MoveFileExW(temp,s->path,MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(temp); return FALSE;
    }
    return TRUE;
}
