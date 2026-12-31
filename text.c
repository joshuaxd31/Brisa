#include "text.h"
#include "net.h"
#include <string.h>
#include <wchar.h>

static int space(unsigned c)
{
    return c == ' ' || (c >= 9 && c <= 13);
}

static unsigned lower(unsigned c)
{
    return c >= 'A' && c <= 'Z' ? c + 32 : c;
}

static UINT charset(const char *s)
{
    static const struct { const char *name; UINT cp; } map[] = {
        {"utf8", CP_UTF8}, {"utf-8", CP_UTF8}, {"us-ascii", 1252},
        {"ascii", 1252}, {"latin1", 1252}, {"latin-1", 1252},
        {"iso-8859-1", 1252}, {"iso8859-1", 1252}, {"iso-8859-2", 28592},
        {"iso-8859-5", 28595}, {"iso-8859-7", 28597}, {"iso-8859-9", 1254},
        {"iso-8859-15", 28605}, {"koi8-r", 20866}, {"shift-jis", 932},
        {"sjis", 932}, {"gb2312", 936}, {"gbk", 936}, {"gb18030", 54936},
        {"big5", 950}, {"euc-kr", 949}, {"euc-jp", 51932}
    };
    for (size_t i = 0; i < sizeof map / sizeof map[0]; ++i)
        if (!strcmp(s, map[i].name)) return map[i].cp;
    if (!strncmp(s, "windows-", 8)) s += 8;
    else if (!strncmp(s, "cp", 2)) s += 2;
    if (!strncmp(s, "125", 3) && s[3] >= '0' && s[3] <= '8' && !s[4])
        return 1250 + s[3] - '0';
    return 0;
}

/* Both the HTTP header and legacy meta content can contain quoted values. */
static UINT find_charset(const char *s)
{
    const char *p = s;
    while ((p = strstr(p, "charset")) != NULL) {
        const char *start = p;
        p += 7;
        if (start != s && !space((unsigned char)start[-1]) && start[-1] != ';' &&
            start[-1] != '"' && start[-1] != '\'') continue;
        while (space((unsigned char)*p)) ++p;
        if (*p != '=') continue;
        ++p;
        while (space((unsigned char)*p)) ++p;
        if (*p == '"' || *p == '\'') ++p;
        char name[32];
        size_t n = 0;
        while (n < sizeof name - 1 && ((*p >= 'a' && *p <= 'z') ||
               (*p >= '0' && *p <= '9') || *p == '-' || *p == '_')) {
            name[n++] = *p == '_' ? '-' : *p;
            ++p;
        }
        name[n] = 0;
        UINT cp = charset(name);
        if (cp) return cp;
    }
    return 0;
}

UINT page_encoding(const unsigned char *data, size_t size, const WCHAR *mime)
{
    char buf[4097];
    size_t n = 0;
    if (data && size >= 3 && !memcmp(data, "\xef\xbb\xbf", 3)) return CP_UTF8;
    if (mime) {
        while (n < sizeof buf - 1 && mime[n]) {
            buf[n] = mime[n] < 128 ? (char)lower(mime[n]) : '?';
            ++n;
        }
        buf[n] = 0;
        UINT cp = find_charset(buf);
        if (cp) return cp;
    }
    if (!data) return CP_UTF8;
    n = size < sizeof buf - 1 ? size : sizeof buf - 1;
    for (size_t i = 0; i < n; ++i) buf[i] = data[i] ? (char)lower(data[i]) : ' ';
    buf[n] = 0;
    char *p = buf;
    while ((p = strchr(p, '<')) != NULL) {
        if (!strncmp(p, "<!--", 4)) {
            p = strstr(p + 4, "-->");
            if (!p) break;
            p += 3;
            continue;
        }
        ++p;
        if (strncmp(p, "meta", 4) || !space((unsigned char)p[4])) continue;
        char *end = strchr(p, '>');
        if (!end) break;
        *end = 0;
        UINT cp = find_charset(p + 4);
        if (cp) return cp;
        p = end + 1;
    }
    return CP_UTF8;
}

static int entity(const char *s, int len, unsigned *value)
{
    static const char *const latin[] = {
        "nbsp","iexcl","cent","pound","curren","yen","brvbar","sect",
        "uml","copy","ordf","laquo","not","shy","reg","macr",
        "deg","plusmn","sup2","sup3","acute","micro","para","middot",
        "cedil","sup1","ordm","raquo","frac14","frac12","frac34","iquest",
        "Agrave","Aacute","Acirc","Atilde","Auml","Aring","AElig","Ccedil",
        "Egrave","Eacute","Ecirc","Euml","Igrave","Iacute","Icirc","Iuml",
        "ETH","Ntilde","Ograve","Oacute","Ocirc","Otilde","Ouml","times",
        "Oslash","Ugrave","Uacute","Ucirc","Uuml","Yacute","THORN","szlig",
        "agrave","aacute","acirc","atilde","auml","aring","aelig","ccedil",
        "egrave","eacute","ecirc","euml","igrave","iacute","icirc","iuml",
        "eth","ntilde","ograve","oacute","ocirc","otilde","ouml","divide",
        "oslash","ugrave","uacute","ucirc","uuml","yacute","thorn","yuml"
    };
    static const struct { const char *name; unsigned code; } extra[] = {
        {"amp",38},{"lt",60},{"gt",62},{"quot",34},{"apos",39},
        {"AMP",38},{"LT",60},{"GT",62},{"QUOT",34},{"COPY",169},{"REG",174},
        {"ndash",8211},{"mdash",8212},{"lsquo",8216},{"rsquo",8217},{"sbquo",8218},
        {"ldquo",8220},{"rdquo",8221},{"bdquo",8222},{"hellip",8230},{"bull",8226},
        {"dagger",8224},{"Dagger",8225},{"permil",8240},{"prime",8242},{"Prime",8243},
        {"lsaquo",8249},{"rsaquo",8250},{"euro",8364},{"trade",8482},{"minus",8722},
        {"le",8804},{"ge",8805},{"ne",8800},{"asymp",8776},{"equiv",8801},
        {"infin",8734},{"radic",8730},{"sum",8721},{"prod",8719},{"pi",960},
        {"larr",8592},{"rarr",8594},{"uarr",8593},{"darr",8595},{"harr",8596},
        {"ensp",8194},{"emsp",8195},{"thinsp",8201},{"OElig",338},{"oelig",339},
        {"Scaron",352},{"scaron",353},{"Yuml",376},{"fnof",402},{"hearts",9829}
    };
    if (len < 3) return 0;
    if (s[1] == '#') {
        int i = 2;
        unsigned base = 10, v = 0;
        if (s[i] == 'x' || s[i] == 'X') { ++i; base = 16; }
        int start = i;
        for (; i < len && i < 32 && s[i] != ';'; ++i) {
            unsigned c = lower((unsigned char)s[i]);
            unsigned d = c >= '0' && c <= '9' ? c - '0' :
                         c >= 'a' && c <= 'f' ? c - 'a' + 10 : 16;
            if (d >= base) return 0;
            if (v <= 0x10ffff) v = v * base + d;
        }
        if (i == start || i >= len || s[i] != ';') return 0;
        *value = (v > 0x10ffff || (v >= 0xd800 && v <= 0xdfff)) ? 0xfffd : v;
        return i + 1;
    }
    char name[12];
    int i = 1;
    while (i < len && i <= (int)sizeof name && s[i] != ';') {
        if (!s[i] || s[i] == '&' || space((unsigned char)s[i])) return 0;
        name[i - 1] = s[i];
        ++i;
    }
    if (i >= len || i > (int)sizeof name || s[i] != ';') return 0;
    name[i - 1] = 0;
    for (size_t j = 0; j < sizeof extra / sizeof extra[0]; ++j)
        if (!strcmp(name, extra[j].name)) { *value = extra[j].code; return i + 1; }
    for (size_t j = 0; j < sizeof latin / sizeof latin[0]; ++j)
        if (!strcmp(name, latin[j])) { *value = 160 + (unsigned)j; return i + 1; }
    return 0;
}

int decode_text(UINT cp, const char *src, int len, WCHAR *dest, int cap)
{
    int used = 0;
    if (!dest || cap <= 0) return 0;
    while (src && len > 0 && used < cap - 1) {
        if (!*src) { ++src; --len; continue; }
        if (*src == '&') {
            unsigned v;
            int n = entity(src, len, &v);
            if (n) {
                if (v > 0xffff) {
                    if (cap - used < 3) break;
                    v -= 0x10000;
                    dest[used++] = (WCHAR)(0xd800 + (v >> 10));
                    dest[used++] = (WCHAR)(0xdc00 + (v & 1023));
                } else if (v) dest[used++] = (WCHAR)v;
                src += n;
                len -= n;
                continue;
            }
        }
        int room = cap - 1 - used;
        int n = 1;
        while (n < len && n < room && src[n] && src[n] != '&') ++n;
        /* Never split a multibyte character at the output limit. */
        if (n == room && n < len) {
            if (cp == CP_UTF8) {
                while (n < len && n - room < 3 && (src[n] & 0xc0) == 0x80) ++n;
                while (n > room && MultiByteToWideChar(cp, 0, src, n, NULL, 0) > room) {
                    --n;
                    while (n && (src[n] & 0xc0) == 0x80) --n;
                }
            } else if (cp < 1250 || cp > 1258) {
                int i = 0;
                while (i < n) i += IsDBCSLeadByteEx(cp, (BYTE)src[i]) ? 2 : 1;
                if (i > n) ++n;
            }
        }
        if (!n) break;
        int count = MultiByteToWideChar(cp, 0, src, n, dest + used, room);
        if (!count) break;
        used += count;
        src += n;
        len -= n;
    }
    dest[used] = 0;
    return used;
}

const char *json_utf16(const char *s,const char *end,WCHAR *out,int cap,int *length) {
    if (s>=end || *s++!='"') return NULL;
    int n=0;
    while (s<end && *s!='"') {
        if (n>=cap || (unsigned char)*s<32) return NULL;
        if (*s!='\\') {
            const char *start=s++;
            while (s<end && *s!='"' && *s!='\\' && (unsigned char)*s>=32) s++;
            int added=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,start,(int)(s-start),out+n,cap-n);
            if (!added) return NULL;
            n+=added;
            continue;
        }
        if (++s==end) return NULL;
        int c=*s++;
        if (c=='u') {
            if (end-s<4) return NULL;
            c=0;
            for (int i=0;i<4;i++) {
                int v=*s++;
                if (v>='0' && v<='9') c=c*16+v-'0';
                else if ((v|32)>='a' && (v|32)<='f') c=c*16+(v|32)-'a'+10;
                else return NULL;
            }
        } else if (c=='t') c='\t';
        else if (c=='r') c='\r';
        else if (c=='n') c='\n';
        else if (c=='b') c='\b';
        else if (c=='f') c='\f';
        else if (c!='"' && c!='/' && c!='\\') return NULL;
        if (!c) return NULL;
        out[n++]=(WCHAR)c;
    }
    if (s==end) return NULL;
    for (int i=0;i<n;i++) {
        if (IS_HIGH_SURROGATE(out[i])) {
            if (++i==n || !IS_LOW_SURROGATE(out[i])) return NULL;
        } else if (IS_LOW_SURROGATE(out[i])) return NULL;
    }
    *length=n;
    return s+1;
}

BOOL encode_query(const WCHAR *input, WCHAR *out, int cap)
{
    static const WCHAR hex[] = L"0123456789ABCDEF";
    int used = 0;
    if (!out || cap < 1) return FALSE;
    out[0] = 0;
    if (!input) return FALSE;
    while (*input) {
        char bytes[4];
        int units = *input >= 0xd800 && *input <= 0xdbff ? 2 : 1;
        int n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, input, units,
                                    bytes, sizeof bytes, NULL, NULL);
        if (!n) goto fail;
        input += units;
        for (int i = 0; i < n; ++i) {
            unsigned c = (unsigned char)bytes[i];
            if ((lower(c) >= 'a' && lower(c) <= 'z') || (c >= '0' && c <= '9') ||
                c == '-' || c == '.' || c == '_' || c == '~') {
                if (cap - used < 2) goto fail;
                out[used++] = (WCHAR)c;
            } else {
                if (cap - used < 4) goto fail;
                out[used++] = '%';
                out[used++] = hex[c >> 4];
                out[used++] = hex[c & 15];
            }
        }
    }
    out[used] = 0;
    return TRUE;
fail:
    out[0] = 0;
    return FALSE;
}

BOOL address_url(const WCHAR *input, WCHAR out[4096])
{
    WCHAR text[URL_CAP];
    if (!input || !out) return FALSE;
    while (space(*input)) ++input;
    size_t len = wcslen(input);
    while (len && space(input[len - 1])) --len;
    if (!len || len >= URL_CAP) return FALSE;
    wmemcpy(text, input, len);
    text[len] = 0;
    out[0] = 0;
    for (size_t i = 0; i < len; ++i)
        if (text[i] < 32 || text[i] == 127) return FALSE;

    WCHAR *p = text;
    /* Match only an explicit board code. Leave normal searches and URLs alone. */
    if (!_wcsnicmp(p,L"4chan /",7)) {
        size_t n=wcsspn(p+7,L"abcdefghijklmnopqrstuvwxyz0123456789");
        if (n && n<=8 && p[7+n]=='/' && !p[8+n]) {
            wcscpy(out,L"https://boards.4chan.org");
            wcscat(out,p+6);
            return TRUE;
        }
    }
    BOOL wiki = p[0] == '!' && lower(p[1]) == 'w' && p[2] == ' ';
    /* A whole keyword opens the video search view; with a space it searches.
       Never consume a URL path or a word such as "youtubers". */
    static const WCHAR *const video[] = {L"youtube", L"!yt", L"yt", L"youtube.com", L"www.youtube.com", L"m.youtube.com"};
    BOOL tube = FALSE;
    for (size_t i=0; i<ARRAYSIZE(video); ++i) {
        size_t n=wcslen(video[i]);
        if (!_wcsnicmp(p,video[i],n) && (!p[n] || p[n]==' ')) {
            if (!p[n]) { wcscpy(out,L"https://www.youtube.com/"); return TRUE; }
            p+=n;
            while (*p==' ') ++p;
            tube=TRUE;
            break;
        }
    }
    const WCHAR *prefix = NULL;
    if (wiki) {
        p += 3;
        while (*p == ' ') ++p;
        for (WCHAR *q = p; *q; ++q) if (*q == ' ') *q = '_';
    } else if (!tube) {
        if (!_wcsnicmp(p, L"https://", 8)) { prefix = L"https://"; p += 8; }
        else if (!_wcsnicmp(p, L"http://", 7)) { prefix = L"http://"; p += 7; }
        else if (p[0] == '/' && p[1] == '/') { prefix = L"https://"; p += 2; }

        WCHAR *end = p + wcscspn(p, L"/?#");
        WCHAR *host_end = p + wcscspn(p, L":/?#");
        BOOL literal = *p == '[' && (prefix || wmemchr(p, ':', end-p));
        if (literal) {
            WCHAR *close = wcschr(p, ']');
            if (!close || close >= end) return FALSE;
            host_end = close + 1;
            if (host_end < end && *host_end != ':') return FALSE;
        }
        BOOL local = host_end - p == 9 && !_wcsnicmp(p, L"localhost", 9);
        BOOL domain = local || literal ||
                      (*p!='.' && wmemchr(p, '.', host_end - p) != NULL);
        BOOL spaced = wmemchr(p, ' ', host_end - p) != NULL;
        /* Search operators and phrases with colons are not host:port URLs. */
        BOOL query = !prefix && !domain && (spaced || !_wcsnicmp(p,L"site:",5) ||
            !_wcsnicmp(p,L"filetype:",9) || !_wcsnicmp(p,L"intitle:",8) ||
            (host_end<end && host_end[1]==' ' && _wcsnicmp(p,L"javascript:",11) &&
             _wcsnicmp(p,L"data:",5) && _wcsnicmp(p,L"file:",5) && _wcsnicmp(p,L"mailto:",7)));
        if (!query && !spaced && wmemchr(p, '@', end - p)) return FALSE;
        if (!query && host_end < end && !spaced) {
            if ((!prefix && !domain) || host_end + 1 == end) return FALSE;
            unsigned port = 0;
            for (WCHAR *q = host_end + 1; q < end; ++q) {
                if (*q < '0' || *q > '9') return FALSE;
                port = port * 10 + *q - '0';
                if (port > 65535) return FALSE;
            }
            if (!port) return FALSE;
        }
        if (!prefix && domain && !spaced) prefix = local ? L"http://" : L"https://";
        if (prefix && (p == host_end || spaced || wcschr(p, '\\'))) return FALSE;
    }
    if (!prefix) {
        prefix = wiki ? L"https://es.wikipedia.org/wiki/" : tube ? L"https://www.youtube.com/results?search_query=" : L"https://lite.duckduckgo.com/lite/?q=";
        size_t n = wcslen(prefix);
        wcscpy(out, prefix);
        if (!encode_query(p, out + n, URL_CAP - (int)n)) goto fail;
    } else {
        size_t n = wcslen(prefix);
        wcscpy(out, prefix);
        for (; *p; ++p) {
            if (*p == ' ') {
                if (n + 3 >= URL_CAP) goto fail;
                wmemcpy(out + n, L"%20", 3);
                n += 3;
            } else {
                if (n + 1 >= URL_CAP) goto fail;
                out[n++] = *p;
            }
        }
        out[n] = 0;
    }
    if (url_valid(out)) return TRUE;
fail:
    out[0] = 0;
    return FALSE;
}
