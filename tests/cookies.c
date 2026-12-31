#include "../cookies.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

#define SITE L"https://shop.example.test"
#define LOCAL L"http://localhost:8080"
#define PAST "Expires=Thu, 01 Jan 1970 00:00:00 GMT"
#define FUTURE "Expires=Fri, 31 Dec 9999 23:59:59 GMT"

static void expect(Cookies *jar, const WCHAR *url, const char *expected)
{
    char out[512];
    memset(out, '!', sizeof out);
    assert(cookies_get(jar, url, out, sizeof out) == strlen(expected));
    assert(!strcmp(out, expected));
}

static void validation(void)
{
    static const char *const invalid[] = {
        NULL, "", "x", "=x", " ;x=y", "bad name=x", "a:b=x", "a/b=x", "a=bad value",
        "a=bad\tvalue", "a=\"oops", "a=bad\\value", "a=x,y=z", "a=\x80", "a=\x7f",
        "x=y\r\nCookie: z=w", "x=y; Path=/\n", "x=y; ignored=\r", "x=y; pAth=/x\ty",
        "a=x; Domain=", "a=x; Domain=example.test", "a=x; Domain=a.shop.example.test",
        "a=x; Domain=..shop.example.test", "a=x; Domain=shop.example.test:443",
        "a=x; Domain=other.test; Domain=shop.example.test", "a=x; Max-Age=0", "a=x; " PAST,
        "__Secure-x=y", "__sEcUre-x=y; HttpOnly", "__Host-x=y; Path=/", "__Host-x=y; Secure",
        "__Host-x=y; Secure; Path=/a", "__Host-x=y; Secure; Path=/; Domain=.shop.example.test",
        "__Http-x=y; Secure", "__Http-x=y; HttpOnly", "__Host-Http-x=y; Secure; Path=/"
    };
    Cookies *jar = NULL;
    expect(NULL, SITE, "");
    cookies_set(NULL, SITE, "a=b");
    cookies_set(&jar, NULL, "a=b");
    for (size_t i = 0; i < sizeof invalid / sizeof *invalid; ++i) {
        cookies_set(&jar, SITE, invalid[i]);
        assert(!jar);
    }
    cookies_set(&jar, SITE, " \tx = \"abc==\"\t; HttpOnly; SameSite=Lax");
    cookies_set(&jar, SITE, "empty=");
    cookies_set(&jar, SITE, "__Secure-s=a; secure");
    cookies_set(&jar, SITE, "__Host-h=b; sEcUrE; path = / ");
    cookies_set(&jar, SITE, "__Http-k=c; Secure; HttpOnly");
    cookies_set(&jar, SITE, "__Host-Http-p=d; Secure; HttpOnly; Path=/");
    cookies_set(&jar, SITE, "__Host-h=; Max-Age=0; Path=/");
    expect(jar, SITE, "x=\"abc==\"; empty=; __Secure-s=a; __Host-h=b; __Http-k=c; __Host-Http-p=d");
    cookies_free(jar);
    cookies_free(NULL);
}

static void origins(void)
{
    Cookies *jar = NULL;
    cookies_set(&jar, L"http://shop.example.test/", "bad=x");
    cookies_set(&jar, L"http://localhost.example.test/", "bad=x");
    cookies_set(&jar, L"http://127.0.0.1.example.test/", "bad=x");
    cookies_set(&jar, L"http://[::2]/", "bad=x");
    cookies_set(&jar, L"https://user@shop.example.test/", "bad=x");
    cookies_set(&jar, L"https://shop.example.test:0/", "bad=x");
    cookies_set(&jar, LOCAL, "bad=x; Secure");
    assert(!jar);
    cookies_set(&jar, SITE L"?a=/path", "a=1; Domain=.SHOP.example.test; Secure");
    cookies_set(&jar, SITE L":443", "b=2; DOMAIN=shop.example.test");
    cookies_set(&jar, SITE L":8443", "a=3");
    expect(jar, L"HTTPS://SHOP.EXAMPLE.TEST:443/a", "a=1; b=2");
    expect(jar, SITE L":8443/", "a=3");
    expect(jar, L"https://example.test/", "");
    expect(jar, L"https://a.shop.example.test/", "");
    expect(jar, NULL, "");
    cookies_set(&jar, LOCAL, "a=4");
    cookies_set(&jar, L"https://localhost:8080", "a=5; Secure");
    cookies_set(&jar, L"http://127.0.0.1:80", "a=6");
    cookies_set(&jar, L"http://[::1]:8080/", "a=7");
    expect(jar, L"http://LOCALHOST:8080/path", "a=4");
    expect(jar, L"https://localhost:8080", "a=5");
    expect(jar, L"http://localhost/", "");
    expect(jar, L"http://127.0.0.1/", "a=6");
    expect(jar, L"http://[::1]:8080/", "a=7");
    cookies_free(jar);
}

static void paths(void)
{
    Cookies *jar = NULL;
    cookies_set(&jar, SITE L"/one", "a=root");
    cookies_set(&jar, SITE L"/dir/item?next=/foo/bar#x", "a=dir");
    cookies_set(&jar, SITE L"/dir/", "b=2; Path=relative");
    cookies_set(&jar, SITE, "c=3; Path=/dir/");
    cookies_set(&jar, SITE, "A=4; Path=/dir");
    cookies_set(&jar, SITE, "a=new; Path=/dir");
    expect(jar, SITE L"/dir/item", "c=3; a=new; b=2; A=4; a=root");
    expect(jar, SITE L"/dir?next=/dir/", "a=new; b=2; A=4; a=root");
    expect(jar, SITE L"/directory", "a=root");
    expect(jar, SITE L"/Dir/", "a=root");
    expect(jar, SITE L"/dir%2Ffoo", "a=root");
    cookies_set(&jar, SITE L"/dir/x", "a=; Max-Age=-5");
    expect(jar, SITE L"/dir#frag", "b=2; A=4; a=root");
    cookies_free(jar);
}

static void lifetime(void)
{
    Cookies *jar = NULL;
    cookies_set(&jar, SITE, "a=1; " FUTURE);
    expect(jar, SITE, "a=1");
    cookies_set(&jar, SITE, "a=gone; " PAST);
    expect(jar, SITE, "");
    cookies_set(&jar, SITE, "a=2; " PAST "; Max-Age=999999999999999999999");
    cookies_set(&jar, SITE, "b=3; max-age=60; " PAST);
    expect(jar, SITE, "a=2; b=3");
    cookies_set(&jar, SITE, "a=; Max-Age=0; " FUTURE);
    cookies_set(&jar, SITE, "b=; " FUTURE "; Max-Age=-99999999999999999999");
    expect(jar, SITE, "");
    cookies_set(&jar, SITE, "a=x; Expires=Sunday, 06-Nov-94 08:49:37 GMT");
    cookies_set(&jar, SITE, "b=x; Expires=Sun Nov  6 08:49:37 1994");
    cookies_set(&jar, SITE, "c=x; Max-Age=oops; Expires=Wed, 09-Jun-2021 10:18:14 GMT");
    cookies_set(&jar, SITE, "d=y; Max-Age=0oops; Expires=not a date");
    cookies_set(&jar, SITE, "e=y; Expires=Thu, 31 Feb 1970 00:00:00 GMT");
    cookies_set(&jar, SITE, "f=z; Max-Age=1");
    expect(jar, SITE, "d=y; e=y; f=z");
    Sleep(1100);
    expect(jar, SITE, "d=y; e=y");
    cookies_free(jar);
}

static void limits(void)
{
    Cookies *jar = NULL;
    char small[] = "untouched";
    cookies_set(&jar, SITE, "a=1");
    cookies_set(&jar, SITE, "b=2");
    assert(!cookies_get(jar, SITE, NULL, 10));
    assert(!cookies_get(jar, SITE, small, 0) && small[0] == 'u');
    assert(!cookies_get(jar, SITE, small, 3) && !small[0]);
    assert(cookies_get(jar, SITE, small, 4) == 3 && !strcmp(small, "a=1"));
    assert(cookies_get(jar, SITE, small, 8) == 3 && !strcmp(small, "a=1") && small[8] == 'd');
    assert(cookies_get(jar, SITE, small, 9) == 8 && !strcmp(small, "a=1; b=2"));
    cookies_free(jar);

    jar = NULL;
    char field[4098], out[24 * 1024];
    memset(field, 'x', sizeof field);
    field[1] = '=';
    field[4097] = 0;
    cookies_set(&jar, SITE, field);
    assert(!jar);
    field[4096] = 0;
    for (char c = 'a'; c <= 'z'; ++c) {
        field[0] = c;
        cookies_set(&jar, SITE, field);
    }
    size_t n = cookies_get(jar, SITE, out, sizeof out);
    assert(n == 5 * 4096 + 4 * 2 && out[0] == 'v' && !strcmp(out + n - 4096, field));
    cookies_free(jar);

    jar = NULL;
    for (int i = 0; i < 256; ++i) {
        snprintf(field, sizeof field, "item%d=v", i);
        cookies_set(&jar, SITE, field);
    }
    cookies_get(jar, SITE, out, sizeof out);
    assert(!strncmp(out, "item192=v; ", 11) && strstr(out, "item255=v"));
    cookies_free(jar);
}

int main(void)
{
    validation();
    origins();
    paths();
    lifetime();
    limits();
    return 0;
}
