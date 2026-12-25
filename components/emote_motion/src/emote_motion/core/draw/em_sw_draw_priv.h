/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "emote_motion/core/em_types.h"

#ifdef __cplusplus
extern "C" {
#endif

void em_sw_draw_point(em_color_t *dest_buf, em_coord_t dest_stride,
                       const em_area_t *buf_area, const em_area_t *clip_area,
                       em_coord_t x, em_coord_t y,
                       em_color_t color, em_opa_t opa, bool swap);

void em_sw_draw_hline(em_color_t *dest_buf, em_coord_t dest_stride,
                       const em_area_t *buf_area, const em_area_t *clip_area,
                       em_coord_t x1, em_coord_t x2, em_coord_t y,
                       em_color_t color, em_opa_t opa, bool swap);

void em_sw_draw_vline(em_color_t *dest_buf, em_coord_t dest_stride,
                       const em_area_t *buf_area, const em_area_t *clip_area,
                       em_coord_t x, em_coord_t y1, em_coord_t y2,
                       em_color_t color, em_opa_t opa, bool swap);

void em_sw_draw_rect_stroke(em_color_t *dest_buf, em_coord_t dest_stride,
                             const em_area_t *buf_area, const em_area_t *clip_area,
                             const em_area_t *rect, uint16_t line_width,
                             em_color_t color, em_opa_t opa, bool swap);

#ifdef __cplusplus
}
#endif
