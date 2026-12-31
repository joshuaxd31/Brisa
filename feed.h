#ifndef BRISA_FEED_H
#define BRISA_FEED_H

#include "doc.h"

typedef struct Feed Feed;

/* Each successful call owns a new snapshot. Neither the response bytes nor
   the previous snapshot are needed after the call returns. */
Feed *feed_start(const Response *page);
Feed *feed_more(const Feed *previous, const volatile LONG *generation, LONG expected);
Feed *feed_retain(Feed *f);
void feed_free(Feed *f);
Doc *feed_document(const Feed *f, const WCHAR *url);
BOOL feed_has_more(const Feed *f);
int feed_count(const Feed *f);
int feed_dropped(const Feed *f); /* Cumulative evictions since feed_start. */
const char *feed_id(const Feed *f, int index); /* Borrowed until the last release. */

#endif
