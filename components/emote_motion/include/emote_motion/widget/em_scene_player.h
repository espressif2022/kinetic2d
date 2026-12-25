/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "emote_motion/core/em_disp.h"
#include "emote_motion/widget/em_action.h"
#include "emote_motion/widget/em_mesh_img.h"
#include "emote_motion/widget/em_motion_scene.h"
#include "emote_motion/widget/em_scene_asset.h"

#ifdef __cplusplus
extern "C" {
#endif

#define EM_SCENE_MAX_VIEW_SCALE 3.0f

typedef struct {
    float m[6]; /* 2x3 affine matrix: x' = m[0]*x + m[1]*y + m[2], y' = m[3]*x + m[4]*y + m[5] */
} em_scene_mat_t;

typedef struct {
    float tx, ty, rot, sx, sy;
    em_scene_mat_t world;
} em_scene_node_state_t;

typedef struct {
    float upper_y, lower_y, lid_y, closed_y, happy_y;
} em_scene_eye_column_t;

typedef struct {
    int16_t node_idx;
    uint16_t max_w;
    uint16_t max_h;
    uint8_t *coverage;
    uint16_t *workspace;
    size_t max_pixels;
    int32_t cache_key[10];
    em_mesh_img_clip_t clip;
    em_scene_eye_column_t *eye_columns; /* NULL for an ellipse or an unallocated clip. */
    float eye_x0, eye_inv_dx;
    float eye_xmin, eye_xmax, eye_ymin, eye_ymax;
    uint16_t eye_first_column;
    uint16_t eye_column_count;
    uint16_t lid_first_column;
    uint16_t lid_column_count;
    uint8_t eye_side;
} em_scene_clip_state_t;

typedef struct {
    float val_a;
    float val_b;
    float vel;
    float accum;
    float delay_rem;
    bool delay_armed;
} em_scene_filter_state_t;

typedef struct {
    float s;
    float along;
    float perp;
} em_scene_skin_bind_t;

typedef struct {
    float s_elbow;
    em_scene_skin_bind_t *binds;
    uint16_t count;
} em_scene_chain_skin_t;

typedef struct {
    uint16_t ch_release;
    uint16_t ch_x;
    uint16_t ch_y;
    uint16_t ch_roll;
    uint16_t ch_squash;
    uint16_t ch_wrist_roll;
    uint16_t ch_wrist_scale;
    uint16_t ch_arm_reach;
} em_scene_chain_held_t;

typedef struct {
    int16_t clip_idx;
    uint32_t position_ms;
    uint32_t duration_ms;
    uint32_t completed_loops;
    bool loop;
    bool finished;
} em_scene_playback_t;

typedef struct {
    float x;
    float v;
} em_scene_spring_state_t;

typedef struct {
    uint32_t mask_rebuilds;
    uint64_t mask_us;
    uint64_t geometry_us;
    uint64_t fill_us;
    uint64_t stroke_us;
    uint64_t texture_us;
    float look_x;
    float look_y;
    float spring_angle;
} em_scene_stats_t;

typedef struct {
    uint16_t part_idx;
    uint16_t ch_release;
    uint16_t ch_x;
    uint16_t ch_y;
    uint16_t ch_roll;
    uint16_t ch_squash;
    em_scene_point_t local_center;
    uint8_t handled_by_chain;
} em_scene_detached_prop_t;

/* A transient edit is evaluated after blending and springs. */
#define EM_SCENE_MAX_POSE_EDITS 8
typedef struct {
    uint16_t channel;
    float value;
    bool additive;
} em_scene_pose_edit_t;

typedef struct {
    float sparkle;     /**< 0..1: twinkling 4-point stars on open eyes. */
    float tears;       /**< 0..1: glossy lower-lid meniscus + corner teardrops. */
    float anger;       /**< 0..1: red anime temple anger mark. */
    float mouth_cat;   /**< 0..1: playful ':3' cat mouth. */
    float mouth_wave;  /**< 0..1: trembling '~' pout/teary mouth. */
} em_scene_face_fx_t;

typedef struct {
    const em_scene_asset_t *asset;
    em_disp_t *disp;
    em_action_runtime_t action_rt;
    em_scene_pose_edit_t pose_edits[EM_SCENE_MAX_POSE_EDITS];
    uint8_t pose_edit_count;
    float pose_face_dx;
    em_motion_player_t motion_player;
    em_motion_meta_t motion_meta;
    em_motion_layout_t motion_layout;
    em_motion_pose_t motion_rest_pose;
    em_motion_action_step_t motion_step;
    em_motion_action_t motion_action;
    em_motion_asset_t motion_asset;
    const char **joint_names;
    int16_t *rest_coords_i16;
    em_motion_segment_t *segments;
    em_scene_point_t *scratch_pts;
    em_mesh_img_point_q8_t *commit_q8;
    int16_t *part_to_node;
    uint8_t *part_world_deformed;
    uint8_t *part_visible;
    uint8_t *part_hidden;
    uint16_t *draw_order;
    const char *presentation_skin;
    em_scene_chain_skin_t *chain_skins;
    em_scene_chain_held_t *chain_held;
    em_scene_detached_prop_t detached_props[2]; /* 0 = held_l, 1 = held_r */
    em_scene_point_t held_world_origin[2];
    em_scene_point_t held_grip_offset[2];
    uint8_t held_origin_valid[2];
    uint16_t mouth_rest_part;   /* One-based part index of the authored closed smile, zero if absent. */
    uint16_t mouth_inside_node; /* One-based node index for baked mouth cavity, zero if absent. */
    uint16_t mouth_lower_node;  /* One-based node index for baked lower jaw, zero if absent. */
    float mouth_travel;
    em_scene_node_state_t nodes[EM_SCENE_MAX_NODES];
    em_scene_clip_state_t clips[EM_SCENE_MAX_CLIPS];
    uint8_t clip_count;
    int8_t node_clip_slot[EM_SCENE_MAX_NODES];
    uint16_t eval_order[EM_SCENE_MAX_NODES];
    em_scene_filter_state_t filters[EM_SCENE_MAX_FILTERS];
    em_scene_spring_state_t springs[EM_SCENE_MAX_SPRINGS];
    float view_scale;
    float max_view_scale;
    bool bilinear;
    int32_t view_x;
    int32_t view_y;
    float time_s;
    float pointer_target_x;
    float pointer_target_y;
    bool pointer_active;
    float look_x;
    float look_y;
    float tilt_x;
    float talk_level;
    float parallax_x;
    float parallax_y;
    float channel_override_val[EM_ACTION_MAX_CHANNELS];
    float channel_override_weight[EM_ACTION_MAX_CHANNELS];
    uint16_t ch_wink_l;
    uint16_t ch_pupil_scale;
    uint16_t ch_lower_lid_lift;
    uint16_t ch_brow_curve;
    uint16_t ch_brow_asym;
    uint16_t ch_mouth_cat;
    uint16_t ch_mouth_wave;
    uint16_t ch_mouth_round;
    uint16_t ch_fx_tears;
    uint16_t ch_fx_sparkle;
    uint16_t ch_fx_anger;
    uint16_t wink_parts[2];
    em_scene_face_fx_t face_fx;
    em_scene_stats_t stats;
} em_scene_player_t;

typedef struct {
    float max_view_scale; /**< Clip buffer limit (>= 2.0, <= EM_SCENE_MAX_VIEW_SCALE; 0 uses default 2.0). */
    bool bilinear;        /**< Enable premultiplied-alpha Q8 bilinear texture sampling on textured meshes. */
} em_scene_player_config_t;

static inline em_scene_player_config_t em_scene_player_config_default(void)
{
    em_scene_player_config_t cfg = {
        .max_view_scale = 2.0f,
        .bilinear = false,
    };
    return cfg;
}

#define EM_SCENE_PLAYER_CONFIG_DEFAULT() \
    {                                    \
        .max_view_scale = 2.0f,          \
        .bilinear = false,               \
    }

esp_err_t em_scene_player_init(em_scene_player_t *player,
                               em_disp_t *disp,
                               const em_scene_asset_t *asset);
/* Reserve clip buffers for a view scale above the default limit of 2.0. */
esp_err_t em_scene_player_init_with_view_limit(em_scene_player_t *player,
                                               em_disp_t *disp,
                                               const em_scene_asset_t *asset,
                                               float max_view_scale);
/* Initialize player with explicit runtime configuration (NULL uses defaults). */
esp_err_t em_scene_player_init_with_config(em_scene_player_t *player,
                                           em_disp_t *disp,
                                           const em_scene_asset_t *asset,
                                           const em_scene_player_config_t *config);
esp_err_t em_scene_player_set_bilinear(em_scene_player_t *player, bool enable);
/* Initialize a separate player for the next view. The source remains active
 * on failure. Keep the initialized destination at its original address. */
esp_err_t em_scene_player_prepare_view(em_scene_player_t *next,
                                       const em_scene_player_t *current,
                                       const em_scene_asset_t *asset);
void em_scene_player_deinit(em_scene_player_t *player);

esp_err_t em_scene_player_set_view(em_scene_player_t *player,
                                   float center_x,
                                   float center_y,
                                   float scale);
void em_scene_player_set_pointer(em_scene_player_t *player,
                                 float screen_x,
                                 float screen_y,
                                 bool pressed);
void em_scene_player_set_tilt(em_scene_player_t *player, float tilt_x);
void em_scene_player_set_talk_level(em_scene_player_t *player, float level);
void em_scene_player_set_face_fx(em_scene_player_t *player, const em_scene_face_fx_t *fx);
void em_scene_player_impulse_springs(em_scene_player_t *player, float impulse);
esp_err_t em_scene_player_set_input(em_scene_player_t *player,
                                    uint16_t input_idx,
                                    float value);
esp_err_t em_scene_player_post_event(em_scene_player_t *player,
                                     uint16_t event_idx);
esp_err_t em_scene_player_set_layer_clip(em_scene_player_t *player,
                                         uint16_t layer_idx,
                                         int16_t clip_idx,
                                         uint32_t fade_ms);
esp_err_t em_scene_player_set_channel_override(em_scene_player_t *player,
                                               uint16_t channel_idx,
                                               float value,
                                               float weight);
void em_scene_player_clear_channel_overrides(em_scene_player_t *player);
esp_err_t em_scene_player_set_part_hidden(em_scene_player_t *player,
                                          uint16_t part_idx,
                                          bool hidden);
bool em_scene_player_has_skin(const em_scene_asset_t *asset, const char *name);
/* Select a skin for the next commit. The name is resolved to asset-owned data. */
esp_err_t em_scene_player_set_skin(em_scene_player_t *player, const char *name);
esp_err_t em_scene_player_set_draw_order(em_scene_player_t *player,
                                         const uint16_t *order,
                                         uint16_t count);
esp_err_t em_scene_player_set_part_image(em_scene_player_t *player,
                                         uint16_t part_idx,
                                         const em_image_dsc_t *img);
esp_err_t em_scene_player_advance(em_scene_player_t *player, float dt);
/* Bit i freezes clip time, markers and fades on layer i. Other layers,
 * input bindings and simulation clocks continue to advance. */
esp_err_t em_scene_player_advance_holding(em_scene_player_t *player, float dt, uint16_t held_layers);
esp_err_t em_scene_player_commit(em_scene_player_t *player);
/* Project the live front pose inside the asset's signed open angle interval. */
esp_err_t em_scene_player_commit_turn(em_scene_player_t *player, float degrees);
/* The pose is retained for repeated draws until the next commit. No edits
 * are applied to the animation clock, spring inputs or persistent overrides. */
esp_err_t em_scene_player_commit_pose(em_scene_player_t *player,
                                      const em_scene_pose_edit_t *edits, size_t count);
struct em_canvas;
esp_err_t em_scene_player_draw(em_scene_player_t *player, struct em_canvas *canvas);

/* Set or release an expression on the upper overlay without restarting gait. */
bool em_scene_player_set_profile_expression(em_scene_player_t *player,
                                            em_scene_profile_expression_t expression, bool enabled);

int em_scene_player_find_input(const em_scene_asset_t *asset, const char *id);
int em_scene_player_find_channel(const em_scene_asset_t *asset, const char *id);
int em_scene_player_find_event(const em_scene_asset_t *asset, const char *id);
int em_scene_player_find_clip(const em_scene_asset_t *asset, const char *id);
int em_scene_player_find_layer(const em_scene_asset_t *asset, const char *id);
int em_scene_player_find_part(const em_scene_asset_t *asset, const char *id);
bool em_scene_player_get_layer_playback(const em_scene_player_t *player,
                                        uint16_t layer_idx,
                                        em_scene_playback_t *out);
float em_scene_player_get_channel(const em_scene_player_t *player, uint16_t channel_idx);
void em_scene_player_get_stats(const em_scene_player_t *player, em_scene_stats_t *out);

#ifdef __cplusplus
}
#endif
