#ifndef BRISA_COOKIES_H
#define BRISA_COOKIES_H

#include "net.h"

/* The network worker owns the jar and checks first-party context. Pass one
   Set-Cookie field value at a time. Start with a NULL jar. */
typedef struct Cookies Cookies;
void cookies_set(Cookies **jar, const WCHAR *url, const char *set_cookie);
/* Whole pairs only, in request order. Length excludes the terminating NUL. */
size_t cookies_get(Cookies *jar, const WCHAR *url, char *out, size_t cap);
void cookies_free(Cookies *jar);

#endif
