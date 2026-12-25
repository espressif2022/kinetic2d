/*
 * SPDX-FileCopyrightText: 2024 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stddef.h>

#include "emote_motion/core/em_types.h"
#include "emote_motion/core/em_disp.h"

#ifdef __cplusplus
extern "C" {
#endif

/*********************
 *      DEFINES
 *********************/

/**
 * Bit flag OR-ed into the `internal_edges` parameter of
 * em_sw_blend_img_triangle_draw to request inward-only edge AA.
 * When set, the rasterizer fades pixels near non-internal outer edges
 * from inside the triangle rather than drawing semi-transparent pixels
 * outside it. This prevents visible "bleed" on thin strokes (eyebrows).
 */
#define EM_BLEND_TRI_AA_INWARD 0x80
#define EM_BLEND_TRI_UV_Q8 0x40
#define EM_BLEND_TRI_BILINEAR 0x20

#define EM_BLEND_MAX_EXTRA_AA_EDGES 2

/**********************
 *      TYPEDEFS
 **********************/

typedef struct {
    int32_t x;
    int32_t y;
    int32_t u;
    int32_t v;
} em_sw_blend_img_vertex_t;

/**
 * Extra directed edge for cross-triangle inward AA.
 * Represents edge A→B in mesh subpixel coordinates.
 */
typedef struct {
    int32_t a;     /**< dy: B.y - A.y */
    int32_t b;     /**< -dx: A.x - B.x */
    int32_t len;   /**< sqrt(a² + b²) */
    int32_t vx;    /**< reference vertex x (A.x, mesh subpixel) */
    int32_t vy;    /**< reference vertex y (A.y, mesh subpixel) */
} em_sw_blend_aa_edge_t;

/**********************
 *      PRIVATE FUNCTIONS
 **********************/

/**
 * @brief Fast fill buffer with background color
 * @param buf Pointer to uint16_t buffer
 * @param color 16-bit color value
 * @param pixels Number of pixels to fill
 */
void em_sw_blend_fill(uint16_t *buf, uint16_t color, size_t pixels);

/**
 * @brief Fill a rectangle in dest buffer (standard blend form: dest_buf + stride + area)
 * @param dest_buf Destination buffer (uint16_t)
 * @param dest_stride Row stride in pixels
 * @param area Area to fill (x1,y1,x2,y2 exclusive end)
 * @param color 16-bit color value in native framebuffer byte order
 */
void em_sw_blend_fill_area(uint16_t *dest_buf, em_coord_t dest_stride,
                            const em_area_t *area, uint16_t color);

/**
 * @brief Mix two colors with a given mix ratio (internal)
 * @param c1 First color
 * @param c2 Second color
 * @param mix Mix ratio (0-255)
 * @param swap Whether to swap color format
 * @return Mixed color
 */
em_color_t em_blend_color_mix(em_color_t c1, em_color_t c2, uint8_t mix, bool swap);
/* Full 8-bit alpha; both colors are stored in the requested byte order. */
em_color_t em_blend_color_mix8(em_color_t,em_color_t,uint8_t,bool);

/**********************
 * GLOBAL PROTOTYPES
 **********************/

/*=====================
 * Software blending functions
 *====================*/

/**
 * @brief Draw a blended color onto a destination buffer
 * @param dest_buf Pointer to the destination buffer where the color will be drawn
 * @param dest_stride Stride (width) of the destination buffer
 * @param mask Pointer to the mask buffer, if any
 * @param mask_stride Stride (width) of the mask buffer
 * @param clip_area Pointer to the clipping area, which limits the area to draw
 * @param color The color to draw in em_color_t type
 * @param opa The opacity of the color to draw (0-255)
 * @param swap Whether to swap the color format
 */
void em_sw_blend_draw(em_color_t *dest_buf, em_coord_t dest_stride,
                       const em_opa_t *mask, em_coord_t mask_stride,
                       em_area_t *clip_area, em_color_t color, em_opa_t opa, bool swap);

/**
 * @brief Draw a blended image onto a destination buffer
 * @param dest_buf Pointer to the destination buffer where the image will be drawn
 * @param dest_stride Stride (width) of the destination buffer
 * @param src_buf Pointer to the source image buffer
 * @param src_stride Stride (width) of the source image buffer
 * @param mask Pointer to the mask buffer, if any
 * @param mask_stride Stride (width) of the mask buffer
 * @param clip_area Pointer to the clipping area, which limits the area to draw
 * @param swap Whether to swap the color format
 */
void em_sw_blend_img_draw(em_color_t *dest_buf, em_coord_t dest_stride,
                           const em_color_t *src_buf, em_coord_t src_stride,
                           const em_opa_t *mask, em_coord_t mask_stride,
                           em_area_t *clip_area, bool swap);

/**
 * @brief Draw a textured triangle with edge anti-aliasing
 *
 * @param internal_edges Bitmask of edges shared with adjacent triangles.
 *        Bit 0 = edge 0 (v1→v2), bit 1 = edge 1 (v2→v0), bit 2 = edge 2 (v0→v1).
 *        AA is suppressed on flagged edges to prevent dark-seam artifacts.
 *        Pass 0 for standalone triangles (full AA on all edges).
 * @param extra_aa_edges  Optional array of extra directed edges for cross-triangle
 *        inward AA distance (NULL when not needed).
 * @param extra_aa_count  Number of entries in extra_aa_edges (0..MAX_EXTRA_AA_EDGES).
 */
void em_sw_blend_img_triangle_draw(em_color_t *dest_buf, em_coord_t dest_stride,
                                    const em_area_t *buf_area, const em_area_t *clip_area,
                                    const em_color_t *src_buf, em_coord_t src_stride, em_coord_t src_height,
                                    const em_opa_t *mask, em_coord_t mask_stride,
                                    em_opa_t opa,
                                    const em_sw_blend_img_vertex_t *v0,
                                    const em_sw_blend_img_vertex_t *v1,
                                    const em_sw_blend_img_vertex_t *v2,
                                    uint8_t internal_edges,
                                    const em_sw_blend_aa_edge_t *extra_aa_edges,
                                    uint8_t extra_aa_count,
                                    bool swap);

typedef struct {
    int64_t sw0_row;
    int64_t sw1_row;
    int64_t sw2_row;
    int64_t ds0_x;
    int64_t ds1_x;
    int64_t ds2_x;
    int64_t ds0_y;
    int64_t ds1_y;
    int64_t ds2_y;
    int32_t min_x;
    int32_t max_x;
    int32_t min_y;
    int32_t max_y;
    int32_t u_row;
    int32_t v_row;
    int32_t du_dx;
    int32_t dv_dx;
    int32_t du_dy;
    int32_t dv_dy;
    int32_t e0_len;
    int32_t e1_len;
    int32_t e2_len;
    uint8_t shared_edges;
    uint8_t req_mask;
    uint8_t is_32;
    uint8_t bilinear;
} em_sw_blend_img_tri_prep_t;

bool em_sw_blend_img_triangle_prepare(em_sw_blend_img_tri_prep_t *prep,
                                      const em_area_t *clip_area,
                                      const em_sw_blend_img_vertex_t *v0,
                                      const em_sw_blend_img_vertex_t *v1,
                                      const em_sw_blend_img_vertex_t *v2,
                                      uint8_t internal_edges);

void em_sw_blend_img_triangle_draw_prepared(em_color_t *dest_buf, em_coord_t dest_stride,
                                            const em_area_t *buf_area, const em_area_t *clip_area,
                                            const em_color_t *src_buf, em_coord_t src_stride, em_coord_t src_height,
                                            const em_opa_t *mask, em_coord_t mask_stride,
                                            em_opa_t opa,
                                            const em_sw_blend_img_tri_prep_t *prep,
                                            bool swap);

void em_sw_blend_img_triangle_draw_tiled4(em_color_t *dest_buf, em_coord_t dest_stride,
                                          const em_area_t *buf_area, const em_area_t *clip_area,
                                          const uint32_t *src_tiled4, em_coord_t src_dim,
                                          em_opa_t opa,
                                          const em_sw_blend_img_vertex_t *v0,
                                          const em_sw_blend_img_vertex_t *v1,
                                          const em_sw_blend_img_vertex_t *v2,
                                          uint8_t internal_edges,
                                          bool swap);

/**
 * @brief Scanline polygon fill with edge anti-aliasing.
 *
 * Fills a closed polygon defined by vertex arrays with a solid color.
 * Uses even-odd fill rule. Vertices are in mesh subpixel coordinates
 * (same as em_sw_blend_img_vertex_t x/y).
 *
 * Designed for stroke outlines where no texture mapping is needed.
 */
void em_sw_blend_polygon_fill(em_color_t *dest_buf, em_coord_t dest_stride,
                               const em_area_t *buf_area, const em_area_t *clip_area,
                               em_color_t color,
                               em_opa_t opa,
                               const int32_t *vx, const int32_t *vy,
                               int vertex_count,
                               bool swap);

void em_sw_blend_perf_reset(em_blend_perf_stats_t *stats);
/* Full edge coverage, even-odd fill, bounded active edges; no inward/hard-edge
 * debug switches. Returns a capacity error before drawing if limits exceeded. */
esp_err_t em_sw_blend_polygon_coverage_fill(em_color_t *,em_coord_t,
        const em_area_t *,const em_area_t *,em_color_t,em_opa_t,
        const int32_t *,const int32_t *,int,bool);

typedef enum {
    EM_COVERAGE_RULE_EVEN_ODD = 0,
    EM_COVERAGE_RULE_NONZERO  = 1,
} em_coverage_rule_t;

typedef struct {
    int32_t x0, y0;
    int32_t x1, y1;
} em_coverage_edge_t;

typedef struct {
    uint32_t solid_pixels;
    uint32_t edge_pixels;
} em_coverage_stats_t;

/* Unified Q8 coverage fill over directed multi-contour edges (even-odd or
 * non-zero winding). Caller may pass events_scratch[edge_count] to avoid
 * stack pressure on large paths. */
esp_err_t em_sw_blend_edges_coverage_fill(
    em_color_t *dest_buf, em_coord_t dest_stride,
    const em_area_t *buf_area, const em_area_t *clip_area,
    em_color_t color, em_opa_t opa,
    const em_coverage_edge_t *edges, int edge_count,
    em_coverage_rule_t rule, bool swap,
    uint16_t *events_scratch, int events_cap,
    em_coverage_stats_t *stats);

void em_sw_blend_perf_bind(em_blend_perf_stats_t *stats);
void em_sw_blend_perf_unbind(void);

#ifdef __cplusplus
}
#endif
