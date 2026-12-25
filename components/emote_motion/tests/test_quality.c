/* SPDX-License-Identifier: Apache-2.0 */
#include "emote_motion/core/draw/em_blend_priv.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
int main(void) {
  enum { W = 64, N = 96, SS = 32 };
  em_color_t old[W * W], now[W * W], white = {.full = 0xffff};
  em_area_t area = {0, 0, W, W};
  int32_t vx[N], vy[N];
  double old_error = 0, new_error = 0;
  unsigned edge_pixels = 0;
  for (int phase = 0; phase < 8; phase++) {
    double cx = 31.125 + phase / 8.0, cy = 30.375, r = 19.3;
    for (int i = 0; i < N; i++) {
      double t = 6.283185307179586 * i / N;
      vx[i] = (int32_t)lround((cx + r * cos(t)) * 256);
      vy[i] = (int32_t)lround((cy + r * sin(t)) * 256);
    }
    memset(old, 0, sizeof(old));
    memset(now, 0, sizeof(now));
    em_sw_blend_polygon_fill(old, W, &area, &area, white, 255, vx, vy, N,
                              false);
    assert(em_sw_blend_polygon_coverage_fill(now, W, &area, &area, white, 255,
                                              vx, vy, N, false) == ESP_OK);
    for (int y = 0; y < W; y++)
      for (int x = 0; x < W; x++) {
        unsigned inside = 0;
        for (int sy = 0; sy < SS; sy++)
          for (int sx = 0; sx < SS; sx++) {
            double dx = x + (sx + 0.5) / SS - cx, dy = y + (sy + 0.5) / SS - cy;
            inside += dx * dx + dy * dy <= r * r;
          }
        if (inside > 0 && inside < SS * SS) {
          double expected = (double)inside / (SS * SS);
          old_error +=
              fabs(((old[y * W + x].full >> 5) & 63) / 63.0 - expected);
          new_error +=
              fabs(((now[y * W + x].full >> 5) & 63) / 63.0 - expected);
          edge_pixels++;
        }
      }
  }
  printf(
      "analytic-circle edge MAE (8 fractional phases, 32x32 reference, green "
      "channel): legacy=%.6f coverage=%.6f reduction=%.2f%% pixels=%u\n",
      old_error / edge_pixels, new_error / edge_pixels,
      100 * (1 - new_error / old_error), edge_pixels);
  assert(new_error < old_error * 0.45);
  return 0;
}
