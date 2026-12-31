#include "css.h"
#include <stddef.h>
#include <string.h>

/* Leave room for embedded styles even after a large external bundle. Only
   matching terminal tags, classes and IDs visit a bucket. No DOM is retained. */
enum { RULES=2048, ATOMS=6144, BUCKETS=512, TERMS=12, BUDGET=4000000,
       SWATCHES=512, NAME_BYTES=12288 };
enum Property { COLOR, BACK, WEIGHT, SLANT, LINE, FONT_SIZE, DISPLAY, VISIBILITY,
                TOP, RIGHT, BOTTOM, LEFT, WIDTH, HEIGHT, MARKER, PAD_RIGHT, PAD_LEFT, PAD_BOTTOM,
                OPACITY, POINTER_EVENTS, POSITION, CONTENT, PROPS };
_Static_assert(PROPS<=32,"declaration mask");
enum { HOVER_RULE=0x4000, ICON_RULE=0x8000 };
typedef struct { unsigned mask, important; int v[PROPS]; } Decl;
typedef struct { const char *s; unsigned short len; char kind, relation; } Atom;
typedef struct { unsigned short next, last, decl, specificity; } Selector;
typedef struct { unsigned short next, offset:15, important:1; int value; } Swatch;
struct Css {
    Css *document; /* Borrow only the top-level custom property palette. */
    int nr,na,nd,embedded,budget;
    int rule_bytes,atom_bytes,decl_bytes;
    int colors,used,color_bytes,name_bytes;
    unsigned short palette[256];
    unsigned short head[BUCKETS];
    Selector rules[RULES+1];
    Atom atoms[ATOMS];
    Decl declarations[RULES];
    Swatch swatches[SWATCHES];
    char names[NAME_BYTES];
};
typedef struct { unsigned rank[PROPS], reveal; int v[PROPS]; } Cascade;

static int blank(char c) { return c==' ' || (c>='\t' && c<='\r'); }
static int digit(char c) { return c>='0' && c<='9'; }
static char lower(char c) { return c>='A' && c<='Z'?c+32:c; }
static int ident(char c) {
    return (lower(c)>='a' && lower(c)<='z') || digit(c) || c=='-' || c=='_' || (unsigned char)c>=128;
}
static const char *skip(const char *s,const char *end) {
    for (;;) {
        while (s<end && blank(*s)) s++;
        if (end-s<2 || s[0]!='/' || s[1]!='*') return s;
        s+=2;
        while (end-s>=2 && (s[0]!='*' || s[1]!='/')) s++;
        if (end-s<2) return end;
        s+=2;
    }
}
/* Ignore delimiters inside strings, comments, functions and nested blocks. */
static const char *scan(const char *s,const char *end,const char *stops) {
    int depth=0;
    char quote=0;
    while (s<end) {
        char c=*s;
        if (c=='\\' && end-s>1) { s+=2; continue; }
        if (quote) { if (c==quote) quote=0; }
        else if (c=='\'' || c=='"') quote=c;
        else if (c=='/' && end-s>1 && s[1]=='*') { s=skip(s,end); continue; }
        else if (!depth && c && strchr(stops,c)) break;
        else if (c=='(' || c=='[' || c=='{') depth++;
        else if (depth && (c==')' || c==']' || c=='}')) depth--;
        s++;
    }
    return s;
}
static char *trim(char *s) {
    while (blank(*s)) s++;
    int n=(int)strlen(s);
    while (n && blank(s[n-1])) s[--n]=0;
    return s;
}

/* Keep custom property names case-sensitive even inside var(). */
static void normalize(char *s) {
    while (*s) {
        if (s[0]=='-' && s[1]=='-') { while (ident(*s)) s++; }
        else { *s=lower(*s); s++; }
    }
}

static int color(const char *s) {
    static const struct { const char *name; int rgb; } names[]={
        {"black",0},{"white",0xffffff},{"red",0xff0000},{"green",0x008000},{"blue",0x0000ff},
        {"gray",0x808080},{"grey",0x808080},{"silver",0xc0c0c0},{"maroon",0x800000},
        {"purple",0x800080},{"yellow",0xffff00},{"orange",0xffa500},{"teal",0x008080},
        {"navy",0x000080},{"lime",0x00ff00},{"olive",0x808000},{"aqua",0x00ffff},
        {"cyan",0x00ffff},{"pink",0xffc0cb},{"fuchsia",0xff00ff},{"magenta",0xff00ff},
        {"brown",0xa52a2a},{"gold",0xffd700},{"rebeccapurple",0x663399}
    };
    int v=0;
    if (*s=='#') {
        int n=(int)strlen(++s);
        if (n!=3 && n!=6) return -1;
        for (;*s;s++) {
            int d=digit(*s)?*s-'0':(*s>='a' && *s<='f')?*s-'a'+10:-1;
            if (d<0) return -1;
            v=n==3?v*256+d*17:v*16+d;
        }
    } else if (!strncmp(s,"rgb(",4) || !strncmp(s,"rgba(",5)) {
        int alpha=s[3]=='a';
        s+=4+alpha;
        for (int i=0;i<3;i++) {
            while (blank(*s)) s++;
            if (!digit(*s)) return -1;
            int part=0;
            while (digit(*s)) { part=part*10+*s++-'0'; if (part>255) return -1; }
            v=v*256+part;
            while (blank(*s)) s++;
            if (*s++!=(i==2 && !alpha?')':',')) return -1;
        }
        if (alpha) {
            while (blank(*s)) s++;
            if (*s!='0' && *s!='1' && *s!='.') return -1;
            int opacity=*s=='1'?100:0;
            if (*s!='.') s++;
            if (*s=='.') {
                s++;
                if (!digit(*s)) return -1;
                int place=10;
                while (digit(*s)) { opacity+=(*s++-'0')*place; place/=10; }
            }
            while (blank(*s)) s++;
            if (*s!=')' || s[1] || opacity>100) return -1;
            /* Reserve the high byte for transparency until the actual
               inherited surface is known. Negative values are palette IDs. */
            return opacity ? (int)RGB(v>>16,v>>8,v)|((100-opacity)<<24) : -2;
        }
        if (*s) return -1;
    } else {
        size_t i=0;
        while (i<ARRAYSIZE(names) && strcmp(s,names[i].name)) i++;
        if (i==ARRAYSIZE(names)) return -1;
        v=names[i].rgb;
    }
    return RGB(v>>16,v>>8,v);
}

static COLORREF composite(int value,COLORREF surface) {
    int t=value>>24;
    if (!t) return (COLORREF)value;
    if (surface==CLR_INVALID) surface=RGB(255,255,255);
    int a=100-t;
    return RGB((GetRValue(value)*a+GetRValue(surface)*t+50)/100,
               (GetGValue(value)*a+GetGValue(surface)*t+50)/100,
               (GetBValue(value)*a+GetBValue(surface)*t+50)/100);
}

/* Lengths are pixels or a tagged ratio (thousandths of the element font).
   Unresolved image percentages must not replace the HTML intrinsic hints. */
enum { EM_UNIT=1000000, INHERITED=-2 };
static int length(const char *s,int key) {
    if (key==FONT_SIZE) {
        if (!strcmp(s,"small")) return 13;
        if (!strcmp(s,"medium")) return 17;
        if (!strcmp(s,"large")) return 20;
        if (!strcmp(s,"x-large")) return 24;
        if (!strcmp(s,"xx-large")) return 32;
        if (!strcmp(s,"smaller")) return EM_UNIT+830;
        if (!strcmp(s,"larger")) return EM_UNIT+1200;
    } else if (!strcmp(s,"auto")) return 0;
    if (!digit(*s) && !(*s=='.' && digit(s[1]))) return -1;
    int n=0;
    while (digit(*s)) { n=n*10+*s++-'0'; if (n>16384) return -1; }
    n*=1000;
    if (*s=='.') {
        int place=100;
        s++;
        while (digit(*s)) { n+=(*s++-'0')*place; place/=10; }
    }
    if (key==PAD_BOTTOM && !strcmp(s,"%")) return n>=12500 && n<=400000?(n+50)/100:0;
    if (!strcmp(s,"px") || (!*s && !n)) return (n+500)/1000;
    if (!strcmp(s,"pt")) return (n+375)/750;
    if (!strcmp(s,"em")) return EM_UNIT+n;
    if (!strcmp(s,"rem")) return (17*n+500)/1000;
    if (key==FONT_SIZE && !strcmp(s,"%")) return EM_UNIT+n/100;
    return -1;
}
static int pixels(int n,int size) {
    return n<EM_UNIT?n:((n-EM_UNIT)*size+500)/1000;
}

/* External rules may refer to a palette in a later <style>. Intern only
   color names and numeric values, so no additional HTML pages stay pinned.
   Indices start at one; values below INHERITED refer to a palette entry. */
static int swatch(Css *c,const char *name,int create) {
    if (!c || name[0]!='-' || name[1]!='-' || !name[2]) return 0;
    unsigned hash=0;
    int n=0;
    while (ident(name[n])) { hash=hash*33+(unsigned char)name[n]; n++; }
    if (name[n] || n>128) return 0;
    unsigned short *head=c->palette+(hash%ARRAYSIZE(c->palette));
    for (int i=*head;i;i=c->swatches[i-1].next)
        if (!strcmp(c->names+c->swatches[i-1].offset-1,name)) return i;
    if (!create || !doc_grow(c->swatches,&c->color_bytes,(c->colors+1)*sizeof(Swatch),sizeof c->swatches) ||
        !doc_grow(c->names,&c->name_bytes,c->used+n+1,sizeof c->names)) return 0;
    memcpy(c->names+c->used,name,n+1);
    c->swatches[c->colors]=(Swatch){.next=*head,.offset=c->used+1,.value=-1};
    c->used+=n+1;
    return *head=++c->colors;
}
static int resolve(const Css *c,int value) {
    int fallback=-1;
    for (int i=0;value<INHERITED && i<8;i++) {
        const Swatch *entry=c->swatches+(INHERITED-value)-1;
        if (!entry->offset) { /* Anonymous entry for var(--name, literal). */
            fallback=entry->value;
            value=INHERITED-entry->next;
        } else {
            value=entry->value;
            if (value==-1 && c->document) {
                int slot=swatch(c->document,c->names+entry->offset-1,0);
                if (slot) { c=c->document; value=INHERITED-slot; }
            }
        }
    }
    return value<INHERITED || value==-1?fallback:value;
}
static int pigment(Css *c,char *s,int compile) {
    if (!strcmp(s,"transparent")) return INHERITED;
    if (strncmp(s,"var(",4)) return color(s);
    char *close=strrchr(s+4,')');
    if (!close || close[1]) return -1;
    *close=0;
    char *comma=strchr(s+4,',');
    int fallback=-1;
    if (comma) { *comma=0; fallback=color(trim(comma+1)); }
    char *name=trim(s+4);
    int slot=swatch(c,name,compile);
    if (!slot && !compile && c && c->document) {
        c=c->document; slot=swatch(c,name,0);
    }
    if (!slot) return fallback;
    if (!compile) {
        int value=resolve(c,INHERITED-slot);
        return value==-1?fallback:value;
    }
    if (fallback!=-1 && doc_grow(c->swatches,&c->color_bytes,(c->colors+1)*sizeof(Swatch),sizeof c->swatches)) {
        c->swatches[c->colors]=(Swatch){.next=slot,.value=fallback};
        slot=++c->colors;
    }
    return INHERITED-slot;
}

/* For striped status indicators use the first color stop as a solid fill.
   Keep var() symbolic so later palette definitions still take effect. */
static int stripe(Css *c,char *s,int compile) {
    const char prefix[]="repeating-linear-gradient(";
    if (strncmp(s,prefix,sizeof prefix-1)) return -1;
    char *end=s+strlen(s)-1;
    if (*end!=')') return -1;
    s=(char *)skip(s+sizeof prefix-1,end);
    for (int i=0;i<2 && s<end;i++) {
        char *comma=(char *)scan(s,end,",");
        char *token=(char *)scan(s,comma," \t\r\n\f");
        *token=0;
        int value=pigment(c,s,compile);
        if (value!=-1 || comma==end) return value;
        s=(char *)skip(comma+1,end);
    }
    return -1;
}
/* Extract a backing color without loading any image. */
static int background(Css *c,char *s,int compile) {
    if (!strcmp(s,"none")) return INHERITED;
    char *end=s+strlen(s);
    while (s<end) {
        char *next=(char *)scan(s,end," \t\r\n\f");
        if (next<end) *next++=0;
        int value=*s=='r' && !strncmp(s,"repeating-",10)?stripe(c,s,compile):pigment(c,s,compile);
        if (value!=-1) return value;
        s=(char *)skip(next,end);
    }
    return -1;
}
static void put(Decl *d,int key,int value,int important) {
    unsigned bit=1u<<key;
    if (value==-1 || (!important && (d->important&bit))) return;
    d->mask|=bit;
    if (important) d->important|=bit;
    d->v[key]=value;
}
static int weight(const char *s) {
    if (!strcmp(s,"bold") || !strcmp(s,"bolder")) return 1;
    if (!strcmp(s,"normal") || !strcmp(s,"lighter")) return 0;
    if (s[0]>='1' && s[0]<='9' && !strcmp(s+1,"00")) return s[0]>='6';
    return -1;
}
/* [style weight] size[/line-height] family. Only commit a complete shorthand. */
static void font(Decl *d,char *s,int important) {
    int bold=0,italic=0,size=-1;
    if (!strcmp(s,"inherit")) bold=italic=size=INHERITED;
    else {
        while (*s) {
            char *word=s;
            while (*s && !blank(*s) && *s!='/') s++;
            if (!*s) return;
            int slash=*s=='/';
            *s++=0;
            while (blank(*s)) s++;
            size=length(word,FONT_SIZE);
            if (size>=0) {
                if (slash || *s=='/') {
                    if (!slash) s++;
                    while (blank(*s)) s++;
                    while (*s && !blank(*s)) s++;
                    while (blank(*s)) s++;
                }
                if (!*s) return;
                break;
            }
            if (slash) return;
            if (!strcmp(word,"italic") || !strcmp(word,"oblique")) italic=1;
            else if (strcmp(word,"normal") && strcmp(word,"small-caps")) {
                bold=weight(word);
                if (bold<0) return;
            }
        }
        if (size<0) return;
    }
    put(d,WEIGHT,bold,important);
    put(d,SLANT,italic,important);
    put(d,FONT_SIZE,size,important);
}
enum { INLINE_STYLE, RULE_STYLE, ROOT_STYLE };
static void property(Css *c,Decl *d,char *line,int scope) {
    static const char *const keys[PROPS]={"color","background-color","font-weight","font-style",
        "text-decoration","font-size","display","visibility","margin-top","margin-right",
        "margin-bottom","margin-left","width","height","list-style-type","padding-right","padding-left","padding-bottom",
        "opacity","pointer-events","position","content"};
    char *v=strchr(line,':');
    if (!v) return;
    *v++=0;
    char *name=trim(line),*bang=strchr(v,'!');
    if (bang) {
        if (strcmp(trim(bang+1),"important")) return;
        *bang=0;
    }
    v=trim(v);
    if (name[0]=='-' && name[1]=='-') {
        if (scope==ROOT_STYLE) {
            int value=!strncmp(v,"repeating-",10)?stripe(c,v,1):pigment(c,v,1);
            int slot=swatch(c,name,value!=-1);
            if (slot) {
                Swatch *entry=c->swatches+slot-1;
                if (bang || !entry->important) { entry->value=value; entry->important=bang!=NULL; }
            }
        }
        return;
    }
    if (!strcmp(name,"font")) { font(d,v,bang!=NULL); return; }
    if (!strcmp(name,"margin") || !strcmp(name,"padding")) {
        int padding=*name=='p';
        int a[4],n=0;
        while (*v && n<4) {
            char *start=v;
            while (*v && !blank(*v)) v++;
            if (*v) *v++=0;
            while (blank(*v)) v++;
            if (padding && !strcmp(start,"auto")) return;
            a[n]=length(start,TOP);
            if (a[n++]<0) return;
        }
        if (!n || *v) return;
        if (padding) {
            put(d,PAD_RIGHT,a[n>1?1:0],bang!=NULL);
            put(d,PAD_LEFT,a[n==4?3:n>1?1:0],bang!=NULL);
            put(d,PAD_BOTTOM,0,bang!=NULL);
        } else for (int i=0;i<4;i++) put(d,TOP+i,a[i<n?i:(i-2)%n],bang!=NULL);
        return;
    }
    int k=0,x=-1;
    if (!strcmp(name,"background")) k=BACK;
    else if (!strcmp(name,"list-style")) k=MARKER;
    else if (!strcmp(name,"text-decoration-line")) k=LINE;
    else while (k<PROPS && strcmp(keys[k],name)) k++;
    if (k==PROPS) return;
    if (k<=FONT_SIZE && !strcmp(v,"inherit")) x=INHERITED;
    else if (k==COLOR || k==BACK) x=!strcmp(name,"background")?background(c,v,scope):pigment(c,v,scope);
    else if (k==WEIGHT) x=weight(v);
    else if (k==SLANT) {
        if (!strcmp(v,"italic") || !strcmp(v,"oblique")) x=1;
        else if (!strcmp(v,"normal")) x=0;
    } else if (k==LINE) {
        if (!strcmp(v,"underline")) x=1;
        else if (!strcmp(v,"none")) x=0;
    } else if (k==DISPLAY) {
        if (!strcmp(v,"none")) x=0;
        else if (!strcmp(v,"inline") || !strcmp(v,"inline-block") || !strcmp(v,"inline-flex") || !strcmp(v,"inline-grid")) x=1;
        else if (!strcmp(v,"block") || !strcmp(v,"list-item") || !strcmp(v,"flex") || !strcmp(v,"grid")) x=2;
    } else if (k==VISIBILITY) {
        if (!strcmp(v,"hidden") || !strcmp(v,"collapse")) x=1;
        else if (!strcmp(v,"visible")) x=0;
    } else if (k==OPACITY) {
        /* Distinguish a zero from any nonzero decimal without rounding. */
        const char *p=v;
        if (*p=='+' || *p=='-') p++;
        if (digit(*p) || (*p=='.' && digit(p[1]))) {
            x=0;
            while (digit(*p)) if (*p++!='0') x=1;
            if (*p=='.' && digit(p[1])) {
                p++;
                while (digit(*p)) if (*p++!='0') x=1;
            }
            if (*p && strcmp(p,"%")) return;
        }
    } else if (k==POINTER_EVENTS) {
        if (!strcmp(v,"none")) x=1;
        else if (!strcmp(v,"auto")) x=0;
    } else if (k==POSITION) {
        if (!strcmp(v,"absolute") || !strcmp(v,"fixed")) x=1;
        else if (!strcmp(v,"static") || !strcmp(v,"relative") || !strcmp(v,"sticky")) x=0;
    } else if (k==MARKER) {
        if (!strcmp(v,"none")) x=1;
        else if (!strcmp(v,"disc") || !strcmp(v,"decimal")) x=0;
    } else if (k==CONTENT) {
        /* Just one printable symbol for otherwise empty icon buttons. */
        int len=(int)strlen(v);
        WCHAR glyph;
        if (len>=3 && len<=5 && (v[0]=='\'' || v[0]=='"') && v[len-1]==v[0] &&
            MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,v+1,len-2,&glyph,1)==1 &&
            glyph>32 && !iswalnum(glyph) && !iswspace(glyph)) x=glyph;
    } else if (k==PAD_BOTTOM) x=strchr(v,'%')?length(v,k):0;
    else if ((k!=PAD_LEFT && k!=PAD_RIGHT) || strcmp(v,"auto")) x=length(v,k);
    put(d,k,x,bang!=NULL);
}
static Decl declarations(Css *c,const char *s,const char *end,int scope) {
    Decl d={0};
    while (s<end) {
        const char *e=scan(s,end,";");
        char buf[256]; int n=0;
        while (s<e && n<255) {
            if (e-s>=2 && s[0]=='/' && s[1]=='*') { s=skip(s,e); buf[n++]=' '; }
            else buf[n++]=*s++;
        }
        buf[n]=0;
        if (s==e) { normalize(buf); property(c,&d,buf,scope); }
        s=e+(e<end);
    }
    return d;
}

static unsigned bucket(char kind,const char *s,int n) {
    unsigned h=(unsigned)kind;
    for (int i=0;i<n;i++) h=h*33+(unsigned char)lower(s[i]);
    return h&(BUCKETS-1);
}
static int root_selector(const char *s,const char *end) {
    s=skip(s,end);
    if (end-s>=4 && !_strnicmp(s,"html",4)) s+=4;
    return end-s>=5 && !_strnicmp(s,":root",5) && skip(s+5,end)==end;
}
/* Only an unconditional :root in the selector list defines a global palette.
   In particular, neither .theme:root nor a dark-mode @media block qualifies. */
static int scope_of(const char *s,const char *end) {
    if (memchr(s,':',end-s)) while (s<end) {
        const char *comma=scan(s,end,",");
        if (root_selector(s,comma)) return ROOT_STYLE;
        s=comma+(comma<end);
    }
    return RULE_STYLE;
}
/* A compound is a group of adjacent atoms; the first stores the relation
   to its left. Reject a whole selector if any part is unsupported. */
static void selector(Css *c,const char *s,const char *end,int limit) {
    int start=c->na,n=0,spec=0,flags=0;
    char rel=0;
    s=skip(s,end);
    if (root_selector(s,end)) {
        spec=*s==':'?15:16; /* Plus the tag counted below. */
        s="html";
        end=s+4;
    }
    while (s<end) {
        if (n==TERMS || start+n>=limit*3) return;
        char kind='t';
        if (*s=='#' || *s=='.' || *s=='*') kind=*s++;
        else if (rel=='+') return;
        const char *name=s;
        if (kind!='*') {
            while (s<end && ident(*s)) s++;
            if (s==name || s-name>128) return;
            spec+=kind=='#'?256:kind=='.'?16:1;
        }
        if (!doc_grow(c->atoms,&c->atom_bytes,(start+n+1)*sizeof(Atom),sizeof c->atoms)) return;
        c->atoms[start+n++]=(Atom){name,(unsigned short)(s-name),kind,rel};
        if (end-s>=7 && !_strnicmp(s,":hover",6) && (blank(s[6]) || s[6]=='>')) {
            flags|=HOVER_RULE; spec+=16; s+=6;
            if (skip(s,end)==end) return;
        } else if (s<end && *s==':') {
            const char *suffix=s+1;
            if (suffix<end && *suffix==':') suffix++;
            int len=end-suffix>=5 && !_strnicmp(suffix,"after",5)?5:
                    end-suffix>=6 && !_strnicmp(suffix,"before",6)?6:0;
            if (!len || flags || skip(suffix+len,end)!=end) return;
            flags=ICON_RULE; s=end;
        }
        const char *next=skip(s,end);
        rel=next>s?' ':'+';
        s=next;
        if (s<end && *s=='>') { rel='>'; s=skip(s+1,end); if (s==end) return; }
    }
    if (!n || !doc_grow(c->rules,&c->rule_bytes,(c->nr+2)*sizeof(Selector),sizeof c->rules) ||
        !doc_grow(c->declarations,&c->decl_bytes,(c->nd+1)*sizeof(Decl),sizeof c->declarations)) return;
    c->na+=n;
    Atom a=c->atoms[c->na-1];
    unsigned b=bucket(a.kind,a.s,a.len);
    c->rules[++c->nr]=(Selector){c->head[b],c->na-1,c->nd,spec|flags};
    c->head[b]=(unsigned short)c->nr;
}
static BOOL keyword(const char **cursor,const char *end,const char *word) {
    const char *s=skip(*cursor,end);
    size_t n=strlen(word);
    if ((size_t)(end-s)<n || _strnicmp(s,word,n) || (s+n<end && ident(s[n]))) return FALSE;
    *cursor=s+n;
    return TRUE;
}

/* Evaluate against CSS pixels at navigation. Unsupported conditions don't
   activate a rule, including when preceded by 'not'. Units use the CSS
   initial font size (16px), independent of an author's root font. */
static BOOL screen_query(const char *s,const char *end,int width) {
    BOOL negative=keyword(&s,end,"not");
    BOOL only=!negative && keyword(&s,end,"only");
    BOOL match=keyword(&s,end,"screen") || keyword(&s,end,"all"), typed=match;
    if (!typed) {
        typed=keyword(&s,end,"print") || keyword(&s,end,"speech");
        if (!typed && (negative || only)) return FALSE;
        match=!typed;
    }
    BOOL term=typed;
    while ((s=skip(s,end))<end) {
        if (term && !keyword(&s,end,"and")) return FALSE;
        s=skip(s,end);
        if (s==end || *s++!='(' || width<=0) return FALSE;
        int op=keyword(&s,end,"min-width")?1:keyword(&s,end,"max-width")?-1:0;
        if (!op && !keyword(&s,end,"width")) return FALSE;
        s=skip(s,end);
        if (s==end || *s++!=':') return FALSE;
        s=skip(s,end);
        int value=0,scale=1;
        if (s==end || !digit(*s)) return FALSE;
        while (s<end && digit(*s)) {
            if (value>100000) return FALSE;
            value=value*10+(*s++-'0');
        }
        if (s<end && *s=='.') {
            if (++s==end || !digit(*s)) return FALSE;
            while (s<end && digit(*s)) {
                if (scale<1000) { value=value*10+(*s-'0'); scale*=10; }
                ++s;
            }
        }
        int unit=1;
        if (keyword(&s,end,"em") || keyword(&s,end,"rem")) unit=16;
        else if (!keyword(&s,end,"px") && value) return FALSE;
        s=skip(s,end);
        if (s==end || *s++!=')') return FALSE;
        long long delta=(long long)width*scale-(long long)value*unit;
        match=match && (op>0?delta>=0:op<0?delta<=0:delta==0);
        term=TRUE;
    }
    return term && match!=negative;
}
BOOL css_screen(const char *s,int n,int width) {
    if (!s || !n) return TRUE;
    const char *end=s+n;
    if (skip(s,end)==end) return TRUE;
    while (s<end) {
        const char *comma=scan(s,end,",");
        if (screen_query(s,comma,width)) return TRUE;
        s=comma+(comma<end);
    }
    return FALSE;
}
static void rules(Css *c,const char *s,const char *end,int limit,int width,int depth) {
    while ((s=skip(s,end))<end && c->nr<limit) {
        const char *open=scan(s,end,"{;}");
        if (open==end) break;
        if (*open!='{') { s=open+1; continue; }
        const char *close=scan(open+1,end,"}");
        if (close==end) break;
        if (*s=='@') {
            const char *query=s+1;
            if (depth<6 && keyword(&query,open,"media") && skip(query,open)<open &&
                css_screen(query,(int)(open-query),width)) rules(c,open+1,close,limit,width,depth+1);
        } else {
            Decl d=declarations(c,open+1,close,scope_of(s,open));
            if (d.mask) {
                int prev=c->nr;
                while (s<open && c->nr<limit) {
                    const char *comma=scan(s,open,",");
                    selector(c,s,comma,limit);
                    s=comma+(comma<open);
                }
                if (c->nr>prev) c->declarations[c->nd++]=d;
            }
        }
        s=close+1;
    }
}
void css_add(Css **sheet,const char *s,int n,BOOL external,int width) {
    if (!s || n<=0) return;
    if (!*sheet) {
        *sheet=VirtualAlloc(NULL,sizeof(Css),MEM_RESERVE,PAGE_READWRITE);
        if (!*sheet) return;
        if (!VirtualAlloc(*sheet,offsetof(Css,rules),MEM_COMMIT,PAGE_READWRITE)) {
            css_free(*sheet);
            *sheet=NULL;
            return;
        }
        (*sheet)->budget=BUDGET;
    }
    Css *c=*sheet;
    int limit=external?RULES*3/4:RULES;
    n=min(n,external?384*1024:192*1024-c->embedded);
    if (!external) c->embedded+=n;
    const char *end=s+n;
    if (n>=3 && !memcmp(s,"\xef\xbb\xbf",3)) s+=3;
    rules(c,s,end,limit,width,0);
}
void css_free(Css *c) { if (c) VirtualFree(c,0,MEM_RELEASE); }

void css_pin(const Css *c,const char *base,int length,unsigned char *pages,int page_size) {
    if (!c) return;
    for (int i=0;i<c->na;i++) {
        const Atom *a=c->atoms+i;
        uintptr_t offset=(uintptr_t)a->s-(uintptr_t)base;
        if (offset>=(uintptr_t)length || !a->len) continue;
        pages[offset/page_size]=1;
        pages[min(offset+a->len-1,(uintptr_t)length-1)/page_size]=1;
    }
}

static int match_atom(Css *c,const Atom *a,const CssElement *e) {
    if (--c->budget<0) return 0;
    if (a->kind=='*') return 1;
    if (a->kind=='t') return e->tag.n==a->len && !_strnicmp(e->tag.s,a->s,a->len);
    if (a->kind=='#') return e->id.n==a->len && !memcmp(e->id.s,a->s,a->len);
    Slice cls=e->classes;
    if (!cls.n || cls.n>2048) return 0;
    c->budget-=cls.n/16;
    int i=0;
    while (i<cls.n) {
        while (i<cls.n && blank(cls.s[i])) i++;
        int start=i;
        while (i<cls.n && !blank(cls.s[i])) i++;
        if (i-start==a->len && !memcmp(cls.s+start,a->s,a->len)) return 1;
    }
    return 0;
}
static int matches(Css *c,const Atom *a,const CssElement *e) {
    for (;;) {
        if (!match_atom(c,a,e)) return 0;
        if (a->relation!='+') break;
        a--;
    }
    if (!a->relation) return 1;
    while ((e=e->parent)!=NULL && c->budget>0) {
        if (matches(c,a-1,e)) return 1;
        if (a->relation=='>') break;
    }
    return 0;
}
static void merge(const Css *c,Cascade *out,const Decl *d,unsigned rank) {
    for (int i=0;i<PROPS;i++) if (i!=CONTENT && (d->mask&(1u<<i))) {
        unsigned r=rank|((d->important&(1u<<i))?0x80000000u:0);
        if (r>out->rank[i]) {
            int value=d->v[i];
            if (value<INHERITED) value=resolve(c,value);
            if (value!=-1) { out->rank[i]=r; out->v[i]=value; }
        }
    }
}
static void lookup(Css *c,Cascade *out,const CssElement *e,char kind,Slice key) {
    if (key.n>128) return;
    int i=c->head[bucket(kind,key.s,key.n)];
    while (i && c->budget>0) {
        const Selector *r=c->rules+i;
        if (matches(c,c->atoms+r->last,e)) {
            const Decl *d=c->declarations+r->decl;
            unsigned rank=((r->specificity&0x3fff)<<12)|i;
            if (r->specificity&ICON_RULE) {
                if ((d->mask&(1<<CONTENT)) && rank>out->rank[CONTENT]) {
                    out->rank[CONTENT]=rank; out->v[CONTENT]=d->v[CONTENT];
                }
            } else if (r->specificity&HOVER_RULE) {
                if ((d->mask&(1<<DISPLAY)) && d->v[DISPLAY]) {
                    if (d->important&(1<<DISPLAY)) rank|=0x80000000u;
                    if (rank>out->reveal) out->reveal=rank;
                }
            } else merge(c,out,d,rank);
        }
        i=r->next;
    }
}
void css_apply(Css *c,Css *document,const CssElement *e,Slice attr,const CssStyle *parent,CssStyle *st) {
    Cascade out={0};
    if (c && c!=document) c->document=document;
    if (c && c->nr && c->budget>0) {
        lookup(c,&out,e,'*',(Slice){0});
        lookup(c,&out,e,'t',e->tag);
        if (e->id.n) lookup(c,&out,e,'#',e->id);
        Slice cls=e->classes;
        int i=0;
        while (i<cls.n && cls.n<=2048 && c->budget>0) {
            while (i<cls.n && blank(cls.s[i])) i++;
            int start=i;
            while (i<cls.n && !blank(cls.s[i])) i++;
            if (i>start) lookup(c,&out,e,'.',(Slice){cls.s+start,i-start});
        }
    }
    if (attr.n) {
        Decl d=declarations(c?c:document,attr.s,attr.s+min(attr.n,4096),INLINE_STYLE);
        merge(c,&out,&d,0x40000000u);
    }
    unsigned *set=out.rank;
    int *v=out.v;
    /* With a static text layout, expose ancestor-hover buttons alongside the
       label. Never resurrect hidden ancestors, HTML hidden or inline display:none. */
    BOOL reveal=st->action && !v[DISPLAY] && set[DISPLAY] && !(set[DISPLAY]&0x40000000u) && out.reveal>set[DISPLAY];
    /* Avoid laying out invisible, inactive copies of floating headers. */
    if ((set[DISPLAY] && !v[DISPLAY] && !reveal) || v[VISIBILITY] ||
        (set[OPACITY] && !v[OPACITY] && v[POINTER_EVENTS])) { st->hidden=TRUE; return; }
    if (st->action) st->icon=(WCHAR)v[CONTENT];
    if (set[MARKER]) st->unmarked=v[MARKER];
    if (set[BACK]) st->paint.background=v[BACK]==INHERITED?parent->paint.background:composite(v[BACK],parent->paint.background);
    if (set[COLOR]) st->paint.color=v[COLOR]==INHERITED?parent->paint.color:composite(v[COLOR],st->paint.background);
    st->solid=set[BACK] && st->paint.background!=CLR_INVALID;
    const int bits[]={STRONG,ITALIC,UNDERLINE};
    for (int i=WEIGHT;i<=LINE;i++) if (set[i]) {
        int bit=bits[i-WEIGHT];
        if (v[i]==INHERITED?(parent->format&bit):v[i]) st->format|=bit;
        else st->format&=~bit;
    }
    if (set[FONT_SIZE]) {
        int base=font_size(parent->format,parent->paint.size);
        int size=v[FONT_SIZE]==INHERITED?base:pixels(v[FONT_SIZE],base);
        st->paint.size=max(FONT_MIN,min(FONT_MAX,size));
        st->format&=~(SMALL|HEAD|TITLE);
    }
    int em=font_size(st->format,st->paint.size);
    if (v[DISPLAY]==1) st->top=st->bottom=-1;
    if (reveal) { st->paint.size=14; st->paint.color=CLR_INVALID; st->top=st->bottom=-1; }
    if (v[DISPLAY]==2 && st->top<0) st->top=st->bottom=0;
    if (st->top>=0) {
        int *edges[]={&st->top,&st->right,&st->bottom,&st->left};
        for (int i=TOP;i<=LEFT;i++) if (set[i]) *edges[i-TOP]=min(96,pixels(v[i],em));
        /* Preserve relative indentation even when a discussion is a flat
           sequence of sibling blocks. The layout caps total inset per side. */
        if (set[PAD_LEFT]) st->left+=min(96,pixels(v[PAD_LEFT],em));
        if (set[PAD_RIGHT]) st->right+=min(96,pixels(v[PAD_RIGHT],em));
    }
    if (set[WIDTH]) st->width=min(16384,pixels(v[WIDTH],em));
    st->positioned=(unsigned char)v[POSITION];
    if (set[HEIGHT]) st->height=min(16384,pixels(v[HEIGHT],em));
    if (set[PAD_BOTTOM]) st->ratio=(unsigned short)v[PAD_BOTTOM];
}
