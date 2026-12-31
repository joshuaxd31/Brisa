#ifndef BRISA_TEXT_H
#define BRISA_TEXT_H

#include <stddef.h>
#include <windows.h>

UINT page_encoding(const unsigned char *data, size_t size, const WCHAR *mime);
int decode_text(UINT cp, const char *src, int len, WCHAR *dest, int cap);
BOOL address_url(const WCHAR *input, WCHAR out[4096]);
BOOL encode_query(const WCHAR *input, WCHAR *out, int cap);
/* Decode one JSON string without a terminator; reject embedded NUL. */
const char *json_utf16(const char *s,const char *end,WCHAR *out,int cap,int *length);

#endif
