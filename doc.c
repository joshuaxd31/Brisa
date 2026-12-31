#include "doc.h"
#include "css.h"
#include "text.h"
#include <string.h>
#include <wchar.h>
#include <stdlib.h>

/* Address space is cheap on x64. Reserve a hard limit and commit just the
   occupied prefix, avoiding realloc's double-buffer peak and stale pointers. */
#define NODE_LIMIT (65536 * (int)sizeof(Node))
#define POOL_LIMIT (3 * 1024 * 1024)
#define PIC_LIMIT  (2048 * (int)sizeof(Picture))
#define RUN_LIMIT (98304 * (int)sizeof(Run))
#define RESERVE(n) VirtualAlloc(NULL,(n),MEM_RESERVE,PAGE_READWRITE)
_Static_assert(POOL_LIMIT/sizeof(WCHAR)<=(1u<<21),"Node pool offsets too small");
BOOL doc_grow(void *ptr, int *capacity, int bytes, int limit) {
    if (bytes < 0 || bytes > limit) return FALSE;
    if (bytes <= *capacity) return TRUE;
    int n = min(limit, (bytes + 4095) & ~4095);
    if (!VirtualAlloc((char *)ptr+*capacity, n-*capacity, MEM_COMMIT, PAGE_READWRITE)) return FALSE;
    *capacity = n;
    return TRUE;
}

void doc_free(Doc *d) {
    if (!d) return;
    if (d->cache) VirtualFree(d->cache,0,MEM_RELEASE);
    for (int i=0; i<d->np; i++) photo_free(&d->pics[i].image);
    if (d->nodes) VirtualFree(d->nodes, 0, MEM_RELEASE);
    if (d->pool) VirtualFree(d->pool, 0, MEM_RELEASE);
    if (d->pics) VirtualFree(d->pics, 0, MEM_RELEASE);
    if (d->runs) VirtualFree(d->runs, 0, MEM_RELEASE);
    free(d->controls);
    free(d->boxes);
    free(d);
}

static Doc *new_doc(const WCHAR *base) {
    Doc *d=calloc(1,sizeof *d);
    if (!d) return NULL;
    d->nodes=RESERVE(NODE_LIMIT);
    d->pool=RESERVE(POOL_LIMIT);
    d->pics=RESERVE(PIC_LIMIT);
    d->runs=RESERVE(RUN_LIMIT);
    if (!d->nodes || !d->pool || !d->pics || !d->runs ||
        !doc_grow(d->pool,&d->pool_bytes,sizeof(WCHAR),POOL_LIMIT)) {
        doc_free(d);
        return NULL;
    }
    d->used=1; /* zero offset always refers to the empty string */
    d->paints[0]=(Paint){CLR_INVALID,CLR_INVALID,0};
    d->background=RGB(255,255,255);
    lstrcpynW(d->base,base,URL_CAP);
    return d;
}

/* Keep one decoded page per arena. The XPRESS workspace is temporary and
   each compressed page replaces its input only after a round-trip check. */
enum { PAGE_BYTES=8192, XPRESS_HUFF=4 };
_Static_assert(sizeof(Node)==16 && sizeof(Run)==16,"record size");
typedef struct {
    union { BYTE bytes[PAGE_BYTES]; Node nodes[PAGE_BYTES/16]; Run runs[PAGE_BYTES/16]; WCHAR words[PAGE_BYTES/2]; };
    int *offset, length, last;
} Pages;
typedef struct DocCache {
    LONG (NTAPI *compress)(USHORT,PUCHAR,ULONG,PUCHAR,ULONG,ULONG,PULONG,PVOID);
    LONG (NTAPI *expand)(USHORT,PUCHAR,ULONG,PUCHAR,ULONG,PULONG,PVOID);
    ULONG work_size;
    Pages pool,nodes,runs;
    int offsets[3+(POOL_LIMIT+NODE_LIMIT+RUN_LIMIT)/PAGE_BYTES];
} DocCache;

static DocCache *new_cache(void) {
    HMODULE lib=GetModuleHandleW(L"ntdll.dll");
    if (!lib) return NULL;
    LONG (NTAPI *sizes)(USHORT,PULONG,PULONG)=(void *)GetProcAddress(lib,"RtlGetCompressionWorkSpaceSize");
    ULONG work,read;
    if (!sizes || sizes(XPRESS_HUFF,&work,&read) || !work || work>192*1024 || read>PAGE_BYTES || work<read) return NULL;
    DocCache *c=VirtualAlloc(NULL,sizeof *c,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE);
    if (!c) return NULL;
    c->compress=(void *)GetProcAddress(lib,"RtlCompressBuffer");
    c->expand=(void *)GetProcAddress(lib,"RtlDecompressBufferEx");
    if (!c->compress || !c->expand) { VirtualFree(c,0,MEM_RELEASE); return NULL; }
    c->work_size=work;
    c->pool.offset=c->offsets;
    c->nodes.offset=c->pool.offset+1+POOL_LIMIT/PAGE_BYTES;
    c->runs.offset=c->nodes.offset+1+NODE_LIMIT/PAGE_BYTES;
    return c;
}

/* Group like bytes of consecutive records so XPRESS sees repeated fields.
   Each page can always be stored verbatim, so the write cursor cannot overtake
   the read cursor. The visibility index stays uncompressed at the end. */
static void *pack(DocCache *c,Pages *p,void *arena,int *capacity,int len,int tail,void *work) {
    BYTE encoded[PAGE_BYTES],check[PAGE_BYTES],*base=arena;
    void *index=NULL;
    int used=0;
    p->length=len;
    p->last=-1;
    p->offset[0]=0;
    for (int at=0;at<len;at+=PAGE_BYTES) {
        int n=min(PAGE_BYTES,len-at);
        BYTE *src=base+at;
        if (p!=&c->pool) {
            /* The low bytes of text/node offsets and y coordinates tend
               to advance by similar amounts. Restart deltas on each page. */
            for (int j=0;j<16;j++) {
                BYTE prev=0;
                for (int i=0;i<n/16;i++) {
                    BYTE x=src[i*16+j];
                    p->bytes[j*(n/16)+i]=(BYTE)(x-prev);
                    if ((j&7)<2) prev=x;
                }
            }
            src=p->bytes;
        }
        ULONG z,got;
        if (!c->compress(XPRESS_HUFF,src,n,encoded,n,4096,&z,work) && z<(ULONG)n &&
            !c->expand(XPRESS_HUFF,check,n,encoded,z,&got,work) && got==(ULONG)n && !memcmp(check,src,n)) {
            memcpy(base+used,encoded,z);
            used+=z;
        } else {
            memmove(base+used,base+at,n);
            used+=n;
        }
        p->offset[1+at/PAGE_BYTES]=used;
    }
    if (tail) {
        used=(used+3)&~3;
        index=memmove(base+used,base+len,tail);
        used+=tail;
    }
    used=(used+4095)&~4095;
    if (used<*capacity && VirtualFree(base+used,*capacity-used,MEM_DECOMMIT)) *capacity=used;
    return index;
}

static void load_page(DocCache *c,Pages *p,void *arena,int page) {
    if (p->last==page) return;
    int n=min(PAGE_BYTES,p->length-page*PAGE_BYTES);
    int size=p->offset[page+1]-p->offset[page];
    BYTE *src=(BYTE *)arena+p->offset[page];
    if (size==n) memcpy(p->bytes,src,n);
    else {
        BYTE tmp[PAGE_BYTES],work[PAGE_BYTES];
        ULONG got;
        if (c->expand(XPRESS_HUFF,p==&c->pool?p->bytes:tmp,n,src,size,&got,work) || got!=(ULONG)n) {
            /* A verified block would have to be corrupt. Never use stale offsets. */
            memset(p->bytes,0,n);
            p->last=-1;
            return;
        }
        if (p!=&c->pool) for (int j=0;j<16;j++) {
            BYTE prev=0;
            for (int i=0;i<n/16;i++) {
                BYTE x=(BYTE)(tmp[j*(n/16)+i]+prev);
                p->bytes[i*16+j]=x;
                if ((j&7)<2) prev=x;
            }
        }
    }
    p->last=page;
}

const Node *doc_node(const Doc *d,int i) {
    DocCache *c=d->cache;
    if (!c || !c->nodes.length) return d->nodes+i;
    load_page(c,&c->nodes,d->nodes,i/(PAGE_BYTES/16));
    return c->nodes.nodes+i%(PAGE_BYTES/16);
}
const Run *doc_run(const Doc *d,int i) {
    DocCache *c=d->cache;
    if (!c || !c->runs.length) return d->runs+i;
    load_page(c,&c->runs,d->runs,i/(PAGE_BYTES/16));
    return c->runs.runs+i%(PAGE_BYTES/16);
}

BOOL doc_begin_layout(Doc *d) {
    if (!d->cache && d->pool_bytes>=128*1024 && d->node_bytes>=64*1024) {
        DocCache *c=new_cache();
        if (!c) return TRUE;
        void *work=VirtualAlloc(NULL,c->work_size,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE);
        if (!work) { VirtualFree(c,0,MEM_RELEASE); return TRUE; }
        pack(c,&c->pool,d->pool,&d->pool_bytes,d->used*2,0,work);
        VirtualFree(work,0,MEM_RELEASE);
        d->cache=c;
    }
    DocCache *c=d->cache;
    if (c && c->nodes.length) {
        /* Restore in reverse: expanding a page can only overwrite later pages.
           The immutable pool stays packed; layout overwrites the old runs. */
        int len=c->nodes.length;
        if (!doc_grow(d->nodes,&d->node_bytes,len,NODE_LIMIT)) return FALSE;
        for (int i=(len-1)/PAGE_BYTES;i>=0;i--) {
            load_page(c,&c->nodes,d->nodes,i);
            memcpy((BYTE *)d->nodes+i*PAGE_BYTES,c->nodes.bytes,min(PAGE_BYTES,len-i*PAGE_BYTES));
        }
        c->nodes.length=c->runs.length=0;
    }
    return TRUE;
}

void doc_end_layout(Doc *d,int index_bytes) {
    DocCache *c=d->cache;
    if (!c) return;
    void *work=VirtualAlloc(NULL,c->work_size,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE);
    if (!work) return;
    pack(c,&c->nodes,d->nodes,&d->node_bytes,d->nn*sizeof(Node),0,work);
    d->bounds=pack(c,&c->runs,d->runs,&d->run_bytes,d->nr*sizeof(Run),index_bytes,work);
    VirtualFree(work,0,MEM_RELEASE);
}

/* Length in UTF-16 units. Latin-1 packs two units per word; other strings
   remain native and terminated. Run offsets always count UTF-16 units. */
enum { PACKED=0x8000 };
_Static_assert(URL_CAP<PACKED && URL_CAP>=3072 && (int)SCRIPT_TEXT<(int)PACKED,"string scratch size");
static const WCHAR *pool_text(const Doc *d,int at,WCHAR *scratch,int cap) {
    if (!at) return L"";
    DocCache *c=d->cache;
    if (c) {
        int page=at/(PAGE_BYTES/2),pos=at%(PAGE_BYTES/2);
        load_page(c,&c->pool,d->pool,page);
        int h=c->pool.words[pos++],n=h&~PACKED,done=0;
        if (n>=cap) return L"";
        while (done<n) {
            int take=min(n-done,(PAGE_BYTES/2-pos)*((h&PACKED)?2:1));
            const WCHAR *src=c->pool.words+pos;
            if (h&PACKED) for (int j=0;j<take;j++) scratch[done+j]=((const BYTE *)src)[j];
            else memcpy(scratch+done,src,take*2);
            done+=take;
            if (done<n) { load_page(c,&c->pool,d->pool,++page); pos=0; }
        }
        scratch[n]=0;
        return scratch;
    }
    const WCHAR *p=d->pool+at;
    if ((*p&~PACKED)>=cap) return L"";
    if (!(*p&PACKED)) return p+1;
    int n=*p&~PACKED;
    const BYTE *s=(const BYTE *)(p+1);
    for (int i=0;i<n;i++) scratch[i]=s[i];
    scratch[n]=0;
    return scratch;
}

const WCHAR *doc_string(const Doc *d,int at,WCHAR scratch[URL_CAP]) {
    return pool_text(d,at,scratch,URL_CAP);
}
const WCHAR *doc_textarea(const Doc *d,int at,WCHAR scratch[SCRIPT_TEXT]) {
    return pool_text(d,at,scratch,SCRIPT_TEXT);
}

static int store_text(Doc *d,const WCHAR *s,int n,int cap) {
    if (!n || d->limited) return 0;
    if (n<0 || n>=cap) { d->limited=TRUE; return 0; }
    int i=0;
    while (i<n && s[i]<=255) i++;
    BOOL packed=i==n;
    int at=d->used;
    int words=1+(packed?(n+1)/2:n+1);
    if (!doc_grow(d->pool,&d->pool_bytes,(at+words)*sizeof(WCHAR),POOL_LIMIT)) {
        d->limited=TRUE;
        return 0;
    }
    d->pool[at]=(WCHAR)(n|(packed?PACKED:0));
    WCHAR *dst=d->pool+at+1;
    if (packed) {
        for (int j=0;j<n;j++) ((BYTE *)dst)[j]=(BYTE)s[j];
    } else {
        memcpy(dst,s,n*sizeof(WCHAR));
        dst[n]=0;
    }
    d->used+=words;
    return at;
}
static int store(Doc *d,const WCHAR *s,int n) { return store_text(d,s,n,URL_CAP); }

static int push(Doc *d, Node node) {
    if (d->limited || !doc_grow(d->nodes,&d->node_bytes,(d->nn+1)*sizeof(Node),NODE_LIMIT)) {
        d->limited=TRUE;
        return -1;
    }
    d->nodes[d->nn]=node;
    return d->nn++;
}

BOOL doc_line(Doc *d,const WCHAR *label,int format,const WCHAR *url) {
    if (!d || d->cache || d->nr || !label || !*label || (url && !url_valid(url))) return FALSE;
    int n=(int)wcsnlen(label,3001);
    if (n>3000) return FALSE;
    int at=store(d,label,n),link=url?store(d,url,lstrlenW(url)):0;
    return push(d,(Node){.kind=GAP,.value=10})>=0 &&
           push(d,(Node){.kind=TEXT_RUN,.text=at,.link=link,.count=n,.format=format})>=0;
}

static void add_pic(Doc *d, Picture pic, int link) {
    if (!doc_grow(d->pics,&d->pic_bytes,(d->np+1)*sizeof(Picture),PIC_LIMIT)) {
        d->limited=TRUE;
        return;
    }
    if (push(d,(Node){.kind=PICTURE,.value=d->np,.link=link})>=0) d->pics[d->np++]=pic;
}

Doc *image_document(const WCHAR *base, Photo *img) {
    Doc *d=new_doc(base);
    if (!d) return NULL;
    add_pic(d,(Picture){.width=img->w,.height=img->h,.image=*img},0);
    if (!d->np) { doc_free(d); return NULL; }
    *img=(Photo){0};
    return d;
}

typedef struct {
    Slice id, href, src, alt, width, height, css, cls, type, name, action, method, lazy, role, click, media;
    Slice srcset, lazyset, equiv, content, property;
    Slice value, target, encoding, aria, title, editor, component, line, line_anchor;
    Slice slot, permalink, comments, score, timestamp, test_id;
    int span, tabs, box, code_marker;
    BOOL hidden, clickable, disabled, checked, required, override, has_href, readonly, aria_hidden, live_root;
    BOOL hide_regular, hide_narrow, open, grid_item, link_preview;
    int level;
} Attr;
typedef struct {
    char tag[32];
    CssElement element;
    Slice fallback;
    CssStyle style;
    int link, side, form, list_no, media, left, right, picture_src;
    int action, first, last_item, owner, label_id;
    BOOL annotation, navigation, item, post, blocked, disabled, typed_picture;
    BOOL crumbs, unmarked, marker, filter_box, state_filters;
    int tabs, cell, span, box, grid;
    BYTE list, tile, discussion, comment_tree, compact, link_preview, avatar;
} Frame;
typedef struct { int id,first,end; } Label;
typedef struct {
    const char *placeholder;
    Slice id,body;
    BOOL ready,invalid;
} Replacement;
/* React's streaming HTML has two kinds of outlets: a fallback boundary
   (B:) and an empty insertion point (P:). Only forward references qualify. */
typedef struct {
    const char *outlet,*resume,*wrapper,*after;
    Slice key,body;
    int level;
    BOOL ready,invalid;
} Segment;
typedef struct {
    Segment items[24],*current;
    int count,divs,level;
    const char *marker;
} Stream;
typedef struct {
    Doc *d;
    UINT cp;
    Css *sheet;
    const char *owned;
    unsigned char *pins;
    int page_size,consumed;
    unsigned char occupied[PAINT_LIMIT];
    const WCHAR *origin;
    WCHAR description[512];
    int noscript_link, separator, next_form, width, shadow_budget;
    Label *labels;
    int nlabels, column, gutter;
    Slice source_rows;
    int source_line, source_tabs;
    Replacement chunks[12];
    int nchunks;
    Stream *stream;
    int projection_depth;
    BOOL projecting, pinterest;
    Frame stack[128];
    int depth;
    BOOL space, in_line, plain, duck_results, mediawiki, base_seen, snapshot, github;
} Parser;

/* Only the second HTML pass consumes pages. Selector atoms are pinned once,
   and open elements may still lend their ID/class to descendant matches.
   A pin costs one byte per page and expires with the caller's reservation. */
static void consume(Parser *p,const char *cursor) {
    int size=p->page_size;
    int first=p->consumed/size,last=(int)(cursor-p->owned)/size;
    for (int i=1;i<=p->depth;i++) {
        const CssElement *e=&p->stack[i].element;
        /* Code and diff rows also inspect ancestor classes without a sheet. */
        Slice attrs[]={p->stack[i].fallback,e->classes,e->id};
        for (int j=0;j<(p->sheet?3:2);j++) {
            Slice a=attrs[j];
            if (!a.n) continue;
            int start=(int)(a.s-p->owned)/size;
            int end=(int)(a.s+a.n-1-p->owned)/size;
            for (int k=max(first,start);k<=min(last-1,end);k++) p->pins[k]=1;
        }
    }
    for (int i=first;i<last;) {
        if (p->pins[i]) { i++; continue; }
        int start=i++;
        while (i<last && !p->pins[i]) i++;
        VirtualFree((void *)(p->owned+start*size),(SIZE_T)(i-start)*size,MEM_DECOMMIT);
    }
    p->consumed=last*size;
}
static void advance_input(Parser *p,const char *cursor) {
    if (p->owned && cursor-p->owned-p->consumed>=32768) consume(p,cursor);
}

static BOOL space(char c) { return c==' '||c=='\t'||c=='\n'||c=='\r'||c=='\f'; }
static BOOL alpha(char c) { return (c>='a'&&c<='z') || (c>='A'&&c<='Z'); }
static BOOL eq(Slice a,const char *b) { return a.n==(int)strlen(b) && !_strnicmp(a.s,b,a.n); }
static BOOL has(Slice s,const char *word) {
    int i=0;
    while (i<s.n) {
        while (i<s.n && space(s.s[i])) i++;
        int j=i;
        while (i<s.n && !space(s.s[i])) i++;
        if (eq((Slice){s.s+j,i-j},word)) return TRUE;
    }
    return FALSE;
}
/* CSS modules append a build hash to the component name. Match complete
   parts only, e.g. ui-VisuallyHidden-abc or NarrowOnly__abc. */
static BOOL component(Slice s,const char *name) {
    int len=(int)strlen(name);
    for (int i=0;i+len<=s.n;i++) {
        if (i && s.s[i-1]!='-' && !space(s.s[i-1])) continue;
        if (!_strnicmp(s.s+i,name,len) && (i+len==s.n || space(s.s[i+len]) || s.s[i+len]=='-' ||
            (i+len+1<s.n && s.s[i+len]=='_' && s.s[i+len+1]=='_'))) return TRUE;
    }
    return FALSE;
}
/* Some generated class names use a single underscore before the hash. */
static BOOL class_prefix(Slice classes,const char *prefix) {
    int n=(int)strlen(prefix);
    for (int i=0;i+n<classes.n;i++)
        if ((!i || space(classes.s[i-1])) && !memcmp(classes.s+i,prefix,n)) return TRUE;
    return FALSE;
}
static int line_number(Slice s) {
    if (s.n>6) return 0;
    int line=0;
    for (int i=0;i<s.n;i++) {
        if (s.s[i]<'0' || s.s[i]>'9') return 0;
        line=line*10+s.s[i]-'0';
    }
    return line;
}
static int number(Slice s) {
    int v=0,i=0;
    while (i<s.n && space(s.s[i])) i++;
    for (;i<s.n && s.s[i]>='0' && s.s[i]<='9';i++) {
        v=v*10+s.s[i]-'0';
        if (v>16384) return 0;
    }
    return (i<s.n && s.s[i]=='%')?0:v;
}

/* Projection needs one unambiguous attribute. Keep the usual tolerant
   parsing for ordinary tags, but report malformed syntax to that caller. */
static BOOL read_attrs(const char *s,const char *end,Attr *a,const char *key_name,Slice *value) {
    BOOL found=FALSE;
    while (s<end) {
        if (key_name && !space(*s)) return FALSE;
        while (s<end && (space(*s)||*s=='/'||*s=='=')) {
            if (key_name && !space(*s)) return FALSE;
            s++;
        }
        if (s==end) break;
        const char *start=s;
        while (s<end && !space(*s) && *s!='=' && *s!='/') {
            if (key_name && (*s=='<' || *s=='\'' || *s=='"' || !*s)) return FALSE;
            s++;
        }
        Slice key={start,(int)(s-start)}, val={0};
        const char *after=s;
        while (s<end && space(*s)) s++;
        if (s<end && *s=='=') {
            s++;
            while (s<end && space(*s)) s++;
            if (s==end) return FALSE;
            char q=(*s=='\''||*s=='"')?*s++:0;
            start=s;
            while (s<end && (q?*s!=q:!space(*s))) {
                if (key_name && (!*s || (!q && strchr("<\"'`=",*s)))) return FALSE;
                s++;
            }
            if (key_name && q && s==end) return FALSE;
            val=(Slice){start,(int)(s-start)};
            if (q && s<end) s++;
        } else if (key_name) s=after;
        if (key_name) {
            if (!eq(key,key_name)) continue;
            if (found) return FALSE;
            found=TRUE;
            *value=val;
            continue;
        }
        if (eq(key,"id")) a->id=val;
        else if (eq(key,"href") && !a->has_href) { a->href=val; a->has_href=TRUE; }
        else if (eq(key,"src")) a->src=val;
        else if (eq(key,"data-src") || eq(key,"data-original") || eq(key,"data-lazy-src")) a->lazy=val;
        else if (eq(key,"srcset")) a->srcset=val;
        else if (eq(key,"data-srcset") || eq(key,"data-lazy-srcset")) a->lazyset=val;
        else if (eq(key,"http-equiv")) a->equiv=val;
        else if (eq(key,"content")) a->content=val;
        else if (eq(key,"property")) a->property=val;
        else if (eq(key,"alt") || eq(key,"placeholder")) a->alt=val;
        else if (eq(key,"aria-label")) a->aria=val;
        else if (eq(key,"aria-hidden")) a->aria_hidden=eq(val,"true");
        else if (eq(key,"data-component")) a->component=val;
        else if (eq(key,"data-line-number")) a->line=val;
        else if (eq(key,"data-line-anchor")) a->line_anchor=val;
        else if (eq(key,"data-code-marker") && val.n==1 && strchr("+- ",val.s[0])) a->code_marker=val.s[0];
        else if (eq(key,"data-hidden-regular")) a->hide_regular=eq(val,"true");
        else if (eq(key,"data-hidden-narrow")) a->hide_narrow=eq(val,"true");
        else if (eq(key,"data-tab-size")) a->tabs=number(val);
        else if (eq(key,"colspan")) a->span=number(val);
        else if (eq(key,"title")) a->title=val;
        else if (eq(key,"width")) a->width=val;
        else if (eq(key,"height")) a->height=val;
        else if (eq(key,"type")) a->type=val;
        else if (eq(key,"class")) a->cls=val;
        else if (eq(key,"style")) a->css=val;
        else if (eq(key,"name")) a->name=val;
        else if (eq(key,"action")) a->action=val;
        else if (eq(key,"method")) a->method=val;
        else if (eq(key,"value")) a->value=val;
        else if (eq(key,"for")) a->target=val;
        else if (eq(key,"disabled")) a->disabled=TRUE;
        else if (eq(key,"readonly")) a->readonly=TRUE;
        else if (eq(key,"checked")) a->checked=TRUE;
        else if (eq(key,"required")) a->required=TRUE;
        else if (eq(key,"enctype")) a->encoding=val;
        else if (eq(key,"formaction") || eq(key,"formmethod") || eq(key,"formenctype") || eq(key,"form")) a->override=TRUE;
        else if (eq(key,"role")) a->role=val;
        else if (eq(key,"media")) a->media=val;
        else if (eq(key,"data-brisa-click")) { a->clickable=TRUE; a->click=val; }
        else if (eq(key,"data-brisa-input")) a->editor=val;
        else if (eq(key,"data-brisa-box")) a->box=line_number(val);
        else if (eq(key,"data-brisa-root")) a->live_root=eq(val,"live");
        else if (eq(key,"hidden")) a->hidden=TRUE;
        else if (eq(key,"open")) a->open=TRUE;
        else if (eq(key,"slot")) a->slot=val;
        else if (eq(key,"permalink")) a->permalink=val;
        else if (eq(key,"comment-count")) a->comments=val;
        else if (eq(key,"score")) a->score=val;
        else if (eq(key,"depth")) a->level=line_number(val);
        else if (eq(key,"data-grid-item")) a->grid_item=eq(val,"true");
        else if (eq(key,"data-test-id")) a->test_id=val;
        else if (eq(key,"data-link-preview-media-row")) a->link_preview=TRUE;
        else if (eq(key,"ts")) a->timestamp=val;
    }
    return TRUE;
}
static void attributes(const char *s,const char *end,Attr *a) {
    read_attrs(s,end,a,NULL,NULL);
}

static int attr_text(Parser *p,Slice s) {
    if (!s.n || s.n>=URL_CAP) return 0;
    WCHAR buf[URL_CAP];
    int n=decode_text(p->cp,s.s,s.n,buf,URL_CAP);
    return store(p->d,buf,n);
}

/* Lite wraps destinations in a script-driven redirect. Decode exactly the
   outer query value so the hover hint and click share the same URL. */
static int result_link(Parser *p,Slice s) {
    if (!s.n || s.n>=URL_CAP) return 0;
    WCHAR ref[URL_CAP],url[URL_CAP];
    int n=decode_text(p->cp,s.s,s.n,ref,URL_CAP);
    static const WCHAR redirect[]=L"https://duckduckgo.com/l/?";
    if (!url_join(p->d->base,ref,url) || _wcsnicmp(url,redirect,ARRAYSIZE(redirect)-1))
        return store(p->d,ref,n);
    const WCHAR *q=url+ARRAYSIZE(redirect)-1;
    while (wcsncmp(q,L"uddg=",5)) {
        q+=wcscspn(q,L"&#");
        if (*q!='&') return store(p->d,ref,n);
        q++;
    }
    char bytes[URL_CAP];
    int used=0;
    for (q+=5;*q && *q!='&' && *q!='#';q++) {
        unsigned v=*q;
        if (v=='%') {
            v=0;
            for (int i=0;i<2;i++) {
                WCHAR c=*++q;
                if (c>='0' && c<='9') v=v*16+c-'0';
                else if ((c|32)>='a' && (c|32)<='f') v=v*16+(c|32)-'a'+10;
                else return 0;
            }
        } else if (v>127) return 0;
        else if (v=='+') v=' ';
        if (v<32 || v==127) return 0;
        if (v==' ') {
            if (used>URL_CAP-4) return 0;
            bytes[used++]='%'; bytes[used++]='2'; v='0';
        }
        if (used>=URL_CAP-1) return 0;
        bytes[used++]=(char)v;
    }
    int len=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,bytes,used,url,URL_CAP-1);
    url[len]=0;
    /* Sponsored links can point to a second JavaScript-only redirect. Do
       not present those as working direct links or guess a destination. */
    static const WCHAR ad[]=L"https://duckduckgo.com/y.js?";
    if (!_wcsnicmp(url,ad,ARRAYSIZE(ad)-1)) return 0;
    return len && url_valid(url)?store(p->d,url,len):0;
}

static Slice image_url(Slice s) {
    while (s.n && space(*s.s)) { s.s++; s.n--; }
    while (s.n && space(s.s[s.n-1])) s.n--;
    if (!s.n || s.n>=URL_CAP || *s.s=='#') return (Slice){0};
    /* A blob: or data: placeholder cannot be loaded by the HTTP reader. */
    for (int i=0;i<s.n && s.s[i]!='/' && s.s[i]!='?' && s.s[i]!='#';i++) {
        if (s.s[i]!=':') continue;
        Slice scheme={s.s,i};
        if (!eq(scheme,"https") && !eq(scheme,"http")) return (Slice){0};
        break;
    }
    return s;
}

/* Keep one width candidate and no list. Never target a size above the image
   decoder's display budget. Commas can be part of a URL, including data:. */
static Slice candidate(Slice set,int target,Slice fallback,BOOL density) {
    int i=0,best=0;
    Slice result=fallback;
    while (i<set.n) {
        while (i<set.n && (space(set.s[i]) || set.s[i]==',')) i++;
        int start=i;
        while (i<set.n && !space(set.s[i])) i++;
        int end=i;
        while (end>start && set.s[end-1]==',') end--;
        Slice url=image_url((Slice){set.s+start,end-start});
        int desc=i;
        if (i==end) while (i<set.n && set.s[i]!=',') i++;
        if (!url.n) continue;
        if (!density && !result.n) result=url;
        if (!target) break;
        while (desc<i && space(set.s[desc])) ++desc;
        int last=i;
        while (last>desc && space(set.s[last-1])) --last;
        if (density) {
            /* Explicit image navigation can use a larger, declared density. */
            if (last-desc==2 && set.s[desc+1]=='x' && set.s[desc]>'0'+best && set.s[desc]<='0'+target) {
                best=set.s[desc]-'0'; result=url;
            }
            continue;
        }
        if (last-desc<2 || set.s[last-1]!='w') continue;
        int w=0;
        while (desc<last-1 && set.s[desc]>='0' && set.s[desc]<='9' && w<10000)
            w=10*w+set.s[desc++]-'0';
        if (!w || desc!=last-1) continue;
        if (!best || (best<target?w>best:w>=target && w<best)) {
            best=w; result=url;
            if (w==target) break;
        }
    }
    return result;
}

static Slice image_source(const Attr *a,int width) {
    Slice src=image_url(a->src);
    if (!src.n) src=image_url(a->lazy);
    int target=max(0,min(width,580));
    if (a->srcset.n) src=candidate(a->srcset,target,src,FALSE);
    if (!src.n) src=candidate(a->lazyset,target,src,FALSE);
    return src;
}

/* A public gallery may supply only an image and a density set. Preserve
   actual anchors first. Offer a larger variant only on the image's origin. */
static int tile_link(Parser *p,int src,Slice set) {
    WCHAR buf[URL_CAP],image[URL_CAP],target[URL_CAP];
    if (!url_join(p->d->base,doc_string(p->d,src,buf),image) || !url_valid(image) ||
        _wcsnicmp(image,L"https://",8)) return 0;
    Slice larger=candidate(set,3,(Slice){0},TRUE);
    if (larger.n && larger.n<URL_CAP && decode_text(p->cp,larger.s,larger.n,buf,URL_CAP) &&
        url_join(p->d->base,buf,target) && url_valid(target) && url_same_origin(image,target) && wcscmp(image,target))
        return store(p->d,target,lstrlenW(target));
    return src;
}

/* A noscript refresh is an invitation to a static page. Keep it as an
   explicit same-origin link, never as an automatic navigation. */
static int noscript_url(Parser *p,Slice content) {
    WCHAR buf[URL_CAP],url[URL_CAP];
    if (!content.n || content.n>=URL_CAP) return 0;
    decode_text(p->cp,content.s,content.n,buf,URL_CAP);
    const WCHAR *ws=L" \t\r\n\f";
    WCHAR *q=buf+wcsspn(buf,ws);
    if (*q!='0') return 0;
    q+=1+wcsspn(q+1,ws);
    if (*q!=';') return 0;
    q+=1+wcsspn(q+1,ws);
    if (_wcsnicmp(q,L"url",3)) return 0;
    q+=3+wcsspn(q+3,ws);
    if (*q!='=') return 0;
    q+=1+wcsspn(q+1,ws);
    size_t n=wcslen(q);
    while (n && wcschr(ws,q[n-1])) q[--n]=0;
    if (n>=2 && (*q=='\'' || *q=='"') && q[n-1]==*q) { q[n-1]=0; q++; }
    if (!*q || *q=='#' || !url_join(p->d->base,q,url) || !url_same_origin(p->origin,url)) return 0;
    size_t path=wcscspn(url,L"#");
    if (path==wcscspn(p->origin,L"#") && !wcsncmp(p->origin,url,path)) return 0;
    return store(p->d,url,lstrlenW(url));
}

static int click_link(Parser *p,Slice id) {
    WCHAR buf[URL_CAP]=L"brisa-click:";
    int prefix=lstrlenW(buf);
    if (!id.n || id.n>=URL_CAP-prefix) return 0;
    int n=decode_text(p->cp,id.s,id.n,buf+prefix,URL_CAP-prefix);
    return n?store(p->d,buf,prefix+n):0;
}

static void block_gap(Parser *p,int margin,const Frame *f) {
    Doc *d=p->d;
    int i=d->nn-1;
    if (i<0 || d->nodes[i].kind!=GAP) i=push(d,(Node){.kind=GAP});
    if (i>=0) {
        Node *last=d->nodes+i;
        last->value=max(last->value,margin);
        last->inset.left=(uint8_t)f->left;
        last->inset.right=(uint8_t)f->right;
    }
    p->space=p->in_line=FALSE;
    p->column=0;
}
static void gap(Parser *p, int margin) { block_gap(p,margin,&p->stack[p->depth]); }

/* Intern paint only when text is emitted. No extra bytes per node or run. */
static int paint_index(Parser *p,Paint paint) {
    if (paint.color==CLR_INVALID && paint.background==CLR_INVALID && !paint.size) return 0;
    unsigned h=paint.color*31+paint.background*17+paint.size;
    h^=h>>16;
    for (int j=0;j<32;j++) {
        int i=1+(h+j)%(PAINT_LIMIT-1);
        Paint *old=p->d->paints+i;
        if (!p->occupied[i]) { *old=paint; p->occupied[i]=1; return i; }
        if (old->color==paint.color && old->background==paint.background && old->size==paint.size) return i;
    }
    return 0;
}

static void emit(Parser *p, Frame *f, const WCHAR *buf, int n) {
    if (!n) return;
    Doc *d=p->d;
    int paint=paint_index(p,f->style.paint);
    if (f->style.format&PREFORMAT) {
        p->column+=n;
        /* Syntax highlighting splits one statement into many spans. Append
           like-styled Latin-1 fragments directly to the last packed string
           so Find can match an expression across markup, without a copy. */
        Node *prev=d->nn?d->nodes+d->nn-1:NULL;
        if (prev && prev->kind==TEXT_RUN && !prev->link && !f->link && prev->value==paint &&
            prev->format==f->style.format && prev->count+n<=3000 && (d->pool[prev->text]&PACKED) &&
            (int)prev->text+1+(prev->count+1)/2==d->used) {
            int i=0,total=prev->count+n,used=prev->text+1+(total+1)/2;
            while (i<n && buf[i]<=255) i++;
            if (i==n && doc_grow(d->pool,&d->pool_bytes,used*sizeof(WCHAR),POOL_LIMIT)) {
                BYTE *dst=(BYTE *)(d->pool+prev->text+1)+prev->count;
                for (i=0;i<n;i++) dst[i]=(BYTE)buf[i];
                d->pool[prev->text]=PACKED|total;
                prev->count=(uint16_t)total;
                d->used=used;
                return;
            }
        }
    }
    int at=store(d,buf,n);
    push(d,(Node){.text=at,.link=f->link,.count=(uint16_t)n,.format=(unsigned char)f->style.format,.value=paint});
    p->in_line=TRUE;
}

static void pop(Parser *p);

/* The closing head and opening body tags can both be omitted. A noscript
   child may also contain the first body markup on a script-free page. */
static int in_head(const Parser *p) {
    int i=p->depth;
    if (i && !strcmp(p->stack[i].tag,"noscript")) i--;
    return i && !strcmp(p->stack[i].tag,"head")?i:0;
}

static void text(Parser *p,const char *s,int n,BOOL streaming) {
    int head=streaming?in_head(p):0;
    if (head) {
        int i=0;
        while (i<n && space(s[i])) i++;
        if (i<n) while (p->depth>=head) pop(p);
    }
    Frame *f=&p->stack[p->depth];
    if (f->style.hidden || f->media<0) return;
    while (n>0 && !p->d->limited) {
        int take=min(3000,n);
        if (take<n) {
            if (p->cp==CP_UTF8) while (take>2960 && (s[take]&0xc0)==0x80) take--;
            /* decode_text accepts up to 32 bytes before the semicolon. */
            for (int j=take-1;j>=take-32;j--) {
                if (s[j]=='&') { take=j; break; }
                if (s[j]==';'||space(s[j])) break;
            }
        }
        /* Collapse whitespace in place, leaving room for a pending space. */
        WCHAR buf[3072],*raw=buf+1;
        int m=p->plain?MultiByteToWideChar(p->cp,0,s,take,raw,3071):decode_text(p->cp,s,take,raw,3071);
        int j=0;
        for (int i=0;i<m;i++) {
            WCHAR c=raw[i];
            if (f->style.format&PREFORMAT) {
                if (c=='\r') continue;
                if (c=='\n') {
                    emit(p,f,buf,j);
                    gap(p,p->in_line?0:14);
                    j=0;
                    continue;
                }
                if (c=='\t') {
                    emit(p,f,buf,j);
                    int tabs=f->tabs?f->tabs:8;
                    emit(p,f,L"                ",tabs-p->column%tabs);
                    j=0;
                    continue;
                }
            }
            if (c==0xfeff || c==0x200b || c==0xad) continue;
            if ((c<=32 || c==160) && !(f->style.format&PREFORMAT)) {
                p->space=p->in_line || j>0;
                continue;
            }
            if (p->space) buf[j++]=L' ';
            p->space=FALSE;
            buf[j++]=c?c:L' ';
        }
        emit(p,f,buf,j);
        s+=take; n-=take;
        if (streaming) advance_input(p,s);
    }
}

/* A GitHub blob can include the complete file in the application data while
   stopping the visible code cells early. Keep only a slice of the string array.
   Never send decoded source back through the HTML or script parser. */
static const char *source_string(const char *s,const char *end,WCHAR *out,int *length) {
    int n,used=0;
    const char *next=json_utf16(s,end,out,3000,&n);
    if (!next) return NULL;
    for (int i=0;i<n;i++) {
        if (out[i]=='\r') continue;
        if (out[i]<32 && out[i]!='\t') return NULL;
        out[used++]=out[i];
    }
    *length=used;
    return next;
}

static void source_data(Parser *p,const char *s,const char *end) {
    static const char key[]="\"codeViewBlobLayoutRoute.StyledBlob\":{\"rawLines\":[";
    while (end-s>=(int)sizeof key) {
        s=memchr(s,'"',end-s-(sizeof key-2));
        if (!s) return;
        if (memcmp(s,key,sizeof key-1)) { s++; continue; }
        const char *start=s+=sizeof key-1;
        end=start+min(end-start,512*1024);
        WCHAR row[3000]; int n;
        for (int i=0;i<10000;i++) {
            s=source_string(s,end,row,&n);
            if (!s || s==end) return;
            if (*s==']') { p->source_rows=(Slice){start,(int)(s-start)}; return; }
            if (*s++!=',') return;
        }
        return;
    }
}

static void source_tail(Parser *p) {
    const char *s=p->source_rows.s,*end=s+p->source_rows.n;
    p->source_rows=(Slice){0};
    Frame row=p->stack[p->depth];
    row.style.format=MONO|PREFORMAT;
    row.link=0;
    int tabs=p->source_tabs?p->source_tabs:8;
    for (int line=1;s<end && !p->d->limited;line++) {
        WCHAR buf[3000]; int n;
        s=source_string(s,end,buf,&n);
        if (!s) return;
        if (s<end) s++;
        if (line<=p->source_line) continue;
        gap(p,0);
        push(p->d,(Node){.kind=ANCHOR,.value=line});
        int start=0;
        for (int i=0;i<n;i++) if (buf[i]=='\t') {
            emit(p,&row,buf+start,i-start);
            emit(p,&row,L"                ",tabs-p->column%tabs);
            start=i+1;
        }
        emit(p,&row,buf+start,n-start);
        gap(p,n?0:14);
    }
}

/* Join only adjacent sibling blocks containing one short link each. Reuse
   their shared gap so anchors, float boundaries and link indices stay put. */
static void compact_item(Parser *p,Frame *parent,const Frame *f) {
    Doc *d=p->d;
    BOOL bullet=f->marker;
    int link=0,length=0;
    for (int i=f->first;i<d->nn;i++) {
        const Node *n=d->nodes+i;
        if (n->kind==ANCHOR) continue;
        if (n->kind!=TEXT_RUN || (n->format&(HEAD|TITLE|PREFORMAT))) return;
        if (bullet) { bullet=FALSE; continue; }
        if (!n->link || (link && link!=n->link)) return;
        link=n->link;
        length+=n->count;
        if (length>48) return;
    }
    if (!link) return;
    int between=f->first-1;
    if (between>0 && parent->last_item==between && d->nodes[between].kind==GAP) {
        if (!p->separator) p->separator=store(d,L"   ",3);
        if (p->separator) d->nodes[between]=(Node){.text=p->separator,.count=3};
    }
    parent->last_item=d->nn;
}

/* Responsive tables often send a spanning cell and its single-column
   alternative together. Only fold identical headers or identical links in
   the same row. Keep every node index stable for anchors and labels. */
static void table_cell(Doc *d,Frame *row,const Frame *f) {
    int prev=row->cell-1,span=row->span,at=-1;
    row->cell=0;
    for (int i=f->first;i<d->nn;i++) {
        const Node *n=d->nodes+i;
        if (n->kind==GAP) continue;
        if (n->kind!=TEXT_RUN) return;
        if (at>=0 || (!n->link && strcmp(f->tag,"th"))) return;
        at=i;
    }
    if (at<0) return;
    row->cell=at+1; row->span=f->span;
    if (prev<0 || span==f->span) return;
    const Node *a=d->nodes+prev,*b=d->nodes+at;
    WCHAR x[URL_CAP],y[URL_CAP];
    if (a->count!=b->count || wcscmp(doc_string(d,a->text,x),doc_string(d,b->text,y)) ||
        wcscmp(doc_string(d,a->link,x),doc_string(d,b->link,y))) return;
    for (int i=f->first;i<d->nn;i++) if (d->nodes[i].kind==TEXT_RUN) d->nodes[i]=(Node){.kind=ANCHOR};
    row->cell=0;
}

static void record_box(Doc *d,const Frame *f) {
    if (!f->box || d->nboxes>=SCRIPT_BOXES) return;
    if (!d->boxes) d->boxes=malloc(SCRIPT_BOXES*sizeof *d->boxes);
    if (d->boxes) d->boxes[d->nboxes++]=(ScriptBox){.id=f->box,.first=f->first,.end=d->nn};
}
static void pop(Parser *p) {
    Frame *f=&p->stack[p->depth--];
    if (f->style.hidden) return;
    if (f->first==p->d->nn && f->style.solid && f->style.width>0 && f->style.height>0 &&
        !strcmp(f->tag,"div") && f->style.top>=0) {
        int paint=paint_index(p,f->style.paint);
        if (paint) push(p->d,(Node){.kind=COLOR_BOX,.value=paint,.link=f->link,
            .text=f->style.width,.count=(uint16_t)f->style.height});
    }
    /* An icon-only link often contains only an SVG or a CSS background.
       Its accessible name remains usable without retaining a vector tree. */
    if ((f->fallback.n || f->style.icon) && !p->d->limited) {
        int i=f->first;
        while (i<p->d->nn && (p->d->nodes[i].kind==ANCHOR || p->d->nodes[i].kind==GAP)) ++i;
        if (i==p->d->nn) {
            if (p->in_line) p->space=TRUE;
            ++p->depth;
            if (f->fallback.n) text(p,f->fallback.s,f->fallback.n,FALSE);
            else {
                WCHAR icon[]={L' ',f->style.icon};
                emit(p,f,icon+!p->in_line,1+p->in_line);
            }
            --p->depth;
            p->space=p->in_line;
        }
    }
    if (f->label_id && p->nlabels<128 && f->first<p->d->nn) {
        if (!p->labels) p->labels=malloc(128*sizeof(Label));
        if (p->labels) p->labels[p->nlabels++]=(Label){f->label_id,f->first,p->d->nn};
    }
    if (f->owner && f->blocked) {
        for (int i=p->d->ncontrols-1;i>=0;i--) {
            Control *c=p->d->controls+i;
            if (c->owner==f->owner && c->kind==CONTROL_SUBMIT) c->disabled=TRUE;
        }
    }
    if (f->span && !p->d->limited) table_cell(p->d,&p->stack[p->depth],f);
    if (f->item && !p->d->limited) compact_item(p,&p->stack[p->depth],f);
    if (f->box) record_box(p->d,f);
    if (f->style.bottom>=0) gap(p,f->style.bottom);
    if (f->side>=0) {
        int end=push(p->d,(Node){.kind=FLOAT_END});
        if (end>=0) p->d->nodes[f->side].value=end;
    }
    if (f->grid>0) {
        int end=push(p->d,(Node){.kind=GRID_END});
        if (end>=0) p->d->nodes[f->grid-1].value=end;
    }
}

static void close_tag(Parser *p,const char *tag) {
    for (int i=p->depth;i>0;i--) {
        if (!strcmp(p->stack[i].tag,tag)) {
            while (p->depth>=i) pop(p);
            break;
        }
    }
}

enum { VIDEO_LINK=1, AUDIO_LINK=2 };
static void media_link(Parser *p,Frame *f,Frame *owner,Attr a) {
    if (!a.src.n || owner->media<0 ||
        (a.type.n>=6 && !_strnicmp(a.type.s,"image/",6))) return;
    int link=attr_text(p,a.src);
    if (!link) return;
    BOOL audio=owner->media==AUDIO_LINK || (!owner->media && a.type.n>=6 && !_strnicmp(a.type.s,"audio/",6));
    const WCHAR *label=audio?L"Play audio":L"Play video";
    Frame player=*f;
    player.link=link;
    gap(p,4);
    emit(p,&player,label,lstrlenW(label));
    gap(p,4);
    if (owner->media) owner->media=-1; /* First usable src wins over alternatives and fallback text. */
}

#define IS(t) (strcmp(tag,t)==0)
/* Optional end tags can leave formatting or links open inside an item.
   Never close an item belonging to an outer list or table. */
static void close_item(Parser *p,const char *tag) {
    BOOL cell=IS("td")||IS("th"),row=IS("tr"),item=IS("li"),term=IS("dt")||IS("dd");
    if (!cell && !row && !item && !term && !IS("p") && !IS("a")) return;
    for (int i=p->depth;i>0;i--) {
        const char *open=p->stack[i].tag;
        if (!strcmp(open,tag) || (cell && (!strcmp(open,"td") || !strcmp(open,"th"))) ||
            (term && (!strcmp(open,"dt") || !strcmp(open,"dd")))) {
            while (p->depth>=i) pop(p);
            return;
        }
        if (!strcmp(open,"table") || (cell && !strcmp(open,"tr")) ||
            (item && (!strcmp(open,"ul") || !strcmp(open,"ol") || !strcmp(open,"menu"))) ||
            (term && !strcmp(open,"dl")) || p->stack[i].style.hidden) return;
    }
}

enum { LITE_SEARCH=-1, READ_ONLY_FORM=-2 };

Control *doc_control(Doc *d,int link) {
    if (link) for (int i=0;i<d->ncontrols;i++) if (d->controls[i].link==link) return d->controls+i;
    return NULL;
}

static Control *control(Parser *p,Frame *form,const Attr *a,int kind,int js) {
    Doc *d=p->d;
    if (d->ncontrols>=128 || a->value.n>=URL_CAP || a->name.n>=URL_CAP) goto invalid;
    if (!(d->ncontrols%8)) {
        Control *more=realloc(d->controls,(d->ncontrols+8)*sizeof(Control));
        if (!more) goto invalid;
        d->controls=more;
    }
    Control *c=d->controls+d->ncontrols++;
    *c=(Control){.kind=kind,.checked=a->checked,.required=a->required,.disabled=a->disabled || a->override,
                 .name=attr_text(p,a->name),.value=attr_text(p,a->value),.link=js};
    if (kind==CONTROL_CHECK || kind==CONTROL_RADIO) {
        if (!a->value.s) c->value=store(d,L"on",2);
        c->id=attr_text(p,a->id);
    }
    if (form) { c->owner=form->owner; c->action=form->action; c->post=form->post; }
    if (kind!=CONTROL_HIDDEN && !c->link) c->link=store(d,L"brisa-control:",14);
    return c;
invalid:
    if (form) form->blocked=TRUE;
    return NULL;
}

/* Encode directly into a bounded request buffer. No POST bytes enter a
   history entry, the address field, or the session file. */
static BOOL encode_field(const WCHAR *s,char *out,int *used) {
    static const char hex[]="0123456789ABCDEF";
    while (*s) {
        char bytes[4];
        int units=IS_HIGH_SURROGATE(*s)?2:1;
        int n=WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,s,units,bytes,4,NULL,NULL);
        if (!n) return FALSE;
        s+=units;
        for (int i=0;i<n;i++) {
            unsigned char b=bytes[i];
            if (*used>=FORM_LIMIT) return FALSE;
            if ((b>='a'&&b<='z') || (b>='A'&&b<='Z') || (b>='0'&&b<='9') || strchr("*-._",b)) out[(*used)++]=b;
            else if (b==' ') out[(*used)++]='+';
            else {
                if (*used>FORM_LIMIT-3) return FALSE;
                out[(*used)++]='%'; out[(*used)++]=hex[b>>4]; out[(*used)++]=hex[b&15];
            }
        }
    }
    return TRUE;
}

const WCHAR *doc_submit(Doc *d,Control *button,const WCHAR *origin,WCHAR url[URL_CAP],char data[FORM_LIMIT+1]) {
    WCHAR buf[URL_CAP];
    if (!button || !button->owner || button->kind!=CONTROL_SUBMIT || button->disabled || d->limited ||
        button->action<=0 || !url_join(d->base,doc_string(d,button->action,buf),url) || !url_form_target(origin,url))
        return L"This form requires an unsupported field or destination.";
    int used=0;
    for (int i=0;i<d->ncontrols;i++) {
        Control *c=d->controls+i;
        if (c->owner!=button->owner || c->disabled || (c->kind==CONTROL_SUBMIT && c!=button)) continue;
        if (c->kind==CONTROL_CHECK && !c->checked) {
            if (c->required) return L"Select the required checkbox first.";
            continue;
        }
        if (!c->name) continue;
        if (used>=FORM_LIMIT) goto large;
        if (used) data[used++]='&';
        if (!encode_field(doc_string(d,c->name,buf),data,&used) || used>=FORM_LIMIT) goto large;
        data[used++]='=';
        if (!encode_field(doc_string(d,c->value,buf),data,&used)) goto large;
    }
    data[used]=0;
    if (!button->post) {
        size_t at=wcscspn(url,L"?#");
        if (at+used+2>URL_CAP) goto large;
        url[at++]='?';
        for (int i=0;i<=used;i++) url[at++]=(WCHAR)data[i];
    }
    return NULL;
large:
    return L"This form exceeds the size limit.";
}

static void form_input(Parser *p,Frame *form,const Attr *a) {
    Doc *d=p->d;
    int action=form->action;
    BOOL password=eq(a->type,"password");
    if (password && action!=READ_ONLY_FORM) {
        form->blocked=TRUE;
        /* Even a GET form may turn out to be a sign-in form. Retire any
           search boxes emitted before the first visible password input. */
        if (action) for (int i=form->first;i<d->nn;i++)
            if (d->nodes[i].kind==FIELD) d->nodes[i]=(Node){.kind=GAP};
        form->action=READ_ONLY_FORM;
        static const WCHAR notice[]=L"This form is read-only. Brisa cannot submit passwords.";
        gap(p,6);
        emit(p,&p->stack[0],notice,ARRAYSIZE(notice)-1);
        gap(p,6);
        return;
    }
    BOOL text_field=!a->type.n || eq(a->type,"text") || eq(a->type,"search");
    if (form->post || !action || action==READ_ONLY_FORM || !a->name.n || !text_field) {
        /* Keep adjacent labels legible when the controls are omitted. */
        if (p->in_line && (text_field || password || eq(a->type,"email") || eq(a->type,"tel"))) gap(p,2);
        return;
    }
    int placeholder;
    /* Only Lite's search field is also available as GET. */
    if (action==LITE_SEARCH) {
        if (!eq(a->name,"q")) return;
        static const WCHAR lite[]=L"https://lite.duckduckgo.com/lite/";
        static const WCHAR hint[]=L"Search the web";
        action=store(d,lite,ARRAYSIZE(lite)-1);
        placeholder=store(d,hint,ARRAYSIZE(hint)-1);
    } else placeholder=attr_text(p,a->alt);
    int name=attr_text(p,a->name);
    gap(p,6);
    if (name) push(d,(Node){.kind=FIELD,.text=placeholder,.link=action,.value=name});
    gap(p,6);
}

/* Composed children inherit from the rendering stack. Their selectors
   still follow their original tree, even when projected into a slot. */
typedef struct Branch Branch;
struct Branch {
    Css *sheet;
    const CssElement *parent;
    BOOL shadow,live;
    const Branch *outer;
    int light,limit;
};
/* A server-rendered post exposes its discussion separately from the
   outbound article link. Only follow an explicit, same-origin permalink. */
static void discussion_header(Parser *p,const Frame *f,const Attr *a) {
    WCHAR label[64],ref[URL_CAP],url[URL_CAP];
    Frame meta={.style={.format=SMALL,.paint={CLR_INVALID,CLR_INVALID,0}}};
    if (a->score.n && a->score.n<=6 && (line_number(a->score) || eq(a->score,"0"))) {
        int n=wsprintfW(label,L"%d points",line_number(a->score));
        emit(p,&meta,label,n);
    }
    Slice path=a->permalink;
    if (path.n>3 && path.n<URL_CAP && !memcmp(path.s,"/r/",3) &&
        decode_text(p->cp,path.s,path.n,ref,URL_CAP) && url_join(p->d->base,ref,url) && url_valid(url) &&
        url_same_origin(p->origin,url) && wcsstr(ref,L"/comments/")) {
        if (p->in_line) emit(p,&meta,L"  ·  ",5);
        meta.link=store(p->d,url,lstrlenW(url));
        int count=line_number(a->comments);
        if (count || eq(a->comments,"0")) {
            int n=wsprintfW(label,L"%d comment%s",count,count==1?L"":L"s");
            emit(p,&meta,label,n);
        } else emit(p,&meta,L"Permalink",9);
    }
    if (p->in_line) block_gap(p,2,f);
}
static void open_tag(Parser *p,const char *tag,Attr a,BOOL self,const Branch *branch) {
    Doc *d=p->d;
    int head=in_head(p);
    if (head && !IS("meta") && !IS("link") && !IS("base") && !IS("noscript") && !IS("head") &&
        !IS("html")) while (p->depth>=head) pop(p);
    if (IS("body")) while (p->depth && strcmp(p->stack[p->depth].tag,"html")) pop(p);
    if (!branch) close_item(p,tag); /* Composed fragments are already balanced. */
    Frame *parent=&p->stack[p->depth];
    Frame *form=parent->form?&p->stack[parent->form]:NULL;
    BOOL radio=p->snapshot && IS("input") && !form && eq(a.type,"radio") && a.clickable && a.click.n;
    a.disabled|=parent->disabled;
    if (form && !a.disabled && ((IS("input") && !eq(a.type,"checkbox") && !eq(a.type,"hidden") &&
        !eq(a.type,"submit") && !eq(a.type,"button") && !eq(a.type,"reset")) || IS("select") ||
        (IS("input") && eq(a.type,"checkbox") && a.hidden) || a.override)) form->blocked=TRUE;
    /* A hidden form has no active owner. Look at ancestry for diagnostics
       only, without collecting its fields or making anything clickable. */
    if (IS("input") && eq(a.type,"hidden") && eq(a.name,"js_challenge")) {
        for (int j=p->depth;j>0;j--) if (!strcmp(p->stack[j].tag,"form")) {
            d->verification=TRUE; break;
        }
    }
    if (IS("meta") && a.content.n) {
        if (!p->noscript_link && !strcmp(parent->tag,"noscript") && (head || !parent->style.hidden) && eq(a.equiv,"refresh"))
            p->noscript_link=noscript_url(p,a.content);
        if (!*p->description && (head || !p->depth || !strcmp(parent->tag,"html")) &&
            (eq(a.name,"description") || eq(a.property,"og:description")))
            decode_text(p->cp,a.content.s,min(a.content.n,2048),p->description,ARRAYSIZE(p->description));
    }
    Frame f={.link=parent->link,.form=parent->form,.side=-1,.disabled=parent->disabled || (IS("fieldset") && a.disabled),
             .annotation=parent->annotation || has(a.cls,"annot-bar"),
             .element={branch?branch->parent:(p->depth?&parent->element:NULL),{tag,(int)strlen(tag)},a.id,a.cls}};
    Css *sheet=branch?branch->sheet:p->sheet;
    if (branch && branch->shadow) {
        /* Private IDs and actions do not enter the document's namespaces.
           An image in a template can contribute alt text, never a request. */
        a.id=a.name=a.role=a.src=a.lazy=a.srcset=a.lazyset=(Slice){0};
        a.target=(Slice){0};
        if (!branch->live) a.clickable=FALSE;
        if (IS("a") && a.href.n) {
            WCHAR ref[URL_CAP],url[URL_CAP];
            if (a.href.n>=URL_CAP || !decode_text(p->cp,a.href.s,a.href.n,ref,URL_CAP) ||
                !url_join(d->base,ref,url) || !url_valid(url)) a.href=(Slice){0};
        }
    }
    CssStyle *st=&f.style;
    f.tabs=a.tabs>0 && a.tabs<=16?a.tabs:parent->tabs;
    int line=line_number(a.line);
    BOOL number_cell=line && (component(a.cls,"line-number") || has(a.cls,"blob-num"));
    BOOL source=line && !number_cell && (component(a.cls,"file-line") || component(a.cls,"code-line") ||
        has(a.cls,"blob-code") || (a.id.n>2 && !memcmp(a.id.s,"LC",2) &&
        line_number((Slice){a.id.s+2,a.id.n-2})==line));
    st->paint=parent->style.paint;
    st->format=parent->style.format;
    st->hidden=parent->style.hidden || parent->media<0;
    BOOL post=IS("shreddit-post"),comment=IS("shreddit-comment");
    f.discussion=parent->discussion || post || comment;
    f.link_preview=parent->link_preview || (f.discussion && a.link_preview);
    f.comment_tree=parent->comment_tree || IS("shreddit-comment-tree");
    f.list=eq(a.role,"list");
    BOOL tile=parent->list && !parent->tile && a.grid_item && eq(a.role,"listitem") && !self && IS("div");
    f.tile=parent->tile || tile;
    f.compact=parent->compact || (f.discussion && (eq(a.slot,"commentMeta") || eq(a.slot,"credit-bar"))) ||
              (p->pinterest && ((f.tile && class_prefix(a.cls,"xsDirectionRow_")) || eq(a.test_id,"board-count-info")));
    if (p->pinterest) {
        f.avatar=parent->avatar;
        if (eq(a.test_id,"gestalt-avatar-svg")) f.avatar=class_prefix(a.cls,"sm_")?32:80;
    }
    if ((p->pinterest && class_prefix(a.cls,"visuallyHidden_")) ||
        (!strcmp(parent->tag,"shreddit-sort-dropdown") && (eq(a.slot,"tooltip-content") || eq(a.slot,"dropdown-items"))) ||
        (IS("img") && !a.width.n && !a.height.n && a.alt.n>9 && !_strnicmp(a.alt.s,"u/",2) &&
         !_strnicmp(a.alt.s+a.alt.n-7," avatar",7))) st->hidden=TRUE;
    if (IS("faceplate-screen-reader-content") || (f.discussion &&
        (eq(a.slot,"full-post-link") || eq(a.slot,"ssr-share-button") || eq(a.slot,"actionRow") ||
         eq(a.slot,"thumbnail") || eq(a.slot,"commentAvatar") || IS("button") || (IS("img") && (!a.alt.n || eq(a.alt,"avatar") ||
             (a.alt.n>=7 && !_strnicmp(a.alt.s+a.alt.n-7," avatar",7))))))) st->hidden=TRUE;
    /* A floated line-number column in a preformatted block would otherwise
       occupy a whole screen before the first code row. Number rows in place. */
    BOOL code_row=IS("div") && has(a.cls,"codeLine") && p->depth>=2 &&
        !strcmp(p->stack[p->depth-1].tag,"pre") && has(p->stack[p->depth-1].element.classes,"codeBlock");
    if (IS("div") && !strcmp(parent->tag,"pre") && has(parent->element.classes,"codeBlock") && has(a.cls,"gutter"))
        st->hidden=TRUE;
    /* Primer's responsive markup is served with CSS on a separate origin.
       Select the visible variant by its own flags, never by the label text. */
    BOOL patch_cell=p->github && IS("td") && has(a.cls,"blob-code");
    BOOL patch_text=p->github && IS("span") && a.code_marker && has(a.cls,"blob-code-marker") &&
                    !strcmp(parent->tag,"td") && has(parent->element.classes,"blob-code");
    if (p->github && !st->hidden) {
        int width=p->width?p->width:1024;
        f.filter_box=parent->filter_box || has(a.cls,"styled-input-container");
        f.state_filters=parent->state_filters || (IS("ul") && component(a.cls,"stateFilters"));
        st->hidden=(width>=768?a.hide_regular:a.hide_narrow) ||
            has(a.cls,width<544?"hide-sm":width<768?"hide-md":width<1012?"hide-lg":"hide-xl") ||
            component(a.cls,"stickyContainerHidden") || (IS("td") && has(a.cls,"diff-line-number")) ||
            has(a.cls,"select-menu-error") || has(a.cls,"select-menu-loading") ||
            (f.filter_box && a.aria_hidden && !has(a.cls,"styled-input-content"));
        if (IS("td") && !a.id.n && has(a.cls,"diff-text-cell")) a.id=a.line_anchor;
        /* The pull request viewer keeps both old and new anchors in its
           otherwise empty gutter cells. Keep them on the same painted row. */
        if (!st->hidden && IS("td") && has(a.cls,"blob-num") && a.id.n>5 && a.id.n<512 &&
            !memcmp(a.id.s,"diff-",5)) {
            push(d,(Node){.kind=ANCHOR,.text=attr_text(p,a.id)});
            st->hidden=TRUE;
        }
    }
    st->top=st->bottom=-1;
    strcpy(f.tag,tag);
    self=self||IS("img")||IS("br")||IS("hr")||IS("input")||IS("meta")||IS("link")||IS("area")||IS("source")||
         IS("base")||IS("col")||IS("wbr")||IS("embed")||IS("track")||IS("param");
    if (IS("base") && a.has_href && !p->base_seen) {
        p->base_seen=TRUE;
        WCHAR base[URL_CAP];
        WCHAR ref[URL_CAP];
        Slice href=image_url(a.href);
        if (href.n && decode_text(p->cp,href.s,href.n,ref,URL_CAP) &&
            url_join(p->origin,ref,base)) lstrcpyW(d->base,base);
    }
    if (!st->hidden) {
        /* aria-hidden alone says nothing about visual visibility. In
           particular some viewers mark their entire visible grid this way. */
        if (number_cell) p->gutter=line;
        st->hidden=a.hidden||IS("head")||IS("svg")||IS("select")||(IS("dialog") && !a.open)||
            number_cell || component(a.cls,"VisuallyHidden") || component(a.cls,"InternalVisuallyHidden") ||
            component(a.cls,"outerWrapperHidden") ||
            (a.aria_hidden && (eq(a.role,"tooltip") || eq(a.component,"Tooltip") || (IS("li") && eq(a.role,"presentation")))) ||
            (p->width>=768 && component(a.cls,"NarrowOnly")) ||
            (p->width>0 && p->width<768 && component(a.cls,"HideWhenNarrow")) ||
            has(a.cls,"visually-hidden")||has(a.cls,"sr-only")||has(a.cls,"vector-dropdown")||
            has(a.cls,"mw-editsection")||has(a.cls,"vector-page-toolbar")||has(a.cls,"vector-appearance")||
            has(a.cls,"vector-header-container")||has(a.cls,"mw-jump-link")||
            has(a.cls,"vector-toc-landmark")||has(a.cls,"mw-indicators")||has(a.cls,"vector-page-tools");
    }
    if (!st->hidden) {
        if (IS("p")||IS("figure")||IS("table")||IS("blockquote")||IS("pre")||IS("ul")||IS("ol")||IS("dl")) st->top=10;
        else if (IS("li")||IS("tr")||IS("dt")||IS("dd")||IS("figcaption")) st->top=4;
        else if (IS("div")||IS("main")||IS("section")||IS("article")||IS("header")||IS("footer")||IS("nav")||IS("form")||
                 IS("aside")||IS("address")||IS("center")||IS("details")||IS("summary")||IS("fieldset")) st->top=2;
        else if (IS("html")||IS("body")) st->top=0;
        if (IS("b")||IS("strong")||IS("th")||IS("dt")) st->format|=STRONG;
        if (IS("em")||IS("i")||IS("cite")||IS("blockquote")) st->format|=ITALIC;
        if (IS("u")||IS("ins")) st->format|=UNDERLINE;
        if (IS("small")||IS("sup")||IS("sub")||IS("figcaption")||IS("caption")) {
            st->format|=SMALL;
            st->paint.size=0;
        }
        if (IS("code")||IS("kbd")||IS("pre")) st->format|=MONO;
        if (IS("pre")) st->format|=PREFORMAT;
        if (source) { st->format|=MONO|PREFORMAT; st->top=0; }
        if (IS("a") && a.href.n) st->paint.color=CLR_INVALID;
        if (tag[0]=='h' && tag[1]>='1' && tag[1]<='6' && !tag[2]) {
            st->format=STRONG|(tag[1]=='1'?TITLE:HEAD);
            st->paint.size=0;
            st->top=12;
        }
        st->bottom=st->top;
        if (IS("img")) { st->width=number(a.width); st->height=number(a.height); }
        st->action=IS("button") && a.clickable && !a.disabled && !form;
        if (sheet || a.css.n) css_apply(sheet,p->sheet,&f.element,a.css,&parent->style,st);
        if (parent->compact && (IS("div") || f.discussion || (p->pinterest && IS("span")))) {
            st->top=st->bottom=-1;
            if (!st->hidden && p->in_line && (IS("div") || IS("a") || IS("faceplate-timeago") || p->pinterest)) p->space=TRUE;
        }
        if (eq(a.slot,"selected-item") && !strcmp(parent->tag,"shreddit-sort-dropdown")) {
            st->top=st->bottom=-1; p->space=p->in_line;
        }
        if (f.discussion && f.compact && IS("faceplate-timeago") && a.timestamp.n>=11 && a.timestamp.s[10]=='T') {
            /* Empty timestamps in listings still carry an ISO calendar date.
               A rendered <time> child takes precedence over this fallback. */
            int i=0;
            while (i<10 && ((i==4 || i==7)?a.timestamp.s[i]=='-':a.timestamp.s[i]>='0' && a.timestamp.s[i]<='9')) i++;
            if (i==10) f.fallback=(Slice){a.timestamp.s,10};
        }
        if (f.tile && p->pinterest) {
            if (f.compact) { st->format|=SMALL; st->paint.size=0; }
            if (IS("h2")) { st->format=STRONG; st->paint.size=17; st->top=st->bottom=4; }
            if (f.link && !st->solid) st->paint.background=CLR_INVALID;
        }
        if (post || comment) {
            st->top=post?16:10; st->bottom=6;
            if (comment) st->left=max(0,min(8,a.level)*22-parent->left);
        } else if (f.discussion && eq(a.slot,"title") && IS("a")) {
            st->format=STRONG|HEAD; st->top=4; st->bottom=2;
        } else if (f.discussion && (eq(a.slot,"commentMeta") || eq(a.slot,"credit-bar"))) {
            st->format=STRONG|SMALL; st->paint.size=0;
        }
        if (p->github) {
            if (f.state_filters && !IS("ul")) st->top=st->bottom=-1;
            if (IS("tr") && has(a.cls,"diff-line-row")) st->top=st->bottom=0;
            if (IS("code") && (has(a.cls,"diff-text") || has(a.cls,"hunk"))) {
                st->format|=MONO|PREFORMAT;
                if (has(a.cls,"addition")) st->paint.background=RGB(218,251,225);
                else if (has(a.cls,"deletion")) st->paint.background=RGB(255,235,233);
                else if (has(a.cls,"hunk")) st->paint.background=RGB(221,244,255);
            }
            if (IS("div") && has(a.cls,"diff-text-inner")) st->top=st->bottom=-1;
            if (patch_text || (patch_cell && has(a.cls,"blob-code-hunk"))) {
                st->format|=MONO|PREFORMAT;
                if (!patch_text) st->paint.background=RGB(221,244,255);
                else if (a.code_marker=='+') st->paint.background=RGB(218,251,225);
                else if (a.code_marker=='-') st->paint.background=RGB(255,235,233);
            }
        }
        /* A native checkbox occupies its own space even if the CSS expects
           an absolutely positioned input and a replacement background icon. */
        if (IS("label") && d->nn && d->nodes[d->nn-1].kind==CHECK_BOX) st->top=st->bottom=-1;
        if (IS("body") || IS("html")) {
            if (st->paint.background!=CLR_INVALID) d->background=st->paint.background;
            if (!st->top && !st->bottom && !st->left && !st->right) st->top=st->bottom=-1;
        }
    }
    if (form && form->action>0 && !form->blocked && IS("input") && eq(a.type,"hidden") && a.name.n && !a.disabled)
        control(p,form,&a,CONTROL_HIDDEN,0);
    if (st->hidden && form && IS("input") && eq(a.type,"checkbox") && !a.disabled) form->blocked=TRUE;
    if (!st->hidden) {
        if (tile && p->depth<127) f.grid=1+push(d,(Node){.kind=GRID_START});
        f.left=min(255,parent->left+st->left);
        f.right=min(255,parent->right+st->right);
        if (IS("li") && parent->crumbs) st->top=st->bottom=-1;
        if (st->top>=0) block_gap(p,st->top,&f);
        f.first=d->nn;
        if (p->snapshot && (!branch || branch->live)) f.box=a.box;
        /* MediaWiki also uses navigation landmarks for article tables. */
        if (IS("body") && has(a.cls,"mediawiki")) p->mediawiki=TRUE;
        BOOL item=IS("li") || eq(a.role,"listitem");
        f.crumbs=(IS("nav") && (eq(a.aria,"Breadcrumbs") || eq(a.component,"Breadcrumbs"))) ||
                 (parent->crumbs && (IS("ol") || IS("ul")));
        f.unmarked=f.state_filters || st->unmarked || (IS("ul") && (eq(a.role,"list") || has(a.cls,"list-style-none")));
        if (IS("li") && st->top<0 && parent->unmarked && p->in_line) p->space=TRUE;
        if ((IS("td") || IS("th")) && !strcmp(parent->tag,"tr")) f.span=max(1,a.span);
        if ((eq(a.component,"CounterLabel") || eq(a.component,"Button")) && p->in_line) p->space=TRUE;
        f.navigation=!p->mediawiki && !item && !IS("ol") && !IS("table") && !IS("form") &&
            (parent->navigation || IS("nav") || IS("footer") || eq(a.role,"navigation") || eq(a.role,"contentinfo") ||
             (f.unmarked && has(a.cls,"d-flex") && !has(a.cls,"flex-column")));
        f.item=parent->navigation && st->top>=0 && (item || (IS("div") && !a.role.n));
        if (!f.item) parent->last_item=0; /* Even a br may share a collapsed gap. */
        if (IS("main") || eq(a.role,"main")) d->main_at=d->nn;
        if (IS("a") && !a.id.n) a.id=a.name;
        if (code_row) push(d,(Node){.kind=ANCHOR,.value=++parent->list_no});
        if (source || (a.id.n && a.id.n<512)) {
            int id=a.id.n<512?attr_text(p,a.id):0;
            if (source && p->gutter) {
                /* The separate number column precedes the actual code in
                   DOM order. Enter the viewer at the first source row. */
                if (line==1) d->main_at=d->nn;
                p->gutter=0;
            }
            if (id || source) push(d,(Node){.kind=ANCHOR,.text=id,.value=source?line:0});
            if (source) {
                p->in_line=TRUE;
                if (p->source_rows.n && !branch) {
                    p->source_line=line==p->source_line+1?line:-1;
                    p->source_tabs=f.tabs;
                }
            }
        }
        if (IS("a") && a.href.n) f.link=p->duck_results?result_link(p,a.href):attr_text(p,a.href);
        if ((post || comment) && !branch && !form) discussion_header(p,&f,&a);
        if (patch_text) {
            WCHAR sign=(WCHAR)a.code_marker;
            p->space=FALSE;
            emit(p,&f,&sign,1);
        }
        /* GitHub publishes the asset list as a lazy HTML fragment. Expose
           its own URL as an explicit navigation, with no speculative GET. */
        if (p->github && IS("include-fragment") && a.src.n && a.src.n<URL_CAP && !form && !branch) {
            WCHAR ref[URL_CAP],url[URL_CAP];
            if (decode_text(p->cp,a.src.s,a.src.n,ref,URL_CAP) && url_join(d->base,ref,url) &&
                url_same_origin(p->origin,url) && url_valid(url)) {
                const WCHAR *path=wcsstr(url,L"/releases/expanded_assets/");
                if (path && path<url+wcscspn(url,L"?#")) {
                    f.link=store(d,url,lstrlenW(url));
                    gap(p,5); emit(p,&f,L"View release assets",19); gap(p,5);
                    st->hidden=TRUE;
                }
            }
        }
        if (IS("input") && (radio || eq(a.type,"checkbox"))) f.link=0;
        if (!f.link && !a.disabled && ((IS("button") && !form) || a.clickable) && (!form || form->action!=READ_ONLY_FORM))
            f.link=click_link(p,a.id.n?a.id:a.click);
        if (IS("label") && a.target.n && !f.link && p->nlabels<128) f.label_id=attr_text(p,a.target);
        if (IS("video") || IS("audio")) {
            f.media=IS("audio")?AUDIO_LINK:VIDEO_LINK;
            media_link(p,&f,&f,a);
        } else if (IS("source") && !strcmp(parent->tag,"picture")) {
            /* Copy now: the source's input page may be gone by the img tag. */
            if (!parent->picture_src && css_screen(a.media.s,a.media.n,p->width) && (!a.type.n || eq(a.type,"image/jpeg") ||
                eq(a.type,"image/png") || eq(a.type,"image/gif") || eq(a.type,"image/bmp") || eq(a.type,"image/webp"))) {
                parent->picture_src=attr_text(p,image_source(&a,p->width));
                parent->typed_picture=parent->picture_src && a.type.n;
            }
        } else if (IS("source")) media_link(p,&f,parent,a);
        /* Vertical chart labels often have an explicit break after every letter. */
        if (IS("br") && !f.annotation) gap(p,0);
        if (IS("hr")) { gap(p,7); push(d,(Node){.kind=RULE}); gap(p,7); }
        /* A late, out-of-flow aside must not push the application below the
           viewport. The side column falls back to normal flow on small screens. */
        if ((IS("table") && (has(a.cls,"infobox")||has(a.cls,"infobox_v2"))) ||
            (IS("aside") && (component(a.cls,"sidebar") || eq(a.role,"navigation") ||
                            (st->positioned && st->width>=120 && st->width<=310)))) {
            f.side=push(d,(Node){.kind=FLOAT_START});
            st->format|=SMALL;
        }
        if ((IS("td")||IS("th")) && p->in_line) { emit(p,&f,L"   ",3); f.first=d->nn; }
        if (IS("li") && parent->crumbs) {
            if (parent->list_no++) emit(p,&f,L" / ",3);
        } else if (IS("li") && !parent->unmarked && !st->unmarked && !eq(a.role,"presentation")) {
            f.marker=TRUE;
            WCHAR prefix[32]=L"\x2022  ";
            if (!strcmp(parent->tag,"ol")) wsprintfW(prefix,L"%d. ",++parent->list_no);
            emit(p,&f,prefix,lstrlenW(prefix));
        }
        if (IS("img")) {
            int w=st->width,h=st->height;
            if (f.link_preview && w>240 && h>0) { h=max(1,MulDiv(h,240,w)); w=240; }
            if (f.avatar && !w && !h) w=h=f.avatar;
            if (p->pinterest && !f.tile && !w && !h && class_prefix(a.cls,"scaledImg_") && p->depth>=2) {
                const CssStyle *cover=&p->stack[p->depth-1].style;
                if (cover->width && cover->height) {
                    w=min(420,cover->width); h=max(1,MulDiv(w,cover->height,cover->width));
                }
            }
            Slice src=image_source(&a,w>0?min(w,p->width):p->width);
            if (w!=1 && h!=1 && (src.n || parent->picture_src)) {
                if (f.tile && !w && !h && parent->style.ratio) {
                    w=310; h=MulDiv(w,parent->style.ratio,1000);
                }
                int img=attr_text(p,src);
                Picture q={.src=parent->typed_picture || !img?parent->picture_src:img,
                    .alt=attr_text(p,a.alt),.width=w,.height=h,.tile=f.tile};
                if (parent->typed_picture && img && q.src) {
                    WCHAR first[URL_CAP],second[URL_CAP];
                    if (wcscmp(doc_string(d,q.src,first),doc_string(d,img,second))) q.fallback=img;
                }
                if (q.src && f.tile && !f.link && !form && !branch && !p->snapshot)
                    f.link=tile_link(p,q.src,a.srcset);
                if (q.src) { add_pic(d,q,f.link); p->in_line=TRUE; }
            } else if (a.alt.n) text(p,a.alt.s,a.alt.n,FALSE);
        }
        if (IS("form")) {
            f.form=p->depth+1; /* Descendants share the owning form's action and notice state. */
            f.owner=++p->next_form;
            f.post=eq(a.method,"post");
            f.blocked=(a.encoding.n && !eq(a.encoding,"application/x-www-form-urlencoded")) || form!=NULL;
            if (form) form->blocked=TRUE;
            if (p->duck_results && f.post && eq(a.action,"/lite/")) { f.action=LITE_SEARCH; f.post=FALSE; }
            else if (!a.method.n || eq(a.method,"get") || f.post)
                f.action=a.action.n?attr_text(p,a.action):store(d,p->origin,lstrlenW(p->origin));
        } else if (IS("input") && (radio || eq(a.type,"checkbox"))) {
            Control *c=control(p,form,&a,radio?CONTROL_RADIO:CONTROL_CHECK,a.clickable?f.link:0);
            if (c) {
                int link=c->disabled?0:c->link;
                push(d,(Node){.kind=CHECK_BOX,.link=link,.value=d->ncontrols-1});
                p->in_line=TRUE;
                if (link) for (int j=p->depth;j>0;j--) {
                    Frame *label=&p->stack[j];
                    if (!strcmp(label->tag,"label")) {
                        if (!label->link && !label->label_id) {
                            label->link=link;
                            for (int k=label->first;k<d->nn;k++) if (!d->nodes[k].link &&
                                (d->nodes[k].kind==TEXT_RUN || d->nodes[k].kind==PICTURE)) d->nodes[k].link=link;
                            for (int k=j+1;k<=p->depth;k++) if (!p->stack[k].link) p->stack[k].link=link;
                        }
                        break;
                    }
                    if (!strcmp(label->tag,"form")) break;
                }
            }
        } else if ((IS("input") && eq(a.type,"submit")) || (IS("button") && (!a.type.n || eq(a.type,"submit")))) {
            if (p->snapshot && IS("input") && a.clickable && !a.disabled && !f.link && form && form->action!=READ_ONLY_FORM)
                f.link=click_link(p,a.id.n?a.id:a.click);
            if (form && form->action>0 && !f.link && !a.disabled && !form->blocked) {
                Control *c=control(p,form,&a,CONTROL_SUBMIT,0);
                if (c && !c->disabled) f.link=c->link;
            }
            if (IS("input") && f.link) {
                WCHAR label[256]=L"Submit";
                if (a.value.n) decode_text(p->cp,a.value.s,a.value.n,label,ARRAYSIZE(label));
                gap(p,6); emit(p,&f,label,lstrlenW(label)); gap(p,6);
            }
        } else if (IS("input") && form && !a.disabled && (!p->snapshot || !a.editor.n || form->post ||
                   form->action<=0 || eq(a.type,"password"))) form_input(p,form,&a);
        else if ((IS("input") || IS("textarea")) && (!branch || branch->live) && !a.disabled && !a.readonly && !a.override &&
                 a.editor.n && a.editor.n<=5 && number(a.editor) &&
                 (!a.type.n || eq(a.type,"text") || eq(a.type,"search"))) {
            /* GET fields always have positive name offsets. Standalone edits
               store a negated value offset and never carry a navigation URL. */
            int id=attr_text(p,a.editor),value=0,preview=0,cap=IS("textarea")?SCRIPT_TEXT:URL_CAP;
            /* The snapshot may have expanded every character to an HTML
               entity. Limit the decoded value, and never edit a prefix. */
            if (a.value.n>0 && a.value.n<=6*cap) {
                WCHAR *buf=malloc((cap+2)*sizeof *buf);
                if (buf) {
                    int n=decode_text(p->cp,a.value.s,a.value.n,buf,cap+2);
                    if (n<cap) {
                        value=store_text(d,buf,n,cap);
                        /* Only the editor needs the complete value. Keep the
                           painted excerpt within the renderer's scratch size. */
                        preview=n<URL_CAP?value:store(d,buf,IS_HIGH_SURROGATE(buf[511])?511:512);
                    }
                    free(buf);
                }
            }
            if (id && (!a.value.n || value)) {
                gap(p,6);
                push(d,(Node){.kind=FIELD,.text=preview?preview:attr_text(p,a.alt),.link=id,.value=-value,
                              .count=IS("textarea")?1:0});
                gap(p,6);
            }
        }
        if (f.link && (IS("a") || IS("button")) && !f.link_preview) {
            Slice label=a.aria.n?a.aria:a.title;
            if (label.n && label.n<=512) f.fallback=label;
        }
    }
    if (!self && p->depth<127) {
        Frame *slot=&p->stack[++p->depth];
        *slot=f;
        slot->element.tag.s=slot->tag;
    } else if (!st->hidden) {
        if (f.box) record_box(d,&f);
        if (st->bottom>=0) gap(p,st->bottom);
    }
}

/* Bounded token scanner: quoted attributes may contain '>' or serialized HTML.
   Raw script/style data never becomes text or generates subrequests. */
static const char *tag_end(const char *s,const char *end) {
    char q=0;
    while (s<end) {
        if (q) { if (*s==q) q=0; }
        else if (*s=='"'||*s=='\'') q=*s;
        else if (*s=='>') return s;
        s++;
    }
    return end;
}

static const char *raw_close(const char *s,const char *end,const char *tag,int n) {
    while (end-s>=n+3) {
        if (*s=='<' && s[1]=='/' && !_strnicmp(s+2,tag,n) &&
            (space(s[n+2]) || s[n+2]=='>' || s[n+2]=='/')) return s;
        s++;
    }
    return end;
}

static BOOL raw_tag(const char *tag) {
    return IS("script") || IS("style") || IS("title") || IS("textarea") || IS("iframe") || IS("noframes");
}

static const char *comment_end(const char *s,const char *end) {
    s+=4; /* <!-- */
    while (end-s>=3 && memcmp(s,"-->",3)) s++;
    return end-s<3?end:s+3;
}

static BOOL shadow_host(const char *tag) {
    static const char builtins[]="article aside blockquote body div footer h1 h2 h3 h4 h5 h6 header main nav p section span";
    static const char reserved[]="annotation-xml color-profile font-face font-face-src font-face-uri font-face-format font-face-name missing-glyph";
    if (has((Slice){builtins,sizeof builtins-1},tag)) return TRUE;
    if (!strchr(tag,'-') || has((Slice){reserved,sizeof reserved-1},tag)) return FALSE;
    for (;*tag;tag++) if (!alpha(*tag) && (*tag<'0' || *tag>'9') && !strchr("._-",*tag)) return FALSE;
    return TRUE;
}

/* Index only a small, explicitly balanced host. No nodes, requests or parser
   state changes until both fragments and all slot names have been checked. */
enum { SHADOW_DEPTH=16, SHADOW_BYTES=64*1024, SHADOW_PARTS=192,
       LIVE_DEPTH=32, LIVE_BYTES=512*1024, LIVE_PARTS=4096 };
typedef struct {
    char tag[24]; /* Empty for text. */
    Slice data,name;
    int next,style; /* First sibling after this subtree; optional local CSS index. */
    BOOL assigned, root;
} Part;
typedef struct {
    Part *parts;
    int count,capacity;
    Css *sheet;
    Slice styles[32];
    Css *compiled[32];
    BOOL live;
} Shadow;

static BOOL shadow_room(Shadow *r) {
    if (r->count<r->capacity) return TRUE;
    if (!r->live || r->capacity>=LIVE_PARTS) return FALSE;
    int cap=r->capacity?min(LIVE_PARTS,r->capacity*2):SHADOW_PARTS;
    Part *parts=realloc(r->parts,cap*sizeof *parts);
    if (!parts) return FALSE;
    r->parts=parts; r->capacity=cap;
    return TRUE;
}

static const char *shadow_fragment(Shadow *r,const char *s,const char *end,const char *terminal,BOOL shadow,int width) {
    static const char safe[]="a abbr address article aside b bdi bdo blockquote br cite code dd details div dl dt em "
        "figcaption figure footer h1 h2 h3 h4 h5 h6 header hr i img ins kbd li mark nav ol p pre q s section "
        "small span strong sub summary sup time u ul wbr";
    int stack[LIVE_DEPTH],depth=0,inert=0,scopes=0;
    BOOL slot=FALSE;
    while (s<end && shadow_room(r)) {
        const char *start=s;
        if (*s!='<') {
            while (s<end && *s!='<') s++;
            if (!inert) {
                r->parts[r->count]=(Part){.data={start,(int)(s-start)},.next=r->count+1};
                r->count++;
            }
            continue;
        }
        if (end-s>=4 && !memcmp(s,"<!--",4)) { s=comment_end(s,end); continue; }
        s++;
        BOOL closing=s<end && *s=='/';
        if (closing) s++;
        char tag[24]={0}; int n=0;
        if (s==end || !alpha(*s)) return NULL;
        while (s<end && !space(*s) && *s!='>' && *s!='/') {
            if (!*s || n==23) return NULL;
            tag[n++]=(*s>='A' && *s<='Z')?*s+32:*s;
            s++;
        }
        const char *args=s,*last=tag_end(s,end);
        if (last==end) return NULL;
        s=last+1;
        if (inert && IS("template")) { inert+=closing?-1:1; continue; }
        if (!closing && raw_tag(tag)) {
            const char *at=raw_close(s,end,tag,n);
            if (at==end) return NULL;
            if (!inert) {
                if (!shadow || (!IS("script") && !IS("title") && !IS("style"))) return NULL;
                if (IS("style")) {
                    Attr a={0};
                    attributes(args,last,&a);
                    /* An absent key is distinct from an empty or valueless one. */
                    Slice css={s,(int)(at-s)},key={.n=-1};
                    int style=0;
                    if (r->live && !read_attrs(args,last,NULL,"data-brisa-css",&key)) return NULL;
                    if (key.n>=0) {
                        style=line_number(key);
                        if (!style || style>(int)ARRAYSIZE(r->styles)) return NULL;
                        Slice *first=&r->styles[style-1];
                        if (css.n && !first->n) *first=css;
                        else if (!css.n && first->n) css=*first;
                        else return NULL;
                    }
                    if (css.n && (!a.type.n || eq(a.type,"text/css")) && css_screen(a.media.s,a.media.n,width)) {
                        if (scopes) {
                            /* Build nested styles only while projecting that root. */
                            r->parts[r->count]=(Part){.tag="style",.data=css,.style=style,.next=r->count+1};
                            r->count++;
                        } else {
                            css_add(&r->sheet,css.s,css.n,FALSE,width);
                            if (!r->sheet) return NULL;
                        }
                    }
                }
            }
            last=tag_end(at+n+2,end);
            if (last==end) return NULL;
            s=last+1;
            continue;
        }
        if (inert) continue;
        if (closing) {
            while (args<last && space(*args)) args++;
            if (args!=last) return NULL;
            if (!depth) return IS(terminal)?s:NULL;
            Part *open=&r->parts[stack[--depth]];
            if (!IS(open->tag)) return NULL;
            open->next=r->count;
            if (open->root) {
                if (!depth || !IS("template")) return NULL;
                scopes--;
            }
            if (IS("slot")) slot=FALSE;
            continue;
        }
        if (shadow && (IS("meta") || IS("base") || IS("link"))) continue;
        BOOL live=shadow && r->live,root=FALSE;
        if (IS("template")) {
            Slice mode={0};
            if ((shadow || depth) && !read_attrs(args,last,NULL,"shadowrootmode",&mode)) return NULL;
            if (mode.n) {
                /* Nested VM roots must be the first child of their host. */
                if (!live || !depth || stack[depth-1]!=r->count-1 ||
                    (!eq(mode,"open") && !eq(mode,"closed"))) return NULL;
                Part *host=r->parts+stack[depth-1];
                Attr a={0}; attributes(host->data.s,host->data.s+host->data.n,&a);
                if (!a.live_root || !shadow_host(host->tag)) return NULL;
                root=TRUE; scopes++;
            } else inert=1;
        }
        else if (IS("slot")) {
            if (!shadow || slot) return NULL;
            slot=TRUE;
        } else if (!has((Slice){safe,sizeof safe-1},tag) &&
                   !(live && (IS("input") || IS("button") || IS("label") || IS("main") || IS("select") || IS("option") ||
                              (strchr(tag,'-') && shadow_host(tag))))) return NULL;
        BOOL self=IS("br") || IS("hr") || IS("img") || IS("wbr") || IS("input");
        if (last>args && last[-1]=='/') {
            if (!self || (last-args>1 && !space(last[-2]) && last[-2]!='\'' && last[-2]!='"')) return NULL;
            last--;
        }
        Part *part=&r->parts[r->count];
        *part=(Part){.data={args,(int)(last-args)},.next=r->count+1,.root=root};
        strcpy(part->tag,tag);
        /* A forwarding slot receives by name and is itself assigned by slot.
           Index only the assignment; project reads the outlet from Attr. */
        for (int outlet=IS("slot");outlet>=0;outlet--) {
            Slice name={0};
            if (!read_attrs(args,last,NULL,outlet?"name":"slot",&name) || name.n>128 ||
                (name.n && (memchr(name.s,'&',name.n) || memchr(name.s,'\r',name.n)))) return NULL;
            if (!outlet) part->name=name;
            if (!live) break;
        }
        if (!self && !inert) {
            if (depth==(r->live?LIVE_DEPTH:SHADOW_DEPTH)) return NULL;
            stack[depth++]=r->count;
        }
        r->count++;
    }
    return NULL;
}

static void project(Parser *p,Shadow *r,int i,int end,Branch branch) {
    for (;i<end && !p->d->limited;i=r->parts[i].next) {
        Part *part=&r->parts[i];
        const char *tag=part->tag;
        if (!*tag) { text(p,part->data.s,part->data.n,FALSE); continue; }
        if (part->root) {
            Css *sheet=NULL;
            Part *first=NULL;
            for (int j=i+1;j<part->next;) {
                Part *child=r->parts+j;
                if (child->root) { j=child->next; continue; }
                if (!strcmp(child->tag,"style")) {
                    if (!first) first=child;
                    else {
                        if (!sheet) css_add(&sheet,first->data.s,first->data.n,FALSE,p->width);
                        css_add(&sheet,child->data.s,child->data.n,FALSE,p->width);
                    }
                }
                j++;
            }
            /* A single repeated stylesheet can share its parsed rules. Mixed
               sheets remain private to preserve source order and cascade. */
            Css **cache=first && !sheet && first->style ? r->compiled+first->style-1 : NULL;
            if (cache) sheet=*cache;
            if (first && !sheet) css_add(&sheet,first->data.s,first->data.n,FALSE,p->width);
            if (cache) *cache=sheet;
            project(p,r,i+1,part->next,(Branch){sheet,NULL,TRUE,TRUE,&branch,part->next,end});
            if (!cache) css_free(sheet);
            return; /* Remaining children appear only through this root's slots. */
        }
        if (IS("template") || IS("style")) continue;
        Attr a={0};
        attributes(part->data.s,part->data.s+part->data.n,&a);
        int parent=p->depth;
        open_tag(p,tag,a,FALSE,&branch);
        if (parent==p->depth) continue;
        BOOL filled=FALSE;
        if (IS("slot")) {
            for (int j=branch.light;j<branch.limit;j=r->parts[j].next) {
                Part *child=&r->parts[j];
                if (child->assigned || child->name.n!=a.name.n ||
                    (child->name.n && memcmp(child->name.s,a.name.s,child->name.n))) continue;
                child->assigned=filled=TRUE;
                project(p,r,j,child->next,*branch.outer);
            }
        }
        if (!filled) {
            Branch nested=branch;
            nested.parent=&p->stack[p->depth].element;
            project(p,r,i+1,part->next,nested);
        }
        pop(p);
    }
}

static const char *shadow_root(Parser *p,const char *start,const char *end,const char *host,const char *at,BOOL live) {
    const char *args=at+9; /* <template */
    const char *last=tag_end(args,end);
    Slice mode={0};
    if (last==end || !read_attrs(args,last,NULL,"shadowrootmode",&mode) ||
        (!eq(mode,"open") && !eq(mode,"closed")) || !shadow_host(host)) return NULL;
    for (int i=1;i<p->depth;i++) {
        const char *tag=p->stack[i].tag;
        if (IS("math") || IS("xmp") || IS("plaintext") || IS("picture") || IS("audio") || IS("video")) return NULL;
    }
    p->shadow_budget--;
    Part parts[SHADOW_PARTS];
    Shadow r={.live=live,.parts=live?NULL:parts,.capacity=live?0:SHADOW_PARTS};
    const char *s=shadow_fragment(&r,last+1,end,"template",TRUE,p->width);
    int light=r.count;
    if (s) {
        /* Even indentation is an assigned text node for a default slot. */
        if (at>start) r.parts[r.count++]=(Part){.data={start,(int)(at-start)},.next=light+1};
        s=shadow_fragment(&r,s,end,host,FALSE,p->width);
    }
    if (s) {
        /* No streaming advance during replay: earlier input pages and local
           selector atoms must stay readable until the last projected child. */
        Branch outer={.sheet=p->sheet,.parent=&p->stack[p->depth].element,.live=live};
        project(p,&r,0,light,(Branch){r.sheet,NULL,TRUE,live,&outer,light,r.count});
        pop(p);
    }
    if (live) {
        free(r.parts);
        for (unsigned i=0;i<ARRAYSIZE(r.compiled);i++) css_free(r.compiled[i]);
    }
    css_free(r.sheet);
    return s;
}

/* Some streaming renderers append <template for=...> and an explicit
   suspense-replace after the document. Match the complete triplet during
   collection, while all source pages are still committed. No CSS selector
   evaluation, script execution or generic activation of templates. */
static Replacement *replacement(Parser *p,Slice id) {
    for (int i=0;i<p->nchunks;i++) {
        Replacement *r=p->chunks+i;
        if (id.n==r->id.n && !memcmp(id.s,r->id.s,id.n)) return r;
    }
    return NULL;
}
static void placeholder(Parser *p,const char *lt,const char *s,const char *last) {
    Slice id={0};
    if (!read_attrs(s,last,NULL,"id",&id) || !id.n || id.n>64) return;
    for (int i=0;i<id.n;i++) {
        char c=id.s[i];
        if (!alpha(c) && !(c>='0' && c<='9') && c!='-' && c!='_') return;
    }
    Replacement *r=replacement(p,id);
    if (r) r->invalid=TRUE;
    else if (p->nchunks<(int)ARRAYSIZE(p->chunks))
        p->chunks[p->nchunks++]=(Replacement){.placeholder=lt,.id=id};
}
static void replace_target(Parser *p,const char *s,const char *last) {
    Slice target={0},selector={0};
    static const char prefix[]="template[for=";
    if (!read_attrs(s,last,NULL,"target",&target) || target.n<2 || *target.s!='#' ||
        !read_attrs(s,last,NULL,"template",&selector)) return;
    Slice id={target.s+1,target.n-1};
    Replacement *r=replacement(p,id);
    if (!r || !r->body.n || selector.n!=(int)sizeof prefix+id.n || selector.s[selector.n-1]!=']' ||
        memcmp(selector.s,prefix,sizeof prefix-1) || memcmp(selector.s+sizeof prefix-1,id.s,id.n)) return;
    if (r->ready) r->invalid=TRUE;
    r->ready=TRUE;
}
/* Record the location of each completed React server-rendered segment.
   The second pass compares source addresses only: an earlier id string
   may already have been decommitted by the streaming parser. */
static void stream_comment(Stream *stream,const char *lt,const char *after) {
    int n=(int)(after-lt);
    if (n==9 && !memcmp(lt,"<!--/$-->",9)) {
        for (int i=0;i<stream->count;i++) {
            Segment *s=stream->items+i;
            if (!s->resume && s->level==stream->level) s->resume=after;
        }
        if (stream->level) stream->level--;
    } else if ((n==8 && !memcmp(lt,"<!--$-->",8)) || (n==9 &&
               (!memcmp(lt,"<!--$?-->",9) || !memcmp(lt,"<!--$!-->",9)))) {
        stream->level++;
        if (lt[5]=='?') stream->marker=after;
    }
}
static Segment *segment(Stream *stream,Slice key) {
    for (int i=0;i<stream->count;i++) {
        Segment *s=stream->items+i;
        if (key.n==s->key.n && !memcmp(key.s+2,s->key.s+2,key.n-2)) return s;
    }
    return NULL;
}
static void stream_outlet(Stream *stream,const char *lt,const char *args,const char *last,const char *end) {
    Slice key={0};
    if (end-last<12 || memcmp(last+1,"</template>",11) || !read_attrs(args,last,NULL,"id",&key) ||
        key.n<3 || key.n>10 || key.s[1]!=':' ||
        (key.s[0]=='B' ? stream->marker!=lt : key.s[0]!='P' || !stream->current)) return;
    for (int i=2;i<key.n;i++) if (!(key.s[i]>='0' && key.s[i]<='9') && !(key.s[i]>='a' && key.s[i]<='f')) return;
    Segment *s=segment(stream,key);
    if (s) s->invalid=TRUE;
    else if (stream->count<(int)ARRAYSIZE(stream->items)) {
        s=stream->items+stream->count++;
        *s=(Segment){.outlet=lt,.key=key,.level=stream->level,.resume=key.s[0]=='P'?last+12:NULL};
    }
}
static void stream_div(Stream *stream,const char *lt,const char *args,const char *last,BOOL closing) {
    BOOL payload=!closing && last-args>=16 && last-args<=23 && !memcmp(args," hidden id=\"S:",14) && last[-1]=='"';
    if (stream->current) {
        if (payload) stream->current->invalid=TRUE;
        if (!closing) stream->divs++;
        else if (!--stream->divs) {
            Segment *s=stream->current;
            s->body.n=(int)(lt-s->body.s);
            s->after=last+1;
            if (s->body.n>768*1024 || args!=last) s->invalid=TRUE;
            stream->current=NULL;
        }
    } else if (payload) {
        Segment *s=segment(stream,(Slice){args+12,(int)(last-args)-13});
        if (!s) return;
        if (s->body.s || !s->resume || s->resume>lt) { s->invalid=TRUE; return; }
        s->wrapper=lt; s->body.s=last+1;
        stream->current=s; stream->divs=1;
    }
}
static void stream_complete(Stream *stream,const char *code,const char *end) {
    /* Match only a complete, literal $RC or $RS instruction. The first
       call can be prefixed by React's helper definition. No eval. */
    if (stream->current || end-code<16 || end-code>4096 || end[-1]!=')') return;
    for (int i=0;i<stream->count;i++) {
        Segment *s=stream->items+i;
        if (!s->body.s || s==stream->current || s->invalid) continue;
        int n=s->key.n-2;
        if (end-code<14+2*n) continue;
        const char *call=end-14-2*n;
        BOOL boundary=s->key.s[0]=='B';
        if (call!=code && (call-code<4 || call[-1]!=';' ||
            (boundary ? memcmp(code,"$RB=",4) && memcmp(code,"$RC=",4) : memcmp(code,"$RS=",4)))) continue;
        if (!memcmp(call,boundary?"$RC(\"B:":"$RS(\"S:",7) && !memcmp(call+7,s->key.s+2,n) &&
            !memcmp(call+7+n,boundary?"\",\"S:":"\",\"P:",5) && !memcmp(call+12+n,s->key.s+2,n) && end[-2]=='"') {
            if (s->ready) s->invalid=TRUE;
            s->ready=TRUE;
        }
    }
}
static void scan_html(Parser *p,const char *s,int len,BOOL collect);
static BOOL project_html(Parser *p,Slice body,Stream *stream) {
    Frame *slot=p->stack+p->depth;
    if (p->projection_depth>=8 || slot->style.hidden || slot->form || slot->media<0) return FALSE;
    /* An isolated stack prevents a stray end tag from closing an outer
       element. Only the parent advances the streaming input cursor. */
    Parser *q=VirtualAlloc(NULL,sizeof *q,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE);
    if (!q) return FALSE;
    q->projecting=TRUE; q->cp=p->cp; q->origin=p->origin; q->d=p->d; q->width=p->width;
    q->stream=stream; q->projection_depth=p->projection_depth+1;
    if (stream) { q->sheet=p->sheet; q->pinterest=p->pinterest; }
    q->stack[0].style=slot->style; q->stack[0].left=slot->left; q->stack[0].right=slot->right;
    memcpy(q->occupied,p->occupied,sizeof p->occupied);
    gap(p,6);
    scan_html(q,body.s,body.n,FALSE);
    while (q->depth) pop(q);
    memcpy(p->occupied,q->occupied,sizeof p->occupied);
    VirtualFree(q,0,MEM_RELEASE);
    gap(p,6);
    return TRUE;
}
static void project_chunk(Parser *p,const char *lt) {
    Frame *slot=p->stack+p->depth;
    if (!p->depth || slot->style.hidden || slot->form || strcmp(slot->tag,"suspense-placeholder")) return;
    for (int i=0;i<p->nchunks;i++) {
        Replacement *r=p->chunks+i;
        if (r->placeholder!=lt || !r->ready || r->invalid) continue;
        if (project_html(p,r->body,NULL)) slot->style.hidden=TRUE;
        return;
    }
}
static void scan_html(Parser *p,const char *s,int len,BOOL collect) {
    Doc *d=p->d;
    const char *end=s+len;
    int templates=0;
    Replacement *pending=NULL;
    BOOL deferred=FALSE;
    while (s<end && (!d || !d->limited)) {
        advance_input(p,s);
        BOOL render=!collect && !templates;
        const char *lt=memchr(s,'<',(size_t)(end-s));
        if (!lt) { if (render) text(p,s,(int)(end-s),TRUE); break; }
        if (render && lt>s) text(p,s,(int)(lt-s),TRUE);
        s=lt+1;
        if (end-s>=3 && !memcmp(s,"!--",3)) {
            s=comment_end(lt,end);
            if (collect && !templates && p->stream) stream_comment(p->stream,lt,s);
            continue;
        }
        if (s<end && (*s=='!'||*s=='?')) {
            s=tag_end(s,end);
            if (s<end) s++;
            continue;
        }
        BOOL closing=s<end && *s=='/';
        if (closing) s++;
        if (s>=end || !alpha(*s)) { if (render) text(p,lt,(int)(s-lt),TRUE); continue; }
        char tag[32]={0}; int n=0;
        while (s<end && !space(*s) && *s!='>' && *s!='/') {
            if (n<31) tag[n++]=(*s>='A'&&*s<='Z')?*s+32:*s;
            s++;
        }
        const char *last=tag_end(s,end);
        if (last==end) break;
        if (collect && !templates && p->stream && p->stream->count && IS("div"))
            stream_div(p->stream,lt,s,last,closing);
        if (render && p->stream && p->stream->count && !closing && IS("div") && last-s>=16 && s[1]=='h') {
            /* Do not parse the same payload again in its hidden source
               location. In particular, a nested base cannot change later URLs. */
            for (int i=0;i<p->stream->count;i++) {
                Segment *item=p->stream->items+i;
                if (item->wrapper==lt && item->after && item->after<=end) { s=item->after; break; }
            }
            if (s>last) continue;
        }
        if (collect && d && !closing && !templates && !p->snapshot && !p->stream->current) {
            if (IS("suspense-placeholder")) placeholder(p,lt,s,last);
            else if (IS("suspense-replace")) replace_target(p,s,last);
        }
        if (IS("template")) {
            if (render && !closing && p->stream) {
                const char *resume=NULL;
                for (int i=0;i<p->stream->count;i++) {
                    Segment *item=p->stream->items+i;
                    if (item->outlet==lt && item->ready && !item->invalid && item->resume && item->resume<=end &&
                        project_html(p,item->body,p->stream)) { resume=item->resume; break; }
                }
                if (resume) { s=resume; continue; }
            }
            if (collect && !closing && !templates) {
                p->shadow_budget=128;
                if (p->stream) stream_outlet(p->stream,lt,s,last,end);
                Slice key={0};
                if (p->nchunks && read_attrs(s,last,NULL,"for",&key) && (pending=replacement(p,key))) {
                    if (pending->body.s) pending->invalid=TRUE;
                    pending->body.s=last+1;
                }
            } else if (collect && closing && templates==1 && pending) {
                int bytes=(int)(lt-pending->body.s);
                if (bytes>0 && bytes<=768*1024) pending->body.n=bytes;
                else pending->invalid=TRUE;
                pending=NULL;
            }
            /* The second batch inside a projected comment tree contains
               delivered replies. Action menus and every other template stay inert. */
            if (p->projecting && !templates) {
                Slice key={0};
                if (closing && deferred) { deferred=FALSE; s=last+1; continue; }
                if (!closing && !deferred && p->stack[p->depth].comment_tree &&
                    read_attrs(s,last,NULL,"id",&key) && eq(key,"deferred-comments")) {
                    deferred=TRUE; s=last+1; continue;
                }
            }
            if (!closing) templates++;
            else if (templates) templates--;
        } else if (closing) { if (render) close_tag(p,tag); }
        else if (raw_tag(tag)) {
            if (render && IS("textarea") && p->stack[p->depth].form && !p->stack[p->depth].disabled) {
                Attr a={0};
                attributes(s,last,&a);
                if (!a.disabled) p->stack[p->stack[p->depth].form].blocked=TRUE;
            }
            const char *content=last+1,*at=raw_close(content,end,tag,n);
            if (at==end) break;
            if (collect && p->stream && p->stream->count && !templates && IS("script")) {
                Attr script={0}; attributes(s,last,&script);
                if (!script.src.s && (!script.type.n || eq(script.type,"text/javascript") || eq(script.type,"application/javascript")))
                    stream_complete(p->stream,content,at);
            }
            if (render && p->snapshot && IS("textarea") && !p->stack[p->depth].form) {
                Attr a={0}; attributes(s,last,&a);
                a.value=(Slice){content,(int)(at-content)};
                if (a.editor.n) open_tag(p,tag,a,TRUE,NULL);
            } else if (collect && d && !templates && IS("script") && !p->source_rows.n && p->cp==CP_UTF8 &&
                       (!p->stream || !p->stream->current)) {
                Slice type={0},target={0};
                if (read_attrs(s,last,NULL,"type",&type) && eq(type,"application/json") &&
                    read_attrs(s,last,NULL,"data-target",&target) && eq(target,"react-app.embeddedData"))
                    source_data(p,content,at);
            } else if (collect && d && !templates && IS("style") && (!p->stream || !p->stream->current)) {
                Attr a={0};
                attributes(s,last,&a);
                /* Pinterest's positioning sheet initially hides every tile,
                   then places just the first row with container queries.
                   The native grid lays out the complete delivered list. */
                Slice name={0};
                BOOL positioning=p->pinterest && read_attrs(s,last,NULL,"data-test-id",&name) && eq(name,"masonry-ssr-styles");
                if (!positioning && (!a.type.n || eq(a.type,"text/css")) && css_screen(a.media.s,a.media.n,p->width))
                    css_add(&p->sheet,content,(int)(at-content),FALSE,p->width);
            } else if (render && !p->projecting && IS("title") && !d->title[0] &&
                       (!p->stack[p->depth].style.hidden || !strcmp(p->stack[p->depth].tag,"head"))) {
                decode_text(p->cp,content,(int)min(at-content,512),d->title,240);
            }
            last=tag_end(at+n+2,end);
            if (last==end) break;
        } else if (render) {
            Attr a={0};
            attributes(s,last,&a);
            BOOL self=last>s && last[-1]=='/';
            if (p->projecting) {
                if (IS("meta") || IS("base") || IS("link") || IS("input") || (!p->stream && IS("img")) || IS("source")) {
                    s=last+1; continue;
                }
                if (IS("form") || IS("button") || IS("video") || IS("audio") || IS("object")) a.hidden=TRUE;
                a.clickable=FALSE; a.editor=a.target=a.id=a.name=(Slice){0};
                if (!IS("img")) a.src=(Slice){0};
                if (!p->stream || (!eq(a.role,"list") && !eq(a.role,"listitem"))) a.role=(Slice){0};
                if (IS("main")) { s=last+1; continue; }
                if (IS("a") && a.href.n) {
                    WCHAR ref[URL_CAP],url[URL_CAP];
                    if (a.href.n>=URL_CAP || !decode_text(p->cp,a.href.s,a.href.n,ref,URL_CAP) ||
                        !url_join(d->base,ref,url) || !url_valid(url)) a.href=(Slice){0};
                }
            }
            if (p->source_rows.n && p->source_line>0 && IS("div") && component(a.cls,"viewRemainderLink") &&
                !p->stack[p->depth].style.hidden) source_tail(p);
            open_tag(p,tag,a,self,NULL);
            if (!self && p->nchunks && IS("suspense-placeholder")) project_chunk(p,lt);
            if (p->shadow_budget && !self && p->depth && p->depth+2*SHADOW_DEPTH<128 && s-lt==n+1 &&
                IS(p->stack[p->depth].tag) && !p->stack[p->depth].style.hidden && !p->stack[p->depth].form) {
                BOOL live=p->snapshot && a.live_root;
                int budget=live?LIVE_BYTES:SHADOW_BYTES;
                const char *at=last+1,*limit=at+min(end-at,budget);
                while (limit-at>=4 && !memcmp(at,"<!--",4)) at=comment_end(at,limit);
                const char *start=at;
                while (at<limit && space(*at)) at++;
                if (limit-at>9 && !_strnicmp(at,"<template",9) && space(at[9]) && !memchr(lt,0,s-lt)) {
                    const char *after=shadow_root(p,start,limit,tag,at,live);
                    if (after) { s=after; continue; }
                }
            }
        }
        s=last+1;
    }
}

/* The VM's HTML snapshot intentionally omits scripts, ordinary templates
   and comments. Confirm completion with the same scanner before dispatching
   such a document to the native compositor. No render tree or CSS pass. */
const char *document_stream(const char *bytes,int len) {
    Stream stream={0};
    Parser *p=VirtualAlloc(NULL,sizeof *p,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE);
    if (!p) return NULL;
    p->stream=&stream;
    scan_html(p,bytes,len,TRUE);
    VirtualFree(p,0,MEM_RELEASE);
    const char *start=NULL;
    BOOL complete=FALSE;
    for (int i=0;i<stream.count;i++) {
        Segment *s=stream.items+i;
        if (s->wrapper && (!start || s->wrapper<start)) start=s->wrapper;
        if (s->ready && !s->invalid && s->key.s[0]=='B') complete=TRUE;
    }
    return complete?start:NULL;
}

/* Resolve explicit labels once their controls exist, including forward
   references. The label list is discarded before layout and compression. */
static void link_labels(Parser *p) {
    Doc *d=p->d;
    WCHAR id[URL_CAP],scratch[URL_CAP];
    for (int i=0;i<p->nlabels;i++) {
        Label l=p->labels[i];
        const WCHAR *target=doc_string(d,l.id,id);
        for (int j=0;j<d->ncontrols;j++) {
            Control *c=d->controls+j;
            if (!c->id || wcscmp(target,doc_string(d,c->id,scratch))) continue;
            if (!c->disabled) for (int k=l.first;k<l.end && k<d->nn;k++) {
                Node *n=d->nodes+k;
                if (!n->link && (n->kind==TEXT_RUN || n->kind==PICTURE)) n->link=c->link;
            }
            break;
        }
    }
    free(p->labels);
}

/* Empty application shells can still supply a useful title and description.
   Do this after the last pop so hidden styles and links cannot leak out. */
static void finish_html(Parser *p) {
    Doc *d=p->d;
    if (d->limited) return;
    BOOL empty=!d->np;
    for (int i=0;empty && i<d->nn;i++)
        if (d->nodes[i].kind==TEXT_RUN || d->nodes[i].kind==FIELD || d->nodes[i].kind==CHECK_BOX ||
            d->nodes[i].kind==COLOR_BOX) empty=FALSE;
    Frame f=p->stack[0];
    d->verification=d->verification && empty && !p->noscript_link;
    if (empty) {
        d->empty_shell=!p->noscript_link;
        d->main_at=0;
        if (*d->title) {
            f.style.format=STRONG|TITLE;
            emit(p,&f,d->title,lstrlenW(d->title));
            f.style.format=0;
            gap(p,10);
        }
        if (d->verification) {
            static const WCHAR message[]=L"The site requires browser verification. No interactive control was rendered.";
            emit(p,&f,message,ARRAYSIZE(message)-1);
        } else if (*p->description && wcscmp(d->title,p->description))
            emit(p,&f,p->description,lstrlenW(p->description));
        else if (!p->noscript_link) {
            static const WCHAR message[]=L"This page has no displayable content.";
            emit(p,&f,message,ARRAYSIZE(message)-1);
        }
    }
    if (p->noscript_link) {
        static const WCHAR label[]=L"Open without JavaScript";
        f.link=p->noscript_link;
        gap(p,8);
        emit(p,&f,label,ARRAYSIZE(label)-1);
    }
}

static Doc *parse_document(const char *s,int len,UINT cp,const WCHAR *base,BOOL plain,const char *external,int extlen,BOOL owned,int width,BOOL snapshot) {
    Doc *d=new_doc(base);
    if (!d) return NULL;
    /* Demand-zero memory touches only the frame depth actually visited and
       releases those pages when this parse finishes, even on a long-lived worker. */
    Parser *p=VirtualAlloc(NULL,sizeof *p,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE);
    if (!p) { doc_free(d); return NULL; }
    p->d=d; p->cp=cp; p->plain=plain; p->origin=base; p->width=width; p->snapshot=snapshot;
    static const WCHAR lite[]=L"https://lite.duckduckgo.com/lite/";
    p->duck_results=!_wcsnicmp(base,lite,ARRAYSIZE(lite)-1);
    p->github=!_wcsnicmp(base,L"https://github.com/",19);
    if (!_wcsnicmp(base,L"https://",8)) {
        const WCHAR *host=base+8,*dot=host+wcsspn(host,L"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ");
        p->pinterest=(dot-host==2 || (dot-host==3 && !_wcsnicmp(host,L"www",3))) &&
                     !_wcsnicmp(dot,L".pinterest.com/",15);
    }
    p->stack[0].style.paint=d->paints[0];
    if (plain) {
        p->stack[0].style.format=MONO|PREFORMAT;
        text(p,s,len,FALSE);
        VirtualFree(p,0,MEM_RELEASE);
        return d;
    }
    css_add(&p->sheet,external,extlen,TRUE,width);
    Stream stream={0};
    if (!snapshot) p->stream=&stream;
    scan_html(p,s,len,TRUE); /* Late style blocks also apply to preceding elements. */
    if (owned && len>=256*1024) {
        SYSTEM_INFO info;
        GetSystemInfo(&info);
        p->page_size=(int)info.dwPageSize;
        p->pins=calloc(1,1+len/p->page_size);
        if (p->pins) {
            css_pin(p->sheet,s,len,p->pins,p->page_size);
            if (p->source_rows.n) {
                int begin=(int)(p->source_rows.s-s);
                for (int i=begin/p->page_size;i<=(begin+p->source_rows.n-1)/p->page_size;i++) p->pins[i]=1;
            }
            p->owned=s;
        }
    }
    scan_html(p,s,len,FALSE);
    css_free(p->sheet);
    while (p->depth) pop(p);
    if (p->labels) link_labels(p);
    for (WCHAR *q=d->title;*q;q++) if (*q<32 || (*q>=0x202a && *q<=0x202e)) *q=' ';
    finish_html(p);
    if (p->pinterest && !d->verification && !d->np && !d->ncontrols && !wcscmp(wcschr(base+8,L'/'),L"/")) {
        WCHAR explore[URL_CAP];
        if (url_join(base,L"/ideas/",explore)) doc_line(d,L"Explore Pinterest ideas",STRONG,explore);
    }
    free(p->pins);
    VirtualFree(p,0,MEM_RELEASE);
    return d;
}

Doc *document(const char *s,int len,UINT cp,const WCHAR *base,BOOL plain) {
    return parse_document(s,len,cp,base,plain,NULL,0,FALSE,0,FALSE);
}
Doc *document_css(const char *s,int len,UINT cp,const WCHAR *base,const char *external,int extlen) {
    return parse_document(s,len,cp,base,FALSE,external,extlen,FALSE,0,FALSE);
}
Doc *document_owned(const char *s,int len,UINT cp,const WCHAR *base,const char *external,int extlen) {
    return parse_document(s,len,cp,base,FALSE,external,extlen,TRUE,0,FALSE);
}
Doc *document_view(const char *s,int len,UINT cp,const WCHAR *base,const char *external,int extlen,BOOL owned,int width) {
    return parse_document(s,len,cp,base,FALSE,external,extlen,owned,width,FALSE);
}
Doc *document_snapshot(const char *s,int len,const WCHAR *base,const char *external,int extlen,int width) {
    return parse_document(s,len,CP_UTF8,base,FALSE,external,extlen,FALSE,width,TRUE);
}

int doc_anchor(const Doc *d, const WCHAR *id) {
    WCHAR scratch[URL_CAP];
    int line=0,alias=-1;
    if (*id=='L') for (int i=1;id[i];i++) {
        if (id[i]<'0' || id[i]>'9' || i>6) { line=0; break; }
        line=line*10+id[i]-'0';
    }
    for (int i=0;i<d->nn;i++) {
        const Node *n=doc_node(d,i);
        if (n->kind!=ANCHOR) continue;
        if (n->text && !wcscmp(id,doc_string(d,n->text,scratch))) return n->y;
        if (line && n->value==line && alias<0) alias=n->y;
    }
    return alias;
}
int doc_find_range(const Doc *d,const WCHAR *query,int after,int step,int *last) {
    WCHAR scratch[URL_CAP];
    int len=lstrlenW(query);
    *last=-1;
    if (!len) return -1;
    for (int j=0;j<d->nn;j++) {
        after=(after+step+d->nn)%d->nn;
        const Node *n=doc_node(d,after);
        if (n->kind!=TEXT_RUN) continue;
        int count=n->count;
        const WCHAR *s=doc_string(d,n->text,scratch);
        if (*s==' ' && len<count) { s++; count--; }
        if (count>=len && FindNLSStringEx(LOCALE_NAME_USER_DEFAULT,FIND_FROMSTART|NORM_IGNORECASE,
                                         s,-1,query,len,NULL,NULL,NULL,0)>=0) {
            *last=after; return after;
        }
        /* A styled number, link or emphasis may split an otherwise continuous
           phrase. Keep only the possible suffix and prefix, never a page copy. */
        if (len<2 || len>160) continue;
        WCHAR joined[320];
        int left=min(len-1,count),used=left;
        wmemcpy(joined,s+count-left,left);
        for (int i=after+1;i<d->nn && i<=after+32 && used<left+len-1;i++) {
            const Node *next=doc_node(d,i);
            if (next->kind==ANCHOR) continue;
            if (next->kind!=TEXT_RUN) break;
            int add=min((int)next->count,left+len-1-used);
            wmemcpy(joined+used,doc_string(d,next->text,scratch),add);
            used+=add;
            if (used>=len && FindNLSStringEx(LOCALE_NAME_USER_DEFAULT,FIND_FROMSTART|NORM_IGNORECASE,
                                            joined,used,query,len,NULL,NULL,NULL,0)>=0) {
                *last=i; return after;
            }
        }
    }
    return -1;
}
int doc_find(const Doc *d,const WCHAR *query,int after,int step) {
    int last;
    return doc_find_range(d,query,after,step,&last);
}
