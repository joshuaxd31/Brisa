#pragma once
#include "doc.h"

/* Borrow the original Lite response. All navigation links use ordinary GET. */
Doc *web_results(const Response *r,UINT cp);
BOOL web_same_page(const WCHAR *a,const WCHAR *b);

enum { REDDIT_LIMIT=16*1024 };
BOOL reddit_endpoint(const WCHAR *url);
void reddit_offer(Doc *d,const WCHAR *url);
Doc *reddit_preview(const Response *r);
