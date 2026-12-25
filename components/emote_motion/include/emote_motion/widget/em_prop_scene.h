/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "emote_motion/widget/em_scene_player.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Generic L4 detached-prop protocol ("PRP1") runtime for em_scene_player.
 *
 * Drives oriented multi-view 2-bone IK limbs, optional optical-flow head
 * morphing, and an independent detached prop with contact constraints,
 * depth-sorted occlusion intervals, anticipation/impact squash, and smooth
 * settle handoff back to standard front clips.
 */

#define EM_PROP_SCENE_MAGIC_0 'P'
#define EM_PROP_SCENE_MAGIC_1 'R'
#define EM_PROP_SCENE_MAGIC_2 'P'
#define EM_PROP_SCENE_MAGIC_3 '1'
#define EM_PROP_SCENE_VERSION 1U
#define EM_PROP_SCENE_HEADER_SIZE 20U
#define EM_PROP_SCENE_ID_MAX 32U
#define EM_PROP_SCENE_LABEL_MAX 48U

typedef enum {
    EM_PROP_CONTACT_AIR = 0,
    EM_PROP_CONTACT_GROUND = 1,
    EM_PROP_CONTACT_SHOULDER = 2,
    EM_PROP_CONTACT_HAND = 3,
} em_prop_contact_t;

typedef enum {
    EM_PROP_CURVE_EASE = 0,
    EM_PROP_CURVE_FALL = 1,
    EM_PROP_CURVE_RISE = 2,
    EM_PROP_CURVE_GLIDE = 3,
    EM_PROP_CURVE_DRIVE = 4,
    EM_PROP_CURVE_ARC = 5,
    EM_PROP_CURVE_LAUNCH = 6,
    EM_PROP_CURVE_RETURN = 7,
} em_prop_curve_t;

typedef enum {
    EM_PROP_DIR_DOWN = 0,
    EM_PROP_DIR_UP = 1,
    EM_PROP_DIR_LEFT = 2,
    EM_PROP_DIR_RIGHT = 3,
} em_prop_dir_t;

typedef enum {
    EM_PROP_DEPTH_FRONT = 0,
    EM_PROP_DEPTH_NEAR_LEG = 1,
    EM_PROP_DEPTH_WAIST = 2,
} em_prop_depth_t;

enum {
    EM_PROP_CLIP_FLAG_CROSS_FEET = 1U << 0,
    EM_PROP_CLIP_FLAG_EXIT_ROLL = 1U << 1,
    EM_PROP_CLIP_FLAG_HIDE_PROP = 1U << 2,
};

typedef struct em_prop_scene em_prop_scene_t;

typedef struct {
    const char *id;
    const char *label;
    uint32_t flags;
    uint16_t knot_count;
    uint16_t depth_count;
} em_prop_clip_info_t;

typedef struct {
    float prop_x;
    float prop_y;
    float sole_l;
    float sole_r;
    float impact_gap;
    uint32_t impact_index;
    uint8_t contact_kind;
    uint8_t depth_layer;
    em_scene_point_t hip, nape;
    em_scene_point_t shoulder[2], wrist[2], thigh[2], ankle[2];
    float body_lean, head_roll, yaw;
    float wrist_roll[2];
    float ball_sx, ball_sy;
    int8_t contact_limb; /* 0/1 when attached to a hand or shoulder; -1 otherwise. */
    bool prop_visible;
} em_prop_sample_t;

/* Compute IEEE CRC32 of a target EMS1 (or raw EMBN) scene blob for PRP1 header binding. */
uint32_t em_prop_scene_crc32(const uint8_t *data, size_t size);

/* Decode and validate a PRP1 asset and bind contact knots against player->asset->actions.
 * If expected_crc != 0, header.embin_crc must match it (e.g. em_prop_scene_crc32 of the EMS1 bundle).
 */
em_prop_scene_t *em_prop_scene_create(const uint8_t *data, size_t size,
                                      const em_scene_player_t *player,
                                      uint32_t expected_crc);

void em_prop_scene_destroy(em_prop_scene_t *scene);

uint32_t em_prop_scene_clip_count(const em_prop_scene_t *scene);

bool em_prop_scene_clip_info(const em_prop_scene_t *scene, uint32_t index,
                             em_prop_clip_info_t *out);

bool em_prop_scene_handles(const em_prop_scene_t *scene, const char *action_id);

uint16_t em_prop_scene_settle_ms(const em_prop_scene_t *scene);

void em_prop_scene_set_view_scale(em_prop_scene_t *scene, float scale);
/* Map stage coordinates to framebuffer coordinates as position * scale + offset. */
void em_prop_scene_set_view_transform(em_prop_scene_t *scene, float scale,
                                      float offset_x, float offset_y);

bool em_prop_scene_draw(const em_prop_scene_t *scene, const em_scene_player_t *player,
                        uint16_t *pixels, uint16_t width, uint16_t height, size_t stride,
                        em_prop_sample_t *out_sample);

bool em_prop_scene_draw_settle(const em_prop_scene_t *scene, const em_scene_player_t *player,
                               uint16_t *pixels, uint16_t width, uint16_t height, size_t stride,
                               uint32_t settle_elapsed_ms);

/* Capture the authored stage pose during settle without rendering a framebuffer. */
bool em_prop_scene_sample_settle(const em_prop_scene_t *scene, const em_scene_player_t *player,
                                uint32_t settle_elapsed_ms, em_prop_sample_t *sample);

/* Borrow an unposed head texture from the reference renderer. Consume it
 * before any other head sample or draw on this prop scene. */
typedef struct {
    const uint16_t *pixels;
    const uint8_t *alpha;
    uint16_t width, height, stride, alpha_stride;
    float x, y;
    bool mirrored;
} em_prop_head_frame_t;

bool em_prop_scene_sample_head(const em_prop_scene_t *scene, float yaw, em_prop_head_frame_t *frame);

#ifdef __cplusplus
}
#endif
