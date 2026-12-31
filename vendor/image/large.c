/* Optional brisa-image.dll. WebP uses libwebp; JPEG and PNG use photo.c. */
#include "../../photo.h"
#include "src/webp/decode.h"
#include <objbase.h>
#include <string.h>

static DWORD worker;

static BOOL decode_webp(const BYTE *data, size_t size, int max_w, int max_h, Photo *out)
{
    WebPDecoderConfig config;
    if (!WebPInitDecoderConfig(&config) ||
        WebPGetFeatures(data, size, &config.input) != VP8_STATUS_OK ||
        config.input.has_animation || !config.input.format) return FALSE;
    int sw = config.input.width, sh = config.input.height;
    if (sw < 1 || sh < 1 || sw > 16384 || sh > 16384 || sw * sh > 1000000) return FALSE;

    /* Same rounded fit as photo.c. Decode straight into the caller's Photo
       so there is no second output raster or dependency on the DLL at free. */
    int w = min(sw, max_w), h = min(sh, max_h);
    if (w * sh < h * sw) h = max(1, (w * sh + sw / 2) / sw);
    else w = max(1, (h * sw + sh / 2) / sh);
    config.options.use_scaling = w != sw || h != sh;
    config.options.scaled_width = w;
    config.options.scaled_height = h;
    size_t bytes = 4 * w * h;
    BYTE *pixels = VirtualAlloc(NULL, bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!pixels) return FALSE;
    config.output.colorspace = MODE_BGRA;
    config.output.is_external_memory = 1;
    config.output.u.RGBA = (WebPRGBABuffer){pixels, 4 * w, bytes};
    VP8StatusCode status = WebPDecode(data, size, &config);
    WebPFreeDecBuffer(&config.output);
    if (status != VP8_STATUS_OK) {
        VirtualFree(pixels, 0, MEM_RELEASE);
        return FALSE;
    }
    /* Composite straight alpha on white in place, rounding as in lightweight.c. */
    for (BYTE *p = pixels; p < pixels + bytes; p += 4) {
        unsigned a = p[3];
        if (a == 255) continue;
        for (int c = 0; c < 3; ++c) p[c] = (BYTE)(255 - a + (p[c] * a + 127) / 255);
        p[3] = 255;
    }
    *out = (Photo){w, h, pixels};
    return TRUE;
}

__declspec(dllexport) BOOL __cdecl brisa_image_decode(const BYTE *data, size_t size,
                                                     int w, int h, Photo *out)
{
    if (!out) return FALSE;
    *out = (Photo){0};
    if (!data || size < 13 || size > 3 * 1024 * 1024 || w < 1 || h < 1) return FALSE;
    if (!memcmp(data, "RIFF", 4) && !memcmp(data + 8, "WEBP", 4))
        return decode_webp(data, size, w, h, out);
    if (memcmp(data, "\xff\xd8\xff", 3) && memcmp(data, "\x89PNG\r\n\x1a\n", 8)) return FALSE;
    DWORD current = GetCurrentThreadId();
    if (!worker) {
        /* S_OK and S_FALSE both require a matching CoUninitialize. */
        if (FAILED(CoInitializeEx(NULL, COINIT_MULTITHREADED))) return FALSE;
        worker = current;
    }
    return worker == current && photo_decode(data, size, w, h, out);
}

__declspec(dllexport) void __cdecl brisa_image_close(void)
{
    if (worker != GetCurrentThreadId()) return;
    photo_close();
    CoUninitialize();
    worker = 0;
}
