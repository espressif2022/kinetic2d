/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "emote_motion/widget/em_action.h"
#include "emote_motion/widget/em_motion_scene.h"

#ifdef __cplusplus
extern "C" {
#endif

#define EM_SCENE_ASSET_SCHEMA_VERSION 1U
#define EM_SCENE_MAX_NODES            64U
#define EM_SCENE_DRAW_ATTACHMENT_BASE 64U
#define EM_SCENE_MAX_CLIPS            8U
#define EM_SCENE_MAX_FILTERS          16U
#define EM_SCENE_MAX_SPRINGS          8U
#define EM_SCENE_SPRING_MAX_TERMS     6U

typedef struct {
    float x;
    float y;
} em_scene_point_t;

typedef enum {
    EM_SCENE_PART_FILL = 0,
    EM_SCENE_PART_STRIP = 1,
    EM_SCENE_PART_LOOP = 2,
    EM_SCENE_PART_MESH_GRID = 3,
} em_scene_part_kind_t;

typedef enum {
    EM_SCENE_FILL_EVENODD = 0,
    EM_SCENE_FILL_NONZERO = 1,
} em_scene_fill_rule_t;

typedef struct {
    const char *id;
    uint16_t point_offset;
    uint16_t point_count;
    uint8_t kind;         /* em_scene_part_kind_t */
    uint8_t fill_rule;    /* em_scene_fill_rule_t */
    uint8_t color_idx;    /* 1-based into palette[], 0 = default */
    uint8_t texture_idx;  /* 1-based into resources[], 0 = solid colour */
    uint8_t stroke_width;
    uint8_t opacity;
    bool is_ellipse;
    float ellipse[4];     /* cx, cy, rx, ry */
    uint8_t mesh_cols;    /* EM_SCENE_PART_MESH_GRID: grid cols (0 = 1) */
    uint8_t mesh_rows;    /* EM_SCENE_PART_MESH_GRID: grid rows (0 = 1) */
    uint8_t marker_x, marker_y, marker_radius; /* texture pixels, radius 0 = absent */
} em_scene_part_t;

typedef struct {
    const char *id;
    int16_t parent;        /* -1 for root */
    int16_t part_idx;      /* -1 for transform-only group node */
    int16_t clip_node_idx; /* -1 if unclipped; references an ellipse clip node */
    uint16_t mask_w;       /* >0 if this node owns an A8 ROI clip buffer */
    uint16_t mask_h;
    float pivot[2];
    float base_tx;
    float base_ty;
    float base_rot;
    float base_sx;
    float base_sy;
    float depth_x;
    float depth_y;
    bool ignore_parent_rot_scale; /* Inherit parent pivot translation only */
} em_scene_node_t;

typedef enum {
    EM_SCENE_DEFORM_CURVE_SPRING = 0,
    EM_SCENE_DEFORM_MORPH = 1,
    EM_SCENE_DEFORM_BAND_SHIFT = 2, /* World-space smoothstep X shift along Y span */
} em_scene_deformer_kind_t;

typedef struct {
    uint8_t kind;
    uint16_t node_idx;
    uint16_t channel_idx;
    float disp_x;
    float disp_y;
    float x_pow;
    float y_pow;
    uint16_t morph_offset; /* Index into em_scene_asset_t.morph_deltas[] for EM_SCENE_DEFORM_MORPH */
    uint16_t morph_count;  /* Number of delta points (1..target part->point_count) */
    float morph_scale;     /* Multiplier applied to channel weight */
} em_scene_deformer_t;

typedef enum {
    EM_SCENE_ATTR_TX = 0,
    EM_SCENE_ATTR_TY = 1,
    EM_SCENE_ATTR_ROT = 2,
    EM_SCENE_ATTR_SX = 3,
    EM_SCENE_ATTR_SY = 4,
    EM_SCENE_ATTR_SY_MIN_PX = 5, /* max(bias, ry * channel) / ry */
    EM_SCENE_ATTR_PARALLAX_X = 6,
    EM_SCENE_ATTR_PARALLAX_Y = 7,
} em_scene_node_attr_t;

typedef struct {
    uint16_t channel_idx;
    int16_t node_idx; /* -1 for global parallax driver */
    uint8_t attr;     /* em_scene_node_attr_t */
    float scale;
    float bias;
    bool additive;
    bool abs_val;
} em_scene_node_binding_t;

typedef enum {
    EM_SCENE_FILTER_LOOK_SMOOTH = 0,
    /* p0=rate, p1=idle_freq_x, p2=idle_amp_x, p3=idle_freq_y, p4=idle_amp_y */
    EM_SCENE_FILTER_OSC_SIN = 1,
    /* p0=freq, p1=amp, p2=phase */
    EM_SCENE_FILTER_SPRING = 2,
    /* p0=stiffness, p1=damping, p2=gain_a, p3=gain_b; reads inputs in_a/in_b */
    EM_SCENE_FILTER_PERIODIC_EVENT = 3,
    /* p0=period_s, p1=delay_s; posts events in_a then in_b */
} em_scene_filter_kind_t;

typedef struct {
    uint8_t kind;
    uint16_t in_a;
    uint16_t in_b;
    uint16_t out_a;
    uint16_t out_b;
    float p0;
    float p1;
    float p2;
    float p3;
    float p4;
} em_scene_filter_t;

typedef struct {
    bool enabled;
    float split_x;
    uint16_t event_left;
    uint16_t event_right;
} em_scene_pointer_rule_t;

typedef struct {
    uint16_t channel_idx;
    float weight;
    bool abs_val;
} em_scene_spring_term_t;

typedef struct {
    uint16_t out_channel_idx;
    float omega;
    float zeta;
    float osc_amp;
    float osc_freq;
    uint8_t term_count;
    em_scene_spring_term_t terms[EM_SCENE_SPRING_MAX_TERMS];
} em_scene_spring_t;

typedef enum {
    EM_SCENE_CHAIN_IK2 = 0,
    EM_SCENE_CHAIN_SPRING = 1,
} em_scene_chain_kind_t;

typedef struct {
    uint8_t kind;             /* em_scene_chain_kind_t */
    uint16_t node_idx;        /* Part node deformed in world space */
    int16_t parent_node_idx;  /* Anchor transform node (-1 = identity) */
    int16_t aux_node_idx;     /* Optional bridge node for CHAIN_SPRING (-1 = unused) */
    em_scene_point_t rest[3]; /* Rest polyline r0, r1, r2 in scene space */
    bool rigid_end;            /* For legs, keep the shoe rigid beneath shoe_sock_y. */
    /* IK2 parameters */
    int8_t side;              /* -1 or +1 */
    float bend_sign;          /* -1.0f or +1.0f */
    float ik_mix;             /* 1.0f = pure IK, <1.0f = foreshortened knee blend */
    uint16_t ch_tgt_x;        /* UINT16_MAX = unused */
    uint16_t ch_tgt_y;        /* UINT16_MAX = unused */
    uint16_t ch_raise;        /* UINT16_MAX = pure IK */
    uint16_t ch_swing;        /* UINT16_MAX = 0 */
    float raise_angles_deg[2];
    float swing_deg[2];
    uint16_t ch_shoe_level;   /* UINT16_MAX = disabled */
    float shoe_sock_y;
    float shoe_sole_y;
    bool is_leg;
    bool has_limb_pose;
    bool has_shoe_roll;
    uint16_t ch_limb_pose;    /* Active only when has_limb_pose */
    uint16_t ch_mid_x;        /* UINT16_MAX = 0 */
    uint16_t ch_mid_y;        /* UINT16_MAX = 0 */
    uint16_t ch_shoe_roll;    /* Active only when has_shoe_roll */
    bool has_hand_parts;
    uint16_t hand_parts[2];   /* Rigid wrist attachments, open and fist. */
    bool has_hand_curl;
    uint16_t ch_hand_curl;    /* Active only when has_hand_curl */
    /* CHAIN_SPRING parameters */
    uint16_t ch_spring;       /* UINT16_MAX = 0 */
    float p1_aux_mix;
    float p2_aux_mix;
    float p1_dx_gain;
    float p1_dy_gain;
    float p2_dx_gain;
    float p2_dy_gain;
    float p2_abs_dx_gain;
    float p2_abs_dy_gain;
    uint16_t upper_part; /* One-based upper sleeve/thigh layer for split IK2 limbs, zero if absent. */
    uint16_t held_part;  /* One-based wrist-attached held prop layer for IK2 arms, zero if absent. */
} em_scene_chain_t;

/* Stage-space goal offsets in total limb lengths. The tip keeps its authored orientation. */
typedef struct {
    uint16_t upper, lower, tip;
    uint16_t target_x, target_y;
    float bend_sign;
} em_scene_ik_binding_t;

typedef struct {
    int16_t eye_node_idx;   /* -1 if unused */
    int16_t iris_node_idx;  /* -1 if unused */
    em_scene_point_t center;
    uint16_t eyelid_part;  /* One-based part index, zero if unused. */
    uint16_t brow_part;    /* One-based part index, zero if unused. */
} em_scene_face_eye_t;

/* Horizontal depth at the first and last mesh rows in scene pixels.
 * Curve rolls the outer columns back. Slope shears the top edge. */
typedef struct {
    uint16_t part;
    uint16_t shrink; /* 0 = uniform, 1 = taper to zero at bottom, 2 = rigid */
    float top, bottom, slope, curve, top_gain;
} em_scene_turn_part_t;

typedef struct {
    int16_t torso_node_idx; /* -1 if unused */
    int16_t head_node_idx;  /* -1 if unused */
    int16_t bangs_node_idx; /* -1 if unused */
    em_scene_face_eye_t eyes[2];
    float head_yaw_px;
    float head_bg_yaw_gain;
    float head_bangs_yaw_gain;
    float head_yaw_sx_loss;
    float head_squash_y_gain;
    float eye_yaw_px;
    float gaze_x_px;
    float gaze_y_px;
    float eye_open_threshold;
    float eye_happy_threshold;
    float look_rate;
    float tilt_look_gain;
    float pointer_radius;
    bool baked_mouth;
    em_scene_point_t mouth;
    em_scene_point_t cheeks[2];
    uint16_t lash_color;
    uint16_t mouth_line_color;
    uint16_t mouth_in_color;
    uint16_t tongue_color;
    uint16_t blush_color;
    float blush_rx;
    float blush_ry;
    float blush_max_alpha;
    float eye_half_w;
    float eye_stroke;
    float mouth_closed_half_w;
    float mouth_closed_stroke;
    float mouth_open_stroke;
    uint16_t ch_body_lean;
    uint16_t ch_squash;
    uint16_t ch_head_y;
    uint16_t ch_yaw;
    uint16_t ch_roll;
    uint16_t ch_gaze_x;
    uint16_t ch_gaze_y;
    uint16_t ch_eye_open;
    uint16_t ch_eye_smile;
    uint16_t ch_wink_r;
    uint16_t ch_mouth_open;
    uint16_t ch_mouth_smile;
    uint16_t ch_blush;
    uint16_t ch_look_scale;
    uint16_t ch_press_react;
    uint16_t in_talk_level; /* UINT16_MAX = use talk_level fallback */
    bool has_arm_in_front;
    uint16_t ch_arm_in_front;
    int16_t arm_l_node_idx;
    int16_t arm_r_node_idx;
    uint16_t ch_brow_raise;
    uint16_t ch_brow_inner_raise;
    bool tapered_lids; /* Taper the closed lash and narrow smiling eye apertures. */
    float turn_reference_deg, turn_limit_deg, turn_face_dx, turn_width_loss;
    uint16_t turn_part_count;
    const em_scene_turn_part_t *turn_parts;
} em_scene_face_t;

typedef struct {
    uint16_t channel;
    float threshold;
    uint16_t part, anchor; /* Drawable index or EM_SCENE_DRAW_ATTACHMENT_BASE + attachment slot. */
    bool before;
} em_scene_order_rule_t;

typedef struct {
    uint16_t channel;
    float threshold;
    uint16_t first, second;
} em_scene_variant_t;

typedef struct {
    uint16_t slot, part;
    const char *skin;
} em_scene_outfit_t;

typedef struct {
    uint16_t channel;
    float threshold;
    uint16_t slot;
    const char *skin;
    uint16_t parts[2]; /* UINT16_MAX in a named skin means use the default for that state. */
} em_scene_attachment_t;

typedef struct {
    const em_scene_order_rule_t *order;
    size_t order_count;
    const em_scene_variant_t *variants;
    size_t variant_count;
    const em_scene_outfit_t *outfits;
    size_t outfit_count;
    const em_scene_attachment_t *attachments;
    size_t attachment_count;
} em_scene_presentation_t;

typedef struct {
    uint16_t node;
    uint16_t first;
    uint16_t second;
    em_scene_point_t from;
    em_scene_point_t to;
    /* 0 selects a spatial axis; otherwise a uniform weight from channel (value - 1). */
    uint16_t weight_channel;
} em_scene_anchor_blend_t;

typedef struct {
    uint32_t schema_version;
    float viewbox_x;
    float viewbox_y;
    float viewbox_w;
    float viewbox_h;
    float default_center_x;
    float default_center_y;
    float default_scale;
    float pointer_pivot_x;
    float pointer_pivot_y;
    float pointer_extent_x;
    float pointer_extent_y;
    uint8_t default_stroke_width;
    const uint32_t *palette;
    uint16_t palette_count;
    const em_motion_resource_t *resources;
    uint16_t resource_count;
    const em_scene_point_t *rest_points;
    uint16_t point_count;
    const em_scene_part_t *parts;
    uint16_t part_count;
    const em_scene_node_t *nodes;
    uint16_t node_count;
    const em_scene_deformer_t *deformers;
    uint16_t deformer_count;
    const em_scene_point_t *morph_deltas;
    uint16_t morph_delta_count;
    const em_scene_filter_t *filters;
    uint16_t filter_count;
    const em_scene_node_binding_t *node_bindings;
    uint16_t node_binding_count;
    const em_scene_spring_t *springs;
    uint16_t spring_count;
    const em_scene_chain_t *chains;
    uint16_t chain_count;
    em_scene_pointer_rule_t pointer_rule;
    const em_action_asset_t *actions;
    const em_scene_face_t *face;
    const em_scene_ik_binding_t *ik_bindings;
    uint16_t ik_binding_count;
    const em_scene_presentation_t *presentation;
    const em_scene_anchor_blend_t *anchor_blends;
    uint16_t anchor_blend_count;
    /* Zero means an older asset whose bindings must be inspected. */
    uint16_t profile_expressions;
} em_scene_asset_t;

typedef enum {
    EM_SCENE_PROFILE_BLINK = 1,
    EM_SCENE_PROFILE_SMILE = 2,
} em_scene_profile_expression_t;

#ifdef __cplusplus
}
#endif
