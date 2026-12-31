#define COBJMACROS
#include "photo.h"
#include <wincodec.h>
#include <string.h>

enum {
    MAX_INPUT = 64 * 1024 * 1024,
    MAX_SIDE = 16384,
    MAX_PIXELS = 64 * 1024 * 1024,
    CACHE_PIXELS = 1024 * 1024,
    GIF_PIXELS = 2 * CACHE_PIXELS,
    MAX_OUTPUT_PIXELS = 16 * 1024 * 1024
};

static IWICImagingFactory *factory;

void photo_close(void)
{
    if (factory) IWICImagingFactory_Release(factory);
    factory = NULL;
}

void photo_free(Photo *photo)
{
    if (!photo) return;
    if (photo->pixels) VirtualFree(photo->pixels, 0, MEM_RELEASE);
    *photo = (Photo){0};
}

static BOOL valid_size(UINT w, UINT h, UINT limit)
{
    return w && h && w <= MAX_SIDE && h <= MAX_SIDE && w * h <= limit;
}

static UINT be16(const BYTE *p) { return p[0] * 256u + p[1]; }
static UINT le16(const BYTE *p) { return p[1] * 256u + p[0]; }
static UINT le32(const BYTE *p) { return le16(p) | le16(p + 2) << 16; }

/* Only single-scan baseline JPEG gets the streaming budget. Skip complete
   marker segments so embedded thumbnails cannot masquerade as the frame. */
static BOOL jpeg_size(const BYTE *p, size_t n, UINT *limit)
{
    UINT components = 0, w = 0, h = 0;
    size_t i = 2;
    *limit = CACHE_PIXELS;
    while (i < n && p[i] == 0xff) {
        while (i < n && p[i] == 0xff) ++i;
        if (n - i < 3) return FALSE;
        BYTE marker = p[i++];
        UINT len = be16(p + i);
        if (len < 2 || len > n - i) return FALSE;
        if (marker == 0xda) {
            if (len < 6 || !components) return FALSE;
            if (p[i + 2] != components) *limit = CACHE_PIXELS;
            return valid_size(w, h, *limit);
        }
        if (marker >= 0xc0 && marker <= 0xcf && marker != 0xc4 && marker != 0xcc) {
            if (components || len < 8 || marker > 0xc2) return FALSE;
            h = be16(p + i + 3);
            w = be16(p + i + 5);
            components = p[i + 7];
            if (!components || len != 8 + 3 * components) return FALSE;
            if (marker == 0xc0) *limit = MAX_PIXELS;
        }
        i += len;
    }
    return FALSE;
}

/* WIC can cache a whole frame before CopyPixels. Check the encoded canvas
   before initialization and apply the same budget to the reported frame. */
static const GUID *container(const BYTE *p, size_t n, UINT *limit)
{
    if (n < 12) return NULL;
    *limit = CACHE_PIXELS;
    if (!memcmp(p, "\xff\xd8\xff", 3))
        return jpeg_size(p, n, limit) ? &GUID_ContainerFormatJpeg : NULL;
    if (n >= 33 && !memcmp(p, "\x89PNG\r\n\x1a\n", 8)) {
        if (memcmp(p + 12, "IHDR", 4) || be16(p + 16) || be16(p + 20)) return NULL;
        if (!p[28]) *limit = MAX_PIXELS; /* Adam7 buffers partial rows across passes. */
        return valid_size(be16(p + 18), be16(p + 22), *limit) ? &GUID_ContainerFormatPng : NULL;
    }
    if (n >= 26 && !memcmp(p, "BM", 2)) {
        if (le32(p + 14) == 12)
            return valid_size(le16(p + 18), le16(p + 20), *limit) ? &GUID_ContainerFormatBmp : NULL;
        if (n < 54 || le32(p + 14) < 40) return NULL;
        UINT h = le32(p + 22), compression = le32(p + 30);
        if (h & 0x80000000u) h = 0u - h;
        if (compression == BI_RGB || compression == BI_BITFIELDS) *limit = MAX_PIXELS;
        return valid_size(le32(p + 18), h, *limit) ? &GUID_ContainerFormatBmp : NULL;
    }
    if (!memcmp(p, "GIF87a", 6) || !memcmp(p, "GIF89a", 6)) {
        *limit = GIF_PIXELS;
        if (valid_size(le16(p + 6), le16(p + 8), *limit))
            return &GUID_ContainerFormatGif;
    }
    if (n >= 25 && !memcmp(p, "RIFF", 4) && !memcmp(p + 8, "WEBP", 4)) {
        /* Some WebP codecs allocate their canvas during Initialize. */
        UINT w, h;
        if (!memcmp(p + 12, "VP8L", 4)) {
            w = 1u + (p[21] | (p[22] & 63) << 8);
            h = 1u + (p[22] >> 6 | p[23] << 2 | (p[24] & 15) << 10);
        } else if (n >= 30 && !memcmp(p + 12, "VP8 ", 4)) {
            w = p[26] | (p[27] & 63) << 8;
            h = p[28] | (p[29] & 63) << 8;
        } else if (n >= 30 && !memcmp(p + 12, "VP8X", 4)) {
            w = 1u + (p[24] | p[25] << 8 | p[26] << 16);
            h = 1u + (p[27] | p[28] << 8 | p[29] << 16);
        } else return NULL;
        if (valid_size(w, h, *limit)) return &GUID_ContainerFormatWebp;
    }
    return NULL;
}

/* Keep conversion scratch small even if WIC needs a separate input buffer. */
static BOOL copy_rows(IWICBitmapSource *src, UINT w, UINT h, BYTE *dst)
{
    const UINT stride = 4 * w, rows = (256 * 1024) / stride;
    for (UINT y = 0; y < h; y += rows) {
        UINT count = h - y < rows ? h - y : rows;
        WICRect rect = {0, (INT)y, (INT)w, (INT)count};
        if (FAILED(IWICBitmapSource_CopyPixels(src, &rect, stride, count * stride, dst)))
            return FALSE;
        /* Premultiplied color over white: C' = C + (255 - A). */
        for (UINT i = 0; i < count * w; ++i, dst += 4) {
            if (dst[3] == 255) continue;
            BYTE white = 255 - dst[3];
            dst[0] += white;
            dst[1] += white;
            dst[2] += white;
            dst[3] = 255;
        }
    }
    return TRUE;
}

BOOL photo_decode(const unsigned char *data, size_t size, int max_w, int max_h, Photo *out)
{
    IWICStream *stream = NULL;
    IWICBitmapDecoder *decoder = NULL;
    IWICBitmapFrameDecode *frame = NULL;
    IWICBitmapScaler *scaler = NULL;
    IWICBitmapSource *converted = NULL, *src;
    UINT sw, sh, w, h, limit;
    BOOL ok = FALSE;

    if (!out) return FALSE;
    *out = (Photo){0};
    if (!data || size > MAX_INPUT || max_w <= 0 || max_h <= 0) return FALSE;
    const GUID *format = container(data, size, &limit);
    if (!format) return FALSE;
    if (!factory && FAILED(CoCreateInstance(&CLSID_WICImagingFactory, NULL,
            CLSCTX_INPROC_SERVER, &IID_IWICImagingFactory, (void **)&factory))) return FALSE;

    /* The memory stream borrows the input until the last WIC object is released. */
    if (FAILED(IWICImagingFactory_CreateStream(factory, &stream)) ||
        FAILED(IWICStream_InitializeFromMemory(stream, (BYTE *)data, (DWORD)size)) ||
        FAILED(IWICImagingFactory_CreateDecoder(factory, format, &GUID_VendorMicrosoft, &decoder)) ||
        FAILED(IWICBitmapDecoder_Initialize(decoder, (IStream *)stream, WICDecodeMetadataCacheOnDemand)) ||
        FAILED(IWICBitmapDecoder_GetFrame(decoder, 0, &frame)) ||
        FAILED(IWICBitmapFrameDecode_GetSize(frame, &sw, &sh)) || !valid_size(sw, sh, limit))
        goto done;

    /* Clamp before multiplying; even the rounded products fit in UINT. */
    w = sw < (UINT)max_w ? sw : (UINT)max_w;
    h = sh < (UINT)max_h ? sh : (UINT)max_h;
    if (w * sh < h * sw) h = (w * sh + sw / 2) / sw;
    else w = (h * sw + sh / 2) / sh;
    if (!w) w = 1;
    if (!h) h = 1;
    if (w * h > MAX_OUTPUT_PIXELS) goto done;

    src = (IWICBitmapSource *)frame;
    if (w != sw || h != sh) {
        /* Direct frame -> WIC scaler enables native IWICBitmapSourceTransform
           JPEG downsampling. Premultiply other formats before interpolation. */
        if (format != &GUID_ContainerFormatJpeg) {
            if (FAILED(WICConvertBitmapSource(&GUID_WICPixelFormat32bppPBGRA, src, &converted)))
                goto done;
            src = converted;
        }
        if (FAILED(IWICImagingFactory_CreateBitmapScaler(factory, &scaler)) ||
            FAILED(IWICBitmapScaler_Initialize(scaler, src, w, h, WICBitmapInterpolationModeFant)))
            goto done;
        src = (IWICBitmapSource *)scaler;
    }
    if (!converted) {
        if (FAILED(WICConvertBitmapSource(&GUID_WICPixelFormat32bppPBGRA, src, &converted)))
            goto done;
        src = converted;
    }
    out->pixels = VirtualAlloc(NULL, 4 * w * h, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!out->pixels || !copy_rows(src, w, h, out->pixels)) goto done;
    out->w = (int)w;
    out->h = (int)h;
    ok = TRUE;

done:
    if (converted) IWICBitmapSource_Release(converted);
    if (scaler) IWICBitmapScaler_Release(scaler);
    if (frame) IWICBitmapFrameDecode_Release(frame);
    if (decoder) IWICBitmapDecoder_Release(decoder);
    if (stream) IWICStream_Release(stream);
    if (!ok) photo_free(out);
    return ok;
}
