#include "stage_fx.h"

#include <esp_heap_caps.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define kSize 480

static inline float clampf_val(float v, float lo, float hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

static inline float ease_smooth(float u) {
    u = clampf_val(u, 0.0f, 1.0f);
    return u * u * (3.0f - 2.0f * u);
}

/* Fast integer Q8 RGB565 blend (opacity in 0..256, zero division). */
static inline uint16_t blend565_q8(uint16_t bg, uint16_t color, int op_q8) {
    if (op_q8 <= 0) return bg;
    if (op_q8 >= 256) return color;
    const int keep = 256 - op_q8;
    const int r = ((bg >> 11) * keep + (color >> 11) * op_q8 + 128) >> 8;
    const int g = (((bg >> 5) & 63) * keep + ((color >> 5) & 63) * op_q8 + 128) >> 8;
    const int b = ((bg & 31) * keep + (color & 31) * op_q8 + 128) >> 8;
    return (uint16_t)((r << 11) | (g << 5) | b);
}

/* Fast 5-bit (0..32) SWAR RGB565 blend between two RGB565 pixels (3 multiplies -> 1 multiply!). */
static inline uint16_t blend565_a5(uint16_t bg, uint16_t fg, uint32_t a5) {
    const uint32_t b32 = ((uint32_t)bg | ((uint32_t)bg << 16)) & 0x07E0F81Fu;
    const uint32_t f32 = ((uint32_t)fg | ((uint32_t)fg << 16)) & 0x07E0F81Fu;
    const uint32_t out = (((f32 - b32) * a5) >> 5) + b32;
    const uint32_t m = out & 0x07E0F81Fu;
    return (uint16_t)(m | (m >> 16));
}

static inline void blend_pixel(uint16_t *frame, int x, int y, uint16_t color, int opacity) {
    if ((unsigned)x >= kSize || (unsigned)y >= kSize || opacity <= 0) return;
    const int op_q8 = opacity >= 255 ? 256 : (opacity + (opacity >> 7));
    uint16_t *px = &frame[y * kSize + x];
    *px = blend565_q8(*px, color, op_q8);
}

static void draw_glow(uint16_t *frame, int x, int y, int r, uint16_t color, int opacity) {
    if (opacity <= 0 || r <= 0) return;
    const int rr = r * r;
    const int inv_rr_q16 = (65536 + rr / 2) / rr;
    const int op_scale = (opacity >= 255 ? 256 : opacity) * inv_rr_q16;
    const int y0 = (y - r < 0) ? (0 - y) : -r;
    const int y1 = (y + r >= kSize) ? (kSize - 1 - y) : r;
    const int x0 = (x - r < 0) ? (0 - x) : -r;
    const int x1 = (x + r >= kSize) ? (kSize - 1 - x) : r;
    for (int dy = y0; dy <= y1; ++dy) {
        const int rem = rr - dy * dy;
        if (rem <= 0) continue;
        uint16_t *row = &frame[(y + dy) * kSize + x];
        for (int dx = x0; dx <= x1; ++dx) {
            const int falloff = rem - dx * dx;
            if (falloff > 0) {
                row[dx] = blend565_q8(row[dx], color, (falloff * op_scale) >> 16);
            }
        }
    }
}

static void draw_spark(uint16_t *frame, int x, int y, int size, int opacity) {
    if (opacity <= 0) return;
    const uint16_t warm_white = 0xffb9;
    const int denom = size + 1;
    for (int d = -size; d <= size; ++d) {
        const int alpha = (opacity * (denom - abs(d))) / denom;
        blend_pixel(frame, x, y + d, warm_white, alpha);
        if (d != 0) blend_pixel(frame, x + d, y, warm_white, alpha);
    }
}

static void draw_shadow(uint16_t *frame, float x, float y, int rx, int ry, int opacity) {
    if (opacity <= 0 || rx <= 0 || ry <= 0) return;
    const int cx = (int)lroundf(x);
    const int cy = (int)lroundf(y);
    const int inv_xx_q12 = (4096 + (rx * rx) / 2) / (rx * rx);
    const int inv_yy_q12 = (4096 + (ry * ry) / 2) / (ry * ry);
    const int op_q8 = opacity >= 255 ? 256 : opacity;
    const int y0 = (cy - ry < 0) ? (0 - cy) : -ry;
    const int y1 = (cy + ry >= kSize) ? (kSize - 1 - cy) : ry;
    const int x0 = (cx - rx < 0) ? (0 - cx) : -rx;
    const int x1 = (cx + rx >= kSize) ? (kSize - 1 - cx) : rx;
    for (int dy = y0; dy <= y1; ++dy) {
        const int row_q12 = 4096 - dy * dy * inv_yy_q12;
        if (row_q12 <= 0) continue;
        uint16_t *dst_row = &frame[(cy + dy) * kSize + cx];
        for (int dx = x0; dx <= x1; ++dx) {
            const int w_q12 = row_q12 - dx * dx * inv_xx_q12;
            if (w_q12 > 0) {
                const int w2_q12 = (w_q12 * w_q12) >> 12;
                const int a_q8 = (op_q8 * w2_q12) >> 12;
                if (a_q8 > 0) dst_row[dx] = blend565_q8(dst_row[dx], 0x3184, a_q8);
            }
        }
    }
}

/* Pre-baked spotlight patches for the 3 fixed stage glow zones:
 * eliminates ~17,500 per-pixel divisions & random PSRAM blends per frame! */
typedef struct {
    int16_t x0, y0, w, h;
    uint16_t *lit;
} glow_patch_t;

static const uint16_t *s_cached_bg_ptr = NULL;
static glow_patch_t s_patches[3];

static void ensure_glow_patches(const uint16_t *bg) {
    if (s_cached_bg_ptr == bg && s_patches[0].lit) return;
    static const struct { int cx, cy, r, max_op; } kDefs[3] = {
        {82, 22, 26, 96},
        {398, 22, 26, 96},
        {240, 412, 54, 48},
    };
    for (int i = 0; i < 3; ++i) {
        free(s_patches[i].lit);
        s_patches[i].lit = NULL;
        const int x0 = (kDefs[i].cx - kDefs[i].r < 0) ? 0 : (kDefs[i].cx - kDefs[i].r);
        const int y0 = (kDefs[i].cy - kDefs[i].r < 0) ? 0 : (kDefs[i].cy - kDefs[i].r);
        const int x1 = (kDefs[i].cx + kDefs[i].r >= kSize) ? (kSize - 1) : (kDefs[i].cx + kDefs[i].r);
        const int y1 = (kDefs[i].cy + kDefs[i].r >= kSize) ? (kSize - 1) : (kDefs[i].cy + kDefs[i].r);
        const int w = x1 - x0 + 1;
        const int h = y1 - y0 + 1;
        uint16_t *buf = (uint16_t *)heap_caps_malloc((size_t)w * h * sizeof(uint16_t),
                                                     MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!buf) buf = (uint16_t *)malloc((size_t)w * h * sizeof(uint16_t));
        if (!buf) continue;
        const int rr = kDefs[i].r * kDefs[i].r;
        for (int py = 0; py < h; ++py) {
            const int dy = (y0 + py) - kDefs[i].cy;
            const uint16_t *src_row = &bg[(y0 + py) * kSize + x0];
            uint16_t *dst_row = &buf[py * w];
            for (int px = 0; px < w; ++px) {
                const int dx = (x0 + px) - kDefs[i].cx;
                const int falloff = rr - dx * dx - dy * dy;
                if (falloff > 0) {
                    const int op_q8 = (kDefs[i].max_op * falloff) / rr;
                    dst_row[px] = blend565_q8(src_row[px], 0x667f, op_q8);
                } else {
                    dst_row[px] = src_row[px];
                }
            }
        }
        s_patches[i] = (glow_patch_t){(int16_t)x0, (int16_t)y0, (int16_t)w, (int16_t)h, buf};
    }
    s_cached_bg_ptr = bg;
}

/* Grade once on a theme change, leaving the source pixels intact. */
void stage_fx_theme(uint16_t *dst, const uint16_t *src, unsigned theme) {
    s_cached_bg_ptr = NULL;
    for (int i = 0; i < kSize * kSize; ++i) {
        unsigned c = src[i], r = c >> 11, g = (c >> 5) & 63, b = c & 31;
        if (theme == 1) {
            dst[i] = (uint16_t)((((r + b) / 2) << 11) | ((g * 3 / 4) << 5) | b);
        } else if (theme == 2) {
            dst[i] = (uint16_t)((b << 11) | (((g + b + r) / 2) << 5) | ((r * 3 + b) / 4));
        } else dst[i] = c;
    }
}

void stage_fx_draw_backdrop(uint16_t *frame, const uint16_t *bg, float time,
                            const stage_fx_state_t *fx) {
    memcpy(frame, bg, kSize * kSize * sizeof(*frame));

    static const int16_t kStageStars[][2] = {
        {54, 74}, {118, 54}, {176, 96}, {304, 84}, {368, 58}, {426, 92},
        {72, 162}, {412, 172}, {94, 118}, {388, 116},
    };
    for (size_t i = 0; i < sizeof(kStageStars) / sizeof(kStageStars[0]); ++i) {
        const float pulse = 0.45f + 0.55f * sinf(time * (2.1f + 0.35f * (float)(i % 4)) + (float)i * 0.9f);
        const int op = (int)(170.0f * pulse);
        draw_spark(frame, kStageStars[i][0], kStageStars[i][1], (i >= 8) ? 3 : 2, op);
    }

    if (!fx) return;
    const float boost = clampf_val(fx->spotlight_s / 0.6f, 0.0f, 1.0f);
    const float lvl = clampf_val(fx->bt_level, 0.0f, 1.0f);
    const float amp = boost > lvl ? boost : lvl;
    if (amp > 0.03f) {
        ensure_glow_patches(bg);
        const float beat = clampf_val(fx->beat * 1.8f, 0, 1);
        const float op_f = (24.0f + 64.0f * beat) * amp;
        const uint32_t a5 = (uint32_t)clampf_val(op_f * (32.0f / 96.0f) + 0.5f, 0.0f, 32.0f);
        if (a5 > 0u) {
            for (int p = 0; p < 3; ++p) {
                const glow_patch_t *gp = &s_patches[p];
                if (!gp->lit) continue;
                for (int py = 0; py < gp->h; ++py) {
                    uint16_t *dst = &frame[(gp->y0 + py) * kSize + gp->x0];
                    const uint16_t *lit = &gp->lit[py * gp->w];
                    for (int px = 0; px < gp->w; ++px) {
                        const uint16_t lp = lit[px];
                        const uint16_t dp = dst[px];
                        if (lp != dp) dst[px] = blend565_a5(dp, lp, a5);
                    }
                }
            }
        }
        /* Elliptical pool on the stage floor follows the actor, not the UI. */
        const int center = (int)lroundf(fx->actor_x);
        const int radius = 53 + (int)(beat * 14);
        for (int dy = -12; dy <= 12; ++dy) {
            for (int dx = -radius; dx <= radius; ++dx) {
                int weight = 144 * (radius * radius - dx * dx) - dy * dy * radius * radius;
                if (weight > 0)
                    blend_pixel(frame, center + dx, 410 + dy, 0xafff,
                                weight * (int)(op_f * .85f) / (144 * radius * radius));
            }
        }
        for (int i = 0; i < 8; ++i) {
            const float ph = fmodf(time * (0.45f + 0.08f * (float)(i % 3)) + (float)i * 0.125f, 1.0f);
            const int sx = 46 + ((i * 57) % 388) + (int)(10.0f * sinf(time * 2.2f + (float)i));
            const int sy = 336 - (int)(ph * 260.0f);
            const int sop = (int)(180.0f * sinf(ph * 3.14159f) * amp);
            draw_glow(frame, sx, sy, 5, (i & 1) ? 0x667f : 0x9f7f, sop >> 1);
            draw_spark(frame, sx, sy, 2, sop);
        }
    }
}

void stage_fx_draw_shadow(uint16_t *frame, const stage_ems1_t *rig,
                          float x, float sole_y, bool planted) {
    x += stage_ems1_channel_value(rig, "stage_x");
    const float scale = stage_ems1_scale(rig);
    float left_lift = -scale * stage_ems1_channel_value(rig, "foot_l_y");
    float right_lift = -scale * stage_ems1_channel_value(rig, "foot_r_y");
    float l = x + scale * (-17.5f + stage_ems1_channel_value(rig, "foot_l_x"));
    float r = x + scale * ( 17.5f + stage_ems1_channel_value(rig, "foot_r_x"));
    if (planted) {
        /* Side shoe art rests 18 screen pixels above the contact line. */
        float lx, ly, rx, ry;
        if (stage_ems1_part_center(rig, "leg_l_shoe", &lx, &ly) &&
            stage_ems1_part_center(rig, "leg_r_shoe", &rx, &ry)) {
            l = lx;
            r = rx;
            left_lift = sole_y - 18.0f - ly;
            right_lift = sole_y - 18.0f - ry;
        }
    }
    if (left_lift < 0.0f) left_lift = 0.0f;
    if (right_lift < 0.0f) right_lift = 0.0f;
    const float min_foot = left_lift < right_lift ? left_lift : right_lift;
    const float loft = clampf_val(min_foot, 0.0f, 28.0f);
    draw_shadow(frame, x + 3.0f, sole_y + 2.0f,
                34 + (int)(0.35f * loft), 8 + (int)(0.13f * loft), 112 - (int)(2.8f * loft));
    draw_shadow(frame, l, sole_y, 12, 4, (int)(155.0f * (1.0f - ease_smooth((left_lift) / 8.0f))));
    draw_shadow(frame, r, sole_y, 12, 4, (int)(155.0f * (1.0f - ease_smooth((right_lift) / 8.0f))));
}

void stage_fx_draw_live_star(uint16_t *frame, const stage_ems1_t *rig) {
    const float rel = stage_ems1_channel_value(rig, "held_l_release");
    if (rel > 0.35f) {
        float mx, my;
        if (stage_ems1_part_center(rig, "held_l", &mx, &my)) {
            const float roll = stage_ems1_channel_value(rig, "held_l_roll");
            const float env = rel > 1.0f ? 1.0f : rel;
            draw_glow(frame, (int)lroundf(mx), (int)lroundf(my), 18, 0x6e7f, (int)lroundf(135.0f * env));
            for (int i = 0; i < 3; ++i) {
                const float a = roll * 1.25f + (float)i * 2.094395f;
                const float r = 13.0f + 4.0f * (float)(i & 1);
                const int sx = (int)lroundf(mx + r * cosf(a));
                const int sy = (int)lroundf(my + r * sinf(a));
                draw_spark(frame, sx, sy, (i == 0) ? 4 : 3, (int)lroundf((225.0f - 35.0f * (float)i) * env));
            }
        }
    }

    const float phase = stage_ems1_channel_value(rig, "stage_star");
    if (phase <= 0.0f || phase >= 1.0f) return;
    float palm_x, palm_y;
    if (!stage_ems1_part_center(rig, "arm_r_hand", &palm_x, &palm_y) &&
        !stage_ems1_part_center(rig, "arm_r_hand_open", &palm_x, &palm_y)) return;
    const int opacity = (int)lroundf(245.0f * sinf(phase * 3.14159265f));
    for (int i = 2; i >= 0; --i) {
        const float u = phase - 0.11f * (float)i;
        if (u <= 0.0f) continue;
        const int x = (int)lroundf(palm_x + 3.0f + 59.0f * u);
        const int y = (int)lroundf(palm_y - 3.0f - 38.0f * u + 9.0f * u * u);
        draw_glow(frame, x, y, 9 - 2 * i, 0x6e7f, opacity / (3 + i));
        draw_spark(frame, x, y, 5 - i, opacity / (1 + i));
    }
}

void stage_fx_draw_pat_sparkles(uint16_t *frame, int cx, int cy, float elapsed) {
    if (elapsed < 0.0f || elapsed >= 1.85f) return;
    const float u = elapsed / 1.85f;
    const int alpha = (int)(220.0f * sinf(u * 3.14159f));
    if (alpha <= 8) return;
    draw_glow(frame, cx, cy, 34, 0xfdf7, alpha >> 2);
    for (int i = 0; i < 7; ++i) {
        const float ang = -2.75f + (float)i * 0.42f + 0.15f * sinf(elapsed * 4.0f + (float)i);
        const float r = 24.0f + 30.0f * u + (float)(i % 2) * 8.0f;
        const int x = cx + (int)(r * cosf(ang));
        const int y = cy + (int)(r * sinf(ang)) - (int)(18.0f * u);
        draw_spark(frame, x, y, 3 + (i % 2), alpha);
    }
}

void stage_fx_draw_foreground(uint16_t *frame, float time, float actor_x, float actor_y,
                              const stage_fx_state_t *fx) {
    if (!frame || !fx || fx->bt_level <= 0.04f) return;
    const float lvl = clampf_val(fx->bt_level, 0.0f, 1.0f);
    const int cx = (int)lroundf(actor_x);
    const int cy = (int)lroundf(actor_y - 16.0f);
    static const uint16_t kStageColors[] = {0x7ff9, 0xffe8, 0xfd9f, 0x97ff};
    for (int i = 0; i < 6; ++i) {
        const float phase = fmodf(time * (0.55f + 0.35f * lvl) + (float)i * 0.17f, 1.0f);
        const float ang = time * 1.4f + (float)i * 1.0472f;
        const float rx = 56.0f + 36.0f * sinf(phase * 3.14159f) + 18.0f * lvl;
        const int sx = cx + (int)lroundf(rx * cosf(ang));
        const int sy = cy + 68 - (int)lroundf(phase * 136.0f);
        const int op = (int)((95.0f + 125.0f * lvl) * sinf(phase * 3.14159f));
        draw_glow(frame, sx, sy, 4, kStageColors[i % 4], op >> 1);
        draw_spark(frame, sx, sy, 2, op);
    }
}
