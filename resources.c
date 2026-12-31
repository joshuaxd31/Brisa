#include "resources.h"
#include "css.h"
#include "text.h"
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

/* The source table grows by actual bytes, never by the ceiling. */
enum { CSS_MAX=192*1024, JS_MAX=SCRIPT_BYTES };
typedef struct { const char *p; size_t n; } Part;
static BOOL blank(char c) { return c==' ' || (c>='\t' && c<='\r'); }
static BOOL eq(Part part,const char *value) {
    return part.n==strlen(value) && !_strnicmp(part.p,value,part.n);
}
static Part stripped(Part s) {
    while (s.n && blank(*s.p)) { ++s.p; --s.n; }
    while (s.n && blank(s.p[s.n-1])) --s.n;
    return s;
}
static BOOL stylesheet(Part rel) {
    BOOL found=FALSE;
    while (rel.n) {
        rel=stripped(rel);
        size_t n=0;
        while (n<rel.n && !blank(rel.p[n])) ++n;
        Part token={rel.p,n};
        if (eq(token,"alternate")) return FALSE;
        if (eq(token,"stylesheet")) found=TRUE;
        rel.p+=n; rel.n-=n;
    }
    return found;
}
static const char *attr(const char *p,const char *end,Part *name,Part *value) {
    while (p<end && (blank(*p)||*p=='/'||*p=='=')) p++;
    const char *start=p;
    while (p<end && !blank(*p) && *p!='=' && *p!='/') p++;
    *name=(Part){start,(size_t)(p-start)};
    *value=(Part){0};
    while (p<end && blank(*p)) p++;
    if (p<end && *p=='=') {
        p++;
        while (p<end && blank(*p)) p++;
        char q=p<end&&(*p=='\''||*p=='"')?*p++:0;
        start=p;
        while (p<end && (q?*p!=q:!blank(*p))) p++;
        *value=(Part){start,(size_t)(p-start)};
        if (p<end) p++;
    }
    return p;
}
static BOOL mime(const WCHAR *s,const WCHAR *want) {
    size_t n=wcscspn(s,L"; \t");
    return n==wcslen(want) && !_wcsnicmp(s,want,n);
}
static BOOL stylesheet_host(const WCHAR *base,const WCHAR *url) {
    if (url_same_origin(base,L"https://www.facebook.com") || url_same_origin(base,L"https://facebook.com"))
        return url_same_origin(url,L"https://static.xx.fbcdn.net");
    if (url_same_origin(base,L"https://www.4chan.org") || url_same_origin(base,L"https://4chan.org") ||
        url_same_origin(base,L"https://boards.4chan.org"))
        return url_same_origin(url,L"https://s.4cdn.org");
    return FALSE;
}
/* Only charge the network request budget after validating the reference.
   CSS can come from the site's known static host. Scripts stay same-origin. */
static BOOL resolve(const WCHAR *base,Part src,UINT cp,WCHAR url[URL_CAP]) {
    WCHAR ref[URL_CAP];
    src=stripped(src);
    if (!src.n || src.n>=URL_CAP || *src.p=='#') return FALSE;
    int n=decode_text(cp,src.p,(int)src.n,ref,URL_CAP-1);
    if (n<=0 || n>=URL_CAP-1) return FALSE;
    ref[n]=0;
    return url_join(base,ref,url);
}
static BOOL fetch_file(Response *file,const WCHAR *url,int room,BOOL js,PageRequest *request,
                       const volatile LONG *gen,LONG expected) {
    if (!net_document(url,request,room,gen,expected,file) || !file->size || file->status<200 ||
        file->status>=300 || !url_same_origin(url,file->url)) return FALSE;
    if (!js) return mime(file->mime,L"text/css");
    return (mime(file->mime,L"application/javascript") || mime(file->mime,L"text/javascript") ||
            mime(file->mime,L"application/ecmascript") || mime(file->mime,L"text/ecmascript")) &&
        !memchr(file->data,0,file->size) && stripped((Part){(char *)file->data,file->size}).n;
}

static BOOL module_url(const WCHAR *base,const char *name,WCHAR url[URL_CAP]) {
    WCHAR ref[URL_CAP];
    if (name[0]!='/' && strncmp(name,"./",2) && strncmp(name,"../",3) &&
        _strnicmp(name,"https://",8) && _strnicmp(name,"http://",7)) return FALSE;
    return MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,name,-1,ref,URL_CAP)>0 && url_join(base,ref,url);
}
static const ScriptFile *known(const ScriptModules *m,const WCHAR *url) {
    for (unsigned i=0;i<m->count;i++) {
        const ScriptFile *f=m->file+i;
        if (!wcscmp(url,f->request) || !wcscmp(url,f->base)) return f;
    }
    return NULL;
}
/* Pure in-memory lookup on the UI thread. A redirect changes the directory
   used by nested imports, but the requested URL still identifies the file. */
static const ScriptFile *lookup(const ScriptModules *m,const char *from,const char *name) {
    const WCHAR *base=m->base;
    for (unsigned i=0;i<m->count;i++) if (!strcmp(from,m->file[i].name)) base=m->file[i].base;
    WCHAR url[URL_CAP];
    return base && module_url(base,name,url)?known(m,url):NULL;
}
static ScriptModules *module_map(Resources *res) {
    if (!res->modules) res->modules=calloc(1,sizeof *res->modules);
    return res->modules;
}
static BOOL add_module(ScriptModules *m,const WCHAR *url,const Response *file,unsigned slot,unsigned offset) {
    if (!m || m->count>=SCRIPT_FILES) return FALSE;
    int n=WideCharToMultiByte(CP_UTF8,0,file->url,-1,NULL,0,NULL,NULL);
    ScriptFile f={.request=_wcsdup(url),.base=_wcsdup(file->url),.name=n?malloc(n):NULL,
                  .slot=slot,.offset=offset};
    /* Top-level source already lives in the numbered script table. */
    if (!slot) f.source=malloc(file->size+1);
    if (!f.name || !f.request || !f.base || (!slot && !f.source) ||
        !WideCharToMultiByte(CP_UTF8,0,file->url,-1,f.name,n,NULL,NULL)) {
        free(f.name); free(f.request); free(f.base); free(f.source); return FALSE;
    }
    if (!slot) { memcpy(f.source,file->data,file->size); f.source[file->size]=0; }
    m->file[m->count++]=f;
    return TRUE;
}
/* A failed root is also a failed dependency. Keep attempted URLs local to
   this scan so duplicate references cannot spend another request slot. */
typedef struct { WCHAR *urls[SCRIPT_FILES]; unsigned count; } Attempts;
static BOOL first_attempt(Attempts *a,const WCHAR *url) {
    for (unsigned i=0;i<a->count;i++) if (!wcscmp(a->urls[i],url)) return FALSE;
    if (a->count==SCRIPT_FILES || !(a->urls[a->count]=_wcsdup(url))) return FALSE;
    a->count++;
    return TRUE;
}
static BOOL download(Resources *res,const WCHAR *base,Part src,UINT cp,unsigned slot,Attempts *modules,PageRequest *request,
                     const volatile LONG *gen,LONG expected) {
    BOOL js=slot!=0;
    WCHAR url[URL_CAP];
    /* A base element affects resolution only, never the script origin. */
    if (!resolve(base,src,cp,url) || (!url_same_origin(request->origin,url) &&
        (js || !stylesheet_host(request->origin,url)))) return FALSE;
    /* Duplicate module tags share both evaluation and the request budget. */
    if (modules && ((res->modules && known(res->modules,url)) || !first_attempt(modules,url))) return FALSE;
    int *used=js?&res->js_len:&res->css_len;
    char **bytes=js?&res->js:&res->css;
    int room=(js?JS_MAX:CSS_MAX)-*used-4;
    if (room<64) return FALSE;
    Response file;
    if (fetch_file(&file,url,room,js,request,gen,expected)) {
        /* Each successful script occupies its own slot in source order. The
           leading NUL distinguishes the table from a single classic script.
           No source can supply a delimiter or change another script's slot. */
        char *buf=realloc(*bytes,(size_t)*used+file.size+4);
        if (buf) {
            *bytes=buf;
            if (modules && !add_module(module_map(res),url,&file,slot,*used+2)) {
                net_free(&file);
                return TRUE;
            }
            if (js) { buf[(*used)++]=0; buf[(*used)++]=(char)slot; }
            memcpy(buf+*used,file.data,file.size);
            *used+=(int)file.size;
            if (!js) buf[(*used)++]='\n';
            buf[*used]=0;
        }
    }
    net_free(&file);
    return TRUE;
}

/* Give script tags priority. Then follow static imports breadth first with
   the same request count and byte budgets. No speculative dynamic imports. */
static void imports(Resources *res,const WCHAR *base,Part *inline_code,unsigned count,unsigned scripts,Attempts *attempts,
                    PageRequest *request,const volatile LONG *gen,LONG expected) {
    ScriptModules *m=module_map(res);
    if (!m) return;
    m->lookup=lookup; m->base=_wcsdup(base);
    for (unsigned i=0;i<m->count;i++) m->file[i].source=res->js+m->file[i].offset;
    int room=JS_MAX-res->js_len;
    if (!m->base) return;
    for (unsigned i=0;i<count+m->count && scripts<SCRIPT_FILES && room>=64 && *gen==expected;i++) {
        ScriptFile *f=i<count?NULL:&m->file[i-count];
        Part code=f?(Part){f->source,strlen(f->source)}:inline_code[i];
        char names[IMPORT_BYTES];
        int bytes=script_imports(code.p,(int)code.n,names);
        for (int at=0;at<bytes && scripts<SCRIPT_FILES && room>=64 && *gen==expected;at+=(int)strlen(names+at)+1) {
            WCHAR url[URL_CAP];
            if (!module_url(f?f->base:base,names+at,url) || !url_same_origin(request->origin,url) || known(m,url)) continue;
            if (!first_attempt(attempts,url)) continue;
            Response file;
            scripts++;
            if (fetch_file(&file,url,room,TRUE,request,gen,expected)) {
                if (!add_module(m,url,&file,0,0)) scripts=SCRIPT_FILES;
                room-=(int)file.size;
            }
            net_free(&file);
        }
    }
}

/* Collect same-origin scripts and sheets. Skip raw-text bodies so examples in
   JS strings, comments or textareas cannot create extra HTTP requests. */
void resources_get(Resources *res,Response *page,UINT cp,PageRequest *request,const volatile LONG *gen,LONG expected,int width) {
    const char *p=(char *)page->data,*end=p+page->size;
    WCHAR resolved[URL_CAP];
    const WCHAR *base=page->url;
    BOOL base_seen=FALSE;
    BOOL js=cp==CP_UTF8 && page->size<=SCRIPT_HTML, dynamic=FALSE;
    BOOL large=cp==CP_UTF8 && page->size>SCRIPT_HTML && page->size<=SCRIPT_APP;
    /* Completed React streams require the original comment and template
       markers. Keep head styles, and never start resources from payloads. */
    if (strstr(p,"<!--$?--><template") && strstr(p,"<div hidden id=\"S:") && strstr(p,"$RC(\"B:")) {
        const char *stream=document_stream(p,(int)page->size);
        if (stream) { end=stream; js=large=FALSE; }
    }
    Part bundle={0};
    unsigned scripts=0,sheets=0,script_refs=0,sheet_refs=0,templates=0;
    Part inline_code[SCRIPT_FILES];
    Attempts attempts={0};
    unsigned inline_count=0;
    while (p<end && *gen==expected && (p=memchr(p,'<',end-p))!=NULL) {
        if (end-p>=4 && !memcmp(p,"<!--",4)) {
            const char *close=strstr(p+4,"-->");
            if (!close) break;
            p=close+3; continue;
        }
        ++p;
        BOOL closing=p<end && *p=='/';
        if (closing) ++p;
        const char *start=p;
        while (p<end && !blank(*p) && *p!='>' && *p!='/') p++;
        Part tag={start,(size_t)(p-start)};
        const char *args=p;
        char quote=0;
        while (p<end) {
            if (quote) { if (*p==quote) quote=0; }
            else if (*p=='\'' || *p=='"') quote=*p;
            else if (*p=='>') break;
            p++;
        }
        if (p==end) break;
        if (eq(tag,"template")) {
            if (!closing) ++templates;
            else if (templates) --templates;
        }
        if (closing) { ++p; continue; }
        BOOL script=eq(tag,"script"),link=eq(tag,"link"),base_tag=!base_seen && eq(tag,"base");
        Part src={0},rel={0},type={0},media={0};
        BOOL integrity=FALSE,has_src=FALSE,nomodule=FALSE,disabled=FALSE;
        if (!templates && (link || script || base_tag || (js && !dynamic))) while (args<p) {
            Part name,v;
            args=attr(args,p,&name,&v);
            if (eq(name,script?"src":"href") && !has_src) { src=v; has_src=TRUE; }
            else if (eq(name,"rel")) rel=v;
            else if (eq(name,"type")) type=v;
            else if (eq(name,"media")) media=v;
            else if (eq(name,"integrity") && v.n) integrity=TRUE;
            else if (eq(name,"nomodule")) nomodule=TRUE;
            else if (eq(name,"disabled")) disabled=TRUE;
            else if (js && (eq(name,"onclick") || eq(name,"ondblclick") || eq(name,"oninput") || eq(name,"onchange") ||
                             eq(name,"onkeydown") || eq(name,"onkeyup") || (eq(tag,"form") && eq(name,"onsubmit")) ||
                             (eq(tag,"body") && eq(name,"onload"))) && stripped(v).n) dynamic=TRUE;
        }
        if (base_tag && has_src) {
            base_seen=TRUE;
            if (resolve(page->url,src,cp,resolved)) base=resolved;
        }
        type=stripped(type);
        BOOL module=eq(type,"module");
        if (type.n) {
            const char *semi=memchr(type.p,';',type.n);
            if (semi) type.n=semi-type.p;
            type=stripped(type);
        }
        BOOL classic=!nomodule && (!type.n || eq(type,"application/javascript") ||
                     eq(type,"text/javascript") || eq(type,"text/ecmascript") || eq(type,"application/ecmascript"));
        BOOL runnable=(js || large) && script && !templates && !integrity && (classic || module);
        if (script && !templates && has_src) ++script_refs;
        if (link && sheets<4 && !integrity && !disabled && (!type.n || eq(type,"text/css")) &&
            stylesheet(rel) && sheet_refs++<128 && css_screen(media.p,(int)media.n,width)) {
            sheets+=download(res,base,src,cp,0,NULL,request,gen,expected);
        } else if (js && runnable && src.n && scripts<SCRIPT_FILES && script_refs<=127)
            scripts+=download(res,base,src,cp,script_refs,module?&attempts:NULL,request,gen,expected);
        p++;
        if (script || eq(tag,"style") || eq(tag,"title") || eq(tag,"textarea") ||
            eq(tag,"iframe") || eq(tag,"xmp") || eq(tag,"noscript")) {
            const char *body=p;
            while (p<end && (p=memchr(p,'<',end-p))!=NULL) {
                if ((size_t)(end-p)>tag.n+2 && p[1]=='/' && !_strnicmp(p+2,tag.p,tag.n) &&
                    (p[2+tag.n]=='>' || blank(p[2+tag.n]))) break;
                p++;
            }
            if (!p) break;
            if (runnable && !has_src && p<end && stripped((Part){body,p-body}).n) {
                dynamic=TRUE;
                if (large && p-body>SCRIPT_HTML && page->size-(p-body)<=SCRIPT_HTML)
                    bundle=(Part){body,p-body};
                if (module && inline_count<SCRIPT_FILES) inline_code[inline_count++]=(Part){body,p-body};
            }
        }
    }
    if (bundle.n && !memchr(page->data,0,page->size) && module_map(res)) {
        /* Leave large server-rendered documents on the native path. No extra
           script downloads or import scans for self-contained applications. */
        res->modules->inline_at=(unsigned)(bundle.p-(char *)page->data);
        res->modules->inline_len=(unsigned)bundle.n;
        res->html=(char *)page->data; res->html_len=(int)page->size;
        page->data=NULL;
    } else if (js && (dynamic || res->js_len)) {
        if (res->modules || inline_count)
            imports(res,base,inline_code,inline_count,scripts,&attempts,request,gen,expected);
        /* Include the final terminator so the VM can borrow even the last
           source without allocating a terminated scratch copy. */
        if (res->js_len) res->js_len++;
        res->html=(char *)page->data; res->html_len=(int)page->size;
        page->data=NULL;
    }
    for (unsigned i=0;i<attempts.count;i++) free(attempts.urls[i]);
}
void resources_free(Resources *res) {
    if (res->modules) {
        for (unsigned i=0;i<res->modules->count;i++) {
            ScriptFile *f=res->modules->file+i;
            free(f->request); free(f->base); free(f->name);
            if (!f->slot) free(f->source);
        }
        free(res->modules->base); free(res->modules);
    }
    if (res->html) VirtualFree(res->html,0,MEM_RELEASE);
    free(res->css); free(res->js);
    *res=(Resources){0};
}
