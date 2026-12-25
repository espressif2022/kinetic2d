// SPDX-License-Identifier: Apache-2.0
#include "emote_motion/em_vector.h"

#include <math.h>
#include <string.h>

#include "emote_motion.h"
#include "emote_motion/core/draw/em_blend_priv.h"
#include "emote_motion/core/object/em_obj_priv.h"

static em_draw_ctx_t s_ctx;
static em_vg_mat_t s_matrix = {1, 0, 0, 1, 0, 0};
static em_vg_stats_t s_stats;

static em_coverage_edge_t s_edges[EM_VG_MAX_EDGES];
static uint16_t s_events[EM_VG_MAX_EDGES];
static int s_edge_count;
static float s_cur_x, s_cur_y, s_start_x, s_start_y;
static int s_open;

void em_vg_begin_area(uint16_t *pixels, size_t stride,
                      const em_area_t *buf_area, const em_area_t *clip_area,
                      bool swap)
{
    int buf_w = buf_area ? (int)(buf_area->x2 - buf_area->x1) : 0;
    int buf_h = buf_area ? (int)(buf_area->y2 - buf_area->y1) : 0;
    if (!pixels || !buf_area || buf_w <= 0 || buf_h <= 0 ||
        (int)stride < buf_w) {
        memset(&s_ctx, 0, sizeof(s_ctx));
    } else {
        s_ctx.buf = pixels;
        s_ctx.buf_area = *buf_area;
        s_ctx.clip_area = clip_area ? *clip_area : *buf_area;
        s_ctx.stride = (em_coord_t)stride;
        s_ctx.swap = swap;
    }
    s_matrix = em_vg_identity();
}

void em_vg_begin(uint16_t *pixels, int width, int height, size_t stride)
{
    int clamped_w = width > EM_VG_MAX_WIDTH ? EM_VG_MAX_WIDTH : width;
    if (!pixels || clamped_w <= 0 || height <= 0 || (int)stride < clamped_w) {
        memset(&s_ctx, 0, sizeof(s_ctx));
        s_matrix = em_vg_identity();
        return;
    }
    em_area_t area = {0, 0, (em_coord_t)clamped_w, (em_coord_t)height};
    em_vg_begin_area(pixels, stride, &area, &area, false);
}

void em_vg_reset_stats(void) { memset(&s_stats, 0, sizeof(s_stats)); }
em_vg_stats_t em_vg_get_stats(void) { return s_stats; }

em_vg_mat_t em_vg_identity(void) { return (em_vg_mat_t){1, 0, 0, 1, 0, 0}; }

em_vg_mat_t em_vg_mul(em_vg_mat_t p, em_vg_mat_t c)
{
    return (em_vg_mat_t){
        p.a * c.a + p.c * c.b, p.b * c.a + p.d * c.b,
        p.a * c.c + p.c * c.d, p.b * c.c + p.d * c.d,
        p.a * c.e + p.c * c.f + p.e, p.b * c.e + p.d * c.f + p.f,
    };
}

em_vg_mat_t em_vg_translate(em_vg_mat_t m, float x, float y)
{
    return em_vg_mul(m, (em_vg_mat_t){1, 0, 0, 1, x, y});
}

em_vg_mat_t em_vg_rotate(em_vg_mat_t m, float radians)
{
    float c = cosf(radians), s = sinf(radians);
    return em_vg_mul(m, (em_vg_mat_t){c, s, -s, c, 0, 0});
}

em_vg_mat_t em_vg_scale(em_vg_mat_t m, float sx, float sy)
{
    return em_vg_mul(m, (em_vg_mat_t){sx, 0, 0, sy, 0, 0});
}

void em_vg_set_matrix(em_vg_mat_t m) { s_matrix = m; }
em_vg_mat_t em_vg_get_matrix(void) { return s_matrix; }

void em_vg_apply(em_vg_mat_t m, float x, float y, float *ox, float *oy)
{
    *ox = m.a * x + m.c * y + m.e;
    *oy = m.b * x + m.d * y + m.f;
}

static int32_t float_to_q8(float v)
{
    if (v < -32767.0f) v = -32767.0f;
    if (v > 32767.0f) v = 32767.0f;
    return (int32_t)lroundf(v * 256.0f);
}

static void add_edge(float x0, float y0, float x1, float y1)
{
    if (!isfinite(x0) || !isfinite(y0) || !isfinite(x1) || !isfinite(y1)) {
        ++s_stats.overflows;
        return;
    }
    int32_t x0_q8 = float_to_q8(x0);
    int32_t y0_q8 = float_to_q8(y0);
    int32_t x1_q8 = float_to_q8(x1);
    int32_t y1_q8 = float_to_q8(y1);
    if (y0_q8 == y1_q8) return;
    if (s_edge_count >= EM_VG_MAX_EDGES) {
        ++s_stats.overflows;
        return;
    }
    s_edges[s_edge_count++] = (em_coverage_edge_t){x0_q8, y0_q8, x1_q8, y1_q8};
}

static void screen_line_to(float x, float y)
{
    add_edge(s_cur_x, s_cur_y, x, y);
    s_cur_x = x;
    s_cur_y = y;
}

void em_vg_path_begin(void)
{
    s_edge_count = 0;
    s_open = 0;
}

void em_vg_close(void)
{
    if (!s_open) return;
    screen_line_to(s_start_x, s_start_y);
    s_open = 0;
}

void em_vg_move_to(float x, float y)
{
    em_vg_close();
    em_vg_apply(s_matrix, x, y, &s_cur_x, &s_cur_y);
    s_start_x = s_cur_x;
    s_start_y = s_cur_y;
    s_open = 1;
}

void em_vg_line_to(float x, float y)
{
    float sx, sy;
    em_vg_apply(s_matrix, x, y, &sx, &sy);
    screen_line_to(sx, sy);
}

void em_vg_cubic_to(float c1x, float c1y, float c2x, float c2y, float x, float y)
{
    float x0 = s_cur_x, y0 = s_cur_y, x1, y1, x2, y2, x3, y3;
    em_vg_apply(s_matrix, c1x, c1y, &x1, &y1);
    em_vg_apply(s_matrix, c2x, c2y, &x2, &y2);
    em_vg_apply(s_matrix, x, y, &x3, &y3);
    float ddx = fabsf(x0 - 2 * x1 + x2) + fabsf(x1 - 2 * x2 + x3);
    float ddy = fabsf(y0 - 2 * y1 + y2) + fabsf(y1 - 2 * y2 + y3);
    int n = (int)ceilf(sqrtf((ddx + ddy) * 0.75f));
    if (n < 1) n = 1;
    if (n > 40) n = 40;
    for (int i = 1; i <= n; ++i) {
        float t = (float)i / (float)n, u = 1 - t;
        float a = u * u * u, b = 3 * u * u * t, c = 3 * u * t * t, d = t * t * t;
        screen_line_to(a * x0 + b * x1 + c * x2 + d * x3,
                       a * y0 + b * y1 + c * y2 + d * y3);
    }
}

void em_vg_quad_to(float cx, float cy, float x, float y)
{
    /* The current point is already in screen space, so elevate there. */
    float sx, sy, ex, ey;
    em_vg_apply(s_matrix, cx, cy, &sx, &sy);
    em_vg_apply(s_matrix, x, y, &ex, &ey);
    float x0 = s_cur_x, y0 = s_cur_y;
    float c1x = x0 + (sx - x0) * (2.0f / 3.0f), c1y = y0 + (sy - y0) * (2.0f / 3.0f);
    float c2x = ex + (sx - ex) * (2.0f / 3.0f), c2y = ey + (sy - ey) * (2.0f / 3.0f);
    em_vg_mat_t saved = s_matrix;
    s_matrix = em_vg_identity();
    em_vg_cubic_to(c1x, c1y, c2x, c2y, ex, ey);
    s_matrix = saved;
}

void em_vg_ellipse(float cx, float cy, float rx, float ry)
{
    const float k = 0.5522848f;
    em_vg_move_to(cx + rx, cy);
    em_vg_cubic_to(cx + rx, cy + ry * k, cx + rx * k, cy + ry, cx, cy + ry);
    em_vg_cubic_to(cx - rx * k, cy + ry, cx - rx, cy + ry * k, cx - rx, cy);
    em_vg_cubic_to(cx - rx, cy - ry * k, cx - rx * k, cy - ry, cx, cy - ry);
    em_vg_cubic_to(cx + rx * k, cy - ry, cx + rx, cy - ry * k, cx + rx, cy);
    em_vg_close();
}

void em_vg_round_rect(float x, float y, float w, float h, float r)
{
    const float k = 0.5522848f * r;
    em_vg_move_to(x + r, y);
    em_vg_line_to(x + w - r, y);
    em_vg_cubic_to(x + w - r + k, y, x + w, y + r - k, x + w, y + r);
    em_vg_line_to(x + w, y + h - r);
    em_vg_cubic_to(x + w, y + h - r + k, x + w - r + k, y + h, x + w - r, y + h);
    em_vg_line_to(x + r, y + h);
    em_vg_cubic_to(x + r - k, y + h, x, y + h - r + k, x, y + h - r);
    em_vg_line_to(x, y + r);
    em_vg_cubic_to(x, y + r - k, x + r - k, y, x + r, y);
    em_vg_close();
}

void em_vg_fill(uint16_t color, uint8_t alpha)
{
    em_vg_close();
    if (!s_ctx.buf || s_edge_count == 0 || alpha == 0) {
        s_edge_count = 0;
        return;
    }
    ++s_stats.fills;
    s_stats.edges += (uint32_t)s_edge_count;
    em_coverage_stats_t cov = {0};
    esp_err_t err = em_sw_blend_edges_coverage_fill(
        (em_color_t *)s_ctx.buf, s_ctx.stride,
        &s_ctx.buf_area, &s_ctx.clip_area,
        (em_color_t){.full = color}, alpha,
        s_edges, s_edge_count,
        EM_COVERAGE_RULE_NONZERO, s_ctx.swap,
        s_events, EM_VG_MAX_EDGES, &cov);
    if (err == ESP_ERR_INVALID_SIZE) {
        ++s_stats.overflows;
    } else if (err == ESP_OK) {
        s_stats.solid_pixels += cov.solid_pixels;
        s_stats.edge_pixels += cov.edge_pixels;
    }
    s_edge_count = 0;
}

void em_vg_stroke_cubic(float x0, float y0, float x1, float y1, float x2, float y2,
                        float x3, float y3, float w0, float w1, uint16_t color,
                        uint8_t alpha)
{
    enum { N = 16 };
    float px[N + 1], py[N + 1];
    for (int i = 0; i <= N; ++i) {
        float t = (float)i / N, u = 1 - t;
        float a = u * u * u, b = 3 * u * u * t, c = 3 * u * t * t, d = t * t * t;
        px[i] = a * x0 + b * x1 + c * x2 + d * x3;
        py[i] = a * y0 + b * y1 + c * y2 + d * y3;
    }
    float lx[N + 1], ly[N + 1], rx[N + 1], ry[N + 1];
    for (int i = 0; i <= N; ++i) {
        int i0 = i > 0 ? i - 1 : 0, i1 = i < N ? i + 1 : N;
        float tx = px[i1] - px[i0], ty = py[i1] - py[i0];
        float len = sqrtf(tx * tx + ty * ty);
        if (len < 1e-4f) { tx = 1; ty = 0; len = 1; }
        float t = (float)i / N;
        float hw = 0.5f * (w0 + (w1 - w0) * t);
        float nx = -ty / len * hw, ny = tx / len * hw;
        lx[i] = px[i] + nx; ly[i] = py[i] + ny;
        rx[i] = px[i] - nx; ry[i] = py[i] - ny;
    }
    em_vg_path_begin();
    em_vg_move_to(lx[0], ly[0]);
    for (int i = 1; i <= N; ++i) em_vg_line_to(lx[i], ly[i]);
    for (int i = N; i >= 0; --i) em_vg_line_to(rx[i], ry[i]);
    em_vg_fill(color, alpha);
}

void em_vg_stroke_line(float x0, float y0, float x1, float y1, float w,
                       uint16_t color, uint8_t alpha)
{
    float tx = x1 - x0, ty = y1 - y0, len = sqrtf(tx * tx + ty * ty);
    if (len < 1e-4f) return;
    float nx = -ty / len * w * 0.5f, ny = tx / len * w * 0.5f;
    em_vg_path_begin();
    em_vg_move_to(x0 + nx, y0 + ny);
    em_vg_line_to(x1 + nx, y1 + ny);
    em_vg_line_to(x1 - nx, y1 - ny);
    em_vg_line_to(x0 - nx, y0 - ny);
    em_vg_fill(color, alpha);
}
