#pragma once
#include "doc.h"

typedef struct { const char *s; int n; } Slice;
typedef struct CssElement {
    const struct CssElement *parent;
    Slice tag,id,classes;
} CssElement;
typedef struct {
    Paint paint;
    int format, top, right, bottom, left, width, height;
    BOOL hidden, unmarked;
    BOOL solid, action;
    WCHAR icon;
    unsigned short ratio; /* Percentage spacer: height per 1000 units of width. */
    unsigned char positioned; /* Absolute or fixed, for narrow complementary content. */
} CssStyle;

/* Selector names borrow the input bytes only until the HTML scan completes. */
typedef struct Css Css;
BOOL css_screen(const char *s,int n,int width);
void css_add(Css **sheet,const char *s,int n,BOOL external,int width);
/* Mark the HTML pages still referenced by compiled selector names. */
void css_pin(const Css *sheet,const char *base,int length,unsigned char *pages,int page_size);
void css_apply(Css *sheet,Css *document,const CssElement *element,Slice attr,const CssStyle *parent,CssStyle *style);
void css_free(Css *sheet);
