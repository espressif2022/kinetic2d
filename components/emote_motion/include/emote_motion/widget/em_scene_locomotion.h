/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "emote_motion/widget/em_scene_player.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    float leg_length_px;
    float cycle_stride;
    float cycle_px;
    float step_px;
    uint16_t ch_cycle_stride;
    uint16_t ch_left_x;
    uint16_t ch_right_x;
    uint16_t ch_left_swing;
    uint16_t ch_right_swing;
    uint16_t ch_cloth_swing;
    uint16_t ch_body_lean;
    bool valid;
} em_scene_locomotion_info_t;

typedef struct {
    float start_x;
    float end_x;
    float distance_px;
    float step_px;
    float stride_scale;
    uint32_t half_steps;
    float duration_s;
} em_scene_locomotion_plan_t;

bool em_scene_locomotion_inspect(const em_scene_player_t *player,
                                 int16_t clip_idx,
                                 em_scene_locomotion_info_t *out);

bool em_scene_locomotion_plan(const em_scene_locomotion_info_t *info,
                              float start_x,
                              float end_x,
                              float nominal_speed_px_s,
                              em_scene_locomotion_plan_t *out);

esp_err_t em_scene_locomotion_apply_stride(em_scene_player_t *player,
                                           const em_scene_locomotion_info_t *info,
                                           float stride_scale);

/* Scale the left/right foot lift around zero, leaving planted targets and horizontal stride intact. */
esp_err_t em_scene_locomotion_apply_lift_scale(em_scene_player_t *player, float lift_scale);

void em_scene_locomotion_step(const em_scene_locomotion_plan_t *plan,
                              float clip_duration_s,
                              float prev_t_s,
                              float cur_t_s,
                              float *out_x,
                              float *out_dt_clip);

void em_scene_locomotion_step_scaled(const em_scene_locomotion_info_t *info,
                                     const em_scene_locomotion_plan_t *plan,
                                     float live_view_scale,
                                     float clip_duration_s,
                                     float prev_t_s,
                                     float cur_t_s,
                                     float *out_x,
                                     float *out_dt_clip);

float em_scene_locomotion_turn_yaw(float from_yaw, float to_yaw, float u);

#ifdef __cplusplus
}
#endif
