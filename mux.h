#ifndef BRISA_MUX_H
#define BRISA_MUX_H

#include <windows.h>
#include <stddef.h>

enum { MUX_FRAGMENT_LIMIT=4*1024*1024 };

typedef struct {
    unsigned long long source, offset; /* first byte in source and virtual file */
    unsigned size, track;              /* 0 = AVC, 1 = AAC */
} Segment;

typedef struct {
    unsigned char *header;
    unsigned head_size, count;
    unsigned long long size;
    Segment *parts;
    unsigned sample_size[2]; /* Per-track trex fallback when tfhd and trun omit it. */
} Mux;

/* Pass fresh storage and aligned, single-track ftyp/moov/sidx prefixes.
   Both flat indexes must fit in the first 128 KiB of their streams. Limits:
   8192 parts total, 4 MiB per part. No input pointers retained; failure
   leaves out empty. Free a successful result before reusing it. */
BOOL mux_start(Mux *out, const unsigned char *v, size_t nv, const unsigned char *a, size_t na);
/* Patch a complete [styp] moof/mdat pair in place before serving any slice.
   Use number = i + 1 for parts[i], even on seeks. Failure preserves bytes. */
BOOL mux_fragment(const Mux *mux, unsigned char *buf, size_t len, unsigned track, unsigned number);
void mux_free(Mux *mux);

#endif
