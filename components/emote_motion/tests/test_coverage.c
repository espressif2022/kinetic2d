/* SPDX-License-Identifier: Apache-2.0 */
#include "emote_motion/core/draw/em_blend_priv.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int inside(double x, double y, const int32_t *vx, const int32_t *vy,
                  int n) {
  int yes = 0;
  for (int a = 0, b = n - 1; a < n; b = a++) {
    double ax = vx[a] / 256.0, ay = vy[a] / 256.0, bx = vx[b] / 256.0,
           by = vy[b] / 256.0;
    if ((ay > y) != (by > y) && x < (bx - ax) * (y - ay) / (by - ay) + ax)
      yes ^= 1;
  }
  return yes;
}
int main(void) {
  enum { W = 20, H = 18, STRIDE = 23 };
  em_area_t full = {-3, -2, W - 3, H - 2};
  /* rectangle, subpixel triangle, concavity, self-intersection, negative
   * coordinates, zero-length/horizontal edges, reversed winding. */
  const int32_t shapes[][16] = {
      {384, 576, 3168, 576, 3168, 2880, 384, 2880},
      {-540, -210, 3417, 193, 1267, 3891},
      {-256, -128, 3072, -128, 3072, 1024, 1024, 1024, 1024, 3328, -256, 3328},
      {0, 0, 3072, 3328, 0, 3328, 3072, 0},
      {384, 576, 384, 576, 384, 2880, 3168, 2880, 3168, 576}};
  const int counts[] = {4, 3, 6, 4, 5};
  for (unsigned shape = 0; shape < sizeof(counts) / sizeof(*counts); shape++)
    for (int alpha_case = 0; alpha_case < 2; alpha_case++)
      for (int swap = 0; swap < 2; swap++) {
        int32_t vx[8], vy[8];
        int n = counts[shape];
        for (int i = 0; i < n; i++) {
          vx[i] = shapes[shape][2 * i];
          vy[i] = shapes[shape][2 * i + 1];
        }
        em_color_t pixels[H * STRIDE + 4], tiled[H * STRIDE + 4];
        for (unsigned i = 0; i < sizeof(pixels) / sizeof(*pixels); i++)
          pixels[i].full = tiled[i].full = 0x08a3;
        em_color_t white = {.full = shape % 2 ? 0xf643 : 0xffff};
        unsigned opacity = alpha_case ? 127 : 255;
        assert(em_sw_blend_polygon_coverage_fill(pixels + 2, STRIDE, &full,
                                                  &full, white, opacity, vx, vy,
                                                  n, swap) == ESP_OK);
        for (int block = 0; block < 3; block++) {
          em_area_t tile = full;
          tile.y1 = full.y1 + block * 6;
          tile.y2 = tile.y1 + 6;
          assert(em_sw_blend_polygon_coverage_fill(
                     tiled + 2 + block * 6 * STRIDE, STRIDE, &tile, &tile,
                     white, opacity, vx, vy, n, swap) == ESP_OK);
        }
        assert(!memcmp(pixels, tiled, sizeof(pixels)));
        for (int y = 0; y < H; y++)
          for (int x = 0; x < W; x++) {
            unsigned samples = 0;
            for (int sy = 0; sy < 8; sy++)
              for (int sx = 0; sx < 128; sx++)
                samples += inside(full.x1 + x + (sx + 0.5) / 128,
                                  full.y1 + y + (sy + 0.5) / 8, vx, vy, n);
            unsigned a = (samples * opacity + 512) / 1024;
            uint16_t got = pixels[2 + y * STRIDE + x].full, bg = 0x08a3;
            if (swap) {
              got = (got >> 8) | (got << 8);
              bg = (bg >> 8) | (bg << 8);
            }
            const int shifts[] = {11, 5, 0}, masks[] = {31, 63, 31};
            for (int ch = 0; ch < 3; ch++) {
              unsigned fgch = (white.full >> shifts[ch]) & masks[ch],
                       bgch = (bg >> shifts[ch]) & masks[ch];
              int expected = (fgch * a + bgch * (255 - a) + 127) / 255;
              int error = abs(((got >> shifts[ch]) & masks[ch]) - expected);
              if (error > 1)
                fprintf(stderr,
                        "shape=%u alpha=%u swap=%d xy=%d,%d samples=%u "
                        "expected=%d got=%04x channel=%d\n",
                        shape, opacity, swap, x, y, samples, expected, got, ch);
              assert(error <= 1);
            }
          }
        for (int y = 0; y < H; y++)
          for (int x = W; x < STRIDE; x++)
            assert(pixels[2 + y * STRIDE + x].full == 0x08a3);
        assert(pixels[0].full == 0x08a3 && pixels[1].full == 0x08a3);
        assert(pixels[H * STRIDE + 2].full == 0x08a3 &&
               pixels[H * STRIDE + 3].full == 0x08a3);
      }
  puts("coverage oracle: 8x128 independent samples, alpha, swap, concavity, "
       "winding, chunk invariance and guards: PASS");
  /* Multi-contour nonzero vs even-odd oracle:
   * 1) Two overlapping CW squares: nonzero fills union (wind=2), even-odd punches hole.
   * 2) Outer CW + inner CCW square: nonzero punches hole (wind=0). */
  em_coverage_edge_t union_edges[8] = {
      {256, 256, 3072, 256},   {3072, 256, 3072, 3072},
      {3072, 3072, 256, 3072}, {256, 3072, 256, 256},
      {1024, 1024, 3840, 1024},{3840, 1024, 3840, 3840},
      {3840, 3840, 1024, 3840},{1024, 3840, 1024, 1024},
  };
  em_coverage_edge_t hole_edges[8] = {
      {256, 256, 4096, 256},   {4096, 256, 4096, 4096},
      {4096, 4096, 256, 4096}, {256, 4096, 256, 256},
      {1280, 1280, 1280, 2816},{1280, 2816, 2816, 2816},
      {2816, 2816, 2816, 1280},{2816, 1280, 1280, 1280},
  };
  em_area_t area2 = {0, 0, W, H};
  em_color_t nz_buf[H * W], eo_buf[H * W], hole_buf[H * W];
  memset(nz_buf, 0, sizeof(nz_buf));
  memset(eo_buf, 0, sizeof(eo_buf));
  memset(hole_buf, 0, sizeof(hole_buf));
  em_color_t white = {.full = 0xffff};
  assert(em_sw_blend_edges_coverage_fill(nz_buf, W, &area2, &area2, white, 255,
                                          union_edges, 8, EM_COVERAGE_RULE_NONZERO,
                                          false, NULL, 0, NULL) == ESP_OK);
  assert(em_sw_blend_edges_coverage_fill(eo_buf, W, &area2, &area2, white, 255,
                                          union_edges, 8, EM_COVERAGE_RULE_EVEN_ODD,
                                          false, NULL, 0, NULL) == ESP_OK);
  assert(em_sw_blend_edges_coverage_fill(hole_buf, W, &area2, &area2, white, 255,
                                          hole_edges, 8, EM_COVERAGE_RULE_NONZERO,
                                          false, NULL, 0, NULL) == ESP_OK);
  /* (6,6) is in overlap of both CW squares; (8,8) is inside CCW hole. */
  assert(nz_buf[6 * W + 6].full == 0xffff && eo_buf[6 * W + 6].full == 0);
  assert(hole_buf[2 * W + 2].full == 0xffff && hole_buf[8 * W + 8].full == 0);
  puts("multi-contour nonzero & even-odd coverage oracle: PASS");
  return 0;
}
