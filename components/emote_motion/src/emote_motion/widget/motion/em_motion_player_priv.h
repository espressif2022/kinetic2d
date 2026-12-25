/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "emote_motion/common/em_config_internal.h"
#include "emote_motion/common/em_mesh_frac.h"
#include "emote_motion/core/em_obj.h"
#include "emote_motion/widget/em_mesh_img.h"
#include "emote_motion/widget/em_motion_scene.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Max control points in a SINGLE segment (not total joints across all segments).
 * Cubic-bezier closed loop with N anchors has 3N+1 control points; N=20 -> 61.
 * Decoupled from EM_MOTION_SCENE_MAX_POINTS to keep per-call scratch bounded.
 */
#define MOTION_BEZIER_MAX_PTS       EM_MOTION_SCENE_MAX_SEG_CTRL_POINTS
/*
 * Control points use the cubic-Bezier polygon format: n = 3k+1
 * (k segments, adjacent segments share one endpoint).
 * Only pts[0], pts[3], pts[6], ... lie on the curve; interior pts are handles.
 */
#define MOTION_BEZIER_SEGS_PER_SEG  EM_MOTION_BEZIER_STROKE_SEGS_PER_SEG
#define MOTION_BEZIER_FILL_LOOP_SEGS_PER_SEG EM_MOTION_BEZIER_FILL_LOOP_SEGS_PER_SEG
#define MOTION_BEZIER_FILL_SEGS     EM_MOTION_BEZIER_FILL_SEGS
#define MOTION_HUB_FILL_MAX_PTS     EM_MOTION_HUB_FILL_MAX_POINTS
#define MOTION_BEZIER_FILL_USE_SCANLINE EM_MOTION_BEZIER_FILL_USE_SCANLINE

#define MOTION_BEZIER_FILL_MAX_TESS   ((((MOTION_BEZIER_MAX_PTS - 1U) / 3U) * MOTION_BEZIER_FILL_LOOP_SEGS_PER_SEG) + 1U)
#define MOTION_BEZIER_STROKE_MAX_TESS ((((MOTION_BEZIER_MAX_PTS - 1U) / 3U) * MOTION_BEZIER_SEGS_PER_SEG) + 1U)
#define MOTION_BEZIER_MAX_TESS        ((MOTION_BEZIER_FILL_MAX_TESS > MOTION_BEZIER_STROKE_MAX_TESS) ? \
                                       MOTION_BEZIER_FILL_MAX_TESS : MOTION_BEZIER_STROKE_MAX_TESS)

#if (MOTION_BEZIER_FILL_MAX_TESS * 2U) > MOTION_HUB_FILL_MAX_PTS
#error "MOTION_HUB_FILL_MAX_PTS is too small for generic BEZIER_FILL tessellation"
#endif

typedef struct {
    int32_t x;
    int32_t y;
} em_motion_player_screen_point_t;

typedef struct {
    em_mesh_img_point_q8_t external_mesh[MOTION_HUB_FILL_MAX_PTS];
    em_mesh_img_point_q8_t ring_pts[(EM_MOTION_RING_SEGS_MAX + 1U) * 2U];
    em_mesh_img_point_q8_t bezier_pts[(MOTION_BEZIER_MAX_TESS + 1U) * 2U];
    int32_t bezier_ox[MOTION_BEZIER_MAX_TESS + 1U];
    int32_t bezier_oy[MOTION_BEZIER_MAX_TESS + 1U];
    int32_t bezier_ix[MOTION_BEZIER_MAX_TESS + 1U];
    int32_t bezier_iy[MOTION_BEZIER_MAX_TESS + 1U];
    float hub_ox[MOTION_BEZIER_MAX_TESS + 1U];
    float hub_oy[MOTION_BEZIER_MAX_TESS + 1U];
    em_mesh_img_point_q8_t hub_pts[MOTION_HUB_FILL_MAX_PTS];
    em_mesh_img_point_q8_t fill_pts[(MOTION_BEZIER_FILL_SEGS + 1U) * 2U];
    em_motion_player_screen_point_t fill_upper[MOTION_BEZIER_FILL_SEGS + 1U];
    em_motion_player_screen_point_t fill_lower[MOTION_BEZIER_FILL_SEGS + 1U];
    em_motion_player_screen_point_t ctrl_pts[MOTION_BEZIER_MAX_PTS];
} em_motion_player_runtime_scratch_t;

uint8_t em_motion_player_ring_segs(float radius);
esp_err_t em_motion_player_apply_capsule(em_obj_t *obj,
        const em_motion_player_screen_point_t *a,
        const em_motion_player_screen_point_t *b,
        int32_t thick);
esp_err_t em_motion_player_apply_ring(em_obj_t *obj,
                                       em_motion_player_runtime_scratch_t *scratch,
                                       const em_motion_player_screen_point_t *c,
                                       int32_t radius, int32_t thick, uint8_t segs);
esp_err_t em_motion_player_apply_bezier(em_obj_t *obj,
        em_motion_player_runtime_scratch_t *scratch,
        const em_motion_player_screen_point_t *ctrl,
        uint8_t n, int32_t thick, bool loop);
esp_err_t em_motion_player_apply_bezier_fill(em_obj_t *obj,
        em_motion_player_runtime_scratch_t *scratch,
        const em_motion_player_screen_point_t *ctrl,
        uint8_t n);

uint16_t em_motion_player_layout_timer_period_ms(const em_motion_layout_t *layout);
int16_t em_motion_player_layout_damping_div(const em_motion_layout_t *layout);
em_opa_t em_motion_player_segment_opacity(const em_motion_segment_t *seg);
em_color_t em_motion_player_resolve_fill_color(const em_motion_player_t *rt,
        const em_motion_segment_t *seg);
bool em_motion_player_segment_layer_visible(const em_motion_player_t *rt,
        const em_motion_segment_t *seg);
esp_err_t em_motion_player_apply_resource_uv(const em_motion_player_t *rt, uint8_t seg_idx,
        em_obj_t *obj, uint8_t cols, uint8_t rows);
esp_err_t em_motion_player_bind_segment_style(em_motion_player_t *player, uint8_t seg_idx,
        em_obj_t *obj, const em_img_src_t *solid_src);

#ifdef __cplusplus
}
#endif
