#ifndef BRISA_PHOTO_H
#define BRISA_PHOTO_H

#include <windows.h>
#include <stddef.h>

/* Top-down, tightly packed BGRX on white. A by-value handoff moves ownership. */
typedef struct { int w, h; void *pixels; } Photo;

/* Decode into an empty Photo on the COM worker. Failure leaves it empty. */
BOOL photo_decode(const unsigned char *data, size_t size, int max_w, int max_h, Photo *out);
void photo_free(Photo *photo);  /* Any thread. */
void photo_close(void);         /* On the worker, before CoUninitialize. */

#endif
