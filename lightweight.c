/* Experimental replacement for photo.c. See vendor/image/README.md. */
#include "photo.h"
#include <string.h>

enum {
    MAX_INPUT = 512 * 1024, MAX_LIVE = 1536 * 1024,
    MAX_SIDE = 4096, MAX_PIXELS = 512 * 1024, MAX_OUTPUT = 256 * 1024,
    STRIP_PIXELS = 4 * 1024 * 1024,
    LARGE_INPUT = 3 * 1024 * 1024, LARGE_SIDE = 16384,
    LARGE_PIXELS = 64 * 1024 * 1024, LARGE_OUTPUT = 1024 * 1024,
    PAGE_BYTES = 4096, BLOCKS = 24
};

/* Load once per worker, including caching a missing optional DLL. The
   returned VirtualAlloc buffer remains usable after worker shutdown. */
typedef BOOL (__cdecl *LargeDecode)(const BYTE *, size_t, int, int, Photo *);
typedef void (__cdecl *LargeClose)(void);
static struct {
    HMODULE module;
    DWORD owner;
    LargeDecode decode;
    LargeClose close;
} large;

static BOOL decode_large(const BYTE *data, size_t size, int w, int h, Photo *out)
{
    DWORD thread = GetCurrentThreadId();
    if (!large.owner) {
        large.owner = thread;
        HMODULE dll = LoadLibraryExW(L"brisa-image.dll", NULL,
            LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!dll) return FALSE;
        union { FARPROC proc; LargeDecode decode; LargeClose close; } fn;
        fn.proc = GetProcAddress(dll, "brisa_image_decode");
        LargeDecode run = fn.decode;
        fn.proc = GetProcAddress(dll, "brisa_image_close");
        if (!run || !fn.close) { FreeLibrary(dll); return FALSE; }
        large.module = dll;
        large.decode = run;
        large.close = fn.close;
    }
    return large.owner == thread && large.decode && large.decode(data, size, w, h, out);
}

/* One decode worker, as in loader.c. Charge whole pages, including the
   borrowed input and both allocations during a resize. Released Photos
   never touch the worker's bookkeeping. */
typedef struct { void *p; size_t bytes; } Block;
static Block blocks[BLOCKS];
static size_t available;
static volatile LONG busy;

static size_t pages(size_t n) { return (n + PAGE_BYTES - 1) & ~(size_t)(PAGE_BYTES - 1); }

static void *allocate(size_t n)
{
    if (!n || n > available) return NULL;
    n = pages(n);
    for (int i = 0; i < BLOCKS; ++i) {
        if (blocks[i].p) continue;
        void *p = VirtualAlloc(NULL, n, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (!p) return NULL;
        blocks[i] = (Block){p, n};
        available -= n;
        return p;
    }
    return NULL;
}

static void release(void *p)
{
    if (!p) return;
    for (int i = 0; i < BLOCKS; ++i) {
        if (blocks[i].p != p) continue;
        VirtualFree(p, 0, MEM_RELEASE);
        available += blocks[i].bytes;
        blocks[i] = (Block){0};
        return;
    }
}

static void *resize(void *old, size_t before, size_t after)
{
    void *p = allocate(after);
    if (p && old) {
        memcpy(p, old, min(before, after));
        release(old);
    }
    return p;
}

#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_ONLY_GIF
#define STBI_ONLY_BMP
#define STBI_NO_STDIO
#define STBI_NO_LINEAR
#define STBI_NO_THREAD_LOCALS
/* Keep stb's static setters defined without MinGW's emulated TLS runtime. */
#define STBI_THREAD_LOCAL
#define STBI_NO_FAILURE_STRINGS
#define STBI_MAX_DIMENSIONS LARGE_SIDE /* Header inspection; separate decode limits below. */
#define STBI_ASSERT(x) ((void)0)
#define STBI_MALLOC allocate
#define STBI_REALLOC_SIZED resize
#define STBI_FREE release
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-value"
#include "vendor/image/stb_image.h"
#pragma GCC diagnostic pop

typedef struct { unsigned b, g, r; } Sum;
typedef struct {
    int sw, sh, w, h, remaining;
    BYTE *dst;
    Sum *sums;
} Filter;

/* Composite before filtering so transparent RGB cannot tint its neighbors. */
static void flatten(BYTE *p, int width)
{
    for (; width; --width, p += 4) {
        unsigned a = p[3], r = p[0], b = p[2];
        if (a == 255) {
            p[0] = (BYTE)b;
            p[2] = (BYTE)r;
        } else {
            p[0] = (BYTE)(255 - a + (b * a + 127) / 255);
            p[1] = (BYTE)(255 - a + (p[1] * a + 127) / 255);
            p[2] = (BYTE)(255 - a + (r * a + 127) / 255);
            p[3] = 255;
        }
    }
}

/* Integer area average. Source pixels span w x h units and destination
   pixels span sw x sh. Each source row reaches at most two output rows;
   255 * STRIP_PIXELS fits in unsigned. A downscale can overwrite its input. */
static void filter_row(Filter *f, BYTE *src)
{
    flatten(src, f->sw);
    if (!f->sums) return; /* Native-size rows are already in the output. */
    int left = f->w, dy = min(f->remaining, f->h);
    unsigned area = f->sw * f->sh;
    for (int x = 0; x < f->w; ++x) {
        Sum row = {0}, *s = f->sums + x;
        for (int need = f->sw; need;) {
            int dx = min(need, left);
            row.b += src[0] * dx;
            row.g += src[1] * dx;
            row.r += src[2] * dx;
            need -= dx;
            left -= dx;
            if (!left) { left = f->w; src += 4; }
        }
        s->b += row.b * dy;
        s->g += row.g * dy;
        s->r += row.r * dy;
        if (dy == f->remaining) {
            f->dst[0] = (BYTE)((s->b + area / 2) / area);
            f->dst[1] = (BYTE)((s->g + area / 2) / area);
            f->dst[2] = (BYTE)((s->r + area / 2) / area);
            f->dst[3] = 255;
            f->dst += 4;
            s->b = row.b * (f->h - dy);
            s->g = row.g * (f->h - dy);
            s->r = row.r * (f->h - dy);
        }
    }
    f->remaining -= f->h;
    if (f->remaining <= 0) f->remaining += f->sh;
}

#ifdef BRISA_LIGHT
/* The complete compressed input is already in memory. Give each progressive
   scan its own bit reader and Huffman tables. Advancing them in lockstep lets
   us reconstruct one MCU row of coefficients, including successive bit
   refinements, before discarding it. No replay from the start of the file. */
enum { SCAN_LIMIT = 12 };
typedef struct { stbi__jpeg state; stbi__context input; } Scan;
typedef struct { Scan *scan[SCAN_LIMIT]; int count; short *coeff[3]; } Progressive;

static BOOL all_components(const stbi__jpeg *j)
{
    if (j->scan_n != j->s->img_n) return FALSE;
    unsigned mask = 0;
    for (int k = 0; k < j->scan_n; ++k) mask |= 1u << j->order[k];
    return mask == (1u << j->scan_n) - 1;
}

static BOOL index_scans(stbi__jpeg *j, Progressive *p)
{
    int m = stbi__get_marker(j);
    while (!stbi__EOI(m)) {
        if (!stbi__SOS(m)) {
            if (!stbi__process_marker(j, m)) return FALSE;
            m = stbi__get_marker(j);
            continue;
        }
        if (p->count == SCAN_LIMIT || !stbi__process_scan_header(j)) return FALSE;
        /* All luminance/chroma DC values together and one component per AC scan.
           Other legal scan orders use the original decoder. */
        if (j->spec_start == 0) {
            if (j->spec_end || !all_components(j)) return FALSE;
        } else if (!p->count || j->scan_n != 1) return FALSE;
        Scan *s = allocate(sizeof *s);
        if (!s) return FALSE;
        p->scan[p->count++] = s;
        s->input = *j->s;
        s->state = *j;
        s->state.s = &s->input;
        stbi__jpeg_reset(&s->state);
        do { m = stbi__skip_jpeg_junk_at_end(j); } while (STBI__RESTART(m));
        s->input.img_buffer_end = j->s->img_buffer;
    }
    return p->count > 0;
}

static BOOL next_mcu(stbi__jpeg *j, BOOL more)
{
    if (!--j->todo && more) {
        if (j->code_bits < 24) stbi__grow_buffer_unsafe(j);
        if (!STBI__RESTART(j->marker)) return FALSE;
        stbi__jpeg_reset(j);
    }
    return TRUE;
}

static BOOL progressive_row(stbi__jpeg *j, Progressive *p, int band)
{
    for (int n = 0; n < j->s->img_n; ++n)
        memset(p->coeff[n], 0, j->img_comp[n].w2 * j->img_comp[n].v * 8 * sizeof(short));
    for (int i = 0; i < p->count; ++i) {
        stbi__jpeg *s = &p->scan[i]->state;
        if (!s->spec_start) {
            /* DC predictors follow interleaved MCU order, with edge padding. */
            for (int x = 0; x < j->img_mcu_x; ++x) {
                for (int k = 0; k < s->scan_n; ++k) {
                    int n = s->order[k], h = j->img_comp[n].h, v = j->img_comp[n].v;
                    int stride = j->img_comp[n].w2 / 8;
                    for (int y = 0; y < v; ++y) for (int b = 0; b < h; ++b) {
                        short *block = p->coeff[n] + 64 * (y * stride + x * h + b);
                        if (!stbi__jpeg_decode_block_prog_dc(s, block, s->huff_dc + s->img_comp[n].hd, n)) return FALSE;
                    }
                }
                if (!next_mcu(s, x + 1 < j->img_mcu_x || band + 1 < j->img_mcu_y)) return FALSE;
            }
        } else {
            /* AC scans visit only actual blocks, in raster order. A marker
               can already be in the lookahead while bits remain to decode. */
            int n = s->order[0], ha = s->img_comp[n].ha, v = j->img_comp[n].v;
            int w = (j->img_comp[n].x + 7) / 8, h = (j->img_comp[n].y + 7) / 8;
            for (int y = 0; y < v && band * v + y < h; ++y) for (int x = 0; x < w; ++x) {
                short *block = p->coeff[n] + 64 * (y * (j->img_comp[n].w2 / 8) + x);
                if (!stbi__jpeg_decode_block_prog_ac(s, block, s->huff_ac + ha, s->fast_ac[ha]) ||
                    !next_mcu(s, x + 1 < w || band * v + y + 1 < h)) return FALSE;
            }
        }
    }
    for (int n = 0; n < j->s->img_n; ++n) {
        int stride = j->img_comp[n].w2, v = j->img_comp[n].v;
        BYTE *dst = j->img_comp[n].data + (band & 1) * v * 8 * stride;
        for (int y = 0; y < v; ++y) for (int x = 0; x < stride; x += 8) {
            short *block = p->coeff[n] + (y * stride + x) * 8;
            stbi__jpeg_dequantize(block, j->dequant[j->img_comp[n].tq]);
            j->idct_block_kernel(dst + y * stride * 8 + x, stride, block);
        }
    }
    return TRUE;
}

/* The header probe parsed SOF and any earlier tables. Unsupported layouts
   retain the full-plane path when the original allocation fits. */
static BOOL strip_scan(stbi__jpeg *j, int mx, int my, int nx, int ny, Progressive *p)
{
    /* A single-component scan has one block per MCU, including for DC
       refinement and restart counting. Keep unusual factors on the old path. */
    if (j->s->img_n == 1 ? (mx != 1 || my != 1) : (mx > 2 || my > 2)) return FALSE;
    if (j->progressive) {
        if (!index_scans(j, p)) {
            while (p->count) release(p->scan[--p->count]);
            return FALSE;
        }
    } else {
        for (;;) {
            int m = stbi__get_marker(j);
            if (stbi__SOS(m)) break;
            if (!stbi__process_marker(j, m)) return FALSE;
        }
        if (!stbi__process_scan_header(j) || !all_components(j)) return FALSE;
    }
    j->img_h_max = mx; j->img_v_max = my;
    j->img_mcu_x = nx; j->img_mcu_y = ny;
    for (int k = 0; k < j->s->img_n; ++k) {
        int h = j->img_comp[k].h, v = j->img_comp[k].v;
        j->img_comp[k].x = (j->s->img_x * h + mx - 1) / mx;
        j->img_comp[k].y = (j->s->img_y * v + my - 1) / my;
        j->img_comp[k].w2 = nx * h * 8;
        j->img_comp[k].h2 = min(ny, 2) * v * 8;
    }
    stbi__setup_jpeg(j);
    stbi__jpeg_reset(j);
    return TRUE;
}

/* Two alternating MCU rows keep the adjacent chroma samples required at
   strip boundaries. Restart markers count MCUs across rows, not per strip. */
static BOOL strip_decode(stbi__jpeg *j, int band)
{
    STBI__SIMD_ALIGN(short, block[64]);
    for (int i = 0; i < j->img_mcu_x; ++i) {
        for (int k = 0; k < j->scan_n; ++k) {
            int n = j->order[k], ha = j->img_comp[n].ha, hd = j->img_comp[n].hd;
            int h = j->img_comp[n].h, v = j->img_comp[n].v, stride = j->img_comp[n].w2;
            BYTE *base = j->img_comp[n].data + ((band & 1) * v * stride + i * h) * 8;
            for (int y = 0; y < v; ++y) for (int x = 0; x < h; ++x) {
                if (!stbi__jpeg_decode_block(j, block, &j->huff_dc[hd], &j->huff_ac[ha],
                        j->fast_ac[ha], n, j->dequant[j->img_comp[n].tq])) return FALSE;
                j->idct_block_kernel(base + (y * stride + x) * 8, stride, block);
            }
        }
        if (!next_mcu(j, i + 1 < j->img_mcu_x || band + 1 < j->img_mcu_y)) return FALSE;
    }
    return TRUE;
}
#endif

/* Use the pinned stb JPEG component decoder and its JFIF resamplers.
   Convert one row at a time instead of building a full-size RGBA copy
   alongside the planes. The per-call block list owns all scratch. */
static BYTE *jpeg_rows(stbi__jpeg *j, Filter *f, BOOL *fallback)
{
    /* Size padded MCU rows before touching any coefficient pages. */
    stbi__context *ctx = j->s;
    if (ctx->img_n != 1 && ctx->img_n != 3) return NULL;
    int mx = 1, my = 1;
    for (int k = 0; k < ctx->img_n; ++k) {
        mx = max(mx, j->img_comp[k].h);
        my = max(my, j->img_comp[k].v);
    }
    int nx = (f->sw + 8 * mx - 1) / (8 * mx);
    int ny = (f->sh + 8 * my - 1) / (8 * my);
    BOOL strips = FALSE;
#ifdef BRISA_LIGHT
    Progressive prog = {0};
    if (f->sw * f->sh >= (j->progressive ? 65536 : 32768))
        strips = strip_scan(j, mx, my, nx, ny, &prog);
#endif
    if (!strips && f->sw * f->sh > MAX_PIXELS) { *fallback = TRUE; return NULL; }
    size_t planes = 0, coeffs = 0;
    for (int k = 0; k < ctx->img_n; ++k) {
        size_t n = nx * (strips ? min(2, ny) : ny) * 64 * j->img_comp[k].h * j->img_comp[k].v;
        planes += pages(n + 15);
        if (j->progressive) coeffs += strips ? pages(16 * j->img_comp[k].w2 * j->img_comp[k].v) : pages(2 * n + 15);
    }
    size_t output = pages(4 * f->w * f->h) + pages((f->sw + 3) * ctx->img_n);
    if (f->sums) output += pages(4 * f->sw);
    if (planes + (strips ? coeffs + output : max(coeffs, output)) > available) {
        *fallback = TRUE;
        return NULL;
    }

    if (strips) {
        for (int k = 0; k < ctx->img_n; ++k) {
            j->img_comp[k].data = allocate(j->img_comp[k].w2 * j->img_comp[k].h2 + 15);
            if (!j->img_comp[k].data) return NULL;
#ifdef BRISA_LIGHT
            if (j->progressive) {
                prog.coeff[k] = allocate(16 * j->img_comp[k].w2 * j->img_comp[k].v);
                if (!prog.coeff[k]) return NULL;
            }
#endif
        }
    } else {
        stbi__rewind(ctx);
        memset(j, 0, sizeof *j);
        j->s = ctx;
        stbi__setup_jpeg(j);
        if (!stbi__decode_jpeg_image(j) || ctx->img_x != (unsigned)f->sw ||
            ctx->img_y != (unsigned)f->sh || (ctx->img_n != 1 && ctx->img_n != 3)) return NULL;
        for (int k = 0; k < ctx->img_n; ++k) release(j->img_comp[k].raw_coeff);
    }
    BYTE *pixels = allocate(4 * f->w * f->h);
    BYTE *row = f->sums ? allocate(4 * f->sw) : pixels;
    BYTE *lines = allocate((f->sw + 3) * ctx->img_n);
    if (!pixels || !row || !lines) return NULL;
    f->dst = pixels;
#ifdef BRISA_LIGHT
    int loaded = 0;
#endif
    for (int y = 0; y < f->sh; ++y) {
#ifdef BRISA_LIGHT
        /* Delay the last line of each band until its neighbor is present. */
        if (strips && loaded < ny && y + 1 >= loaded * my * 8) {
            if (j->progressive) {
                if (!progressive_row(j, &prog, loaded)) { *fallback = TRUE; return NULL; }
            } else if (!strip_decode(j, loaded)) return NULL;
            ++loaded;
        }
#endif
        BYTE *c[3];
        for (int k = 0; k < ctx->img_n; ++k) {
            int hs = j->img_h_max / j->img_comp[k].h;
            int vs = j->img_v_max / j->img_comp[k].v;
            int w = j->img_comp[k].x, stride = j->img_comp[k].w2;
            int iy = y / vs, other = iy + ((y & 1) ? 1 : -1);
            if (other < 0 || other >= j->img_comp[k].y) other = iy;
            if (strips) { iy %= j->img_comp[k].h2; other %= j->img_comp[k].h2; }
            BYTE *a = j->img_comp[k].data + iy * stride;
            BYTE *b = j->img_comp[k].data + other * stride;
            BYTE *tmp = lines + k * (f->sw + 3);
            if (hs == 1 && vs == 1) c[k] = a;
            else if (hs == 2 && vs == 2) c[k] = j->resample_row_hv_2_kernel(tmp, a, b, w, hs);
            else if (hs == 2 && vs == 1) c[k] = stbi__resample_row_h_2(tmp, a, b, w, hs);
            else if (hs == 1 && vs == 2) c[k] = stbi__resample_row_v_2(tmp, a, b, w, hs);
            else c[k] = stbi__resample_row_generic(tmp, a, b, w, hs);
        }
        if (ctx->img_n == 3 && j->rgb != 3 && (j->app14_color_transform != 0 || j->jfif)) {
            j->YCbCr_to_RGB_kernel(row, c[0], c[1], c[2], f->sw, 4);
        } else {
            if (ctx->img_n == 1) c[1] = c[2] = c[0];
            for (int x = 0; x < f->sw; ++x) {
                for (int k = 0; k < 3; ++k) row[4*x+k] = c[k][x];
                row[4*x+3] = 255;
            }
        }
        filter_row(f, row);
        if (!f->sums) row += 4 * f->sw;
    }
    if (strips && !j->progressive) {
        if (j->marker == STBI__MARKER_none) j->marker = stbi__skip_jpeg_junk_at_end(j);
        int m = stbi__get_marker(j);
        if (STBI__RESTART(m)) m = stbi__get_marker(j);
        if (!stbi__EOI(m)) { *fallback = TRUE; return NULL; }
    }
    return pixels;
}

#ifdef BRISA_LIGHT
/* The app already links zlib for HTTP. Use its bounded inflate interface for
   static RGB8 and RGBA8 PNGs that would otherwise need WIC. Never retain the full
   raster: the next scanline only needs the previous uncomposited bytes. */
#include "vendor/net/zlib-1.4/zlib.h"

static voidpf png_alloc(voidpf opaque, uInt n, uInt size)
{
    (void)opaque;
    return size && n <= available / size ? allocate((size_t)n * size) : NULL;
}

static void png_free(voidpf opaque, voidpf p)
{
    (void)opaque;
    release(p);
}

static unsigned be32(const BYTE *p)
{
    return (unsigned)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3];
}

/* Chunk boundaries can split a scanline or the final zlib checksum. Feed
   validated consecutive IDAT payloads directly from the HTTP buffer. */
typedef struct { const BYTE *next, *end; z_stream z; } PngStream;

static int inflate_row(PngStream *png, BYTE *out, unsigned length)
{
    z_stream *z = &png->z;
    z->next_out = out;
    z->avail_out = length;
    while (z->avail_out) {
        while (!z->avail_in && png->next < png->end) {
            z->avail_in = be32(png->next);
            z->next_in = (Bytef *)(png->next + 8);
            png->next += z->avail_in + 12;
        }
        int rc = inflate(z, Z_NO_FLUSH);
        if (rc != Z_OK) return rc;
    }
    return Z_OK;
}

static BYTE *png_rows(const BYTE *data, unsigned size, Filter *f)
{
    /* stbi__png_info has validated the signature and IHDR. Keep the simple
       case narrow, including a CRC check and consecutive IDATs. */
    if (size < 45 || be32(data+8) != 13 || memcmp(data+12, "IHDR", 4) ||
        data[24] != 8 || (data[25] != 2 && data[25] != 6) || data[26] || data[27] || data[28] ||
        crc32(0, data+12, 17) != be32(data+29)) return NULL;
    PngStream png = {.z={.zalloc=png_alloc, .zfree=png_free}};
    unsigned used = 0, offset = 33;
    BOOL ended = FALSE;
    for (;;) {
        if (size - offset < 12) return NULL;
        unsigned len = be32(data + offset);
        const BYTE *tag = data + offset + 4;
        if (len > size - offset - 12 || crc32(0, tag, len+4) != be32(tag+4+len)) return NULL;
        offset += len + 12;
        if (!memcmp(tag, "IDAT", 4)) {
            if (ended) return NULL;
            if (!png.next) png.next = tag - 4;
            png.end = data + offset;
            used += len;
        } else if (!memcmp(tag, "IEND", 4)) {
            if (len || offset != size || !used) return NULL;
            break;
        } else {
            if (!(tag[0] & 32) || !memcmp(tag, "acTL", 4) || !memcmp(tag, "tRNS", 4)) return NULL;
            if (png.next) ended = TRUE;
        }
    }

    int channels = data[25] == 2 ? 3 : 4, stride = channels * f->sw;
    BYTE *scan = allocate(4 * f->sw + 1), *prev = allocate(stride);
    BYTE *pixels = allocate(4 * f->w * f->h);
    if (!scan || !prev || !pixels) return NULL;
    if (inflateInit(&png.z) != Z_OK) return NULL;
    f->dst = pixels;
    BOOL ok = FALSE;
    for (int y = 0; y < f->sh; ++y) {
        int rc = inflate_row(&png, scan, stride + 1);
        if (png.z.avail_out || scan[0] > 4 || (rc != Z_OK && rc != Z_STREAM_END)) break;
        BYTE *row = scan + 1;
        for (int i = 0; i < stride; ++i) {
            int a = i < channels ? 0 : row[i-channels], b = prev[i];
            int c = i < channels ? 0 : prev[i-channels];
            switch (scan[0]) {
            case 1: row[i] += a; break;
            case 2: row[i] += b; break;
            case 3: row[i] += (a + b) / 2; break;
            case 4: row[i] += stbi__paeth(a, b, c); break;
            }
        }
        memcpy(prev, row, stride);
        /* Expand backward after preserving the still-packed predictor row. */
        if (channels == 3) for (int x = f->sw - 1; x >= 0; --x) {
            row[4*x+2] = row[3*x+2]; row[4*x+1] = row[3*x+1];
            row[4*x] = row[3*x]; row[4*x+3] = 255;
        }
        filter_row(f, row);
        if (!f->sums) memcpy(pixels + y * 4 * f->sw, row, 4 * f->sw);
        if (y + 1 == f->sh) {
            /* Require the checksum and reject additional decompressed data. */
            if (rc == Z_OK) rc = inflate_row(&png, scan, 1);
            ok = rc == Z_STREAM_END && png.z.total_in == used &&
                 png.z.total_out == (unsigned)(stride + 1) * f->sh;
        }
    }
    inflateEnd(&png.z);
    return ok ? pixels : NULL;
}
#endif

static unsigned le32(const BYTE *p)
{
    return p[0] | p[1] << 8 | p[2] << 16 | (unsigned)p[3] << 24;
}

static BOOL decode(const BYTE *data, int size, int max_w, int max_h, Photo *out, BOOL *fallback)
{
    /* Leave WebP feature and canvas checks to the optional decoder. */
    if (!memcmp(data, "RIFF", 4) && !memcmp(data + 8, "WEBP", 4)) {
        *fallback = TRUE;
        return FALSE;
    }
    /* Avoid allocating JPEG tables just to identify each tiny PNG icon. */
    stbi__context ctx;
    stbi__start_mem(&ctx, data, size);
    stbi_info_res info = {0};
    stbi__jpeg *jpeg = NULL;
    if (data[0] == 0xff && data[1] == 0xd8) {
        jpeg = allocate(sizeof *jpeg);
        if (!jpeg) return FALSE;
        jpeg->s = &ctx;
        if (!stbi__jpeg_info_raw(jpeg, &info.x, &info.y, &info.comp)) return FALSE;
        info.type = STBI_type_jpeg;
    } else if (data[0] == 0x89 && size >= 33) stbi__png_info(&ctx, &info);
    else if (data[0] == 'G') stbi__gif_info(&ctx, &info);
    else if (data[0] == 'B') stbi__bmp_info(&ctx, &info);
    int sw = info.x, sh = info.y;
    if (!info.type || info.is_iphone_png || sw < 1 || sw > LARGE_SIDE ||
        sh < 1 || sh > LARGE_SIDE || sw * sh > LARGE_PIXELS) return FALSE;
    BOOL scalable = jpeg || info.type == STBI_type_png;
    if (scalable && sw * sh > 1024 * 1024 && (jpeg ? jpeg->progressive : data[28]))
        return FALSE; /* Same cached-frame limit as photo.c. */
    int w = min(sw, max_w), h = min(sh, max_h);
    if (w * sh < h * sw) h = max(1, (w * sh + sw / 2) / sw);
    else w = max(1, (h * sw + sh / 2) / sh);
    if (w * h > LARGE_OUTPUT) return FALSE;
    BOOL row_png = FALSE, row_jpeg = FALSE;
#ifdef BRISA_LIGHT
    row_jpeg = jpeg && (ctx.img_n == 1 || ctx.img_n == 3) && sw * sh <= STRIP_PIXELS;
    /* The row filter uses bounded unsigned sums (255 * 1048576). Keep the
       existing WIC fallback for PNGs rejected by this narrow fast path. */
    row_png = info.type == STBI_type_png && size <= MAX_INPUT && sw * sh <= 1024 * 1024 &&
              !data[28] && data[24] == 8 && (data[25] == 2 || data[25] == 6);
#endif
    if (size > MAX_INPUT || sw > MAX_SIDE || sh > MAX_SIDE ||
        (sw * sh > MAX_PIXELS && !row_png && !row_jpeg) || w * h > MAX_OUTPUT) {
        *fallback = scalable;
        return FALSE;
    }
    if (info.is_16_bit) return FALSE;
    if (info.type == STBI_type_bmp) {
        /* stb tolerates missing BMP rows. Require the complete padded raster. */
        if (size < 26) return FALSE;
        int i = le32(data + 14) == 12 ? 24 : 28;
        if (size < i + 2) return FALSE;
        unsigned bpp = data[i] + 256u * data[i+1], offset = le32(data + 10);
        if (!bpp || bpp > 32 || offset > (unsigned)size ||
            (sw * bpp + 31) / 32 * 4 * sh > (unsigned)size - offset) return FALSE;
    }

    Filter f = {sw, sh, w, h, sh, NULL, NULL};
    if (w != sw || h != sh) {
        f.sums = allocate(w * sizeof *f.sums);
        if (!f.sums) return FALSE;
    }

    BYTE *pixels;
    if (jpeg) {
        BOOL progressive = jpeg->progressive;
        pixels = jpeg_rows(jpeg, &f, fallback);
        if (!pixels) {
            /* Some progressive JPEGs split DC scans by component. Retry a
               complete stream through WIC after releasing the stb scratch. */
            if (progressive && data[size-2] == 0xff && data[size-1] == 0xd9) *fallback = TRUE;
            return FALSE;
        }
    } else {
        stbi__rewind(&ctx);
        size_t need = pages(4 * sw * sh);
        /* RGB(A) PNG keeps the inflated scanlines through unfiltering. */
        if (info.type == STBI_type_png && (data[25] == 2 || data[25] == 6))
            need += pages((sw * (data[25] == 2 ? 3 : 4) + 1) * sh);
#ifdef BRISA_LIGHT
        if (row_png && (need > available || need >= 128 * 1024)) {
            if ((pixels = png_rows(data, size, &f))) {
                *out = (Photo){w, h, pixels};
                return TRUE;
            }
            /* A tRNS chunk or unsupported row layout can still work via
               stb. Restore the original budget and filter before retry. */
            for (int i = 0; i < BLOCKS; ++i)
                if (blocks[i].p != f.sums) release(blocks[i].p);
            if (f.sums) memset(f.sums, 0, w * sizeof *f.sums);
            f.remaining = sh;
        }
#endif
        if (need > available) {
            *fallback = scalable;
            return FALSE;
        }
        stbi__result_info ri = {0};
        int x, y, n;
        if (info.type == STBI_type_png) pixels = stbi__png_load(&ctx, &x, &y, &n, 4, &ri);
        else if (info.type == STBI_type_gif) pixels = stbi__gif_load(&ctx, &x, &y, &n, 4, &ri);
        else if (info.type == STBI_type_bmp) pixels = stbi__bmp_load(&ctx, &x, &y, &n, 4, &ri);
        else return FALSE;
        if (!pixels || x != sw || y != sh || ri.bits_per_channel > 8) return FALSE;
        f.dst = pixels;
        for (int row = 0; row < sh; ++row) filter_row(&f, pixels + 4 * sw * row);
        size_t keep = pages(4 * w * h), total = pages(4 * sw * sh);
        if (keep < total && !VirtualFree(pixels + keep, total - keep, MEM_DECOMMIT)) return FALSE;
    }
    *out = (Photo){w, h, pixels};
    return TRUE;
}

BOOL photo_decode(const unsigned char *data, size_t size, int max_w, int max_h, Photo *out)
{
    if (!out) return FALSE;
    *out = (Photo){0};
    if (!data || size < 13 || size > LARGE_INPUT || max_w < 1 || max_h < 1 ||
        InterlockedCompareExchange(&busy, 1, 0)) return FALSE;
    /* Oversized files only need header scratch before handoff. */
    available = size > MAX_INPUT ? 64 * 1024 : MAX_LIVE - pages(size);
    BOOL fallback = FALSE;
    BOOL ok = decode(data, (int)size, max_w, max_h, out, &fallback);
    for (int i = 0; i < BLOCKS; ++i) {
        if (blocks[i].p && blocks[i].p != out->pixels) VirtualFree(blocks[i].p, 0, MEM_RELEASE);
        blocks[i] = (Block){0};
    }
    if (fallback) ok = decode_large(data, size, max_w, max_h, out);
    InterlockedExchange(&busy, 0);
    return ok;
}

void photo_free(Photo *photo)
{
    if (!photo) return;
    if (photo->pixels) VirtualFree(photo->pixels, 0, MEM_RELEASE);
    *photo = (Photo){0};
}

void photo_close(void)
{
    if (InterlockedCompareExchange(&busy, 1, 0)) return;
    if (large.owner == GetCurrentThreadId()) {
        if (large.module) {
            large.close();
            FreeLibrary(large.module);
        }
        memset(&large, 0, sizeof large);
    }
    InterlockedExchange(&busy, 0);
}
