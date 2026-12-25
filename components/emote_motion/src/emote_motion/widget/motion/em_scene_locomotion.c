/* SPDX-License-Identifier: Apache-2.0 */

#include "emote_motion/widget/em_scene_locomotion.h"

#include <math.h>
#include <string.h>

static float clampf_loco(float v, float lo, float hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static uint16_t find_ch_u16(const em_scene_asset_t *asset, const char *id)
{
    int idx = em_scene_player_find_channel(asset, id);
    return (idx >= 0 && idx < (int)EM_ACTION_MAX_CHANNELS) ? (uint16_t)idx : UINT16_MAX;
}

static float smooth_trapezoid_pos(float u)
{
    u = clampf_loco(u, 0.0f, 1.0f);
    const float r = 0.12f;
    if (u < r) {
        return 0.5f * (u * u) / (r * (1.0f - r));
    }
    if (u <= 1.0f - r) {
        return (u - 0.5f * r) / (1.0f - r);
    }
    const float d = 1.0f - u;
    return 1.0f - 0.5f * (d * d) / (r * (1.0f - r));
}

bool em_scene_locomotion_inspect(const em_scene_player_t *player,
                                 int16_t clip_idx,
                                 em_scene_locomotion_info_t *out)
{
    if (!out) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    out->ch_cycle_stride = UINT16_MAX;
    out->ch_left_x = UINT16_MAX;
    out->ch_right_x = UINT16_MAX;
    out->ch_left_swing = UINT16_MAX;
    out->ch_right_swing = UINT16_MAX;
    out->ch_cloth_swing = UINT16_MAX;
    out->ch_body_lean = UINT16_MAX;

    if (!player || !player->asset || !player->asset->nodes ||
        player->asset->ik_binding_count == 0U || !player->asset->ik_bindings) {
        return false;
    }

    const em_scene_asset_t *asset = player->asset;
    float leg_sum = 0.0f;
    uint16_t leg_count = 0U;
    for (uint16_t i = 0; i < asset->ik_binding_count; ++i) {
        const em_scene_ik_binding_t *b = &asset->ik_bindings[i];
        if (b->upper >= asset->node_count || b->lower >= asset->node_count ||
            b->tip >= asset->node_count) {
            continue;
        }
        const float *pa = asset->nodes[b->upper].pivot;
        const float *pb = asset->nodes[b->lower].pivot;
        const float *pc = asset->nodes[b->tip].pivot;
        float len = hypotf(pb[0] - pa[0], pb[1] - pa[1]) +
                    hypotf(pc[0] - pb[0], pc[1] - pb[1]);
        if (isfinite(len) && len >= 1.0f) {
            leg_sum += len;
            leg_count++;
        }
    }
    if (leg_count == 0U) {
        return false;
    }

    out->leg_length_px = leg_sum / (float)leg_count;
    out->ch_cycle_stride = find_ch_u16(asset, "cycle_stride");
    out->ch_left_x = find_ch_u16(asset, "left_step_x");
    out->ch_right_x = find_ch_u16(asset, "right_step_x");
    out->ch_left_swing = find_ch_u16(asset, "left_swing");
    out->ch_right_swing = find_ch_u16(asset, "right_swing");
    out->ch_cloth_swing = find_ch_u16(asset, "cloth_swing");
    out->ch_body_lean = find_ch_u16(asset, "body_lean");

    float cycle_stride = 0.0f;
    if (out->ch_cycle_stride != UINT16_MAX && clip_idx >= 0 && asset->actions &&
        (uint16_t)clip_idx < asset->actions->clip_count) {
        const em_action_clip_t *clip = &asset->actions->clips[clip_idx];
        for (uint16_t t = 0; t < clip->track_count; ++t) {
            const em_action_track_t *tr = &clip->tracks[t];
            if (tr->channel_idx == out->ch_cycle_stride && tr->key_count > 0U && tr->keys) {
                cycle_stride = tr->keys[0].value;
                break;
            }
        }
    }
    if (!isfinite(cycle_stride) || cycle_stride <= 0.05f) {
        cycle_stride = 0.60f;
    }

    float scale = (isfinite(player->view_scale) && player->view_scale > 0.0f)
                  ? player->view_scale
                  : 1.0f;
    out->cycle_stride = cycle_stride;
    out->cycle_px = out->leg_length_px * cycle_stride * scale;
    out->step_px = 0.5f * out->cycle_px;
    out->valid = (out->step_px >= 1.0f);
    return out->valid;
}

bool em_scene_locomotion_plan(const em_scene_locomotion_info_t *info,
                              float start_x,
                              float end_x,
                              float nominal_speed_px_s,
                              em_scene_locomotion_plan_t *out)
{
    if (!info || !info->valid || !out || !isfinite(start_x) || !isfinite(end_x)) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    out->start_x = start_x;
    out->end_x = end_x;
    out->distance_px = fabsf(end_x - start_x);
    if (out->distance_px <= 1e-3f) {
        return true;
    }

    float raw_steps = ceilf(out->distance_px / info->step_px - 1e-4f);
    if (raw_steps < 1.0f) {
        raw_steps = 1.0f;
    }
    out->half_steps = (uint32_t)raw_steps;
    out->step_px = out->distance_px / (float)out->half_steps;
    out->stride_scale = clampf_loco(out->step_px / info->step_px, 0.25f, 1.0f);
    float speed = (isfinite(nominal_speed_px_s) && nominal_speed_px_s >= 1.0f)
                  ? nominal_speed_px_s
                  : 60.0f;
    out->duration_s = out->distance_px / speed;
    return true;
}

esp_err_t em_scene_locomotion_apply_stride(em_scene_player_t *player,
                                           const em_scene_locomotion_info_t *info,
                                           float stride_scale)
{
    if (!player || !info || !info->valid) {
        return ESP_ERR_INVALID_ARG;
    }
    float s = clampf_loco(stride_scale, 0.25f, 1.0f);
    float w_x = 1.0f - s;
    float w_swing = w_x * 0.7f;

    if (info->ch_left_x != UINT16_MAX) {
        (void)em_scene_player_set_channel_override(player, info->ch_left_x, 0.0f, w_x);
    }
    if (info->ch_right_x != UINT16_MAX) {
        (void)em_scene_player_set_channel_override(player, info->ch_right_x, 0.0f, w_x);
    }
    if (info->ch_left_swing != UINT16_MAX) {
        (void)em_scene_player_set_channel_override(player, info->ch_left_swing, 0.0f, w_swing);
    }
    if (info->ch_right_swing != UINT16_MAX) {
        (void)em_scene_player_set_channel_override(player, info->ch_right_swing, 0.0f, w_swing);
    }
    if (info->ch_cloth_swing != UINT16_MAX) {
        (void)em_scene_player_set_channel_override(player, info->ch_cloth_swing, 0.0f, w_swing);
    }
    return ESP_OK;
}

esp_err_t em_scene_locomotion_apply_lift_scale(em_scene_player_t *player, float lift_scale)
{
    if (!player || !player->asset || !isfinite(lift_scale)) {
        return ESP_ERR_INVALID_ARG;
    }

    const float weight = 1.0f - clampf_loco(lift_scale, 0.0f, 1.0f);
    const char *const channels[] = {"left_step_y", "right_step_y"};
    for (size_t i = 0; i < sizeof(channels) / sizeof(channels[0]); ++i) {
        const uint16_t channel = find_ch_u16(player->asset, channels[i]);
        if (channel != UINT16_MAX) {
            (void)em_scene_player_set_channel_override(player, channel, 0.0f, weight);
        }
    }
    return ESP_OK;
}

void em_scene_locomotion_step(const em_scene_locomotion_plan_t *plan,
                              float clip_duration_s,
                              float prev_t_s,
                              float cur_t_s,
                              float *out_x,
                              float *out_dt_clip)
{
    em_scene_locomotion_step_scaled(NULL, plan, 1.0f, clip_duration_s, prev_t_s, cur_t_s, out_x, out_dt_clip);
}

void em_scene_locomotion_step_scaled(const em_scene_locomotion_info_t *info,
                                     const em_scene_locomotion_plan_t *plan,
                                     float live_view_scale,
                                     float clip_duration_s,
                                     float prev_t_s,
                                     float cur_t_s,
                                     float *out_x,
                                     float *out_dt_clip)
{
    if (!plan || plan->distance_px <= 1e-3f || plan->duration_s <= 1e-5f) {
        if (out_x) *out_x = plan ? plan->end_x : 0.0f;
        if (out_dt_clip) *out_dt_clip = 0.0f;
        return;
    }

    float p0 = smooth_trapezoid_pos(prev_t_s / plan->duration_s);
    float p1 = smooth_trapezoid_pos(cur_t_s / plan->duration_s);
    float x0 = plan->start_x + (plan->end_x - plan->start_x) * p0;
    float x1 = plan->start_x + (plan->end_x - plan->start_x) * p1;
    float dx = fabsf(x1 - x0);
    float dq = 0.0f;

    float scale = (isfinite(live_view_scale) && live_view_scale > 0.0f) ? live_view_scale : 1.0f;
    float live_cycle_px = (info && info->valid && plan->stride_scale > 0.0f)
                          ? (info->leg_length_px * info->cycle_stride * plan->stride_scale * scale)
                          : 0.0f;
    if (live_cycle_px > 1e-3f) {
        dq = dx / live_cycle_px;
    } else {
        dq = 0.5f * (float)plan->half_steps * (dx / plan->distance_px);
    }

    if (out_x) {
        *out_x = x1;
    }
    if (out_dt_clip) {
        *out_dt_clip = dq * fmaxf(0.05f, clip_duration_s);
    }
}

float em_scene_locomotion_turn_yaw(float from_yaw, float to_yaw, float u)
{
    float uc = clampf_loco(u, 0.0f, 1.0f);
    float eased = uc * uc * (3.0f - 2.0f * uc);

    float a0 = fmodf(from_yaw, 360.0f);
    if (a0 < 0.0f) a0 += 360.0f;
    float a1 = fmodf(to_yaw, 360.0f);
    if (a1 < 0.0f) a1 += 360.0f;

    float diff = a1 - a0;
    if (diff > 180.0f) diff -= 360.0f;
    if (diff < -180.0f) diff += 360.0f;

    /* For exact 180 deg turns (90 <-> 270), turn toward front (0 deg) so the face passes the viewer. */
    if (fabsf(fabsf(diff) - 180.0f) < 1e-3f) {
        diff = (a0 > 0.0f && a0 < 180.0f) ? -180.0f : 180.0f;
    }

    float yaw = fmodf(a0 + diff * eased, 360.0f);
    if (yaw < 0.0f) yaw += 360.0f;
    return yaw;
}
