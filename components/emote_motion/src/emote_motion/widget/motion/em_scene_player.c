/* SPDX-License-Identifier: Apache-2.0 */

#include "emote_motion/widget/em_scene_player.h"
#include "em_scene_presentation_priv.h"

#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "esp_check.h"
#include "emote_motion/core/em_disp.h"
#include "emote_motion/em_vector.h"
#include "emote_motion/widget/em_motion_scene.h"

#define EM_LOG_MODULE EM_LOG_MODULE_MOTION
#include "emote_motion/common/em_log_priv.h"
#include "emote_motion.h"

extern esp_err_t em_canvas_sync_vector_priv(struct em_canvas *c);

static const char *TAG = "em_scene_player";

static float clampf(float v, float lo, float hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

static float smooth01(float t)
{
    t = clampf(t, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

static bool point_finite(em_scene_point_t p)
{
    return isfinite(p.x) && isfinite(p.y);
}

static em_scene_mat_t mat_identity(void)
{
    return (em_scene_mat_t){{1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f}};
}

static em_scene_mat_t mat_mul(em_scene_mat_t a, em_scene_mat_t b)
{
    em_scene_mat_t r;
    r.m[0] = a.m[0] * b.m[0] + a.m[1] * b.m[3];
    r.m[1] = a.m[0] * b.m[1] + a.m[1] * b.m[4];
    r.m[2] = a.m[0] * b.m[2] + a.m[1] * b.m[5] + a.m[2];
    r.m[3] = a.m[3] * b.m[0] + a.m[4] * b.m[3];
    r.m[4] = a.m[3] * b.m[1] + a.m[4] * b.m[4];
    r.m[5] = a.m[3] * b.m[2] + a.m[4] * b.m[5] + a.m[5];
    return r;
}

static em_scene_point_t mat_apply(em_scene_mat_t m, float x, float y)
{
    return (em_scene_point_t){
        m.m[0] * x + m.m[1] * y + m.m[2],
        m.m[3] * x + m.m[4] * y + m.m[5],
    };
}

static em_scene_mat_t node_local_mat(const em_scene_node_t *nd,
                                     const em_scene_node_state_t *st,
                                     float px_parallax,
                                     float py_parallax)
{
    float px = nd->pivot[0];
    float py = nd->pivot[1];
    float tx = st->tx + px_parallax * nd->depth_x;
    float ty = st->ty + py_parallax * nd->depth_y;
    float c = cosf(st->rot);
    float s = sinf(st->rot);
    float a = c * st->sx;
    float b = -s * st->sy;
    float d = s * st->sx;
    float e = c * st->sy;
    return (em_scene_mat_t){{
        a, b, px + tx - a * px - b * py,
        d, e, py + ty - d * px - e * py,
    }};
}

static em_scene_mat_t node_pivot_only_world(const em_scene_node_t *nd,
                                            const em_scene_node_state_t *st,
                                            em_scene_mat_t parent_world,
                                            float px_parallax,
                                            float py_parallax)
{
    float px = nd->pivot[0];
    float py = nd->pivot[1];
    em_scene_point_t pw = mat_apply(parent_world, px, py);
    float tx = st->tx + px_parallax * nd->depth_x;
    float ty = st->ty + py_parallax * nd->depth_y;
    float c = cosf(st->rot);
    float s = sinf(st->rot);
    float a = c * st->sx;
    float b = -s * st->sy;
    float d = s * st->sx;
    float e = c * st->sy;
    return (em_scene_mat_t){{
        a, b, pw.x + tx - a * px - b * py,
        d, e, pw.y + ty - d * px - e * py,
    }};
}

typedef struct {
    float look_scale;
    float torso_lean;
    float squash;
    float head_dy;
    float head_roll;
    float head_yaw;
    float gaze_x;
    float gaze_y;
    float opens[2];
    float happys[2];
    float pupil_scale;
    float lower_lid_lift;
    float brow_inner_raise;
    float mouth_open;
    float mouth_smile;
    float mouth_cat;
    float mouth_wave;
    float mouth_round;
    float blush;
    float fx_tears;
    float fx_sparkle;
    float fx_anger;
} em_scene_face_signals_t;

static float face_ch_val(const em_scene_player_t *player, uint16_t ch_idx, float fallback)
{
    if (ch_idx == UINT16_MAX || !player->asset || !player->asset->actions ||
        ch_idx >= player->asset->actions->channel_count) {
        return fallback;
    }
    return player->action_rt.channels[ch_idx];
}

static void face_eval_signals(const em_scene_player_t *player, em_scene_face_signals_t *out)
{
    const em_scene_face_t *f = player->asset->face;
    float ls = face_ch_val(player, f->ch_look_scale, 1.0f);
    float winks[] = {face_ch_val(player, player->ch_wink_l, 0.0f),
                     face_ch_val(player, f->ch_wink_r, 0.0f)};
    float eye_open = face_ch_val(player, f->ch_eye_open, 1.0f);
    float eye_smile = face_ch_val(player, f->ch_eye_smile, 0.0f);
    float press_react = face_ch_val(player, f->ch_press_react, 1.0f);
    float talk_fallback = (f->in_talk_level == UINT16_MAX) ? (player->talk_level * 0.75f) : 0.0f;

    out->look_scale = ls;
    out->torso_lean = face_ch_val(player, f->ch_body_lean, 0.0f) + player->look_x * 0.05f * ls;
    out->squash = face_ch_val(player, f->ch_squash, 0.0f);
    out->head_dy = face_ch_val(player, f->ch_head_y, 0.0f) + player->look_y * 2.5f * ls;
    out->head_roll = face_ch_val(player, f->ch_roll, 0.0f) + player->look_x * 0.08f * ls;
    out->head_yaw = clampf(face_ch_val(player, f->ch_yaw, 0.0f) + player->look_x * 0.24f * ls, -1.0f, 1.0f);
    out->gaze_x = clampf(face_ch_val(player, f->ch_gaze_x, 0.0f) + player->look_x * 0.72f * ls, -1.0f, 1.0f);
    out->gaze_y = clampf(face_ch_val(player, f->ch_gaze_y, 0.0f) + player->look_y * 0.65f * ls, -1.0f, 1.0f);
    for (unsigned side = 0; side < 2; ++side) {
        out->opens[side] = winks[side] > 0.0f ? fminf(eye_open, 1.0f - winks[side]) : eye_open;
        out->happys[side] = fmaxf(eye_smile, winks[side]);
    }
    out->pupil_scale = clampf(face_ch_val(player, player->ch_pupil_scale, 1.0f), 0.91f, 1.08f);
    out->lower_lid_lift = clampf(face_ch_val(player, player->ch_lower_lid_lift, 0.0f), 0.0f, 1.0f);
    out->brow_inner_raise = clampf(face_ch_val(player, f->ch_brow_inner_raise, 0.0f), -1.0f, 1.0f);
    out->mouth_open = clampf(face_ch_val(player, f->ch_mouth_open, 0.0f) +
                             (player->pointer_active ? 0.25f * press_react : 0.0f) +
                             talk_fallback, 0.0f, 1.0f);
    out->mouth_smile = clampf(face_ch_val(player, f->ch_mouth_smile, 0.0f) +
                              (player->pointer_active ? 0.45f * press_react : 0.0f), -1.0f, 1.0f);
    out->mouth_cat = clampf(fmaxf(face_ch_val(player, player->ch_mouth_cat, 0.0f), player->face_fx.mouth_cat), 0.0f, 1.0f);
    out->mouth_wave = clampf(fmaxf(face_ch_val(player, player->ch_mouth_wave, 0.0f), player->face_fx.mouth_wave), 0.0f, 1.0f);
    out->mouth_round = clampf(face_ch_val(player, player->ch_mouth_round, 0.0f), 0.0f, 1.0f);
    out->blush = clampf(face_ch_val(player, f->ch_blush, 0.0f), 0.0f, 1.0f);
    out->fx_tears = clampf(fmaxf(face_ch_val(player, player->ch_fx_tears, 0.0f), player->face_fx.tears), 0.0f, 1.0f);
    out->fx_sparkle = clampf(fmaxf(face_ch_val(player, player->ch_fx_sparkle, 0.0f), player->face_fx.sparkle), 0.0f, 1.0f);
    out->fx_anger = clampf(fmaxf(face_ch_val(player, player->ch_fx_anger, 0.0f), player->face_fx.anger), 0.0f, 1.0f);
}

static void player_view_mapping(const em_scene_player_t *player, float *out_ox, float *out_oy, float *out_scale)
{
    const em_scene_asset_t *a = player->asset;
    const em_motion_player_t *mp = &player->motion_player;
    float sc = fminf((float)mp->canvas_w / a->viewbox_w,
                     (float)mp->canvas_h / a->viewbox_h);
    *out_scale = sc;
    *out_ox = (float)mp->canvas_x + ((float)mp->canvas_w - a->viewbox_w * sc) * 0.5f - a->viewbox_x * sc;
    *out_oy = (float)mp->canvas_y + ((float)mp->canvas_h - a->viewbox_h * sc) * 0.5f - a->viewbox_y * sc;
}

static void solve_ik2(em_scene_point_t root,
                      em_scene_point_t tgt,
                      float l1,
                      float l2,
                      float bend_sign,
                      em_scene_point_t *out_mid,
                      em_scene_point_t *out_end)
{
    float dx = tgt.x - root.x;
    float dy = tgt.y - root.y;
    float reach = hypotf(dx, dy);
    float lo = fabsf(l1 - l2) + 0.5f;
    float hi = l1 + l2 - 0.1f;
    float d = clampf(reach, lo, hi);
    float ux = reach > 1e-4f ? dx / reach : 0.0f;
    float uy = reach > 1e-4f ? dy / reach : 1.0f;
    float cos_a = clampf((l1 * l1 + d * d - l2 * l2) / (2.0f * l1 * d), -1.0f, 1.0f);
    float sin_a = sqrtf(fmaxf(0.0f, 1.0f - cos_a * cos_a));
    float px = -uy * bend_sign;
    float py = ux * bend_sign;
    *out_mid = (em_scene_point_t){
        root.x + (ux * cos_a + px * sin_a) * l1,
        root.y + (uy * cos_a + py * sin_a) * l1,
    };
    *out_end = (em_scene_point_t){root.x + ux * d, root.y + uy * d};
}

static em_scene_point_t node_pivot(const em_scene_node_t *node)
{
    return (em_scene_point_t){node->pivot[0], node->pivot[1]};
}

static em_scene_mat_t bone_transform(em_scene_point_t a, em_scene_point_t b,
                                     em_scene_point_t start, em_scene_point_t end)
{
    const float ax = b.x - a.x, ay = b.y - a.y;
    const float bx = end.x - start.x, by = end.y - start.y;
    const float length_sq = ax * ax + ay * ay;
    const float c = (ax * bx + ay * by) / length_sq;
    const float s = (ax * by - ay * bx) / length_sq;
    return (em_scene_mat_t){{c, -s, start.x - c * a.x + s * a.y,
                             s, c, start.y - s * a.x - c * a.y}};
}

static void solve_ik_binding(em_scene_player_t *player, const em_scene_ik_binding_t *binding,
                             em_scene_mat_t parent)
{
    const em_scene_node_t *nodes = player->asset->nodes;
    const em_scene_point_t a = node_pivot(&nodes[binding->upper]);
    const em_scene_point_t b = node_pivot(&nodes[binding->lower]);
    const em_scene_point_t c = node_pivot(&nodes[binding->tip]);
    const em_scene_point_t start = mat_apply(parent, a.x, a.y);
    const float upper_length = hypotf(b.x - a.x, b.y - a.y);
    const float lower_length = hypotf(c.x - b.x, c.y - b.y);
    const float length = upper_length + lower_length;
    const em_scene_point_t goal = {
        c.x + length * em_scene_player_get_channel(player, binding->target_x),
        c.y + length * em_scene_player_get_channel(player, binding->target_y),
    };
    em_scene_point_t mid, end;
    solve_ik2(start, goal, upper_length, lower_length, binding->bend_sign, &mid, &end);
    player->nodes[binding->upper].world = bone_transform(a, b, start, mid);
    player->nodes[binding->lower].world = bone_transform(b, c, mid, end);
    const float tip_rot = player->nodes[binding->tip].rot;
    if (fabsf(tip_rot) > 1e-4f) {
        const float ct = cosf(tip_rot);
        const float st = sinf(tip_rot);
        player->nodes[binding->tip].world = (em_scene_mat_t){{
            ct, -st, end.x - ct * c.x + st * c.y,
            st,  ct, end.y - st * c.x - ct * c.y,
        }};
    } else {
        player->nodes[binding->tip].world = (em_scene_mat_t){{1, 0, end.x - c.x, 0, 1, end.y - c.y}};
    }
}

static bool validate_ik_bindings(const em_scene_asset_t *asset)
{
    if (asset->ik_binding_count > asset->node_count / 3 ||
        (asset->ik_binding_count && !asset->ik_bindings)) return false;
    uint64_t claimed = 0;
    for (uint16_t i = 0; i < asset->ik_binding_count; ++i) {
        const em_scene_ik_binding_t *binding = &asset->ik_bindings[i];
        if (binding->upper >= asset->node_count || binding->lower >= asset->node_count ||
            binding->tip >= asset->node_count || binding->target_x >= asset->actions->channel_count ||
            binding->target_y >= asset->actions->channel_count ||
            (binding->bend_sign != 1.0f && binding->bend_sign != -1.0f)) return false;
        const em_scene_node_t *nodes = asset->nodes;
        if (nodes[binding->lower].parent != binding->upper ||
            nodes[binding->tip].parent != binding->lower) return false;
        const em_scene_point_t a = node_pivot(&nodes[binding->upper]);
        const em_scene_point_t b = node_pivot(&nodes[binding->lower]);
        const em_scene_point_t c = node_pivot(&nodes[binding->tip]);
        if (!point_finite(a) || !point_finite(b) || !point_finite(c) ||
            hypotf(a.x - b.x, a.y - b.y) < 1.f || hypotf(b.x - c.x, b.y - c.y) < 1.f) return false;
        const uint64_t bits = (UINT64_C(1) << binding->upper) | (UINT64_C(1) << binding->lower) |
                              (UINT64_C(1) << binding->tip);
        if (claimed & bits) return false;
        claimed |= bits;
    }
    return true;
}

static void build_chain_skin(em_scene_chain_skin_t *sk,
                             const em_scene_point_t *pts,
                             uint16_t count,
                             em_scene_point_t r0,
                             em_scene_point_t r1,
                             em_scene_point_t r2,
                             bool rigid_end)
{
    float v1x = r1.x - r0.x, v1y = r1.y - r0.y;
    float l1 = fmaxf(1e-4f, hypotf(v1x, v1y));
    float t1x = v1x / l1, t1y = v1y / l1;

    float v2x = r2.x - r1.x, v2y = r2.y - r1.y;
    float l2 = fmaxf(1e-4f, hypotf(v2x, v2y));
    float t2x = v2x / l2, t2y = v2y / l2;

    float s_elbow = l1 / (l1 + l2);
    sk->s_elbow = s_elbow;
    sk->count = count;

    for (uint16_t i = 0; i < count; i++) {
        float x = pts[i].x, y = pts[i].y;
        float d1x = x - r0.x, d1y = y - r0.y;
        float proj1 = (d1x * t1x + d1y * t1y) / l1;
        float d2x = x - r1.x, d2y = y - r1.y;
        float proj2 = (d2x * t2x + d2y * t2y) / l2;

        float s;
        if (proj1 <= 1.0f && proj2 < 0.0f) {
            s = clampf(proj1, -0.25f, 1.0f) * s_elbow;
        } else if (proj1 > 1.0f && proj2 >= 0.0f) {
            s = s_elbow + clampf(proj2, 0.0f, 1.25f) * (1.0f - s_elbow);
        } else {
            float c1 = clampf(proj1, 0.0f, 1.0f);
            float c2 = clampf(proj2, 0.0f, 1.0f);
            float q1x = r0.x + t1x * c1 * l1, q1y = r0.y + t1y * c1 * l1;
            float q2x = r1.x + t2x * c2 * l2, q2y = r1.y + t2y * c2 * l2;
            float dist1 = (x - q1x) * (x - q1x) + (y - q1y) * (y - q1y);
            float dist2 = (x - q2x) * (x - q2x) + (y - q2y) * (y - q2y);
            s = dist1 <= dist2 ? c1 * s_elbow : s_elbow + c2 * (1.0f - s_elbow);
        }

        if (rigid_end && y >= r2.y - 5.0f) {
            s = fmaxf(s, s_elbow + 0.65f * (1.0f - s_elbow));
        }
        float w = smooth01((s - (s_elbow - 0.16f)) / 0.32f);
        float tx = t1x * (1.0f - w) + t2x * w;
        float ty = t1y * (1.0f - w) + t2y * w;
        float tl = fmaxf(1e-4f, hypotf(tx, ty));
        tx /= tl;
        ty /= tl;
        float nx = -ty, ny = tx;
        float cx, cy;
        if (s <= s_elbow) {
            float u = s / s_elbow;
            cx = r0.x + t1x * u * l1;
            cy = r0.y + t1y * u * l1;
        } else {
            float u = (s - s_elbow) / fmaxf(1e-4f, 1.0f - s_elbow);
            cx = r1.x + t2x * u * l2;
            cy = r1.y + t2y * u * l2;
        }
        float dx = x - cx, dy = y - cy;
        sk->binds[i] = (em_scene_skin_bind_t){s, dx * tx + dy * ty, dx * nx + dy * ny};
    }
}

static void eval_chain_skin(const em_scene_chain_skin_t *sk,
                            em_scene_point_t p0,
                            em_scene_point_t p1,
                            em_scene_point_t p2,
                            em_scene_point_t *out)
{
    float v1x = p1.x - p0.x, v1y = p1.y - p0.y;
    float l1 = fmaxf(1e-4f, hypotf(v1x, v1y));
    float t1x = v1x / l1, t1y = v1y / l1;

    float v2x = p2.x - p1.x, v2y = p2.y - p1.y;
    float l2 = fmaxf(1e-4f, hypotf(v2x, v2y));
    float t2x = v2x / l2, t2y = v2y / l2;

    float s_elbow = sk->s_elbow;
    for (uint16_t i = 0; i < sk->count; i++) {
        em_scene_skin_bind_t b = sk->binds[i];
        float w = smooth01((b.s - (s_elbow - 0.16f)) / 0.32f);
        float tx = t1x * (1.0f - w) + t2x * w;
        float ty = t1y * (1.0f - w) + t2y * w;
        float tl = fmaxf(1e-4f, hypotf(tx, ty));
        tx /= tl;
        ty /= tl;
        float nx = -ty, ny = tx;
        float cx, cy;
        if (b.s <= s_elbow) {
            float u = b.s / s_elbow;
            cx = p0.x + t1x * u * l1;
            cy = p0.y + t1y * u * l1;
        } else {
            float u = (b.s - s_elbow) / fmaxf(1e-4f, 1.0f - s_elbow);
            cx = p1.x + t2x * u * l2;
            cy = p1.y + t2y * u * l2;
        }
        out[i] = (em_scene_point_t){cx + b.along * tx + b.perp * nx,
                                    cy + b.along * ty + b.perp * ny};
    }
}

/* A rectangular sleeve mesh extends past the silhouette at the elbow. When
 * the two bones turn sharply, adjacent vertices on the inside can cross.
 * Project only those triangles back to a positive signed area. */
static bool unfold_sleeve_triangle(em_scene_point_t *a, em_scene_point_t *b, em_scene_point_t *c)
{
    float abx = b->x - a->x, aby = b->y - a->y;
    float acx = c->x - a->x, acy = c->y - a->y;
    float area = abx * acy - aby * acx;
    float bcx = c->x - b->x, bcy = c->y - b->y;
    // Leave room for rounding all three vertices to Q8 during commit.
    float margin = .02f * (fabsf(abx) + fabsf(aby) + fabsf(acx) + fabsf(acy)) + .02f;
    if (area >= margin) return false;
    float norm = abx*abx + aby*aby + acx*acx + acy*acy + bcx*bcx + bcy*bcy;
    if (norm < 1e-6f) return false;
    float k = 1.15f * (4.0f * margin - area) / norm;
    a->x -= k*bcy; a->y += k*bcx;
    b->x += k*acy; b->y -= k*acx;
    c->x -= k*aby; c->y += k*abx;
    return true;
}

static void unfold_sleeve(const em_scene_part_t *part, const em_scene_point_t *rest,
                          const em_scene_chain_t *chain, em_scene_point_t shoulder,
                          em_scene_point_t wrist, em_scene_point_t *points)
{
    const unsigned stride = part->mesh_cols + 1U;
    if (!part->mesh_rows || part->point_count != stride * (part->mesh_rows + 1U)) return;
    for (unsigned pass = 0; pass < 12; ++pass) {
        bool changed = false;
        for (unsigned row = 0; row < part->mesh_rows; ++row) {
            for (unsigned col = 0; col < part->mesh_cols; ++col) {
                em_scene_point_t *p = points + row * stride + col;
                changed |= unfold_sleeve_triangle(p, p + 1, p + stride + 1);
                changed |= unfold_sleeve_triangle(p, p + stride + 1, p + stride);
                // The rasterizer can select either diagonal of this cell.
                changed |= unfold_sleeve_triangle(p, p + 1, p + stride);
                changed |= unfold_sleeve_triangle(p + 1, p + stride + 1, p + stride);
            }
        }
        if (!changed) break;
        if (pass < 3U) continue;

        // At a tight bend an entire row can cross. Ease the grid toward a
        // similarity transform that still connects the shoulder and wrist.
        float dx = chain->rest[2].x - chain->rest[0].x;
        float dy = chain->rest[2].y - chain->rest[0].y;
        float length_sq = dx * dx + dy * dy;
        if (length_sq < 1e-5f) break;
        float wx = wrist.x - shoulder.x, wy = wrist.y - shoulder.y;
        float c = (dx * wx + dy * wy) / length_sq;
        float s = (dx * wy - dy * wx) / length_sq;
        if (c * c + s * s < 1e-5f) { c = 0.01f; s = 0; }
        float mix = pass == 11U ? 1.0f : 0.12f;
        for (unsigned i = 0; i < part->point_count; ++i) {
            float x = rest[i].x - chain->rest[0].x;
            float y = rest[i].y - chain->rest[0].y;
            points[i].x += mix * (shoulder.x + c*x - s*y - points[i].x);
            points[i].y += mix * (shoulder.y + s*x + c*y - points[i].y);
        }
    }
}

static void pose_limb_ik(const em_scene_chain_t *ch,
                         em_scene_point_t root_cur,
                         em_scene_point_t tgt,
                         em_scene_point_t *p0,
                         em_scene_point_t *p1,
                         em_scene_point_t *p2)
{
    float l1 = hypotf(ch->rest[1].x - ch->rest[0].x, ch->rest[1].y - ch->rest[0].y);
    float l2 = hypotf(ch->rest[2].x - ch->rest[1].x, ch->rest[2].y - ch->rest[1].y);
    *p0 = root_cur;
    solve_ik2(root_cur, tgt, l1, l2, ch->bend_sign, p1, p2);
    float ik_mix = ch->ik_mix > 0.0f ? ch->ik_mix : 1.0f;
    if (ik_mix < 1.0f) {
        float thigh_fraction = l1 / (l1 + l2);
        float shin_fraction = 1.0f - thigh_fraction;
        em_scene_point_t projected = {
            ch->rest[1].x + shin_fraction * (p0->x - ch->rest[0].x) + thigh_fraction * (p2->x - ch->rest[2].x),
            ch->rest[1].y + shin_fraction * (p0->y - ch->rest[0].y) + thigh_fraction * (p2->y - ch->rest[2].y),
        };
        float projection = 1.0f - ik_mix;
        p1->x += (projected.x - p1->x) * projection;
        p1->y += (projected.y - p1->y) * projection;
    }
}

static void pose_raised_arm(const em_scene_chain_t *ch,
                            em_scene_mat_t parent_world,
                            float amount,
                            float swing,
                            em_scene_point_t *root,
                            em_scene_point_t *mid,
                            em_scene_point_t *end)
{
    const float deg_to_rad = 3.14159265358979323846f / 180.0f;
    float target_angles[2] = {
        ch->raise_angles_deg[0] + ch->swing_deg[0] * swing,
        ch->raise_angles_deg[1] + ch->swing_deg[1] * swing,
    };
    em_scene_point_t local = ch->rest[0];
    em_scene_point_t *const endpoints[2] = {mid, end};
    *root = mat_apply(parent_world, local.x, local.y);
    for (unsigned bone = 0; bone < 2U; bone++) {
        float dx = ch->rest[bone + 1U].x - ch->rest[bone].x;
        float dy = ch->rest[bone + 1U].y - ch->rest[bone].y;
        float length = hypotf(dx, dy);
        float rest_angle = atan2f(dx, dy);
        float angle = rest_angle + ((float)ch->side * target_angles[bone] * deg_to_rad - rest_angle) * amount;
        local.x += length * sinf(angle);
        local.y += length * cosf(angle);
        *endpoints[bone] = mat_apply(parent_world, local.x, local.y);
    }
}

static void blend_limb_pose(const em_scene_player_t *player,
                            const em_scene_chain_t *ch,
                            float weight,
                            em_scene_point_t target,
                            em_scene_point_t *mid,
                            em_scene_point_t *end)
{
    float mx = (ch->ch_mid_x != UINT16_MAX) ? player->action_rt.channels[ch->ch_mid_x] : 0.0f;
    float my = (ch->ch_mid_y != UINT16_MAX) ? player->action_rt.channels[ch->ch_mid_y] : 0.0f;
    em_scene_point_t pose_mid = {ch->rest[1].x + mx, ch->rest[1].y + my};
    if (weight >= 1.0f) {
        *mid = pose_mid;
        *end = target;
    } else {
        mid->x += (pose_mid.x - mid->x) * weight;
        mid->y += (pose_mid.y - mid->y) * weight;
        end->x += (target.x - end->x) * weight;
        end->y += (target.y - end->y) * weight;
    }
}

static void project_leg_skin(const em_scene_point_t *rest_pts,
                             uint16_t count,
                             const em_scene_chain_t *ch,
                             em_scene_point_t hip,
                             em_scene_point_t knee,
                             em_scene_point_t ankle,
                             float weight,
                             em_scene_point_t *pts)
{
    const em_scene_point_t offsets[3] = {
        {hip.x - ch->rest[0].x, hip.y - ch->rest[0].y},
        {knee.x - ch->rest[1].x, knee.y - ch->rest[1].y},
        {ankle.x - ch->rest[2].x, ankle.y - ch->rest[2].y},
    };
    for (uint16_t i = 0; i < count; i++) {
        em_scene_point_t rest = rest_pts[i];
        unsigned seg = rest.y < ch->rest[1].y ? 0U : 1U;
        float y0 = ch->rest[seg].y;
        float span = fmaxf(0.001f, ch->rest[seg + 1U].y - y0);
        float t = clampf((rest.y - y0) / span, 0.0f, 1.0f);
        em_scene_point_t a = offsets[seg];
        em_scene_point_t b = offsets[seg + 1U];
        em_scene_point_t projected = {
            rest.x + a.x + (b.x - a.x) * t,
            rest.y + a.y + (b.y - a.y) * t,
        };
        if (weight >= 1.0f) {
            pts[i] = projected;
        } else {
            pts[i].x += (projected.x - pts[i].x) * weight;
            pts[i].y += (projected.y - pts[i].y) * weight;
        }
    }
}

static void pose_shoe(const em_scene_chain_t *ch,
                      const em_scene_point_t *rest_pts,
                      uint16_t count,
                      em_scene_point_t end,
                      float roll,
                      em_scene_point_t *pts)
{
    float span = ch->shoe_sole_y - ch->shoe_sock_y;
    if (span <= 1e-4f) {
        return;
    }
    em_scene_point_t rest_end = ch->rest[2];
    float c = (roll != 0.0f) ? cosf(roll) : 1.0f;
    float s = (roll != 0.0f) ? sinf(roll) : 0.0f;
    for (uint16_t i = 0; i < count; i++) {
        em_scene_point_t rest = rest_pts[i];
        float w = smooth01((rest.y - ch->shoe_sock_y) / span);
        em_scene_point_t target = {rest.x + end.x - rest_end.x, rest.y + end.y - rest_end.y};
        if (roll != 0.0f) {
            float dx = rest.x - rest_end.x;
            float dy = rest.y - rest_end.y;
            target = (em_scene_point_t){end.x + c * dx - s * dy, end.y + s * dx + c * dy};
        }
        pts[i].x += (target.x - pts[i].x) * w;
        pts[i].y += (target.y - pts[i].y) * w;
    }
}

static void project_leg_with_rigid_shoe(const em_scene_chain_t *ch,
                                        const em_scene_point_t *rest_pts, uint16_t count,
                                        em_scene_point_t hip, em_scene_point_t knee,
                                        em_scene_point_t ankle, float roll, em_scene_point_t *points)
{
    const float rest_hip = ch->rest[0].y;
    const float rest_knee = ch->rest[1].y;
    const float rest_shoe = ch->shoe_sock_y;
    const float ankle_dx = ankle.x - ch->rest[2].x;
    const float shoe_y = fmaxf(hip.y + 3.0f, rest_shoe + ankle.y - ch->rest[2].y);
    const float knee_y = clampf(knee.y, hip.y + 0.18f * (shoe_y - hip.y),
                                shoe_y - 0.18f * (shoe_y - hip.y));
    const float shift_x[] = {hip.x - ch->rest[0].x, knee.x - ch->rest[1].x, ankle_dx};
    const float shift_y[] = {hip.y - rest_hip, knee_y - rest_knee, shoe_y - rest_shoe};
    const float shoe_span = ch->shoe_sole_y - rest_shoe;
    const bool rotate_shoe = roll != 0.0f && shoe_span > 1e-4f;
    const float c = rotate_shoe ? cosf(roll) - 1.0f : 0.0f;
    const float s = rotate_shoe ? sinf(roll) : 0.0f;
    for (uint16_t i = 0; i < count; ++i) {
        em_scene_point_t p = rest_pts[i];
        unsigned section = p.y < rest_knee ? 0U : 1U;
        float start = section == 0U ? rest_hip : rest_knee;
        float end = section == 0U ? rest_knee : rest_shoe;
        float t = clampf((p.y - start) / fmaxf(end - start, 0.001f), 0.0f, 1.0f);
        points[i].x = p.x + shift_x[section] + t * (shift_x[section + 1U] - shift_x[section]);
        points[i].y = p.y + shift_y[section] + t * (shift_y[section + 1U] - shift_y[section]);
        if (rotate_shoe && p.y > rest_shoe) {
            // The ankle stays attached after the leg projection is clamped.
            const float w = smooth01((p.y - rest_shoe) / shoe_span);
            const float x = p.x - ch->rest[2].x;
            const float y = p.y - ch->rest[2].y;
            points[i].x += w * (c * x - s * y);
            points[i].y += w * (s * x + c * y);
        }
    }
}

/* Map the bone endpoints exactly while preserving sleeve width across the bone. */
static void place_sleeve(em_scene_player_t *player, uint16_t layer,
                         em_scene_point_t a, em_scene_point_t b,
                         em_scene_point_t start, em_scene_point_t end)
{
    const em_scene_part_t *part = &player->asset->parts[layer];
    float ax = b.x - a.x, ay = b.y - a.y;
    float dx = end.x - start.x, dy = end.y - start.y;
    float length = fmaxf(hypotf(ax, ay), 0.001f);
    float posed = hypotf(dx, dy);
    ax /= length;
    ay /= length;
    float ux = posed > 0.001f ? dx / posed : ax;
    float uy = posed > 0.001f ? dy / posed : ay;
    float stretch = fmaxf(posed / length, 0.60f);
    for (uint16_t j = 0; j < part->point_count; ++j) {
        unsigned i = part->point_offset + j;
        float x = player->asset->rest_points[i].x - a.x;
        float y = player->asset->rest_points[i].y - a.y;
        float along = (x * ax + y * ay) * stretch;
        float across = y * ax - x * ay;
        player->scratch_pts[i] = (em_scene_point_t){
            start.x + along * ux - across * uy, start.y + along * uy + across * ux
        };
    }
}

static void place_hand_layer(em_scene_player_t *player, uint16_t chain_idx,
                             uint16_t layer, em_scene_point_t elbow, em_scene_point_t wrist)
{
    const em_scene_asset_t *asset = player->asset;
    const em_scene_chain_t *ch = &asset->chains[chain_idx];
    const em_scene_part_t *part = &asset->parts[layer];
    float ax = ch->rest[2].x - ch->rest[1].x, ay = ch->rest[2].y - ch->rest[1].y;
    float bx = wrist.x - elbow.x, by = wrist.y - elbow.y;
    float norm = hypotf(ax, ay) * hypotf(bx, by);
    float c = norm > 1e-5f ? (ax * bx + ay * by) / norm : 1.0f;
    float s = norm > 1e-5f ? (ax * by - ay * bx) / norm : 0.0f;
    if (player->chain_held) {
        const em_scene_chain_held_t *hl = &player->chain_held[chain_idx];
        if (hl->ch_wrist_roll != UINT16_MAX) {
            float angle = player->action_rt.channels[hl->ch_wrist_roll];
            float ca = cosf(angle), sa = sinf(angle);
            float orig_c = c;
            c = c * ca - s * sa;
            s = orig_c * sa + s * ca;
        }
        if (hl->ch_wrist_scale != UINT16_MAX) {
            const float scale = clampf(player->action_rt.channels[hl->ch_wrist_scale], 0.5f, 1.75f);
            c *= scale;
            s *= scale;
        }
    }
    for (unsigned j = 0; j < part->point_count; ++j) {
        unsigned i = part->point_offset + j;
        float x = asset->rest_points[i].x - ch->rest[2].x;
        float y = asset->rest_points[i].y - ch->rest[2].y;
        player->scratch_pts[i] = (em_scene_point_t){wrist.x + c*x - s*y, wrist.y + s*x + c*y};
    }
}

static void place_hand(em_scene_player_t *player, uint16_t chain_idx,
                       em_scene_point_t elbow, em_scene_point_t wrist, bool fist)
{
    const em_scene_chain_t *ch = &player->asset->chains[chain_idx];
    const bool has_reach = player->chain_held &&
                           player->chain_held[chain_idx].ch_arm_reach != UINT16_MAX;
    if (fist && (has_reach || player->part_hidden[ch->hand_parts[1]] != 0U)) {
        fist = false;
    }
    player->part_visible[ch->hand_parts[!fist]] = 0;
    place_hand_layer(player, chain_idx, ch->hand_parts[fist], elbow, wrist);
}

static void place_reach_layer(em_scene_player_t *player, uint16_t layer,
                              em_scene_point_t rest_anchor, em_scene_point_t pose_anchor,
                              float angle, float scale)
{
    const em_scene_asset_t *asset = player->asset;
    const em_scene_part_t *part = &asset->parts[layer];
    const float c = cosf(angle) * scale;
    const float s = sinf(angle) * scale;
    for (unsigned j = 0; j < part->point_count; ++j) {
        unsigned i = part->point_offset + j;
        float x = asset->rest_points[i].x - rest_anchor.x;
        float y = asset->rest_points[i].y - rest_anchor.y;
        player->scratch_pts[i] = (em_scene_point_t){pose_anchor.x + c * x - s * y,
                                                    pose_anchor.y + s * x + c * y};
    }
}

static void place_reach_perspective(em_scene_player_t *player, uint16_t layer,
                                    em_scene_point_t rest_anchor, em_scene_point_t pose_anchor,
                                    float angle, float scale)
{
    const em_scene_asset_t *asset = player->asset;
    const em_scene_part_t *part = &asset->parts[layer];
    float max_d = 0.0f;
    for (unsigned j = 0; j < part->point_count; ++j) {
        const unsigned i = part->point_offset + j;
        const float d = hypotf(asset->rest_points[i].x - rest_anchor.x,
                               asset->rest_points[i].y - rest_anchor.y);
        if (d > max_d) {
            max_d = d;
        }
    }
    const float span = max_d > 1.0f ? (0.78f * max_d) : 1.0f;
    const float ca = cosf(angle);
    const float sa = sinf(angle);
    for (unsigned j = 0; j < part->point_count; ++j) {
        const unsigned i = part->point_offset + j;
        const float x = asset->rest_points[i].x - rest_anchor.x;
        const float y = asset->rest_points[i].y - rest_anchor.y;
        const float u = clampf(hypotf(x, y) / span, 0.0f, 1.0f);
        const float s_local = 1.0f + (scale - 1.0f) * (u * u * (3.0f - 2.0f * u));
        const float rx = (ca * x - sa * y) * s_local;
        const float ry = (sa * x + ca * y) * s_local;
        player->scratch_pts[i] = (em_scene_point_t){pose_anchor.x + rx, pose_anchor.y + ry};
    }
}

static em_scene_point_t part_rest_centroid(const em_scene_asset_t *asset, uint16_t part_idx)
{
    const em_scene_part_t *part = &asset->parts[part_idx];
    if (part->point_count == 0U) {
        return (em_scene_point_t){0.0f, 0.0f};
    }
    float sx = 0.0f, sy = 0.0f;
    for (uint16_t j = 0; j < part->point_count; ++j) {
        const em_scene_point_t pt = asset->rest_points[part->point_offset + j];
        sx += pt.x;
        sy += pt.y;
    }
    const float inv = 1.0f / (float)part->point_count;
    return (em_scene_point_t){sx * inv, sy * inv};
}

static void blend_released_prop(em_scene_player_t *player, uint16_t chain_idx)
{
    const em_scene_chain_t *ch = &player->asset->chains[chain_idx];
    if (!ch->held_part || !player->chain_held) {
        return;
    }
    const em_scene_chain_held_t *hl = &player->chain_held[chain_idx];
    if (hl->ch_release == UINT16_MAX) {
        return;
    }
    const float *channels = player->action_rt.channels;
    const float weight = clampf(channels[hl->ch_release], 0.0f, 1.0f);
    if (weight == 0.0f) {
        return;
    }
    const uint16_t pidx = ch->held_part - 1U;
    int side = -1;
    for (int s = 0; s < 2; ++s) {
        if (player->detached_props[s].part_idx == pidx) {
            side = s;
            break;
        }
    }
    const bool use_canonical = (side >= 0 && player->held_origin_valid[side] != 0U);
    const em_scene_point_t rest = use_canonical ? player->held_world_origin[side] : ch->rest[2];
    const em_scene_point_t local_c = use_canonical ? player->detached_props[side].local_center : ch->rest[2];
    const em_scene_point_t grip = use_canonical ? player->held_grip_offset[side] : (em_scene_point_t){0.0f, 0.0f};
    const float x = rest.x + (hl->ch_x != UINT16_MAX ? channels[hl->ch_x] : 0.0f);
    const float y = rest.y + (hl->ch_y != UINT16_MAX ? channels[hl->ch_y] : 0.0f);
    const float roll = (hl->ch_roll != UINT16_MAX) ? channels[hl->ch_roll] : 0.0f;
    const float squash = (hl->ch_squash != UINT16_MAX)
                             ? clampf(channels[hl->ch_squash], -0.5f, 0.5f) : 0.0f;
    const float c = cosf(roll);
    const float s = sinf(roll);
    const em_scene_part_t *part = &player->asset->parts[pidx];
    for (uint16_t j = 0; j < part->point_count; ++j) {
        const unsigned i = part->point_offset + j;
        const float dx = (player->asset->rest_points[i].x - local_c.x + grip.x) * (1.0f - squash);
        const float dy = (player->asset->rest_points[i].y - local_c.y + grip.y) * (1.0f + squash);
        em_scene_point_t *out = &player->scratch_pts[i];
        out->x += weight * (x + c * dx - s * dy - out->x);
        out->y += weight * (y + s * dx + c * dy - out->y);
    }
}

static void apply_standalone_detached_props(em_scene_player_t *player)
{
    const em_scene_asset_t *a = player->asset;
    const em_scene_mat_t ident = mat_identity();
    for (int s = 0; s < 2; ++s) {
        const em_scene_detached_prop_t *dp = &player->detached_props[s];
        if (dp->part_idx == UINT16_MAX || dp->handled_by_chain || dp->ch_release == UINT16_MAX) {
            continue;
        }
        const float *channels = player->action_rt.channels;
        const float weight = clampf(channels[dp->ch_release], 0.0f, 1.0f);
        if (weight <= 0.0f) {
            player->part_world_deformed[dp->part_idx] = 0U;
            continue;
        }
        const bool use_canonical = (player->held_origin_valid[s] != 0U);
        const em_scene_point_t origin = use_canonical ? player->held_world_origin[s] : dp->local_center;
        const em_scene_point_t grip = use_canonical ? player->held_grip_offset[s] : (em_scene_point_t){0.0f, 0.0f};
        const float tx = origin.x + (dp->ch_x != UINT16_MAX ? channels[dp->ch_x] : 0.0f);
        const float ty = origin.y + (dp->ch_y != UINT16_MAX ? channels[dp->ch_y] : 0.0f);
        const float roll = (dp->ch_roll != UINT16_MAX) ? channels[dp->ch_roll] : 0.0f;
        const float squash = (dp->ch_squash != UINT16_MAX)
                                 ? clampf(channels[dp->ch_squash], -0.5f, 0.5f) : 0.0f;
        const float c = cosf(roll);
        const float sn = sinf(roll);
        const int16_t ni = player->part_to_node[dp->part_idx];
        const em_scene_mat_t w = (ni >= 0) ? player->nodes[ni].world : ident;
        const em_scene_part_t *part = &a->parts[dp->part_idx];
        for (uint16_t j = 0; j < part->point_count; ++j) {
            const unsigned i = part->point_offset + j;
            const em_scene_point_t base = mat_apply(w, player->scratch_pts[i].x, player->scratch_pts[i].y);
            const float dx = (a->rest_points[i].x - dp->local_center.x + grip.x) * (1.0f - squash);
            const float dy = (a->rest_points[i].y - dp->local_center.y + grip.y) * (1.0f + squash);
            player->scratch_pts[i] = (em_scene_point_t){
                base.x + weight * (tx + c * dx - sn * dy - base.x),
                base.y + weight * (ty + sn * dx + c * dy - base.y),
            };
        }
        player->part_world_deformed[dp->part_idx] = 1U;
    }
}

static void place_shoe(em_scene_player_t *player, uint16_t layer,
                       em_scene_point_t rest_ankle, em_scene_point_t ankle, float roll)
{
    const em_scene_asset_t *asset = player->asset;
    const em_scene_part_t *part = &asset->parts[layer];
    const float c = (roll != 0.0f) ? cosf(roll) : 1.0f;
    const float s = (roll != 0.0f) ? sinf(roll) : 0.0f;
    for (uint16_t j = 0; j < part->point_count; ++j) {
        unsigned i = part->point_offset + j;
        float dx = asset->rest_points[i].x - rest_ankle.x;
        float dy = asset->rest_points[i].y - rest_ankle.y;
        player->scratch_pts[i] = (em_scene_point_t){
            ankle.x + c * dx - s * dy,
            ankle.y + s * dx + c * dy,
        };
    }
}

static void curl_hand(const em_scene_chain_t *ch,
                      const em_scene_point_t *rest_pts,
                      uint16_t count,
                      em_scene_point_t elbow,
                      em_scene_point_t wrist,
                      float amount,
                      em_scene_point_t *points)
{
    const em_scene_point_t rest_wrist = ch->rest[2];
    const float rest_dx = rest_wrist.x - ch->rest[1].x;
    const float rest_dy = rest_wrist.y - ch->rest[1].y;
    const float rest_length_sq = rest_dx * rest_dx + rest_dy * rest_dy;
    const float dx = wrist.x - elbow.x;
    const float dy = wrist.y - elbow.y;
    const float length = hypotf(dx, dy);
    if (rest_length_sq <= 1e-8f || length <= 1e-4f) return;
    const float rest_scale = 1.0f / (0.16f * rest_length_sq);
    const float ux = dx / length;
    const float uy = dy / length;
    /* Taper across the wrist so the sleeve and watch retain their proportions. */
    for (uint16_t i = 0; i < count; i++) {
        const float projection = (rest_pts[i].x - rest_wrist.x) * rest_dx
                               + (rest_pts[i].y - rest_wrist.y) * rest_dy;
        const float w = amount * smooth01(projection * rest_scale);
        const float px = points[i].x - wrist.x;
        const float py = points[i].y - wrist.y;
        const float along = px * ux + py * uy;
        const float across = py * ux - px * uy;
        points[i].x -= w * (0.53f * along * ux - 0.15f * across * uy);
        points[i].y -= w * (0.53f * along * uy + 0.15f * across * ux);
    }
}

static bool validate_and_sort_nodes(const em_scene_asset_t *asset, uint16_t *order_out)
{
    uint16_t n = asset->node_count;
    if (n == 0U || n > EM_SCENE_MAX_NODES) {
        return false;
    }
    uint8_t state[EM_SCENE_MAX_NODES] = {0}; /* 0=unvisited, 1=placed */
    uint16_t placed = 0;

    while (placed < n) {
        bool progress = false;
        for (uint16_t i = 0; i < n; i++) {
            if (state[i]) {
                continue;
            }
            int16_t p = asset->nodes[i].parent;
            if (p >= (int16_t)n || p == (int16_t)i) {
                return false;
            }
            if (p < 0 || state[p]) {
                order_out[placed++] = i;
                state[i] = 1;
                progress = true;
            }
        }
        if (!progress) {
            return false; /* cycle in parent chain */
        }
    }
    return true;
}

static em_motion_segment_kind_t map_part_kind(uint8_t kind)
{
    switch (kind) {
    case EM_SCENE_PART_FILL:
        return EM_MOTION_SEG_BEZIER_FILL;
    case EM_SCENE_PART_LOOP:
        return EM_MOTION_SEG_BEZIER_LOOP;
    case EM_SCENE_PART_MESH_GRID:
        return EM_MOTION_SEG_MESH_GRID;
    case EM_SCENE_PART_STRIP:
    default:
        return EM_MOTION_SEG_BEZIER_STRIP;
    }
}

/* The visible sclera outline supplies each column's original opening, and the
 * upper-eyelid texture supplies each column's resting lash centerline so outer
 * lash wings bend smoothly with the eyelid instead of freezing at corner y. */
static esp_err_t init_eye_aperture(em_scene_clip_state_t *clip, const em_scene_asset_t *asset,
                                   const em_scene_part_t *part, const em_scene_part_t *lid_part,
                                   uint8_t side)
{
    if (!asset->resources || part->texture_idx == 0U ||
        part->texture_idx > asset->resource_count || part->point_count < 4U) {
        return ESP_ERR_INVALID_ARG;
    }
    const em_image_dsc_t *image = asset->resources[part->texture_idx - 1U].image;
    if (!image || !image->data || image->header.cf != EM_COLOR_FORMAT_RGB565A8 ||
        image->header.w < 2U || image->header.h < 2U ||
        image->header.stride != 2U * image->header.w) {
        return ESP_ERR_INVALID_ARG;
    }
    const unsigned width = image->header.w;
    const unsigned height = image->header.h;
    const size_t pixels = (size_t)width * height;
    if (image->data_size < 3U * pixels) {
        return ESP_ERR_INVALID_ARG;
    }
    const em_scene_point_t *points = asset->rest_points + part->point_offset;
    const em_scene_point_t bottom_right = points[part->point_count - 1U];
    const float dx = (bottom_right.x - points[0].x) / (float)(width - 1U);
    const float dy = (bottom_right.y - points[0].y) / (float)(height - 1U);
    if (!(dx > 0.0f && dy > 0.0f)) {
        return ESP_ERR_INVALID_ARG;
    }
    em_scene_eye_column_t *columns = calloc(width, sizeof(*columns));
    if (!columns) {
        return ESP_ERR_NO_MEM;
    }
    clip->eye_columns = columns;
    const uint8_t *alpha = image->data + 2U * pixels;
    unsigned first = width;
    unsigned last = 0;
    for (unsigned x = 0; x < width; ++x) {
        unsigned top = 0;
        unsigned bottom = height - 1U;
        while (top < height && alpha[(size_t)top * width + x] < 128U) {
            ++top;
        }
        while (bottom > top && alpha[(size_t)bottom * width + x] < 128U) {
            --bottom;
        }
        columns[x].upper_y = points[0].y + top * dy;
        columns[x].lower_y = points[0].y + bottom * dy;
        if (top < height) {
            if (first == width) first = x;
            last = x;
        }
    }
    if (first >= last) {
        return ESP_ERR_INVALID_ARG;
    }
    /* Fill any sparse empty interior columns smoothly without clobbering corner upper_y. */
    for (unsigned x = first + 1U; x < last; ++x) {
        if (columns[x].upper_y > columns[x].lower_y) {
            columns[x].upper_y = columns[x - 1U].upper_y;
            columns[x].lower_y = columns[x - 1U].lower_y;
        }
    }
    for (unsigned x = 0; x < first; ++x) {
        columns[x].upper_y = columns[first].upper_y;
        columns[x].lower_y = columns[first].lower_y;
    }
    for (unsigned x = last + 1U; x < width; ++x) {
        columns[x].upper_y = columns[last].upper_y;
        columns[x].lower_y = columns[last].lower_y;
    }

    /* Sample resting lash centerline directly from lid_part texture when available. */
    unsigned lid_first = first;
    unsigned lid_last = last;
    bool have_lid = false;
    const em_image_dsc_t *lid_img = NULL;
    if (lid_part && lid_part->texture_idx > 0U && lid_part->texture_idx <= asset->resource_count &&
        lid_part->point_count >= 4U) {
        const em_image_dsc_t *cand = asset->resources[lid_part->texture_idx - 1U].image;
        if (cand && cand->data && cand->header.cf == EM_COLOR_FORMAT_RGB565A8 &&
            cand->header.w >= 2U && cand->header.h >= 2U &&
            cand->header.stride == 2U * cand->header.w &&
            cand->data_size >= 3U * (size_t)cand->header.w * (size_t)cand->header.h) {
            lid_img = cand;
        }
    }
    if (lid_img) {
        const unsigned lw = lid_img->header.w;
        const unsigned lh = lid_img->header.h;
        const uint8_t *lalpha = lid_img->data + 2U * (size_t)lw * (size_t)lh;
        const em_scene_point_t *lpts = asset->rest_points + lid_part->point_offset;
        const em_scene_point_t lbr = lpts[lid_part->point_count - 1U];
        const float lspan_x = lbr.x - lpts[0].x;
        const float ldy = (lbr.y - lpts[0].y) / (float)(lh - 1U);
        if (lspan_x > 1e-3f && ldy > 0.0f) {
            unsigned valid_first = width;
            unsigned valid_last = 0;
            for (unsigned x = 0; x < width; ++x) {
                const float x_local = points[0].x + (float)x * dx;
                const float u = (x_local - lpts[0].x) / lspan_x * (float)(lw - 1U);
                if (u < -0.5f || u > (float)(lw - 1U) + 0.5f) {
                    columns[x].lid_y = NAN;
                    continue;
                }
                const unsigned lx = (unsigned)clampf(floorf(u + 0.5f), 0.0f, (float)(lw - 1U));
                float sum_w = 0.0f;
                float sum_y = 0.0f;
                for (unsigned y = 0; y < lh; ++y) {
                    const uint8_t a = lalpha[(size_t)y * lw + lx];
                    if (a >= 48U) {
                        sum_w += (float)a;
                        sum_y += (float)a * (lpts[0].y + (float)y * ldy);
                    }
                }
                if (sum_w > 0.0f) {
                    columns[x].lid_y = sum_y / sum_w;
                    if (valid_first == width) valid_first = x;
                    valid_last = x;
                } else {
                    columns[x].lid_y = NAN;
                }
            }
            if (valid_first < valid_last) {
                have_lid = true;
                if (valid_first < lid_first) lid_first = valid_first;
                if (valid_last > lid_last) lid_last = valid_last;
                /* Fill any sparse missing columns from nearest valid lid column. */
                for (unsigned x = 0; x < valid_first; ++x) {
                    columns[x].lid_y = columns[valid_first].lid_y;
                }
                for (unsigned x = valid_first + 1U; x <= valid_last; ++x) {
                    if (!isfinite(columns[x].lid_y)) {
                        columns[x].lid_y = columns[x - 1U].lid_y;
                    }
                }
                for (unsigned x = valid_last + 1U; x < width; ++x) {
                    columns[x].lid_y = columns[valid_last].lid_y;
                }
            }
        }
    }
    if (!have_lid) {
        for (unsigned x = 0; x < width; ++x) {
            columns[x].lid_y = columns[x].upper_y;
        }
    }

    const unsigned span = last - first;
    const unsigned edge_pad = span >= 16U ? span / 14U : 0U;
    const unsigned l_ref = first + edge_pad;
    const unsigned r_ref = last - edge_pad;
    const float left_y = (columns[l_ref].upper_y + columns[l_ref].lower_y) * 0.5f;
    const float right_y = (columns[r_ref].upper_y + columns[r_ref].lower_y) * 0.5f;
    const float eye_h = bottom_right.y - points[0].y;
    const unsigned lid_span = lid_last > lid_first ? (lid_last - lid_first) : 1U;
    for (unsigned x = 0; x < width; ++x) {
        const float t = clampf((float)((int)x - (int)lid_first) / (float)lid_span, 0.0f, 1.0f);
        const float chord = left_y + (right_y - left_y) * t;
        const float arch = sinf(3.14159265f * t);
        columns[x].closed_y = chord + (0.14f * arch + 0.05f) * eye_h;
        columns[x].happy_y = chord + (-0.24f * arch + 0.08f) * eye_h;
    }
    clip->eye_side = side;
    clip->eye_first_column = (uint16_t)first;
    clip->eye_column_count = (uint16_t)(last + 1U);
    clip->lid_first_column = (uint16_t)lid_first;
    clip->lid_column_count = (uint16_t)(lid_last + 1U);
    clip->eye_x0 = points[0].x;
    clip->eye_inv_dx = 1.0f / dx;
    clip->eye_xmin = points[0].x + (float)first * dx;
    clip->eye_xmax = points[0].x + (float)last * dx;
    clip->eye_ymin = points[0].y;
    clip->eye_ymax = bottom_right.y;
    return ESP_OK;
}

esp_err_t em_scene_player_init(em_scene_player_t *player,
                               em_disp_t *disp,
                               const em_scene_asset_t *asset)
{
    em_scene_player_config_t cfg = em_scene_player_config_default();
    return em_scene_player_init_with_config(player, disp, asset, &cfg);
}

esp_err_t em_scene_player_init_with_view_limit(em_scene_player_t *player,
                                               em_disp_t *disp,
                                               const em_scene_asset_t *asset,
                                               float max_view_scale)
{
    if (!isfinite(max_view_scale) || max_view_scale < 2.0f || max_view_scale > EM_SCENE_MAX_VIEW_SCALE) {
        return ESP_ERR_INVALID_ARG;
    }
    em_scene_player_config_t cfg = em_scene_player_config_default();
    cfg.max_view_scale = max_view_scale;
    return em_scene_player_init_with_config(player, disp, asset, &cfg);
}

esp_err_t em_scene_player_init_with_config(em_scene_player_t *player,
                                           em_disp_t *disp,
                                           const em_scene_asset_t *asset,
                                           const em_scene_player_config_t *config)
{
    const em_scene_player_config_t resolved = config ? *config : em_scene_player_config_default();
    const float max_view_scale = (resolved.max_view_scale == 0.0f) ? 2.0f : resolved.max_view_scale;
    if (!player || !disp || !asset || asset->schema_version != EM_SCENE_ASSET_SCHEMA_VERSION ||
        !isfinite(max_view_scale) || max_view_scale < 2.0f || max_view_scale > EM_SCENE_MAX_VIEW_SCALE) {
        return ESP_ERR_INVALID_ARG;
    }
    if (asset->part_count == 0U || asset->part_count > EM_MOTION_PLAYER_MAX_SEGMENTS ||
        asset->point_count == 0U || asset->point_count > EM_MOTION_SCENE_MAX_POINTS ||
        asset->node_count == 0U || asset->node_count > EM_SCENE_MAX_NODES ||
        asset->filter_count > EM_SCENE_MAX_FILTERS ||
        !asset->parts || !asset->rest_points || !asset->nodes || !asset->actions) {
        return ESP_ERR_INVALID_ARG;
    }

    uint16_t eval_order[EM_SCENE_MAX_NODES];
    if (!validate_and_sort_nodes(asset, eval_order) || !validate_ik_bindings(asset) ||
        !em_scene_presentation_valid(asset)) {
        return ESP_ERR_INVALID_ARG;
    }

    memset(player, 0, sizeof(*player));
    player->asset = asset;
    player->disp = disp;
    player->max_view_scale = max_view_scale;
    memcpy(player->eval_order, eval_order, sizeof(eval_order));
    for (uint16_t i = 0; i < EM_SCENE_MAX_NODES; i++) {
        player->node_clip_slot[i] = -1;
    }

    if (em_action_runtime_init(&player->action_rt, asset->actions, NULL, NULL) != ESP_OK) {
        em_scene_player_deinit(player);
        return ESP_ERR_INVALID_ARG;
    }
    /* Anchor monotonic action clock at 0 us. */
    (void)em_action_advance_us(&player->action_rt, 0);

    player->joint_names = calloc(asset->point_count, sizeof(char *));
    player->rest_coords_i16 = calloc((size_t)asset->point_count * 2U, sizeof(int16_t));
    player->segments = calloc(asset->part_count, sizeof(em_motion_segment_t));
    player->scratch_pts = calloc(asset->point_count, sizeof(em_scene_point_t));
    player->commit_q8 = calloc(asset->point_count, sizeof(em_mesh_img_point_q8_t));
    player->part_to_node = calloc(asset->part_count, sizeof(int16_t));
    player->part_world_deformed = calloc(asset->part_count, sizeof(uint8_t));
    player->part_visible = calloc(asset->part_count, sizeof(uint8_t));
    player->part_hidden = calloc(asset->part_count, sizeof(uint8_t));
    player->draw_order = calloc(asset->part_count, sizeof(uint16_t));
    player->chain_skins = asset->chain_count ? calloc(asset->chain_count, sizeof(em_scene_chain_skin_t)) : NULL;
    player->chain_held = asset->chain_count ? calloc(asset->chain_count, sizeof(em_scene_chain_held_t)) : NULL;
    if (!player->joint_names || !player->rest_coords_i16 || !player->segments ||
        !player->scratch_pts || !player->commit_q8 || !player->part_to_node ||
        !player->part_world_deformed || !player->part_visible ||
        !player->part_hidden || !player->draw_order ||
        (asset->chain_count && (!player->chain_skins || !player->chain_held))) {
        em_scene_player_deinit(player);
        return ESP_ERR_NO_MEM;
    }
    for (uint16_t ci = 0; ci < asset->chain_count; ci++) {
        player->chain_held[ci] = (em_scene_chain_held_t){
            .ch_release = UINT16_MAX,
            .ch_x = UINT16_MAX,
            .ch_y = UINT16_MAX,
            .ch_roll = UINT16_MAX,
            .ch_squash = UINT16_MAX,
            .ch_wrist_roll = UINT16_MAX,
            .ch_wrist_scale = UINT16_MAX,
            .ch_arm_reach = UINT16_MAX,
        };
    }

    for (uint16_t i = 0; i < asset->part_count; i++) {
        player->part_to_node[i] = -1;
        player->part_visible[i] = 1U;
        player->draw_order[i] = i;
    }

    for (uint16_t i = 0; i < asset->point_count; i++) {
        player->joint_names[i] = "pt";
        player->rest_coords_i16[i * 2U] = (int16_t)lroundf(asset->rest_points[i].x);
        player->rest_coords_i16[i * 2U + 1U] = (int16_t)lroundf(asset->rest_points[i].y);
    }

    for (uint16_t i = 0; i < asset->part_count; i++) {
        const em_scene_part_t *sp = &asset->parts[i];
        if ((uint32_t)sp->point_offset + (uint32_t)sp->point_count > asset->point_count) {
            em_scene_player_deinit(player);
            return ESP_ERR_INVALID_ARG;
        }
        player->segments[i] = (em_motion_segment_t){
            .kind = map_part_kind(sp->kind),
            .joint_a = sp->point_offset,
            .joint_count = sp->point_count,
            .color_idx = sp->color_idx,
            .opacity = sp->opacity,
            .stroke_width = sp->stroke_width,
            .resource_idx = sp->texture_idx,
            .mesh_cols = sp->mesh_cols,
            .mesh_rows = sp->mesh_rows,
        };
    }

    /* Map nodes -> parts & allocate ROI clip buffers declared by clip nodes. */
    for (uint16_t ni = 0; ni < asset->node_count; ni++) {
        const em_scene_node_t *nd = &asset->nodes[ni];
        if (nd->part_idx >= (int16_t)asset->part_count) {
            em_scene_player_deinit(player);
            return ESP_ERR_INVALID_ARG;
        }
        if (nd->part_idx >= 0) {
            player->part_to_node[nd->part_idx] = (int16_t)ni;
        }
        if (nd->mask_w > 0U && nd->mask_h > 0U) {
            int eye_side = -1;
            if (asset->face) {
                for (int s = 0; s < 2; ++s) {
                    if (asset->face->eyes[s].eyelid_part && asset->face->eyes[s].eye_node_idx == (int16_t)ni) {
                        eye_side = s;
                    }
                }
            }
            if (nd->part_idx < 0 || (!asset->parts[nd->part_idx].is_ellipse && eye_side < 0) ||
                player->clip_count >= EM_SCENE_MAX_CLIPS) {
                em_scene_player_deinit(player);
                return ESP_ERR_INVALID_ARG;
            }
            uint8_t slot = player->clip_count++;
            em_scene_clip_state_t *cs = &player->clips[slot];
            cs->node_idx = (int16_t)ni;
            if (eye_side >= 0) {
                const uint16_t lid_part_1b = asset->face ? asset->face->eyes[eye_side].eyelid_part : 0U;
                const em_scene_part_t *lid_part = (lid_part_1b > 0U && lid_part_1b <= asset->part_count)
                                                  ? &asset->parts[lid_part_1b - 1U]
                                                  : NULL;
                esp_err_t err = init_eye_aperture(cs, asset, &asset->parts[nd->part_idx], lid_part, (uint8_t)eye_side);
                if (err != ESP_OK) {
                    em_scene_player_deinit(player);
                    return err;
                }
            }
            const float max_w = ceilf((float)nd->mask_w * max_view_scale);
            const float max_h = ceilf((float)nd->mask_h * max_view_scale);
            if (max_w > UINT16_MAX || max_h > UINT16_MAX) {
                em_scene_player_deinit(player);
                return ESP_ERR_INVALID_ARG;
            }
            cs->max_w = (uint16_t)max_w;
            cs->max_h = (uint16_t)max_h;
            cs->max_pixels = (size_t)cs->max_w * (size_t)cs->max_h;
            cs->coverage = calloc(cs->max_pixels, 1U);
            cs->workspace = calloc(cs->max_pixels, sizeof(uint16_t));
            if (!cs->coverage || !cs->workspace) {
                em_scene_player_deinit(player);
                return ESP_ERR_NO_MEM;
            }
            for (size_t k = 0; k < sizeof(cs->cache_key) / sizeof(cs->cache_key[0]); k++) {
                cs->cache_key[k] = INT32_MIN;
            }
            cs->clip = (em_mesh_img_clip_t){
                .coverage = cs->coverage,
                .coverage_bytes = cs->max_pixels,
                .width = nd->mask_w,
                .height = nd->mask_h,
                .stride = nd->mask_w,
                .workspace = cs->workspace,
                .workspace_pixels = cs->max_pixels,
            };
            player->node_clip_slot[ni] = (int8_t)slot;
        }
        if (nd->clip_node_idx >= (int16_t)asset->node_count) {
            em_scene_player_deinit(player);
            return ESP_ERR_INVALID_ARG;
        }
    }

    for (uint16_t ni = 0; ni < asset->node_count; ni++) {
        int16_t cnode = asset->nodes[ni].clip_node_idx;
        if (cnode >= 0 && player->node_clip_slot[cnode] < 0) {
            em_scene_player_deinit(player);
            return ESP_ERR_INVALID_ARG;
        }
    }

    if (asset->deformer_count > 0U && !asset->deformers) {
        em_scene_player_deinit(player);
        return ESP_ERR_INVALID_ARG;
    }
    for (uint16_t di = 0; di < asset->deformer_count; di++) {
        const em_scene_deformer_t *df = &asset->deformers[di];
        if (df->kind > EM_SCENE_DEFORM_BAND_SHIFT ||
            df->node_idx >= asset->node_count ||
            df->channel_idx >= asset->actions->channel_count) {
            em_scene_player_deinit(player);
            return ESP_ERR_INVALID_ARG;
        }
        int16_t pidx = asset->nodes[df->node_idx].part_idx;
        if (pidx < 0) {
            em_scene_player_deinit(player);
            return ESP_ERR_INVALID_ARG;
        }
        if (df->kind == EM_SCENE_DEFORM_MORPH) {
            const em_scene_part_t *part = &asset->parts[pidx];
            if (!asset->morph_deltas ||
                df->morph_count == 0U ||
                df->morph_count > part->point_count ||
                (uint32_t)df->morph_offset + (uint32_t)df->morph_count > asset->morph_delta_count ||
                !isfinite(df->morph_scale)) {
                em_scene_player_deinit(player);
                return ESP_ERR_INVALID_ARG;
            }
        } else if (df->kind == EM_SCENE_DEFORM_BAND_SHIFT) {
            if (!isfinite(df->disp_x) || !isfinite(df->disp_y) || df->disp_x >= 0.9999f) {
                em_scene_player_deinit(player);
                return ESP_ERR_INVALID_ARG;
            }
            player->part_world_deformed[pidx] = 1U;
        }
    }

    if (asset->spring_count > EM_SCENE_MAX_SPRINGS ||
        (asset->spring_count > 0U && !asset->springs)) {
        em_scene_player_deinit(player);
        return ESP_ERR_INVALID_ARG;
    }
    for (uint16_t si = 0; si < asset->spring_count; si++) {
        const em_scene_spring_t *sp = &asset->springs[si];
        if (sp->out_channel_idx >= asset->actions->channel_count ||
            !isfinite(sp->omega) || sp->omega <= 0.0f ||
            !isfinite(sp->zeta) || sp->zeta < 0.0f ||
            !isfinite(sp->osc_amp) || !isfinite(sp->osc_freq) ||
            sp->term_count > EM_SCENE_SPRING_MAX_TERMS) {
            em_scene_player_deinit(player);
            return ESP_ERR_INVALID_ARG;
        }
        for (uint8_t ti = 0; ti < sp->term_count; ti++) {
            if (sp->terms[ti].channel_idx >= asset->actions->channel_count ||
                !isfinite(sp->terms[ti].weight)) {
                em_scene_player_deinit(player);
                return ESP_ERR_INVALID_ARG;
            }
        }
    }

    if (asset->chain_count > 0U && !asset->chains) {
        em_scene_player_deinit(player);
        return ESP_ERR_INVALID_ARG;
    }
    for (uint16_t ci = 0; ci < asset->chain_count; ci++) {
        const em_scene_chain_t *ch = &asset->chains[ci];
        if (ch->kind > EM_SCENE_CHAIN_SPRING ||
            ch->node_idx >= asset->node_count ||
            ch->parent_node_idx < -1 || ch->parent_node_idx >= (int16_t)asset->node_count ||
            ch->aux_node_idx < -1 || ch->aux_node_idx >= (int16_t)asset->node_count ||
            !point_finite(ch->rest[0]) || !point_finite(ch->rest[1]) || !point_finite(ch->rest[2])) {
            em_scene_player_deinit(player);
            return ESP_ERR_INVALID_ARG;
        }
        int16_t pidx = asset->nodes[ch->node_idx].part_idx;
        if (pidx < 0 || player->part_world_deformed[pidx]) {
            em_scene_player_deinit(player);
            return ESP_ERR_INVALID_ARG;
        }
        float l1 = hypotf(ch->rest[1].x - ch->rest[0].x, ch->rest[1].y - ch->rest[0].y);
        float l2 = hypotf(ch->rest[2].x - ch->rest[1].x, ch->rest[2].y - ch->rest[1].y);
        if (l1 <= 1e-4f || l2 <= 1e-4f) {
            em_scene_player_deinit(player);
            return ESP_ERR_INVALID_ARG;
        }
        uint16_t ch_ids[6] = {
            ch->ch_tgt_x, ch->ch_tgt_y, ch->ch_raise,
            ch->ch_swing, ch->ch_shoe_level, ch->ch_spring,
        };
        for (size_t k = 0; k < 6U; k++) {
            if (ch_ids[k] != UINT16_MAX && ch_ids[k] >= asset->actions->channel_count) {
                em_scene_player_deinit(player);
                return ESP_ERR_INVALID_ARG;
            }
        }
        if (ch->has_limb_pose) {
            if ((ch->ch_limb_pose != UINT16_MAX && ch->ch_limb_pose >= asset->actions->channel_count) ||
                (ch->ch_mid_x != UINT16_MAX && ch->ch_mid_x >= asset->actions->channel_count) ||
                (ch->ch_mid_y != UINT16_MAX && ch->ch_mid_y >= asset->actions->channel_count)) {
                em_scene_player_deinit(player);
                return ESP_ERR_INVALID_ARG;
            }
        }
        if (ch->has_shoe_roll &&
            ch->ch_shoe_roll != UINT16_MAX && ch->ch_shoe_roll >= asset->actions->channel_count) {
            em_scene_player_deinit(player);
            return ESP_ERR_INVALID_ARG;
        }
        if (ch->has_hand_curl && ch->ch_hand_curl >= asset->actions->channel_count) {
            em_scene_player_deinit(player);
            return ESP_ERR_INVALID_ARG;
        }
        const em_scene_part_t *part = &asset->parts[pidx];
        if (ch->upper_part) {
            unsigned upper = ch->upper_part - 1U;
            if (ch->kind != EM_SCENE_CHAIN_IK2 || upper >= asset->part_count ||
                upper == (unsigned)pidx || player->part_world_deformed[upper]) {
                em_scene_player_deinit(player);
                return ESP_ERR_INVALID_ARG;
            }
            player->part_world_deformed[upper] = 1U;
        }
        if (ch->has_hand_parts) {
            if (ch->is_leg) {
                uint16_t shoe = ch->hand_parts[0];
                if (ch->kind != EM_SCENE_CHAIN_IK2 || shoe >= asset->part_count ||
                    shoe == pidx || player->part_world_deformed[shoe]) {
                    em_scene_player_deinit(player);
                    return ESP_ERR_INVALID_ARG;
                }
                player->part_world_deformed[shoe] = 1U;
            } else {
                for (unsigned k = 0; k < 2; ++k) {
                    uint16_t hand = ch->hand_parts[k];
                    if (!ch->has_hand_curl || ch->kind != EM_SCENE_CHAIN_IK2 ||
                        hand >= asset->part_count || hand == pidx || player->part_world_deformed[hand]) {
                        em_scene_player_deinit(player);
                        return ESP_ERR_INVALID_ARG;
                    }
                    player->part_world_deformed[hand] = 1U;
                }
            }
        }
        if (ch->kind == EM_SCENE_CHAIN_IK2 && !ch->is_leg) {
            const bool is_left = ch->side < 0;
            int idx = em_scene_player_find_channel(asset, is_left ? "wrist_l_roll" : "wrist_r_roll");
            player->chain_held[ci].ch_wrist_roll = idx >= 0 ? (uint16_t)idx : UINT16_MAX;
            idx = em_scene_player_find_channel(asset, is_left ? "wrist_l_scale" : "wrist_r_scale");
            player->chain_held[ci].ch_wrist_scale = idx >= 0 ? (uint16_t)idx : UINT16_MAX;
            idx = em_scene_player_find_channel(asset, is_left ? "arm_l_reach" : "arm_r_reach");
            player->chain_held[ci].ch_arm_reach = idx >= 0 ? (uint16_t)idx : UINT16_MAX;
        }
        if (ch->held_part) {
            unsigned held = ch->held_part - 1U;
            if (ch->kind != EM_SCENE_CHAIN_IK2 || ch->is_leg || held >= asset->part_count ||
                held == (unsigned)pidx || player->part_world_deformed[held]) {
                em_scene_player_deinit(player);
                return ESP_ERR_INVALID_ARG;
            }
            player->part_world_deformed[held] = 1U;
            const bool is_left = ch->side < 0;
            static const char *const held_l_names[5] = {
                "held_l_release", "held_l_x", "held_l_y", "held_l_roll", "held_l_squash",
            };
            static const char *const held_r_names[5] = {
                "held_r_release", "held_r_x", "held_r_y", "held_r_roll", "held_r_squash",
            };
            const char *const *names = is_left ? held_l_names : held_r_names;
            uint16_t *dst[5] = {
                &player->chain_held[ci].ch_release,
                &player->chain_held[ci].ch_x,
                &player->chain_held[ci].ch_y,
                &player->chain_held[ci].ch_roll,
                &player->chain_held[ci].ch_squash,
            };
            for (int hk = 0; hk < 5; ++hk) {
                int idx = em_scene_player_find_channel(asset, names[hk]);
                *dst[hk] = idx >= 0 ? (uint16_t)idx : UINT16_MAX;
            }
        }
        if (ch->upper_part) {
            player->part_world_deformed[pidx] = 1U;
            continue;
        }
        player->chain_skins[ci].binds = calloc(part->point_count, sizeof(em_scene_skin_bind_t));
        if (!player->chain_skins[ci].binds) {
            em_scene_player_deinit(player);
            return ESP_ERR_NO_MEM;
        }
        build_chain_skin(&player->chain_skins[ci],
                         &asset->rest_points[part->point_offset],
                         part->point_count,
                         ch->rest[0], ch->rest[1], ch->rest[2],
                         ch->rigid_end);
        player->part_world_deformed[pidx] = 1U;
    }

    /* Bind standalone/cross-view L4 detached props (held_l & held_r) for any view,
     * including non-cardinal turn views without an arm IK chain. */
    static const char *const detached_part_names[2] = {"held_l", "held_r"};
    static const char *const detached_ch_names[2][5] = {
        {"held_l_release", "held_l_x", "held_l_y", "held_l_roll", "held_l_squash"},
        {"held_r_release", "held_r_x", "held_r_y", "held_r_roll", "held_r_squash"},
    };
    for (int s = 0; s < 2; ++s) {
        em_scene_detached_prop_t *dp = &player->detached_props[s];
        dp->part_idx = UINT16_MAX;
        dp->ch_release = UINT16_MAX;
        dp->ch_x = UINT16_MAX;
        dp->ch_y = UINT16_MAX;
        dp->ch_roll = UINT16_MAX;
        dp->ch_squash = UINT16_MAX;
        dp->handled_by_chain = 0U;
        const int pidx = em_scene_player_find_part(asset, detached_part_names[s]);
        if (pidx < 0) {
            continue;
        }
        dp->part_idx = (uint16_t)pidx;
        dp->local_center = part_rest_centroid(asset, dp->part_idx);
        uint16_t *dst[5] = {&dp->ch_release, &dp->ch_x, &dp->ch_y, &dp->ch_roll, &dp->ch_squash};
        for (int hk = 0; hk < 5; ++hk) {
            const int ch_i = em_scene_player_find_channel(asset, detached_ch_names[s][hk]);
            *dst[hk] = ch_i >= 0 ? (uint16_t)ch_i : UINT16_MAX;
        }
        for (uint16_t ci = 0; ci < asset->chain_count; ++ci) {
            const em_scene_chain_t *ch = &asset->chains[ci];
            if (ch->kind == EM_SCENE_CHAIN_IK2 && !ch->is_leg && ch->held_part == dp->part_idx + 1U) {
                dp->handled_by_chain = 1U;
                player->held_world_origin[s] = ch->rest[2];
                player->held_grip_offset[s] = (em_scene_point_t){
                    dp->local_center.x - ch->rest[2].x,
                    dp->local_center.y - ch->rest[2].y,
                };
                player->held_origin_valid[s] = 1U;
                break;
            }
        }
    }

    if (asset->anchor_blend_count > (uint32_t)asset->part_count * 4U ||
        (asset->anchor_blend_count && !asset->anchor_blends)) {
        em_scene_player_deinit(player);
        return ESP_ERR_INVALID_ARG;
    }
    uint8_t anchor_blended[EM_MOTION_PLAYER_MAX_SEGMENTS];
    uint16_t anchor_last_second[EM_MOTION_PLAYER_MAX_SEGMENTS];
    memset(anchor_blended, 0, sizeof(anchor_blended));
    memset(anchor_last_second, 0, sizeof(anchor_last_second));
    for (uint16_t i = 0; i < asset->anchor_blend_count; ++i) {
        const em_scene_anchor_blend_t *blend = &asset->anchor_blends[i];
        const bool weighted = blend->weight_channel != 0U;
        if (blend->node >= asset->node_count || blend->first >= asset->node_count ||
            blend->second >= asset->node_count || blend->first == blend->second ||
            blend->node == blend->first || blend->node == blend->second ||
            (weighted && (!asset->actions || blend->weight_channel > asset->actions->channel_count)) ||
            (!weighted && (!point_finite(blend->from) || !point_finite(blend->to) ||
             hypotf(blend->to.x - blend->from.x, blend->to.y - blend->from.y) < 1.f))) {
            em_scene_player_deinit(player);
            return ESP_ERR_INVALID_ARG;
        }
        const int16_t part = asset->nodes[blend->node].part_idx;
        if (part < 0 || (uint32_t)part >= EM_MOTION_PLAYER_MAX_SEGMENTS ||
            player->node_clip_slot[blend->node] >= 0 ||
            (player->part_world_deformed[part] && !anchor_blended[part]) ||
            (anchor_blended[part] && (anchor_blended[part] != (weighted ? 2U : 1U) ||
                                      anchor_last_second[part] != blend->first))) {
            em_scene_player_deinit(player);
            return ESP_ERR_INVALID_ARG;
        }
        player->part_world_deformed[part] = 1U;
        anchor_blended[part] = weighted ? 2U : 1U;
        anchor_last_second[part] = blend->second;
    }

    if (asset->face) {
        const em_scene_face_t *fc = asset->face;
        player->ch_wink_l = (uint16_t)em_scene_player_find_channel(asset, "wink_l");
        player->ch_pupil_scale = (uint16_t)em_scene_player_find_channel(asset, "pupil_scale");
        player->ch_lower_lid_lift = (uint16_t)em_scene_player_find_channel(asset, "lower_lid_lift");
        player->ch_brow_curve = (uint16_t)em_scene_player_find_channel(asset, "brow_curve");
        player->ch_brow_asym = (uint16_t)em_scene_player_find_channel(asset, "brow_asym");
        player->ch_mouth_cat = (uint16_t)em_scene_player_find_channel(asset, "mouth_cat");
        player->ch_mouth_wave = (uint16_t)em_scene_player_find_channel(asset, "mouth_wave");
        player->ch_mouth_round = (uint16_t)em_scene_player_find_channel(asset, "mouth_round");
        player->ch_fx_tears = (uint16_t)em_scene_player_find_channel(asset, "fx_tears");
        player->ch_fx_sparkle = (uint16_t)em_scene_player_find_channel(asset, "fx_sparkle");
        player->ch_fx_anger = (uint16_t)em_scene_player_find_channel(asset, "fx_anger");
        int16_t n_ids[6] = {
            fc->torso_node_idx, fc->head_node_idx, fc->bangs_node_idx,
            fc->eyes[0].eye_node_idx, fc->eyes[0].iris_node_idx,
            fc->eyes[1].eye_node_idx,
        };
        for (size_t k = 0; k < 6U; k++) {
            if (n_ids[k] < -1 || n_ids[k] >= (int16_t)asset->node_count) {
                em_scene_player_deinit(player);
                return ESP_ERR_INVALID_ARG;
            }
        }
        if (fc->eyes[1].iris_node_idx < -1 || fc->eyes[1].iris_node_idx >= (int16_t)asset->node_count) {
            em_scene_player_deinit(player);
            return ESP_ERR_INVALID_ARG;
        }
        for (unsigned s = 0; s < 2; ++s) {
            const em_scene_face_eye_t *eye = &fc->eyes[s];
            if (eye->eyelid_part > asset->part_count || eye->brow_part > asset->part_count ||
                ((eye->eyelid_part || eye->brow_part) && eye->eye_node_idx < 0)) {
                em_scene_player_deinit(player);
                return ESP_ERR_INVALID_ARG;
            }
        }
        uint16_t fc_chs[15] = {
            fc->ch_body_lean, fc->ch_squash, fc->ch_head_y, fc->ch_yaw, fc->ch_roll,
            fc->ch_gaze_x, fc->ch_gaze_y, fc->ch_eye_open, fc->ch_eye_smile,
            fc->ch_wink_r, fc->ch_mouth_open, fc->ch_mouth_smile, fc->ch_blush,
            fc->ch_look_scale, fc->ch_press_react,
        };
        for (size_t k = 0; k < 15U; k++) {
            if (fc_chs[k] != UINT16_MAX && fc_chs[k] >= asset->actions->channel_count) {
                em_scene_player_deinit(player);
                return ESP_ERR_INVALID_ARG;
            }
        }
        if (fc->in_talk_level != UINT16_MAX && fc->in_talk_level >= asset->actions->input_count) {
            em_scene_player_deinit(player);
            return ESP_ERR_INVALID_ARG;
        }
        if (fc->has_arm_in_front) {
            if ((fc->ch_arm_in_front != UINT16_MAX && fc->ch_arm_in_front >= asset->actions->channel_count) ||
                fc->arm_l_node_idx < -1 || fc->arm_l_node_idx >= (int16_t)asset->node_count ||
                fc->arm_r_node_idx < -1 || fc->arm_r_node_idx >= (int16_t)asset->node_count) {
                em_scene_player_deinit(player);
                return ESP_ERR_INVALID_ARG;
            }
        }
        for (uint16_t ni = 0; ni < asset->node_count; ++ni) {
            const em_scene_node_t *node = &asset->nodes[ni];
            if (!node->id) continue;
            if (!fc->baked_mouth && node->part_idx >= 0 && asset->parts[node->part_idx].opacity &&
                strcmp(node->id, "mouth_rest") == 0) {
                player->mouth_rest_part = (uint16_t)node->part_idx + 1U;
            } else if (node->part_idx >= 0 && strcmp(node->id, "happy_blink_l") == 0) {
                player->wink_parts[0] = (uint16_t)node->part_idx + 1U;
            } else if (node->part_idx >= 0 && strcmp(node->id, "happy_blink_r") == 0) {
                player->wink_parts[1] = (uint16_t)node->part_idx + 1U;
            } else if (fc->baked_mouth && strcmp(node->id, "mouth_inside") == 0) {
                player->mouth_inside_node = ni + 1U;
            } else if (fc->baked_mouth && strcmp(node->id, "mouth_lower") == 0) {
                player->mouth_lower_node = ni + 1U;
            }
        }
        if (fc->baked_mouth) {
            player->mouth_travel = asset->viewbox_h * 0.0323f;
        }
    }

    player->motion_meta = (em_motion_meta_t){
        .version = EM_MOTION_SCENE_SCHEMA_VERSION,
        .viewbox_x = (int16_t)lroundf(asset->viewbox_x),
        .viewbox_y = (int16_t)lroundf(asset->viewbox_y),
        .viewbox_w = (uint16_t)lroundf(asset->viewbox_w),
        .viewbox_h = (uint16_t)lroundf(asset->viewbox_h),
    };
    player->motion_layout = (em_motion_layout_t){
        .stroke_width = asset->default_stroke_width ? asset->default_stroke_width : 2U,
        .mirror_x = (int16_t)lroundf(asset->pointer_pivot_x),
        .timer_period_ms = 33U,
        .damping_div = 4,
    };
    player->motion_rest_pose = (em_motion_pose_t){.coords = player->rest_coords_i16};
    player->motion_step = (em_motion_action_step_t){
        .pose_index = 0,
        .hold_ticks = 1,
        .interp = EM_MOTION_INTERP_HOLD,
        .facing = 1,
    };
    player->motion_action = (em_motion_action_t){
        .steps = &player->motion_step,
        .step_count = 1U,
        .loop = true,
    };
    player->motion_asset = (em_motion_asset_t){
        .meta = &player->motion_meta,
        .joint_names = player->joint_names,
        .joint_count = asset->point_count,
        .segments = player->segments,
        .segment_count = asset->part_count,
        .poses = &player->motion_rest_pose,
        .pose_count = 1U,
        .actions = &player->motion_action,
        .action_count = 1U,
        .layout = &player->motion_layout,
        .resources = asset->resources,
        .resource_count = (uint8_t)asset->resource_count,
        .color_palette = asset->palette,
        .color_palette_count = (uint8_t)asset->palette_count,
    };

    if (em_motion_player_init_external(&player->motion_player, disp, &player->motion_asset) != ESP_OK) {
        em_scene_player_deinit(player);
        return ESP_FAIL;
    }
    player->bilinear = resolved.bilinear;
    if (em_motion_player_set_bilinear(&player->motion_player, player->bilinear) != ESP_OK) {
        em_scene_player_deinit(player);
        return ESP_FAIL;
    }

    float cx = asset->default_center_x > 0.0f ? asset->default_center_x : asset->viewbox_w * 0.5f;
    float cy = asset->default_center_y > 0.0f ? asset->default_center_y : asset->viewbox_h * 0.5f;
    float sc = asset->default_scale > 0.0f ? asset->default_scale : 1.0f;
    if (em_scene_player_set_view(player, cx, cy, sc) != ESP_OK) {
        em_scene_player_deinit(player);
        return ESP_FAIL;
    }

    return ESP_OK;
}

static bool actions_compatible(const em_action_asset_t *a, const em_action_asset_t *b)
{
    if (a == b) {
        return a != NULL;
    }
    if (!a || !b || a->clip_count != b->clip_count || a->channel_count != b->channel_count) {
        return false;
    }
    for (uint16_t i = 0; i < a->clip_count; ++i) {
        if (strcmp(a->clips[i].id, b->clips[i].id) != 0) {
            return false;
        }
    }
    return true;
}

esp_err_t em_scene_player_prepare_view(em_scene_player_t *next,
                                       const em_scene_player_t *current,
                                       const em_scene_asset_t *asset)
{
    if (!next || !current || next == current || !current->asset || !current->disp ||
        !asset || !isfinite(asset->viewbox_w) || !isfinite(asset->viewbox_h) ||
        asset->viewbox_w <= 0.0f || asset->viewbox_h <= 0.0f) {
        return ESP_ERR_INVALID_ARG;
    }
    em_scene_player_config_t cfg = {
        .max_view_scale = current->max_view_scale,
        .bilinear = current->bilinear,
    };
    esp_err_t err = em_scene_player_init_with_config(next, current->disp, asset, &cfg);
    if (err != ESP_OK) {
        return err;
    }

    next->face_fx = current->face_fx;
    if (actions_compatible(asset->actions, current->asset->actions)) {
        next->action_rt = current->action_rt;
        next->time_s = current->time_s;
        memcpy(next->channel_override_val, current->channel_override_val,
               sizeof(next->channel_override_val));
        memcpy(next->channel_override_weight, current->channel_override_weight,
               sizeof(next->channel_override_weight));
        /* View-local tables can be reordered. Match histories by their action signals. */
        for (uint16_t i = 0; i < asset->filter_count; ++i) {
            const em_scene_filter_t *filter = &asset->filters[i];
            for (uint16_t j = 0; j < current->asset->filter_count; ++j) {
                const em_scene_filter_t *old = &current->asset->filters[j];
                if (filter->kind == old->kind &&
                    filter->in_a == old->in_a && filter->in_b == old->in_b &&
                    filter->out_a == old->out_a && filter->out_b == old->out_b &&
                    filter->p0 == old->p0 && filter->p1 == old->p1 && filter->p2 == old->p2 &&
                    filter->p3 == old->p3 && filter->p4 == old->p4) {
                    next->filters[i] = current->filters[j];
                    break;
                }
            }
        }
        /* Carry over active spring states across views. First match exact output
         * channels; for unmatched front springs (e.g. turning from 90°/270° walk
         * back to 0°), seed displacement/velocity from active cloth/skirt swing. */
        float carry_swing = 0.0f;
        int ch_cloth = em_scene_player_find_channel(current->asset, "cloth_swing");
        if (ch_cloth >= 0) {
            carry_swing = current->action_rt.channels[ch_cloth];
        }
        int ch_skirt_sp = em_scene_player_find_channel(current->asset, "skirt_spring");
        if (ch_skirt_sp >= 0 && fabsf(current->action_rt.channels[ch_skirt_sp]) > fabsf(carry_swing)) {
            carry_swing = current->action_rt.channels[ch_skirt_sp];
        }
        for (uint16_t i = 0; i < asset->spring_count; ++i) {
            bool matched = false;
            for (uint16_t j = 0; j < current->asset->spring_count; ++j) {
                if (asset->springs[i].out_channel_idx == current->asset->springs[j].out_channel_idx) {
                    next->springs[i] = current->springs[j];
                    matched = true;
                    break;
                }
            }
            if (!matched && fabsf(carry_swing) > 1e-3f &&
                asset->springs[i].omega > 1.5f && asset->springs[i].term_count > 0U) {
                next->springs[i].x = clampf(carry_swing * 18.0f, -24.0f, 24.0f);
                next->springs[i].v = clampf(carry_swing * asset->springs[i].omega * 4.5f, -60.0f, 60.0f);
            }
        }
    } else if (current->talk_level > 0.0f) {
        em_scene_player_set_talk_level(next, current->talk_level);
    }
    next->pointer_target_x = current->pointer_target_x;
    next->pointer_target_y = current->pointer_target_y;
    next->pointer_active = current->pointer_active;
    next->look_x = current->look_x;
    next->look_y = current->look_y;
    next->tilt_x = current->tilt_x;
    next->talk_level = current->talk_level;
    next->parallax_x = current->parallax_x;
    next->parallax_y = current->parallax_y;
    for (int s = 0; s < 2; ++s) {
        if (current->held_origin_valid[s]) {
            next->held_world_origin[s] = current->held_world_origin[s];
            next->held_grip_offset[s] = current->held_grip_offset[s];
            next->held_origin_valid[s] = 1U;
        }
    }
    next->stats = current->stats;
    if (current->presentation_skin) {
        err = em_scene_player_set_skin(next, current->presentation_skin);
    }
    if (err == ESP_OK) {
        const float scale = current->view_scale;
        const float cx = (float)current->view_x + current->asset->viewbox_w * scale * 0.5f;
        const float cy = (float)current->view_y + current->asset->viewbox_h * scale * 0.5f;
        err = em_scene_player_set_view(next, cx, cy, fminf(scale, current->max_view_scale));
    }
    if (err != ESP_OK) {
        em_scene_player_deinit(next);
    }
    return err;
}

void em_scene_player_deinit(em_scene_player_t *player)
{
    if (!player) {
        return;
    }
    em_motion_player_deinit(&player->motion_player);
    for (uint8_t i = 0; i < EM_SCENE_MAX_CLIPS; i++) {
        free(player->clips[i].coverage);
        free(player->clips[i].workspace);
        free(player->clips[i].eye_columns);
        player->clips[i].coverage = NULL;
        player->clips[i].workspace = NULL;
    }
    free((void *)player->joint_names);
    free(player->rest_coords_i16);
    free(player->segments);
    free(player->scratch_pts);
    free(player->commit_q8);
    free(player->part_to_node);
    free(player->part_world_deformed);
    free(player->part_visible);
    free(player->part_hidden);
    free(player->draw_order);
    if (player->chain_skins && player->asset) {
        for (uint16_t ci = 0; ci < player->asset->chain_count; ci++) {
            free(player->chain_skins[ci].binds);
        }
    }
    free(player->chain_skins);
    free(player->chain_held);
    memset(player, 0, sizeof(*player));
}

esp_err_t em_scene_player_set_view(em_scene_player_t *player,
                                   float center_x,
                                   float center_y,
                                   float scale)
{
    if (!player || !player->asset || !isfinite(center_x) || !isfinite(center_y) ||
        !isfinite(scale) || scale < 0.25f || scale > player->max_view_scale) {
        return ESP_ERR_INVALID_ARG;
    }
    float vb_w = player->asset->viewbox_w;
    float vb_h = player->asset->viewbox_h;
    const float margin = player->max_view_scale * 0.5f;
    if (center_x < -vb_w * margin || center_x > vb_w * (1.0f + margin) ||
        center_y < -vb_h * margin || center_y > vb_h * (1.0f + margin)) {
        return ESP_ERR_INVALID_ARG;
    }
    const float size_w = roundf(vb_w * scale);
    const float size_h = roundf(vb_h * scale);
    const float x = roundf(center_x - size_w * 0.5f);
    const float y = roundf(center_y - size_h * 0.5f);
    if (!(size_w >= 1.0f && size_w <= UINT16_MAX && size_h >= 1.0f && size_h <= UINT16_MAX &&
          x >= INT16_MIN && x <= INT16_MAX && y >= INT16_MIN && y <= INT16_MAX) ||
        em_motion_player_set_canvas(&player->motion_player, (em_coord_t)x, (em_coord_t)y,
                                    (uint16_t)size_w, (uint16_t)size_h) != ESP_OK) {
        return ESP_ERR_INVALID_ARG;
    }
    player->view_scale = size_w / vb_w;
    player->view_x = (int32_t)x;
    player->view_y = (int32_t)y;
    return ESP_OK;
}

void em_scene_player_set_pointer(em_scene_player_t *player,
                                 float screen_x,
                                 float screen_y,
                                 bool pressed)
{
    if (!player || !player->asset || !isfinite(screen_x) || !isfinite(screen_y)) {
        return;
    }
    const em_scene_asset_t *a = player->asset;
    if (a->face && a->face->pointer_radius > 0.0f) {
        if (pressed) {
            float ox, oy, sc;
            player_view_mapping(player, &ox, &oy, &sc);
            float sx = ox + a->pointer_pivot_x * sc;
            float sy = oy + a->pointer_pivot_y * sc;
            float radius = fmaxf(a->face->pointer_radius * fmaxf(sc, 0.25f), 1.0f);
            player->pointer_target_x = clampf((screen_x - sx) / radius, -1.0f, 1.0f);
            player->pointer_target_y = clampf((screen_y - sy) / radius, -1.0f, 1.0f);
        } else {
            player->pointer_target_x = 0.0f;
            player->pointer_target_y = 0.0f;
        }
        player->pointer_active = pressed;
        return;
    }
    float vx = (screen_x - (float)player->view_x) / player->view_scale;
    float vy = (screen_y - (float)player->view_y) / player->view_scale;
    if (pressed) {
        float ex = a->pointer_extent_x > 0.0f ? a->pointer_extent_x : 1.0f;
        float ey = a->pointer_extent_y > 0.0f ? a->pointer_extent_y : 1.0f;
        player->pointer_target_x = clampf((vx - a->pointer_pivot_x) / ex, -1.0f, 1.0f);
        player->pointer_target_y = clampf((vy - a->pointer_pivot_y) / ey, -1.0f, 1.0f);
    }
    if (player->pointer_active && !pressed && a->pointer_rule.enabled) {
        uint16_t ev = (vx < a->pointer_rule.split_x)
                      ? a->pointer_rule.event_left
                      : a->pointer_rule.event_right;
        (void)em_action_post_event(&player->action_rt, ev);
    }
    if (!pressed) {
        player->pointer_target_x = 0.0f;
        player->pointer_target_y = 0.0f;
    }
    player->pointer_active = pressed;
}

void em_scene_player_set_tilt(em_scene_player_t *player, float tilt_x)
{
    if (!player) {
        return;
    }
    player->tilt_x = isfinite(tilt_x) ? tilt_x : 0.0f;
}

void em_scene_player_set_face_fx(em_scene_player_t *player, const em_scene_face_fx_t *fx)
{
    if (!player) {
        return;
    }
    if (!fx) {
        memset(&player->face_fx, 0, sizeof(player->face_fx));
        return;
    }
    player->face_fx.sparkle = isfinite(fx->sparkle) ? clampf(fx->sparkle, 0.0f, 1.0f) : 0.0f;
    player->face_fx.tears = isfinite(fx->tears) ? clampf(fx->tears, 0.0f, 1.0f) : 0.0f;
    player->face_fx.anger = isfinite(fx->anger) ? clampf(fx->anger, 0.0f, 1.0f) : 0.0f;
    player->face_fx.mouth_cat = isfinite(fx->mouth_cat) ? clampf(fx->mouth_cat, 0.0f, 1.0f) : 0.0f;
    player->face_fx.mouth_wave = isfinite(fx->mouth_wave) ? clampf(fx->mouth_wave, 0.0f, 1.0f) : 0.0f;
}

void em_scene_player_set_talk_level(em_scene_player_t *player, float level)
{
    if (!player || !player->asset) {
        return;
    }
    float clamped = isfinite(level) ? clampf(level, 0.0f, 1.0f) : 0.0f;
    player->talk_level = clamped;
    int idx = (player->asset->face && player->asset->face->in_talk_level != UINT16_MAX)
              ? (int)player->asset->face->in_talk_level
              : em_scene_player_find_input(player->asset, "talk_level");
    if (idx >= 0) {
        (void)em_action_set_input(&player->action_rt, (uint16_t)idx, clamped);
    }
}

void em_scene_player_impulse_springs(em_scene_player_t *player, float impulse)
{
    if (!player || !player->asset || !isfinite(impulse) || fabsf(impulse) <= 1e-5f) {
        return;
    }
    const em_scene_asset_t *a = player->asset;
    const float clamped = clampf(impulse, -2.5f, 2.5f);
    for (uint16_t si = 0; si < a->spring_count; ++si) {
        const em_scene_spring_t *sp = &a->springs[si];
        if (sp->omega > 1.5f && sp->term_count > 0U) {
            player->springs[si].v = clampf(
                player->springs[si].v + clamped * sp->omega * 6.0f,
                -120.0f, 120.0f
            );
        }
    }
}

esp_err_t em_scene_player_set_input(em_scene_player_t *player,
                                    uint16_t input_idx,
                                    float value)
{
    if (!player) {
        return ESP_ERR_INVALID_ARG;
    }
    return em_action_set_input(&player->action_rt, input_idx, value);
}

esp_err_t em_scene_player_post_event(em_scene_player_t *player, uint16_t event_idx)
{
    if (!player) {
        return ESP_ERR_INVALID_ARG;
    }
    return em_action_post_event(&player->action_rt, event_idx);
}

esp_err_t em_scene_player_set_channel_override(em_scene_player_t *player,
                                               uint16_t channel_idx,
                                               float value,
                                               float weight)
{
    if (!player || !player->asset || !player->asset->actions ||
        channel_idx >= player->asset->actions->channel_count ||
        channel_idx >= EM_ACTION_MAX_CHANNELS ||
        !isfinite(value) || !isfinite(weight)) {
        return ESP_ERR_INVALID_ARG;
    }
    player->channel_override_val[channel_idx] = value;
    player->channel_override_weight[channel_idx] = clampf(weight, 0.0f, 1.0f);
    return ESP_OK;
}

void em_scene_player_clear_channel_overrides(em_scene_player_t *player)
{
    if (!player) {
        return;
    }
    memset(player->channel_override_weight, 0, sizeof(player->channel_override_weight));
    memset(player->channel_override_val, 0, sizeof(player->channel_override_val));
}

esp_err_t em_scene_player_set_layer_clip(em_scene_player_t *player,
                                         uint16_t layer_idx,
                                         int16_t clip_idx,
                                         uint32_t fade_ms)
{
    if (!player) {
        return ESP_ERR_INVALID_ARG;
    }
    return em_action_set_layer_clip(&player->action_rt, layer_idx, clip_idx, fade_ms);
}

esp_err_t em_scene_player_advance(em_scene_player_t *player, float dt)
{
    return em_scene_player_advance_holding(player, dt, 0);
}

esp_err_t em_scene_player_advance_holding(em_scene_player_t *player, float dt, uint16_t held_layers)
{
    if (!player || !player->asset || !isfinite(dt) || dt <= 0.0f) {
        return ESP_ERR_INVALID_ARG;
    }
    dt = fminf(dt, 0.1f);
    float prev_t = player->time_s;
    player->time_s += dt;
    const em_scene_asset_t *a = player->asset;

    for (uint16_t fi = 0; fi < a->filter_count; fi++) {
        const em_scene_filter_t *f = &a->filters[fi];
        em_scene_filter_state_t *fs = &player->filters[fi];

        switch (f->kind) {
        case EM_SCENE_FILTER_LOOK_SMOOTH: {
            float tx = player->pointer_active
                       ? player->pointer_target_x
                       : sinf(player->time_s * f->p1) * f->p2;
            float ty = player->pointer_active
                       ? player->pointer_target_y
                       : sinf(player->time_s * f->p3) * f->p4;
            float alpha = 1.0f - expf(-dt * f->p0);
            fs->val_a += (tx - fs->val_a) * alpha;
            fs->val_b += (ty - fs->val_b) * alpha;
            (void)em_action_set_input(&player->action_rt, f->out_a, fs->val_a);
            (void)em_action_set_input(&player->action_rt, f->out_b, fs->val_b);
            player->stats.look_x = fs->val_a;
            player->stats.look_y = fs->val_b;
            break;
        }
        case EM_SCENE_FILTER_OSC_SIN: {
            float val = sinf(player->time_s * f->p0 + f->p2) * f->p1;
            (void)em_action_set_input(&player->action_rt, f->out_a, val);
            break;
        }
        case EM_SCENE_FILTER_SPRING: {
            float in_a = (f->in_a < a->actions->input_count) ? player->action_rt.inputs[f->in_a] : 0.0f;
            float in_b = (f->in_b < a->actions->input_count) ? player->action_rt.inputs[f->in_b] : 0.0f;
            float target = in_a * f->p2 + in_b * f->p3;
            fs->accum += dt;
            while (fs->accum >= 1.0f / 120.0f) {
                fs->vel += (f->p0 * (target - fs->val_a) - f->p1 * fs->vel) / 120.0f;
                fs->val_a += fs->vel / 120.0f;
                fs->accum -= 1.0f / 120.0f;
            }
            (void)em_action_set_input(&player->action_rt, f->out_a, fs->val_a);
            player->stats.spring_angle = fs->val_a;
            break;
        }
        case EM_SCENE_FILTER_PERIODIC_EVENT: {
            float period = f->p0;
            float delay = f->p1;
            if (period > 0.0f && (int)(prev_t / period) != (int)(player->time_s / period)) {
                (void)em_action_post_event(&player->action_rt, f->in_a);
                if (delay <= 0.0f) {
                    (void)em_action_post_event(&player->action_rt, f->in_b);
                    fs->delay_armed = false;
                } else {
                    fs->delay_rem = delay;
                    fs->delay_armed = true;
                }
            } else if (fs->delay_armed) {
                fs->delay_rem -= dt;
                if (fs->delay_rem <= 0.0f) {
                    (void)em_action_post_event(&player->action_rt, f->in_b);
                    fs->delay_armed = false;
                }
            }
            break;
        }
        default:
            break;
        }
    }

    /* Flush events queued prior to or at the start of this step so they advance by dt. */
    if (player->action_rt.eq_count > 0) {
        esp_err_t ferr = em_action_advance_us(&player->action_rt, player->action_rt.last_now_us);
        if (ferr != ESP_OK) {
            return ferr;
        }
    }
    int64_t now_us = (int64_t)llround((double)player->time_s * 1000000.0);
    esp_err_t act_err = em_action_advance_us_holding(&player->action_rt, now_us, held_layers);
    if (act_err != ESP_OK) {
        return act_err;
    }

    if (a->actions) {
        for (uint16_t ci = 0; ci < a->actions->channel_count && ci < EM_ACTION_MAX_CHANNELS; ci++) {
            float w = player->channel_override_weight[ci];
            if (w > 0.0f) {
                const em_action_channel_desc_t *cd = &a->actions->channels[ci];
                float target = clampf(player->channel_override_val[ci], cd->min_val, cd->max_val);
                player->action_rt.channels[ci] +=
                    (target - player->action_rt.channels[ci]) * clampf(w, 0.0f, 1.0f);
            }
        }
    }

    em_scene_face_signals_t face_sig;
    if (a->face) {
        float tx = player->pointer_active ? player->pointer_target_x
                                          : player->tilt_x * a->face->tilt_look_gain;
        float ty = player->pointer_active ? player->pointer_target_y : 0.0f;
        float rate = (a->face->look_rate > 0.0f) ? a->face->look_rate : 10.0f;
        float k = fminf(1.0f, dt * rate);
        player->look_x += (tx - player->look_x) * k;
        player->look_y += (ty - player->look_y) * k;
        player->stats.look_x = player->look_x;
        player->stats.look_y = player->look_y;
        face_eval_signals(player, &face_sig);
    }

    if (a->spring_count > 0U) {
        unsigned substeps = (unsigned)fmaxf(1.0f, ceilf(dt * 120.0f));
        float sub_dt = dt / (float)substeps;
        for (unsigned sub = 0; sub < substeps; sub++) {
            float sub_t = prev_t + sub_dt * (float)(sub + 1U);
            for (uint16_t si = 0; si < a->spring_count; si++) {
                const em_scene_spring_t *sp = &a->springs[si];
                em_scene_spring_state_t *st = &player->springs[si];
                float target = 0.0f;
                for (uint8_t ti = 0; ti < sp->term_count; ti++) {
                    uint16_t ch_idx = sp->terms[ti].channel_idx;
                    float cv = player->action_rt.channels[ch_idx];
                    if (a->face) {
                        if (ch_idx == a->face->ch_body_lean) {
                            cv = face_sig.torso_lean;
                        } else if (ch_idx == a->face->ch_head_y) {
                            cv = face_sig.head_dy;
                        } else if (ch_idx == a->face->ch_roll) {
                            cv = face_sig.head_roll;
                        }
                    }
                    if (sp->terms[ti].abs_val) {
                        cv = fabsf(cv);
                    }
                    target += sp->terms[ti].weight * cv;
                }
                if (sp->osc_amp != 0.0f) {
                    target += sp->osc_amp * sinf(sub_t * sp->osc_freq);
                }
                float acc = sp->omega * sp->omega * (target - st->x) - 2.0f * sp->zeta * sp->omega * st->v;
                st->v += acc * sub_dt;
                st->x += st->v * sub_dt;
            }
        }
        for (uint16_t si = 0; si < a->spring_count; si++) {
            player->action_rt.channels[a->springs[si].out_channel_idx] = player->springs[si].x;
        }
    }
    return ESP_OK;
}

static void update_clip_mask(em_scene_player_t *player, uint8_t slot, float raw_sy_scale)
{
    em_scene_clip_state_t *cs = &player->clips[slot];
    const em_scene_node_t *nd = &player->asset->nodes[cs->node_idx];
    const em_scene_part_t *part = &player->asset->parts[nd->part_idx];
    const em_scene_mat_t *w = &player->nodes[cs->node_idx].world;

    em_scene_point_t wc = mat_apply(*w, part->ellipse[0], part->ellipse[1]);
    float sx_px = (float)player->view_x + wc.x * player->view_scale;
    float sy_px = (float)player->view_y + wc.y * player->view_scale;
    float rot = atan2f(w->m[3], w->m[0]);
    float wsx = hypotf(w->m[0], w->m[3]);
    float rx = part->ellipse[2] * wsx * player->view_scale;
    float open = raw_sy_scale;
    float ry = part->ellipse[3] * open * player->view_scale;

    int width = (int)ceilf((float)nd->mask_w * player->view_scale);
    int height = (int)ceilf((float)nd->mask_h * player->view_scale);
    if (width > (int)cs->max_w) {
        width = (int)cs->max_w;
    }
    if (height > (int)cs->max_h) {
        height = (int)cs->max_h;
    }

    /* Include the projected radii and keep cache cells on one side of pixel boundaries. */
    int32_t key[7] = {
        (int32_t)floorf(sx_px * 256.0f),
        (int32_t)floorf(sy_px * 256.0f),
        (int32_t)lroundf(rot * 65536.0f),
        (int32_t)lroundf(rx * 256.0f),
        (int32_t)lroundf(ry * 256.0f),
        width,
        height,
    };
    if (!memcmp(key, cs->cache_key, sizeof(key))) {
        return;
    }
    memcpy(cs->cache_key, key, sizeof(key));

    em_mesh_img_clip_t *m = &cs->clip;
    m->width = (uint16_t)width;
    m->height = (uint16_t)height;
    m->stride = (uint16_t)width;
    m->x = (int16_t)((int)floorf(sx_px) - width / 2);
    m->y = (int16_t)((int)floorf(sy_px) - height / 2);

    float cs_rot = cosf(rot);
    float sn_rot = sinf(rot);
    float extent = (fabsf(cs_rot) + fabsf(sn_rot)) * 0.375f;
    float du = extent / rx + 0.001f;
    float dv = (ry >= 0.05f ? extent / ry : 0.0f) + 0.001f;
    float uc = cs_rot / rx;
    float us = sn_rot / rx;
    float vc = ry >= 0.05f ? -sn_rot / ry : 0.0f;
    float vs = ry >= 0.05f ? cs_rot / ry : 0.0f;

    for (int y = 0; y < height; y++) {
        for (int x = 0; x < width; x++) {
            unsigned inside = 0;
            if (ry >= 0.05f) {
                float dx = (float)m->x + (float)x + 0.5f - sx_px;
                float dy = (float)m->y + (float)y + 0.5f - sy_px;
                float au = fabsf(uc * dx + us * dy);
                float av = fabsf(vc * dx + vs * dy);
                float lo_u = au > du ? au - du : 0.0f;
                float lo_v = av > dv ? av - dv : 0.0f;
                if ((au + du) * (au + du) + (av + dv) * (av + dv) <= 1.0f) {
                    inside = 16;
                } else if (lo_u * lo_u + lo_v * lo_v <= 1.0f) {
                    for (int sy_s = 0; sy_s < 4; sy_s++) {
                        for (int sx_s = 0; sx_s < 4; sx_s++) {
                            float sdx = (float)m->x + (float)x + ((float)sx_s + 0.5f) / 4.0f - sx_px;
                            float sdy = (float)m->y + (float)y + ((float)sy_s + 0.5f) / 4.0f - sy_px;
                            float u = (cs_rot * sdx + sn_rot * sdy) / rx;
                            float v = (-sn_rot * sdx + cs_rot * sdy) / ry;
                            inside += (u * u + v * v <= 1.0f);
                        }
                    }
                }
            }
            cs->coverage[y * width + x] = (uint8_t)((inside * 255U + 8U) / 16U);
        }
    }
    player->stats.mask_rebuilds++;
}

static em_scene_eye_column_t sample_eye_column_range(const em_scene_clip_state_t *clip, float x,
                                                     uint16_t first_col, uint16_t col_count)
{
    const float column = clampf((x - clip->eye_x0) * clip->eye_inv_dx,
                                (float)first_col, (float)(col_count - 1U));
    const unsigned i = (unsigned)column;
    const unsigned next = i + 1U < col_count ? i + 1U : i;
    const float t = column - (float)i;
    const em_scene_eye_column_t a = clip->eye_columns[i];
    const em_scene_eye_column_t b = clip->eye_columns[next];
    return (em_scene_eye_column_t){
        .upper_y = a.upper_y + (b.upper_y - a.upper_y) * t,
        .lower_y = a.lower_y + (b.lower_y - a.lower_y) * t,
        .lid_y = a.lid_y + (b.lid_y - a.lid_y) * t,
        .closed_y = a.closed_y + (b.closed_y - a.closed_y) * t,
        .happy_y = a.happy_y + (b.happy_y - a.happy_y) * t,
    };
}

static em_scene_eye_column_t sample_eye_column(const em_scene_clip_state_t *clip, float x)
{
    return sample_eye_column_range(clip, x, clip->eye_first_column, clip->eye_column_count);
}

static em_scene_eye_column_t sample_lid_column(const em_scene_clip_state_t *clip, float x)
{
    return sample_eye_column_range(clip, x, clip->lid_first_column, clip->lid_column_count);
}

static float eye_aperture_smile(const em_scene_player_t *player, const em_scene_face_signals_t *signals,
                               unsigned side)
{
    const float threshold = fmaxf(player->asset->face->eye_happy_threshold, 0.001f);
    const float u = clampf(signals->happys[side] / threshold, 0.0f, 1.0f);
    // Keep the iris visible in a soft smile, then close quickly through the narrow slit.
    if (!player->asset->face->tapered_lids) return u;
    const float close = clampf((u - .70f) / .13f, 0.f, 1.f);
    return .34f * u * u + (1.f - .34f * u * u) * close * close * (3.f - 2.f * close);
}

static float eye_wide_scale(float open_raw)
{
    const float wide = clampf(open_raw - 1.0f, 0.0f, 0.25f);
    return 1.0f + wide * 0.42f;
}

static float eye_lid_dy(const em_scene_clip_state_t *clip,
                        const em_scene_eye_column_t *column,
                        float x_local, float open, float closed,
                        float brow_inner_raise)
{
    const float span = fmaxf(clip->eye_xmax - clip->eye_xmin, 1e-3f);
    const float t = clampf((x_local - clip->eye_xmin) / span, 0.0f, 1.0f);
    const float u_inner = (clip->eye_side == 0U) ? t : (1.0f - t);
    const float eye_h = clip->eye_ymax - clip->eye_ymin;
    const float open_w = clampf(open * 1.4f, 0.0f, 1.0f);
    float slant = 0.0f;
    if (brow_inner_raise < -0.02f) {
        /* Angry glare: press inner (nose-side) lid down firmly, crisp outer corner. */
        const float amt = -brow_inner_raise;
        slant = amt * eye_h * (0.28f * u_inner * u_inner - 0.05f * (1.0f - u_inner)) * open_w;
    } else if (brow_inner_raise > 0.02f) {
        /* Worried/sad puppy eyes: droop outer corner gently down, lift inner slightly. */
        const float u_outer = 1.0f - u_inner;
        slant = brow_inner_raise * eye_h * (0.19f * u_outer * u_outer - 0.05f * u_inner) * open_w;
    }
    return (1.0f - open) * (closed - column->lid_y) + slant;
}

/* Rasterize the opening onto a small screen-space A8 clip. The affine
 * inverse keeps the two corners fixed in head space as the head turns. */
static void update_eye_aperture(em_scene_player_t *player, em_scene_clip_state_t *clip,
                                float open, float smile, float yaw_x,
                                float eye_scale, float scale_cy, float lower_lid_lift,
                                float brow_inner_raise)
{
    if (open <= 0.01f) {
        return;
    }
    const em_scene_mat_t *world = &player->nodes[clip->node_idx].world;
    float view_x, view_y, scale;
    player_view_mapping(player, &view_x, &view_y, &scale);
    const float ax = world->m[0] * scale, ay = world->m[1] * scale * eye_scale;
    const float bx = world->m[3] * scale, by = world->m[4] * scale * eye_scale;
    const float shift_y = (1.0f - eye_scale) * scale_cy * scale;
    const float ox = view_x + world->m[2] * scale + ax * yaw_x + world->m[1] * shift_y;
    const float oy = view_y + world->m[5] * scale + bx * yaw_x + world->m[4] * shift_y;
    const float det = ax * by - ay * bx;
    if (fabsf(det) < 1e-5f) {
        return;
    }
    const int32_t key[] = {
        lroundf(ax * 65536.0f), lroundf(ay * 65536.0f),
        lroundf(bx * 65536.0f), lroundf(by * 65536.0f),
        lroundf(ox * 256.0f), lroundf(oy * 256.0f), lroundf(open * 1024.0f),
        lroundf(smile * 1024.0f),
        lroundf(lower_lid_lift * 1024.0f),
        lroundf(brow_inner_raise * 1024.0f),
    };
    if (!memcmp(key, clip->cache_key, sizeof(key))) {
        return;
    }
    memcpy(clip->cache_key, key, sizeof(key));

    const float x0 = clip->eye_xmin, x1 = clip->eye_xmax;
    const float y0 = clip->eye_ymin, y1 = clip->eye_ymax;
    const float eye_span = fmaxf(x1 - x0, 1e-3f);
    const float eye_h = y1 - y0;
    const float sx0 = ox + fminf(ax * x0, ax * x1) + fminf(ay * y0, ay * y1);
    const float sx1 = ox + fmaxf(ax * x0, ax * x1) + fmaxf(ay * y0, ay * y1);
    const float sy0 = oy + fminf(bx * x0, bx * x1) + fminf(by * y0, by * y1);
    const float sy1 = oy + fmaxf(bx * x0, bx * x1) + fmaxf(by * y0, by * y1);
    em_mesh_img_clip_t *mask = &clip->clip;
    mask->x = (int16_t)(floorf(sx0) - 1);
    mask->y = (int16_t)(floorf(sy0) - 1);
    mask->width = (uint16_t)fminf(clip->max_w, ceilf(sx1) + 1 - mask->x);
    mask->height = (uint16_t)fminf(clip->max_h, ceilf(sy1) + 1 - mask->y);
    mask->stride = mask->width;

    const float inv_det = 1.0f / det;
    const float mx = by * inv_det, my = -ay * inv_det;
    const float nx = -bx * inv_det, ny = ax * inv_det;
    const float lower_open = open * (2.0f - open);
    const float local_x_scale = hypotf(ax, bx);
    const float local_y_scale = hypotf(ay, by);
    const float sx = (float)mask->x + 0.5f - ox;
    for (unsigned y = 0; y < mask->height; ++y) {
        const float sy = (float)mask->y + y + 0.5f - oy;
        float x_local = mx * sx + my * sy;
        float y_local = nx * sx + ny * sy;
        for (unsigned x = 0; x < mask->width; ++x, x_local += mx, y_local += nx) {
            const em_scene_eye_column_t column = sample_eye_column(clip, x_local);
            const float t = clampf((x_local - x0) / eye_span, 0.0f, 1.0f);
            const float closed = column.closed_y + (column.happy_y - column.closed_y) * smile;
            const float dy_lid = eye_lid_dy(clip, &column, x_local, open, closed, brow_inner_raise);
            const float top = fmaxf(column.upper_y, column.upper_y + dy_lid);
            const float lift_arch = 0.16f * lower_lid_lift * eye_h * sinf(3.14159265f * t);
            const float lower_y = column.lower_y - lift_arch;
            const float bottom = fminf(lower_y, closed + lower_open * (lower_y - closed));
            const float h_edge = fminf(x_local - x0, x1 - x_local) * local_x_scale;
            const float v_top = (y_local - top) * local_y_scale;
            const float v_bot = (bottom - y_local) * local_y_scale * (lower_lid_lift > 0.1f ? 0.80f : 1.0f);
            const float v_edge = fminf(v_top, v_bot);
            const float coverage = fminf(0.5f + fminf(h_edge, v_edge), (bottom - top) * local_y_scale);
            clip->coverage[y * mask->stride + x] = (uint8_t)(clampf(coverage, 0.0f, 1.0f) * 255.0f + 0.5f);
        }
    }
    player->stats.mask_rebuilds++;
}

static esp_err_t commit_geometry(em_scene_player_t *player);

static void swap_pose_channels(em_scene_player_t *player)
{
    for (unsigned i = 0; i < player->pose_edit_count; ++i) {
        em_scene_pose_edit_t *edit = &player->pose_edits[i];
        float saved = player->action_rt.channels[edit->channel];
        player->action_rt.channels[edit->channel] = edit->value;
        edit->value = saved;
    }
}

esp_err_t em_scene_player_commit_pose(em_scene_player_t *player,
                                      const em_scene_pose_edit_t *edits, size_t count)
{
    if (!player || !player->asset || count > EM_SCENE_MAX_POSE_EDITS ||
        (count && (!edits || !player->asset->actions))) return ESP_ERR_INVALID_ARG;
    const em_action_asset_t *actions = player->asset->actions;
    for (size_t i = 0; i < count; ++i) {
        if (edits[i].channel >= actions->channel_count || !isfinite(edits[i].value))
            return ESP_ERR_INVALID_ARG;
        for (size_t j = 0; j < i; ++j)
            if (edits[j].channel == edits[i].channel) return ESP_ERR_INVALID_ARG;
    }
    for (size_t i = 0; i < count; ++i) {
        em_scene_pose_edit_t edit = edits[i];
        if (edit.additive) edit.value += player->action_rt.channels[edit.channel];
        player->pose_edits[i] = edit;
    }
    player->pose_face_dx = 0;
    player->pose_edit_count = (uint8_t)count;
    swap_pose_channels(player);
    esp_err_t err = commit_geometry(player);
    swap_pose_channels(player);
    if (err != ESP_OK) player->pose_edit_count = 0;
    return err;
}

esp_err_t em_scene_player_commit(em_scene_player_t *player)
{
    return em_scene_player_commit_pose(player, NULL, 0);
}

static esp_err_t commit_geometry(em_scene_player_t *player)
{
    if (!player || !player->asset) {
        return ESP_ERR_INVALID_ARG;
    }
    const em_scene_asset_t *a = player->asset;
    int64_t stage_start = em_clock_us();

    /* 1. Reset nodes to base transforms and rest points. */
    for (uint16_t ni = 0; ni < a->node_count; ni++) {
        const em_scene_node_t *nd = &a->nodes[ni];
        player->nodes[ni].tx = nd->base_tx;
        player->nodes[ni].ty = nd->base_ty;
        player->nodes[ni].rot = nd->base_rot;
        player->nodes[ni].sx = nd->base_sx != 0.0f ? nd->base_sx : 1.0f;
        player->nodes[ni].sy = nd->base_sy != 0.0f ? nd->base_sy : 1.0f;
    }
    player->parallax_x = 0.0f;
    player->parallax_y = 0.0f;
    memcpy(player->scratch_pts, a->rest_points, (size_t)a->point_count * sizeof(em_scene_point_t));
    if (player->part_visible) {
        memset(player->part_visible, 1U, a->part_count);
    }

    float clip_raw_sy[EM_SCENE_MAX_CLIPS];
    for (uint8_t i = 0; i < player->clip_count; i++) {
        clip_raw_sy[i] = 1.0f;
    }

    /* 2. Apply channel -> node bindings. */
    for (uint16_t bi = 0; bi < a->node_binding_count; bi++) {
        const em_scene_node_binding_t *nb = &a->node_bindings[bi];
        if (nb->channel_idx >= a->actions->channel_count) {
            continue;
        }
        float raw = player->action_rt.channels[nb->channel_idx];
        if (nb->abs_val) {
            raw = fabsf(raw);
        }
        float v = raw * nb->scale + nb->bias;
        if (nb->attr == EM_SCENE_ATTR_PARALLAX_X) {
            player->parallax_x = nb->additive ? (player->parallax_x + v) : v;
            continue;
        }
        if (nb->attr == EM_SCENE_ATTR_PARALLAX_Y) {
            player->parallax_y = nb->additive ? (player->parallax_y + v) : v;
            continue;
        }
        if (nb->node_idx < 0 || nb->node_idx >= (int16_t)a->node_count) {
            continue;
        }
        em_scene_node_state_t *ns = &player->nodes[nb->node_idx];
        switch (nb->attr) {
        case EM_SCENE_ATTR_TX:
            ns->tx = nb->additive ? (ns->tx + v) : v;
            break;
        case EM_SCENE_ATTR_TY:
            ns->ty = nb->additive ? (ns->ty + v) : v;
            break;
        case EM_SCENE_ATTR_ROT:
            ns->rot = nb->additive ? (ns->rot + v) : v;
            break;
        case EM_SCENE_ATTR_SX:
            ns->sx = nb->additive ? (ns->sx + v) : v;
            break;
        case EM_SCENE_ATTR_SY:
            ns->sy = nb->additive ? (ns->sy + v) : v;
            if (player->node_clip_slot[nb->node_idx] >= 0) {
                clip_raw_sy[player->node_clip_slot[nb->node_idx]] = ns->sy;
            }
            break;
        case EM_SCENE_ATTR_SY_MIN_PX: {
            float ch = player->action_rt.channels[nb->channel_idx];
            const em_scene_node_t *nd = &a->nodes[nb->node_idx];
            if (nd->part_idx >= 0 && a->parts[nd->part_idx].is_ellipse) {
                float ry = a->parts[nd->part_idx].ellipse[3];
                float raw_open = clampf(ch * nb->scale, 0.0f, 2.0f);
                float min_px = nb->bias > 0.0f ? nb->bias : 0.1f;
                ns->sy = (ry > 0.0f) ? (fmaxf(min_px, ry * raw_open) / ry) : raw_open;
                if (player->node_clip_slot[nb->node_idx] >= 0) {
                    clip_raw_sy[player->node_clip_slot[nb->node_idx]] = raw_open;
                }
            }
            break;
        }
        default:
            break;
        }
    }

    em_scene_face_signals_t face_sig = {0};
    if (a->face) {
        const em_scene_face_t *fc = a->face;
        face_eval_signals(player, &face_sig);
        if (fc->torso_node_idx >= 0) {
            em_scene_node_state_t *tns = &player->nodes[fc->torso_node_idx];
            tns->rot = face_sig.torso_lean;
            float turn_yaw = clampf(face_ch_val(player, fc->ch_yaw, 0.0f), -1.0f, 1.0f);
            if (fabsf(turn_yaw) > 0.001f) {
                tns->sx *= (1.0f - 0.08f * fabsf(turn_yaw));
                tns->tx += turn_yaw * 4.0f;
            }
        }
        if (fc->head_node_idx >= 0) {
            em_scene_node_state_t *hns = &player->nodes[fc->head_node_idx];
            hns->ty = face_sig.head_dy;
            hns->rot = face_sig.head_roll;
            hns->sx = 1.0f - fc->head_yaw_sx_loss * fabsf(face_sig.head_yaw);
            hns->sy = 1.0f - fc->head_squash_y_gain * face_sig.squash;
        }
        if (player->mouth_rest_part) {
            player->part_visible[player->mouth_rest_part - 1U] = face_sig.mouth_open < 0.04f &&
                face_sig.mouth_smile >= 0.0f && face_sig.mouth_round <= 0.05f &&
                face_sig.mouth_cat <= 0.02f && face_sig.mouth_wave <= 0.02f;
        }
        {
            const float happy_th = fc->eye_happy_threshold > 0.0f ? fc->eye_happy_threshold : 0.45f;
            for (unsigned s = 0; s < 2U; ++s) {
                if (player->wink_parts[s] && face_sig.happys[s] >= happy_th) {
                    player->part_visible[player->wink_parts[s] - 1U] = 1U;
                }
            }
        }
        if (player->mouth_lower_node) {
            player->nodes[player->mouth_lower_node - 1U].ty = face_sig.mouth_open * player->mouth_travel;
        }
        if (player->mouth_inside_node) {
            const uint16_t node = player->mouth_inside_node - 1U;
            player->nodes[node].sy = 0.34f + 0.66f * face_sig.mouth_open;
            if (a->nodes[node].part_idx >= 0) {
                player->part_visible[a->nodes[node].part_idx] = face_sig.mouth_open > 0.01f;
            }
        }
    }

    /* 3. Apply deformers in local part space before hierarchy transforms. */
    for (uint16_t di = 0; di < a->deformer_count; di++) {
        const em_scene_deformer_t *df = &a->deformers[di];
        if (df->node_idx >= a->node_count ||
            df->channel_idx >= a->actions->channel_count) {
            continue;
        }
        int16_t pidx = a->nodes[df->node_idx].part_idx;
        if (pidx < 0) {
            continue;
        }
        const em_scene_part_t *part = &a->parts[pidx];
        if (df->kind == EM_SCENE_DEFORM_CURVE_SPRING) {
            if (part->point_count < 2U) {
                continue;
            }
            float angle = player->action_rt.channels[df->channel_idx];
            float sa = sinf(angle);
            float ca = cosf(angle) - 1.0f;
            for (uint16_t j = 0; j < part->point_count; j++) {
                float w = (float)j / (float)(part->point_count - 1U);
                float wx = (df->x_pow == 2.0f) ? (w * w) : powf(w, df->x_pow);
                float wy = (df->y_pow == 1.0f) ? w : powf(w, df->y_pow);
                uint16_t pid = part->point_offset + j;
                player->scratch_pts[pid].x += sa * df->disp_x * wx;
                player->scratch_pts[pid].y += ca * df->disp_y * wy;
            }
        } else if (df->kind == EM_SCENE_DEFORM_MORPH && a->morph_deltas) {
            float weight = player->action_rt.channels[df->channel_idx] * df->morph_scale;
            if (weight == 0.0f) {
                continue;
            }
            uint16_t npts = df->morph_count < part->point_count ? df->morph_count : part->point_count;
            for (uint16_t j = 0; j < npts; j++) {
                uint16_t pid = part->point_offset + j;
                const em_scene_point_t *d = &a->morph_deltas[df->morph_offset + j];
                player->scratch_pts[pid].x += d->x * weight;
                player->scratch_pts[pid].y += d->y * weight;
            }
        }
    }

    if (a->face) {
        const em_scene_face_t *fc = a->face;
        if (fc->head_node_idx >= 0 && a->nodes[fc->head_node_idx].part_idx >= 0) {
            int16_t hp = a->nodes[fc->head_node_idx].part_idx;
            const em_scene_part_t *part = &a->parts[hp];
            float dx = face_sig.head_yaw * fc->head_yaw_px * fc->head_bg_yaw_gain;
            for (uint16_t j = 0; j < part->point_count; j++) {
                player->scratch_pts[part->point_offset + j].x += dx;
            }
        }
        if (fc->bangs_node_idx >= 0 && a->nodes[fc->bangs_node_idx].part_idx >= 0) {
            int16_t bp = a->nodes[fc->bangs_node_idx].part_idx;
            const em_scene_part_t *part = &a->parts[bp];
            float dx = face_sig.head_yaw * fc->head_yaw_px * fc->head_bangs_yaw_gain;
            for (uint16_t j = 0; j < part->point_count; j++) {
                player->scratch_pts[part->point_offset + j].x += dx;
            }
        }
        float dx_yaw = face_sig.head_yaw * fc->eye_yaw_px;
        float brow_raise = 0.0f;
        float brow_inner = 0.0f;
        float brow_curve = 0.0f;
        float brow_asym = 0.0f;
        if (fc->eyes[0].brow_part || fc->eyes[1].brow_part) {
            brow_raise = clampf(face_ch_val(player, fc->ch_brow_raise, 0.0f), -1.0f, 1.0f);
            brow_inner = clampf(face_ch_val(player, fc->ch_brow_inner_raise, 0.0f), -1.0f, 1.0f);
            brow_curve = clampf(face_ch_val(player, player->ch_brow_curve, 0.0f), -1.0f, 1.0f);
            brow_asym = clampf(face_ch_val(player, player->ch_brow_asym, 0.0f), -1.0f, 1.0f);
        }
        for (int s = 0; s < 2; s++) {
            const em_scene_face_eye_t *ed = &fc->eyes[s];
            if (ed->eye_node_idx < 0 || a->nodes[ed->eye_node_idx].part_idx < 0) {
                continue;
            }
            int16_t ep = a->nodes[ed->eye_node_idx].part_idx;
            int16_t ip = (ed->iris_node_idx >= 0) ? a->nodes[ed->iris_node_idx].part_idx : -1;
            bool show = (face_sig.opens[s] > fc->eye_open_threshold) &&
                        (face_sig.happys[s] < fc->eye_happy_threshold);
            if (ed->brow_part) {
                const em_scene_part_t *brow = &a->parts[ed->brow_part - 1U];
                const float side = s == 0 ? -1.0f : 1.0f;
                const float tilt = brow_inner * side * 0.31f;
                const float raise = brow_raise * 2.8f + brow_asym * side * 2.0f;
                const unsigned cols = brow->mesh_cols ? brow->mesh_cols : 1U;
                for (uint16_t j = 0; j < brow->point_count; ++j) {
                    em_scene_point_t *p = &player->scratch_pts[brow->point_offset + j];
                    const float u = (float)(j % (cols + 1U)) / cols;
                    p->y += tilt * (p->x - ed->center.x) - raise - 2.5f * brow_curve * sinf(3.14159265f * u);
                    p->x += dx_yaw;
                }
            }
            const int clip_slot = player->node_clip_slot[ed->eye_node_idx];
            const em_scene_clip_state_t *aperture = clip_slot >= 0 ? &player->clips[clip_slot] : NULL;
            if (aperture && aperture->eye_columns) {
                const float smile = eye_aperture_smile(player, &face_sig, (unsigned)s);
                const float open = clampf(face_sig.opens[s], 0.0f, 1.0f) * (1.0f - smile);
                const float eye_scale = eye_wide_scale(face_sig.opens[s]);
                const float eye_h = aperture->eye_ymax - aperture->eye_ymin;
                const float scale_cy = ed->center.y + 0.28f * eye_h;
                const em_scene_part_t *eye = &a->parts[ep];
                const em_scene_part_t *lid = &a->parts[ed->eyelid_part - 1U];
                const bool closed_lash = player->asset->face->tapered_lids && open <= fc->eye_open_threshold;
                if (closed_lash) {
                    player->part_visible[ed->eyelid_part - 1U] = 0;
                }
                player->part_visible[ep] = !closed_lash && open > 0.01f;
                for (uint16_t j = 0; j < eye->point_count; ++j) {
                    em_scene_point_t *p = &player->scratch_pts[eye->point_offset + j];
                    p->x += dx_yaw;
                    p->y = scale_cy + (p->y - scale_cy) * eye_scale;
                }
                for (uint16_t j = 0; j < lid->point_count; ++j) {
                    em_scene_point_t *p = &player->scratch_pts[lid->point_offset + j];
                    const em_scene_eye_column_t column = sample_lid_column(aperture, p->x);
                    const float closed = column.closed_y + (column.happy_y - column.closed_y) * smile;
                    if (player->asset->face->tapered_lids) {
                        // Narrow the painted upper lash as the two eyelids meet.
                        const float blend = clampf((.8f - open) / .6f, 0.f, 1.f);
                        p->y += (column.lid_y - p->y) * (.42f * blend);
                    }
                    p->y += eye_lid_dy(aperture, &column, p->x, open, closed, face_sig.brow_inner_raise);
                    p->y = scale_cy + (p->y - scale_cy) * eye_scale;
                    p->x += dx_yaw;
                }
                if (ip >= 0) {
                    const em_scene_part_t *iris = &a->parts[ip];
                    const float wide_lift = -0.35f * (eye_scale - 1.0f) * eye_h;
                    player->part_visible[ip] = player->part_visible[ep];
                    for (uint16_t j = 0; j < iris->point_count; ++j) {
                        em_scene_point_t *p = &player->scratch_pts[iris->point_offset + j];
                        p->x = ed->center.x + (p->x - ed->center.x) * face_sig.pupil_scale +
                               dx_yaw + face_sig.gaze_x * fc->gaze_x_px;
                        p->y = ed->center.y + (p->y - ed->center.y) * face_sig.pupil_scale +
                               face_sig.gaze_y * fc->gaze_y_px + wide_lift;
                    }
                }
                continue;
            }
            if (ed->eyelid_part) {
                const uint16_t lid_idx = ed->eyelid_part - 1U;
                const em_scene_part_t *lid = &a->parts[lid_idx];
                player->part_visible[lid_idx] = show;
                if (show) {
                    for (uint16_t j = 0; j < lid->point_count; ++j) {
                        em_scene_point_t *p = &player->scratch_pts[lid->point_offset + j];
                        p->x += dx_yaw;
                        p->y = ed->center.y + (p->y - ed->center.y) * face_sig.opens[s];
                    }
                }
            }
            if (!show) {
                player->part_visible[ep] = 0U;
                if (ip >= 0) {
                    player->part_visible[ip] = 0U;
                }
                continue;
            }
            const em_scene_part_t *pe = &a->parts[ep];
            for (uint16_t j = 0; j < pe->point_count; j++) {
                uint16_t pid = pe->point_offset + j;
                player->scratch_pts[pid].x += dx_yaw;
                player->scratch_pts[pid].y = ed->center.y + (player->scratch_pts[pid].y - ed->center.y) * face_sig.opens[s];
            }
            if (ip >= 0) {
                const em_scene_part_t *pi = &a->parts[ip];
                for (uint16_t j = 0; j < pi->point_count; j++) {
                    uint16_t pid = pi->point_offset + j;
                    player->scratch_pts[pid].x = ed->center.x +
                                                 (player->scratch_pts[pid].x - ed->center.x) * face_sig.pupil_scale +
                                                 dx_yaw + face_sig.gaze_x * fc->gaze_x_px;
                    player->scratch_pts[pid].y = ed->center.y +
                                                 ((player->scratch_pts[pid].y - ed->center.y) * face_sig.pupil_scale +
                                                  face_sig.gaze_y * fc->gaze_y_px) *
                                                 face_sig.opens[s];
                }
            }
        }
    }

    /* 4. Solve node world transforms in topological order. */
    uint64_t solved_ik = 0;
    for (uint16_t i = 0; i < a->node_count; i++) {
        uint16_t ni = player->eval_order[i];
        if (solved_ik & (UINT64_C(1) << ni)) continue;
        const em_scene_node_t *nd = &a->nodes[ni];
        const em_scene_mat_t parent = nd->parent >= 0 ? player->nodes[nd->parent].world : mat_identity();
        for (uint16_t j = 0; j < a->ik_binding_count; ++j) {
            const em_scene_ik_binding_t *binding = &a->ik_bindings[j];
            if (binding->upper != ni) continue;
            solve_ik_binding(player, binding, parent);
            solved_ik |= (UINT64_C(1) << ni) | (UINT64_C(1) << binding->lower) |
                         (UINT64_C(1) << binding->tip);
            break;
        }
        if (solved_ik & (UINT64_C(1) << ni)) continue;
        if (nd->parent >= 0 && nd->ignore_parent_rot_scale) {
            player->nodes[ni].world = node_pivot_only_world(nd, &player->nodes[ni],
                                                            parent,
                                                            player->parallax_x, player->parallax_y);
        } else {
            em_scene_mat_t local = node_local_mat(nd, &player->nodes[ni],
                                                  player->parallax_x, player->parallax_y);
            player->nodes[ni].world = nd->parent >= 0 ? mat_mul(parent, local) : local;
        }
    }

    /* 4b. Evaluate world-space band-shift deformers and 2-bone IK/spring chains. */
    em_scene_mat_t ident = mat_identity();
    uint8_t band_world_done[EM_MOTION_PLAYER_MAX_SEGMENTS];
    memset(band_world_done, 0, a->part_count);
    for (uint16_t di = 0; di < a->deformer_count; di++) {
        const em_scene_deformer_t *df = &a->deformers[di];
        if (df->kind != EM_SCENE_DEFORM_BAND_SHIFT ||
            df->node_idx >= a->node_count ||
            df->channel_idx >= a->actions->channel_count) {
            continue;
        }
        int16_t pidx = a->nodes[df->node_idx].part_idx;
        if (pidx < 0 || a->parts[pidx].point_count == 0U) {
            continue;
        }
        const em_scene_part_t *part = &a->parts[pidx];
        if (!band_world_done[pidx]) {
            em_scene_mat_t nw = player->nodes[df->node_idx].world;
            for (uint16_t j = 0; j < part->point_count; j++) {
                uint16_t pid = part->point_offset + j;
                player->scratch_pts[pid] = mat_apply(nw, player->scratch_pts[pid].x,
                                                     player->scratch_pts[pid].y);
            }
            band_world_done[pidx] = 1U;
        }
        float y0 = a->rest_points[part->point_offset].y;
        float y1 = y0;
        for (uint16_t j = 1; j < part->point_count; j++) {
            float ry = a->rest_points[part->point_offset + j].y;
            if (ry < y0) { y0 = ry; }
            if (ry > y1) { y1 = ry; }
        }
        float span = fmaxf(1.0f, y1 - y0);
        float denom = fmaxf(1e-4f, 1.0f - df->disp_x);
        float shift = player->action_rt.channels[df->channel_idx] * df->disp_y;
        for (uint16_t j = 0; j < part->point_count; j++) {
            uint16_t pid = part->point_offset + j;
            float v = clampf((a->rest_points[pid].y - y0) / span, 0.0f, 1.0f);
            float w = smooth01((v - df->disp_x) / denom);
            player->scratch_pts[pid].x += shift * w;
        }
    }
    for (uint16_t ci = 0; ci < a->chain_count; ci++) {
        const em_scene_chain_t *ch = &a->chains[ci];
        int16_t pidx = a->nodes[ch->node_idx].part_idx;
        if (pidx < 0) {
            continue;
        }
        const em_scene_part_t *part = &a->parts[pidx];
        em_scene_mat_t pm = (ch->parent_node_idx >= 0)
                            ? player->nodes[ch->parent_node_idx].world
                            : ident;
        em_scene_point_t p0, p1, p2;
        if (ch->kind == EM_SCENE_CHAIN_SPRING) {
            float sp = (ch->ch_spring != UINT16_MAX) ? player->action_rt.channels[ch->ch_spring] : 0.0f;
            float abs_sp = fabsf(sp);
            if (ch->aux_node_idx >= 0) {
                em_scene_mat_t am = player->nodes[ch->aux_node_idx].world;
                p0 = mat_apply(am, ch->rest[0].x, ch->rest[0].y);
                em_scene_point_t p_root = mat_apply(pm, ch->rest[0].x, ch->rest[0].y);
                float dx = p0.x - p_root.x, dy = p0.y - p_root.y;
                p1 = mat_apply(pm, ch->rest[1].x, ch->rest[1].y);
                p2 = mat_apply(pm, ch->rest[2].x, ch->rest[2].y);
                p1.x += ch->p1_aux_mix * dx + ch->p1_dx_gain * sp;
                p1.y += ch->p1_aux_mix * dy + ch->p1_dy_gain * sp;
                p2.x += ch->p2_aux_mix * dx + ch->p2_dx_gain * sp + ch->p2_abs_dx_gain * abs_sp;
                p2.y += ch->p2_aux_mix * dy + ch->p2_dy_gain * sp + ch->p2_abs_dy_gain * abs_sp;
            } else {
                p0 = mat_apply(pm, ch->rest[0].x, ch->rest[0].y);
                p1 = mat_apply(pm, ch->rest[1].x + ch->p1_dx_gain * sp, ch->rest[1].y + ch->p1_dy_gain * sp);
                p2 = mat_apply(pm,
                               ch->rest[2].x + ch->p2_dx_gain * sp + ch->p2_abs_dx_gain * abs_sp,
                               ch->rest[2].y + ch->p2_dy_gain * sp + ch->p2_abs_dy_gain * abs_sp);
            }
            eval_chain_skin(&player->chain_skins[ci], p0, p1, p2,
                            &player->scratch_pts[part->point_offset]);
        } else {
            float tx = (ch->ch_tgt_x != UINT16_MAX) ? player->action_rt.channels[ch->ch_tgt_x] : 0.0f;
            float ty = (ch->ch_tgt_y != UINT16_MAX) ? player->action_rt.channels[ch->ch_tgt_y] : 0.0f;
            em_scene_point_t tgt = {ch->rest[2].x + tx, ch->rest[2].y + ty};
            em_scene_point_t root_cur = mat_apply(pm, ch->rest[0].x, ch->rest[0].y);
            float limb_pose = (ch->has_limb_pose && ch->ch_limb_pose != UINT16_MAX)
                              ? clampf(player->action_rt.channels[ch->ch_limb_pose], 0.0f, 1.0f)
                              : 0.0f;
            const float raise = ch->ch_raise != UINT16_MAX
                ? clampf(player->action_rt.channels[ch->ch_raise], 0.0f, 1.0f) : 0.0f;
            limb_pose *= 1.0f - raise;
            bool authored_pose = limb_pose >= 1.0f;

            if (authored_pose) {
                p0 = root_cur;
            } else if (ch->ch_raise != UINT16_MAX) {
                float swing = (ch->ch_swing != UINT16_MAX) ? player->action_rt.channels[ch->ch_swing] : 0.0f;
                if (raise >= 0.25f) {
                    pose_raised_arm(ch, pm, raise, swing, &p0, &p1, &p2);
                } else {
                    pose_limb_ik(ch, root_cur, tgt, &p0, &p1, &p2);
                    if (raise > 0.0f) {
                        em_scene_point_t fp0, fp1, fp2;
                        pose_raised_arm(ch, pm, raise, swing, &fp0, &fp1, &fp2);
                        float w = smooth01(raise / 0.25f);
                        p0.x += (fp0.x - p0.x) * w;
                        p0.y += (fp0.y - p0.y) * w;
                        p1.x += (fp1.x - p1.x) * w;
                        p1.y += (fp1.y - p1.y) * w;
                        p2.x += (fp2.x - p2.x) * w;
                        p2.y += (fp2.y - p2.y) * w;
                    }
                }
            } else {
                pose_limb_ik(ch, root_cur, tgt, &p0, &p1, &p2);
            }

            if (limb_pose > 0.0f) {
                blend_limb_pose(player, ch, limb_pose, tgt, &p1, &p2);
            }
            float shoe_level = (ch->ch_shoe_level != UINT16_MAX)
                               ? player->action_rt.channels[ch->ch_shoe_level]
                               : (ch->is_leg ? 1.0f : 0.0f);
            float roll = (shoe_level > 0.5f && ch->has_shoe_roll && ch->ch_shoe_roll != UINT16_MAX)
                         ? (limb_pose * player->action_rt.channels[ch->ch_shoe_roll]) : 0.0f;
            if (ch->is_leg && ch->upper_part) {
                place_sleeve(player, ch->upper_part - 1U, ch->rest[0], ch->rest[1], p0, p1);
                place_sleeve(player, a->nodes[ch->node_idx].part_idx, ch->rest[1], ch->rest[2], p1, p2);
                if (ch->has_hand_parts) {
                    place_shoe(player, ch->hand_parts[0], ch->rest[2], p2, roll);
                }
                continue;
            }
            if (ch->is_leg && ch->rigid_end &&
                ch->rest[0].y < ch->rest[1].y && ch->rest[1].y < ch->shoe_sock_y) {
                project_leg_with_rigid_shoe(ch, &a->rest_points[part->point_offset], part->point_count,
                                            p0, p1, p2, roll, &player->scratch_pts[part->point_offset]);
                continue;
            }
            const em_scene_chain_held_t *hl = player->chain_held ? &player->chain_held[ci] : NULL;
            const bool reach_swap = !ch->is_leg && ch->has_hand_parts && hl &&
                                    hl->ch_arm_reach != UINT16_MAX &&
                                    player->action_rt.channels[hl->ch_arm_reach] >= 0.5f;
            if (reach_swap) {
                if (ch->upper_part) {
                    player->part_visible[ch->upper_part - 1U] = 0U;
                }
                player->part_visible[a->nodes[ch->node_idx].part_idx] = 0U;
                player->part_visible[ch->hand_parts[0]] = 0U;
                const float angle = hl->ch_wrist_roll != UINT16_MAX
                                        ? player->action_rt.channels[hl->ch_wrist_roll]
                                        : 0.0f;
                const float scale = hl->ch_wrist_scale != UINT16_MAX
                                        ? clampf(player->action_rt.channels[hl->ch_wrist_scale], 0.5f, 1.75f)
                                        : 1.0f;
                place_reach_perspective(player, ch->hand_parts[1], ch->rest[0], p0, angle, scale);
                if (ch->held_part) {
                    const float c = cosf(angle) * scale;
                    const float s = sinf(angle) * scale;
                    const float ox = ch->rest[2].x - ch->rest[0].x + tx;
                    const float oy = ch->rest[2].y - ch->rest[0].y + ty;
                    const em_scene_point_t held_pose = {p0.x + c * ox - s * oy, p0.y + s * ox + c * oy};
                    place_reach_layer(player, ch->held_part - 1U, ch->rest[2], held_pose, angle, scale);
                    blend_released_prop(player, ci);
                }
                continue;
            }
            if (ch->upper_part) {
                place_sleeve(player, ch->upper_part - 1U, ch->rest[0], ch->rest[1], p0, p1);
                place_sleeve(player, a->nodes[ch->node_idx].part_idx, ch->rest[1], ch->rest[2], p1, p2);
            } else if (!authored_pose || !ch->is_leg) {
                eval_chain_skin(&player->chain_skins[ci], p0, p1, p2,
                                &player->scratch_pts[part->point_offset]);
            }
            if (!ch->is_leg && ch->held_part) {
                place_hand_layer(player, ci, ch->held_part - 1U, p1, p2);
                blend_released_prop(player, ci);
            }
            if (ch->has_hand_curl) {
                const float curl = clampf(player->action_rt.channels[ch->ch_hand_curl], 0.0f, 1.0f);
                if (ch->has_hand_parts) {
                    place_hand(player, ci, p1, p2, curl >= 0.5f);
                } else if (curl > 0.0f) {
                    curl_hand(ch, &a->rest_points[part->point_offset], part->point_count,
                              p1, p2, curl, &player->scratch_pts[part->point_offset]);
                }
            }
            if (!ch->is_leg && ch->rigid_end && !ch->upper_part) {
                unfold_sleeve(part, &a->rest_points[part->point_offset], ch, p0, p2,
                              &player->scratch_pts[part->point_offset]);
            }
            if (ch->is_leg && limb_pose > 0.0f) {
                project_leg_skin(&a->rest_points[part->point_offset], part->point_count,
                                 ch, p0, p1, p2, limb_pose,
                                 &player->scratch_pts[part->point_offset]);
            }
            if (shoe_level > 0.5f) {
                pose_shoe(ch, &a->rest_points[part->point_offset],
                          part->point_count, p2, roll,
                          &player->scratch_pts[part->point_offset]);
            }
        }
    }

    uint8_t ab_seen[EM_MOTION_PLAYER_MAX_SEGMENTS];
    memset(ab_seen, 0, a->part_count);
    for (uint16_t i = 0; i < a->anchor_blend_count; ++i) {
        const em_scene_anchor_blend_t *blend = &a->anchor_blends[i];
        const int16_t pidx = a->nodes[blend->node].part_idx;
        const em_scene_part_t *part = &a->parts[pidx];
        const bool chained = (ab_seen[pidx] != 0U);
        ab_seen[pidx] = 1U;
        const em_scene_mat_t first = player->nodes[blend->first].world;
        const em_scene_mat_t second = player->nodes[blend->second].world;
        const bool weighted = blend->weight_channel != 0U;
        const float weight = weighted
            ? clampf(player->action_rt.channels[blend->weight_channel - 1U], 0.f, 1.f) : 0.f;
        if (weighted && chained) {
            if (weight > 0.f) {
                for (uint16_t j = 0; j < part->point_count; ++j) {
                    const uint16_t pid = part->point_offset + j;
                    const em_scene_point_t rest = a->rest_points[pid];
                    const em_scene_point_t target = mat_apply(second, rest.x, rest.y);
                    em_scene_point_t *point = &player->scratch_pts[pid];
                    point->x += weight * (target.x - point->x);
                    point->y += weight * (target.y - point->y);
                }
            }
            continue;
        }
        const em_scene_point_t pivot = node_pivot(&a->nodes[blend->node]);
        const float dx = blend->to.x - blend->from.x;
        const float dy = blend->to.y - blend->from.y;
        const float inv = weighted ? 0.f : 1.f / (dx * dx + dy * dy);
        const float det1 = first.m[0] * first.m[4] - first.m[1] * first.m[3];
        const float det2 = second.m[0] * second.m[4] - second.m[1] * second.m[3];
        const float theta1 = atan2f(first.m[3] - first.m[1], first.m[0] + first.m[4]);
        const float theta2 = atan2f(second.m[3] - second.m[1], second.m[0] + second.m[4]);
        float dtheta = theta2 - theta1;
        if (dtheta > 3.14159265f) { dtheta -= 6.28318530f; }
        if (dtheta < -3.14159265f) { dtheta += 6.28318530f; }
        const bool use_polar = (det1 > 1e-6f && det2 > 1e-6f && fabsf(dtheta) > 1e-3f);
        float u1[4] = {1.f, 0.f, 0.f, 1.f};
        float u2[4] = {1.f, 0.f, 0.f, 1.f};
        if (use_polar) {
            const float c1 = cosf(theta1), s1 = sinf(theta1);
            const float c2 = cosf(theta2), s2 = sinf(theta2);
            /* U_k = R(-theta_k) * L_k, exact for any orientation-preserving 2x2 affine matrix. */
            u1[0] =  c1 * first.m[0] + s1 * first.m[3];
            u1[1] =  c1 * first.m[1] + s1 * first.m[4];
            u1[2] = -s1 * first.m[0] + c1 * first.m[3];
            u1[3] = -s1 * first.m[1] + c1 * first.m[4];
            u2[0] =  c2 * second.m[0] + s2 * second.m[3];
            u2[1] =  c2 * second.m[1] + s2 * second.m[4];
            u2[2] = -s2 * second.m[0] + c2 * second.m[3];
            u2[3] = -s2 * second.m[1] + c2 * second.m[4];
        }
        for (uint16_t j = 0; j < part->point_count; ++j) {
            const uint16_t pid = part->point_offset + j;
            const em_scene_point_t rest = a->rest_points[pid];
            const float u = weighted ? weight : clampf(((rest.x - blend->from.x) * dx +
                                    (rest.y - blend->from.y) * dy) * inv, 0.f, 1.f);
            if (chained && u <= 0.f) {
                continue;
            }
            const em_scene_point_t local = chained ? rest : player->scratch_pts[pid];
            const float t = weighted ? u : smooth01(u);
            if (t <= 0.f) {
                player->scratch_pts[pid] = mat_apply(first, local.x, local.y);
            } else if (t >= 1.f) {
                player->scratch_pts[pid] = mat_apply(second, local.x, local.y);
            } else if (!use_polar) {
                const em_scene_point_t p = mat_apply(first, local.x, local.y);
                const em_scene_point_t q = mat_apply(second, local.x, local.y);
                player->scratch_pts[pid] = (em_scene_point_t){p.x + (q.x - p.x) * t, p.y + (q.y - p.y) * t};
            } else {
                const float cx = weighted ? pivot.x : blend->from.x + dx * u;
                const float cy = weighted ? pivot.y : blend->from.y + dy * u;
                const em_scene_point_t cp = mat_apply(first, cx, cy);
                const em_scene_point_t cq = mat_apply(second, cx, cy);
                const float ox = cp.x + (cq.x - cp.x) * t;
                const float oy = cp.y + (cq.y - cp.y) * t;
                const float vx = local.x - cx;
                const float vy = local.y - cy;
                const float m0 = u1[0] + (u2[0] - u1[0]) * t;
                const float m1 = u1[1] + (u2[1] - u1[1]) * t;
                const float m2 = u1[2] + (u2[2] - u1[2]) * t;
                const float m3 = u1[3] + (u2[3] - u1[3]) * t;
                const float sx = m0 * vx + m1 * vy;
                const float sy = m2 * vx + m3 * vy;
                const float ang = theta1 + dtheta * t;
                const float ca = cosf(ang), sa = sinf(ang);
                player->scratch_pts[pid] = (em_scene_point_t){
                    ox + ca * sx - sa * sy,
                    oy + sa * sx + ca * sy,
                };
            }
        }
    }

    /* 5. Update clip masks and bind them to target segment objects. */
    int64_t mask_start = em_clock_us();
    for (uint8_t slot = 0; slot < player->clip_count; slot++) {
        em_scene_clip_state_t *clip = &player->clips[slot];
        if (clip->eye_columns) {
            const float smile = eye_aperture_smile(player, &face_sig, clip->eye_side);
            const float open = clampf(face_sig.opens[clip->eye_side], 0.0f, 1.0f) * (1.0f - smile);
            const float eye_scale = eye_wide_scale(face_sig.opens[clip->eye_side]);
            const float eye_h = clip->eye_ymax - clip->eye_ymin;
            const float scale_cy = a->face->eyes[clip->eye_side].center.y + 0.28f * eye_h;
            update_eye_aperture(player, clip, open, smile,
                                face_sig.head_yaw * a->face->eye_yaw_px, eye_scale,
                                scale_cy, face_sig.lower_lid_lift, face_sig.brow_inner_raise);
        } else {
            update_clip_mask(player, slot, clip_raw_sy[slot]);
        }
    }
    for (uint16_t ni = 0; ni < a->node_count; ni++) {
        const em_scene_node_t *nd = &a->nodes[ni];
        if (nd->part_idx >= 0 && nd->clip_node_idx >= 0) {
            int8_t slot = player->node_clip_slot[nd->clip_node_idx];
            if (slot >= 0) {
                esp_err_t cerr = em_mesh_img_set_clip(player->motion_player.seg_objs[nd->part_idx],
                                                      &player->clips[slot].clip);
                if (cerr != ESP_OK) {
                    return cerr;
                }
            }
        }
    }
    player->stats.mask_us += (uint64_t)(em_clock_us() - mask_start);

    /* 5b. Evaluate cross-view standalone L4 detached props (held_l / held_r). */
    apply_standalone_detached_props(player);

    /* 6. Transform control points to Q8 and commit to em_motion_player. */
    for (uint16_t pi = 0; pi < a->part_count; pi++) {
        const em_scene_part_t *part = &a->parts[pi];
        bool world_done = (player->part_world_deformed && player->part_world_deformed[pi] != 0U);
        int16_t ni = player->part_to_node[pi];
        em_scene_mat_t w = (!world_done && ni >= 0) ? player->nodes[ni].world : ident;
        for (uint16_t j = 0; j < part->point_count; j++) {
            uint16_t pid = part->point_offset + j;
            em_scene_point_t tp = world_done
                                  ? player->scratch_pts[pid]
                                  : mat_apply(w, player->scratch_pts[pid].x, player->scratch_pts[pid].y);
            player->commit_q8[pid] = (em_mesh_img_point_q8_t){
                (int32_t)lroundf(tp.x * 256.0f),
                (int32_t)lroundf(tp.y * 256.0f),
            };
        }
    }

    esp_err_t err = em_motion_player_commit_q8(&player->motion_player, player->commit_q8, a->point_count);
    if (err == ESP_OK && player->part_visible) {
        em_scene_presentation_commit(player);
        for (uint16_t pi = 0; pi < a->part_count; pi++) {
            bool vis = player->part_visible[pi] && (!player->part_hidden || !player->part_hidden[pi]);
            if (!vis && player->motion_player.seg_objs[pi]) {
                em_obj_set_visible(player->motion_player.seg_objs[pi], false);
            }
        }
    }
    player->stats.geometry_us += (uint64_t)(em_clock_us() - stage_start);
    return err;
}

static void draw_four_point_star(float cx, float cy, float outer_r, float inner_r,
                                 uint16_t color, uint8_t alpha)
{
    em_vg_path_begin();
    em_vg_move_to(cx, cy - outer_r);
    em_vg_quad_to(cx + inner_r, cy - inner_r, cx + outer_r, cy);
    em_vg_quad_to(cx + inner_r, cy + inner_r, cx, cy + outer_r);
    em_vg_quad_to(cx - inner_r, cy + inner_r, cx - outer_r, cy);
    em_vg_quad_to(cx - inner_r, cy - inner_r, cx, cy - outer_r);
    em_vg_close();
    em_vg_fill(color, alpha);
}

// Draw from the inner corner outwards, with a soft arch and a fine outer flick.
static void draw_tapered_lid(const em_scene_face_t *face, unsigned side, float smile)
{
    const float x = face->eyes[side].center.x;
    const float y = face->eyes[side].center.y + .20f * face->eye_half_w;
    const float w = (side ? 1.f : -1.f) * face->eye_half_w;
    const float h = face->eye_stroke * 1.18f;
    const float arch = (.27f - .80f * smile) * fabsf(w);
    em_vg_path_begin();
    em_vg_move_to(x - w, y);
    em_vg_cubic_to(x - .64f * w, y + arch - h, x + .36f * w, y + arch - 1.55f * h, x + .91f * w, y - h);
    em_vg_quad_to(x + 1.04f * w, y - .8f * h, x + 1.26f * w, y - 1.8f * h);
    em_vg_quad_to(x + 1.13f * w, y - .3f * h, x + .86f * w, y);
    em_vg_cubic_to(x + .32f * w, y + arch + .82f * h, x - .45f * w, y + arch + .55f * h, x - w, y);
    em_vg_close();
    em_vg_fill(face->lash_color, 245);
}

static void draw_face_overlay(em_scene_player_t *player, struct em_canvas *canvas)
{
    const em_scene_asset_t *a = player->asset;
    const em_scene_face_t *fc = a->face;
    em_scene_face_signals_t sig;
    face_eval_signals(player, &sig);

    bool has_eyes = (fc->eyes[0].eye_node_idx >= 0 || fc->eyes[1].eye_node_idx >= 0);
    bool has_fx = (sig.blush > 0.0f || sig.fx_tears > 0.02f || sig.fx_sparkle > 0.02f);
    if (fc->baked_mouth && !has_eyes && !has_fx) {
        return;
    }
    if (em_canvas_sync_vector_priv(canvas) != ESP_OK) {
        return;
    }

    float ox, oy, sc;
    player_view_mapping(player, &ox, &oy, &sc);
    em_scene_mat_t m_view = {{sc, 0.0f, ox, 0.0f, sc, oy}};
    em_scene_mat_t m_head = (fc->head_node_idx >= 0)
                            ? player->nodes[fc->head_node_idx].world
                            : mat_identity();
    em_scene_mat_t m_yaw = {{1.0f, 0.0f, sig.head_yaw * fc->eye_yaw_px, 0.0f, 1.0f, 0.0f}};
    em_scene_mat_t m_tot = mat_mul(m_view, mat_mul(m_head, m_yaw));
    em_vg_set_matrix((em_vg_mat_t){
        m_tot.m[0], m_tot.m[3], m_tot.m[1], m_tot.m[4], m_tot.m[2], m_tot.m[5],
    });

    float ew = fc->eye_half_w;
    if (sig.blush > 0.0f) {
        uint8_t alpha = (uint8_t)lroundf(sig.blush * fc->blush_max_alpha);
        for (int side = 0; side < 2; side++) {
            em_vg_path_begin();
            em_vg_ellipse(fc->cheeks[side].x, fc->cheeks[side].y, fc->blush_rx, fc->blush_ry);
            em_vg_fill(fc->blush_color, alpha);
        }
        if (sig.blush > 0.45f) {
            float slash_t = clampf((sig.blush - 0.45f) / 0.55f, 0.0f, 1.0f);
            uint8_t slash_alpha = (uint8_t)lroundf(slash_t * 175.0f);
            uint16_t slash_col = em_vg_rgb(236, 118, 128);
            float sw = fmaxf(0.85f, ew * 0.085f);
            float step = ew * 0.28f;
            float dx = -ew * 0.11f;
            float dy = ew * 0.25f;
            for (int side = 0; side < 2; side++) {
                float bx = fc->cheeks[side].x;
                float by = fc->cheeks[side].y;
                if (fc->eyes[side].eye_node_idx >= 0) {
                    bx = fc->eyes[side].center.x + (side == 0 ? -0.18f : 0.18f) * ew;
                    by = fmaxf(by, fc->eyes[side].center.y + ew * 1.18f);
                }
                for (int k = -1; k <= 1; k++) {
                    float sx0 = bx + (float)k * step - dx * 0.5f;
                    float sy0 = by - dy * 0.5f;
                    em_vg_stroke_line(sx0, sy0, sx0 + dx, sy0 + dy, sw, slash_col, slash_alpha);
                }
            }
        }
    }

    for (int s = 0; s < 2; s++) {
        if (fc->eyes[s].eye_node_idx < 0) {
            continue;
        }
        const int clip_slot = player->node_clip_slot[fc->eyes[s].eye_node_idx];
        if (clip_slot >= 0 && player->clips[clip_slot].eye_columns) {
            if (player->asset->face->tapered_lids) {
                float smile = eye_aperture_smile(player, &sig, s);
                float open = clampf(sig.opens[s], 0.f, 1.f) * (1.f - smile);
                if (open <= fc->eye_open_threshold) {
                    draw_tapered_lid(fc, s, smile);
                }
            }
            continue;
        }
        float ex = fc->eyes[s].center.x;
        float ey = fc->eyes[s].center.y;
        if (sig.happys[s] >= fc->eye_happy_threshold) {
            em_vg_stroke_cubic(ex - ew, ey + 2.0f, ex - ew * 0.375f, ey - 10.0f,
                               ex + ew * 0.375f, ey - 10.0f, ex + ew, ey + 2.0f,
                               fc->eye_stroke, fc->eye_stroke, fc->lash_color, 255);
        } else if (sig.opens[s] <= fc->eye_open_threshold) {
            em_vg_stroke_cubic(ex - ew, ey + 1.0f, ex - ew * 0.375f, ey + 6.0f,
                               ex + ew * 0.375f, ey + 6.0f, ex + ew, ey + 1.0f,
                               fc->eye_stroke, fc->eye_stroke, fc->lash_color, 255);
        }
    }

    /* Delicate lower-lid crease when cheek/lower lid lifts (shy / worried) so bottom clip looks soft & natural. */
    if (sig.lower_lid_lift > 0.18f) {
        const uint8_t rim_a = (uint8_t)lroundf(78.0f * clampf((sig.lower_lid_lift - 0.18f) / 0.82f, 0.0f, 1.0f));
        const uint16_t rim_col = em_vg_rgb(198, 134, 118);
        for (int s = 0; s < 2; s++) {
            if (fc->eyes[s].eye_node_idx < 0 ||
                sig.opens[s] <= fc->eye_open_threshold ||
                sig.happys[s] >= fc->eye_happy_threshold) {
                continue;
            }
            const int clip_slot = player->node_clip_slot[fc->eyes[s].eye_node_idx];
            if (clip_slot < 0 || !player->clips[clip_slot].eye_columns) {
                continue;
            }
            const em_scene_clip_state_t *ap = &player->clips[clip_slot];
            const float eye_h = ap->eye_ymax - ap->eye_ymin;
            const float ex = fc->eyes[s].center.x;
            const float lx0 = ex - ew * 0.72f;
            const float lx1 = ex + ew * 0.72f;
            const float base_y = ap->eye_ymax - 0.14f * sig.lower_lid_lift * eye_h;
            const float arch = 2.0f * sig.lower_lid_lift;
            em_vg_stroke_cubic(lx0, base_y + 0.8f,
                               ex - ew * 0.28f, base_y - arch,
                               ex + ew * 0.28f, base_y - arch,
                               lx1, base_y + 0.8f,
                               0.62f, 0.62f, rim_col, rim_a);
        }
    }

    const float fx_open_th = fc->eye_open_threshold > 0.0f ? fc->eye_open_threshold : 0.45f;
    const float fx_happy_th = fc->eye_happy_threshold > 0.0f ? fc->eye_happy_threshold : 0.45f;

    if (sig.fx_sparkle > 0.02f && ew > 0.5f) {
        uint8_t halo_a = (uint8_t)lroundf(165.0f * sig.fx_sparkle);
        uint8_t core_a = (uint8_t)lroundf(245.0f * sig.fx_sparkle);
        uint16_t halo_col = em_vg_rgb(255, 240, 170);
        float outer_r = ew * 0.34f * (0.65f + 0.35f * sig.fx_sparkle);
        for (int s = 0; s < 2; s++) {
            const bool has_eye_pos = (fc->eyes[s].eye_node_idx >= 0) ||
                                     (fc->eyes[s].center.x > 0.5f || fc->eyes[s].center.y > 0.5f);
            if (!has_eye_pos ||
                sig.opens[s] <= fx_open_th ||
                sig.happys[s] >= fx_happy_th) {
                continue;
            }
            float px = fc->eyes[s].center.x + sig.gaze_x * fc->gaze_x_px;
            float py = fc->eyes[s].center.y + sig.gaze_y * fc->gaze_y_px;
            float dir = (s == 0 ? 1.0f : -1.0f);
            /* Sit cleanly inside the lower-inner iris crescent so it enhances rather than clobbers painted highlights. */
            float sx = px + dir * ew * 0.05f;
            float sy = py + ew * 0.11f;
            draw_four_point_star(sx, sy, outer_r * 1.18f, outer_r * 0.27f, halo_col, halo_a);
            draw_four_point_star(sx, sy, outer_r * 0.82f, outer_r * 0.18f, 0xFFFF, core_a);
            draw_four_point_star(px - dir * ew * 0.24f, py + ew * 0.23f,
                                 outer_r * 0.42f, outer_r * 0.13f, 0xFFFF, (uint8_t)lroundf(220.0f * sig.fx_sparkle));
        }
    }

    if (sig.fx_tears > 0.02f && ew > 0.5f) {
        uint8_t pool_a = (uint8_t)lroundf(155.0f * sig.fx_tears);
        uint8_t rim_a = (uint8_t)lroundf(210.0f * sig.fx_tears);
        uint8_t drop_a = (uint8_t)lroundf(185.0f * sig.fx_tears);
        uint8_t spec_a = (uint8_t)lroundf(240.0f * sig.fx_tears);
        uint16_t pool_col = em_vg_rgb(190, 234, 255);
        uint16_t drop_col = em_vg_rgb(156, 218, 255);
        for (int s = 0; s < 2; s++) {
            const bool has_eye_pos = (fc->eyes[s].eye_node_idx >= 0) ||
                                     (fc->eyes[s].center.x > 0.5f || fc->eyes[s].center.y > 0.5f);
            if (!has_eye_pos ||
                sig.opens[s] <= fx_open_th ||
                sig.happys[s] >= fx_happy_th) {
                continue;
            }
            float ex = fc->eyes[s].center.x;
            float ey = fc->eyes[s].center.y;
            float side = (s == 0 ? -1.0f : 1.0f);
            /* Translucent watery meniscus along the lower-outer eyelid rim + crisp white specular glint. */
            em_vg_path_begin();
            em_vg_ellipse(ex + side * ew * 0.16f, ey + ew * 0.56f, ew * 0.46f, ew * 0.16f);
            em_vg_fill(pool_col, pool_a);
            em_vg_path_begin();
            em_vg_ellipse(ex + side * ew * 0.06f, ey + ew * 0.52f, ew * 0.19f, ew * 0.07f);
            em_vg_fill(0xFFFF, rim_a);

            /* Delicate glossy dewdrop hugging the outer lower eye corner (not floating down on the cheek). */
            float tx = ex + side * ew * 0.62f;
            float ty = ey + ew * 0.72f;
            float r = ew * 0.20f * (0.65f + 0.35f * sig.fx_tears);
            em_vg_path_begin();
            em_vg_move_to(tx, ty - r * 1.35f);
            em_vg_cubic_to(tx + r * 0.62f, ty - r * 0.45f, tx + r * 1.08f, ty + r * 0.20f, tx + r * 0.88f, ty + r * 0.70f);
            em_vg_cubic_to(tx + r * 0.54f, ty + r * 1.24f, tx - r * 0.54f, ty + r * 1.24f, tx - r * 0.88f, ty + r * 0.70f);
            em_vg_cubic_to(tx - r * 1.08f, ty + r * 0.20f, tx - r * 0.62f, ty - r * 0.45f, tx, ty - r * 1.35f);
            em_vg_close();
            em_vg_fill(drop_col, drop_a);
            em_vg_path_begin();
            em_vg_ellipse(tx - r * 0.24f, ty + r * 0.14f, r * 0.30f, r * 0.26f);
            em_vg_fill(0xFFFF, spec_a);
        }
    }

    if (fc->baked_mouth || (player->mouth_rest_part && player->part_visible[player->mouth_rest_part - 1U])) {
        return;
    }
    float mx = fc->mouth.x;
    float my = fc->mouth.y;
    if (sig.mouth_open < 0.04f && sig.mouth_round > 0.05f) {
        float mw = fc->mouth_closed_half_w;
        float rx = mw * (0.30f + 0.18f * sig.mouth_round);
        float ry = mw * (0.34f + 0.24f * sig.mouth_round);
        uint8_t alpha = (uint8_t)lroundf(clampf(sig.mouth_round * 255.0f, 0.0f, 255.0f));
        em_vg_path_begin();
        em_vg_ellipse(mx, my + ry * 0.25f, rx, ry);
        em_vg_fill(fc->mouth_in_color, alpha);
        em_vg_stroke_cubic(mx - rx, my + ry * 0.25f, mx - rx, my - ry * 1.05f,
                           mx + rx, my - ry * 1.05f, mx + rx, my + ry * 0.25f,
                           fc->mouth_open_stroke * 0.9f, fc->mouth_open_stroke * 0.9f,
                           fc->mouth_line_color, alpha);
        em_vg_stroke_cubic(mx + rx, my + ry * 0.25f, mx + rx, my + ry * 1.55f,
                           mx - rx, my + ry * 1.55f, mx - rx, my + ry * 0.25f,
                           fc->mouth_open_stroke * 0.8f, fc->mouth_open_stroke * 0.8f,
                           fc->mouth_line_color, alpha);
    } else if (sig.mouth_open < 0.08f && sig.mouth_cat > 0.02f) {
        float mw = fc->mouth_closed_half_w * (1.0f + 0.14f * sig.mouth_cat);
        float dip = mw * 0.46f * sig.mouth_cat;
        float cusp = -mw * 0.18f * sig.mouth_cat;
        float end_y = -mw * 0.14f * sig.mouth_cat;
        float st = fc->mouth_closed_stroke * (1.0f + 0.15f * sig.mouth_cat);
        em_vg_stroke_cubic(mx - mw, my + end_y,
                           mx - mw * 0.78f, my + dip,
                           mx - mw * 0.18f, my + dip,
                           mx, my + cusp,
                           st, st, fc->mouth_line_color, 255);
        em_vg_stroke_cubic(mx, my + cusp,
                           mx + mw * 0.18f, my + dip,
                           mx + mw * 0.78f, my + dip,
                           mx + mw, my + end_y,
                           st, st, fc->mouth_line_color, 255);
    } else if (sig.mouth_open < 0.08f && sig.mouth_wave > 0.02f) {
        float mw = fc->mouth_closed_half_w * 1.05f;
        float amp = mw * 0.36f * sig.mouth_wave;
        float st = fc->mouth_closed_stroke * (1.0f + 0.10f * sig.mouth_wave);
        em_vg_stroke_cubic(mx - mw, my + amp * 0.45f,
                           mx - mw * 0.68f, my - amp * 1.05f,
                           mx - mw * 0.32f, my + amp * 1.05f,
                           mx, my - amp * 0.35f,
                           st, st, fc->mouth_line_color, 255);
        em_vg_stroke_cubic(mx, my - amp * 0.35f,
                           mx + mw * 0.32f, my + amp * 1.05f,
                           mx + mw * 0.68f, my - amp * 1.05f,
                           mx + mw, my + amp * 0.45f,
                           st, st, fc->mouth_line_color, 255);
    } else if (sig.mouth_open < 0.04f) {
        float mw = fc->mouth_closed_half_w;
        float c_off = sig.mouth_smile >= 0.0f ? (-0.3f - sig.mouth_smile * 0.4f) : (-0.2f - sig.mouth_smile * 2.8f);
        float m_off = sig.mouth_smile >= 0.0f ? (0.7f + sig.mouth_smile * 0.7f) : (0.6f + sig.mouth_smile * 3.6f);
        em_vg_stroke_cubic(mx - mw, my + c_off,
                           mx - mw * 0.35f, my + m_off,
                           mx + mw * 0.35f, my + m_off,
                           mx + mw, my + c_off,
                           fc->mouth_closed_stroke, fc->mouth_closed_stroke, fc->mouth_line_color, 255);
    } else {
        float open_t = clampf((sig.mouth_open - 0.04f) / 0.96f, 0.0f, 1.0f);
        float speech_gate = clampf((player->talk_level - 0.03f) / 0.20f, 0.0f, 1.0f);
        float syl_wave = 0.5f - 0.5f * cosf(player->time_s * 11.5f + 0.7f * sinf(player->time_s * 4.3f));
        float base_round = fmaxf(clampf(-sig.mouth_smile * 2.0f, 0.0f, 1.0f), sig.mouth_round);
        float roundness = clampf(base_round + speech_gate * syl_wave * 0.58f * (1.0f - base_round), 0.0f, 1.0f);

        float mw = (fc->mouth_closed_half_w + fmaxf(sig.mouth_smile, -0.4f) * 1.8f) * (1.0f - 0.30f * roundness);
        float mh = 0.65f + open_t * 9.15f;
        float top = 0.5f - mh * 0.55f * roundness;
        float corner = -0.55f - 0.45f * open_t + mh * 0.16f * roundness;
        uint8_t cavity_alpha = (uint8_t)lroundf(clampf((sig.mouth_open - 0.04f) / 0.10f, 0.0f, 1.0f) * 255.0f);

        em_vg_path_begin();
        em_vg_move_to(mx - mw, my + corner);
        em_vg_cubic_to(mx - mw * 0.4f, my + top, mx + mw * 0.4f, my + top, mx + mw, my + corner);
        em_vg_cubic_to(mx + mw * 0.85f, my + mh, mx - mw * 0.85f, my + mh, mx - mw, my + corner);
        em_vg_close();
        em_vg_fill(fc->mouth_in_color, cavity_alpha);

        float teeth_vis = clampf((open_t - 0.28f) / 0.28f, 0.0f, 1.0f) * clampf((0.68f - roundness) / 0.35f, 0.0f, 1.0f);
        if (teeth_vis > 0.02f) {
            float tw = mw * 0.68f;
            float t_top = 0.32f * corner + 0.68f * top;
            float t_bot = t_top + mh * (0.20f + 0.06f * teeth_vis);
            uint8_t teeth_alpha = (uint8_t)lroundf(210.0f * teeth_vis);
            em_vg_path_begin();
            em_vg_move_to(mx - tw, my + t_top + 0.25f);
            em_vg_cubic_to(mx - tw * 0.4f, my + top + 0.15f, mx + tw * 0.4f, my + top + 0.15f, mx + tw, my + t_top + 0.25f);
            em_vg_cubic_to(mx + tw * 0.6f, my + t_bot, mx - tw * 0.6f, my + t_bot, mx - tw, my + t_top + 0.25f);
            em_vg_close();
            em_vg_fill(0xFFF7, teeth_alpha);
        }

        float tongue_vis = clampf((open_t - 0.22f) / 0.35f, 0.0f, 1.0f);
        if (tongue_vis > 0.02f) {
            uint8_t tongue_alpha = (uint8_t)lroundf(255.0f * tongue_vis);
            em_vg_path_begin();
            em_vg_ellipse(mx, my + mh * (0.69f - 0.07f * tongue_vis),
                          mw * (0.44f + 0.08f * tongue_vis), mh * (0.25f * tongue_vis));
            em_vg_fill(fc->tongue_color, tongue_alpha);
        }

        uint8_t lower_alpha = (uint8_t)lroundf(135.0f * clampf((sig.mouth_open - 0.06f) / 0.18f, 0.0f, 1.0f));
        if (lower_alpha > 4) {
            em_vg_stroke_cubic(mx + mw, my + corner, mx + mw * 0.85f, my + mh,
                               mx - mw * 0.85f, my + mh, mx - mw, my + corner,
                               fc->mouth_open_stroke * 0.55f, fc->mouth_open_stroke * 0.55f,
                               fc->mouth_line_color, lower_alpha);
        }

        em_vg_stroke_cubic(mx - mw, my + corner, mx - mw * 0.4f, my + top,
                           mx + mw * 0.4f, my + top, mx + mw, my + corner,
                           fc->mouth_open_stroke, fc->mouth_open_stroke, fc->mouth_line_color, 255);
    }
}

static esp_err_t draw_single_part(em_scene_player_t *player, struct em_canvas *canvas, uint16_t pi)
{
    em_obj_t *obj = player->motion_player.seg_objs[pi];
    if (!obj || (player->part_visible && !player->part_visible[pi]) ||
        (player->part_hidden && player->part_hidden[pi])) {
        return ESP_OK;
    }
    int64_t t0 = em_clock_us();
    esp_err_t err = em_canvas_draw_object(canvas, obj);
    uint64_t elapsed = (uint64_t)(em_clock_us() - t0);
    const em_scene_part_t *sp = &player->asset->parts[pi];
    if (sp->texture_idx > 0U) {
        player->stats.texture_us += elapsed;
    } else if (sp->kind == EM_SCENE_PART_FILL) {
        player->stats.fill_us += elapsed;
    } else {
        player->stats.stroke_us += elapsed;
    }
    return err;
}

esp_err_t em_scene_player_commit_turn(em_scene_player_t *player, float degrees)
{
    if (!player || !player->asset || !isfinite(degrees)) return ESP_ERR_INVALID_ARG;
    const em_scene_asset_t *asset = player->asset;
    const em_scene_face_t *face = asset->face;
    if (!face || !face->turn_parts || face->head_node_idx < 0 ||
        face->head_node_idx >= asset->node_count || face->turn_reference_deg <= 0 ||
        fabsf(degrees) >= face->turn_limit_deg) return ESP_ERR_INVALID_ARG;
    const float turn = degrees / face->turn_reference_deg;
    const uint16_t yaw = face->ch_yaw;
    const float base = em_scene_player_get_channel(player, yaw);
    const em_scene_pose_edit_t edit = {yaw, clampf(base + turn, -1.f, 1.f), false};
    esp_err_t result = em_scene_player_commit_pose(player, &edit, 1);
    if (result != ESP_OK || !turn) return result;
    const float face_dx = face->turn_face_dx * turn;
    const float loss = face->turn_width_loss * turn * turn;
    const float axis = asset->viewbox_x + asset->viewbox_w * .5f;
    for (unsigned n = 0; n < face->turn_part_count; ++n) {
        const em_scene_turn_part_t *rule = &face->turn_parts[n];
        unsigned i = rule->part;
        if (i >= asset->part_count) return ESP_ERR_INVALID_ARG;
        if (!player->part_visible[i] || player->part_hidden[i]) continue;
        const em_scene_part_t *part = &asset->parts[i];
        const float shrink = rule->shrink == 2 ? 0 : loss;
        for (unsigned j = 0; j < part->point_count; ++j) {
            em_mesh_img_point_q8_t *pt = &player->commit_q8[part->point_offset + j];
            const float x = pt->x_q8 / 256.0f - axis;
            const float row = part->mesh_rows ?
                (float)(j / (part->mesh_cols + 1)) / part->mesh_rows : 0;
            float depth = rule->top + (rule->bottom - rule->top) * row;
            if (rule->curve != 0 && part->mesh_cols) {
                /* The forehead advances while the temples roll away. */
                const float u = 2.0f * (j % (part->mesh_cols + 1)) / part->mesh_cols - 1.0f;
                depth = (depth - rule->curve * u * u) * (rule->top_gain + (1.f - rule->top_gain) * row);
            }
            pt->x_q8 += lroundf(256.0f * (turn * depth - shrink * x * (rule->shrink == 1 ? 1.0f - row : 1.0f)));
            pt->y_q8 += lroundf(256.0f * turn * rule->slope * x * (1.0f - row));
        }
    }
    /* Eye masks are cached in canvas coordinates. Rebind projected copies so
     * the next frame can reuse the original aperture without accumulating yaw. */
    for (unsigned i = 0; i < asset->node_count; ++i) {
        const em_scene_node_t *node = &asset->nodes[i];
        if (node->part_idx < 0 || node->clip_node_idx < 0) continue;
        const int slot = player->node_clip_slot[node->clip_node_idx];
        if (slot < 0 || !player->clips[slot].eye_columns) continue;
        em_mesh_img_clip_t mask = player->clips[slot].clip;
        const float center = player->view_x + axis * player->view_scale;
        mask.x += lroundf(face_dx * player->view_scale - loss * (mask.x + mask.width * 0.5f - center));
        esp_err_t err = em_mesh_img_set_clip(player->motion_player.seg_objs[node->part_idx], &mask);
        if (err != ESP_OK) return err;
    }
    player->pose_face_dx = face_dx;
    return em_motion_player_commit_q8(&player->motion_player, player->commit_q8, asset->point_count);
}

static esp_err_t draw_pose(em_scene_player_t *player, struct em_canvas *canvas);

esp_err_t em_scene_player_draw(em_scene_player_t *player, struct em_canvas *canvas)
{
    if (!player) return ESP_ERR_INVALID_ARG;
    swap_pose_channels(player);
    float *head_x = NULL;
    float original = 0;
    if (player->pose_face_dx != 0) {
        head_x = &player->nodes[player->asset->face->head_node_idx].world.m[2];
        original = *head_x;
        *head_x += player->pose_face_dx;
    }
    esp_err_t err = draw_pose(player, canvas);
    if (head_x) *head_x = original;
    swap_pose_channels(player);
    return err;
}

static esp_err_t draw_pose(em_scene_player_t *player, struct em_canvas *canvas)
{
    if (!player || !player->asset || !canvas) {
        return ESP_ERR_INVALID_ARG;
    }
    const em_scene_asset_t *a = player->asset;
    int16_t last_face_part = -1;
    if (a->face) {
        const em_scene_face_t *face = a->face;
        const int16_t nodes[] = {
            face->head_node_idx,
            face->eyes[0].eye_node_idx, face->eyes[0].iris_node_idx,
            face->eyes[1].eye_node_idx, face->eyes[1].iris_node_idx,
        };
        for (unsigned i = 0; i < sizeof(nodes) / sizeof(nodes[0]); i++) {
            if (nodes[i] >= 0 && a->nodes[nodes[i]].part_idx > last_face_part) {
                last_face_part = a->nodes[nodes[i]].part_idx;
            }
        }
        for (unsigned s = 0; s < 2; ++s) {
            const uint16_t lid = face->eyes[s].eyelid_part;
            const uint16_t brow = face->eyes[s].brow_part;
            if (lid && (int16_t)(lid - 1U) > last_face_part) last_face_part = (int16_t)(lid - 1U);
            if (brow && (int16_t)(brow - 1U) > last_face_part) last_face_part = (int16_t)(brow - 1U);
        }
    }
    int16_t front_arm_part = -1;
    int16_t head_part = -1;
    if (a->face && a->face->has_arm_in_front && a->face->ch_arm_in_front != UINT16_MAX) {
        float aif = face_ch_val(player, a->face->ch_arm_in_front, 0.0f);
        if (aif < -0.5f && a->face->arm_l_node_idx >= 0) {
            front_arm_part = a->nodes[a->face->arm_l_node_idx].part_idx;
        } else if (aif > 0.5f && a->face->arm_r_node_idx >= 0) {
            front_arm_part = a->nodes[a->face->arm_r_node_idx].part_idx;
        }
        if (a->face->head_node_idx >= 0) {
            head_part = a->nodes[a->face->head_node_idx].part_idx;
        }
    }

    int16_t front_hand = -1, front_upper = -1, front_held = -1;
    if (front_arm_part >= 0 && head_part >= 0) {
        for (uint16_t i = 0; i < a->chain_count; ++i) {
            const em_scene_chain_t *ch = &a->chains[i];
            if (a->nodes[ch->node_idx].part_idx == front_arm_part) {
                front_upper = (int16_t)ch->upper_part - 1;
                if (ch->has_hand_parts) {
                    const em_scene_chain_held_t *hl = player->chain_held ? &player->chain_held[i] : NULL;
                    const bool has_reach = hl && hl->ch_arm_reach != UINT16_MAX;
                    const bool reach = has_reach && player->action_rt.channels[hl->ch_arm_reach] >= 0.5f;
                    const bool open = reach || (!has_reach &&
                                                !player->part_hidden[ch->hand_parts[1]] &&
                                                ch->has_hand_curl &&
                                                player->action_rt.channels[ch->ch_hand_curl] >= 0.5f);
                    front_hand = ch->hand_parts[open];
                }
                if (ch->held_part) {
                    front_held = (int16_t)ch->held_part - 1;
                }
                break;
            }
        }
    }
    int16_t airborne_props[2] = {-1, -1};
    for (int s = 0; s < 2; ++s) {
        const em_scene_detached_prop_t *dp = &player->detached_props[s];
        if (dp->part_idx != UINT16_MAX && dp->ch_release != UINT16_MAX &&
            player->action_rt.channels[dp->ch_release] >= 0.5f) {
            airborne_props[s] = (int16_t)dp->part_idx;
        }
    }
    for (uint16_t di = 0; di < a->part_count; di++) {
        uint16_t pi = player->draw_order ? player->draw_order[di] : di;
        if ((int16_t)pi == airborne_props[0] || (int16_t)pi == airborne_props[1]) {
            continue;
        }
        if (((int16_t)pi == front_arm_part || (int16_t)pi == front_hand ||
             (int16_t)pi == front_upper || (int16_t)pi == front_held) && head_part >= 0) {
            continue;
        }
        if ((int16_t)pi == head_part && front_arm_part >= 0) {
            if (front_upper >= 0) {
                esp_err_t err = draw_single_part(player, canvas, (uint16_t)front_upper);
                if (err != ESP_OK) return err;
            }
            if (front_hand >= 0) {
                esp_err_t err = draw_single_part(player, canvas, (uint16_t)front_hand);
                if (err != ESP_OK) return err;
            }
            if (front_held >= 0 && front_held != airborne_props[0] && front_held != airborne_props[1]) {
                esp_err_t err = draw_single_part(player, canvas, (uint16_t)front_held);
                if (err != ESP_OK) return err;
            }
            esp_err_t ferr = draw_single_part(player, canvas, (uint16_t)front_arm_part);
            if (ferr != ESP_OK) {
                return ferr;
            }
        }
        esp_err_t err = draw_single_part(player, canvas, pi);
        if (err != ESP_OK) {
            return err;
        }
        if ((int16_t)pi == last_face_part) {
            /* Hair and hands later in the scene can occlude eyes and mouth. */
            draw_face_overlay(player, canvas);
        }
    }
    for (int s = 0; s < 2; ++s) {
        if (airborne_props[s] >= 0) {
            esp_err_t err = draw_single_part(player, canvas, (uint16_t)airborne_props[s]);
            if (err != ESP_OK) return err;
        }
    }
    if (a->face && last_face_part < 0) {
        draw_face_overlay(player, canvas);
    }
    if (a->face) {
        float fx_anger = clampf(fmaxf(face_ch_val(player, player->ch_fx_anger, 0.0f), player->face_fx.anger), 0.0f, 1.0f);
        if (fx_anger > 0.02f && a->face->eye_half_w > 0.5f && em_canvas_sync_vector_priv(canvas) == ESP_OK) {
            const em_scene_face_t *fc = a->face;
            em_scene_face_signals_t sig;
            face_eval_signals(player, &sig);
            float ox, oy, sc;
            player_view_mapping(player, &ox, &oy, &sc);
            em_scene_mat_t m_view = {{sc, 0.0f, ox, 0.0f, sc, oy}};
            em_scene_mat_t m_head = (fc->head_node_idx >= 0)
                                    ? player->nodes[fc->head_node_idx].world
                                    : mat_identity();
            em_scene_mat_t m_yaw = {{1.0f, 0.0f, sig.head_yaw * fc->eye_yaw_px, 0.0f, 1.0f, 0.0f}};
            em_scene_mat_t m_tot = mat_mul(m_view, mat_mul(m_head, m_yaw));
            em_vg_set_matrix((em_vg_mat_t){
                m_tot.m[0], m_tot.m[3], m_tot.m[1], m_tot.m[4], m_tot.m[2], m_tot.m[5],
            });
            float ew = fc->eye_half_w;
            float ax = fc->mouth.x + ew * 3.10f;
            float ay = fc->mouth.y - ew * 4.00f;
            if (fc->eyes[1].eye_node_idx >= 0 || fc->eyes[1].center.x > 0.5f) {
                ax = fc->eyes[1].center.x + ew * 1.35f;
                ay = fc->eyes[1].center.y - ew * 2.05f;
            }
            float sz = ew * 0.62f * (0.65f + 0.35f * fx_anger);
            float gap = sz * 0.24f;
            float w = fmaxf(1.35f, ew * 0.145f);
            uint16_t col = em_vg_rgb(238, 62, 68);
            uint8_t halo_a = (uint8_t)lroundf(210.0f * fx_anger);
            uint8_t alpha = (uint8_t)lroundf(250.0f * fx_anger);
            static const float dirs[4][2] = {{-1.0f, -1.0f}, {1.0f, -1.0f}, {1.0f, 1.0f}, {-1.0f, 1.0f}};
            for (int q = 0; q < 4; q++) {
                float dx = dirs[q][0];
                float dy = dirs[q][1];
                em_vg_stroke_cubic(ax + dx * sz, ay + dy * gap,
                                   ax + dx * gap * 1.15f, ay + dy * gap * 1.15f,
                                   ax + dx * gap * 1.15f, ay + dy * gap * 1.15f,
                                   ax + dx * gap, ay + dy * sz,
                                   w * 1.75f, w * 1.75f, 0xFFFF, halo_a);
            }
            for (int q = 0; q < 4; q++) {
                float dx = dirs[q][0];
                float dy = dirs[q][1];
                em_vg_stroke_cubic(ax + dx * sz, ay + dy * gap,
                                   ax + dx * gap * 1.15f, ay + dy * gap * 1.15f,
                                   ax + dx * gap * 1.15f, ay + dy * gap * 1.15f,
                                   ax + dx * gap, ay + dy * sz,
                                   w, w, col, alpha);
            }
        }
    }
    return ESP_OK;
}

static bool profile_has_binding(const em_scene_asset_t *asset, em_scene_profile_expression_t expression)
{
    if (asset->profile_expressions) return (asset->profile_expressions & expression) != 0;
    /* Legacy views share a clip bank, even if the face is a flat texture. */
    const char *channel = expression == EM_SCENE_PROFILE_SMILE ? "eye_smile" : "eye_open";
    const int curve = em_scene_player_find_channel(asset, channel);
    if (curve >= 0 && asset->presentation) {
        for (size_t i = 0; i < asset->presentation->variant_count; ++i)
            if (asset->presentation->variants[i].channel == curve) return true;
    }
    const int left = em_scene_player_find_channel(asset, "eye_close_l");
    const int right = em_scene_player_find_channel(asset, "eye_close_r");
    for (uint16_t i = 0; i < asset->node_binding_count; ++i) {
        int ch = asset->node_bindings[i].channel_idx;
        if (ch == left || ch == right) return true;
    }
    return false;
}

bool em_scene_player_set_profile_expression(em_scene_player_t *player,
                                            em_scene_profile_expression_t expression, bool enabled)
{
    if (!player || !player->asset ||
        (expression != EM_SCENE_PROFILE_SMILE && expression != EM_SCENE_PROFILE_BLINK)) return false;
    const em_scene_asset_t *asset = player->asset;
    const int layer = em_scene_player_find_layer(asset, "upper_overlay");
    const char *name = expression == EM_SCENE_PROFILE_SMILE ? "face_smile" : "face_blink";
    const int clip = em_scene_player_find_clip(asset, name);
    if (layer <= 0 || clip < 0) return false;
    if (enabled) {
        if (!profile_has_binding(asset, expression)) return false;
    } else if (player->action_rt.layers[layer].clip_idx != clip) {
        return false;
    }
    return em_scene_player_set_layer_clip(player, layer, enabled ? clip : -1, 0) == ESP_OK;
}

int em_scene_player_find_input(const em_scene_asset_t *asset, const char *id)
{
    if (!asset || !asset->actions || !id) {
        return -1;
    }
    for (uint16_t i = 0; i < asset->actions->input_count; i++) {
        if (asset->actions->inputs[i].id && strcmp(asset->actions->inputs[i].id, id) == 0) {
            return (int)i;
        }
    }
    return -1;
}

int em_scene_player_find_channel(const em_scene_asset_t *asset, const char *id)
{
    if (!asset || !asset->actions || !id) {
        return -1;
    }
    for (uint16_t i = 0; i < asset->actions->channel_count; i++) {
        if (asset->actions->channels[i].id && strcmp(asset->actions->channels[i].id, id) == 0) {
            return (int)i;
        }
    }
    return -1;
}

int em_scene_player_find_event(const em_scene_asset_t *asset, const char *id)
{
    if (!asset || !asset->actions || !id) {
        return -1;
    }
    for (uint16_t i = 0; i < asset->actions->event_count; i++) {
        if (asset->actions->events[i].id && strcmp(asset->actions->events[i].id, id) == 0) {
            return (int)i;
        }
    }
    return -1;
}

int em_scene_player_find_clip(const em_scene_asset_t *asset, const char *id)
{
    if (!asset || !asset->actions || !id) {
        return -1;
    }
    for (uint16_t i = 0; i < asset->actions->clip_count; i++) {
        if (asset->actions->clips[i].id && strcmp(asset->actions->clips[i].id, id) == 0) {
            return (int)i;
        }
    }
    return -1;
}

int em_scene_player_find_layer(const em_scene_asset_t *asset, const char *id)
{
    if (!asset || !asset->actions || !id) {
        return -1;
    }
    for (uint16_t i = 0; i < asset->actions->layer_count; i++) {
        if (asset->actions->layers[i].id && strcmp(asset->actions->layers[i].id, id) == 0) {
            return (int)i;
        }
    }
    return -1;
}

int em_scene_player_find_part(const em_scene_asset_t *asset, const char *id)
{
    if (!asset || !asset->parts || !id) {
        return -1;
    }
    for (uint16_t i = 0; i < asset->part_count; i++) {
        if (asset->parts[i].id && strcmp(asset->parts[i].id, id) == 0) {
            return (int)i;
        }
    }
    return -1;
}

bool em_scene_player_get_layer_playback(const em_scene_player_t *player,
                                        uint16_t layer_idx,
                                        em_scene_playback_t *out)
{
    if (!player || !out || !player->asset || !player->asset->actions ||
        layer_idx >= player->asset->actions->layer_count) {
        return false;
    }
    const em_action_asset_t *actions = player->asset->actions;
    const em_action_layer_state_t *ls = &player->action_rt.layers[layer_idx];
    if (ls->clip_idx < 0 || ls->clip_idx >= (int16_t)actions->clip_count) {
        if (ls->fading_out) {
            *out = (em_scene_playback_t){.clip_idx = -1, .finished = true};
            return true;
        }
        return false;
    }
    const em_action_clip_t *clip = &actions->clips[ls->clip_idx];
    const uint64_t dur_us = (uint64_t)clip->duration_ms * 1000ULL;
    out->clip_idx = ls->clip_idx;
    out->duration_ms = clip->duration_ms;
    out->loop = clip->loop;
    if (dur_us == 0ULL) {
        out->position_ms = 0U;
        out->completed_loops = 0U;
        out->finished = !clip->loop;
    } else if (clip->loop) {
        out->completed_loops = (uint32_t)(ls->elapsed_us / dur_us);
        out->position_ms = (uint32_t)((ls->elapsed_us % dur_us) / 1000ULL);
        out->finished = false;
    } else {
        out->finished = !ls->active || ls->elapsed_us >= dur_us;
        out->completed_loops = out->finished ? 1U : 0U;
        out->position_ms = out->finished ? clip->duration_ms : (uint32_t)(ls->elapsed_us / 1000ULL);
    }
    return true;
}

float em_scene_player_get_channel(const em_scene_player_t *player, uint16_t channel_idx)
{
    if (!player || !player->asset || !player->asset->actions ||
        channel_idx >= player->asset->actions->channel_count) {
        return 0.0f;
    }
    return player->action_rt.channels[channel_idx];
}

void em_scene_player_get_stats(const em_scene_player_t *player, em_scene_stats_t *out)
{
    if (!player || !out) {
        return;
    }
    *out = player->stats;
}

esp_err_t em_scene_player_set_part_hidden(em_scene_player_t *player,
                                          uint16_t part_idx,
                                          bool hidden)
{
    if (!player || !player->asset || !player->part_hidden ||
        part_idx >= player->asset->part_count) {
        return ESP_ERR_INVALID_ARG;
    }
    player->part_hidden[part_idx] = hidden ? 1U : 0U;
    return ESP_OK;
}

esp_err_t em_scene_player_set_draw_order(em_scene_player_t *player,
                                         const uint16_t *order,
                                         uint16_t count)
{
    if (!player || !player->asset || !player->draw_order ||
        !order || count != player->asset->part_count) {
        return ESP_ERR_INVALID_ARG;
    }
    uint8_t seen[EM_MOTION_PLAYER_MAX_SEGMENTS] = {0};
    for (uint16_t i = 0; i < count; i++) {
        if (order[i] >= count || seen[order[i]]) {
            return ESP_ERR_INVALID_ARG;
        }
        seen[order[i]] = 1U;
    }
    memcpy(player->draw_order, order, (size_t)count * sizeof(uint16_t));
    return ESP_OK;
}

esp_err_t em_scene_player_set_part_image(em_scene_player_t *player,
                                         uint16_t part_idx,
                                         const em_image_dsc_t *img)
{
    if (!player || !player->asset || !img || part_idx >= player->asset->part_count) {
        return ESP_ERR_INVALID_ARG;
    }
    em_obj_t *obj = player->motion_player.seg_objs[part_idx];
    if (!obj) {
        return ESP_ERR_INVALID_STATE;
    }
    return em_mesh_img_set_src(obj, (void *)img);
}

esp_err_t em_scene_player_set_bilinear(em_scene_player_t *player, bool enable)
{
    if (!player || !player->asset) {
        return ESP_ERR_INVALID_ARG;
    }
    player->bilinear = enable;
    return em_motion_player_set_bilinear(&player->motion_player, enable);
}
