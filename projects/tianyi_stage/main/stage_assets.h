#ifndef TIANYI_STAGE_ASSETS_H
#define TIANYI_STAGE_ASSETS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef ESP_PLATFORM
#include <miniz.h>
#else
#include <zlib.h>
#endif

static inline bool stage_asset_inflate(const uint8_t *data, size_t size,
                                       uint8_t *output, size_t output_size) {
    if (!data || !size || !output || !output_size) return false;
#ifdef ESP_PLATFORM
    const size_t decoded = tinfl_decompress_mem_to_mem(
        output, output_size, data, size, TINFL_FLAG_PARSE_ZLIB_HEADER);
    return decoded == output_size;
#else
    uLongf actual = (uLongf)output_size;
    return uncompress(output, &actual, data, (uLong)size) == Z_OK &&
           actual == (uLongf)output_size;
#endif
}

static inline void stage_swap_rgb565(uint16_t *dst, const uint16_t *src, size_t pixel_count) {
    size_t i = 0;
    if (((uintptr_t)dst & 3u) == 0u && ((uintptr_t)src & 3u) == 0u) {
        uint32_t *d32 = (uint32_t *)dst;
        const uint32_t *s32 = (const uint32_t *)src;
        const size_t pairs = pixel_count >> 1;
        for (size_t p = 0; p < pairs; ++p) {
            const uint32_t v = s32[p];
            d32[p] = ((v & 0x00FF00FFu) << 8) | ((v & 0xFF00FF00u) >> 8);
        }
        i = pairs << 1;
    }
    for (; i < pixel_count; ++i) {
        dst[i] = (uint16_t)((src[i] << 8) | (src[i] >> 8));
    }
}

#endif /* TIANYI_STAGE_ASSETS_H */
