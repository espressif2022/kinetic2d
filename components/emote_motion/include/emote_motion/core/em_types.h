/*
 * SPDX-FileCopyrightText: 2024 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*********************
 *      DEFINES
 *********************/

/* Pixel size constants */
#define EM_PIXEL_SIZE_16BPP   2  /**< 16-bit color format: 2 bytes per pixel */
#define EM_PIXEL_SIZE_8BPP    1  /**< 8-bit format: 1 byte per pixel */

/**
 * @brief Calculate buffer pointer with offset for 16-bit format (RGB565)
 * @param buffer Base buffer pointer (any type)
 * @param y_offset Vertical offset in pixels
 * @param stride Width of buffer in pixels
 * @param x_offset Horizontal offset in pixels
 * @return Calculated em_color_t pointer with offset applied
 */
#define EM_BUFFER_OFFSET_16BPP(buffer, y_offset, stride, x_offset) \
    ((uint8_t *)((uint8_t *)(buffer) + \
                     (y_offset) * (stride) * EM_PIXEL_SIZE_16BPP + \
                     (x_offset) * EM_PIXEL_SIZE_16BPP))

/**
 * @brief Calculate buffer pointer with offset for 8-bit format
 * @param buffer Base buffer pointer (any type)
 * @param y_offset Vertical offset in pixels
 * @param stride Width of buffer in pixels
 * @param x_offset Horizontal offset in pixels
 * @return Calculated uint8_t pointer with offset applied
 */
#define EM_BUFFER_OFFSET_8BPP(buffer, y_offset, stride, x_offset) \
    ((uint8_t *)((uint8_t *)(buffer) + \
                 (y_offset) * (stride) * EM_PIXEL_SIZE_8BPP + \
                 (x_offset) * EM_PIXEL_SIZE_8BPP))

/**
 * @brief Calculate buffer pointer with offset for 4-bit format (2 pixels per byte)
 * @param buffer Base buffer pointer (any type)
 * @param y_offset Vertical offset in pixels
 * @param stride Width of buffer in pixels (will be divided by 2)
 * @param x_offset Horizontal offset in pixels (will be divided by 2)
 * @return Calculated uint8_t pointer with offset applied
 */
#define EM_BUFFER_OFFSET_4BPP(buffer, y_offset, stride, x_offset) \
    ((uint8_t *)((uint8_t *)(buffer) + \
                 (y_offset) * ((stride) / 2) + \
                 (x_offset) / 2))

#define EM_COLOR_HEX(color) ((em_color_t)em_color_hex(color))

/**********************
 *      TYPEDEFS
 **********************/

/* Basic types */
typedef uint8_t     em_opa_t;      /**< Opacity (0-255) */
typedef int16_t     em_coord_t;    /**< Coordinate type */

/** Graphics handle type */
typedef void       *em_handle_t;      /**< Graphics handle type */

/* Color type with full member for compatibility */
typedef union {
    uint16_t full;                  /**< Full 16-bit color value */
} em_color_t;

/* Area structure */
typedef struct {
    em_coord_t x1;
    em_coord_t y1;
    em_coord_t x2;
    em_coord_t y2;
} em_area_t;

/**********************
 *   PUBLIC API
 **********************/

/**
 * @brief Convert a 32-bit hexadecimal color to em_color_t
 * @param c The 32-bit hexadecimal color to convert
 * @return Converted color in em_color_t type
 */
em_color_t em_color_hex(uint32_t c);

/**
 * @brief Convert a semantic em_color_t to native framebuffer order.
 *
 * Use this helper only when writing raw 16-bit pixels directly into a buffer
 * or calling raw fill helpers that do not accept a separate `swap` argument.
 *
 * @param color Semantic RGB565 color value.
 * @param swap Whether the target buffer expects swapped byte order.
 * @return Native-order 16-bit pixel value for the target buffer.
 */
static inline uint16_t em_color_to_native_u16(em_color_t color, bool swap)
{
    return swap ? (uint16_t)__builtin_bswap16(color.full) : color.full;
}

#ifdef __cplusplus
}
#endif
