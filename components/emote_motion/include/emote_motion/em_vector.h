// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "emote_motion/core/em_types.h"

/*
 * Solid-fill vector rasterizer for RGB565 surfaces.
 *
 * Paths are flattened in screen space and rasterized via the unified Q8
 * coverage engine (non-zero winding rule, 8 vertical sub-samples, continuous
 * horizontal coverage, clip-area aware, interior solid-run accelerated).
 */

#define EM_VG_MAX_WIDTH 480
#define EM_VG_MAX_EDGES 2048

typedef struct { float a, b, c, d, e, f; } em_vg_mat_t;

typedef struct {
    uint32_t fills;
    uint32_t edges;
    uint32_t solid_pixels;
    uint32_t edge_pixels;
    uint32_t overflows; /* Frame must be rejected if an edge/crossing budget was exceeded. */
} em_vg_stats_t;

static inline uint16_t em_vg_rgb(uint8_t r, uint8_t g, uint8_t b)
{
    return (uint16_t)(((r & 0xf8U) << 8) | ((g & 0xfcU) << 3) | (b >> 3));
}

void em_vg_begin(uint16_t *pixels, int width, int height, size_t stride);
void em_vg_begin_area(uint16_t *pixels, size_t stride,
                      const em_area_t *buf_area, const em_area_t *clip_area,
                      bool swap);
void em_vg_reset_stats(void);
em_vg_stats_t em_vg_get_stats(void);

em_vg_mat_t em_vg_identity(void);
em_vg_mat_t em_vg_mul(em_vg_mat_t parent, em_vg_mat_t child);
em_vg_mat_t em_vg_translate(em_vg_mat_t m, float x, float y);
em_vg_mat_t em_vg_rotate(em_vg_mat_t m, float radians);
em_vg_mat_t em_vg_scale(em_vg_mat_t m, float sx, float sy);
void em_vg_set_matrix(em_vg_mat_t m);
em_vg_mat_t em_vg_get_matrix(void);
void em_vg_apply(em_vg_mat_t m, float x, float y, float *ox, float *oy);

void em_vg_path_begin(void);
void em_vg_move_to(float x, float y);
void em_vg_line_to(float x, float y);
void em_vg_quad_to(float cx, float cy, float x, float y);
void em_vg_cubic_to(float c1x, float c1y, float c2x, float c2y, float x, float y);
void em_vg_close(void);
void em_vg_ellipse(float cx, float cy, float rx, float ry);
void em_vg_round_rect(float x, float y, float w, float h, float r);
/* alpha 255 is opaque. Lower alpha is meant for small accents only. */
void em_vg_fill(uint16_t color, uint8_t alpha);

/* Tapered stroke of one cubic, filled as an outline polygon. */
void em_vg_stroke_cubic(float x0, float y0, float x1, float y1, float x2, float y2,
                     float x3, float y3, float w0, float w1, uint16_t color,
                     uint8_t alpha);
void em_vg_stroke_line(float x0, float y0, float x1, float y1, float w,
                    uint16_t color, uint8_t alpha);
