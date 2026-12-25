/*
 * SPDX-FileCopyrightText: 2024-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*********************
 *      INCLUDES
 *********************/

#include <stdlib.h>
#include <string.h>
#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__)) && !defined(ESP_PLATFORM)
#include <immintrin.h>
#include <math.h>
#define EM_X86_64_HOST 1
#else
#define EM_X86_64_HOST 0
#endif
#ifdef ESP_PLATFORM
#include "esp_attr.h"
#define EM_IRAM IRAM_ATTR
#define EM_NOINLINE __attribute__((noinline))
#else
#define EM_IRAM
#define EM_NOINLINE
#endif
#include "esp_log.h"
#include "esp_err.h"
#include "esp_timer.h"

#include "emote_motion/common/em_comm.h"
#include "emote_motion/common/em_config_internal.h"
#include "emote_motion/common/em_mesh_frac.h"
#include "emote_motion/core/draw/em_blend_priv.h"

/*********************
 *      DEFINES
 *********************/

#define OPA_MAX      253  /*Opacities above this will fully cover*/
#define OPA_TRANSP   0
#define OPA_COVER    0xFF

#define FILL_NORMAL_MASK_PX(color, swap)                              \
    if(*mask == OPA_COVER) *dest_buf = color;                \
    else *dest_buf = em_blend_color_mix(color, *dest_buf, *mask, swap);     \
    mask++;                                                     \
    dest_buf++;

/**********************
 *      TYPEDEFS
 **********************/

/**********************
 *  STATIC VARIABLES
 **********************/
static em_blend_perf_stats_t *s_active_perf_stats = NULL;

/**********************
 *   STATIC FUNCTIONS
 **********************/

static int32_t EM_IRAM em_sw_blend_isqrt_i64(uint64_t value)
{
    if (value <= 1U) {
        return (int32_t)value;
    }
    if (value <= UINT32_MAX) {
#if EM_X86_64_HOST
        /* Every 32-bit radicand is exactly representable in binary64. Even
         * the closest nonsquare root is over 2^-17 from an integer here. */
        return (int32_t)sqrt((double)value);
#else
        uint32_t op = (uint32_t)value;
        uint32_t res = 0U;
        uint32_t one = 1U << ((31 - __builtin_clz(op)) & ~1);
        while (one != 0U) {
            if (op >= res + one) {
                op -= res + one;
                res = (res >> 1) + one;
            } else {
                res >>= 1;
            }
            one >>= 2;
        }
        return (int32_t)res;
#endif
    }

    uint64_t op = value;
    uint64_t res = 0U;
    uint64_t one = 1ULL << ((63 - __builtin_clzll(op)) & ~1);
    while (one != 0U) {
        if (op >= res + one) {
            op -= res + one;
            res = (res >> 1) + one;
        } else {
            res >>= 1;
        }
        one >>= 2;
    }

    return (int32_t)res;
}

static inline int32_t em_sw_blend_clamp_coord(int32_t value, int32_t min_value, int32_t max_value)
{
    if (value < min_value) {
        return min_value;
    }
    if (value > max_value) {
        return max_value;
    }
    return value;
}

static inline int32_t em_sw_blend_floor_q8_to_int(int32_t value_q8)
{
    const int shift = EM_MESH_FRAC_SHIFT;
    const int32_t mask = EM_MESH_FRAC_MASK;

    if (value_q8 >= 0) {
        return value_q8 >> shift;
    }
    return -(((-value_q8) + mask) >> shift);
}

static inline int32_t em_sw_blend_ceil_q8_to_int(int32_t value_q8)
{
    const int shift = EM_MESH_FRAC_SHIFT;
    const int32_t mask = EM_MESH_FRAC_MASK;

    if (value_q8 >= 0) {
        return (value_q8 + mask) >> shift;
    }
    return -((-value_q8) >> shift);
}

static inline em_color_t em_blend_color_mix_noswap(em_color_t c1, em_color_t c2, uint8_t mix)
{
    mix = (uint32_t)((uint32_t)mix + 4U) >> 3;
    uint32_t bg = (uint32_t)((uint32_t)c2.full | ((uint32_t)c2.full << 16)) & 0x7E0F81FU;
    uint32_t fg = (uint32_t)((uint32_t)c1.full | ((uint32_t)c1.full << 16)) & 0x7E0F81FU;
    uint32_t result = ((((fg - bg) * mix) >> 5) + bg) & 0x7E0F81FU;
    return (em_color_t){.full = (uint16_t)((result >> 16) | result)};
}

static inline uint64_t em_div_u64(uint64_t n, uint64_t d)
{
#ifdef ESP_PLATFORM
    if (n <= UINT32_MAX && d <= UINT32_MAX) {
        return (uint32_t)n / (uint32_t)d;
    }
#endif
    return n / d;
}

static inline int64_t em_div_s64(int64_t n, int64_t d)
{
#ifdef ESP_PLATFORM
    if (n >= INT32_MIN && n <= INT32_MAX && d >= INT32_MIN && d <= INT32_MAX) {
        return (int32_t)n / (int32_t)d;
    }
#endif
    return n / d;
}

static inline uint64_t em_mulhu64(uint64_t a, uint64_t b)
{
#if defined(__SIZEOF_INT128__) && !defined(ESP_PLATFORM)
    return (uint64_t)(((__uint128_t)a * b) >> 64);
#else
    uint32_t a0 = (uint32_t)a;
    uint32_t a1 = (uint32_t)(a >> 32);
    uint32_t b0 = (uint32_t)b;
    uint32_t b1 = (uint32_t)(b >> 32);
    uint64_t p00 = (uint64_t)a0 * b0;
    uint64_t p01 = (uint64_t)a0 * b1;
    uint64_t p10 = (uint64_t)a1 * b0;
    uint64_t p11 = (uint64_t)a1 * b1;
    uint64_t mid = (p00 >> 32) + (uint32_t)p01 + (uint32_t)p10;
    return p11 + (p01 >> 32) + (p10 >> 32) + (mid >> 32);
#endif
}

static int64_t EM_NOINLINE EM_IRAM em_div_s64_inv(int64_t n, uint64_t abs_d, uint64_t inv_d, int64_t d_sign)
{
    uint64_t an = (n < 0) ? (uint64_t)(-n) : (uint64_t)n;
    uint64_t q;
    if (an <= UINT32_MAX && abs_d <= UINT32_MAX) {
        q = (uint32_t)an / (uint32_t)abs_d;
    } else {
        q = em_mulhu64(an, inv_d);
        if (an - q * abs_d >= abs_d) {
            q++;
        }
    }
    int64_t sq = (int64_t)q;
    return ((n ^ d_sign) < 0) ? -sq : sq;
}

static bool EM_IRAM em_sw_blend_clip_span(int64_t val, int64_t step, int64_t req,
                                          int32_t *lo, int32_t *hi)
{
    int64_t rhs = req - val;
    if (step > 0) {
        if (rhs <= step * (int64_t)(*lo)) {
            return *lo <= *hi;
        }
        if (rhs > step * (int64_t)(*hi)) {
            return false;
        }
        if ((uint64_t)step <= UINT32_MAX && (uint64_t)rhs <= (uint64_t)(UINT32_MAX - (uint32_t)step)) {
            uint32_t d = ((uint32_t)rhs + (uint32_t)step - 1U) / (uint32_t)step;
            if ((int32_t)d > *lo) {
                *lo = (int32_t)d;
            }
        } else {
            int64_t d = (int64_t)em_div_u64((uint64_t)(rhs + step - 1), (uint64_t)step);
            if (d > *lo) {
                if (d > *hi) {
                    return false;
                }
                *lo = (int32_t)d;
            }
        }
    } else if (step < 0) {
        int64_t nstep = -step;
        if (rhs > 0) {
            return false;
        }
        uint64_t neg_rhs = (uint64_t)(-rhs);
        if (neg_rhs >= (uint64_t)nstep * (uint64_t)(*hi)) {
            return *lo <= *hi;
        }
        if (neg_rhs < (uint64_t)nstep * (uint64_t)(*lo)) {
            return false;
        }
        if ((uint64_t)nstep <= UINT32_MAX && neg_rhs <= UINT32_MAX) {
            uint32_t d = (uint32_t)neg_rhs / (uint32_t)nstep;
            if ((int32_t)d < *hi) {
                *hi = (int32_t)d;
            }
        } else {
            int64_t d = (int64_t)em_div_u64(neg_rhs, (uint64_t)nstep);
            if (d < *hi) {
                if (d < *lo) {
                    return false;
                }
                *hi = (int32_t)d;
            }
        }
    } else {
        if (rhs > 0) {
            return false;
        }
    }
    return *lo <= *hi;
}

static inline int32_t em_sw_blend_outer_distance(uint64_t distance, uint32_t length, uint64_t limit)
{
    if (distance >= limit) {
        return EM_BLEND_TRI_EDGE_AA_RANGE;
    }
    if (limit <= UINT32_MAX || distance <= UINT32_MAX) {
        return (int32_t)((uint32_t)distance / length);
    }
    return (int32_t)em_div_u64(distance, length);
}

static inline bool em_sw_blend_clip_span_32(int32_t val, int32_t step, int32_t req,
                                            int32_t *lo, int32_t *hi)
{
    int32_t rhs = req - val;
    if (step > 0) {
        if (rhs <= step * (*lo)) {
            return *lo <= *hi;
        }
        if (rhs > step * (*hi)) {
            return false;
        }
        uint32_t ustep = (uint32_t)step;
        uint32_t d = ((uint32_t)rhs + ustep - 1U) / ustep;
        if ((int32_t)d > *lo) {
            *lo = (int32_t)d;
        }
    } else if (step < 0) {
        if (rhs > 0) {
            return false;
        }
        uint32_t ustep = (uint32_t)(-step);
        uint32_t neg_rhs = (uint32_t)(-rhs);
        if (neg_rhs >= ustep * (uint32_t)(*hi)) {
            return *lo <= *hi;
        }
        if (neg_rhs < ustep * (uint32_t)(*lo)) {
            return false;
        }
        uint32_t d = neg_rhs / ustep;
        if ((int32_t)d < *hi) {
            *hi = (int32_t)d;
        }
    } else {
        if (rhs > 0) {
            return false;
        }
    }
    return *lo <= *hi;
}

static inline int32_t em_sw_blend_outer_distance_32(uint32_t distance, uint32_t length, uint32_t limit)
{
    if (distance >= limit) {
        return EM_BLEND_TRI_EDGE_AA_RANGE;
    }
    return (int32_t)(distance / length);
}

static inline uint64_t em_blend_perf_elapsed_us(int64_t start_us)
{
    return (uint64_t)(esp_timer_get_time() - start_us);
}

static void em_sw_blend_polygon_fill_scanline_fallback(em_color_t *dest_buf, em_coord_t dest_stride,
        const em_area_t *buf_area, const em_area_t *clip_area,
        em_color_t color,
        em_opa_t opa,
        const int32_t *vx, const int32_t *vy,
        int vertex_count,
        bool swap)
{
#define POLY_FRAC   EM_MESH_FRAC_SHIFT
#define POLY_ONE    EM_MESH_FRAC_ONE
#define POLY_HALF   EM_MESH_FRAC_HALF
#define POLY_MASK   EM_MESH_FRAC_MASK
#define POLY_MAX_IX EM_BLEND_POLYGON_MAX_INTERSECTIONS
#define POLY_SUB_SAMPLES EM_BLEND_POLYGON_SUB_SAMPLES
#define POLY_COV_MAX_W   EM_BLEND_POLYGON_COVERAGE_MAX_WIDTH

    int32_t min_yq, max_yq, y_start, y_end;
    int32_t x_clip_lo, x_clip_hi;
    em_color_t fill;

    if (opa == 0U) {
        return;
    }

    fill = color;
    if (swap) {
        fill.full = (uint16_t)(fill.full << 8 | fill.full >> 8);
    }

    min_yq = vy[0];
    max_yq = vy[0];
    for (int i = 1; i < vertex_count; i++) {
        if (vy[i] < min_yq) {
            min_yq = vy[i];
        }
        if (vy[i] > max_yq) {
            max_yq = vy[i];
        }
    }

    y_start = (min_yq >= 0) ? (min_yq >> POLY_FRAC) : -(((-min_yq) + POLY_MASK) >> POLY_FRAC);
    y_end = (max_yq >= 0) ? ((max_yq + POLY_MASK) >> POLY_FRAC) : -((-max_yq) >> POLY_FRAC);

    y_start = MAX(y_start, MAX(buf_area->y1, clip_area->y1));
    y_end = MIN(y_end, MIN(buf_area->y2 - 1, clip_area->y2 - 1));
    x_clip_lo = MAX(buf_area->x1, clip_area->x1);
    x_clip_hi = MIN(buf_area->x2 - 1, clip_area->x2 - 1);

    {
        int32_t min_xq = vx[0], max_xq = vx[0];
        for (int i = 1; i < vertex_count; i++) {
            if (vx[i] < min_xq) {
                min_xq = vx[i];
            }
            if (vx[i] > max_xq) {
                max_xq = vx[i];
            }
        }

        int32_t cov_full_x0 = (min_xq >= 0) ? (min_xq >> POLY_FRAC) : -(((-min_xq) + POLY_MASK) >> POLY_FRAC);
        int32_t cov_full_x1 = (max_xq >= 0) ? ((max_xq + POLY_MASK) >> POLY_FRAC) : -((-max_xq) >> POLY_FRAC);
        cov_full_x0 = MAX(cov_full_x0, x_clip_lo);
        cov_full_x1 = MIN(cov_full_x1, x_clip_hi);
        if (cov_full_x1 < cov_full_x0) {
            return;
        }

        uint16_t cov_buf[POLY_COV_MAX_W];

        for (int32_t cov_x0 = cov_full_x0; cov_x0 <= cov_full_x1; cov_x0 += POLY_COV_MAX_W) {
            int32_t cov_x1 = MIN(cov_x0 + POLY_COV_MAX_W - 1, cov_full_x1);
            int32_t cov_w = cov_x1 - cov_x0 + 1;

            for (int32_t y = y_start; y <= y_end; y++) {
#if EM_BLEND_POLYGON_INWARD_AA || EM_BLEND_POLYGON_SOLID_HARD_EDGE
                int32_t center_ix[POLY_MAX_IX];
                int center_ic = 0;
#endif
                memset(cov_buf, 0, (size_t)cov_w * sizeof(uint16_t));

#if EM_BLEND_POLYGON_INWARD_AA || EM_BLEND_POLYGON_SOLID_HARD_EDGE
                /*
                 * Keep AA inward-only: partially covered pixels whose centre lies
                 * outside the polygon are not touched.  This avoids a bright/dark
                 * "coat" caused by blending edge coverage with stale/background
                 * pixels outside filled Bezier loops.
                 */
                {
                    int32_t yc = y * POLY_ONE + POLY_HALF;
                    for (int e = 0; e < vertex_count; e++) {
                        int en = (e + 1 < vertex_count) ? e + 1 : 0;
                        int32_t y1 = vy[e], y2 = vy[en];
                        if ((y1 <= yc && y2 > yc) || (y2 <= yc && y1 > yc)) {
                            int32_t dy = y2 - y1;
                            int32_t xi = (int32_t)((int64_t)vx[e] + (int64_t)(yc - y1) * (vx[en] - vx[e]) / dy);
                            if (center_ic < POLY_MAX_IX) {
                                center_ix[center_ic++] = xi;
                            }
                        }
                    }
                    for (int a = 1; a < center_ic; a++) {
                        int32_t tmp = center_ix[a];
                        int b = a - 1;
                        while (b >= 0 && center_ix[b] > tmp) {
                            center_ix[b + 1] = center_ix[b];
                            b--;
                        }
                        center_ix[b + 1] = tmp;
                    }
                }
#endif

#if EM_BLEND_POLYGON_SOLID_HARD_EDGE
                if (opa >= OPA_COVER) {
                    em_color_t *row = dest_buf + (size_t)(y - buf_area->y1) * dest_stride;
                    for (int p = 0; p + 1 < center_ic; p += 2) {
                        for (int32_t x = cov_x0; x <= cov_x1; x++) {
                            int32_t xc = x * POLY_ONE + POLY_HALF;
                            if (xc >= center_ix[p] && xc < center_ix[p + 1]) {
                                row[x - buf_area->x1] = fill;
                            }
                        }
                    }
                    continue;
                }
#endif

                for (int s = 0; s < POLY_SUB_SAMPLES; s++) {
                    int32_t yc = y * POLY_ONE + (2 * s + 1) * POLY_ONE / (2 * POLY_SUB_SAMPLES);
                    int32_t ix[POLY_MAX_IX];
                    int ic = 0;

                    for (int e = 0; e < vertex_count; e++) {
                        int en = (e + 1 < vertex_count) ? e + 1 : 0;
                        int32_t y1 = vy[e], y2 = vy[en];
                        if ((y1 <= yc && y2 > yc) || (y2 <= yc && y1 > yc)) {
                            int32_t dy = y2 - y1;
                            int32_t xi = (int32_t)((int64_t)vx[e] + (int64_t)(yc - y1) * (vx[en] - vx[e]) / dy);
                            if (ic < POLY_MAX_IX) {
                                ix[ic++] = xi;
                            }
                        }
                    }

                    if (ic < 2) {
                        continue;
                    }

                    for (int a = 1; a < ic; a++) {
                        int32_t tmp = ix[a];
                        int b = a - 1;
                        while (b >= 0 && ix[b] > tmp) {
                            ix[b + 1] = ix[b];
                            b--;
                        }
                        ix[b + 1] = tmp;
                    }

                    for (int p = 0; p + 1 < ic; p += 2) {
                        int32_t xlq = ix[p];
                        int32_t xrq = ix[p + 1];
                        if (xlq >= xrq) {
                            continue;
                        }

                        int32_t xl = (xlq >= 0) ? (xlq >> POLY_FRAC) : -(((-xlq) + POLY_MASK) >> POLY_FRAC);
                        int32_t xr = (xrq >= 0) ? (xrq >> POLY_FRAC) : -((-xrq) >> POLY_FRAC);
                        if (xr < cov_x0 || xl > cov_x1) {
                            continue;
                        }

                        if (xl == xr) {
                            if (xl >= cov_x0 && xl <= cov_x1) {
                                cov_buf[xl - cov_x0] += (uint16_t)((xrq - xlq) * 255 / POLY_ONE);
                            }
                            continue;
                        }

                        if (xl >= cov_x0 && xl <= cov_x1) {
                            int32_t frac = xlq & POLY_MASK;
                            cov_buf[xl - cov_x0] += (uint16_t)((POLY_ONE - frac) * 255 / POLY_ONE);
                        }
                        {
                            int32_t fs = MAX(xl + 1, cov_x0);
                            int32_t fe = MIN(xr - 1, cov_x1);
                            for (int32_t x = fs; x <= fe; x++) {
                                cov_buf[x - cov_x0] += 255;
                            }
                        }
                        if (xr >= cov_x0 && xr <= cov_x1) {
                            int32_t frac = xrq & POLY_MASK;
                            if (frac > 0) {
                                cov_buf[xr - cov_x0] += (uint16_t)(frac * 255 / POLY_ONE);
                            }
                        }
                    }
                }

                em_color_t *row = dest_buf + (size_t)(y - buf_area->y1) * dest_stride;
                for (int32_t x = cov_x0; x <= cov_x1; x++) {
                    uint16_t c = cov_buf[x - cov_x0];
                    if (c == 0) {
                        continue;
                    }
                    em_opa_t px_opa = (c >= POLY_SUB_SAMPLES * 255) ? 255 : (em_opa_t)(c / POLY_SUB_SAMPLES);
                    if (opa < OPA_COVER) {
                        px_opa = (em_opa_t)(((uint32_t)px_opa * opa + 128U) >> 8);
                    }
                    if (px_opa >= OPA_MAX) {
                        row[x - buf_area->x1] = fill;
                    } else if (px_opa > 0U) {
#if EM_BLEND_POLYGON_INWARD_AA || EM_BLEND_POLYGON_SOLID_HARD_EDGE
                        bool center_inside = false;
                        int32_t xc = x * POLY_ONE + POLY_HALF;
                        for (int p = 0; p + 1 < center_ic; p += 2) {
                            if (xc >= center_ix[p] && xc < center_ix[p + 1]) {
                                center_inside = true;
                                break;
                            }
                        }
#endif
#if EM_BLEND_POLYGON_INWARD_AA
                        if (!center_inside) {
                            continue;
                        }
#endif
#if EM_BLEND_POLYGON_SOLID_HARD_EDGE
                        if (opa >= OPA_COVER && center_inside) {
                            row[x - buf_area->x1] = fill;
                        } else {
                            row[x - buf_area->x1] = em_blend_color_mix(color, row[x - buf_area->x1], px_opa, swap);
                        }
#else
                        row[x - buf_area->x1] = em_blend_color_mix(color, row[x - buf_area->x1], px_opa, swap);
#endif
                    }
                }
            }
        }
    }

#undef POLY_FRAC
#undef POLY_ONE
#undef POLY_HALF
#undef POLY_MASK
#undef POLY_MAX_IX
#undef POLY_SUB_SAMPLES
#undef POLY_COV_MAX_W
}

/**********************
 *   PUBLIC FUNCTIONS
 **********************/

void em_sw_blend_perf_reset(em_blend_perf_stats_t *stats)
{
    if (stats == NULL) {
        return;
    }
    memset(stats, 0, sizeof(*stats));
}

void em_sw_blend_perf_bind(em_blend_perf_stats_t *stats)
{
    s_active_perf_stats = stats;
}

void em_sw_blend_perf_unbind(void)
{
    s_active_perf_stats = NULL;
}

em_color_t EM_IRAM em_blend_color_mix(em_color_t c1, em_color_t c2, uint8_t mix, bool swap)
{
    em_color_t ret;

    if (swap) {
        c1.full = c1.full << 8 | c1.full >> 8;
        c2.full = c2.full << 8 | c2.full >> 8;
    }
    /*Source: https://stackoverflow.com/a/50012418/1999969*/
    mix = (uint32_t)((uint32_t)mix + 4) >> 3;
    uint32_t bg = (uint32_t)((uint32_t)c2.full | ((uint32_t)c2.full << 16)) &
                  0x7E0F81F; /*0b00000111111000001111100000011111*/
    uint32_t fg = (uint32_t)((uint32_t)c1.full | ((uint32_t)c1.full << 16)) & 0x7E0F81F;
    uint32_t result = ((((fg - bg) * mix) >> 5) + bg) & 0x7E0F81F;
    ret.full = (uint16_t)((result >> 16) | result);
    if (swap) {
        ret.full = ret.full << 8 | ret.full >> 8;
    }

    return ret;
}

void EM_IRAM em_sw_blend_fill(uint16_t *buf, uint16_t color, size_t pixels)
{
    if ((color & 0xFF) == (color >> 8)) {
        memset(buf, color & 0xFF, pixels * sizeof(uint16_t));
    } else {
        uint32_t color32 = ((uint32_t)color << 16) | color;

        if (((uintptr_t)buf & 0x3) && pixels > 0) {
            *buf++ = color;
            pixels--;
        }

        uint32_t *buf32 = (uint32_t *)buf;
        size_t pairs = pixels / 2;

        for (size_t i = 0; i < pairs; i++) {
            buf32[i] = color32;
        }

        if (pixels & 1) {
            buf[pixels - 1] = color;
        }
    }
}

void em_sw_blend_fill_area(uint16_t *dest_buf, em_coord_t dest_stride,
                            const em_area_t *area, uint16_t color)
{
    int64_t perf_start_us = 0;

    if (dest_buf == NULL || area == NULL) {
        return;
    }
    int32_t w = area->x2 - area->x1;
    int32_t h = area->y2 - area->y1;
    if (w <= 0 || h <= 0) {
        return;
    }
    if (s_active_perf_stats != NULL) {
        perf_start_us = esp_timer_get_time();
    }
    for (int32_t y = area->y1; y < area->y2; y++) {
        uint16_t *row = dest_buf + (size_t)y * dest_stride + area->x1;
        em_sw_blend_fill(row, color, (size_t)w);
    }
    if (s_active_perf_stats != NULL) {
        s_active_perf_stats->fill.calls++;
        s_active_perf_stats->fill.pixels += (uint64_t)w * (uint64_t)h;
        s_active_perf_stats->fill.time_us += em_blend_perf_elapsed_us(perf_start_us);
    }
}

void em_sw_blend_draw(em_color_t *dest_buf, em_coord_t dest_stride,
                       const em_opa_t *mask, em_coord_t mask_stride,
                       em_area_t *clip_area, em_color_t color, em_opa_t opa, bool swap)
{
    int32_t w = clip_area->x2 - clip_area->x1;
    int32_t h = clip_area->y2 - clip_area->y1;
    int64_t perf_start_us = 0;

    int32_t x, y;
    uint32_t c32 = color.full + ((uint32_t)color.full << 16);

    if (w <= 0 || h <= 0) {
        return;
    }

    if (s_active_perf_stats != NULL) {
        perf_start_us = esp_timer_get_time();
    }

    /*Only the mask matters*/
    if (opa >= OPA_MAX) {
        int32_t x_end4 = w - 4;

        for (y = 0; y < h; y++) {
            for (x = 0; x < w && ((uintptr_t)mask & 0x3); x++) {
                FILL_NORMAL_MASK_PX(color, swap)
            }

            for (; x <= x_end4; x += 4) {
                uint32_t mask32 = *((uint32_t *)mask);
                if (mask32 == 0xFFFFFFFF) {
                    if ((uintptr_t)dest_buf & 0x3) {
                        dest_buf[0] = color;
                        ((uint32_t *)(dest_buf + 1))[0] = c32;
                        dest_buf[3] = color;
                    } else {
                        uint32_t *d32 = (uint32_t *)dest_buf;
                        d32[0] = c32;
                        d32[1] = c32;
                    }
                    dest_buf += 4;
                    mask += 4;
                } else if (mask32) {
                    FILL_NORMAL_MASK_PX(color, swap)
                    FILL_NORMAL_MASK_PX(color, swap)
                    FILL_NORMAL_MASK_PX(color, swap)
                    FILL_NORMAL_MASK_PX(color, swap)
                } else { //transparent
                    mask += 4;
                    dest_buf += 4;
                }
            }

            for (; x < w ; x++) {
                FILL_NORMAL_MASK_PX(color, swap)
            }
            dest_buf += (dest_stride - w);
            mask += (mask_stride - w);
        }
    } else { /*With opacity*/
        /*Buffer the result color to avoid recalculating the same color*/
        em_color_t last_dest_color;
        em_color_t last_res_color;
        em_opa_t last_mask = OPA_TRANSP;
        last_dest_color.full = dest_buf[0].full;
        last_res_color.full = dest_buf[0].full;
        em_opa_t opa_tmp = OPA_TRANSP;

        for (y = 0; y < h; y++) {
            for (x = 0; x < w; x++) {
                if (*mask) {
                    if (*mask != last_mask) {
                        opa_tmp = (*mask == OPA_COVER) ? opa : ((uint32_t)((uint32_t)(*mask) * opa) >> 8);
                    }
                    if (*mask != last_mask || last_dest_color.full != dest_buf[x].full) {
                        if (opa_tmp == OPA_COVER) {
                            last_res_color = color;
                        } else {
                            last_res_color = em_blend_color_mix(color, dest_buf[x], opa_tmp, swap);
                        }
                        last_mask = *mask;
                        last_dest_color.full = dest_buf[x].full;
                    }
                    dest_buf[x] = last_res_color;
                }
                mask++;
            }
            dest_buf += dest_stride;
            mask += (mask_stride - w);
        }
    }
    if (s_active_perf_stats != NULL) {
        s_active_perf_stats->color_draw.calls++;
        s_active_perf_stats->color_draw.pixels += (uint64_t)w * (uint64_t)h;
        s_active_perf_stats->color_draw.time_us += em_blend_perf_elapsed_us(perf_start_us);
    }
}

void em_sw_blend_img_draw(em_color_t *dest_buf, em_coord_t dest_stride,
                           const em_color_t *src_buf, em_coord_t src_stride,
                           const em_opa_t *mask, em_coord_t mask_stride,
                           em_area_t *clip_area, bool swap)
{
    int32_t w = clip_area->x2 - clip_area->x1;
    int32_t h = clip_area->y2 - clip_area->y1;
    int64_t perf_start_us = 0;

    int32_t x, y;

    if (w <= 0 || h <= 0) {
        return;
    }

    if (s_active_perf_stats != NULL) {
        perf_start_us = esp_timer_get_time();
    }

    if (mask == NULL) {
        /* src_buf is expected to already be in native framebuffer order */
        size_t row_bytes = (size_t)w * sizeof(em_color_t);
        for (y = 0; y < h; y++) {
            memcpy(dest_buf, src_buf, row_bytes);
            dest_buf += dest_stride;
            src_buf += src_stride;
        }
        if (s_active_perf_stats != NULL) {
            s_active_perf_stats->image_draw.calls++;
            s_active_perf_stats->image_draw.pixels += (uint64_t)w * (uint64_t)h;
            s_active_perf_stats->image_draw.time_us += em_blend_perf_elapsed_us(perf_start_us);
        }
        return;
    }

    em_color_t last_dest_color;
    em_color_t last_res_color;
    em_color_t last_src_color;
    em_opa_t last_mask = OPA_TRANSP;
    last_dest_color.full = dest_buf[0].full;
    last_res_color.full = dest_buf[0].full;
    last_src_color.full = src_buf[0].full;

    for (y = 0; y < h; y++) {
        for (x = 0; x < w; x++) {
            if (*mask) {
                if (*mask != last_mask || last_dest_color.full != dest_buf[x].full || last_src_color.full != src_buf[x].full) {
                    if (*mask == OPA_COVER) {
                        last_res_color = src_buf[x];
                    } else {
                        last_res_color = em_blend_color_mix(src_buf[x], dest_buf[x], *mask, swap);
                    }
                    last_mask = *mask;
                    last_dest_color.full = dest_buf[x].full;
                    last_src_color.full = src_buf[x].full;
                }
                dest_buf[x] = last_res_color;
            }
            mask++;
        }
        dest_buf += dest_stride;
        src_buf += src_stride;
        mask += (mask_stride - w);
    }
    if (s_active_perf_stats != NULL) {
        s_active_perf_stats->image_draw.calls++;
        s_active_perf_stats->image_draw.pixels += (uint64_t)w * (uint64_t)h;
        s_active_perf_stats->image_draw.time_us += em_blend_perf_elapsed_us(perf_start_us);
    }
}

#define FRAC_BITS     16
#define FRAC_HALF     (1 << (FRAC_BITS - 1))
#define XY_SUB_ONE    EM_MESH_FRAC_ONE
#define XY_SUB_HALF   EM_MESH_FRAC_HALF
#define MIX_CLEAR_MAX 3U
#define MIX_COVER_MIN 252U

/* Keep the alpha thresholds identical for contiguous and affine texture samples. */
static inline void EM_IRAM em_blend_masked_texel(em_color_t *dst, const em_color_t *src, uint8_t alpha)
{
    if (alpha <= MIX_CLEAR_MAX) {
        return;
    }
    if (alpha >= 253U) {
        *dst = *src;
    } else {
        em_opa_t effective = alpha > 128U ? alpha - 1U : alpha;
        *dst = em_blend_color_mix_noswap(*src, *dst, effective);
    }
}

static inline uint16_t em_bswap16_u16(uint16_t v)
{
    return (uint16_t)((v >> 8) | (v << 8));
}

static inline uint64_t em_rgb565_unpack64(uint16_t c)
{
    return ((uint64_t)(c & 0xF800U) << 32) | ((uint64_t)(c & 0x07E0U) << 16) | (uint64_t)(c & 0x001FU);
}

static inline uint16_t em_rgb565_pack64_q16(uint64_t acc)
{
    const uint64_t bias = (UINT64_C(32768) << 43) | (UINT64_C(32768) << 21) | UINT64_C(32768);
    uint64_t s = acc + bias;
    return (uint16_t)(((s >> 48) & 0xF800U) | ((s >> 32) & 0x07E0U) | ((s >> 16) & 0x001FU));
}

static inline uint16_t em_rgb565_lerp_premul(
    uint16_t c00, uint16_t c10, uint16_t c01, uint16_t c11,
    uint32_t a00, uint32_t a10, uint32_t a01, uint32_t a11,
    uint32_t w00, uint32_t w10, uint32_t w01, uint32_t w11)
{
    if ((a00 & a10 & a01 & a11) >= 253U) {
        return em_rgb565_pack64_q16(
            em_rgb565_unpack64(c00) * w00 +
            em_rgb565_unpack64(c10) * w10 +
            em_rgb565_unpack64(c01) * w01 +
            em_rgb565_unpack64(c11) * w11);
    }
    uint32_t wa00 = (w00 * a00) >> 8;
    uint32_t wa10 = (w10 * a10) >> 8;
    uint32_t wa01 = (w01 * a01) >> 8;
    uint32_t wa11 = (w11 * a11) >> 8;
    uint32_t wa_sum = wa00 + wa10 + wa01 + wa11;
    if (wa_sum == 0U) {
        return em_rgb565_pack64_q16(
            em_rgb565_unpack64(c00) * w00 +
            em_rgb565_unpack64(c10) * w10 +
            em_rgb565_unpack64(c01) * w01 +
            em_rgb565_unpack64(c11) * w11);
    }
    uint32_t half = wa_sum >> 1;
    uint32_t r = (((uint32_t)(c00 >> 11) * wa00 + (uint32_t)(c10 >> 11) * wa10 +
                   (uint32_t)(c01 >> 11) * wa01 + (uint32_t)(c11 >> 11) * wa11 + half) / wa_sum);
    uint32_t g = (((uint32_t)((c00 >> 5) & 0x3FU) * wa00 + (uint32_t)((c10 >> 5) & 0x3FU) * wa10 +
                   (uint32_t)((c01 >> 5) & 0x3FU) * wa01 + (uint32_t)((c11 >> 5) & 0x3FU) * wa11 + half) / wa_sum);
    uint32_t b = (((uint32_t)(c00 & 0x1FU) * wa00 + (uint32_t)(c10 & 0x1FU) * wa10 +
                   (uint32_t)(c01 & 0x1FU) * wa01 + (uint32_t)(c11 & 0x1FU) * wa11 + half) / wa_sum);
    return (uint16_t)((r << 11) | (g << 5) | b);
}

static inline em_opa_t em_sample_bilinear_clamped(
    int32_t u, int32_t v,
    const em_color_t *src_buf, em_coord_t src_stride, em_coord_t src_height,
    const em_opa_t *mask, em_coord_t mask_stride, bool swap,
    em_color_t *out_color)
{
    int32_t x0, x1, y0, y1;
    uint32_t fx, fy;
    if (u <= 0) {
        x0 = 0; x1 = 0; fx = 0U;
    } else {
        x0 = u >> FRAC_BITS;
        if (x0 >= src_stride - 1) {
            x0 = src_stride - 1; x1 = x0; fx = 0U;
        } else {
            x1 = x0 + 1;
            fx = ((uint32_t)u >> 8) & 0xFFU;
        }
    }
    if (v <= 0) {
        y0 = 0; y1 = 0; fy = 0U;
    } else {
        y0 = v >> FRAC_BITS;
        if (y0 >= src_height - 1) {
            y0 = src_height - 1; y1 = y0; fy = 0U;
        } else {
            y1 = y0 + 1;
            fy = ((uint32_t)v >> 8) & 0xFFU;
        }
    }

    uint32_t ifx = 256U - fx;
    uint32_t ify = 256U - fy;
    uint32_t w00 = ifx * ify;
    uint32_t w10 = fx * ify;
    uint32_t w01 = ifx * fy;
    uint32_t w11 = fx * fy;

    uint32_t a00 = 255U, a10 = 255U, a01 = 255U, a11 = 255U;
    em_opa_t out_opa = OPA_COVER;
    if (mask != NULL) {
        size_t mr0 = (size_t)y0 * (size_t)mask_stride;
        size_t mr1 = (size_t)y1 * (size_t)mask_stride;
        a00 = mask[mr0 + (size_t)x0];
        a10 = mask[mr0 + (size_t)x1];
        a01 = mask[mr1 + (size_t)x0];
        a11 = mask[mr1 + (size_t)x1];
        if ((a00 | a10 | a01 | a11) <= MIX_CLEAR_MAX) {
            return 0U;
        }
        uint32_t out_a = (w00 * a00 + w10 * a10 + w01 * a01 + w11 * a11 + 32768U) >> 16;
        if (out_a <= MIX_CLEAR_MAX) {
            return 0U;
        }
        out_opa = (em_opa_t)out_a;
    }

    size_t sr0 = (size_t)y0 * (size_t)src_stride;
    size_t sr1 = (size_t)y1 * (size_t)src_stride;
    uint16_t c00 = src_buf[sr0 + (size_t)x0].full;
    uint16_t c10 = src_buf[sr0 + (size_t)x1].full;
    uint16_t c01 = src_buf[sr1 + (size_t)x0].full;
    uint16_t c11 = src_buf[sr1 + (size_t)x1].full;
    if (swap) {
        c00 = em_bswap16_u16(c00);
        c10 = em_bswap16_u16(c10);
        c01 = em_bswap16_u16(c01);
        c11 = em_bswap16_u16(c11);
    }
    uint16_t mixed = em_rgb565_lerp_premul(c00, c10, c01, c11, a00, a10, a01, a11, w00, w10, w01, w11);
    out_color->full = swap ? em_bswap16_u16(mixed) : mixed;
    return out_opa;
}

static inline void EM_IRAM em_blend_bilinear_masked_span(
    em_color_t *dst, const em_color_t *src_buf, const uint8_t *mask,
    int32_t src_stride, int32_t span,
    int32_t u_cur, int32_t v_cur, int32_t du_dx, int32_t dv_dx)
{
    for (int32_t dx = 0; dx <= span; ++dx, u_cur += du_dx, v_cur += dv_dx) {
        int32_t sx = u_cur >> FRAC_BITS;
        int32_t sy = v_cur >> FRAC_BITS;
        size_t idx0 = (size_t)sy * (size_t)src_stride + (size_t)sx;
        size_t idx1 = idx0 + (size_t)src_stride;
        uint32_t a00 = mask[idx0];
        uint32_t a10 = mask[idx0 + 1U];
        uint32_t a01 = mask[idx1];
        uint32_t a11 = mask[idx1 + 1U];
        if ((a00 | a10 | a01 | a11) <= MIX_CLEAR_MAX) {
            continue;
        }
        uint32_t fx = ((uint32_t)u_cur >> 8) & 0xFFU;
        uint32_t fy = ((uint32_t)v_cur >> 8) & 0xFFU;
        uint32_t ifx = 256U - fx;
        uint32_t ify = 256U - fy;
        uint32_t w00 = ifx * ify;
        uint32_t w10 = fx * ify;
        uint32_t w01 = ifx * fy;
        uint32_t w11 = fx * fy;
        uint32_t out_a = (w00 * a00 + w10 * a10 + w01 * a01 + w11 * a11 + 32768U) >> 16;
        if (out_a <= MIX_CLEAR_MAX) {
            continue;
        }
        em_color_t out_c;
        out_c.full = em_rgb565_lerp_premul(
            src_buf[idx0].full, src_buf[idx0 + 1U].full,
            src_buf[idx1].full, src_buf[idx1 + 1U].full,
            a00, a10, a01, a11, w00, w10, w01, w11);
        em_blend_masked_texel(dst + dx, &out_c, (uint8_t)out_a);
    }
}

#if EM_X86_64_HOST
__attribute__((target("avx2")))
static inline void em_store_masked_rgb565x8(em_color_t *dst, __m256i fg, __m256i a)
{
    const __m256i channels = _mm256_set1_epi32(0x7e0f81f);
    const __m256i low16 = _mm256_set1_epi32(UINT16_MAX);
    if (_mm256_movemask_epi8(_mm256_cmpgt_epi32(a, _mm256_set1_epi32(252))) != -1) {
        /* Same effective alpha and 0..32 RGB565 weight as the scalar
         * sampler, including the clear and cover endpoints of mixed groups. */
        __m256i bg = _mm256_cvtepu16_epi32(_mm_loadu_si128((const __m128i *)dst));
        bg = _mm256_and_si256(_mm256_or_si256(bg, _mm256_slli_epi32(bg, 16)), channels);
        fg = _mm256_and_si256(_mm256_or_si256(fg, _mm256_slli_epi32(fg, 16)), channels);
        __m256i effective = _mm256_add_epi32(a, _mm256_cmpgt_epi32(a, _mm256_set1_epi32(128)));
        __m256i mix = _mm256_srli_epi32(_mm256_add_epi32(effective, _mm256_set1_epi32(4)), 3);
        __m256i delta = _mm256_mullo_epi32(_mm256_sub_epi32(fg, bg), mix);
        __m256i rgb = _mm256_and_si256(_mm256_add_epi32(bg, _mm256_srli_epi32(delta, 5)), channels);
        fg = _mm256_and_si256(_mm256_or_si256(rgb, _mm256_srli_epi32(rgb, 16)), low16);
    }
    __m128i packed = _mm_packus_epi32(_mm256_castsi256_si128(fg), _mm256_extracti128_si256(fg, 1));
    _mm_storeu_si128((__m128i *)dst, packed);
}

/* Gather reads a 32-bit word at each texel. Dispatch leaves at least one
 * complete source row after both affine endpoints for those wider loads. */
__attribute__((target("avx2")))
static void em_blend_masked_affine_avx2(em_color_t *dst, const em_color_t *src,
                                        const uint8_t *mask, int stride, int count,
                                        int32_t u, int32_t v, int32_t du, int32_t dv)
{
    const __m256i lanes = _mm256_setr_epi32(0, 1, 2, 3, 4, 5, 6, 7);
    __m256i us = _mm256_add_epi32(_mm256_set1_epi32(u), _mm256_mullo_epi32(lanes, _mm256_set1_epi32(du)));
    __m256i vs = _mm256_add_epi32(_mm256_set1_epi32(v), _mm256_mullo_epi32(lanes, _mm256_set1_epi32(dv)));
    const __m256i low16 = _mm256_set1_epi32(UINT16_MAX);
    while (count >= 8) {
        __m256i row = _mm256_mullo_epi32(_mm256_srai_epi32(vs, FRAC_BITS), _mm256_set1_epi32(stride));
        __m256i pos = _mm256_add_epi32(row, _mm256_srai_epi32(us, FRAC_BITS));
        __m256i a = _mm256_and_si256(_mm256_i32gather_epi32((const int *)mask, pos, 1), _mm256_set1_epi32(255));
        if (!_mm256_testz_si256(a, _mm256_set1_epi32(0xfc))) {
            __m256i fg = _mm256_and_si256(_mm256_i32gather_epi32((const int *)src, pos, 2), low16);
            em_store_masked_rgb565x8(dst, fg, a);
        }
        count -= 8;
        dst += 8;
        u += 8 * du;
        v += 8 * dv;
        us = _mm256_add_epi32(us, _mm256_set1_epi32(8 * du));
        vs = _mm256_add_epi32(vs, _mm256_set1_epi32(8 * dv));
    }
    for (int i = 0; i < count; ++i, u += du, v += dv) {
        size_t pos = (size_t)(v >> FRAC_BITS) * stride + (u >> FRAC_BITS);
        em_blend_masked_texel(dst + i, src + pos, mask[pos]);
    }
}

__attribute__((target("avx2")))
static void em_blend_masked_row_avx2(em_color_t *dst, const em_color_t *src, const uint8_t *mask,
                                     int count, int32_t u, int32_t du, bool consecutive)
{
    const __m256i offsets = _mm256_mullo_epi32(_mm256_setr_epi32(0, 1, 2, 3, 4, 5, 6, 7), _mm256_set1_epi32(du));
    while (count >= 8) {
        int x = u >> FRAC_BITS;
        uint64_t alphas;
        memcpy(&alphas, mask + x, sizeof(alphas));
        if (alphas & UINT64_C(0xfcfcfcfcfcfcfcfc)) {
            __m256i colors = _mm256_cvtepu16_epi32(_mm_loadu_si128((const __m128i *)(src + x)));
            __m256i a = _mm256_cvtepu8_epi32(_mm_loadl_epi64((const __m128i *)(mask + x)));
            if (!consecutive) {
                /* With 0 <= du <= 1 texel, eight samples fit in this window. */
                __m256i fractions = _mm256_add_epi32(_mm256_set1_epi32(u & ((1 << FRAC_BITS) - 1)), offsets);
                __m256i indices = _mm256_srli_epi32(fractions, FRAC_BITS);
                colors = _mm256_permutevar8x32_epi32(colors, indices);
                a = _mm256_permutevar8x32_epi32(a, indices);
            }
            em_store_masked_rgb565x8(dst, colors, a);
        }
        count -= 8;
        dst += 8;
        u += 8 * du;
    }
    for (int i = 0; i < count; ++i, u += du) {
        int x = u >> FRAC_BITS;
        em_blend_masked_texel(dst + i, src + x, mask[x]);
    }
}

static bool em_ranges_disjoint(const void *a, size_t a_size, const void *b, size_t b_size)
{
    uintptr_t x = (uintptr_t)a, y = (uintptr_t)b;
    return x <= y ? y - x >= a_size : x - y >= b_size;
}
#endif

static inline void EM_IRAM em_blend_masked_row(em_color_t *dst, const em_color_t *src,
                                       const uint8_t *mask, int32_t count)
{
    while (count >= 4) {
        uint32_t alphas;
        memcpy(&alphas, mask, sizeof(alphas));
        /* A8 values 253 and 255 both fully cover; values 0..3 are clear.
         * Other combinations (including 254) use the exact per-texel rule. */
        if ((alphas & UINT32_C(0xfdfdfdfd)) == UINT32_C(0xfdfdfdfd)) {
            for (int i = 0; i < 4; ++i) {
                dst[i] = src[i];
            }
        } else if ((alphas & UINT32_C(0xfcfcfcfc)) != 0) {
            for (int i = 0; i < 4; ++i) {
                em_blend_masked_texel(dst + i, src + i, mask[i]);
            }
        }
        dst += 4;
        src += 4;
        mask += 4;
        count -= 4;
    }
    for (int i = 0; i < count; ++i) {
        em_blend_masked_texel(dst + i, src + i, mask[i]);
    }
}

static inline void EM_IRAM em_blend_masked_span(em_color_t *dst, const em_color_t *src_buf,
                                        const uint8_t *mask, int32_t src_stride, int32_t simd_y_end, int32_t span,
                                        int32_t sx0, int32_t sx1, int32_t sy0, int32_t sy1,
                                        int32_t u_cur, int32_t v_cur, int32_t du_dx, int32_t dv_dx)
{
    int32_t u = u_cur + FRAC_HALF;
    /* Row setup pays off once at least two four-pixel blocks fit. */
    if (span >= 7 && sy0 == sy1) {
        size_t row = (size_t)sy0 * src_stride;
#if EM_X86_64_HOST
        bool consecutive = sx1 - sx0 == span;
        if (span >= 15 && sy0 < simd_y_end && (consecutive || (du_dx >= 0 && du_dx <= (1 << FRAC_BITS)))) {
            em_blend_masked_row_avx2(dst, src_buf + row, mask + row, span + 1, u, du_dx, consecutive);
            return;
        }
#endif
        /* The rounded endpoints of affine (u - screen_x) agree
         * precisely when all samples here are consecutive texels. */
        if (sx1 - sx0 == span) {
            em_blend_masked_row(dst, src_buf + row + sx0, mask + row + sx0, span + 1);
        } else {
            for (int32_t x = 0; x <= span; ++x, u += du_dx) {
                size_t pos = row + (u >> FRAC_BITS);
                em_blend_masked_texel(dst + x, src_buf + pos, mask[pos]);
            }
        }
    } else {
        int32_t v = v_cur + FRAC_HALF;
#if EM_X86_64_HOST
        if (span >= 7 && MAX(sy0, sy1) < simd_y_end) {
            em_blend_masked_affine_avx2(dst, src_buf, mask, src_stride, span + 1,
                                        u, v, du_dx, dv_dx);
            return;
        }
#endif
        for (int32_t x = 0; x <= span; ++x, u += du_dx, v += dv_dx) {
            size_t pos = (size_t)(v >> FRAC_BITS) * src_stride + (u >> FRAC_BITS);
            em_blend_masked_texel(dst + x, src_buf + pos, mask[pos]);
        }
    }
}

static void EM_NOINLINE EM_IRAM em_sw_blend_img_tri_slow_span(
    em_color_t *dst, int32_t span,
    int32_t u_cur, int32_t v_cur, int32_t du_dx, int32_t dv_dx,
    bool uv_in_bounds, bool bilinear,
    const em_color_t *src_buf, em_coord_t src_stride, em_coord_t src_height,
    const em_opa_t *mask, em_coord_t mask_stride, em_opa_t opa, bool swap)
{
    if (bilinear) {
        for (int32_t dx = 0; dx <= span; dx++, dst++, u_cur += du_dx, v_cur += dv_dx) {
            em_color_t src_color;
            em_opa_t src_opa = em_sample_bilinear_clamped(
                u_cur, v_cur, src_buf, src_stride, src_height, mask, mask_stride, swap, &src_color);
            if (src_opa == 0U) {
                continue;
            }
            em_opa_t final_opa = (em_opa_t)(((uint32_t)opa * src_opa + 128U) >> 8);
            if (final_opa <= MIX_CLEAR_MAX) {
                continue;
            }
            if (final_opa >= MIX_COVER_MIN) {
                *dst = src_color;
            } else {
                *dst = em_blend_color_mix(src_color, *dst, final_opa, swap);
            }
        }
        return;
    }
    for (int32_t dx = 0; dx <= span; dx++, dst++, u_cur += du_dx, v_cur += dv_dx) {
        int32_t src_x = (u_cur + FRAC_HALF) >> FRAC_BITS;
        int32_t src_y = (v_cur + FRAC_HALF) >> FRAC_BITS;
        if (!uv_in_bounds) {
            src_x = em_sw_blend_clamp_coord(src_x, 0, src_stride - 1);
            src_y = em_sw_blend_clamp_coord(src_y, 0, src_height - 1);
        }
        em_opa_t final_opa = opa;
        if (mask != NULL) {
            em_opa_t src_opa = mask[(size_t)src_y * mask_stride + (size_t)src_x];
            final_opa = (em_opa_t)(((uint32_t)final_opa * src_opa + 128U) >> 8);
        }
        if (final_opa <= MIX_CLEAR_MAX) {
            continue;
        }
        em_color_t src_color = src_buf[(size_t)src_y * (size_t)src_stride + (size_t)src_x];
        if (final_opa >= MIX_COVER_MIN) {
            *dst = src_color;
        } else {
            *dst = em_blend_color_mix(src_color, *dst, final_opa, swap);
        }
    }
}

static void EM_NOINLINE EM_IRAM em_sw_blend_img_tri_outer_aa(
    em_color_t *row_origin, int32_t row_x_off,
    int32_t out_lo, int32_t out_hi,
    bool has_in, int32_t in_lo, int32_t in_hi,
    int64_t sw0_base, int64_t sw1_base, int64_t sw2_base,
    int32_t u_row, int32_t v_row,
    const em_color_t *src_buf, em_coord_t src_stride, em_coord_t src_height,
    const em_opa_t *mask, em_coord_t mask_stride, em_opa_t opa,
    const em_sw_blend_img_tri_prep_t *prep, bool swap)
{
    const uint8_t shared_edges = prep->shared_edges;
    const uint64_t aa_lim0 = (uint64_t)prep->e0_len * EM_BLEND_TRI_EDGE_AA_RANGE;
    const uint64_t aa_lim1 = (uint64_t)prep->e1_len * EM_BLEND_TRI_EDGE_AA_RANGE;
    const uint64_t aa_lim2 = (uint64_t)prep->e2_len * EM_BLEND_TRI_EDGE_AA_RANGE;
    /* Outside AA needs an exposed edge at least one distance unit outside.
     * Edge functions are linear, so the minimum is at one end of this row. */
    if (((shared_edges & 1U) || sw0_base + (int64_t)prep->ds0_x *
         (prep->ds0_x < 0 ? out_hi : out_lo) > -prep->e0_len) &&
        ((shared_edges & 2U) || sw1_base + (int64_t)prep->ds1_x *
         (prep->ds1_x < 0 ? out_hi : out_lo) > -prep->e1_len) &&
        ((shared_edges & 4U) || sw2_base + (int64_t)prep->ds2_x *
         (prep->ds2_x < 0 ? out_hi : out_lo) > -prep->e2_len)) {
        return;
    }
    bool has_out = true;
    if (!(shared_edges & 0x01U)) {
        has_out = has_out && em_sw_blend_clip_span(sw0_base, prep->ds0_x, -(int64_t)(aa_lim0 - 1U), &out_lo, &out_hi);
    }
    if (!(shared_edges & 0x02U)) {
        has_out = has_out && em_sw_blend_clip_span(sw1_base, prep->ds1_x, -(int64_t)(aa_lim1 - 1U), &out_lo, &out_hi);
    }
    if (!(shared_edges & 0x04U)) {
        has_out = has_out && em_sw_blend_clip_span(sw2_base, prep->ds2_x, -(int64_t)(aa_lim2 - 1U), &out_lo, &out_hi);
    }
    if (!has_out) {
        return;
    }

    int32_t segs[2][2];
    int seg_count = 0;
    if (!has_in) {
        segs[0][0] = out_lo;
        segs[0][1] = out_hi;
        seg_count = 1;
    } else {
        if (out_lo < in_lo) {
            segs[seg_count][0] = out_lo;
            segs[seg_count][1] = (out_hi < in_lo - 1) ? out_hi : (in_lo - 1);
            if (segs[seg_count][0] <= segs[seg_count][1]) {
                seg_count++;
            }
        }
        if (out_hi > in_hi) {
            segs[seg_count][0] = (out_lo > in_hi + 1) ? out_lo : (in_hi + 1);
            segs[seg_count][1] = out_hi;
            if (segs[seg_count][0] <= segs[seg_count][1]) {
                seg_count++;
            }
        }
    }

    const int64_t ds0 = prep->ds0_x;
    const int64_t ds1 = prep->ds1_x;
    const int64_t ds2 = prep->ds2_x;
    const int32_t du_dx = prep->du_dx;
    const int32_t dv_dx = prep->dv_dx;

    for (int si = 0; si < seg_count; si++) {
        int32_t s_lo = segs[si][0];
        int32_t s_hi = segs[si][1];
        int64_t sw0 = sw0_base + (int64_t)s_lo * ds0;
        int64_t sw1 = sw1_base + (int64_t)s_lo * ds1;
        int64_t sw2 = sw2_base + (int64_t)s_lo * ds2;
        int32_t u_cur = (int32_t)((int64_t)u_row + (int64_t)s_lo * du_dx);
        int32_t v_cur = (int32_t)((int64_t)v_row + (int64_t)s_lo * dv_dx);
        em_color_t *dst = row_origin + (row_x_off + s_lo);
        for (int32_t dx = s_lo; dx <= s_hi; dx++, sw0 += ds0, sw1 += ds1, sw2 += ds2, u_cur += du_dx, v_cur += dv_dx, dst++) {
            int32_t max_od = 0;
            if (sw0 < 0 && !(shared_edges & 0x01U)) {
                int32_t d = em_sw_blend_outer_distance((uint64_t)(-sw0), (uint32_t)prep->e0_len, aa_lim0);
                if (d >= EM_BLEND_TRI_EDGE_AA_RANGE) {
                    continue;
                }
                if (d > max_od) {
                    max_od = d;
                }
            }
            if (sw1 < 0 && !(shared_edges & 0x02U)) {
                int32_t d = em_sw_blend_outer_distance((uint64_t)(-sw1), (uint32_t)prep->e1_len, aa_lim1);
                if (d >= EM_BLEND_TRI_EDGE_AA_RANGE) {
                    continue;
                }
                if (d > max_od) {
                    max_od = d;
                }
            }
            if (sw2 < 0 && !(shared_edges & 0x04U)) {
                int32_t d = em_sw_blend_outer_distance((uint64_t)(-sw2), (uint32_t)prep->e2_len, aa_lim2);
                if (d >= EM_BLEND_TRI_EDGE_AA_RANGE) {
                    continue;
                }
                if (d > max_od) {
                    max_od = d;
                }
            }
            if (max_od > 0 && max_od < EM_BLEND_TRI_EDGE_AA_RANGE) {
                em_opa_t aa_opa = (em_opa_t)((EM_BLEND_TRI_EDGE_AA_RANGE - max_od) * 255 / EM_BLEND_TRI_EDGE_AA_RANGE);
                if (opa < OPA_COVER) {
                    aa_opa = (em_opa_t)(((uint32_t)aa_opa * opa + 128U) >> 8);
                }
                em_color_t src_color;
                if (prep->bilinear) {
                    em_opa_t src_opa = em_sample_bilinear_clamped(
                        u_cur, v_cur, src_buf, src_stride, src_height, mask, mask_stride, swap, &src_color);
                    aa_opa = (em_opa_t)(((uint32_t)aa_opa * src_opa + 128U) >> 8);
                } else {
                    int32_t src_x = (u_cur + FRAC_HALF) >> FRAC_BITS;
                    int32_t src_y = (v_cur + FRAC_HALF) >> FRAC_BITS;
                    src_x = em_sw_blend_clamp_coord(src_x, 0, src_stride - 1);
                    src_y = em_sw_blend_clamp_coord(src_y, 0, src_height - 1);
                    if (mask != NULL) {
                        em_opa_t src_opa = mask[(size_t)src_y * mask_stride + (size_t)src_x];
                        aa_opa = (em_opa_t)(((uint32_t)aa_opa * src_opa + 128U) >> 8);
                    }
                    src_color = src_buf[(size_t)src_y * (size_t)src_stride + (size_t)src_x];
                }
                if (aa_opa > MIX_CLEAR_MAX) {
                    if (aa_opa >= MIX_COVER_MIN) {
                        *dst = src_color;
                    } else if (!swap) {
                        *dst = em_blend_color_mix_noswap(src_color, *dst, aa_opa);
                    } else {
                        *dst = em_blend_color_mix(src_color, *dst, aa_opa, true);
                    }
                }
            }
        }
    }
}

static void EM_NOINLINE em_sw_blend_img_tri_inward(
    em_color_t *dest_buf, em_coord_t dest_stride,
    const em_area_t *buf_area, const em_area_t *clip_area,
    const em_color_t *src_buf, em_coord_t src_stride, em_coord_t src_height,
    const em_opa_t *mask, em_coord_t mask_stride, em_opa_t opa,
    const em_sw_blend_img_vertex_t *v0,
    const em_sw_blend_img_vertex_t *v1,
    const em_sw_blend_img_vertex_t *v2,
    uint8_t internal_edges,
    const em_sw_blend_aa_edge_t *extra_aa_edges,
    uint8_t extra_aa_count,
    bool swap)
{
    int64_t area_2x = (int64_t)(v2->x - v0->x) * (int64_t)(v1->y - v0->y)
                      - (int64_t)(v2->y - v0->y) * (int64_t)(v1->x - v0->x);
    uint64_t abs_area_in = (area_2x < 0) ? (uint64_t)(-area_2x) : (uint64_t)area_2x;
    if (abs_area_in < 16U) {
        return;
    }

    int32_t min_x = em_sw_blend_floor_q8_to_int(MIN(v0->x, MIN(v1->x, v2->x))) - 1;
    int32_t min_y = em_sw_blend_floor_q8_to_int(MIN(v0->y, MIN(v1->y, v2->y))) - 1;
    int32_t max_x = em_sw_blend_ceil_q8_to_int(MAX(v0->x, MAX(v1->x, v2->x))) + 1;
    int32_t max_y = em_sw_blend_ceil_q8_to_int(MAX(v0->y, MAX(v1->y, v2->y))) + 1;
    min_x = MAX(min_x, MAX(buf_area->x1, clip_area->x1));
    min_y = MAX(min_y, MAX(buf_area->y1, clip_area->y1));
    max_x = MIN(max_x, MIN(buf_area->x2 - 1, clip_area->x2 - 1));
    max_y = MIN(max_y, MIN(buf_area->y2 - 1, clip_area->y2 - 1));
    if (min_x > max_x || min_y > max_y) {
        return;
    }

    const uint8_t shared_edges = internal_edges & 0x07U;
    const int uv_shift = (internal_edges & EM_BLEND_TRI_UV_Q8) ? 8 : 0;
    const int64_t uv_scale = INT64_C(1) << (FRAC_BITS - uv_shift);

    int32_t e0_a = (int32_t)(v2->y - v1->y);
    int32_t e0_b = (int32_t)(v1->x - v2->x);
    int32_t e1_a = (int32_t)(v0->y - v2->y);
    int32_t e1_b = (int32_t)(v2->x - v0->x);
    int64_t e0_step_x = (int64_t)e0_a * XY_SUB_ONE;
    int64_t e0_step_y = (int64_t)e0_b * XY_SUB_ONE;
    int64_t e1_step_x = (int64_t)e1_a * XY_SUB_ONE;
    int64_t e1_step_y = (int64_t)e1_b * XY_SUB_ONE;
    int32_t e2_a = -(e0_a + e1_a);
    int32_t e2_b = -(e0_b + e1_b);
    int32_t e0_len = (shared_edges & 0x01U) ? 1 : em_sw_blend_isqrt_i64((uint64_t)((int64_t)e0_a * e0_a + (int64_t)e0_b * e0_b));
    int32_t e1_len = (shared_edges & 0x02U) ? 1 : em_sw_blend_isqrt_i64((uint64_t)((int64_t)e1_a * e1_a + (int64_t)e1_b * e1_b));
    int32_t e2_len = (shared_edges & 0x04U) ? 1 : em_sw_blend_isqrt_i64((uint64_t)((int64_t)e2_a * e2_a + (int64_t)e2_b * e2_b));
    if (e0_len < 1) e0_len = 1;
    if (e1_len < 1) e1_len = 1;
    if (e2_len < 1) e2_len = 1;

    int64_t du_dx64 = ((e0_step_x * (v0->u - v2->u) + e1_step_x * (v1->u - v2->u)) * uv_scale) / area_2x;
    int64_t dv_dx64 = ((e0_step_x * (v0->v - v2->v) + e1_step_x * (v1->v - v2->v)) * uv_scale) / area_2x;
    int64_t du_dy64 = ((e0_step_y * (v0->u - v2->u) + e1_step_y * (v1->u - v2->u)) * uv_scale) / area_2x;
    int64_t dv_dy64 = ((e0_step_y * (v0->v - v2->v) + e1_step_y * (v1->v - v2->v)) * uv_scale) / area_2x;

    int32_t sample_x_q8 = min_x * XY_SUB_ONE + XY_SUB_HALF;
    int32_t sample_y_q8 = min_y * XY_SUB_ONE + XY_SUB_HALF;
    int64_t w0_row = (int64_t)(sample_x_q8 - v1->x) * e0_a + (int64_t)(sample_y_q8 - v1->y) * e0_b;
    int64_t w1_row = (int64_t)(sample_x_q8 - v2->x) * e1_a + (int64_t)(sample_y_q8 - v2->y) * e1_b;
    int64_t u_start_num = (int64_t)w0_row * v0->u + (int64_t)w1_row * v1->u
                          + (int64_t)(area_2x - w0_row - w1_row) * v2->u;
    int64_t v_start_num = (int64_t)w0_row * v0->v + (int64_t)w1_row * v1->v
                          + (int64_t)(area_2x - w0_row - w1_row) * v2->v;
    int64_t u_row64 = (u_start_num * uv_scale) / area_2x;
    int64_t v_row64 = (v_start_num * uv_scale) / area_2x;
    {
        int64_t w_span_in = (int64_t)(max_x - min_x);
        int64_t h_span_in = (int64_t)(max_y - min_y);
        int64_t du_dx_a = (du_dx64 < 0) ? -du_dx64 : du_dx64;
        int64_t dv_dx_a = (dv_dx64 < 0) ? -dv_dx64 : dv_dx64;
        int64_t du_dy_a = (du_dy64 < 0) ? -du_dy64 : du_dy64;
        int64_t dv_dy_a = (dv_dy64 < 0) ? -dv_dy64 : dv_dy64;
        int64_t u_row_a = (u_row64 < 0) ? -u_row64 : u_row64;
        int64_t v_row_a = (v_row64 < 0) ? -v_row64 : v_row64;
        if (du_dx_a > INT64_C(0x10000000) || dv_dx_a > INT64_C(0x10000000) ||
            du_dy_a > INT64_C(0x10000000) || dv_dy_a > INT64_C(0x10000000) ||
            u_row_a > INT64_C(0x30000000) || v_row_a > INT64_C(0x30000000)) {
            return;
        }
        if (u_row_a + (w_span_in + 1) * du_dx_a + (h_span_in + 1) * du_dy_a + FRAC_HALF > INT64_C(0x60000000) ||
            v_row_a + (w_span_in + 1) * dv_dx_a + (h_span_in + 1) * dv_dy_a + FRAC_HALF > INT64_C(0x60000000)) {
            return;
        }
    }
    int32_t du_dx = (int32_t)du_dx64;
    int32_t dv_dx = (int32_t)dv_dx64;
    int32_t du_dy = (int32_t)du_dy64;
    int32_t dv_dy = (int32_t)dv_dy64;
    int32_t u_row = (int32_t)u_row64;
    int32_t v_row = (int32_t)v_row64;

    const em_sw_blend_img_vertex_t *edges_a[] = {v1, v2, v0};
    const em_sw_blend_img_vertex_t *edges_b[] = {v2, v0, v1};
    uint8_t excluded = 0;
    for (int edge = 0; edge < 3; edge++) {
        if (internal_edges & (1U << edge)) {
            int64_t dx = (int64_t)edges_b[edge]->x - edges_a[edge]->x;
            int64_t dy = (int64_t)edges_b[edge]->y - edges_a[edge]->y;
            if (area_2x < 0) {
                dx = -dx;
                dy = -dy;
            }
            if (!(dy < 0 || (dy == 0 && dx > 0))) {
                excluded |= (uint8_t)(1U << edge);
            }
        }
    }

    const int32_t width = max_x - min_x + 1;
    const int64_t sign = (area_2x > 0) ? 1 : -1;
    const int64_t ds0 = sign * e0_step_x;
    const int64_t ds1 = sign * e1_step_x;
    const int64_t ds2 = -(ds0 + ds1);
    const int64_t req0 = (excluded & 1U) ? 1 : 0;
    const int64_t req1 = (excluded & 2U) ? 1 : 0;
    const int64_t req2 = (excluded & 4U) ? 1 : 0;

    uint8_t xaa_n = (extra_aa_edges != NULL) ? extra_aa_count : 0;
    if (xaa_n > EM_BLEND_MAX_EXTRA_AA_EDGES) {
        xaa_n = EM_BLEND_MAX_EXTRA_AA_EDGES;
    }
    int64_t xaa_row[EM_BLEND_MAX_EXTRA_AA_EDGES];
    int64_t xaa_sx[EM_BLEND_MAX_EXTRA_AA_EDGES];
    int64_t xaa_sy[EM_BLEND_MAX_EXTRA_AA_EDGES];
    for (uint8_t ei = 0; ei < xaa_n; ei++) {
        xaa_sx[ei] = (int64_t)extra_aa_edges[ei].a * XY_SUB_ONE;
        xaa_sy[ei] = (int64_t)extra_aa_edges[ei].b * XY_SUB_ONE;
        xaa_row[ei] = (int64_t)(sample_x_q8 - extra_aa_edges[ei].vx) * extra_aa_edges[ei].a
                      + (int64_t)(sample_y_q8 - extra_aa_edges[ei].vy) * extra_aa_edges[ei].b;
    }

    for (int32_t y = min_y; y <= max_y; y++) {
        const int64_t sw0_base = sign * w0_row;
        const int64_t sw1_base = sign * w1_row;
        const int64_t sw2_base = sign * (area_2x - w0_row - w1_row);
        int32_t in_lo = 0;
        int32_t in_hi = width - 1;
        const bool has_in = em_sw_blend_clip_span(sw0_base, ds0, req0, &in_lo, &in_hi) &&
                            em_sw_blend_clip_span(sw1_base, ds1, req1, &in_lo, &in_hi) &&
                            em_sw_blend_clip_span(sw2_base, ds2, req2, &in_lo, &in_hi);

        if (has_in) {
            em_color_t *dst_row = dest_buf + (size_t)(y - buf_area->y1) * dest_stride
                                  + (size_t)(min_x - buf_area->x1);
            int64_t sw0 = sw0_base + (int64_t)in_lo * ds0;
            int64_t sw1 = sw1_base + (int64_t)in_lo * ds1;
            int64_t sw2 = sw2_base + (int64_t)in_lo * ds2;
            int32_t u_cur = (int32_t)((int64_t)u_row + (int64_t)in_lo * du_dx);
            int32_t v_cur = (int32_t)((int64_t)v_row + (int64_t)in_lo * dv_dx);
            int64_t xaa[EM_BLEND_MAX_EXTRA_AA_EDGES];
            for (uint8_t ei = 0; ei < xaa_n; ei++) {
                xaa[ei] = xaa_row[ei] + (int64_t)in_lo * xaa_sx[ei];
            }
            em_color_t *dst = dst_row + in_lo;
            for (int32_t dx = in_lo; dx <= in_hi; dx++, sw0 += ds0, sw1 += ds1, sw2 += ds2, u_cur += du_dx, v_cur += dv_dx, dst++) {
                int32_t src_x = (u_cur + FRAC_HALF) >> FRAC_BITS;
                int32_t src_y = (v_cur + FRAC_HALF) >> FRAC_BITS;
                src_x = em_sw_blend_clamp_coord(src_x, 0, src_stride - 1);
                src_y = em_sw_blend_clamp_coord(src_y, 0, src_height - 1);
                em_opa_t final_opa = opa;

                if (EM_BLEND_TRI_EDGE_AA_RANGE > 0) {
                    int32_t min_id = EM_BLEND_TRI_EDGE_AA_RANGE;
                    if (!(shared_edges & 0x01U)) {
                        int32_t d = (int32_t)(sw0 / e0_len);
                        if (d < min_id) min_id = d;
                    }
                    if (!(shared_edges & 0x02U)) {
                        int32_t d = (int32_t)(sw1 / e1_len);
                        if (d < min_id) min_id = d;
                    }
                    if (!(shared_edges & 0x04U)) {
                        int32_t d = (int32_t)(sw2 / e2_len);
                        if (d < min_id) min_id = d;
                    }
                    if (area_2x > 0) {
                        for (uint8_t ei = 0; ei < xaa_n; ei++) {
                            int32_t d = (int32_t)(xaa[ei] / extra_aa_edges[ei].len);
                            if (d < min_id) min_id = d;
                        }
                    } else {
                        for (uint8_t ei = 0; ei < xaa_n; ei++) {
                            int32_t d = (int32_t)((-xaa[ei]) / extra_aa_edges[ei].len);
                            if (d < min_id) min_id = d;
                        }
                    }
                    if (min_id < EM_BLEND_TRI_EDGE_AA_RANGE) {
                        em_opa_t edge_opa = (em_opa_t)((int32_t)min_id * 255 / EM_BLEND_TRI_EDGE_AA_RANGE);
                        final_opa = (em_opa_t)(((uint32_t)final_opa * edge_opa + 128U) >> 8);
                        if (final_opa == 0U) {
                            goto next_inward_px;
                        }
                    }
                }

                em_color_t src_color;
                if ((internal_edges & EM_BLEND_TRI_BILINEAR) != 0) {
                    em_opa_t src_opa = em_sample_bilinear_clamped(
                        u_cur, v_cur, src_buf, src_stride, src_height, mask, mask_stride, swap, &src_color);
                    final_opa = (em_opa_t)(((uint32_t)final_opa * src_opa + 128U) >> 8);
                } else {
                    if (mask != NULL) {
                        em_opa_t src_opa = mask[(size_t)src_y * mask_stride + (size_t)src_x];
                        final_opa = (em_opa_t)(((uint32_t)final_opa * src_opa + 128U) >> 8);
                    }
                    src_color = src_buf[(size_t)src_y * (size_t)src_stride + (size_t)src_x];
                }
                if (final_opa > MIX_CLEAR_MAX) {
                    if (final_opa >= MIX_COVER_MIN) {
                        *dst = src_color;
                    } else {
                        *dst = em_blend_color_mix(src_color, *dst, final_opa, swap);
                    }
                }
next_inward_px:
                for (uint8_t ei = 0; ei < xaa_n; ei++) {
                    xaa[ei] += xaa_sx[ei];
                }
            }
        }

        w0_row += e0_step_y;
        w1_row += e1_step_y;
        u_row += du_dy;
        v_row += dv_dy;
        for (uint8_t ei = 0; ei < xaa_n; ei++) {
            xaa_row[ei] += xaa_sy[ei];
        }
    }
}

bool EM_IRAM em_sw_blend_img_triangle_prepare(em_sw_blend_img_tri_prep_t *prep,
                                             const em_area_t *clip_area,
                                             const em_sw_blend_img_vertex_t *v0,
                                             const em_sw_blend_img_vertex_t *v1,
                                             const em_sw_blend_img_vertex_t *v2,
                                             uint8_t internal_edges)
{
    int64_t area_2x = (int64_t)(v2->x - v0->x) * (int64_t)(v1->y - v0->y)
                      - (int64_t)(v2->y - v0->y) * (int64_t)(v1->x - v0->x);
    const uint64_t abs_area = (area_2x < 0) ? (uint64_t)(-area_2x) : (uint64_t)area_2x;
    if (abs_area < 16U) {
        return false;
    }

    const uint8_t shared_edges = internal_edges & 0x07U;
    const int32_t pad = (shared_edges != 0x07U) ? 1 : 0;
    int32_t min_x = em_sw_blend_floor_q8_to_int(MIN(v0->x, MIN(v1->x, v2->x))) - pad;
    int32_t min_y = em_sw_blend_floor_q8_to_int(MIN(v0->y, MIN(v1->y, v2->y))) - pad;
    int32_t max_x = em_sw_blend_ceil_q8_to_int(MAX(v0->x, MAX(v1->x, v2->x))) + pad;
    int32_t max_y = em_sw_blend_ceil_q8_to_int(MAX(v0->y, MAX(v1->y, v2->y))) + pad;

    min_x = MAX(min_x, clip_area->x1);
    min_y = MAX(min_y, clip_area->y1);
    max_x = MIN(max_x, clip_area->x2 - 1);
    max_y = MIN(max_y, clip_area->y2 - 1);

    if (min_x > max_x || min_y > max_y) {
        return false;
    }
    const int uv_shift = (internal_edges & EM_BLEND_TRI_UV_Q8) ? 8 : 0;
    const int64_t uv_scale = INT64_C(1) << (FRAC_BITS - uv_shift);

    int32_t e0_a = (int32_t)(v2->y - v1->y);
    int32_t e0_b = (int32_t)(v1->x - v2->x);
    int32_t e1_a = (int32_t)(v0->y - v2->y);
    int32_t e1_b = (int32_t)(v2->x - v0->x);
    int64_t e0_step_x = (int64_t)e0_a * XY_SUB_ONE;
    int64_t e0_step_y = (int64_t)e0_b * XY_SUB_ONE;
    int64_t e1_step_x = (int64_t)e1_a * XY_SUB_ONE;
    int64_t e1_step_y = (int64_t)e1_b * XY_SUB_ONE;

    int32_t e0_len = 1, e1_len = 1, e2_len = 1;
    if (shared_edges != 0x07U) {
        int32_t e2_a = -(e0_a + e1_a);
        int32_t e2_b = -(e0_b + e1_b);
        if (!(shared_edges & 0x01U)) {
            e0_len = em_sw_blend_isqrt_i64((uint64_t)((int64_t)e0_a * e0_a + (int64_t)e0_b * e0_b));
            if (e0_len < 1) e0_len = 1;
        }
        if (!(shared_edges & 0x02U)) {
            e1_len = em_sw_blend_isqrt_i64((uint64_t)((int64_t)e1_a * e1_a + (int64_t)e1_b * e1_b));
            if (e1_len < 1) e1_len = 1;
        }
        if (!(shared_edges & 0x04U)) {
            e2_len = em_sw_blend_isqrt_i64((uint64_t)((int64_t)e2_a * e2_a + (int64_t)e2_b * e2_b));
            if (e2_len < 1) e2_len = 1;
        }
    }

    const int64_t sign = (area_2x > 0) ? 1 : -1;
    const uint64_t inv_area = UINT64_MAX / abs_area;

    int64_t du_dx64 = em_div_s64_inv((e0_step_x * (v0->u - v2->u) + e1_step_x * (v1->u - v2->u)) * uv_scale, abs_area, inv_area, sign);
    int64_t dv_dx64 = em_div_s64_inv((e0_step_x * (v0->v - v2->v) + e1_step_x * (v1->v - v2->v)) * uv_scale, abs_area, inv_area, sign);
    int64_t du_dy64 = em_div_s64_inv((e0_step_y * (v0->u - v2->u) + e1_step_y * (v1->u - v2->u)) * uv_scale, abs_area, inv_area, sign);
    int64_t dv_dy64 = em_div_s64_inv((e0_step_y * (v0->v - v2->v) + e1_step_y * (v1->v - v2->v)) * uv_scale, abs_area, inv_area, sign);

    int32_t sample_x_q8 = min_x * XY_SUB_ONE + XY_SUB_HALF;
    int32_t sample_y_q8 = min_y * XY_SUB_ONE + XY_SUB_HALF;
    int64_t w0_row = (int64_t)(sample_x_q8 - v1->x) * e0_a + (int64_t)(sample_y_q8 - v1->y) * e0_b;
    int64_t w1_row = (int64_t)(sample_x_q8 - v2->x) * e1_a + (int64_t)(sample_y_q8 - v2->y) * e1_b;
    int64_t u_start_num = (int64_t)w0_row * v0->u + (int64_t)w1_row * v1->u
                          + (int64_t)(area_2x - w0_row - w1_row) * v2->u;
    int64_t v_start_num = (int64_t)w0_row * v0->v + (int64_t)w1_row * v1->v
                          + (int64_t)(area_2x - w0_row - w1_row) * v2->v;
    int64_t u_row64 = em_div_s64_inv(u_start_num * uv_scale, abs_area, inv_area, sign);
    int64_t v_row64 = em_div_s64_inv(v_start_num * uv_scale, abs_area, inv_area, sign);

    int64_t w_span = (int64_t)(max_x - min_x);
    int64_t h_span = (int64_t)(max_y - min_y);
    int64_t du_dx_a = (du_dx64 < 0) ? -du_dx64 : du_dx64;
    int64_t dv_dx_a = (dv_dx64 < 0) ? -dv_dx64 : dv_dx64;
    int64_t du_dy_a = (du_dy64 < 0) ? -du_dy64 : du_dy64;
    int64_t dv_dy_a = (dv_dy64 < 0) ? -dv_dy64 : dv_dy64;
    int64_t u_row_a = (u_row64 < 0) ? -u_row64 : u_row64;
    int64_t v_row_a = (v_row64 < 0) ? -v_row64 : v_row64;
    if (du_dx_a > INT64_C(0x10000000) || dv_dx_a > INT64_C(0x10000000) ||
        du_dy_a > INT64_C(0x10000000) || dv_dy_a > INT64_C(0x10000000) ||
        u_row_a > INT64_C(0x30000000) || v_row_a > INT64_C(0x30000000)) {
        return false;
    }
    int64_t u_bound = u_row_a + (w_span + 1) * du_dx_a + (h_span + 1) * du_dy_a + FRAC_HALF;
    int64_t v_bound = v_row_a + (w_span + 1) * dv_dx_a + (h_span + 1) * dv_dy_a + FRAC_HALF;
    if (u_bound > INT64_C(0x60000000) || v_bound > INT64_C(0x60000000)) {
        return false;
    }

    uint8_t excluded = 0;
    if (shared_edges != 0U) {
        const em_sw_blend_img_vertex_t *edges_a[] = {v1, v2, v0};
        const em_sw_blend_img_vertex_t *edges_b[] = {v2, v0, v1};
        for (int edge = 0; edge < 3; edge++) {
            if (internal_edges & (1U << edge)) {
                int64_t dx = (int64_t)edges_b[edge]->x - edges_a[edge]->x;
                int64_t dy = (int64_t)edges_b[edge]->y - edges_a[edge]->y;
                if (area_2x < 0) {
                    dx = -dx;
                    dy = -dy;
                }
                if (!(dy < 0 || (dy == 0 && dx > 0))) {
                    excluded |= (uint8_t)(1U << edge);
                }
            }
        }
    }

    prep->sw0_row = sign * w0_row;
    prep->sw1_row = sign * w1_row;
    prep->sw2_row = sign * (area_2x - w0_row - w1_row);
    prep->ds0_x = sign * e0_step_x;
    prep->ds1_x = sign * e1_step_x;
    prep->ds2_x = -(prep->ds0_x + prep->ds1_x);
    prep->ds0_y = sign * e0_step_y;
    prep->ds1_y = sign * e1_step_y;
    prep->ds2_y = -(prep->ds0_y + prep->ds1_y);
    prep->min_x = min_x;
    prep->max_x = max_x;
    prep->min_y = min_y;
    prep->max_y = max_y;
    prep->u_row = (int32_t)u_row64;
    prep->v_row = (int32_t)v_row64;
    prep->du_dx = (int32_t)du_dx64;
    prep->dv_dx = (int32_t)dv_dx64;
    prep->du_dy = (int32_t)du_dy64;
    prep->dv_dy = (int32_t)dv_dy64;
    prep->e0_len = e0_len;
    prep->e1_len = e1_len;
    prep->e2_len = e2_len;
    prep->shared_edges = shared_edges;
    prep->req_mask = excluded;
    {
        bool want_bilinear = (internal_edges & EM_BLEND_TRI_BILINEAR) != 0;
        if (want_bilinear &&
            prep->du_dx == (1 << FRAC_BITS) && prep->dv_dx == 0 &&
            prep->du_dy == 0 && prep->dv_dy == (1 << FRAC_BITS) &&
            (((uint32_t)prep->u_row | (uint32_t)prep->v_row) & 0xFF00U) == 0U) {
            want_bilinear = false;
        }
        prep->bilinear = want_bilinear ? 1U : 0U;
    }
    {
        int64_t ds0x = (prep->ds0_x < 0) ? -prep->ds0_x : prep->ds0_x;
        int64_t ds1x = (prep->ds1_x < 0) ? -prep->ds1_x : prep->ds1_x;
        int64_t ds2x = (prep->ds2_x < 0) ? -prep->ds2_x : prep->ds2_x;
        int64_t ds0y = (prep->ds0_y < 0) ? -prep->ds0_y : prep->ds0_y;
        int64_t ds1y = (prep->ds1_y < 0) ? -prep->ds1_y : prep->ds1_y;
        int64_t ds2y = (prep->ds2_y < 0) ? -prep->ds2_y : prep->ds2_y;
        int64_t sw0a = (prep->sw0_row < 0) ? -prep->sw0_row : prep->sw0_row;
        int64_t sw1a = (prep->sw1_row < 0) ? -prep->sw1_row : prep->sw1_row;
        int64_t sw2a = (prep->sw2_row < 0) ? -prep->sw2_row : prep->sw2_row;
        int64_t b0 = sw0a + w_span * ds0x + h_span * ds0y + (int64_t)e0_len * EM_BLEND_TRI_EDGE_AA_RANGE + ds0x;
        int64_t b1 = sw1a + w_span * ds1x + h_span * ds1y + (int64_t)e1_len * EM_BLEND_TRI_EDGE_AA_RANGE + ds1x;
        int64_t b2 = sw2a + w_span * ds2x + h_span * ds2y + (int64_t)e2_len * EM_BLEND_TRI_EDGE_AA_RANGE + ds2x;
        prep->is_32 = (b0 <= INT64_C(0x60000000) && b1 <= INT64_C(0x60000000) && b2 <= INT64_C(0x60000000) &&
                       u_bound <= INT64_C(0x60000000) && v_bound <= INT64_C(0x60000000)) ? 1U : 0U;
    }
    return true;
}

static void EM_NOINLINE EM_IRAM em_sw_blend_img_tri_outer_aa_32(
    em_color_t *row_origin, int32_t row_x_off,
    int32_t out_lo, int32_t out_hi,
    int32_t sw0_base, int32_t sw1_base, int32_t sw2_base,
    int32_t u_row, int32_t v_row,
    const em_color_t *src_buf, em_coord_t src_stride, em_coord_t src_height,
    const em_opa_t *mask, em_coord_t mask_stride, em_opa_t opa,
    const em_sw_blend_img_tri_prep_t *prep, bool swap)
{
    const uint8_t shared_edges = prep->shared_edges;
    const uint32_t aa_lim0 = (uint32_t)prep->e0_len * EM_BLEND_TRI_EDGE_AA_RANGE;
    const uint32_t aa_lim1 = (uint32_t)prep->e1_len * EM_BLEND_TRI_EDGE_AA_RANGE;
    const uint32_t aa_lim2 = (uint32_t)prep->e2_len * EM_BLEND_TRI_EDGE_AA_RANGE;
    const int32_t ds0 = (int32_t)prep->ds0_x;
    const int32_t ds1 = (int32_t)prep->ds1_x;
    const int32_t ds2 = (int32_t)prep->ds2_x;
    /* Outside AA needs an exposed edge at least one distance unit outside.
     * Edge functions are linear, so the minimum is at one end of this row. */
    if (((shared_edges & 1U) || sw0_base + (int32_t)prep->ds0_x *
         (prep->ds0_x < 0 ? out_hi : out_lo) > -prep->e0_len) &&
        ((shared_edges & 2U) || sw1_base + (int32_t)prep->ds1_x *
         (prep->ds1_x < 0 ? out_hi : out_lo) > -prep->e1_len) &&
        ((shared_edges & 4U) || sw2_base + (int32_t)prep->ds2_x *
         (prep->ds2_x < 0 ? out_hi : out_lo) > -prep->e2_len)) {
        return;
    }
    bool has_out = true;
    if (!(shared_edges & 0x01U)) {
        has_out = has_out && em_sw_blend_clip_span_32(sw0_base, ds0, -(int32_t)(aa_lim0 - 1U), &out_lo, &out_hi);
    }
    if (!(shared_edges & 0x02U)) {
        has_out = has_out && em_sw_blend_clip_span_32(sw1_base, ds1, -(int32_t)(aa_lim1 - 1U), &out_lo, &out_hi);
    }
    if (!(shared_edges & 0x04U)) {
        has_out = has_out && em_sw_blend_clip_span_32(sw2_base, ds2, -(int32_t)(aa_lim2 - 1U), &out_lo, &out_hi);
    }
    if (!has_out) {
        return;
    }

    /* An exposed edge contributes only when its signed value reaches -length.
     * Skip the span where all exposed edges give zero AA distance, including
     * pixels outside shared edges that would otherwise be visited. */
    int32_t no_aa_lo = out_lo;
    int32_t no_aa_hi = out_hi;
    bool has_no_aa_span = true;
    if (!(shared_edges & 0x01U)) {
        has_no_aa_span = has_no_aa_span &&
                         em_sw_blend_clip_span_32(sw0_base, ds0, 1 - prep->e0_len, &no_aa_lo, &no_aa_hi);
    }
    if (!(shared_edges & 0x02U)) {
        has_no_aa_span = has_no_aa_span &&
                         em_sw_blend_clip_span_32(sw1_base, ds1, 1 - prep->e1_len, &no_aa_lo, &no_aa_hi);
    }
    if (!(shared_edges & 0x04U)) {
        has_no_aa_span = has_no_aa_span &&
                         em_sw_blend_clip_span_32(sw2_base, ds2, 1 - prep->e2_len, &no_aa_lo, &no_aa_hi);
    }

    int32_t segs[2][2];
    int seg_count = 0;
    if (!has_no_aa_span) {
        segs[0][0] = out_lo;
        segs[0][1] = out_hi;
        seg_count = 1;
    } else {
        if (out_lo < no_aa_lo) {
            segs[seg_count][0] = out_lo;
            segs[seg_count][1] = no_aa_lo - 1;
            seg_count++;
        }
        if (no_aa_hi < out_hi) {
            segs[seg_count][0] = no_aa_hi + 1;
            segs[seg_count][1] = out_hi;
            seg_count++;
        }
    }

    const int32_t du_dx = prep->du_dx;
    const int32_t dv_dx = prep->dv_dx;
    const bool fast_mask = (opa == OPA_COVER && !swap && mask != NULL && mask_stride == src_stride);

    for (int si = 0; si < seg_count; si++) {
        int32_t s_lo = segs[si][0];
        int32_t s_hi = segs[si][1];
        int32_t sw0 = sw0_base + s_lo * ds0;
        int32_t sw1 = sw1_base + s_lo * ds1;
        int32_t sw2 = sw2_base + s_lo * ds2;
        int32_t u_cur = u_row + s_lo * du_dx;
        int32_t v_cur = v_row + s_lo * dv_dx;
        em_color_t *dst = row_origin + (row_x_off + s_lo);
        for (int32_t dx = s_lo; dx <= s_hi; dx++, sw0 += ds0, sw1 += ds1, sw2 += ds2, u_cur += du_dx, v_cur += dv_dx, dst++) {
            int32_t max_od = 0;
            if (sw0 < 0 && !(shared_edges & 0x01U)) {
                int32_t d = em_sw_blend_outer_distance_32((uint32_t)(-sw0), (uint32_t)prep->e0_len, aa_lim0);
                if (d >= EM_BLEND_TRI_EDGE_AA_RANGE) {
                    continue;
                }
                if (d > max_od) {
                    max_od = d;
                }
            }
            if (sw1 < 0 && !(shared_edges & 0x02U)) {
                int32_t d = em_sw_blend_outer_distance_32((uint32_t)(-sw1), (uint32_t)prep->e1_len, aa_lim1);
                if (d >= EM_BLEND_TRI_EDGE_AA_RANGE) {
                    continue;
                }
                if (d > max_od) {
                    max_od = d;
                }
            }
            if (sw2 < 0 && !(shared_edges & 0x04U)) {
                int32_t d = em_sw_blend_outer_distance_32((uint32_t)(-sw2), (uint32_t)prep->e2_len, aa_lim2);
                if (d >= EM_BLEND_TRI_EDGE_AA_RANGE) {
                    continue;
                }
                if (d > max_od) {
                    max_od = d;
                }
            }
            if (max_od > 0 && max_od < EM_BLEND_TRI_EDGE_AA_RANGE) {
                em_opa_t aa_opa = (em_opa_t)((EM_BLEND_TRI_EDGE_AA_RANGE - max_od) * 255 / EM_BLEND_TRI_EDGE_AA_RANGE);
                if (prep->bilinear) {
                    if (opa < OPA_COVER) {
                        aa_opa = (em_opa_t)(((uint32_t)aa_opa * opa + 128U) >> 8);
                    }
                    em_color_t src_color;
                    em_opa_t src_opa = em_sample_bilinear_clamped(
                        u_cur, v_cur, src_buf, src_stride, src_height, mask, mask_stride, swap, &src_color);
                    aa_opa = (em_opa_t)(((uint32_t)aa_opa * src_opa + 128U) >> 8);
                    if (aa_opa > MIX_CLEAR_MAX) {
                        if (aa_opa >= MIX_COVER_MIN) {
                            *dst = src_color;
                        } else if (!swap) {
                            *dst = em_blend_color_mix_noswap(src_color, *dst, aa_opa);
                        } else {
                            *dst = em_blend_color_mix(src_color, *dst, aa_opa, true);
                        }
                    }
                    continue;
                }
                int32_t src_x = (u_cur + FRAC_HALF) >> FRAC_BITS;
                int32_t src_y = (v_cur + FRAC_HALF) >> FRAC_BITS;
                src_x = em_sw_blend_clamp_coord(src_x, 0, src_stride - 1);
                src_y = em_sw_blend_clamp_coord(src_y, 0, src_height - 1);
                if (fast_mask) {
                    size_t tex_idx = (size_t)src_y * (size_t)src_stride + (size_t)src_x;
                    em_opa_t src_opa = mask[tex_idx];
                    aa_opa = (em_opa_t)(((uint32_t)aa_opa * src_opa + 128U) >> 8);
                    if (aa_opa > MIX_CLEAR_MAX) {
                        em_color_t src_color = src_buf[tex_idx];
                        if (aa_opa >= MIX_COVER_MIN) {
                            *dst = src_color;
                        } else {
                            *dst = em_blend_color_mix_noswap(src_color, *dst, aa_opa);
                        }
                    }
                } else {
                    if (opa < OPA_COVER) {
                        aa_opa = (em_opa_t)(((uint32_t)aa_opa * opa + 128U) >> 8);
                    }
                    if (mask != NULL) {
                        em_opa_t src_opa = mask[(size_t)src_y * mask_stride + (size_t)src_x];
                        aa_opa = (em_opa_t)(((uint32_t)aa_opa * src_opa + 128U) >> 8);
                    }
                    if (aa_opa > MIX_CLEAR_MAX) {
                        em_color_t src_color = src_buf[(size_t)src_y * (size_t)src_stride + (size_t)src_x];
                        if (aa_opa >= MIX_COVER_MIN) {
                            *dst = src_color;
                        } else if (!swap) {
                            *dst = em_blend_color_mix_noswap(src_color, *dst, aa_opa);
                        } else {
                            *dst = em_blend_color_mix(src_color, *dst, aa_opa, true);
                        }
                    }
                }
            }
        }
    }
}

static void EM_NOINLINE EM_IRAM em_sw_blend_img_triangle_draw_prepared_32(
    em_color_t *dest_buf, em_coord_t dest_stride,
    const em_area_t *buf_area,
    int32_t y_start, int32_t y_end, int32_t base_lo, int32_t base_hi,
    const em_color_t *src_buf, em_coord_t src_stride, em_coord_t src_height,
    const em_opa_t *mask, em_coord_t mask_stride,
    em_opa_t opa,
    const em_sw_blend_img_tri_prep_t *prep,
    bool swap)
{
    int32_t dy = y_start - prep->min_y;
    const int32_t ds0 = (int32_t)prep->ds0_x;
    const int32_t ds1 = (int32_t)prep->ds1_x;
    const int32_t ds2 = (int32_t)prep->ds2_x;
    const int32_t dy0 = (int32_t)prep->ds0_y;
    const int32_t dy1 = (int32_t)prep->ds1_y;
    const int32_t dy2 = (int32_t)prep->ds2_y;
    int32_t sw0_base = (int32_t)prep->sw0_row + dy * dy0;
    int32_t sw1_base = (int32_t)prep->sw1_row + dy * dy1;
    int32_t sw2_base = (int32_t)prep->sw2_row + dy * dy2;
    int32_t u_row = prep->u_row + dy * prep->du_dy;
    int32_t v_row = prep->v_row + dy * prep->dv_dy;

    const int32_t du_dx = prep->du_dx;
    const int32_t dv_dx = prep->dv_dx;
    const int32_t req0 = (prep->req_mask & 1U) ? 1 : 0;
    const int32_t req1 = (prep->req_mask & 2U) ? 1 : 0;
    const int32_t req2 = (prep->req_mask & 4U) ? 1 : 0;
    const bool same_mask_stride = (mask != NULL && mask_stride == src_stride);
    const bool need_outer_aa = (prep->shared_edges != 0x07U);
    const int32_t row_x_off = prep->min_x - buf_area->x1;
    em_color_t *row_origin = dest_buf + (size_t)(y_start - buf_area->y1) * dest_stride;

#if EM_X86_64_HOST
    const size_t dest_bytes = (size_t)(buf_area->y2 - buf_area->y1) * dest_stride * sizeof(*dest_buf);
    const size_t texels = (size_t)src_stride * src_height;
    /* Both vector samplers read words or windows at an in-bounds texel.
     * Reserving one source row also covers up to seven following texels. */
    const bool allow_simd = same_mask_stride && opa == OPA_COVER && !swap &&
        src_stride >= 8 && __builtin_cpu_supports("avx2") &&
        em_ranges_disjoint(dest_buf, dest_bytes, src_buf, texels * sizeof(*src_buf)) &&
        em_ranges_disjoint(dest_buf, dest_bytes, mask, texels);
    const int32_t simd_y_end = allow_simd ? src_height - 1 : 0;
#else
    const int32_t simd_y_end = 0;
#endif

    for (int32_t y = y_start; y <= y_end; y++, row_origin += dest_stride) {
        int32_t in_lo = base_lo;
        int32_t in_hi = base_hi;
        const bool has_in = em_sw_blend_clip_span_32(sw0_base, ds0, req0, &in_lo, &in_hi) &&
                            em_sw_blend_clip_span_32(sw1_base, ds1, req1, &in_lo, &in_hi) &&
                            em_sw_blend_clip_span_32(sw2_base, ds2, req2, &in_lo, &in_hi);

        if (has_in) {
            int32_t u_cur = u_row + in_lo * du_dx;
            int32_t v_cur = v_row + in_lo * dv_dx;
            em_color_t *dst = row_origin + (row_x_off + in_lo);
            int32_t span = in_hi - in_lo;

            int32_t sx0 = (u_cur + FRAC_HALF) >> FRAC_BITS;
            int32_t sy0 = (v_cur + FRAC_HALF) >> FRAC_BITS;
            int32_t u_end = u_cur + span * du_dx;
            int32_t v_end = v_cur + span * dv_dx;
            int32_t sx1 = (u_end + FRAC_HALF) >> FRAC_BITS;
            int32_t sy1 = (v_end + FRAC_HALF) >> FRAC_BITS;
            bool uv_in_bounds = ((unsigned)sx0 < (unsigned)src_stride) &&
                                ((unsigned)sx1 < (unsigned)src_stride) &&
                                ((unsigned)sy0 < (unsigned)src_height) &&
                                ((unsigned)sy1 < (unsigned)src_height);

            if (prep->bilinear) {
                bool bi_in_bounds = (u_cur >= 0) && (u_end >= 0) &&
                                    ((u_cur >> FRAC_BITS) < src_stride - 1) &&
                                    ((u_end >> FRAC_BITS) < src_stride - 1) &&
                                    (v_cur >= 0) && (v_end >= 0) &&
                                    ((v_cur >> FRAC_BITS) < src_height - 1) &&
                                    ((v_end >> FRAC_BITS) < src_height - 1);
                if (bi_in_bounds && same_mask_stride && opa == OPA_COVER && !swap) {
                    em_blend_bilinear_masked_span(dst, src_buf, mask, src_stride, span,
                                                  u_cur, v_cur, du_dx, dv_dx);
                } else {
                    em_sw_blend_img_tri_slow_span(dst, span, u_cur, v_cur, du_dx, dv_dx,
                                                  false, true, src_buf, src_stride, src_height,
                                                  mask, mask_stride, opa, swap);
                }
            } else if (uv_in_bounds && same_mask_stride && opa == OPA_COVER && !swap) {
                em_blend_masked_span(dst, src_buf, mask, src_stride, simd_y_end, span, sx0, sx1, sy0, sy1,
                                     u_cur, v_cur, du_dx, dv_dx);
            } else if (uv_in_bounds && mask == NULL && opa >= MIX_COVER_MIN) {
                int32_t u_b = u_cur + FRAC_HALF;
                int32_t v_b = v_cur + FRAC_HALF;
                for (int32_t dx = 0; dx <= span; dx++, dst++, u_b += du_dx, v_b += dv_dx) {
                    int32_t sx = u_b >> FRAC_BITS;
                    int32_t sy = v_b >> FRAC_BITS;
                    *dst = src_buf[(size_t)sy * (size_t)src_stride + (size_t)sx];
                }
            } else {
                em_sw_blend_img_tri_slow_span(dst, span, u_cur, v_cur, du_dx, dv_dx,
                                              uv_in_bounds, false, src_buf, src_stride, src_height,
                                              mask, mask_stride, opa, swap);
            }
        }

        if (need_outer_aa && !(has_in && in_lo == base_lo && in_hi == base_hi)) {
            em_sw_blend_img_tri_outer_aa_32(row_origin, row_x_off, base_lo, base_hi,
                                            sw0_base, sw1_base, sw2_base,
                                            u_row, v_row,
                                            src_buf, src_stride, src_height,
                                            mask, mask_stride, opa, prep, swap);
        }

        sw0_base += dy0;
        sw1_base += dy1;
        sw2_base += dy2;
        u_row += prep->du_dy;
        v_row += prep->dv_dy;
    }
}

void EM_IRAM em_sw_blend_img_triangle_draw_prepared(em_color_t *dest_buf, em_coord_t dest_stride,
                                                    const em_area_t *buf_area, const em_area_t *clip_area,
                                                    const em_color_t *src_buf, em_coord_t src_stride, em_coord_t src_height,
                                                    const em_opa_t *mask, em_coord_t mask_stride,
                                                    em_opa_t opa,
                                                    const em_sw_blend_img_tri_prep_t *prep,
                                                    bool swap)
{
    int32_t y_start = MAX(prep->min_y, MAX(buf_area->y1, clip_area->y1));
    int32_t y_end = MIN(prep->max_y, MIN(buf_area->y2 - 1, clip_area->y2 - 1));
    int32_t x_lo_clip = MAX(buf_area->x1, clip_area->x1);
    int32_t x_hi_clip = MIN(buf_area->x2 - 1, clip_area->x2 - 1);
    if (y_start > y_end || x_lo_clip > prep->max_x || x_hi_clip < prep->min_x) {
        return;
    }

    int32_t base_lo = (x_lo_clip > prep->min_x) ? (x_lo_clip - prep->min_x) : 0;
    int32_t base_hi = (x_hi_clip < prep->max_x) ? (x_hi_clip - prep->min_x) : (prep->max_x - prep->min_x);
    if (prep->is_32) {
        em_sw_blend_img_triangle_draw_prepared_32(dest_buf, dest_stride, buf_area,
                                                  y_start, y_end, base_lo, base_hi,
                                                  src_buf, src_stride, src_height,
                                                  mask, mask_stride, opa, prep, swap);
        return;
    }
    int32_t dy = y_start - prep->min_y;
    int64_t sw0_base = prep->sw0_row + (int64_t)dy * prep->ds0_y;
    int64_t sw1_base = prep->sw1_row + (int64_t)dy * prep->ds1_y;
    int64_t sw2_base = prep->sw2_row + (int64_t)dy * prep->ds2_y;
    int32_t u_row = (int32_t)((int64_t)prep->u_row + (int64_t)dy * prep->du_dy);
    int32_t v_row = (int32_t)((int64_t)prep->v_row + (int64_t)dy * prep->dv_dy);

    const int64_t ds0 = prep->ds0_x;
    const int64_t ds1 = prep->ds1_x;
    const int64_t ds2 = prep->ds2_x;
    const int32_t du_dx = prep->du_dx;
    const int32_t dv_dx = prep->dv_dx;
    const int64_t req0 = (prep->req_mask & 1U) ? 1 : 0;
    const int64_t req1 = (prep->req_mask & 2U) ? 1 : 0;
    const int64_t req2 = (prep->req_mask & 4U) ? 1 : 0;
    const bool same_mask_stride = (mask != NULL && mask_stride == src_stride);
    const bool need_outer_aa = (prep->shared_edges != 0x07U);
    const int32_t row_x_off = prep->min_x - buf_area->x1;
    em_color_t *row_origin = dest_buf + (size_t)(y_start - buf_area->y1) * dest_stride;

    for (int32_t y = y_start; y <= y_end; y++, row_origin += dest_stride) {
        int32_t in_lo = base_lo;
        int32_t in_hi = base_hi;
        const bool has_in = em_sw_blend_clip_span(sw0_base, ds0, req0, &in_lo, &in_hi) &&
                            em_sw_blend_clip_span(sw1_base, ds1, req1, &in_lo, &in_hi) &&
                            em_sw_blend_clip_span(sw2_base, ds2, req2, &in_lo, &in_hi);

        if (has_in) {
            int32_t u_cur = (int32_t)((int64_t)u_row + (int64_t)in_lo * du_dx);
            int32_t v_cur = (int32_t)((int64_t)v_row + (int64_t)in_lo * dv_dx);
            em_color_t *dst = row_origin + (row_x_off + in_lo);
            int32_t span = in_hi - in_lo;

            int32_t sx0 = (u_cur + FRAC_HALF) >> FRAC_BITS;
            int32_t sy0 = (v_cur + FRAC_HALF) >> FRAC_BITS;
            int32_t u_end = (int32_t)((int64_t)u_cur + (int64_t)span * du_dx);
            int32_t v_end = (int32_t)((int64_t)v_cur + (int64_t)span * dv_dx);
            int32_t sx1 = (u_end + FRAC_HALF) >> FRAC_BITS;
            int32_t sy1 = (v_end + FRAC_HALF) >> FRAC_BITS;
            bool uv_in_bounds = ((unsigned)sx0 < (unsigned)src_stride) &&
                                ((unsigned)sx1 < (unsigned)src_stride) &&
                                ((unsigned)sy0 < (unsigned)src_height) &&
                                ((unsigned)sy1 < (unsigned)src_height);

            if (prep->bilinear) {
                bool bi_in_bounds = (u_cur >= 0) && (u_end >= 0) &&
                                    ((u_cur >> FRAC_BITS) < src_stride - 1) &&
                                    ((u_end >> FRAC_BITS) < src_stride - 1) &&
                                    (v_cur >= 0) && (v_end >= 0) &&
                                    ((v_cur >> FRAC_BITS) < src_height - 1) &&
                                    ((v_end >> FRAC_BITS) < src_height - 1);
                if (bi_in_bounds && same_mask_stride && opa == OPA_COVER && !swap) {
                    em_blend_bilinear_masked_span(dst, src_buf, mask, src_stride, span,
                                                  u_cur, v_cur, du_dx, dv_dx);
                } else {
                    em_sw_blend_img_tri_slow_span(dst, span, u_cur, v_cur, du_dx, dv_dx,
                                                  false, true, src_buf, src_stride, src_height,
                                                  mask, mask_stride, opa, swap);
                }
            } else if (uv_in_bounds && same_mask_stride && opa == OPA_COVER && !swap) {
                em_blend_masked_span(dst, src_buf, mask, src_stride, 0, span, sx0, sx1, sy0, sy1,
                                     u_cur, v_cur, du_dx, dv_dx);
            } else if (uv_in_bounds && mask == NULL && opa >= MIX_COVER_MIN) {
                int32_t u_b = u_cur + FRAC_HALF;
                int32_t v_b = v_cur + FRAC_HALF;
                for (int32_t dx = 0; dx <= span; dx++, dst++, u_b += du_dx, v_b += dv_dx) {
                    int32_t sx = u_b >> FRAC_BITS;
                    int32_t sy = v_b >> FRAC_BITS;
                    *dst = src_buf[(size_t)sy * (size_t)src_stride + (size_t)sx];
                }
            } else {
                em_sw_blend_img_tri_slow_span(dst, span, u_cur, v_cur, du_dx, dv_dx,
                                              uv_in_bounds, false, src_buf, src_stride, src_height,
                                              mask, mask_stride, opa, swap);
            }
        }

        if (need_outer_aa) {
            em_sw_blend_img_tri_outer_aa(row_origin, row_x_off, base_lo, base_hi,
                                         has_in, in_lo, in_hi,
                                         sw0_base, sw1_base, sw2_base,
                                         u_row, v_row,
                                         src_buf, src_stride, src_height,
                                         mask, mask_stride, opa, prep, swap);
        }

        sw0_base += prep->ds0_y;
        sw1_base += prep->ds1_y;
        sw2_base += prep->ds2_y;
        u_row += prep->du_dy;
        v_row += prep->dv_dy;
    }
}

static inline uint32_t em_tiled4_fetch(const uint32_t *src_tiled4, uint32_t src_dim, uint32_t sx, uint32_t sy)
{
    uint32_t tidx = ((sy & ~3U) * src_dim) | ((sx & ~3U) << 2) | ((sy & 3U) << 2) | (sx & 3U);
    return src_tiled4[tidx];
}

static void EM_NOINLINE EM_IRAM em_sw_blend_img_tri_slow_span_tiled4(
    em_color_t *dst, int32_t span,
    int32_t u_cur, int32_t v_cur, int32_t du_dx, int32_t dv_dx,
    bool uv_in_bounds,
    const uint32_t *src_tiled4, em_coord_t src_dim,
    em_opa_t opa, bool swap)
{
    for (int32_t dx = 0; dx <= span; dx++, dst++, u_cur += du_dx, v_cur += dv_dx) {
        int32_t src_x = (u_cur + FRAC_HALF) >> FRAC_BITS;
        int32_t src_y = (v_cur + FRAC_HALF) >> FRAC_BITS;
        if (!uv_in_bounds) {
            src_x = em_sw_blend_clamp_coord(src_x, 0, src_dim - 1);
            src_y = em_sw_blend_clamp_coord(src_y, 0, src_dim - 1);
        }
        uint32_t texel = em_tiled4_fetch(src_tiled4, (uint32_t)src_dim, (uint32_t)src_x, (uint32_t)src_y);
        uint8_t src_opa = (uint8_t)(texel >> 16);
        em_opa_t final_opa = (em_opa_t)(((uint32_t)opa * src_opa + 128U) >> 8);
        if (final_opa <= MIX_CLEAR_MAX) {
            continue;
        }
        em_color_t src_color = {.full = (uint16_t)texel};
        if (final_opa >= MIX_COVER_MIN) {
            *dst = src_color;
        } else {
            *dst = em_blend_color_mix(src_color, *dst, final_opa, swap);
        }
    }
}

static void EM_NOINLINE EM_IRAM em_sw_blend_img_tri_outer_aa_tiled4(
    em_color_t *row_origin, int32_t row_x_off,
    int32_t out_lo, int32_t out_hi,
    bool has_in, int32_t in_lo, int32_t in_hi,
    int64_t sw0_base, int64_t sw1_base, int64_t sw2_base,
    int32_t u_row, int32_t v_row,
    const uint32_t *src_tiled4, em_coord_t src_dim, em_opa_t opa,
    const em_sw_blend_img_tri_prep_t *prep, bool swap)
{
    const uint8_t shared_edges = prep->shared_edges;
    const uint64_t aa_lim0 = (uint64_t)prep->e0_len * EM_BLEND_TRI_EDGE_AA_RANGE;
    const uint64_t aa_lim1 = (uint64_t)prep->e1_len * EM_BLEND_TRI_EDGE_AA_RANGE;
    const uint64_t aa_lim2 = (uint64_t)prep->e2_len * EM_BLEND_TRI_EDGE_AA_RANGE;
    bool has_out = true;
    if (!(shared_edges & 0x01U)) {
        has_out = has_out && em_sw_blend_clip_span(sw0_base, prep->ds0_x, -(int64_t)(aa_lim0 - 1U), &out_lo, &out_hi);
    }
    if (!(shared_edges & 0x02U)) {
        has_out = has_out && em_sw_blend_clip_span(sw1_base, prep->ds1_x, -(int64_t)(aa_lim1 - 1U), &out_lo, &out_hi);
    }
    if (!(shared_edges & 0x04U)) {
        has_out = has_out && em_sw_blend_clip_span(sw2_base, prep->ds2_x, -(int64_t)(aa_lim2 - 1U), &out_lo, &out_hi);
    }
    if (!has_out) {
        return;
    }

    int32_t segs[2][2];
    int seg_count = 0;
    if (!has_in) {
        segs[0][0] = out_lo;
        segs[0][1] = out_hi;
        seg_count = 1;
    } else {
        if (out_lo < in_lo) {
            segs[seg_count][0] = out_lo;
            segs[seg_count][1] = (out_hi < in_lo - 1) ? out_hi : (in_lo - 1);
            if (segs[seg_count][0] <= segs[seg_count][1]) {
                seg_count++;
            }
        }
        if (out_hi > in_hi) {
            segs[seg_count][0] = (out_lo > in_hi + 1) ? out_lo : (in_hi + 1);
            segs[seg_count][1] = out_hi;
            if (segs[seg_count][0] <= segs[seg_count][1]) {
                seg_count++;
            }
        }
    }

    const int64_t ds0 = prep->ds0_x;
    const int64_t ds1 = prep->ds1_x;
    const int64_t ds2 = prep->ds2_x;
    const int32_t du_dx = prep->du_dx;
    const int32_t dv_dx = prep->dv_dx;

    for (int si = 0; si < seg_count; si++) {
        int32_t s_lo = segs[si][0];
        int32_t s_hi = segs[si][1];
        int64_t sw0 = sw0_base + (int64_t)s_lo * ds0;
        int64_t sw1 = sw1_base + (int64_t)s_lo * ds1;
        int64_t sw2 = sw2_base + (int64_t)s_lo * ds2;
        int32_t u_cur = (int32_t)((int64_t)u_row + (int64_t)s_lo * du_dx);
        int32_t v_cur = (int32_t)((int64_t)v_row + (int64_t)s_lo * dv_dx);
        em_color_t *dst = row_origin + (row_x_off + s_lo);
        for (int32_t dx = s_lo; dx <= s_hi; dx++, sw0 += ds0, sw1 += ds1, sw2 += ds2, u_cur += du_dx, v_cur += dv_dx, dst++) {
            int32_t max_od = 0;
            if (sw0 < 0 && !(shared_edges & 0x01U)) {
                int32_t d = em_sw_blend_outer_distance((uint64_t)(-sw0), (uint32_t)prep->e0_len, aa_lim0);
                if (d >= EM_BLEND_TRI_EDGE_AA_RANGE) {
                    continue;
                }
                if (d > max_od) {
                    max_od = d;
                }
            }
            if (sw1 < 0 && !(shared_edges & 0x02U)) {
                int32_t d = em_sw_blend_outer_distance((uint64_t)(-sw1), (uint32_t)prep->e1_len, aa_lim1);
                if (d >= EM_BLEND_TRI_EDGE_AA_RANGE) {
                    continue;
                }
                if (d > max_od) {
                    max_od = d;
                }
            }
            if (sw2 < 0 && !(shared_edges & 0x04U)) {
                int32_t d = em_sw_blend_outer_distance((uint64_t)(-sw2), (uint32_t)prep->e2_len, aa_lim2);
                if (d >= EM_BLEND_TRI_EDGE_AA_RANGE) {
                    continue;
                }
                if (d > max_od) {
                    max_od = d;
                }
            }
            if (max_od > 0 && max_od < EM_BLEND_TRI_EDGE_AA_RANGE) {
                em_opa_t aa_opa = (em_opa_t)((EM_BLEND_TRI_EDGE_AA_RANGE - max_od) * 255 / EM_BLEND_TRI_EDGE_AA_RANGE);
                int32_t src_x = (u_cur + FRAC_HALF) >> FRAC_BITS;
                int32_t src_y = (v_cur + FRAC_HALF) >> FRAC_BITS;
                src_x = em_sw_blend_clamp_coord(src_x, 0, src_dim - 1);
                src_y = em_sw_blend_clamp_coord(src_y, 0, src_dim - 1);
                uint32_t texel = em_tiled4_fetch(src_tiled4, (uint32_t)src_dim, (uint32_t)src_x, (uint32_t)src_y);
                uint8_t src_opa = (uint8_t)(texel >> 16);
                if (opa < OPA_COVER) {
                    aa_opa = (em_opa_t)(((uint32_t)aa_opa * opa + 128U) >> 8);
                }
                aa_opa = (em_opa_t)(((uint32_t)aa_opa * src_opa + 128U) >> 8);
                if (aa_opa > MIX_CLEAR_MAX) {
                    em_color_t src_color = {.full = (uint16_t)texel};
                    if (aa_opa >= MIX_COVER_MIN) {
                        *dst = src_color;
                    } else if (!swap) {
                        *dst = em_blend_color_mix_noswap(src_color, *dst, aa_opa);
                    } else {
                        *dst = em_blend_color_mix(src_color, *dst, aa_opa, true);
                    }
                }
            }
        }
    }
}

static void EM_NOINLINE EM_IRAM em_sw_blend_img_tri_outer_aa_tiled4_32(
    em_color_t *row_origin, int32_t row_x_off,
    int32_t out_lo, int32_t out_hi,
    bool has_in, int32_t in_lo, int32_t in_hi,
    int32_t sw0_base, int32_t sw1_base, int32_t sw2_base,
    int32_t u_row, int32_t v_row,
    const uint32_t *src_tiled4, em_coord_t src_dim, em_opa_t opa,
    const em_sw_blend_img_tri_prep_t *prep, bool swap)
{
    const uint8_t shared_edges = prep->shared_edges;
    const uint32_t aa_lim0 = (uint32_t)prep->e0_len * EM_BLEND_TRI_EDGE_AA_RANGE;
    const uint32_t aa_lim1 = (uint32_t)prep->e1_len * EM_BLEND_TRI_EDGE_AA_RANGE;
    const uint32_t aa_lim2 = (uint32_t)prep->e2_len * EM_BLEND_TRI_EDGE_AA_RANGE;
    const int32_t ds0 = (int32_t)prep->ds0_x;
    const int32_t ds1 = (int32_t)prep->ds1_x;
    const int32_t ds2 = (int32_t)prep->ds2_x;
    bool has_out = true;
    if (!(shared_edges & 0x01U)) {
        has_out = has_out && em_sw_blend_clip_span_32(sw0_base, ds0, -(int32_t)(aa_lim0 - 1U), &out_lo, &out_hi);
    }
    if (!(shared_edges & 0x02U)) {
        has_out = has_out && em_sw_blend_clip_span_32(sw1_base, ds1, -(int32_t)(aa_lim1 - 1U), &out_lo, &out_hi);
    }
    if (!(shared_edges & 0x04U)) {
        has_out = has_out && em_sw_blend_clip_span_32(sw2_base, ds2, -(int32_t)(aa_lim2 - 1U), &out_lo, &out_hi);
    }
    if (!has_out) {
        return;
    }

    int32_t segs[2][2];
    int seg_count = 0;
    if (!has_in) {
        segs[0][0] = out_lo;
        segs[0][1] = out_hi;
        seg_count = 1;
    } else {
        if (out_lo < in_lo) {
            segs[seg_count][0] = out_lo;
            segs[seg_count][1] = (out_hi < in_lo - 1) ? out_hi : (in_lo - 1);
            if (segs[seg_count][0] <= segs[seg_count][1]) {
                seg_count++;
            }
        }
        if (out_hi > in_hi) {
            segs[seg_count][0] = (out_lo > in_hi + 1) ? out_lo : (in_hi + 1);
            segs[seg_count][1] = out_hi;
            if (segs[seg_count][0] <= segs[seg_count][1]) {
                seg_count++;
            }
        }
    }

    const int32_t du_dx = prep->du_dx;
    const int32_t dv_dx = prep->dv_dx;
    const bool fast_cover = (opa == OPA_COVER && !swap);

    for (int si = 0; si < seg_count; si++) {
        int32_t s_lo = segs[si][0];
        int32_t s_hi = segs[si][1];
        int32_t sw0 = sw0_base + s_lo * ds0;
        int32_t sw1 = sw1_base + s_lo * ds1;
        int32_t sw2 = sw2_base + s_lo * ds2;
        int32_t u_cur = u_row + s_lo * du_dx;
        int32_t v_cur = v_row + s_lo * dv_dx;
        em_color_t *dst = row_origin + (row_x_off + s_lo);
        for (int32_t dx = s_lo; dx <= s_hi; dx++, sw0 += ds0, sw1 += ds1, sw2 += ds2, u_cur += du_dx, v_cur += dv_dx, dst++) {
            int32_t max_od = 0;
            if (sw0 < 0 && !(shared_edges & 0x01U)) {
                int32_t d = em_sw_blend_outer_distance_32((uint32_t)(-sw0), (uint32_t)prep->e0_len, aa_lim0);
                if (d >= EM_BLEND_TRI_EDGE_AA_RANGE) {
                    continue;
                }
                if (d > max_od) {
                    max_od = d;
                }
            }
            if (sw1 < 0 && !(shared_edges & 0x02U)) {
                int32_t d = em_sw_blend_outer_distance_32((uint32_t)(-sw1), (uint32_t)prep->e1_len, aa_lim1);
                if (d >= EM_BLEND_TRI_EDGE_AA_RANGE) {
                    continue;
                }
                if (d > max_od) {
                    max_od = d;
                }
            }
            if (sw2 < 0 && !(shared_edges & 0x04U)) {
                int32_t d = em_sw_blend_outer_distance_32((uint32_t)(-sw2), (uint32_t)prep->e2_len, aa_lim2);
                if (d >= EM_BLEND_TRI_EDGE_AA_RANGE) {
                    continue;
                }
                if (d > max_od) {
                    max_od = d;
                }
            }
            if (max_od > 0 && max_od < EM_BLEND_TRI_EDGE_AA_RANGE) {
                em_opa_t aa_opa = (em_opa_t)((EM_BLEND_TRI_EDGE_AA_RANGE - max_od) * 255 / EM_BLEND_TRI_EDGE_AA_RANGE);
                int32_t src_x = (u_cur + FRAC_HALF) >> FRAC_BITS;
                int32_t src_y = (v_cur + FRAC_HALF) >> FRAC_BITS;
                src_x = em_sw_blend_clamp_coord(src_x, 0, src_dim - 1);
                src_y = em_sw_blend_clamp_coord(src_y, 0, src_dim - 1);
                uint32_t texel = em_tiled4_fetch(src_tiled4, (uint32_t)src_dim, (uint32_t)src_x, (uint32_t)src_y);
                uint8_t src_opa = (uint8_t)(texel >> 16);
                if (fast_cover) {
                    aa_opa = (em_opa_t)(((uint32_t)aa_opa * src_opa + 128U) >> 8);
                    if (aa_opa > MIX_CLEAR_MAX) {
                        em_color_t src_color = {.full = (uint16_t)texel};
                        if (aa_opa >= MIX_COVER_MIN) {
                            *dst = src_color;
                        } else {
                            *dst = em_blend_color_mix_noswap(src_color, *dst, aa_opa);
                        }
                    }
                } else {
                    if (opa < OPA_COVER) {
                        aa_opa = (em_opa_t)(((uint32_t)aa_opa * opa + 128U) >> 8);
                    }
                    aa_opa = (em_opa_t)(((uint32_t)aa_opa * src_opa + 128U) >> 8);
                    if (aa_opa > MIX_CLEAR_MAX) {
                        em_color_t src_color = {.full = (uint16_t)texel};
                        if (aa_opa >= MIX_COVER_MIN) {
                            *dst = src_color;
                        } else if (!swap) {
                            *dst = em_blend_color_mix_noswap(src_color, *dst, aa_opa);
                        } else {
                            *dst = em_blend_color_mix(src_color, *dst, aa_opa, true);
                        }
                    }
                }
            }
        }
    }
}

static void EM_NOINLINE EM_IRAM em_sw_blend_img_triangle_draw_prepared_tiled4_32(
    em_color_t *dest_buf, em_coord_t dest_stride,
    const em_area_t *buf_area,
    int32_t y_start, int32_t y_end, int32_t base_hi,
    const uint32_t *src_tiled4, em_coord_t src_dim, em_opa_t opa,
    const em_sw_blend_img_tri_prep_t *prep, bool swap)
{
    int32_t sw0_base = (int32_t)prep->sw0_row;
    int32_t sw1_base = (int32_t)prep->sw1_row;
    int32_t sw2_base = (int32_t)prep->sw2_row;
    int32_t u_row = prep->u_row;
    int32_t v_row = prep->v_row;

    const int32_t ds0 = (int32_t)prep->ds0_x;
    const int32_t ds1 = (int32_t)prep->ds1_x;
    const int32_t ds2 = (int32_t)prep->ds2_x;
    const int32_t dy0 = (int32_t)prep->ds0_y;
    const int32_t dy1 = (int32_t)prep->ds1_y;
    const int32_t dy2 = (int32_t)prep->ds2_y;
    const int32_t du_dx = prep->du_dx;
    const int32_t dv_dx = prep->dv_dx;
    const int32_t req0 = (prep->req_mask & 1U) ? 1 : 0;
    const int32_t req1 = (prep->req_mask & 2U) ? 1 : 0;
    const int32_t req2 = (prep->req_mask & 4U) ? 1 : 0;
    const bool need_outer_aa = (prep->shared_edges != 0x07U);
    const int32_t row_x_off = prep->min_x - buf_area->x1;
    em_color_t *row_origin = dest_buf + (size_t)(y_start - buf_area->y1) * dest_stride;

    for (int32_t y = y_start; y <= y_end; y++, row_origin += dest_stride) {
        int32_t in_lo = 0;
        int32_t in_hi = base_hi;
        const bool has_in = em_sw_blend_clip_span_32(sw0_base, ds0, req0, &in_lo, &in_hi) &&
                            em_sw_blend_clip_span_32(sw1_base, ds1, req1, &in_lo, &in_hi) &&
                            em_sw_blend_clip_span_32(sw2_base, ds2, req2, &in_lo, &in_hi);

        if (has_in) {
            int32_t u_cur = u_row + in_lo * du_dx;
            int32_t v_cur = v_row + in_lo * dv_dx;
            em_color_t *dst = row_origin + (row_x_off + in_lo);
            int32_t span = in_hi - in_lo;

            int32_t sx0 = (u_cur + FRAC_HALF) >> FRAC_BITS;
            int32_t sy0 = (v_cur + FRAC_HALF) >> FRAC_BITS;
            int32_t u_end = u_cur + span * du_dx;
            int32_t v_end = v_cur + span * dv_dx;
            int32_t sx1 = (u_end + FRAC_HALF) >> FRAC_BITS;
            int32_t sy1 = (v_end + FRAC_HALF) >> FRAC_BITS;
            bool uv_in_bounds = ((unsigned)sx0 < (unsigned)src_dim) &&
                                ((unsigned)sx1 < (unsigned)src_dim) &&
                                ((unsigned)sy0 < (unsigned)src_dim) &&
                                ((unsigned)sy1 < (unsigned)src_dim);

            if (uv_in_bounds && opa == OPA_COVER && !swap) {
                int32_t u_b = u_cur + FRAC_HALF;
                int32_t v_b = v_cur + FRAC_HALF;
                for (int32_t dx = 0; dx <= span; dx++, dst++, u_b += du_dx, v_b += dv_dx) {
                    uint32_t sx = (uint32_t)(u_b >> FRAC_BITS);
                    uint32_t sy = (uint32_t)(v_b >> FRAC_BITS);
                    uint32_t texel = em_tiled4_fetch(src_tiled4, (uint32_t)src_dim, sx, sy);
                    uint8_t src_opa = (uint8_t)(texel >> 16);
                    if (src_opa <= MIX_CLEAR_MAX) {
                        continue;
                    }
                    em_color_t src_color = {.full = (uint16_t)texel};
                    if (src_opa >= 253U) {
                        *dst = src_color;
                    } else {
                        uint8_t final_opa = (src_opa > 128U) ? (uint8_t)(src_opa - 1U) : src_opa;
                        *dst = em_blend_color_mix_noswap(src_color, *dst, final_opa);
                    }
                }
            } else {
                em_sw_blend_img_tri_slow_span_tiled4(dst, span, u_cur, v_cur, du_dx, dv_dx,
                                                     uv_in_bounds, src_tiled4, src_dim, opa, swap);
            }
        }

        if (need_outer_aa && !(has_in && in_lo == 0 && in_hi == base_hi)) {
            em_sw_blend_img_tri_outer_aa_tiled4_32(row_origin, row_x_off, 0, base_hi,
                                                   has_in, in_lo, in_hi,
                                                   sw0_base, sw1_base, sw2_base,
                                                   u_row, v_row,
                                                   src_tiled4, src_dim, opa, prep, swap);
        }

        sw0_base += dy0;
        sw1_base += dy1;
        sw2_base += dy2;
        u_row += prep->du_dy;
        v_row += prep->dv_dy;
    }
}

void EM_IRAM em_sw_blend_img_triangle_draw_tiled4(em_color_t *dest_buf, em_coord_t dest_stride,
                                          const em_area_t *buf_area, const em_area_t *clip_area,
                                          const uint32_t *src_tiled4, em_coord_t src_dim,
                                          em_opa_t opa,
                                          const em_sw_blend_img_vertex_t *v0,
                                          const em_sw_blend_img_vertex_t *v1,
                                          const em_sw_blend_img_vertex_t *v2,
                                          uint8_t internal_edges,
                                          bool swap)
{
    if (dest_buf == NULL || buf_area == NULL || clip_area == NULL ||
            src_tiled4 == NULL || v0 == NULL || v1 == NULL || v2 == NULL ||
            src_dim <= 0 || opa == 0U) {
        return;
    }

    const em_area_t comb = {
        MAX(buf_area->x1, clip_area->x1),
        MAX(buf_area->y1, clip_area->y1),
        MIN(buf_area->x2, clip_area->x2),
        MIN(buf_area->y2, clip_area->y2),
    };
    if (comb.x1 >= comb.x2 || comb.y1 >= comb.y2) {
        return;
    }

    em_sw_blend_img_tri_prep_t prep;
    if (!em_sw_blend_img_triangle_prepare(&prep, &comb, v0, v1, v2, internal_edges)) {
        return;
    }

    const int32_t y_start = prep.min_y;
    const int32_t y_end = prep.max_y;
    const int32_t base_hi = prep.max_x - prep.min_x;
    if (prep.is_32) {
        em_sw_blend_img_triangle_draw_prepared_tiled4_32(dest_buf, dest_stride, buf_area,
                                                         y_start, y_end, base_hi,
                                                         src_tiled4, src_dim, opa, &prep, swap);
        return;
    }
    int64_t sw0_base = prep.sw0_row;
    int64_t sw1_base = prep.sw1_row;
    int64_t sw2_base = prep.sw2_row;
    int32_t u_row = prep.u_row;
    int32_t v_row = prep.v_row;

    const int64_t ds0 = prep.ds0_x;
    const int64_t ds1 = prep.ds1_x;
    const int64_t ds2 = prep.ds2_x;
    const int32_t du_dx = prep.du_dx;
    const int32_t dv_dx = prep.dv_dx;
    const int64_t req0 = (prep.req_mask & 1U) ? 1 : 0;
    const int64_t req1 = (prep.req_mask & 2U) ? 1 : 0;
    const int64_t req2 = (prep.req_mask & 4U) ? 1 : 0;
    const bool need_outer_aa = (prep.shared_edges != 0x07U);
    const int32_t row_x_off = prep.min_x - buf_area->x1;
    em_color_t *row_origin = dest_buf + (size_t)(y_start - buf_area->y1) * dest_stride;

    for (int32_t y = y_start; y <= y_end; y++, row_origin += dest_stride) {
        int32_t in_lo = 0;
        int32_t in_hi = base_hi;
        const bool has_in = em_sw_blend_clip_span(sw0_base, ds0, req0, &in_lo, &in_hi) &&
                            em_sw_blend_clip_span(sw1_base, ds1, req1, &in_lo, &in_hi) &&
                            em_sw_blend_clip_span(sw2_base, ds2, req2, &in_lo, &in_hi);

        if (has_in) {
            int32_t u_cur = (int32_t)((int64_t)u_row + (int64_t)in_lo * du_dx);
            int32_t v_cur = (int32_t)((int64_t)v_row + (int64_t)in_lo * dv_dx);
            em_color_t *dst = row_origin + (row_x_off + in_lo);
            int32_t span = in_hi - in_lo;

            int32_t sx0 = (u_cur + FRAC_HALF) >> FRAC_BITS;
            int32_t sy0 = (v_cur + FRAC_HALF) >> FRAC_BITS;
            int32_t u_end = (int32_t)((int64_t)u_cur + (int64_t)span * du_dx);
            int32_t v_end = (int32_t)((int64_t)v_cur + (int64_t)span * dv_dx);
            int32_t sx1 = (u_end + FRAC_HALF) >> FRAC_BITS;
            int32_t sy1 = (v_end + FRAC_HALF) >> FRAC_BITS;
            bool uv_in_bounds = ((unsigned)sx0 < (unsigned)src_dim) &&
                                ((unsigned)sx1 < (unsigned)src_dim) &&
                                ((unsigned)sy0 < (unsigned)src_dim) &&
                                ((unsigned)sy1 < (unsigned)src_dim);

            if (uv_in_bounds && opa == OPA_COVER && !swap) {
                int32_t u_b = u_cur + FRAC_HALF;
                int32_t v_b = v_cur + FRAC_HALF;
                for (int32_t dx = 0; dx <= span; dx++, dst++, u_b += du_dx, v_b += dv_dx) {
                    uint32_t sx = (uint32_t)(u_b >> FRAC_BITS);
                    uint32_t sy = (uint32_t)(v_b >> FRAC_BITS);
                    uint32_t texel = em_tiled4_fetch(src_tiled4, (uint32_t)src_dim, sx, sy);
                    uint8_t src_opa = (uint8_t)(texel >> 16);
                    if (src_opa <= MIX_CLEAR_MAX) {
                        continue;
                    }
                    em_color_t src_color = {.full = (uint16_t)texel};
                    if (src_opa >= 253U) {
                        *dst = src_color;
                    } else {
                        uint8_t final_opa = (src_opa > 128U) ? (uint8_t)(src_opa - 1U) : src_opa;
                        *dst = em_blend_color_mix_noswap(src_color, *dst, final_opa);
                    }
                }
            } else {
                em_sw_blend_img_tri_slow_span_tiled4(dst, span, u_cur, v_cur, du_dx, dv_dx,
                                                     uv_in_bounds, src_tiled4, src_dim, opa, swap);
            }
        }

        if (need_outer_aa) {
            em_sw_blend_img_tri_outer_aa_tiled4(row_origin, row_x_off, 0, base_hi,
                                                has_in, in_lo, in_hi,
                                                sw0_base, sw1_base, sw2_base,
                                                u_row, v_row,
                                                src_tiled4, src_dim, opa, &prep, swap);
        }

        sw0_base += prep.ds0_y;
        sw1_base += prep.ds1_y;
        sw2_base += prep.ds2_y;
        u_row += prep.du_dy;
        v_row += prep.dv_dy;
    }
}

void EM_IRAM em_sw_blend_img_triangle_draw(em_color_t *dest_buf, em_coord_t dest_stride,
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
                                    bool swap)
{
    int64_t perf_start_us = 0;
    uint64_t perf_raster_pixels = 0;

    if (dest_buf == NULL || buf_area == NULL || clip_area == NULL ||
            src_buf == NULL || v0 == NULL || v1 == NULL || v2 == NULL ||
            src_stride <= 0 || src_height <= 0 || opa == 0U) {
        return;
    }

    if (s_active_perf_stats != NULL) {
        perf_start_us = esp_timer_get_time();
    }

    const bool inward = (internal_edges & EM_BLEND_TRI_AA_INWARD) != 0;
    const uint8_t shared_edges = internal_edges & 0x07U;
    const uint8_t xaa_n = (inward && extra_aa_edges != NULL) ? extra_aa_count : 0;

    if (!inward || (shared_edges == 0x07U && xaa_n == 0)) {
        const em_area_t comb = {
            MAX(buf_area->x1, clip_area->x1),
            MAX(buf_area->y1, clip_area->y1),
            MIN(buf_area->x2, clip_area->x2),
            MIN(buf_area->y2, clip_area->y2),
        };
        if (comb.x1 >= comb.x2 || comb.y1 >= comb.y2) {
            return;
        }
        em_sw_blend_img_tri_prep_t prep;
        if (!em_sw_blend_img_triangle_prepare(&prep, &comb, v0, v1, v2, internal_edges)) {
            return;
        }
        perf_raster_pixels = (uint64_t)(prep.max_x - prep.min_x + 1) * (uint64_t)(prep.max_y - prep.min_y + 1);
        em_sw_blend_img_triangle_draw_prepared(dest_buf, dest_stride, buf_area, clip_area,
                                               src_buf, src_stride, src_height,
                                               mask, mask_stride, opa, &prep, swap);
    } else {
        int32_t min_x = MAX(em_sw_blend_floor_q8_to_int(MIN(v0->x, MIN(v1->x, v2->x))) - 1,
                            MAX(buf_area->x1, clip_area->x1));
        int32_t min_y = MAX(em_sw_blend_floor_q8_to_int(MIN(v0->y, MIN(v1->y, v2->y))) - 1,
                            MAX(buf_area->y1, clip_area->y1));
        int32_t max_x = MIN(em_sw_blend_ceil_q8_to_int(MAX(v0->x, MAX(v1->x, v2->x))) + 1,
                            MIN(buf_area->x2 - 1, clip_area->x2 - 1));
        int32_t max_y = MIN(em_sw_blend_ceil_q8_to_int(MAX(v0->y, MAX(v1->y, v2->y))) + 1,
                            MIN(buf_area->y2 - 1, clip_area->y2 - 1));
        if (min_x > max_x || min_y > max_y) {
            return;
        }
        perf_raster_pixels = (uint64_t)(max_x - min_x + 1) * (uint64_t)(max_y - min_y + 1);
        em_sw_blend_img_tri_inward(dest_buf, dest_stride, buf_area, clip_area,
                                   src_buf, src_stride, src_height,
                                   mask, mask_stride, opa,
                                   v0, v1, v2, internal_edges,
                                   extra_aa_edges, extra_aa_count, swap);
    }

    if (s_active_perf_stats != NULL) {
        s_active_perf_stats->triangle_draw.calls++;
        s_active_perf_stats->triangle_draw.pixels += perf_raster_pixels;
        s_active_perf_stats->triangle_draw.time_us += em_blend_perf_elapsed_us(perf_start_us);
    }
}

#undef FRAC_BITS
#undef FRAC_HALF
#undef XY_SUB_ONE
#undef XY_SUB_HALF
#undef MIX_CLEAR_MAX
#undef MIX_COVER_MIN

void em_sw_blend_polygon_fill(em_color_t *dest_buf, em_coord_t dest_stride,
                               const em_area_t *buf_area, const em_area_t *clip_area,
                               em_color_t color,
                               em_opa_t opa,
                               const int32_t *vx, const int32_t *vy,
                               int vertex_count,
                               bool swap)
{
    int64_t perf_start_us = 0;

    if (dest_buf == NULL || buf_area == NULL || clip_area == NULL ||
            opa == 0U ||
            vx == NULL || vy == NULL || vertex_count < 3) {
        return;
    }

    if (s_active_perf_stats != NULL) {
        perf_start_us = esp_timer_get_time();
    }

    em_sw_blend_polygon_fill_scanline_fallback(dest_buf, dest_stride,
            buf_area, clip_area,
            color, opa, vx, vy, vertex_count, swap);

    if (s_active_perf_stats != NULL) {
        s_active_perf_stats->triangle_draw.calls++;
        s_active_perf_stats->triangle_draw.time_us += em_blend_perf_elapsed_us(perf_start_us);
    }
}
