/* SPDX-License-Identifier: Apache-2.0 */
/* Unified Q8 path/edge coverage rasterizer (even-odd & non-zero). Eight
 * vertical samples, continuous horizontal coverage. Edges are divided only at
 * activation, then advanced in Q8 with an exact rational remainder, keeping
 * the hot loop entirely 32-bit/64-bit integer. A difference row accumulates
 * spans in O(1), rather than visiting interiors eight times. No globals. */
#include "emote_motion/common/em_config_internal.h"
#include "emote_motion/core/draw/em_blend_priv.h"
#include <stdint.h>
#include <string.h>

#define EDGE_LIMIT EM_MESH_IMG_SCANLINE_MAX_VERTS
#define POLY_ACTIVE_LIMIT EM_BLEND_POLYGON_MAX_INTERSECTIONS
#define EDGES_ACTIVE_LIMIT 256
#define ROW_WIDTH EM_BLEND_POLYGON_COVERAGE_MAX_WIDTH
#define SAMPLES 8
#define SUB_STEP 32
#define SUB_HALF 16

typedef struct {
  int32_t x, step, remainder, step_remainder, denominator;
  int32_t end;
  int8_t dir;
} active_edge_t;

typedef struct {
  const int32_t *vx;
  const int32_t *vy;
  const em_coverage_edge_t *edges;
  int count;
} coverage_source_t;

static inline void source_endpoints(const coverage_source_t *src, int e,
                                    int32_t *x0, int32_t *y0, int32_t *x1,
                                    int32_t *y1) {
  if (src->edges) {
    *x0 = src->edges[e].x0;
    *y0 = src->edges[e].y0;
    *x1 = src->edges[e].x1;
    *y1 = src->edges[e].y1;
  } else {
    int next = e + 1 == src->count ? 0 : e + 1;
    *x0 = src->vx[e];
    *y0 = src->vy[e];
    *x1 = src->vx[next];
    *y1 = src->vy[next];
  }
}

static bool edge_greater(const active_edge_t *a, const active_edge_t *b) {
  if (a->x != b->x)
    return a->x > b->x;
  /* Sorting and span generation must agree when several intersections share
   * one Q8 cell; otherwise thin self-intersections can accumulate overlaps. */
  return (a->remainder * 2 >= a->denominator) >
         (b->remainder * 2 >= b->denominator);
}

static int64_t floor_div(int64_t n, int64_t d) {
  return n >= 0 ? n / d : -((-n + d - 1) / d);
}

#ifdef ESP_PLATFORM
#include "esp_attr.h"
#define EM_PC_IRAM IRAM_ATTR
#else
#define EM_PC_IRAM
#endif

em_color_t EM_PC_IRAM em_blend_color_mix8(em_color_t fg, em_color_t bg, uint8_t alpha,
                               bool swap) {
  if (swap) {
    fg.full = (fg.full >> 8) | (fg.full << 8);
    bg.full = (bg.full >> 8) | (bg.full << 8);
  }
  unsigned a = alpha, b = 255 - a;
  unsigned r = (((fg.full >> 11) * a + (bg.full >> 11) * b + 127) / 255);
  unsigned g =
      ((((fg.full >> 5) & 63) * a + ((bg.full >> 5) & 63) * b + 127) / 255);
  unsigned bl = (((fg.full & 31) * a + (bg.full & 31) * b + 127) / 255);
  em_color_t result = {.full = (uint16_t)((r << 11) | (g << 5) | bl)};
  if (swap)
    result.full = (result.full >> 8) | (result.full << 8);
  return result;
}

static int32_t first_sample(int32_t y) {
  int64_t n = (int64_t)y - SUB_HALF;
  return (int32_t)(n >= 0 ? (n + SUB_STEP - 1) / SUB_STEP : -((-n) / SUB_STEP));
}

static int32_t edge_start_src(const coverage_source_t *src, int e) {
  int32_t x0, y0, x1, y1;
  source_endpoints(src, e, &x0, &y0, &x1, &y1);
  return first_sample(y0 < y1 ? y0 : y1);
}

static int32_t edge_end_src(const coverage_source_t *src, int e) {
  int32_t x0, y0, x1, y1;
  source_endpoints(src, e, &x0, &y0, &x1, &y1);
  return first_sample(y0 > y1 ? y0 : y1);
}

static void sort_events(const coverage_source_t *src, uint16_t *events,
                        int event_count) {
  static const int gaps[] = {701, 301, 132, 57, 23, 10, 4, 1};
  for (size_t g = 0; g < sizeof(gaps) / sizeof(gaps[0]); g++) {
    int gap = gaps[g];
    if (gap >= event_count)
      continue;
    for (int i = gap; i < event_count; i++) {
      uint16_t ev = events[i];
      int32_t key = edge_start_src(src, ev);
      int j = i;
      while (j >= gap && edge_start_src(src, events[j - gap]) > key) {
        events[j] = events[j - gap];
        j -= gap;
      }
      events[j] = ev;
    }
  }
}

static void add_pixel(int32_t *delta, int x, int value) {
  delta[x] += value;
  delta[x + 1] -= value;
}

static void add_span(int32_t *delta, int32_t left, int32_t right, int lo,
                     int hi) {
  if (left < lo * 256)
    left = lo * 256;
  if (right > hi * 256)
    right = hi * 256;
  if (right <= left)
    return;
  int l = left >= 0 ? left / 256 : -((-(int64_t)left + 255) / 256);
  int r = right >= 0 ? right / 256 : -((-(int64_t)right + 255) / 256);
  if (l == r) {
    add_pixel(delta, l - lo, right - left);
    return;
  }
  add_pixel(delta, l - lo, (l + 1) * 256 - left);
  int a = l + 1 - lo, b = r - lo;
  if (a < b) {
    delta[a] += 256;
    delta[b] -= 256;
  }
  if (r < hi)
    add_pixel(delta, r - lo, right - r * 256);
}

static esp_err_t coverage_rasterize(
    em_color_t *dest, em_coord_t stride, const em_area_t *buf,
    const em_area_t *clip, em_color_t color, em_opa_t opa,
    const coverage_source_t *src, em_coverage_rule_t rule, bool swap,
    uint16_t *events, active_edge_t *active, int active_cap,
    em_coverage_stats_t *stats) {
  if (!dest || !buf || !clip || stride < buf->x2 - buf->x1)
    return ESP_ERR_INVALID_ARG;
  if (!opa)
    return ESP_OK;

  int x0 = buf->x1 > clip->x1 ? buf->x1 : clip->x1,
      x1 = buf->x2 < clip->x2 ? buf->x2 : clip->x2;
  int y0 = buf->y1 > clip->y1 ? buf->y1 : clip->y1,
      y1 = buf->y2 < clip->y2 ? buf->y2 : clip->y2;
  if (x0 >= x1 || y0 >= y1)
    return ESP_OK;

  int32_t minx = INT32_MAX, maxx = INT32_MIN, miny = INT32_MAX, maxy = INT32_MIN;
  if (src->edges) {
    for (int i = 0; i < src->count; i++) {
      const em_coverage_edge_t *e = &src->edges[i];
      if (e->x0 < -8388608 || e->x0 > 8388607 || e->y0 < -8388608 ||
          e->y0 > 8388607 || e->x1 < -8388608 || e->x1 > 8388607 ||
          e->y1 < -8388608 || e->y1 > 8388607)
        return ESP_ERR_INVALID_ARG;
      if (e->x0 < minx) minx = e->x0;
      if (e->x1 < minx) minx = e->x1;
      if (e->x0 > maxx) maxx = e->x0;
      if (e->x1 > maxx) maxx = e->x1;
      if (e->y0 < miny) miny = e->y0;
      if (e->y1 < miny) miny = e->y1;
      if (e->y0 > maxy) maxy = e->y0;
      if (e->y1 > maxy) maxy = e->y1;
    }
  } else {
    for (int i = 0; i < src->count; i++) {
      int32_t vx = src->vx[i], vy = src->vy[i];
      if (vx < -8388608 || vx > 8388607 || vy < -8388608 || vy > 8388607)
        return ESP_ERR_INVALID_ARG;
      if (vx < minx) minx = vx;
      if (vx > maxx) maxx = vx;
      if (vy < miny) miny = vy;
      if (vy > maxy) maxy = vy;
    }
  }

  /* Screen coordinates fit em_coord_t; widen all signed arithmetic. */
  int bx0 = (int)(minx >= 0 ? minx / 256 : -((-(int64_t)minx + 255) / 256));
  int bx1 = (int)(maxx >= 0 ? ((int64_t)maxx + 255) / 256
                            : -((-(int64_t)maxx) / 256));
  int by0 = (int)(miny >= 0 ? miny / 256 : -((-(int64_t)miny + 255) / 256));
  int by1 = (int)(maxy >= 0 ? ((int64_t)maxy + 255) / 256
                            : -((-(int64_t)maxy) / 256));
  if (x0 < bx0) x0 = bx0;
  if (x1 > bx1) x1 = bx1;
  if (y0 < by0) y0 = by0;
  if (y1 > by1) y1 = by1;
  if (x0 >= x1 || y0 >= y1)
    return ESP_OK;

  int event_count = 0;
  for (int e = 0; e < src->count; e++) {
    int32_t ex0, ey0, ex1, ey1;
    source_endpoints(src, e, &ex0, &ey0, &ex1, &ey1);
    int32_t start = first_sample(ey0 < ey1 ? ey0 : ey1);
    int32_t end = first_sample(ey0 > ey1 ? ey0 : ey1);
    if (ey0 == ey1 || end <= y0 * SAMPLES || start >= y1 * SAMPLES)
      continue;
    events[event_count++] = (uint16_t)e;
  }
  if (event_count == 0)
    return ESP_OK;

  sort_events(src, events, event_count);

  int count = 0;
  /* Validate active-edge capacity before writing a pixel. */
  for (int i = 0; i < event_count; i++) {
    int32_t start = edge_start_src(src, events[i]);
    if (start < y0 * SAMPLES)
      start = y0 * SAMPLES;
    for (int j = 0; j < count;)
      if (active[j].end <= start)
        active[j] = active[--count];
      else
        j++;
    if (count == active_cap)
      return ESP_ERR_INVALID_SIZE;
    active[count++].end = edge_end_src(src, events[i]);
  }

  em_color_t fill = color;
  if (swap)
    fill.full = (uint16_t)((fill.full << 8) | (fill.full >> 8));
  int32_t delta[ROW_WIDTH + 1];

  for (int tile = x0; tile < x1; tile += ROW_WIDTH) {
    int right = tile + ROW_WIDTH < x1 ? tile + ROW_WIDTH : x1,
        width = right - tile;
    int cursor = 0;
    count = 0;
    for (int y = y0; y < y1; y++) {
      memset(delta, 0, (size_t)(width + 1) * sizeof(*delta));
      for (int sample = 0; sample < SAMPLES; sample++) {
        int sub = y * SAMPLES + sample;
        for (int j = 0; j < count;)
          if (active[j].end <= sub)
            active[j] = active[--count];
          else
            j++;
        while (cursor < event_count &&
               edge_start_src(src, events[cursor]) <= sub) {
          int e = events[cursor++];
          int32_t ex0, ey0, ex1, ey1;
          source_endpoints(src, e, &ex0, &ey0, &ex1, &ey1);
          int32_t end = first_sample(ey0 > ey1 ? ey0 : ey1);
          if (end <= sub)
            continue;
          int8_t dir = 1;
          if (ey0 > ey1) {
            int32_t tx = ex0, ty = ey0;
            ex0 = ex1;
            ey0 = ey1;
            ex1 = tx;
            ey1 = ty;
            dir = -1;
          }
          int64_t dx = (int64_t)ex1 - ex0, dy = (int64_t)ey1 - ey0;
          int64_t yc = (int64_t)sub * SUB_STEP + SUB_HALF;
          int64_t numerator = (yc - ey0) * dx, increment = dx * SUB_STEP;
          int64_t quotient = floor_div(numerator, dy),
                  step = floor_div(increment, dy);
          active[count++] =
              (active_edge_t){.x = (int32_t)(ex0 + quotient),
                              .step = (int32_t)step,
                              .remainder = (int32_t)(numerator - quotient * dy),
                              .step_remainder = (int32_t)(increment - step * dy),
                              .denominator = (int32_t)dy,
                              .end = end,
                              .dir = dir};
        }
        for (int j = 1; j < count; j++) {
          if (!edge_greater(&active[j - 1], &active[j]))
            continue;
          active_edge_t e = active[j];
          int k = j;
          while (k > 0 && edge_greater(&active[k - 1], &e)) {
            active[k] = active[k - 1];
            k--;
          }
          active[k] = e;
        }
        if (rule == EM_COVERAGE_RULE_EVEN_ODD) {
          for (int j = 0; j + 1 < count; j += 2) {
            /* Nearest Q8; division is signed with explicit floor. */
            int32_t lq = active[j].x +
                         (active[j].remainder * 2 >= active[j].denominator);
            int32_t rq =
                active[j + 1].x +
                (active[j + 1].remainder * 2 >= active[j + 1].denominator);
            add_span(delta, lq, rq, tile, right);
          }
        } else {
          int wind = 0;
          int32_t span_start = 0;
          for (int j = 0; j < count; j++) {
            int before = wind;
            wind += active[j].dir;
            if (before == 0 && wind != 0) {
              span_start = active[j].x +
                           (active[j].remainder * 2 >= active[j].denominator);
            } else if (before != 0 && wind == 0) {
              int32_t span_end =
                  active[j].x +
                  (active[j].remainder * 2 >= active[j].denominator);
              add_span(delta, span_start, span_end, tile, right);
            }
          }
        }
        for (int j = 0; j < count; j++) {
          active[j].x += active[j].step;
          active[j].remainder += active[j].step_remainder;
          if (active[j].remainder >= active[j].denominator) {
            active[j].x++;
            active[j].remainder -= active[j].denominator;
          }
        }
      }
      em_color_t *row =
          dest + (size_t)(y - buf->y1) * stride + (tile - buf->x1);
      int coverage = 0;
      for (int x = 0; x < width;) {
        coverage += delta[x];
        if (coverage == 0 || (coverage == SAMPLES * 256 && opa == 255)) {
          int first = x++;
          while (x < width && delta[x] == 0)
            x++;
          if (coverage) {
            em_sw_blend_fill((uint16_t *)&row[first], fill.full,
                             (size_t)(x - first));
            if (stats)
              stats->solid_pixels += (uint32_t)(x - first);
          }
          continue;
        }
        unsigned alpha = (unsigned)(coverage * opa + 1024) / (SAMPLES * 256);
        if (alpha >= 255) {
          row[x] = fill;
          if (stats)
            stats->solid_pixels++;
        } else if (alpha) {
          row[x] = em_blend_color_mix8(fill, row[x], (em_opa_t)alpha, swap);
          if (stats)
            stats->edge_pixels++;
        }
        x++;
      }
    }
  }
  return ESP_OK;
}

esp_err_t em_sw_blend_polygon_coverage_fill(
    em_color_t *dest, em_coord_t stride, const em_area_t *buf,
    const em_area_t *clip, em_color_t color, em_opa_t opa, const int32_t *vx,
    const int32_t *vy, int n, bool swap) {
  if (!vx || !vy || n < 3 || n > (int)EDGE_LIMIT)
    return ESP_ERR_INVALID_ARG;
  uint16_t events[EDGE_LIMIT];
  active_edge_t active[POLY_ACTIVE_LIMIT];
  coverage_source_t src = {.vx = vx, .vy = vy, .edges = NULL, .count = n};
  return coverage_rasterize(dest, stride, buf, clip, color, opa, &src,
                            EM_COVERAGE_RULE_EVEN_ODD, swap, events, active,
                            POLY_ACTIVE_LIMIT, NULL);
}

esp_err_t em_sw_blend_edges_coverage_fill(
    em_color_t *dest_buf, em_coord_t dest_stride, const em_area_t *buf_area,
    const em_area_t *clip_area, em_color_t color, em_opa_t opa,
    const em_coverage_edge_t *edges, int edge_count, em_coverage_rule_t rule,
    bool swap, uint16_t *events_scratch, int events_cap,
    em_coverage_stats_t *stats) {
  if (!edges || edge_count <= 0 || edge_count > UINT16_MAX)
    return ESP_ERR_INVALID_ARG;
  uint16_t local_events[EDGE_LIMIT];
  uint16_t *events = events_scratch;
  if (!events || events_cap < edge_count) {
    if (edge_count > (int)EDGE_LIMIT)
      return ESP_ERR_INVALID_ARG;
    events = local_events;
  }
  active_edge_t active[EDGES_ACTIVE_LIMIT];
  coverage_source_t src = {
      .vx = NULL, .vy = NULL, .edges = edges, .count = edge_count};
  return coverage_rasterize(dest_buf, dest_stride, buf_area, clip_area, color,
                            opa, &src, rule, swap, events, active,
                            EDGES_ACTIVE_LIMIT, stats);
}
