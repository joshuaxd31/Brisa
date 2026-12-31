#include "pages.h"
#include "text.h"
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define LITE "https://lite.duckduckgo.com/lite/?"
static const WCHAR lite[]=L"" LITE;

/* Lite repeats both forms above and below the results. Only these public
   pagination fields belong in a URL; never serialize arbitrary POST forms. */
enum { QUERY, OFFSET, PARAMS, VIEW, OUTPUT, START };
static const char *const names[]={"q","s","nextParams","v","o","dc","api","vqd","kl","df","kp"};
enum { FIELDS=ARRAYSIZE(names) };
typedef struct { const char *p; int n; } Part;
typedef struct { Part field[FIELDS]; } Form;
typedef struct { Part type,name,value,cls,action; } Attributes;

static BOOL blank(char c) { return c==' ' || (c>='\t' && c<='\r'); }
static BOOL eq(Part p,const char *s) { return p.n==(int)strlen(s) && !_strnicmp(p.p,s,p.n); }

static const WCHAR reddit[]=L"https://www.reddit.com/", embed[]=L"https://www.reddit.com/oembed?url=";
static const WCHAR word[]=L"0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_-";

BOOL reddit_endpoint(const WCHAR *url) {
    return !wcsncmp(url,embed,ARRAYSIZE(embed)-1);
}

/* Only canonical individual posts. Do not send any query, fragment or form
   fields to oEmbed. A subreddit is not an embeddable post. */
static BOOL post_url(const WCHAR *url,WCHAR preview[URL_CAP],WCHAR *community) {
    if (_wcsnicmp(url,reddit,ARRAYSIZE(reddit)-1)) return FALSE;
    const WCHAR *path=url+ARRAYSIZE(reddit)-1;
    if (wcsncmp(path,L"r/",2)) return FALSE;
    const WCHAR *name=path+2;
    size_t n=wcsspn(name,word);
    if (!n || n>32 || wcsncmp(name+n,L"/comments/",10)) return FALSE;
    const WCHAR *id=name+n+10;
    size_t m=wcsspn(id,L"0123456789abcdefghijklmnopqrstuvwxyz");
    if (!m || m>16 || id[m]!='/') return FALSE;
    const WCHAR *slug=id+m+1;
    size_t k=wcsspn(slug,word);
    if (!k || k>256) return FALSE;
    const WCHAR *end=slug+k;
    if (*end=='/') end++;
    if (*end && *end!='?' && *end!='#') return FALSE;
    WCHAR canonical[384];
    wcscpy(canonical,reddit);
    wcsncat(canonical,path,slug+k-path);
    wcscat(canonical,L"/");
    if (community) { wmemcpy(community,path,n+2); community[n+2]=0; }
    wcscpy(preview,embed);
    return encode_query(canonical,preview+ARRAYSIZE(embed)-1,URL_CAP-ARRAYSIZE(embed)+1);
}

void reddit_offer(Doc *d,const WCHAR *url) {
    WCHAR target[URL_CAP];
    if (d && d->verification && d->empty_shell && post_url(url,target,NULL))
        doc_line(d,L"Open public Reddit preview",STRONG,target);
}

static const char *skip_space(const char *p,const char *end) {
    while (p<end && (*p==' ' || *p=='\r' || *p=='\n' || *p=='\t')) p++;
    return p;
}

/* Read the flat oEmbed object. Never pass the widget HTML to the renderer or
   the VM. Its first link must reproduce the exact requested preview URL. */
Doc *reddit_preview(const Response *r) {
    if (!r || r->status!=200 || !reddit_endpoint(r->url) || !r->data || r->size>REDDIT_LIMIT) return NULL;
    const char *p=(const char *)r->data,*end=p+r->size;
    p=skip_space(p,end);
    if (p==end || *p++!='{') return NULL;
    WCHAR title[1025]={0},author[68]=L"u/",post[384]={0},community[35],target[URL_CAP];
    enum { PROVIDER=1, ORIGIN=2, KIND=4, AUTHOR=8, POST=16, CAPTION=32 };
    int seen=0;
    for (;;) {
        WCHAR key[64],value[4096]; int n;
        p=json_utf16(skip_space(p,end),end,key,ARRAYSIZE(key)-1,&n);
        if (!p) return NULL;
        key[n]=0;
        p=skip_space(p,end);
        if (p==end || *p++!=':') return NULL;
        p=skip_space(p,end);
        if (p==end) return NULL;
        int field=0;
        if (!wcscmp(key,L"provider_name")) field=PROVIDER;
        else if (!wcscmp(key,L"provider_url")) field=ORIGIN;
        else if (!wcscmp(key,L"type")) field=KIND;
        else if (!wcscmp(key,L"author_name")) field=AUTHOR;
        else if (!wcscmp(key,L"html")) field=POST;
        else if (!wcscmp(key,L"title")) field=CAPTION;
        if (field & seen) return NULL;
        seen|=field;
        if (!field && *p>='0' && *p<='9') {
            if (*p=='0') p++;
            else while (p<end && *p>='0' && *p<='9') p++;
        } else {
            p=json_utf16(p,end,value,ARRAYSIZE(value)-1,&n);
            if (!p || (field && !n)) return NULL;
            value[n]=0;
            if (field==PROVIDER && _wcsicmp(value,L"reddit")) return NULL;
            if (field==ORIGIN && wcscmp(value,L"https://www.reddit.com")) return NULL;
            if (field==KIND && wcscmp(value,L"rich")) return NULL;
            if (field==AUTHOR) {
                if (n>64 || wcsspn(value,word)!=(size_t)n) return NULL;
                wcscat(author,value);
            } else if (field==CAPTION) {
                if (n>1024) return NULL;
                for (int i=0;i<n;i++) if (value[i]<32) value[i]=' ';
                wcscpy(title,value);
            } else if (field==POST) {
                const WCHAR *a=wcsstr(value,L"<a href=\"");
                if (!a) return NULL;
                a+=9;
                const WCHAR *z=wcschr(a,'"');
                if (!z || z-a>=(int)ARRAYSIZE(post) || wcscspn(a,L"?#")<(size_t)(z-a)) return NULL;
                wmemcpy(post,a,z-a);
                if (!post_url(post,target,community) || wcscmp(target,r->url)) return NULL;
            }
        }
        p=skip_space(p,end);
        if (p==end) return NULL;
        if (*p=='}') { p++; break; }
        if (*p++!=',') return NULL;
    }
    if (skip_space(p,end)!=end || seen!=(PROVIDER|ORIGIN|KIND|AUTHOR|POST|CAPTION)) return NULL;
    static const char heading[]="<title>Reddit public preview</title><strong>Reddit public preview</strong>";
    Doc *d=document(heading,sizeof heading-1,CP_UTF8,r->url,FALSE);
    WCHAR sub[96],profile[128];
    swprintf(sub,ARRAYSIZE(sub),L"%ls%ls/",reddit,community);
    swprintf(profile,ARRAYSIZE(profile),L"%lsuser/%ls/",reddit,author+2);
    if (!doc_line(d,title,HEAD|STRONG,NULL) || !doc_line(d,author,0,profile) ||
        !doc_line(d,community,0,sub) || !doc_line(d,L"Open original post",STRONG,post) ||
        !doc_line(d,L"Reddit oEmbed provides the title and author. Post content and comments are unavailable here.",SMALL,NULL)) {
        doc_free(d); return NULL;
    }
    return d;
}

static BOOL has_class(Part cls,const char *name) {
    int i=0;
    while (i<cls.n) {
        while (i<cls.n && blank(cls.p[i])) i++;
        int start=i;
        while (i<cls.n && !blank(cls.p[i])) i++;
        if (eq((Part){cls.p+start,i-start},name)) return TRUE;
    }
    return FALSE;
}

static Attributes attributes(const char *p,const char *end) {
    Attributes a={0};
    while (p<end) {
        while (p<end && (blank(*p) || *p=='/' || *p=='=')) p++;
        const char *start=p;
        while (p<end && !blank(*p) && *p!='=' && *p!='/') p++;
        Part key={start,(int)(p-start)};
        while (p<end && blank(*p)) p++;
        if (p==end || *p!='=') continue;
        p++;
        while (p<end && blank(*p)) p++;
        char quote=p<end && (*p=='"' || *p=='\'')?*p++:0;
        start=p;
        while (p<end && (quote?*p!=quote:!blank(*p))) p++;
        Part value={start,(int)(p-start)};
        if (p<end) p++;
        if (eq(key,"type")) a.type=value;
        else if (eq(key,"name")) a.name=value;
        else if (eq(key,"value")) a.value=value;
        else if (eq(key,"class")) a.cls=value;
        else if (eq(key,"action")) a.action=value;
    }
    return a;
}

/* Return the insertion point immediately before </body>, or EOF for a
   document with omitted end tags. Work within r->size, even for comments. */
static const char *forms(const char *p,const char *end,Form *prev,Form *next) {
    Form temp={0},*target=NULL;
    Part raw={0};
    int templates=0;
    while (p<end && (p=memchr(p,'<',end-p))!=NULL) {
        const char *open=p++;
        if (raw.n) {
            if (end-p<raw.n+2 || *p!='/' || _strnicmp(p+1,raw.p,raw.n) ||
                !(blank(p[raw.n+1]) || p[raw.n+1]=='>')) continue;
            raw.n=0;
        }
        if (end-p>=3 && !memcmp(p,"!--",3)) {
            p+=3;
            while (end-p>=3 && memcmp(p,"-->",3)) p++;
            if (end-p<3) break;
            p+=3;
            continue;
        }
        BOOL close=p<end && *p=='/';
        if (close) p++;
        const char *start=p;
        while (p<end && !blank(*p) && *p!='>' && *p!='/') p++;
        Part tag={start,(int)(p-start)};
        const char *args=p;
        char quote=0;
        while (p<end) {
            if (quote) { if (*p==quote) quote=0; }
            else if (*p=='"' || *p=='\'') quote=*p;
            else if (*p=='>') break;
            p++;
        }
        if (p==end) break;
        if (!close && (eq(tag,"script") || eq(tag,"style") || eq(tag,"title") ||
                       eq(tag,"textarea") || eq(tag,"iframe") || eq(tag,"noframes"))) raw=tag;
        else if (eq(tag,"template")) {
            if (!close) templates++;
            else if (templates) templates--;
        } else if (!templates && close && eq(tag,"body")) return open;
        else if (!templates && eq(tag,"form")) {
            if (close && target && temp.field[QUERY].n && temp.field[OFFSET].n && temp.field[START].n)
                *target=temp;
            target=NULL;
            if (!close) {
                Attributes a=attributes(args,p);
                if (eq(a.action,"/lite/")) {
                    if (has_class(a.cls,"next_form")) target=next;
                    else if (has_class(a.cls,"prev_form")) target=prev;
                    temp=(Form){0};
                }
            }
        } else if (!templates && target && !close && eq(tag,"input")) {
            Attributes a=attributes(args,p);
            if (eq(a.type,"hidden")) for (int i=0;i<FIELDS;i++)
                if (eq(a.name,names[i])) temp.field[i]=a.value;
        }
        p++;
    }
    return end;
}

static int number(Part p) {
    if (!p.n || p.n>7) return -1;
    int n=0;
    for (int i=0;i<p.n;i++) {
        if (p.p[i]<'0' || p.p[i]>'9') return -1;
        n=n*10+p.p[i]-'0';
    }
    return n;
}

static int offset(const WCHAR *p) {
    int value=0;
    while (*p && *p!='#') {
        size_t n=wcscspn(p,L"&#");
        if (n>=2 && p[0]=='s' && p[1]=='=') {
            if (n<=2 || n>9) return -1;
            for (size_t i=2;i<n;i++) {
                if (p[i]<'0' || p[i]>'9') return -1;
                value=value*10+p[i]-'0';
            }
            return value;
        }
        p+=n;
        if (*p=='&') p++;
    }
    return value;
}

/* An ad can change Lite's display counter between Next and Previous. Keep
   the query, offset, continuation, locale and all other fields byte-exact. */
BOOL web_same_page(const WCHAR *a,const WCHAR *b) {
    if (!wcscmp(a,b)) return TRUE;
    if (wcsncmp(a,lite,ARRAYSIZE(lite)-1) || offset(a+ARRAYSIZE(lite)-1)<=0) return FALSE;
    const WCHAR *x=wcsstr(a,L"&dc="),*y=wcsstr(b,L"&dc=");
    if (!x || !y || x-a!=y-b || wcsncmp(a,b,x-a) || wcschr(a,L'#') || wcschr(b,L'#')) return FALSE;
    x+=4; y+=4;
    size_t n=wcsspn(x,L"0123456789"),m=wcsspn(y,L"0123456789");
    return n && m && n<=7 && m<=7 && (!x[n] || x[n]=='&') && !wcsstr(x+n,L"&dc=") && !wcscmp(x+n,y+m);
}

/* Emit only ASCII URL components. Decode the HTML attribute once, then
   percent-encode the entire value, including literal +, % and & characters. */
static BOOL href(const Form *form,UINT cp,int advance,char url[URL_CAP]) {
    WCHAR value[URL_CAP],encoded[URL_CAP];
    int used=sizeof LITE-1;
    memcpy(url,LITE,used);
    for (int i=0;i<FIELDS;i++) {
        Part field=form->field[i];
        if (!field.p) continue;
        int n=snprintf(url+used,URL_CAP-used,"%s%s=",i?"&amp;":"",names[i]);
        if (n<0 || n>=URL_CAP-used) return FALSE;
        used+=n;
        if (i==OFFSET || i==START) {
            int v=number(field);
            if (v<0 || (i==START && !v)) return FALSE;
            n=snprintf(url+used,URL_CAP-used,"%d",v+advance);
            if (n<0 || n>=URL_CAP-used) return FALSE;
            used+=n;
        } else {
            if (field.n>=URL_CAP) return FALSE;
            int len=decode_text(cp,field.p,field.n,value,URL_CAP);
            if ((!len && field.n) || !encode_query(value,encoded,URL_CAP-used)) return FALSE;
            for (int j=0;encoded[j];j++) url[used++]=(char)encoded[j];
        }
    }
    url[used]=0;
    return TRUE;
}

static int cell(char *out,size_t size,const char *label,const char *link,BOOL current) {
    if (current) return snprintf(out,size,"<td><strong aria-current='page'><u>%s</u></strong></td>",label);
    if (link) return snprintf(out,size,"<td><a href='%s'>%s</a></td>",link,label);
    return snprintf(out,size,"<td><span style='color:#787878'>%s</span></td>",label);
}

Doc *web_results(const Response *r,UINT cp) {
    if (!r || !r->data || r->size>INT_MAX) return NULL;
    const char *html=(const char *)r->data;
    if ((r->status && r->status!=200) || _wcsnicmp(r->url,lite,ARRAYSIZE(lite)-1)) goto plain;
    int s=offset(r->url+ARRAYSIZE(lite)-1);
    if (s<0) goto plain;
    Form prev={0},next={0};
    const char *at=forms(html,html+r->size,&prev,&next);
    int before=number(prev.field[OFFSET]),after=number(next.field[OFFSET]);
    char back[URL_CAP],forward[URL_CAP],jump[URL_CAP];
    BOOL left=before>=0 && before<s && href(&prev,cp,0,back);
    BOOL right=after>s && href(&next,cp,0,forward);
    if (!left && !right) goto plain;

    /* Lite's first batch has ten results; subsequent batches have fifteen.
       Only the first view needs a two-page jump. Never extrapolate an opaque
       continuation. Everywhere else use the exact adjacent s and dc pairs:
       an ad can advance the display counter without advancing the offset. */
    enum { FIRST=10, MORE=15 };
    int page=!s?1:before==0?2:2+max(0,s-FIRST)/MORE;
    BOOL third=!s && right && after==FIRST && !next.field[PARAMS].n && href(&next,cp,MORE,jump);
    const char *links[]={left?back:NULL,NULL,right?forward:NULL,third?jump:NULL};
    static const char open[]="<nav aria-label='Search pages'><table><tr>",close[]="</tr></table></nav>";
    /* At most four anchors: Previous/Next and two numbers. Each escaped
       href already fits doc.c's URL_CAP check. Preserve the input buffer. */
    size_t extra=4*URL_CAP+512;
    if (r->size>INT_MAX-extra) goto plain;
    char *copy=malloc(r->size+extra);
    if (!copy) goto plain;
    size_t used=at-html;
    memcpy(copy,html,used);
    memcpy(copy+used,open,sizeof open-1);
    used+=sizeof open-1;
    used+=cell(copy+used,URL_CAP+80,"Previous",links[0],FALSE);
    for (int i=0;i<4;i++) if (i==1 || links[i]) {
        char label[16];
        snprintf(label,sizeof label,"%d",page+i-1);
        used+=cell(copy+used,URL_CAP+80,label,links[i],i==1);
    }
    used+=cell(copy+used,URL_CAP+80,"Next",links[2],FALSE);
    memcpy(copy+used,close,sizeof close-1);
    used+=sizeof close-1;
    size_t tail=html+r->size-at;
    memcpy(copy+used,at,tail);
    Doc *d=document(copy,(int)(used+tail),cp,r->url,FALSE);
    if (d) d->numbered=TRUE;
    free(copy);
    return d;
plain: {
        Doc *fallback=document(html,(int)r->size,cp,r->url,FALSE);
        if (fallback && r->status==202 && !_wcsnicmp(r->url,lite,ARRAYSIZE(lite)-1) &&
            doc_find(fallback,L"complete the following challenge",-1,1)>=0) fallback->verification=TRUE;
        return fallback;
    }
}
