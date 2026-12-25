/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*********************
 *      INCLUDES
 *********************/
#include <stddef.h>

#include "emote_motion/core/draw/em_blend_priv.h"
#include "emote_motion/core/draw/em_sw_draw_priv.h"

/**********************
 *   STATIC FUNCTIONS
 **********************/

static bool em_sw_draw_get_pixel_ptr(em_color_t **pixel,
                                      em_color_t *dest_buf,
                                      em_coord_t dest_stride,
                                      const em_area_t *buf_area,
                                      const em_area_t *clip_area,
                                      em_coord_t x,
                                      em_coord_t y)
{
    if (pixel == NULL || dest_buf == NULL || buf_area == NULL || clip_area == NULL) {
        return false;
    }

    if (x < clip_area->x1 || x >= clip_area->x2 || y < clip_area->y1 || y >= clip_area->y2) {
        return false;
    }

    if (x < buf_area->x1 || x >= buf_area->x2 || y < buf_area->y1 || y >= buf_area->y2) {
        return false;
    }

    *pixel = dest_buf + (size_t)(y - buf_area->y1) * dest_stride + (size_t)(x - buf_area->x1);
    return true;
}

/**********************
 *   PUBLIC FUNCTIONS
 **********************/

void em_sw_draw_point(em_color_t *dest_buf, em_coord_t dest_stride,
                       const em_area_t *buf_area, const em_area_t *clip_area,
                       em_coord_t x, em_coord_t y,
                       em_color_t color, em_opa_t opa, bool swap)
{
    em_color_t *pixel = NULL;
    em_color_t draw_color = color;

    if (!em_sw_draw_get_pixel_ptr(&pixel, dest_buf, dest_stride, buf_area, clip_area, x, y)) {
        return;
    }

    if (opa >= 0xFF) {
        draw_color.full = em_color_to_native_u16(draw_color, swap);
        *pixel = draw_color;
    } else if (opa > 0) {
        *pixel = em_blend_color_mix(color, *pixel, opa, swap);
    }
}

void em_sw_draw_hline(em_color_t *dest_buf, em_coord_t dest_stride,
                       const em_area_t *buf_area, const em_area_t *clip_area,
                       em_coord_t x1, em_coord_t x2, em_coord_t y,
                       em_color_t color, em_opa_t opa, bool swap)
{
    em_color_t draw_color = color;

    if (dest_buf == NULL || buf_area == NULL || clip_area == NULL || x2 <= x1 || opa == 0) {
        return;
    }

    /* Clip against both clip_area and buf_area in one pass */
    em_coord_t draw_x1 = (x1 > clip_area->x1) ? x1 : clip_area->x1;
    em_coord_t draw_x2 = (x2 < clip_area->x2) ? x2 : clip_area->x2;
    if (draw_x1 < buf_area->x1) {
        draw_x1 = buf_area->x1;
    }
    if (draw_x2 > buf_area->x2) {
        draw_x2 = buf_area->x2;
    }

    if (draw_x2 <= draw_x1) {
        return;
    }
    if (y < clip_area->y1 || y >= clip_area->y2 || y < buf_area->y1 || y >= buf_area->y2) {
        return;
    }

    em_color_t *pixel = dest_buf + (size_t)(y - buf_area->y1) * dest_stride
                         + (size_t)(draw_x1 - buf_area->x1);
    size_t count = (size_t)(draw_x2 - draw_x1);

    if (opa >= 0xFF) {
        draw_color.full = em_color_to_native_u16(draw_color, swap);
        em_sw_blend_fill((uint16_t *)pixel, draw_color.full, count);
    } else {
        for (size_t i = 0; i < count; ++i) {
            pixel[i] = em_blend_color_mix(color, pixel[i], opa, swap);
        }
    }
}

void em_sw_draw_vline(em_color_t *dest_buf, em_coord_t dest_stride,
                       const em_area_t *buf_area, const em_area_t *clip_area,
                       em_coord_t x, em_coord_t y1, em_coord_t y2,
                       em_color_t color, em_opa_t opa, bool swap)
{
    em_color_t draw_color = color;

    if (dest_buf == NULL || buf_area == NULL || clip_area == NULL || y2 <= y1 || opa == 0) {
        return;
    }

    if (x < clip_area->x1 || x >= clip_area->x2 || x < buf_area->x1 || x >= buf_area->x2) {
        return;
    }

    /* Clip against both clip_area and buf_area in one pass */
    em_coord_t draw_y1 = (y1 > clip_area->y1) ? y1 : clip_area->y1;
    em_coord_t draw_y2 = (y2 < clip_area->y2) ? y2 : clip_area->y2;
    if (draw_y1 < buf_area->y1) {
        draw_y1 = buf_area->y1;
    }
    if (draw_y2 > buf_area->y2) {
        draw_y2 = buf_area->y2;
    }

    if (draw_y2 <= draw_y1) {
        return;
    }

    em_color_t *pixel = dest_buf + (size_t)(draw_y1 - buf_area->y1) * dest_stride
                         + (size_t)(x - buf_area->x1);

    if (opa >= 0xFF) {
        draw_color.full = em_color_to_native_u16(draw_color, swap);
        for (em_coord_t row = draw_y1; row < draw_y2; ++row) {
            *pixel = draw_color;
            pixel += dest_stride;
        }
    } else {
        for (em_coord_t row = draw_y1; row < draw_y2; ++row) {
            *pixel = em_blend_color_mix(color, *pixel, opa, swap);
            pixel += dest_stride;
        }
    }
}

void em_sw_draw_rect_stroke(em_color_t *dest_buf, em_coord_t dest_stride,
                             const em_area_t *buf_area, const em_area_t *clip_area,
                             const em_area_t *rect, uint16_t line_width,
                             em_color_t color, em_opa_t opa, bool swap)
{
    em_coord_t max_line_w;
    em_coord_t max_line_h;
    em_coord_t stroke_w;

    if (dest_buf == NULL || buf_area == NULL || clip_area == NULL || rect == NULL || line_width == 0) {
        return;
    }

    if (rect->x2 <= rect->x1 || rect->y2 <= rect->y1) {
        return;
    }

    max_line_w = (em_coord_t)((line_width * 2U <= (uint16_t)(rect->x2 - rect->x1)) ? line_width : ((rect->x2 - rect->x1) / 2));
    max_line_h = (em_coord_t)((line_width * 2U <= (uint16_t)(rect->y2 - rect->y1)) ? line_width : ((rect->y2 - rect->y1) / 2));
    stroke_w = (max_line_w < max_line_h) ? max_line_w : max_line_h;

    if (stroke_w <= 0) {
        return;
    }

    for (em_coord_t i = 0; i < stroke_w; ++i) {
        em_sw_draw_hline(dest_buf, dest_stride, buf_area, clip_area,
                          rect->x1 + i, rect->x2 - i, rect->y1 + i,
                          color, opa, swap);
        em_sw_draw_hline(dest_buf, dest_stride, buf_area, clip_area,
                          rect->x1 + i, rect->x2 - i, rect->y2 - 1 - i,
                          color, opa, swap);
        em_sw_draw_vline(dest_buf, dest_stride, buf_area, clip_area,
                          rect->x1 + i, rect->y1 + i, rect->y2 - i,
                          color, opa, swap);
        em_sw_draw_vline(dest_buf, dest_stride, buf_area, clip_area,
                          rect->x2 - 1 - i, rect->y1 + i, rect->y2 - i,
                          color, opa, swap);
    }
}
