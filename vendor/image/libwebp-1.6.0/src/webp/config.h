/* Brisa build configuration. Use scalar DSP, no worker threads, and retain
   the rescaler. WEBP_REDUCE_CSP keeps the BGRA and RGBA converters. */
#ifndef BRISA_WEBP_CONFIG_H
#define BRISA_WEBP_CONFIG_H

#define WEBP_REDUCE_CSP 1
/* Per allocation, including the VP8L raster plus its row cache. */
#define WEBP_MAX_ALLOCABLE_MEMORY (8ULL * 1024 * 1024)

#endif
