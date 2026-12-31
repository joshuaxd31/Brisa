#pragma once
#include <winsock2.h>
#include <windns.h>
#include "net.h"

enum { NET_IDLE_MS = 15000 };

typedef struct {
    __typeof__(&net_get) get;
    __typeof__(&net_free) release;
    __typeof__(&net_close) close;
} NetApi;

typedef const NetApi *(__cdecl *NetOpen)(PDNS_QUERY_COMPLETION_ROUTINE done);
/* Optional standalone export; the v1 table remains unchanged. */
typedef __typeof__(&net_post_json) NetPost;
