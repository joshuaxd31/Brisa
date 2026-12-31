#pragma once
#include "net.h"
#include "script.h"

typedef struct {
    char *html, *css, *js;
    int html_len, css_len, js_len;
    ScriptModules *modules;
} Resources;

void resources_get(Resources *res, Response *page, UINT cp, PageRequest *request,const volatile LONG *generation, LONG expected,int width);
void resources_free(Resources *res);
