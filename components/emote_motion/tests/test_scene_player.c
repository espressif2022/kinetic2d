/* SPDX-License-Identifier: Apache-2.0 */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "emote_motion.h"
#include "emote_motion/widget/em_scene_locomotion.h"
#include "emote_motion/widget/em_scene_player.h"

static bool approx(float a, float b, float eps)
{
    return fabsf(a - b) <= eps;
}

static em_scene_asset_t make_minimal_scene(const em_action_asset_t *actions,
                                           const em_scene_node_t *nodes,
                                           uint16_t node_count,
                                           const em_scene_part_t *parts,
                                           uint16_t part_count,
                                           const em_scene_point_t *pts,
                                           uint16_t pt_count,
                                           const uint32_t *palette,
                                           uint16_t pal_count)
{
    return (em_scene_asset_t){
        .schema_version = EM_SCENE_ASSET_SCHEMA_VERSION,
        .viewbox_w = 128.0f,
        .viewbox_h = 128.0f,
        .default_center_x = 64.0f,
        .default_center_y = 64.0f,
        .default_scale = 1.0f,
        .default_stroke_width = 2U,
        .pointer_pivot_x = 64.0f,
        .pointer_pivot_y = 64.0f,
        .pointer_extent_x = 64.0f,
        .pointer_extent_y = 64.0f,
        .palette = palette,
        .palette_count = pal_count,
        .rest_points = pts,
        .point_count = pt_count,
        .parts = parts,
        .part_count = part_count,
        .nodes = nodes,
        .node_count = node_count,
        .actions = actions,
    };
}

static void test_validation_and_cycles(void)
{
    em_canvas_t *canvas = em_canvas_create(128, 128);
    assert(canvas != NULL);
    em_disp_t *disp = em_canvas_display(canvas);

    static const uint32_t palette[] = {0xFFFFFFFFu};
    static const em_scene_point_t pts[] = {
        {20.0f, 20.0f}, {60.0f, 20.0f}, {60.0f, 60.0f}, {20.0f, 60.0f},
    };
    static const em_scene_part_t parts[] = {
        {.id = "strip", .kind = EM_SCENE_PART_STRIP, .fill_rule = EM_SCENE_FILL_EVENODD,
         .color_idx = 0, .texture_idx = 0, .point_offset = 0, .point_count = 4,
         .opacity = 255, .stroke_width = 2},
    };
    static const em_action_asset_t actions = {
        .schema_version = EM_ACTION_SCHEMA_VERSION,
        .viewbox_w = 128,
        .viewbox_h = 128,
    };

    /* 1. Bad schema version */
    static const em_scene_node_t ok_nodes[] = {
        {.parent = -1, .part_idx = 0, .clip_node_idx = -1, .base_sx = 1.0f, .base_sy = 1.0f},
    };
    em_scene_asset_t bad_ver = make_minimal_scene(&actions, ok_nodes, 1, parts, 1, pts, 4, palette, 1);
    bad_ver.schema_version = 99U;
    em_scene_player_t player;
    assert(em_scene_player_init(&player, disp, &bad_ver) == ESP_ERR_INVALID_ARG);

    /* 2. Self-parent cycle */
    static const em_scene_node_t self_cycle[] = {
        {.parent = 0, .part_idx = 0, .clip_node_idx = -1, .base_sx = 1.0f, .base_sy = 1.0f},
    };
    em_scene_asset_t a_self = make_minimal_scene(&actions, self_cycle, 1, parts, 1, pts, 4, palette, 1);
    assert(em_scene_player_init(&player, disp, &a_self) == ESP_ERR_INVALID_ARG);

    /* 3. Two-node cycle */
    static const em_scene_node_t two_cycle[] = {
        {.parent = 1, .part_idx = 0, .clip_node_idx = -1, .base_sx = 1.0f, .base_sy = 1.0f},
        {.parent = 0, .part_idx = -1, .clip_node_idx = -1, .base_sx = 1.0f, .base_sy = 1.0f},
    };
    em_scene_asset_t a_two = make_minimal_scene(&actions, two_cycle, 2, parts, 1, pts, 4, palette, 1);
    assert(em_scene_player_init(&player, disp, &a_two) == ESP_ERR_INVALID_ARG);

    /* 4. Clip reference to non-clip node */
    static const em_scene_node_t bad_clip[] = {
        {.parent = -1, .part_idx = 0, .clip_node_idx = 1, .base_sx = 1.0f, .base_sy = 1.0f},
        {.parent = 0, .part_idx = -1, .clip_node_idx = -1, .base_sx = 1.0f, .base_sy = 1.0f},
    };
    em_scene_asset_t a_clip = make_minimal_scene(&actions, bad_clip, 2, parts, 1, pts, 4, palette, 1);
    assert(em_scene_player_init(&player, disp, &a_clip) == ESP_ERR_INVALID_ARG);

    /* 5. Valid init + set_view bounds */
    em_scene_asset_t good = make_minimal_scene(&actions, ok_nodes, 1, parts, 1, pts, 4, palette, 1);
    assert(em_scene_player_init(&player, disp, &good) == ESP_OK);
    assert(em_scene_player_set_view(&player, 64.0f, 64.0f, 0.1f) == ESP_ERR_INVALID_ARG);
    assert(em_scene_player_set_view(&player, 64.0f, 64.0f, 2.5f) == ESP_ERR_INVALID_ARG);
    assert(em_scene_player_set_view(&player, 64.0f, 64.0f, 1.0f) == ESP_OK);
    em_scene_player_deinit(&player);

    static const em_scene_outfit_t outlets[] = {
        {0, 0, "default"}, {0, UINT16_MAX, "empty"},
    };
    static const em_scene_presentation_t presentation = {.outfits = outlets, .outfit_count = 2};
    good.presentation = &presentation;
    assert(em_scene_player_init(&player, disp, &good) == ESP_OK);
    assert(em_scene_player_commit(&player) == ESP_OK && player.part_visible[0]);
    assert(em_scene_player_set_skin(&player, "empty") == ESP_OK);
    assert(em_scene_player_set_skin(&player, "unregistered") == ESP_ERR_INVALID_ARG);
    assert(em_scene_player_commit(&player) == ESP_OK && !player.part_visible[0]);
    assert(em_scene_player_set_part_hidden(&player, 0, true) == ESP_OK);
    assert(em_scene_player_set_skin(&player, "default") == ESP_OK);
    assert(em_scene_player_commit(&player) == ESP_OK && player.part_visible[0] && player.part_hidden[0]);
    em_scene_player_deinit(&player);
    static const em_scene_outfit_t out_of_bounds[] = {{0, 1, "default"}};
    static const em_scene_presentation_t invalid = {.outfits = out_of_bounds, .outfit_count = 1};
    good.presentation = &invalid;
    assert(em_scene_player_init(&player, disp, &good) == ESP_ERR_INVALID_ARG);

    em_canvas_destroy(canvas);
}

static void test_hierarchy_clip_spring_and_render(void)
{
    em_canvas_t *canvas = em_canvas_create(128, 128);
    assert(canvas != NULL);
    em_disp_t *disp = em_canvas_display(canvas);

    static const uint32_t palette[] = {0xFFFFFFFFu, 0xFF3366CCu, 0xFF222233u};
    /* Part 0: clip ellipse (13 pts, centered at 64,64, rx=20, ry=14) */
    /* Part 1: clipped iris ellipse (13 pts, centered at 64,64, rx=8, ry=8) */
    /* Part 2: spring hair strip (4 pts) */
    #define K 0.5522847498f
    static const em_scene_point_t pts[] = {
        /* Part 0: 0..12 */
        {84.0f, 64.0f}, {84.0f, 64.0f + 14.0f * K}, {64.0f + 20.0f * K, 78.0f}, {64.0f, 78.0f},
        {64.0f - 20.0f * K, 78.0f}, {44.0f, 64.0f + 14.0f * K}, {44.0f, 64.0f},
        {44.0f, 64.0f - 14.0f * K}, {64.0f - 20.0f * K, 50.0f}, {64.0f, 50.0f},
        {64.0f + 20.0f * K, 50.0f}, {84.0f, 64.0f - 14.0f * K}, {84.0f, 64.0f},
        /* Part 1: 13..25 */
        {72.0f, 64.0f}, {72.0f, 64.0f + 8.0f * K}, {64.0f + 8.0f * K, 72.0f}, {64.0f, 72.0f},
        {64.0f - 8.0f * K, 72.0f}, {56.0f, 64.0f + 8.0f * K}, {56.0f, 64.0f},
        {56.0f, 64.0f - 8.0f * K}, {64.0f - 8.0f * K, 56.0f}, {64.0f, 56.0f},
        {64.0f + 8.0f * K, 56.0f}, {72.0f, 64.0f - 8.0f * K}, {72.0f, 64.0f},
        /* Part 2: 26..29 */
        {64.0f, 20.0f}, {64.0f, 32.0f}, {66.0f, 44.0f}, {68.0f, 54.0f},
    };
    #undef K

    static const em_scene_part_t parts[] = {
        {.id = "white", .kind = EM_SCENE_PART_FILL, .fill_rule = EM_SCENE_FILL_EVENODD,
         .color_idx = 0, .texture_idx = 0, .point_offset = 0, .point_count = 13,
         .opacity = 255, .stroke_width = 1, .is_ellipse = true, .ellipse = {64.0f, 64.0f, 20.0f, 14.0f}},
        {.id = "iris", .kind = EM_SCENE_PART_FILL, .fill_rule = EM_SCENE_FILL_EVENODD,
         .color_idx = 1, .texture_idx = 0, .point_offset = 13, .point_count = 13,
         .opacity = 255, .stroke_width = 1, .is_ellipse = true, .ellipse = {64.0f, 64.0f, 8.0f, 8.0f}},
        {.id = "hair", .kind = EM_SCENE_PART_STRIP, .fill_rule = EM_SCENE_FILL_EVENODD,
         .color_idx = 2, .texture_idx = 0, .point_offset = 26, .point_count = 4,
         .opacity = 255, .stroke_width = 3},
    };

    /* Nodes intentionally not in parent-before-child order to verify topological sort:
     * 0: eye_iris (child of 2)
     * 1: eye_white (child of 2, clip mask owner)
     * 2: root (parent = -1)
     * 3: hair_tuft (child of 2)
     */
    static const em_scene_node_t nodes[] = {
        {.parent = 2, .part_idx = 1, .clip_node_idx = 1, .pivot = {64.0f, 64.0f}, .base_sx = 1.0f, .base_sy = 1.0f, .depth_x = 1.0f},
        {.parent = 2, .part_idx = 0, .clip_node_idx = -1, .mask_w = 56, .mask_h = 40, .pivot = {64.0f, 64.0f}, .base_sx = 1.0f, .base_sy = 1.0f, .depth_x = 1.0f},
        {.parent = -1, .part_idx = -1, .clip_node_idx = -1, .pivot = {64.0f, 64.0f}, .base_sx = 1.0f, .base_sy = 1.0f},
        {.parent = 2, .part_idx = 2, .clip_node_idx = -1, .pivot = {64.0f, 64.0f}, .base_sx = 1.0f, .base_sy = 1.0f, .depth_x = 2.0f},
    };

    enum { IN_LOOK_X = 0, IN_LOOK_Y = 1, IN_SPRING = 2, IN_EYE_WIDTH };
    enum { CH_HEAD_ROT = 0, CH_EYE_OPEN = 1, CH_GAZE_X = 2, CH_SPRING = 3, CH_PARALLAX_X = 4, CH_EYE_WIDTH };
    enum { CLIP_BLINK = 0 };
    enum { LAYER_BIND = 0, LAYER_BLINK = 1 };
    enum { EV_BLINK = 0 };

    static const em_action_input_desc_t inputs[] = {
        {"look_x", -1.0f, 1.0f, 0.0f},
        {"look_y", -1.0f, 1.0f, 0.0f},
        {"spring_angle", -0.5f, 0.5f, 0.0f},
        {"eye_width", 0.4f, 1.0f, 1.0f},
    };
    static const em_action_channel_desc_t channels[] = {
        {"head_rot", -0.25f, 0.25f, 0.0f},
        {"eye_open", 0.0f, 1.0f, 1.0f},
        {"gaze_x", -10.0f, 10.0f, 0.0f},
        {"spring_out", -0.5f, 0.5f, 0.0f},
        {"parallax_x", -1.0f, 1.0f, 0.0f},
        {"eye_width", 0.4f, 1.0f, 1.0f},
    };
    static const em_action_key_t blink_keys[] = {
        {0, 1.0f}, {90, 0.0f}, {180, 1.0f},
    };
    static const em_action_track_t blink_tracks[] = {
        {CH_EYE_OPEN, EM_ACTION_INTERP_LINEAR, blink_keys, 3},
    };
    static const em_action_clip_t clips[] = {
        {"blink", 180, false, blink_tracks, 1, NULL, 0},
    };
    static const em_action_layer_desc_t layers[] = {
        {"bind", 0, EM_ACTION_LAYER_OVERRIDE, EM_ACTION_DRIVER_BINDINGS, -1, 0xFFFFFFFFu, 1.0f},
        {"blink", 1, EM_ACTION_LAYER_OVERRIDE, EM_ACTION_DRIVER_CLIP, -1, (1u << CH_EYE_OPEN), 1.0f},
    };
    static const em_action_binding_t bindings[] = {
        {EM_ACTION_OP_LINEAR, IN_LOOK_X, 0, CH_HEAD_ROT, LAYER_BIND, 0.06f, 0.0f},
        {EM_ACTION_OP_LINEAR, IN_LOOK_X, 0, CH_GAZE_X, LAYER_BIND, 4.0f, 0.0f},
        {EM_ACTION_OP_LINEAR, IN_SPRING, 0, CH_SPRING, LAYER_BIND, 1.0f, 0.0f},
        {EM_ACTION_OP_LINEAR, IN_LOOK_X, 0, CH_PARALLAX_X, LAYER_BIND, 1.0f, 0.0f},
        {EM_ACTION_OP_LINEAR, IN_EYE_WIDTH, 0, CH_EYE_WIDTH, LAYER_BIND, 1.0f, 0.0f},
    };
    static const em_action_event_desc_t events[] = {
        {"blink", LAYER_BLINK, CLIP_BLINK, 0, EM_ACTION_RETRIGGER_RESTART},
    };
    static const em_action_asset_t actions = {
        .schema_version = EM_ACTION_SCHEMA_VERSION,
        .viewbox_w = 128,
        .viewbox_h = 128,
        .inputs = inputs,
        .input_count = 4,
        .channels = channels,
        .channel_count = 6,
        .clips = clips,
        .clip_count = 1,
        .layers = layers,
        .layer_count = 2,
        .bindings = bindings,
        .binding_count = 5,
        .events = events,
        .event_count = 1,
    };

    static const em_scene_node_binding_t node_bindings[] = {
        {.node_idx = 2, .attr = EM_SCENE_ATTR_ROT, .channel_idx = CH_HEAD_ROT, .scale = 1.0f},
        {.node_idx = 1, .attr = EM_SCENE_ATTR_SY_MIN_PX, .channel_idx = CH_EYE_OPEN, .scale = 1.0f, .bias = 0.1f},
        {.node_idx = 1, .attr = EM_SCENE_ATTR_SX, .channel_idx = CH_EYE_WIDTH, .scale = 1.0f},
        {.node_idx = 0, .attr = EM_SCENE_ATTR_TX, .channel_idx = CH_GAZE_X, .scale = 1.0f},
        {.node_idx = -1, .attr = EM_SCENE_ATTR_PARALLAX_X, .channel_idx = CH_PARALLAX_X, .scale = 1.0f},
    };
    static const em_scene_deformer_t deformers[] = {
        {.kind = EM_SCENE_DEFORM_CURVE_SPRING, .node_idx = 3, .channel_idx = CH_SPRING,
         .disp_x = 12.0f, .disp_y = 6.0f, .x_pow = 2.0f, .y_pow = 1.0f},
    };
    static const em_scene_filter_t filters[] = {
        {.kind = EM_SCENE_FILTER_LOOK_SMOOTH, .out_a = IN_LOOK_X, .out_b = IN_LOOK_Y,
         .p0 = 10.0f, .p1 = 1.2f, .p2 = 0.6f, .p3 = 0.9f, .p4 = 0.4f},
        {.kind = EM_SCENE_FILTER_SPRING, .in_a = IN_LOOK_X, .out_a = IN_SPRING,
         .p0 = 140.0f, .p1 = 14.0f, .p2 = 0.2f},
        {.kind = EM_SCENE_FILTER_PERIODIC_EVENT, .in_a = EV_BLINK, .in_b = EV_BLINK,
         .p0 = 2.0f, .p1 = 0.0f},
    };

    em_scene_asset_t asset = make_minimal_scene(&actions, nodes, 4, parts, 3, pts, 30, palette, 3);
    asset.node_bindings = node_bindings;
    asset.node_binding_count = 5;
    asset.deformers = deformers;
    asset.deformer_count = 1;
    asset.filters = filters;
    asset.filter_count = 3;
    asset.pointer_rule = (em_scene_pointer_rule_t){
        .enabled = true, .split_x = 64.0f, .event_left = EV_BLINK, .event_right = EV_BLINK,
    };

    em_scene_player_t player;
    assert(em_scene_player_init(&player, disp, &asset) == ESP_OK);
    assert(em_scene_player_find_input(&asset, "look_x") == IN_LOOK_X);
    assert(em_scene_player_find_channel(&asset, "eye_open") == CH_EYE_OPEN);
    assert(em_scene_player_find_event(&asset, "blink") == EV_BLINK);
    assert(em_scene_player_find_input(&asset, "missing") == -1);

    assert(em_scene_player_set_layer_clip(&player, LAYER_BLINK, CLIP_BLINK, 0) == ESP_OK);
    assert(em_scene_player_set_channel_override(&player, CH_GAZE_X, 2.f, 1.f) == ESP_OK);
    em_scene_playback_t held;
    for (int i = 0; i < 12; ++i) {
        assert(em_scene_player_advance_holding(&player, .02f, 1U << LAYER_BLINK) == ESP_OK);
        assert(em_scene_player_get_layer_playback(&player, LAYER_BLINK, &held));
        assert(held.position_ms == 0 && !held.finished);
        assert(em_scene_player_get_channel(&player, CH_GAZE_X) == 2.f);
    }
    assert(em_scene_player_advance(&player, .02f) == ESP_OK);
    assert(em_scene_player_get_layer_playback(&player, LAYER_BLINK, &held));
    assert(held.position_ms == 20);
    const float gaze = em_scene_player_get_channel(&player, CH_GAZE_X);
    em_scene_pose_edit_t edits[] = {{CH_GAZE_X, -1.f, true}, {CH_EYE_WIDTH, .5f, false}};
    assert(em_scene_player_commit_pose(&player, edits, 2) == ESP_OK);
    assert(em_scene_player_get_channel(&player, CH_GAZE_X) == gaze);
    assert(em_scene_player_draw(&player, NULL) == ESP_ERR_INVALID_ARG);
    assert(em_scene_player_get_channel(&player, CH_GAZE_X) == gaze);
    edits[1].channel = CH_GAZE_X;
    assert(em_scene_player_commit_pose(&player, edits, 2) == ESP_ERR_INVALID_ARG);
    assert(em_scene_player_commit(&player) == ESP_OK);
    assert(player.pose_edit_count == 0);
    em_scene_player_deinit(&player);
    assert(em_scene_player_init(&player, disp, &asset) == ESP_OK);

    /* A pure horizontal scale change must invalidate the same-pose clip cache. */
    assert(em_scene_player_advance(&player, 0.01f) == ESP_OK);
    assert(em_scene_player_commit(&player) == ESP_OK);
    em_scene_clip_state_t *mask = &player.clips[0];
    size_t sample = (size_t)(64 - mask->clip.y) * mask->clip.stride + 77 - mask->clip.x;
    assert(mask->coverage[sample] == 255);
    uint32_t rebuilds = player.stats.mask_rebuilds;
    assert(em_scene_player_set_input(&player, IN_EYE_WIDTH, 0.45f) == ESP_OK);
    assert(em_scene_player_advance(&player, 0.01f) == ESP_OK);
    assert(em_scene_player_commit(&player) == ESP_OK);
    assert(player.stats.mask_rebuilds == rebuilds + 1);
    assert(mask->coverage[sample] == 0);
    assert(em_scene_player_set_input(&player, IN_EYE_WIDTH, 1.0f) == ESP_OK);

    /* Pointer drag + release triggers blink event. */
    em_scene_player_set_pointer(&player, 110.0f, 64.0f, true);
    assert(em_scene_player_advance(&player, 0.03f) == ESP_OK);
    assert(em_scene_player_commit(&player) == ESP_OK);
    assert(em_scene_player_get_channel(&player, CH_GAZE_X) > 0.1f);

    em_scene_player_set_pointer(&player, 110.0f, 64.0f, false);
    assert(em_scene_player_advance(&player, 0.09f) == ESP_OK);
    assert(em_scene_player_commit(&player) == ESP_OK);
    /* Blink is near midpoint -> eye_open < 0.3 */
    assert(em_scene_player_get_channel(&player, CH_EYE_OPEN) < 0.3f);

    /* Commit again with same state: mask cache must hit (no extra rebuild). */
    em_scene_stats_t s0, s1;
    em_scene_player_get_stats(&player, &s0);
    assert(em_scene_player_commit(&player) == ESP_OK);
    em_scene_player_get_stats(&player, &s1);
    assert(s1.mask_rebuilds == s0.mask_rebuilds);

    /* Render into RGB565 buffer and confirm non-zero pixels are drawn. */
    uint16_t *fb = calloc(128U * 128U, sizeof(uint16_t));
    assert(fb != NULL);
    assert(em_canvas_begin_frame(canvas, fb, 128) == ESP_OK);
    assert(em_scene_player_draw(&player, canvas) == ESP_OK);
    em_canvas_end_frame(canvas);

    size_t non_black = 0;
    for (size_t i = 0; i < 128U * 128U; i++) {
        if (fb[i] != 0U) {
            non_black++;
        }
    }
    assert(non_black > 50U);

    /* Jittered dt step stress (20ms..120ms) past periodic event boundary. */
    const float dts[] = {0.02f, 0.05f, 0.12f, 0.033f, 0.08f, 0.04f};
    for (int i = 0; i < 36; i++) {
        assert(em_scene_player_advance(&player, dts[i % 6]) == ESP_OK);
        assert(em_scene_player_commit(&player) == ESP_OK);
        assert(approx(player.nodes[2].world.m[0] * player.nodes[2].world.m[4] -
                      player.nodes[2].world.m[1] * player.nodes[2].world.m[3],
                      1.0f, 1e-4f));
    }

    em_scene_player_deinit(&player);

    const float zoom_scale = 0.85f * 3.0f;
    assert(em_scene_player_init_with_view_limit(&player, disp, &asset, EM_SCENE_MAX_VIEW_SCALE) == ESP_OK);
    assert(em_scene_player_set_view(&player, 64.0f, 64.0f, zoom_scale) == ESP_OK);
    assert(em_scene_player_commit(&player) == ESP_OK);
    assert(mask->clip.width == (uint16_t)ceilf(56.0f * player.view_scale));
    assert(mask->clip.height == (uint16_t)ceilf(40.0f * player.view_scale));
    memset(fb, 0, 128U * 128U * sizeof(uint16_t));
    assert(em_canvas_begin_frame(canvas, fb, 128) == ESP_OK);
    assert(em_scene_player_draw(&player, canvas) == ESP_OK);
    em_canvas_end_frame(canvas);
    assert(fb[64U * 128U + 64U] != 0U);

    /* At maximum pan a moving character can go past the default view bounds. */
    assert(em_scene_player_set_view(&player, -144.0f, 272.0f, zoom_scale) == ESP_OK);
    em_scene_player_t next = {0};
    assert(em_scene_player_prepare_view(&next, &player, &asset) == ESP_OK);
    assert(next.view_x == player.view_x && next.view_y == player.view_y);
    assert(next.view_scale == player.view_scale);
    assert(em_scene_player_commit(&next) == ESP_OK);
    em_scene_player_deinit(&next);
    em_scene_player_deinit(&player);
    free(fb);
    em_canvas_destroy(canvas);
}

static void test_morph_deformer(void)
{
    em_canvas_t *canvas = em_canvas_create(128, 128);
    assert(canvas != NULL);
    em_disp_t *disp = em_canvas_display(canvas);

    static const uint32_t palette[] = {0xFF332211u};
    /* Closed 7-point mouth bezier fill centered near (64, 64) */
    static const em_scene_point_t pts[] = {
        {54.0f, 64.0f}, {59.0f, 64.0f}, {69.0f, 64.0f}, {74.0f, 64.0f},
        {69.0f, 64.0f}, {59.0f, 64.0f}, {54.0f, 64.0f},
    };
    static const em_scene_point_t deltas[] = {
        /* Target 0: mouth_open (7 pts) expands vertically */
        {0.0f, 0.0f}, {0.0f, -6.0f}, {0.0f, -6.0f}, {0.0f, 0.0f},
        {0.0f, 10.0f}, {0.0f, 10.0f}, {0.0f, 0.0f},
        /* Target 1: mouth_smile (7 pts) lifts corners */
        {-4.0f, -3.0f}, {0.0f, 0.0f}, {0.0f, 0.0f}, {4.0f, -3.0f},
        {0.0f, 0.0f}, {0.0f, 0.0f}, {-4.0f, -3.0f},
    };
    static const em_scene_part_t parts[] = {
        {.id = "mouth", .kind = EM_SCENE_PART_FILL, .fill_rule = EM_SCENE_FILL_EVENODD,
         .color_idx = 1, .texture_idx = 0, .point_offset = 0, .point_count = 7,
         .opacity = 255, .stroke_width = 1},
    };
    static const em_scene_node_t nodes[] = {
        {.parent = -1, .part_idx = -1, .clip_node_idx = -1, .pivot = {64.0f, 64.0f}, .base_sx = 1.0f, .base_sy = 1.0f},
        {.parent = 0, .part_idx = 0, .clip_node_idx = -1, .pivot = {64.0f, 64.0f}, .base_sx = 1.0f, .base_sy = 1.0f},
    };
    static const em_action_input_desc_t inputs[] = {
        {"open", 0.0f, 1.0f, 0.0f},
        {"smile", 0.0f, 1.0f, 0.0f},
        {"rot", -1.0f, 1.0f, 0.0f},
    };
    static const em_action_channel_desc_t channels[] = {
        {"open", 0.0f, 1.0f, 0.0f},
        {"smile", 0.0f, 1.0f, 0.0f},
        {"rot", -1.0f, 1.0f, 0.0f},
    };
    static const em_action_layer_desc_t layers[] = {
        {"base", 0, EM_ACTION_LAYER_OVERRIDE, EM_ACTION_DRIVER_BINDINGS, -1, 0xFFFFFFFFULL, 1.0f},
    };
    static const em_action_binding_t bindings[] = {
        {EM_ACTION_OP_LINEAR, 0, 0, 0, 0, 1.0f, 0.0f},
        {EM_ACTION_OP_LINEAR, 1, 0, 1, 0, 1.0f, 0.0f},
        {EM_ACTION_OP_LINEAR, 2, 0, 2, 0, 1.0f, 0.0f},
    };
    static const em_action_asset_t actions = {
        .schema_version = EM_ACTION_SCHEMA_VERSION,
        .viewbox_w = 128, .viewbox_h = 128,
        .inputs = inputs, .input_count = 3,
        .channels = channels, .channel_count = 3,
        .layers = layers, .layer_count = 1,
        .bindings = bindings, .binding_count = 3,
    };
    static const em_scene_node_binding_t node_bindings[] = {
        {.node_idx = 0, .attr = EM_SCENE_ATTR_ROT, .channel_idx = 2, .scale = 1.0f},
    };
    static const em_scene_deformer_t deformers[] = {
        {.kind = EM_SCENE_DEFORM_MORPH, .node_idx = 1, .channel_idx = 0,
         .morph_offset = 0, .morph_count = 7, .morph_scale = 1.0f},
        {.kind = EM_SCENE_DEFORM_MORPH, .node_idx = 1, .channel_idx = 1,
         .morph_offset = 7, .morph_count = 7, .morph_scale = 1.0f},
    };

    /* 1. Reject invalid morph bounds at init */
    em_scene_player_t player;
    em_scene_asset_t bad_oob = make_minimal_scene(&actions, nodes, 2, parts, 1, pts, 7, palette, 1);
    bad_oob.deformers = deformers;
    bad_oob.deformer_count = 2;
    bad_oob.morph_deltas = deltas;
    bad_oob.morph_delta_count = 10; /* second target ends at 14 > 10 */
    assert(em_scene_player_init(&player, disp, &bad_oob) == ESP_ERR_INVALID_ARG);

    em_scene_asset_t bad_null = bad_oob;
    bad_null.morph_deltas = NULL;
    assert(em_scene_player_init(&player, disp, &bad_null) == ESP_ERR_INVALID_ARG);

    /* 2. Valid additive stacking + parent rotation */
    em_scene_asset_t asset = make_minimal_scene(&actions, nodes, 2, parts, 1, pts, 7, palette, 1);
    asset.node_bindings = node_bindings;
    asset.node_binding_count = 1;
    asset.deformers = deformers;
    asset.deformer_count = 2;
    asset.morph_deltas = deltas;
    asset.morph_delta_count = 14;
    assert(em_scene_player_init(&player, disp, &asset) == ESP_OK);

    uint16_t *fb_rest = calloc(128U * 128U, sizeof(uint16_t));
    uint16_t *fb_morph = calloc(128U * 128U, sizeof(uint16_t));
    assert(fb_rest && fb_morph);

    /* Rest: zero area mouth draws nothing */
    assert(em_scene_player_advance(&player, 0.03f) == ESP_OK);
    assert(em_scene_player_commit(&player) == ESP_OK);
    assert(em_canvas_begin_frame(canvas, fb_rest, 128) == ESP_OK);
    assert(em_scene_player_draw(&player, canvas) == ESP_OK);
    em_canvas_end_frame(canvas);

    /* Stack open=1.0 + smile=0.5 + parent rot=0.5 rad */
    assert(em_scene_player_set_input(&player, 0, 1.0f) == ESP_OK);
    assert(em_scene_player_set_input(&player, 1, 0.5f) == ESP_OK);
    assert(em_scene_player_set_input(&player, 2, 0.5f) == ESP_OK);
    assert(em_scene_player_advance(&player, 0.03f) == ESP_OK);
    assert(em_scene_player_commit(&player) == ESP_OK);

    /* Point 0 in local space: (54 - 4*0.5, 64 - 3*0.5) = (52, 62.5), rotated by 0.5 around (64,64) */
    float dx0 = 52.0f - 64.0f, dy0 = 62.5f - 64.0f;
    float exp_x0 = 64.0f + dx0 * cosf(0.5f) - dy0 * sinf(0.5f);
    float exp_y0 = 64.0f + dx0 * sinf(0.5f) + dy0 * cosf(0.5f);
    assert(approx(player.commit_q8[0].x_q8 / 256.0f, exp_x0, 0.02f));
    assert(approx(player.commit_q8[0].y_q8 / 256.0f, exp_y0, 0.02f));

    assert(em_canvas_begin_frame(canvas, fb_morph, 128) == ESP_OK);
    assert(em_scene_player_draw(&player, canvas) == ESP_OK);
    em_canvas_end_frame(canvas);
    assert(memcmp(fb_rest, fb_morph, 128U * 128U * sizeof(uint16_t)) != 0);

    free(fb_rest);
    free(fb_morph);
    em_scene_player_deinit(&player);
    em_canvas_destroy(canvas);
}

static void test_ik2_and_chain_spring(void)
{
    em_canvas_t *canvas = em_canvas_create(128, 128);
    assert(canvas != NULL);
    em_disp_t *disp = em_canvas_display(canvas);

    static const uint32_t palette[] = {0xFF224466u, 0xFFCC6633u};
    /* Part 0: 2-bone arm strip (4 cubics = 4 pts: (40,30)->(40,45)->(40,60)->(40,70)) */
    /* Part 1: 2-bone scarf strip (4 pts: (64,30)->(64,45)->(64,60)->(64,75)) */
    static const em_scene_point_t pts[] = {
        {40.0f, 30.0f}, {40.0f, 45.0f}, {40.0f, 60.0f}, {40.0f, 70.0f},
        {64.0f, 30.0f}, {64.0f, 45.0f}, {64.0f, 60.0f}, {64.0f, 75.0f},
    };
    static const em_scene_part_t parts[] = {
        {.id = "arm", .kind = EM_SCENE_PART_STRIP, .color_idx = 1,
         .point_offset = 0, .point_count = 4, .opacity = 255, .stroke_width = 6},
        {.id = "scarf", .kind = EM_SCENE_PART_STRIP, .color_idx = 2,
         .point_offset = 4, .point_count = 4, .opacity = 255, .stroke_width = 6},
    };
    static const em_scene_node_t nodes[] = {
        {.id = "torso", .parent = -1, .part_idx = -1, .clip_node_idx = -1, .pivot = {64.0f, 50.0f}, .base_sx = 1.0f, .base_sy = 1.0f},
        {.id = "arm", .parent = 0, .part_idx = 0, .clip_node_idx = -1, .pivot = {40.0f, 30.0f}, .base_sx = 1.0f, .base_sy = 1.0f},
        {.id = "scarf", .parent = 0, .part_idx = 1, .clip_node_idx = -1, .pivot = {64.0f, 30.0f}, .base_sx = 1.0f, .base_sy = 1.0f},
    };
    static const em_action_input_desc_t inputs[] = {
        {"body_x", -20.0f, 20.0f, 0.0f},
        {"arm_x", -30.0f, 30.0f, 0.0f},
        {"arm_y", -30.0f, 30.0f, 0.0f},
        {"raise", 0.0f, 1.0f, 0.0f},
    };
    static const em_action_channel_desc_t channels[] = {
        {"body_x", -20.0f, 20.0f, 0.0f},
        {"arm_x", -30.0f, 30.0f, 0.0f},
        {"arm_y", -30.0f, 30.0f, 0.0f},
        {"raise", 0.0f, 1.0f, 0.0f},
        {"scarf_sp", -40.0f, 40.0f, 0.0f},
    };
    static const em_action_layer_desc_t layers[] = {
        {"base", 0, EM_ACTION_LAYER_OVERRIDE, EM_ACTION_DRIVER_BINDINGS, -1, 0xFFFFFFFFULL, 1.0f},
    };
    static const em_action_binding_t bindings[] = {
        {EM_ACTION_OP_LINEAR, 0, 0, 0, 0, 1.0f, 0.0f},
        {EM_ACTION_OP_LINEAR, 1, 0, 1, 0, 1.0f, 0.0f},
        {EM_ACTION_OP_LINEAR, 2, 0, 2, 0, 1.0f, 0.0f},
        {EM_ACTION_OP_LINEAR, 3, 0, 3, 0, 1.0f, 0.0f},
    };
    static const em_action_asset_t actions = {
        .schema_version = EM_ACTION_SCHEMA_VERSION,
        .viewbox_w = 128, .viewbox_h = 128,
        .inputs = inputs, .input_count = 4,
        .channels = channels, .channel_count = 5,
        .layers = layers, .layer_count = 1,
        .bindings = bindings, .binding_count = 4,
    };
    static const em_scene_node_binding_t node_bindings[] = {
        {.node_idx = 0, .attr = EM_SCENE_ATTR_TX, .channel_idx = 0, .scale = 1.0f},
    };
    static const em_scene_spring_t springs[] = {
        {
            .out_channel_idx = 4,
            .omega = 12.0f,
            .zeta = 0.45f,
            .osc_amp = 0.0f,
            .osc_freq = 0.0f,
            .term_count = 1,
            .terms = {{.channel_idx = 0, .weight = -1.5f, .abs_val = false}},
        },
    };
    static const em_scene_chain_t chains[] = {
        {
            .kind = EM_SCENE_CHAIN_IK2,
            .node_idx = 1,
            .parent_node_idx = 0,
            .aux_node_idx = -1,
            .rest = {{40.0f, 30.0f}, {40.0f, 50.0f}, {40.0f, 70.0f}},
            .rigid_end = false,
            .side = -1,
            .bend_sign = -1.0f,
            .ik_mix = 1.0f,
            .ch_tgt_x = 1,
            .ch_tgt_y = 2,
            .ch_raise = 3,
            .ch_swing = UINT16_MAX,
            .raise_angles_deg = {60.0f, 150.0f},
            .swing_deg = {0.0f, 0.0f},
            .ch_shoe_level = UINT16_MAX,
            .ch_spring = UINT16_MAX,
        },
        {
            .kind = EM_SCENE_CHAIN_SPRING,
            .node_idx = 2,
            .parent_node_idx = 0,
            .aux_node_idx = -1,
            .rest = {{64.0f, 30.0f}, {64.0f, 52.0f}, {64.0f, 75.0f}},
            .rigid_end = false,
            .ch_tgt_x = UINT16_MAX,
            .ch_tgt_y = UINT16_MAX,
            .ch_raise = UINT16_MAX,
            .ch_swing = UINT16_MAX,
            .ch_shoe_level = UINT16_MAX,
            .ch_spring = 4,
            .p1_dx_gain = 0.4f,
            .p2_dx_gain = 1.1f,
            .p2_abs_dy_gain = -0.2f,
        },
    };

    /* 1. Validation rejections: bad spring omega, bad chain rest length, duplicate target part */
    em_scene_player_t player;
    em_scene_spring_t bad_sp = springs[0];
    bad_sp.omega = 0.0f;
    em_scene_asset_t bad_asset = make_minimal_scene(&actions, nodes, 3, parts, 2, pts, 8, palette, 2);
    bad_asset.springs = &bad_sp;
    bad_asset.spring_count = 1;
    assert(em_scene_player_init(&player, disp, &bad_asset) == ESP_ERR_INVALID_ARG);

    em_scene_chain_t bad_ch[2] = {chains[0], chains[0]};
    bad_asset.springs = springs;
    bad_asset.chains = bad_ch;
    bad_asset.chain_count = 2; /* duplicate target node_idx */
    assert(em_scene_player_init(&player, disp, &bad_asset) == ESP_ERR_INVALID_ARG);

    bad_ch[0].rest[1] = bad_ch[0].rest[0]; /* zero-length bone */
    bad_asset.chain_count = 1;
    assert(em_scene_player_init(&player, disp, &bad_asset) == ESP_ERR_INVALID_ARG);

    /* 2. Valid IK2 + FK raise + 120Hz chain spring */
    em_scene_asset_t asset = make_minimal_scene(&actions, nodes, 3, parts, 2, pts, 8, palette, 2);
    asset.node_bindings = node_bindings;
    asset.node_binding_count = 1;
    asset.springs = springs;
    asset.spring_count = 1;
    asset.chains = chains;
    asset.chain_count = 2;
    assert(em_scene_player_init(&player, disp, &asset) == ESP_OK);

    /* Move arm target to (40-10, 70-12) = (30, 58) while torso stays at x=0 */
    assert(em_scene_player_set_input(&player, 1, -10.0f) == ESP_OK);
    assert(em_scene_player_set_input(&player, 2, -12.0f) == ESP_OK);
    assert(em_scene_player_advance(&player, 1.0f / 30.0f) == ESP_OK);
    assert(em_scene_player_commit(&player) == ESP_OK);
    /* Arm root stays at (40,30), tip reaches (30,58) */
    assert(approx(player.commit_q8[0].x_q8 / 256.0f, 40.0f, 0.05f));
    assert(approx(player.commit_q8[0].y_q8 / 256.0f, 30.0f, 0.05f));
    assert(approx(player.commit_q8[3].x_q8 / 256.0f, 30.0f, 0.05f));
    assert(approx(player.commit_q8[3].y_q8 / 256.0f, 58.0f, 0.05f));

    /* Trigger torso shift + arm raise; step spring 120ms and verify scarf lags & swings */
    assert(em_scene_player_set_input(&player, 0, 10.0f) == ESP_OK);
    assert(em_scene_player_set_input(&player, 3, 1.0f) == ESP_OK);
    for (int i = 0; i < 4; i++) {
        assert(em_scene_player_advance(&player, 0.03f) == ESP_OK);
    }
    assert(em_scene_player_commit(&player) == ESP_OK);
    /* Raised arm tip lifted above rest shoulder y=30 */
    assert(player.commit_q8[3].y_q8 / 256.0f < 30.0f);
    /* Scarf root followed torso to x=74, scarf tip swung backward (sp < 0 => tip_x < 74) */
    assert(approx(player.commit_q8[4].x_q8 / 256.0f, 74.0f, 0.05f));
    assert(player.commit_q8[7].x_q8 / 256.0f < 70.0f);

    uint16_t *fb = calloc(128U * 128U, sizeof(uint16_t));
    assert(fb != NULL);
    assert(em_canvas_begin_frame(canvas, fb, 128) == ESP_OK);
    assert(em_scene_player_draw(&player, canvas) == ESP_OK);
    em_canvas_end_frame(canvas);
    size_t drawn = 0;
    for (size_t i = 0; i < 128U * 128U; i++) {
        if (fb[i] != 0) drawn++;
    }
    assert(drawn > 100U);

    free(fb);
    em_scene_player_deinit(&player);
    em_canvas_destroy(canvas);
}

static void test_mesh_grid_and_face_overlay(void)
{
    em_canvas_t *canvas = em_canvas_create(128, 128);
    em_disp_t *disp = em_canvas_display(canvas);
    assert(canvas && disp);

    /* 8x8 RGB565A8 texture (8*8*3 = 192 bytes) */
    uint8_t tex_data[8 * 8 * 3];
    for (int i = 0; i < 64; i++) {
        tex_data[i * 2 + 0] = 0x1F;
        tex_data[i * 2 + 1] = 0xF8; /* bright magenta */
        tex_data[128 + i] = 255;
    }
    const em_image_dsc_t img_dsc = {
        .header = {
            .magic = C_ARRAY_HEADER_MAGIC,
            .cf = EM_COLOR_FORMAT_RGB565A8,
            .w = 8,
            .h = 8,
            .stride = 16,
        },
        .data = tex_data,
        .data_size = sizeof(tex_data),
    };
    const em_motion_resource_t resources[1] = {
        {.image = &img_dsc},
    };

    /* 2x2 grid = 9 pts for torso, 1x1 grid = 4 pts for eye */
    em_scene_point_t pts[13];
    int pi = 0;
    for (int r = 0; r <= 2; r++) {
        for (int c = 0; c <= 2; c++) {
            pts[pi++] = (em_scene_point_t){44.0f + c * 20.0f, 60.0f + r * 20.0f};
        }
    }
    for (int r = 0; r <= 1; r++) {
        for (int c = 0; c <= 1; c++) {
            pts[pi++] = (em_scene_point_t){52.0f + c * 10.0f, 34.0f + r * 8.0f};
        }
    }

    const em_scene_part_t parts[2] = {
        {.id = "torso", .point_offset = 0, .point_count = 9, .kind = EM_SCENE_PART_MESH_GRID,
         .texture_idx = 1, .mesh_cols = 2, .mesh_rows = 2},
        {.id = "eye_l", .point_offset = 9, .point_count = 4, .kind = EM_SCENE_PART_MESH_GRID,
         .texture_idx = 1, .mesh_cols = 1, .mesh_rows = 1},
    };
    const em_scene_node_t nodes[3] = {
        {.id = "torso", .parent = -1, .part_idx = 0, .clip_node_idx = -1, .pivot = {64, 80}, .base_sx = 1, .base_sy = 1},
        {.id = "head", .parent = 0, .part_idx = -1, .clip_node_idx = -1, .pivot = {64, 60}, .base_sx = 1, .base_sy = 1,
         .ignore_parent_rot_scale = true},
        {.id = "eye_l", .parent = 1, .part_idx = 1, .clip_node_idx = -1, .base_sx = 1, .base_sy = 1},
    };

    const em_action_input_desc_t inputs[4] = {
        {.id = "in_tx", .min_val = -20.0f, .max_val = 20.0f, .default_val = 0.0f},
        {.id = "in_open", .min_val = 0.0f, .max_val = 1.0f, .default_val = 1.0f},
        {.id = "in_mouth", .min_val = 0.0f, .max_val = 1.0f, .default_val = 0.0f},
        {.id = "in_blush", .min_val = 0.0f, .max_val = 1.0f, .default_val = 0.0f},
    };
    const em_action_channel_desc_t channels[4] = {
        {.id = "body_x", .min_val = -20.0f, .max_val = 20.0f, .default_val = 0.0f},
        {.id = "eye_open", .min_val = 0.0f, .max_val = 1.0f, .default_val = 1.0f},
        {.id = "mouth_open", .min_val = 0.0f, .max_val = 1.0f, .default_val = 0.0f},
        {.id = "blush", .min_val = 0.0f, .max_val = 1.0f, .default_val = 0.0f},
    };
    const em_action_layer_desc_t layers[1] = {
        {.id = "drive", .priority = 0, .mode = EM_ACTION_LAYER_OVERRIDE, .driver = EM_ACTION_DRIVER_BINDINGS,
         .default_clip = -1, .channel_mask = 0xFU, .weight = 1.0f},
    };
    const em_action_binding_t act_bindings[4] = {
        {.op = EM_ACTION_OP_LINEAR, .src_a = 0, .target_channel = 0, .layer_idx = 0, .scale = 1.0f},
        {.op = EM_ACTION_OP_LINEAR, .src_a = 1, .target_channel = 1, .layer_idx = 0, .scale = 1.0f},
        {.op = EM_ACTION_OP_LINEAR, .src_a = 2, .target_channel = 2, .layer_idx = 0, .scale = 1.0f},
        {.op = EM_ACTION_OP_LINEAR, .src_a = 3, .target_channel = 3, .layer_idx = 0, .scale = 1.0f},
    };
    const em_action_asset_t actions = {
        .schema_version = EM_ACTION_SCHEMA_VERSION,
        .viewbox_w = 128, .viewbox_h = 128,
        .inputs = inputs, .input_count = 4,
        .channels = channels, .channel_count = 4,
        .layers = layers, .layer_count = 1,
        .bindings = act_bindings, .binding_count = 4,
    };
    const em_scene_deformer_t deformers[1] = {
        {.kind = EM_SCENE_DEFORM_BAND_SHIFT, .node_idx = 0, .channel_idx = 0, .disp_x = 0.5f, .disp_y = -0.25f},
    };
    const em_scene_node_binding_t node_bindings[1] = {
        {.channel_idx = 0, .node_idx = 0, .attr = EM_SCENE_ATTR_TX, .scale = 1.0f},
    };
    const em_scene_face_t face = {
        .torso_node_idx = 0,
        .head_node_idx = 1,
        .bangs_node_idx = -1,
        .eyes = {
            {.eye_node_idx = 2, .iris_node_idx = -1, .center = {57.0f, 38.0f}},
            {.eye_node_idx = -1, .iris_node_idx = -1},
        },
        .eye_open_threshold = 0.2f,
        .eye_happy_threshold = 0.5f,
        .look_rate = 10.0f,
        .tilt_look_gain = 0.35f,
        .pointer_radius = 60.0f,
        .baked_mouth = false,
        .mouth = {64.0f, 48.0f},
        .cheeks = {{48.0f, 44.0f}, {80.0f, 44.0f}},
        .lash_color = 0x0000,
        .mouth_line_color = 0xF800,
        .mouth_in_color = 0x7800,
        .tongue_color = 0xF81F,
        .blush_color = 0xFC10,
        .blush_rx = 5.0f, .blush_ry = 2.0f, .blush_max_alpha = 120.0f,
        .eye_half_w = 6.0f, .eye_stroke = 2.0f,
        .mouth_closed_half_w = 6.0f, .mouth_closed_stroke = 1.5f, .mouth_open_stroke = 1.5f,
        .ch_body_lean = UINT16_MAX,
        .ch_squash = UINT16_MAX,
        .ch_head_y = UINT16_MAX,
        .ch_yaw = UINT16_MAX,
        .ch_roll = UINT16_MAX,
        .ch_gaze_x = UINT16_MAX,
        .ch_gaze_y = UINT16_MAX,
        .ch_eye_open = 1,
        .ch_eye_smile = UINT16_MAX,
        .ch_wink_r = UINT16_MAX,
        .ch_mouth_open = 2,
        .ch_mouth_smile = UINT16_MAX,
        .ch_blush = 3,
        .ch_look_scale = UINT16_MAX,
        .ch_press_react = UINT16_MAX,
        .in_talk_level = UINT16_MAX,
    };

    const uint32_t palette[1] = {0xFFFFFF};
    em_scene_asset_t asset = make_minimal_scene(&actions, nodes, 3, parts, 2, pts, 13, palette, 1);
    asset.resources = resources;
    asset.resource_count = 1;
    asset.deformers = deformers;
    asset.deformer_count = 1;
    asset.node_bindings = node_bindings;
    asset.node_binding_count = 1;
    asset.face = &face;

    em_scene_player_t player;
    assert(em_scene_player_init(&player, disp, &asset) == ESP_OK);

    /* Shift body_x=10 -> band shift pulls bottom row of torso back by -2.5 px */
    assert(em_scene_player_set_input(&player, 0, 10.0f) == ESP_OK);
    assert(em_scene_player_advance(&player, 0.03f) == ESP_OK);
    assert(em_scene_player_commit(&player) == ESP_OK);
    assert(approx(player.commit_q8[0].x_q8 / 256.0f, 54.0f, 0.05f));  /* top row: 44 + 10 */
    assert(approx(player.commit_q8[6].x_q8 / 256.0f, 51.5f, 0.05f)); /* bottom row: 44 + 10 - 2.5 */
    assert(player.part_visible[1] == 1U);

    uint16_t *fb = calloc(128U * 128U, sizeof(uint16_t));
    assert(fb != NULL);
    assert(em_canvas_begin_frame(canvas, fb, 128) == ESP_OK);
    assert(em_scene_player_draw(&player, canvas) == ESP_OK);
    em_canvas_end_frame(canvas);

    /* Now blink (eye_open=0.05), open mouth=0.8, blush=1.0 -> eye mesh hidden, eyelid+mouth+blush drawn */
    assert(em_scene_player_set_input(&player, 1, 0.05f) == ESP_OK);
    assert(em_scene_player_set_input(&player, 2, 0.8f) == ESP_OK);
    assert(em_scene_player_set_input(&player, 3, 1.0f) == ESP_OK);
    assert(em_scene_player_advance(&player, 0.03f) == ESP_OK);
    assert(em_scene_player_commit(&player) == ESP_OK);
    assert(player.part_visible[1] == 0U);

    memset(fb, 0xFF, 128U * 128U * sizeof(uint16_t));
    assert(em_canvas_begin_frame(canvas, fb, 128) == ESP_OK);
    assert(em_scene_player_draw(&player, canvas) == ESP_OK);
    em_canvas_end_frame(canvas);
    /* Verify closed eyelid (black 0x0000) drawn and eye area (y < 42) has no magenta (0xF81F) */
    int black_px = 0;
    int top_magenta = 0;
    for (int y = 0; y < 128; y++) {
        for (int x = 0; x < 128; x++) {
            uint16_t px = fb[(size_t)y * 128U + x];
            if (px == 0x0000) black_px++;
            if (y < 42 && px == 0xF81F) top_magenta++;
        }
    }
    assert(black_px > 5);
    assert(top_magenta == 0);

    free(fb);
    em_scene_player_deinit(&player);
    em_canvas_destroy(canvas);
}

static void test_face_is_occluded_by_front_parts(void)
{
    static const uint32_t palette[] = {0xFFFFFFFFu, 0xFF00FF00u};
    static const em_scene_point_t points[] = {
        {28, 20}, {28, 20}, {100, 20}, {100, 20}, {100, 20}, {100, 86}, {100, 86},
        {100, 86}, {28, 86}, {28, 86}, {28, 86}, {28, 20}, {28, 20},
        {50, 52}, {50, 52}, {78, 52}, {78, 52}, {78, 52}, {78, 75}, {78, 75},
        {78, 75}, {50, 75}, {50, 75}, {50, 75}, {50, 52}, {50, 52},
    };
    static const em_scene_part_t parts[] = {
        {.id = "head", .kind = EM_SCENE_PART_FILL, .color_idx = 1,
         .point_offset = 0, .point_count = 13, .opacity = 255},
        {.id = "front_hand", .kind = EM_SCENE_PART_FILL, .color_idx = 2,
         .point_offset = 13, .point_count = 13, .opacity = 255},
    };
    static const em_scene_node_t nodes[] = {
        {.id = "head", .parent = -1, .part_idx = 0, .clip_node_idx = -1,
         .base_sx = 1.0f, .base_sy = 1.0f},
        {.id = "hand", .parent = -1, .part_idx = 1, .clip_node_idx = -1,
         .base_sx = 1.0f, .base_sy = 1.0f},
    };
    static const em_action_asset_t actions = {.schema_version = EM_ACTION_SCHEMA_VERSION};
    static const em_scene_face_t face = {
        .torso_node_idx = -1, .head_node_idx = 0, .bangs_node_idx = -1,
        .eyes = {{.eye_node_idx = -1, .iris_node_idx = -1}, {.eye_node_idx = -1, .iris_node_idx = -1}},
        .mouth = {64, 60}, .mouth_line_color = 0xF800, .mouth_in_color = 0x7800,
        .mouth_closed_half_w = 8, .mouth_closed_stroke = 2, .mouth_open_stroke = 2,
        .ch_look_scale = UINT16_MAX, .ch_body_lean = UINT16_MAX, .ch_squash = UINT16_MAX,
        .ch_head_y = UINT16_MAX, .ch_yaw = UINT16_MAX, .ch_roll = UINT16_MAX,
        .ch_gaze_x = UINT16_MAX, .ch_gaze_y = UINT16_MAX, .ch_eye_open = UINT16_MAX,
        .ch_eye_smile = UINT16_MAX, .ch_wink_r = UINT16_MAX, .ch_mouth_open = UINT16_MAX,
        .ch_mouth_smile = UINT16_MAX, .ch_blush = UINT16_MAX, .ch_press_react = UINT16_MAX,
        .in_talk_level = UINT16_MAX,
    };
    em_scene_asset_t asset = make_minimal_scene(&actions, nodes, 2, parts, 2, points, 26, palette, 2);
    asset.face = &face;

    em_canvas_t *canvas = em_canvas_create(128, 128);
    assert(canvas);
    em_scene_player_t player;
    assert(em_scene_player_init(&player, em_canvas_display(canvas), &asset) == ESP_OK);
    em_scene_player_set_talk_level(&player, 0.8f);
    assert(em_scene_player_advance(&player, 0.02f) == ESP_OK);
    assert(em_scene_player_commit(&player) == ESP_OK);
    uint16_t *fb = calloc(128U * 128U, sizeof(*fb));
    assert(fb);

    player.part_visible[1] = 0;
    assert(em_canvas_begin_frame(canvas, fb, 128) == ESP_OK);
    assert(em_scene_player_draw(&player, canvas) == ESP_OK);
    em_canvas_end_frame(canvas);
    unsigned mouth_pixels = 0;
    for (unsigned y = 57; y < 68; y++) {
        for (unsigned x = 53; x < 75; x++) {
            mouth_pixels += fb[y * 128U + x] != 0xFFFF;
        }
    }
    assert(mouth_pixels > 5);

    player.part_visible[1] = 1;
    assert(em_canvas_begin_frame(canvas, fb, 128) == ESP_OK);
    assert(em_scene_player_draw(&player, canvas) == ESP_OK);
    em_canvas_end_frame(canvas);
    for (unsigned y = 57; y < 68; y++) {
        for (unsigned x = 53; x < 75; x++) {
            assert(fb[y * 128U + x] == 0x07E0);
        }
    }

    free(fb);
    em_scene_player_deinit(&player);
    em_canvas_destroy(canvas);
}

static void test_limb_pose_and_arm_in_front(void)
{
    em_canvas_t *canvas = em_canvas_create(128, 128);
    assert(canvas != NULL);
    em_disp_t *disp = em_canvas_display(canvas);

    static const uint32_t palette[] = {0xFF0000FFu, 0xFFFF0000u, 0xFF00FF00u};
    /* Part 0: left arm strip (drawn before torso by default) */
    /* Part 1: torso fill square covering (40..88, 45..80) */
    /* Part 2: head fill square covering (50..78, 20..40) */
    /* Part 3: left leg strip ending at the ankle and toe. */
    static const em_scene_point_t pts[] = {
        {48.0f, 52.0f}, {56.0f, 56.0f}, {64.0f, 60.0f}, {70.0f, 64.0f},
        {40.0f, 45.0f}, {88.0f, 45.0f}, {88.0f, 80.0f}, {40.0f, 80.0f},
        {50.0f, 20.0f}, {78.0f, 20.0f}, {78.0f, 40.0f}, {50.0f, 40.0f},
        {52.0f, 70.0f}, {52.0f, 80.0f}, {52.0f, 90.0f}, {52.0f, 100.0f},
        {55.0f, 100.0f}, {58.0f, 100.0f}, {62.0f, 100.0f},
    };
    static const em_scene_part_t parts[] = {
        {.id = "arm_l", .kind = EM_SCENE_PART_STRIP, .color_idx = 2,
         .point_offset = 0, .point_count = 4, .opacity = 255, .stroke_width = 8},
        {.id = "torso", .kind = EM_SCENE_PART_FILL, .color_idx = 1,
         .point_offset = 4, .point_count = 4, .opacity = 255},
        {.id = "head", .kind = EM_SCENE_PART_FILL, .color_idx = 1,
         .point_offset = 8, .point_count = 4, .opacity = 255},
        {.id = "leg_l", .kind = EM_SCENE_PART_STRIP, .color_idx = 3,
         .point_offset = 12, .point_count = 7, .opacity = 255, .stroke_width = 6},
    };
    static const em_scene_node_t nodes[] = {
        {.id = "torso", .parent = -1, .part_idx = 1, .clip_node_idx = -1, .pivot = {64.0f, 64.0f}, .base_sx = 1.0f, .base_sy = 1.0f},
        {.id = "arm_l", .parent = 0, .part_idx = 0, .clip_node_idx = -1, .pivot = {48.0f, 52.0f}, .base_sx = 1.0f, .base_sy = 1.0f},
        {.id = "head", .parent = 0, .part_idx = 2, .clip_node_idx = -1, .pivot = {64.0f, 35.0f}, .base_sx = 1.0f, .base_sy = 1.0f},
        {.id = "leg_l", .parent = 0, .part_idx = 3, .clip_node_idx = -1, .pivot = {52.0f, 70.0f}, .base_sx = 1.0f, .base_sy = 1.0f},
    };
    static const em_action_input_desc_t inputs[] = {
        {"limb_pose", 0.0f, 1.0f, 0.0f},
        {"arm_in_front", -1.0f, 1.0f, 0.0f},
        {"knee_x", -40.0f, 40.0f, 0.0f},
        {"foot_y", -40.0f, 40.0f, 0.0f},
        {"foot_roll", -3.14f, 3.14f, 0.0f},
    };
    static const em_action_channel_desc_t channels[] = {
        {"limb_pose", 0.0f, 1.0f, 0.0f},
        {"arm_in_front", -1.0f, 1.0f, 0.0f},
        {"knee_x", -40.0f, 40.0f, 0.0f},
        {"foot_y", -40.0f, 40.0f, 0.0f},
        {"foot_roll", -3.14f, 3.14f, 0.0f},
    };
    static const em_action_layer_desc_t layers[] = {
        {"base", 0, EM_ACTION_LAYER_OVERRIDE, EM_ACTION_DRIVER_BINDINGS, -1, 0xFFFFFFFFULL, 1.0f},
    };
    static const em_action_binding_t bindings[] = {
        {EM_ACTION_OP_LINEAR, 0, 0, 0, 0, 1.0f, 0.0f},
        {EM_ACTION_OP_LINEAR, 1, 0, 1, 0, 1.0f, 0.0f},
        {EM_ACTION_OP_LINEAR, 2, 0, 2, 0, 1.0f, 0.0f},
        {EM_ACTION_OP_LINEAR, 3, 0, 3, 0, 1.0f, 0.0f},
        {EM_ACTION_OP_LINEAR, 4, 0, 4, 0, 1.0f, 0.0f},
    };
    static const em_action_asset_t actions = {
        .schema_version = EM_ACTION_SCHEMA_VERSION,
        .viewbox_w = 128, .viewbox_h = 128,
        .inputs = inputs, .input_count = 5,
        .channels = channels, .channel_count = 5,
        .layers = layers, .layer_count = 1,
        .bindings = bindings, .binding_count = 5,
    };
    static const em_scene_chain_t chains[] = {
        {
            .kind = EM_SCENE_CHAIN_IK2,
            .node_idx = 3,
            .parent_node_idx = 0,
            .aux_node_idx = -1,
            .rest = {{52.0f, 70.0f}, {52.0f, 85.0f}, {52.0f, 100.0f}},
            .side = -1,
            .bend_sign = -1.0f,
            .ik_mix = 1.0f,
            .shoe_sock_y = 95.0f,
            .shoe_sole_y = 100.0f,
            .ch_tgt_x = UINT16_MAX,
            .ch_tgt_y = 3,
            .ch_raise = UINT16_MAX,
            .ch_swing = UINT16_MAX,
            .ch_shoe_level = UINT16_MAX,
            .ch_spring = UINT16_MAX,
            .is_leg = true,
            .rigid_end = true,
            .has_limb_pose = true,
            .has_shoe_roll = true,
            .ch_limb_pose = 0,
            .ch_mid_x = 2,
            .ch_mid_y = UINT16_MAX,
            .ch_shoe_roll = 4,
        },
    };
    static const em_scene_face_t face = {
        .torso_node_idx = 0,
        .head_node_idx = 2,
        .bangs_node_idx = -1,
        .eyes = {
            {.eye_node_idx = -1, .iris_node_idx = -1},
            {.eye_node_idx = -1, .iris_node_idx = -1},
        },
        .has_arm_in_front = true,
        .ch_arm_in_front = 1,
        .arm_l_node_idx = 1,
        .arm_r_node_idx = -1,
        .ch_look_scale = UINT16_MAX,
        .ch_body_lean = UINT16_MAX,
        .ch_squash = UINT16_MAX,
        .ch_head_y = UINT16_MAX,
        .ch_roll = UINT16_MAX,
        .ch_yaw = UINT16_MAX,
        .ch_gaze_x = UINT16_MAX,
        .ch_gaze_y = UINT16_MAX,
        .ch_eye_open = UINT16_MAX,
        .ch_eye_smile = UINT16_MAX,
        .ch_wink_r = UINT16_MAX,
        .ch_mouth_open = UINT16_MAX,
        .ch_mouth_smile = UINT16_MAX,
        .ch_blush = UINT16_MAX,
        .ch_press_react = UINT16_MAX,
        .in_talk_level = UINT16_MAX,
        .baked_mouth = true,
    };

    em_scene_asset_t asset = make_minimal_scene(&actions, nodes, 4, parts, 4, pts, 19, palette, 3);
    asset.chains = chains;
    asset.chain_count = 1;
    asset.face = &face;

    em_scene_player_t player;
    assert(em_scene_player_init(&player, disp, &asset) == ESP_OK);

    /* limb_pose=1.0, knee_x=10, arm_in_front=-1.0 -> leg projected & arm_l drawn after torso */
    assert(em_scene_player_set_input(&player, 0, 1.0f) == ESP_OK);
    assert(em_scene_player_set_input(&player, 1, -1.0f) == ESP_OK);
    assert(em_scene_player_set_input(&player, 2, 10.0f) == ESP_OK);
    assert(em_scene_player_advance(&player, 0.03f) == ESP_OK);
    assert(em_scene_player_commit(&player) == ESP_OK);

    /* Leg point 13 (rest y=80, t=(80-70)/15=2/3) should project X to 52 + 10*(2/3) = 58.67 */
    assert(approx(player.commit_q8[13].x_q8 / 256.0f, 52.0f + 10.0f * (10.0f / 15.0f), 0.1f));

    /* Raised foot pitch reaches the rigid shoe while its ankle stays fixed. */
    assert(em_scene_player_set_input(&player, 4, 0.35f) == ESP_OK);
    assert(em_scene_player_advance(&player, 0.03f) == ESP_OK);
    assert(em_scene_player_commit(&player) == ESP_OK);
    assert(approx(player.commit_q8[15].x_q8 / 256.0f, 52.0f, 0.02f));
    assert(approx(player.commit_q8[15].y_q8 / 256.0f, 100.0f, 0.02f));
    assert(approx(player.commit_q8[18].x_q8 / 256.0f, 52.0f + 10.0f * cosf(0.35f), 0.02f));
    assert(approx(player.commit_q8[18].y_q8 / 256.0f, 100.0f + 10.0f * sinf(0.35f), 0.02f));

    uint16_t *fb = calloc(128U * 128U, sizeof(uint16_t));
    assert(fb != NULL);
    assert(em_canvas_begin_frame(canvas, fb, 128) == ESP_OK);
    assert(em_scene_player_draw(&player, canvas) == ESP_OK);
    em_canvas_end_frame(canvas);

    /* Center of arm_l (56, 56) should show red (arm_l) over blue (torso) when arm_in_front=-1 */
    uint16_t px_front = fb[56U * 128U + 56U];
    assert(px_front == 0xF800); /* pure red RGB565 */

    /* Now arm_in_front=0 -> torso covers arm_l -> blue (0x001F) */
    assert(em_scene_player_set_input(&player, 1, 0.0f) == ESP_OK);
    assert(em_scene_player_advance(&player, 0.03f) == ESP_OK);
    assert(em_scene_player_commit(&player) == ESP_OK);
    memset(fb, 0, 128U * 128U * sizeof(uint16_t));
    assert(em_canvas_begin_frame(canvas, fb, 128) == ESP_OK);
    assert(em_scene_player_draw(&player, canvas) == ESP_OK);
    em_canvas_end_frame(canvas);
    uint16_t px_behind = fb[56U * 128U + 56U];
    assert(px_behind == 0x001F); /* pure blue RGB565 */

    free(fb);
    em_scene_player_deinit(&player);
    em_canvas_destroy(canvas);
}

static void test_hidden_draw_order_and_image_swap(void)
{
    em_canvas_t *canvas = em_canvas_create(128, 128);
    em_disp_t *disp = em_canvas_display(canvas);
    assert(canvas && disp);

    uint8_t tex_a[8 * 8 * 3];
    uint8_t tex_b[8 * 8 * 3];
    for (int i = 0; i < 64; i++) {
        tex_a[i * 2 + 0] = 0x1F; /* blue 0x001F */
        tex_a[i * 2 + 1] = 0x00;
        tex_a[128 + i] = 255;
        tex_b[i * 2 + 0] = 0x00; /* red 0xF800 */
        tex_b[i * 2 + 1] = 0xF8;
        tex_b[128 + i] = 255;
    }
    const em_image_dsc_t img_a = {
        .header = {.magic = C_ARRAY_HEADER_MAGIC, .cf = EM_COLOR_FORMAT_RGB565A8, .w = 8, .h = 8, .stride = 16},
        .data = tex_a, .data_size = sizeof(tex_a),
    };
    const em_image_dsc_t img_b = {
        .header = {.magic = C_ARRAY_HEADER_MAGIC, .cf = EM_COLOR_FORMAT_RGB565A8, .w = 8, .h = 8, .stride = 16},
        .data = tex_b, .data_size = sizeof(tex_b),
    };
    static const em_scene_point_t pts[] = {
        {40.0f, 40.0f}, {80.0f, 40.0f}, {40.0f, 80.0f}, {80.0f, 80.0f},
        {40.0f, 40.0f}, {80.0f, 40.0f}, {40.0f, 80.0f}, {80.0f, 80.0f},
    };
    static const em_scene_part_t parts[] = {
        {.id = "p0", .kind = EM_SCENE_PART_MESH_GRID, .texture_idx = 1, .point_offset = 0, .point_count = 4, .opacity = 255, .mesh_cols = 1, .mesh_rows = 1},
        {.id = "p1", .kind = EM_SCENE_PART_MESH_GRID, .texture_idx = 2, .point_offset = 4, .point_count = 4, .opacity = 255, .mesh_cols = 1, .mesh_rows = 1},
    };
    static const em_scene_node_t nodes[] = {
        {.id = "n0", .parent = -1, .part_idx = 0, .clip_node_idx = -1, .pivot = {60.0f, 60.0f}, .base_sx = 1.0f, .base_sy = 1.0f},
        {.id = "n1", .parent = 0, .part_idx = 1, .clip_node_idx = -1, .pivot = {60.0f, 60.0f}, .base_sx = 1.0f, .base_sy = 1.0f},
    };
    const em_motion_resource_t resources[] = {{.image = &img_a}, {.image = &img_b}};
    static const em_action_input_desc_t inputs[] = {{"x", -1.0f, 1.0f, 0.0f}};
    static const em_action_channel_desc_t channels[] = {{"x", -1.0f, 1.0f, 0.0f}};
    static const em_action_layer_desc_t layers[] = {{"base", 0, EM_ACTION_LAYER_OVERRIDE, EM_ACTION_DRIVER_BINDINGS, -1, 0xFFFFFFFFULL, 1.0f}};
    static const em_action_binding_t bindings[] = {{EM_ACTION_OP_LINEAR, 0, 0, 0, 0, 1.0f, 0.0f}};
    static const em_action_asset_t actions = {
        .schema_version = EM_ACTION_SCHEMA_VERSION, .viewbox_w = 128, .viewbox_h = 128,
        .inputs = inputs, .input_count = 1, .channels = channels, .channel_count = 1,
        .layers = layers, .layer_count = 1, .bindings = bindings, .binding_count = 1,
    };
    em_scene_asset_t asset = make_minimal_scene(&actions, nodes, 2, parts, 2, pts, 8, NULL, 0);
    asset.resources = resources;
    asset.resource_count = 2;

    em_scene_player_t player;
    assert(em_scene_player_init(&player, disp, &asset) == ESP_OK);

    uint16_t *fb = calloc(128U * 128U, sizeof(uint16_t));
    assert(fb != NULL);

    /* Default draw order [0, 1]: p1 (red) covers p0 (blue) */
    assert(em_scene_player_commit(&player) == ESP_OK);
    assert(em_canvas_begin_frame(canvas, fb, 128) == ESP_OK);
    assert(em_scene_player_draw(&player, canvas) == ESP_OK);
    em_canvas_end_frame(canvas);
    assert(fb[60U * 128U + 60U] == 0xF800);

    /* Invalid order rejected */
    const uint16_t bad_dup[2] = {0, 0};
    const uint16_t bad_oob[2] = {0, 2};
    assert(em_scene_player_set_draw_order(&player, bad_dup, 2) == ESP_ERR_INVALID_ARG);
    assert(em_scene_player_set_draw_order(&player, bad_oob, 2) == ESP_ERR_INVALID_ARG);
    assert(em_scene_player_set_draw_order(&player, bad_dup, 1) == ESP_ERR_INVALID_ARG);

    /* Swap draw order [1, 0]: p0 (blue) covers p1 (red) */
    const uint16_t rev_order[2] = {1, 0};
    assert(em_scene_player_set_draw_order(&player, rev_order, 2) == ESP_OK);
    memset(fb, 0, 128U * 128U * sizeof(uint16_t));
    assert(em_scene_player_commit(&player) == ESP_OK);
    assert(em_canvas_begin_frame(canvas, fb, 128) == ESP_OK);
    assert(em_scene_player_draw(&player, canvas) == ESP_OK);
    em_canvas_end_frame(canvas);
    assert(fb[60U * 128U + 60U] == 0x001F);

    /* Hide p0 -> p1 (red) visible again */
    assert(em_scene_player_set_part_hidden(&player, 0, true) == ESP_OK);
    memset(fb, 0, 128U * 128U * sizeof(uint16_t));
    assert(em_scene_player_commit(&player) == ESP_OK);
    assert(em_canvas_begin_frame(canvas, fb, 128) == ESP_OK);
    assert(em_scene_player_draw(&player, canvas) == ESP_OK);
    em_canvas_end_frame(canvas);
    assert(fb[60U * 128U + 60U] == 0xF800);

    /* Unhide p0 and swap p0 image to img_b (red), hide p1 -> p0 draws red */
    assert(em_scene_player_set_part_hidden(&player, 0, false) == ESP_OK);
    assert(em_scene_player_set_part_hidden(&player, 1, true) == ESP_OK);
    assert(em_scene_player_set_part_image(&player, 0, &img_b) == ESP_OK);
    memset(fb, 0, 128U * 128U * sizeof(uint16_t));
    assert(em_scene_player_commit(&player) == ESP_OK);
    assert(em_canvas_begin_frame(canvas, fb, 128) == ESP_OK);
    assert(em_scene_player_draw(&player, canvas) == ESP_OK);
    em_canvas_end_frame(canvas);
    assert(fb[60U * 128U + 60U] == 0xF800);

    free(fb);
    em_scene_player_deinit(&player);
    em_canvas_destroy(canvas);
}

static void test_swap_view_preserves_phase_and_skin(void)
{
    em_canvas_t *canvas = em_canvas_create(128, 128);
    em_disp_t *disp = em_canvas_display(canvas);
    assert(canvas && disp);

    uint8_t tex_a[8 * 8 * 3];
    uint8_t tex_b[8 * 8 * 3];
    for (int i = 0; i < 64; i++) {
        tex_a[i * 2 + 0] = 0x1F; /* blue 0x001F */
        tex_a[i * 2 + 1] = 0x00;
        tex_a[128 + i] = 255;
        tex_b[i * 2 + 0] = 0x00; /* red 0xF800 */
        tex_b[i * 2 + 1] = 0xF8;
        tex_b[128 + i] = 255;
    }
    const em_image_dsc_t img_a = {
        .header = {.magic = C_ARRAY_HEADER_MAGIC, .cf = EM_COLOR_FORMAT_RGB565A8, .w = 8, .h = 8, .stride = 16},
        .data = tex_a, .data_size = sizeof(tex_a),
    };
    const em_image_dsc_t img_b = {
        .header = {.magic = C_ARRAY_HEADER_MAGIC, .cf = EM_COLOR_FORMAT_RGB565A8, .w = 8, .h = 8, .stride = 16},
        .data = tex_b, .data_size = sizeof(tex_b),
    };
    static const em_scene_point_t pts[] = {
        {40.0f, 40.0f}, {80.0f, 40.0f}, {40.0f, 80.0f}, {80.0f, 80.0f},
        {40.0f, 40.0f}, {80.0f, 40.0f}, {40.0f, 80.0f}, {80.0f, 80.0f},
    };
    static const em_scene_part_t parts[] = {
        {.id = "p0", .kind = EM_SCENE_PART_MESH_GRID, .texture_idx = 1, .point_offset = 0, .point_count = 4, .opacity = 255, .mesh_cols = 1, .mesh_rows = 1},
        {.id = "p1", .kind = EM_SCENE_PART_MESH_GRID, .texture_idx = 2, .point_offset = 4, .point_count = 4, .opacity = 255, .mesh_cols = 1, .mesh_rows = 1},
    };
    static const em_scene_node_t nodes[] = {
        {.id = "n0", .parent = -1, .part_idx = 0, .clip_node_idx = -1, .pivot = {60.0f, 60.0f}, .base_sx = 1.0f, .base_sy = 1.0f},
        {.id = "n1", .parent = -1, .part_idx = 1, .clip_node_idx = -1, .pivot = {60.0f, 60.0f}, .base_sx = 1.0f, .base_sy = 1.0f},
    };
    static const em_scene_outfit_t outfits[] = {
        {.slot = 0, .skin = "default", .part = 0},
        {.slot = 0, .skin = "alt", .part = 1},
    };
    static const em_scene_presentation_t pres = {
        .outfits = outfits,
        .outfit_count = 2,
    };
    const em_motion_resource_t resources[] = {{.image = &img_a}, {.image = &img_b}};
    static const em_action_input_desc_t inputs[] = {{"x", -1.0f, 1.0f, 0.0f}};
    static const em_action_channel_desc_t channels[] = {
        {"shift", -20.0f, 20.0f, 0.0f},
        {"hem", -5.0f, 5.0f, 0.0f},
    };
    static const em_action_key_t keys[] = {{0, 0.0f}, {1000, 10.0f}};
    static const em_action_track_t tracks[] = {{.channel_idx = 0, .interp = EM_ACTION_INTERP_LINEAR, .keys = keys, .key_count = 2}};
    static const em_action_clip_t clips[] = {{.id = "move", .duration_ms = 1000, .loop = true, .tracks = tracks, .track_count = 1}};
    static const em_action_layer_desc_t layers[] = {{"base", 0, EM_ACTION_LAYER_OVERRIDE, EM_ACTION_DRIVER_CLIP, 0, 0xFFFFFFFFULL, 1.0f}};
    static const em_action_asset_t actions = {
        .schema_version = EM_ACTION_SCHEMA_VERSION, .viewbox_w = 128, .viewbox_h = 128,
        .inputs = inputs, .input_count = 1, .channels = channels, .channel_count = 2,
        .clips = clips, .clip_count = 1, .layers = layers, .layer_count = 1,
    };
    static const em_scene_node_binding_t nbind[] = {{.node_idx = 1, .channel_idx = 0, .attr = EM_SCENE_ATTR_TX, .scale = 1.0f}};
    static const em_scene_filter_t filters[] = {
        {.kind = EM_SCENE_FILTER_LOOK_SMOOTH, .out_a = 0, .out_b = 0, .p0 = 8.0f, .p1 = 1.0f, .p2 = 0.5f},
    };
    static const em_scene_spring_t springs[] = {
        {.out_channel_idx = 1, .omega = 10.0f, .zeta = 0.4f, .term_count = 1,
         .terms = {{.channel_idx = 0, .weight = 0.2f}}},
    };
    em_scene_asset_t view_a = make_minimal_scene(&actions, nodes, 2, parts, 2, pts, 8, NULL, 0);
    view_a.node_bindings = nbind;
    view_a.node_binding_count = 1;
    view_a.resources = resources;
    view_a.resource_count = 2;
    view_a.presentation = &pres;
    view_a.filters = filters;
    view_a.filter_count = 1;
    view_a.springs = springs;
    view_a.spring_count = 1;

    em_scene_asset_t view_b = view_a;

    em_scene_player_t player;
    assert(em_scene_player_init(&player, disp, &view_a) == ESP_OK);
    assert(em_scene_player_set_skin(&player, "alt") == ESP_OK);
    assert(em_scene_player_set_view(&player, 62.0f, 64.0f, 0.9f) == ESP_OK);
    assert(em_scene_player_advance(&player, 0.1f) == ESP_OK);
    assert(em_scene_player_advance(&player, 0.1f) == ESP_OK);
    assert(em_scene_player_advance(&player, 0.1f) == ESP_OK);
    const float ch_before = em_scene_player_get_channel(&player, 0);
    assert(fabsf(ch_before - 3.0f) < 0.05f);
    const float look_before = player.filters[0].val_a;
    const em_scene_spring_state_t hem_before = player.springs[0];
    assert(look_before > 0.01f && hem_before.x > 0.01f && hem_before.v > 0.01f);

    /* A frame-local offset must not become the next view's clip value. */
    const em_scene_pose_edit_t offset = {0, 2.f, true};
    assert(em_scene_player_commit_pose(&player, &offset, 1) == ESP_OK);
    assert(em_scene_player_get_channel(&player, 0) == ch_before);

    /* Invalid asset fails without corrupting player */
    em_scene_asset_t bad_view = view_b;
    bad_view.default_scale = 3.0f;
    em_scene_player_t next = {0};
    assert(em_scene_player_prepare_view(&next, &player, &bad_view) == ESP_FAIL);
    assert(player.asset == &view_a);

    /* Valid swap preserves phase, skin, and view transform */
    assert(em_scene_player_prepare_view(&next, &player, &view_b) == ESP_OK);
    em_scene_player_deinit(&player);
    assert(next.asset == &view_b);
    assert(next.pose_edit_count == 0);
    assert(fabsf(next.time_s - 0.3f) < 1e-4f);
    assert(fabsf(em_scene_player_get_channel(&next, 0) - ch_before) < 1e-4f);
    assert(next.filters[0].val_a == look_before);
    assert(next.springs[0].x == hem_before.x && next.springs[0].v == hem_before.v);
    assert(next.presentation_skin && strcmp(next.presentation_skin, "alt") == 0);
    assert(fabsf(next.view_scale - 0.9f) < 0.02f);

    uint16_t *fb = calloc(128U * 128U, sizeof(uint16_t));
    assert(fb != NULL);
    assert(em_scene_player_commit(&next) == ESP_OK);
    assert(em_canvas_begin_frame(canvas, fb, 128) == ESP_OK);
    assert(em_scene_player_draw(&next, canvas) == ESP_OK);
    em_canvas_end_frame(canvas);
    assert(fb[64U * 128U + 64U] == 0xF800);
    assert(em_scene_player_advance_holding(&next, .04f, 1U) == ESP_OK);
    assert(em_scene_player_get_channel(&next, 0) == ch_before);
    assert(next.springs[0].x != hem_before.x);
    assert(em_scene_player_advance(&next, .02f) == ESP_OK);
    em_scene_playback_t resumed;
    assert(em_scene_player_get_layer_playback(&next, 0, &resumed));
    assert(resumed.position_ms == 320);

    free(fb);
    em_scene_player_deinit(&next);
    em_canvas_destroy(canvas);
}

static void test_released_held_prop_and_baked_mouth(void)
{
    em_canvas_t *canvas = em_canvas_create(128, 128);
    assert(canvas != NULL);
    em_disp_t *disp = em_canvas_display(canvas);

    static uint8_t tex_data[4 * 4 * 3];
    for (int i = 0; i < 16; ++i) {
        tex_data[i * 2 + 0] = 0x00;
        tex_data[i * 2 + 1] = 0xF8;
        tex_data[32 + i] = 255;
    }
    const em_image_dsc_t tex = {
        .header = {.magic = C_ARRAY_HEADER_MAGIC, .cf = EM_COLOR_FORMAT_RGB565A8, .w = 4, .h = 4, .stride = 8},
        .data = tex_data, .data_size = sizeof(tex_data),
    };
    const em_motion_resource_t resources[] = {{.image = &tex}};

    /* 5 parts x 4 points each: torso(0), head(1), forearm(2), held(3), mouth_inside(4), mouth_lower(5) */
    static const em_scene_point_t pts[] = {
        /* 0: torso */ {56, 70}, {72, 70}, {56, 98}, {72, 98},
        /* 1: head  */ {50, 30}, {78, 30}, {50, 66}, {78, 66},
        /* 2: arm   */ {44, 72}, {56, 72}, {44, 92}, {56, 92},
        /* 3: held  */ {36, 84}, {48, 84}, {36, 96}, {48, 96},
        /* 4: mouth_inside */ {58, 52}, {70, 52}, {58, 58}, {70, 58},
        /* 5: mouth_lower  */ {58, 56}, {70, 56}, {58, 62}, {70, 62},
    };
    static const em_scene_part_t parts[] = {
        {.id = "torso", .kind = EM_SCENE_PART_MESH_GRID, .texture_idx = 1, .point_offset = 0, .point_count = 4, .opacity = 255, .mesh_cols = 1, .mesh_rows = 1},
        {.id = "head", .kind = EM_SCENE_PART_MESH_GRID, .texture_idx = 1, .point_offset = 4, .point_count = 4, .opacity = 255, .mesh_cols = 1, .mesh_rows = 1},
        {.id = "arm_l", .kind = EM_SCENE_PART_MESH_GRID, .texture_idx = 1, .point_offset = 8, .point_count = 4, .opacity = 255, .mesh_cols = 1, .mesh_rows = 1},
        {.id = "held_l", .kind = EM_SCENE_PART_MESH_GRID, .texture_idx = 1, .point_offset = 12, .point_count = 4, .opacity = 255, .mesh_cols = 1, .mesh_rows = 1},
        {.id = "mouth_inside", .kind = EM_SCENE_PART_MESH_GRID, .texture_idx = 1, .point_offset = 16, .point_count = 4, .opacity = 255, .mesh_cols = 1, .mesh_rows = 1},
        {.id = "mouth_lower", .kind = EM_SCENE_PART_MESH_GRID, .texture_idx = 1, .point_offset = 20, .point_count = 4, .opacity = 255, .mesh_cols = 1, .mesh_rows = 1},
    };
    static const em_scene_node_t nodes[] = {
        {.id = "torso", .parent = -1, .part_idx = 0, .clip_node_idx = -1, .pivot = {64, 84}, .base_sx = 1, .base_sy = 1},
        {.id = "head", .parent = 0, .part_idx = 1, .clip_node_idx = -1, .pivot = {64, 66}, .base_sx = 1, .base_sy = 1, .ignore_parent_rot_scale = true},
        {.id = "arm_l", .parent = 0, .part_idx = 2, .clip_node_idx = -1, .base_sx = 1, .base_sy = 1},
        {.id = "held_l", .parent = 0, .part_idx = 3, .clip_node_idx = -1, .base_sx = 1, .base_sy = 1},
        {.id = "mouth_inside", .parent = 1, .part_idx = 4, .clip_node_idx = -1, .pivot = {64, 56}, .base_sx = 1, .base_sy = 1},
        {.id = "mouth_lower", .parent = 1, .part_idx = 5, .clip_node_idx = -1, .pivot = {64, 56}, .base_sx = 1, .base_sy = 1},
    };
    static const em_action_channel_desc_t channels[] = {
        {"arm_l_x", -80, 80, 0},
        {"arm_l_y", -80, 80, 0},
        {"held_l_release", 0, 1, 0},
        {"held_l_x", -80, 80, 0},
        {"held_l_y", -80, 80, 0},
        {"held_l_roll", -3.14f, 3.14f, 0},
        {"held_l_squash", -0.5f, 0.5f, 0},
        {"mouth_open", 0, 1, 0},
    };
    static const em_action_key_t rel_keys[] = {{0, 0.0f}, {500, 1.0f}};
    static const em_action_key_t hy_keys[] = {{0, 0.0f}, {500, -18.0f}};
    static const em_action_key_t mo_keys[] = {{0, 0.0f}, {500, 0.8f}};
    static const em_action_track_t tracks[] = {
        {.channel_idx = 2, .interp = EM_ACTION_INTERP_LINEAR, .keys = rel_keys, .key_count = 2},
        {.channel_idx = 4, .interp = EM_ACTION_INTERP_LINEAR, .keys = hy_keys, .key_count = 2},
        {.channel_idx = 7, .interp = EM_ACTION_INTERP_LINEAR, .keys = mo_keys, .key_count = 2},
    };
    static const em_action_clip_t clips[] = {
        {.id = "toss", .duration_ms = 500, .loop = false, .tracks = tracks, .track_count = 3},
    };
    static const em_action_layer_desc_t layers[] = {
        {"action", 0, EM_ACTION_LAYER_OVERRIDE, EM_ACTION_DRIVER_CLIP, 0, 0xFFFFFFFFULL, 1.0f},
    };
    static const em_action_asset_t actions = {
        .schema_version = EM_ACTION_SCHEMA_VERSION, .viewbox_w = 128, .viewbox_h = 128,
        .channels = channels, .channel_count = 8, .clips = clips, .clip_count = 1,
        .layers = layers, .layer_count = 1,
    };
    static const em_scene_chain_t chains[] = {
        {
            .kind = EM_SCENE_CHAIN_IK2, .node_idx = 2, .parent_node_idx = 0, .aux_node_idx = -1,
            .rest = {{56, 72}, {50, 82}, {44, 92}}, .rigid_end = true, .side = -1, .bend_sign = 1,
            .ik_mix = 1, .ch_tgt_x = 0, .ch_tgt_y = 1, .ch_raise = UINT16_MAX, .ch_swing = UINT16_MAX,
            .ch_shoe_level = UINT16_MAX, .ch_limb_pose = UINT16_MAX, .ch_mid_x = UINT16_MAX,
            .ch_mid_y = UINT16_MAX, .ch_shoe_roll = UINT16_MAX, .hand_parts = {UINT16_MAX, UINT16_MAX},
            .ch_hand_curl = UINT16_MAX, .ch_spring = UINT16_MAX, .held_part = 4,
        },
    };
    static const em_scene_face_t face = {
        .torso_node_idx = 0, .head_node_idx = 1, .bangs_node_idx = -1,
        .arm_l_node_idx = 2, .arm_r_node_idx = -1,
        .eyes = {{-1, -1, {0, 0}, 0, 0}, {-1, -1, {0, 0}, 0, 0}},
        .baked_mouth = true,
        .ch_body_lean = UINT16_MAX, .ch_squash = UINT16_MAX, .ch_head_y = UINT16_MAX,
        .ch_yaw = UINT16_MAX, .ch_roll = UINT16_MAX, .ch_gaze_x = UINT16_MAX, .ch_gaze_y = UINT16_MAX,
        .ch_eye_open = UINT16_MAX, .ch_eye_smile = UINT16_MAX, .ch_wink_r = UINT16_MAX,
        .ch_mouth_open = 7, .ch_mouth_smile = UINT16_MAX, .ch_blush = UINT16_MAX,
        .ch_look_scale = UINT16_MAX, .ch_press_react = UINT16_MAX, .in_talk_level = UINT16_MAX,
        .ch_arm_in_front = UINT16_MAX, .ch_brow_raise = UINT16_MAX, .ch_brow_inner_raise = UINT16_MAX,
        .mouth = {64, 56},
    };

    em_scene_asset_t asset = make_minimal_scene(&actions, nodes, 6, parts, 6, pts, 24, NULL, 0);
    asset.resources = resources;
    asset.resource_count = 1;
    asset.chains = chains;
    asset.chain_count = 1;
    asset.face = &face;

    em_scene_player_t player;
    assert(em_scene_player_init(&player, disp, &asset) == ESP_OK);
    assert(player.chain_held != NULL);
    assert(player.mouth_inside_node == 5U && player.mouth_lower_node == 6U);

    /* At t=0: mouth closed -> mouth_inside hidden, held_l at hand */
    assert(em_scene_player_commit(&player) == ESP_OK);
    assert(!player.part_visible[4]);
    const float held_y_t0 = player.scratch_pts[12].y;

    /* At t=0.5s: mouth open -> mouth_inside visible, mouth_lower dropped, held_l lifted -18px */
    for (int step = 0; step < 5; ++step) {
        assert(em_scene_player_advance(&player, 0.1f) == ESP_OK);
    }
    assert(em_scene_player_commit(&player) == ESP_OK);
    assert(player.part_visible[4]);
    assert(player.nodes[player.mouth_lower_node - 1U].ty > 1.0f);
    assert(player.scratch_pts[12].y < held_y_t0 - 15.0f);

    em_scene_player_deinit(&player);
    em_canvas_destroy(canvas);
}

static void test_locomotion_helper_and_turn_yaw(void)
{
    em_canvas_t *canvas = em_canvas_create(160, 160);
    assert(canvas != NULL);
    em_disp_t *disp = em_canvas_display(canvas);

    static const em_scene_point_t pts[] = {
        {76, 40}, {84, 40}, {84, 70}, {76, 70},
        {76, 70}, {84, 70}, {84, 100}, {76, 100},
        {76, 100}, {88, 100}, {88, 108}, {76, 108},
    };
    static const em_scene_part_t parts[] = {
        {"thigh", 0, 4, EM_SCENE_PART_FILL, EM_SCENE_FILL_NONZERO, 0, 0, 1, 255, false, {0}},
        {"shin", 4, 4, EM_SCENE_PART_FILL, EM_SCENE_FILL_NONZERO, 0, 0, 1, 255, false, {0}},
        {"shoe", 8, 4, EM_SCENE_PART_FILL, EM_SCENE_FILL_NONZERO, 0, 0, 1, 255, false, {0}},
    };
    static const em_scene_node_t nodes[] = {
        {.id = "stage", .parent = -1, .part_idx = -1, .clip_node_idx = -1, .pivot = {0, 0}, .base_sx = 1, .base_sy = 1},
        {.id = "thigh", .parent = 0, .part_idx = 0, .clip_node_idx = -1, .pivot = {80, 40}, .base_sx = 1, .base_sy = 1},
        {.id = "shin", .parent = 1, .part_idx = 1, .clip_node_idx = -1, .pivot = {80, 70}, .base_sx = 1, .base_sy = 1},
        {.id = "shoe", .parent = 2, .part_idx = 2, .clip_node_idx = -1, .pivot = {80, 100}, .base_sx = 1, .base_sy = 1},
    };
    static const em_action_channel_desc_t channels[] = {
        {"left_step_x", -0.5f, 0.5f, 0.0f},
        {"left_step_y", -0.5f, 0.5f, 0.0f},
        {"cycle_stride", 0.0f, 2.0f, 0.6f},
        {"left_swing", -1.0f, 1.0f, 0.0f},
    };
    static const em_action_key_t cs_keys[] = {{0, 0.80f}};
    static const em_action_key_t sx_keys[] = {{0, 0.20f}, {500, -0.20f}, {1000, 0.20f}};
    static const em_action_track_t tracks[] = {
        {.channel_idx = 2, .interp = EM_ACTION_INTERP_HOLD, .keys = cs_keys, .key_count = 1},
        {.channel_idx = 0, .interp = EM_ACTION_INTERP_LINEAR, .keys = sx_keys, .key_count = 3},
    };
    static const em_action_clip_t clips[] = {
        {.id = "__walk_r", .duration_ms = 1000, .loop = true, .tracks = tracks, .track_count = 2},
    };
    static const em_action_layer_desc_t layers[] = {
        {"motion", 0, EM_ACTION_LAYER_OVERRIDE, EM_ACTION_DRIVER_CLIP, 0, 0xFFFFFFFFULL, 1.0f},
    };
    static const em_action_asset_t actions = {
        .schema_version = EM_ACTION_SCHEMA_VERSION, .viewbox_w = 160, .viewbox_h = 160,
        .channels = channels, .channel_count = 4, .clips = clips, .clip_count = 1,
        .layers = layers, .layer_count = 1,
    };
    static const em_scene_ik_binding_t iks[] = {
        {.upper = 1, .lower = 2, .tip = 3, .target_x = 0, .target_y = 1, .bend_sign = 1.0f},
    };

    em_scene_asset_t asset = make_minimal_scene(&actions, nodes, 4, parts, 3, pts, 12, NULL, 0);
    asset.ik_bindings = iks;
    asset.ik_binding_count = 1;

    em_scene_player_t player;
    assert(em_scene_player_init(&player, disp, &asset) == ESP_OK);
    assert(em_scene_player_set_view(&player, 80.0f, 80.0f, 0.85f) == ESP_OK);

    em_scene_locomotion_info_t info;
    assert(em_scene_locomotion_inspect(&player, 0, &info));
    assert(fabsf(info.leg_length_px - 60.0f) < 0.01f);
    assert(fabsf(info.cycle_stride - 0.80f) < 0.01f);
    assert(fabsf(info.step_px - (0.5f * 60.0f * 0.80f * 0.85f)) < 0.05f);

    em_scene_locomotion_plan_t plan;
    assert(em_scene_locomotion_plan(&info, 100.0f, 200.0f, 80.0f, &plan));
    assert(plan.half_steps == 5U);
    assert(plan.stride_scale > 0.90f && plan.stride_scale <= 1.0f);
    assert(em_scene_locomotion_apply_stride(&player, &info, plan.stride_scale) == ESP_OK);
    assert(fabsf(player.channel_override_weight[0] - (1.0f - plan.stride_scale)) < 1e-4f);

    float total_dt_clip = 0.0f;
    float last_x = 100.0f;
    for (int i = 0; i < 20; ++i) {
        float t0 = plan.duration_s * ((float)i / 20.0f);
        float t1 = plan.duration_s * ((float)(i + 1) / 20.0f);
        float dt_clip = 0.0f;
        em_scene_locomotion_step(&plan, 1.0f, t0, t1, &last_x, &dt_clip);
        total_dt_clip += dt_clip;
    }
    assert(fabsf(last_x - 200.0f) < 0.05f);
    assert(fabsf(total_dt_clip - 2.5f) < 0.05f);

    /* Scaled step must adapt clip delta inversely to live view_scale (100% -> 75%). */
    float dt_full = 0.0f, dt_75 = 0.0f;
    float x_tmp = 0.0f;
    em_scene_locomotion_step_scaled(&info, &plan, 0.85f, 1.0f, 0.25f * plan.duration_s,
                                    0.35f * plan.duration_s, &x_tmp, &dt_full);
    em_scene_locomotion_step_scaled(&info, &plan, 0.85f * 0.75f, 1.0f, 0.25f * plan.duration_s,
                                    0.35f * plan.duration_s, &x_tmp, &dt_75);
    assert(fabsf(dt_75 * 0.75f - dt_full) < 1e-4f);

    /* 90 <-> 270 always turns via 0 deg (front-facing). */
    assert(fabsf(em_scene_locomotion_turn_yaw(90.0f, 270.0f, 0.5f) - 0.0f) < 0.1f);
    assert(fabsf(em_scene_locomotion_turn_yaw(270.0f, 90.0f, 0.5f) - 0.0f) < 0.1f);
    float q90_to_270 = em_scene_locomotion_turn_yaw(90.0f, 270.0f, 0.25f);
    assert(q90_to_270 > 0.0f && q90_to_270 < 90.0f);

    em_scene_player_deinit(&player);
    em_canvas_destroy(canvas);
}

static void test_chained_polar_anchor_blends(void)
{
    em_canvas_t *canvas = em_canvas_create(240, 240);
    assert(canvas != NULL);
    em_disp_t *disp = em_canvas_display(canvas);

    static const em_action_channel_desc_t chans[] = {
        { "hip_rot", -2.0f, 2.0f, 0.0f },
        { "knee_rot", -2.0f, 2.0f, 0.0f },
    };
    static const em_action_key_t k_hip[] = { { 0, -0.5236f }, { 1000, -0.5236f } };   /* -30 deg */
    static const em_action_key_t k_knee[] = { { 0, 1.2392f }, { 1000, 1.2392f } };    /* +71 deg */
    static const em_action_track_t tracks[] = {
        { .channel_idx = 0, .interp = EM_ACTION_INTERP_HOLD, .keys = k_hip, .key_count = 2 },
        { .channel_idx = 1, .interp = EM_ACTION_INTERP_HOLD, .keys = k_knee, .key_count = 2 },
    };
    static const em_action_clip_t clips[] = {
        { .id = "bend", .duration_ms = 1000, .loop = true, .tracks = tracks, .track_count = 2 },
    };
    static const em_action_layer_desc_t layers[] = {
        { "base", 0, EM_ACTION_LAYER_OVERRIDE, EM_ACTION_DRIVER_CLIP, 0, 0xFFFFFFFFULL, 1.0f },
    };
    static const em_action_asset_t actions = {
        .schema_version = EM_ACTION_SCHEMA_VERSION, .viewbox_w = 240, .viewbox_h = 240,
        .channels = chans, .channel_count = 2,
        .layers = layers, .layer_count = 1, .clips = clips, .clip_count = 1,
    };

    /* 2x4 mesh grid (3x5 = 15 vertices) covering y = 80..200, width 30 px centered at x = 120.
     * Hip pivot at (120, 120), knee pivot at (120, 160). */
    em_scene_point_t pts[15];
    for (int r = 0; r < 5; ++r) {
        float y = 80.0f + 30.0f * (float)r;
        pts[r * 3 + 0] = (em_scene_point_t){ 105.0f, y };
        pts[r * 3 + 1] = (em_scene_point_t){ 120.0f, y };
        pts[r * 3 + 2] = (em_scene_point_t){ 135.0f, y };
    }
    static const uint8_t tex_px[2 * 2 * 3] = {
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF,
    };
    static const em_image_dsc_t tex_img = {
        .header = { .magic = C_ARRAY_HEADER_MAGIC, .cf = EM_COLOR_FORMAT_RGB565A8, .w = 2, .h = 2, .stride = 4 },
        .data = tex_px, .data_size = sizeof(tex_px),
    };
    static const em_motion_resource_t resources[] = { { .image = &tex_img } };
    static const em_scene_part_t parts[] = {
        { .id = "limb", .kind = EM_SCENE_PART_MESH_GRID, .texture_idx = 1,
          .point_offset = 0, .point_count = 15, .mesh_cols = 2, .mesh_rows = 4, .opacity = 255 },
    };
    static const em_scene_node_t nodes[] = {
        { .id = "pelvis", .parent = -1, .part_idx = -1, .clip_node_idx = -1, .pivot = {120, 100}, .base_sx = 1, .base_sy = 1 },
        { .id = "thigh",  .parent = 0,  .part_idx = -1, .clip_node_idx = -1, .pivot = {120, 120}, .base_sx = 1, .base_sy = 1 },
        { .id = "shin",   .parent = 1,  .part_idx = -1, .clip_node_idx = -1, .pivot = {120, 160}, .base_sx = 1, .base_sy = 1 },
        { .id = "limb",   .parent = 0,  .part_idx = 0,  .clip_node_idx = -1, .pivot = {120, 120}, .base_sx = 1, .base_sy = 1 },
    };
    static const em_scene_node_binding_t nbs[] = {
        { .node_idx = 1, .attr = EM_SCENE_ATTR_ROT, .channel_idx = 0, .scale = 1.0f },
        { .node_idx = 2, .attr = EM_SCENE_ATTR_ROT, .channel_idx = 1, .scale = 1.0f },
    };
    static const em_scene_anchor_blend_t blends[] = {
        { .node = 3, .first = 0, .second = 1, .from = {120, 100}, .to = {120, 138} },
        { .node = 3, .first = 1, .second = 2, .from = {120, 140}, .to = {120, 180} },
    };

    em_scene_asset_t asset = make_minimal_scene(&actions, nodes, 4, parts, 1, pts, 15, NULL, 0);
    asset.node_bindings = nbs;
    asset.node_binding_count = 2;
    asset.resources = resources;
    asset.resource_count = 1;
    asset.anchor_blends = blends;
    asset.anchor_blend_count = 2;

    em_scene_player_t player;
    assert(em_scene_player_init(&player, disp, &asset) == ESP_OK);
    assert(em_scene_player_advance(&player, 0.1f) == ESP_OK);
    assert(em_scene_player_commit(&player) == ESP_OK);

    /* Row 0 (y=80, above hip_from=100) stays locked to pelvis (identity). */
    assert(fabsf(player.scratch_pts[0].x - 105.0f) < 0.01f);
    assert(fabsf(player.scratch_pts[0].y - 80.0f) < 0.01f);
    assert(fabsf(player.scratch_pts[2].x - 135.0f) < 0.01f);

    /* Row 3 (y=170, inside knee bend band at 71 deg) preserves full 30 px cross-section width
     * (pure LBS would shrink to ~24.4 px). */
    float knee_w = hypotf(player.scratch_pts[11].x - player.scratch_pts[9].x,
                          player.scratch_pts[11].y - player.scratch_pts[9].y);
    assert(fabsf(knee_w - 30.0f) < 0.1f);

    /* Row 4 (y=200, below knee_to=180) matches rigid shin width and position. */
    float shin_w = hypotf(player.scratch_pts[14].x - player.scratch_pts[12].x,
                          player.scratch_pts[14].y - player.scratch_pts[12].y);
    assert(fabsf(shin_w - 30.0f) < 0.1f);

    em_scene_player_deinit(&player);

    /* Non-chained duplicate anchor_blends on the same node must still be rejected. */
    static const em_scene_anchor_blend_t bad_blends[] = {
        { .node = 3, .first = 0, .second = 1, .from = {120, 100}, .to = {120, 138} },
        { .node = 3, .first = 0, .second = 2, .from = {120, 140}, .to = {120, 180} },
    };
    asset.anchor_blends = bad_blends;
    assert(em_scene_player_init(&player, disp, &asset) == ESP_ERR_INVALID_ARG);

    em_canvas_destroy(canvas);
}

static void test_sleeve_foreshortening_cap_and_pointer_release(void)
{
    em_canvas_t *canvas = em_canvas_create(240, 240);
    assert(canvas != NULL);
    em_disp_t *disp = em_canvas_display(canvas);

    static const em_action_channel_desc_t channels[] = {
        {"limb_pose", 0.0f, 1.0f, 1.0f},
        {"elbow_x", -100.0f, 100.0f, 0.0f},
        {"elbow_y", -100.0f, 100.0f, 0.0f},
        {"arm_x", -100.0f, 100.0f, 0.0f},
        {"arm_y", -100.0f, 100.0f, 0.0f},
    };
    static const em_action_key_t k_pose[] = {{0, 1.0f}, {1000, 1.0f}};
    static const em_action_track_t tracks[] = {
        { .channel_idx = 0, .interp = EM_ACTION_INTERP_HOLD, .keys = k_pose, .key_count = 2 },
    };
    static const em_action_clip_t clips[] = {
        { .id = "hold", .duration_ms = 1000, .loop = true, .tracks = tracks, .track_count = 1 },
    };
    static const em_action_layer_desc_t layers[] = {
        { "base", 0, EM_ACTION_LAYER_OVERRIDE, EM_ACTION_DRIVER_CLIP, 0, 0xFFFFFFFFULL, 1.0f },
    };
    static const em_action_asset_t actions = {
        .schema_version = EM_ACTION_SCHEMA_VERSION, .viewbox_w = 240, .viewbox_h = 240,
        .channels = channels, .channel_count = 5U,
        .layers = layers, .layer_count = 1U,
        .clips = clips, .clip_count = 1U,
    };
    static const uint8_t tex[2U * 2U * 3U] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
                                              0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    static const em_image_dsc_t img = {
        .header = { .magic = C_ARRAY_HEADER_MAGIC, .cf = EM_COLOR_FORMAT_RGB565A8, .w = 2, .h = 2, .stride = 4 },
        .data_size = sizeof(tex),
        .data = tex,
    };
    static const em_motion_resource_t resources[] = { { .image = &img } };
    /* Upper arm [0..3] and forearm [4..7] with 10px joint caps past bone [100..140] / [140..180]. */
    static const em_scene_point_t pts[] = {
        {115, 90}, {125, 90}, {115, 150}, {125, 150},
        {115, 130}, {125, 130}, {115, 190}, {125, 190},
    };
    static const em_scene_part_t parts[] = {
        { .id = "upper", .kind = EM_SCENE_PART_MESH_GRID, .texture_idx = 1, .point_offset = 0, .point_count = 4, .opacity = 255, .mesh_cols = 1, .mesh_rows = 1 },
        { .id = "fore",  .kind = EM_SCENE_PART_MESH_GRID, .texture_idx = 1, .point_offset = 4, .point_count = 4, .opacity = 255, .mesh_cols = 1, .mesh_rows = 1 },
    };
    static const em_scene_node_t nodes[] = {
        { .id = "root",  .parent = -1, .part_idx = -1, .clip_node_idx = -1, .base_sx = 1, .base_sy = 1 },
        { .id = "upper", .parent = 0,  .part_idx = 0,  .clip_node_idx = -1, .base_sx = 1, .base_sy = 1 },
        { .id = "fore",  .parent = 0,  .part_idx = 1,  .clip_node_idx = -1, .base_sx = 1, .base_sy = 1 },
    };
    static const em_scene_chain_t chains[] = {{
        .kind = EM_SCENE_CHAIN_IK2,
        .node_idx = 2,
        .parent_node_idx = 0,
        .aux_node_idx = -1,
        .rest = {{120, 100}, {120, 140}, {120, 180}},
        .side = -1,
        .bend_sign = 1.0f,
        .ik_mix = 1.0f,
        .ch_tgt_x = 3,
        .ch_tgt_y = 4,
        .ch_raise = UINT16_MAX,
        .ch_swing = UINT16_MAX,
        .ch_shoe_level = UINT16_MAX,
        .ch_limb_pose = 0,
        .ch_mid_x = 1,
        .ch_mid_y = 2,
        .ch_shoe_roll = UINT16_MAX,
        .hand_parts = {UINT16_MAX, UINT16_MAX},
        .ch_hand_curl = UINT16_MAX,
        .ch_spring = UINT16_MAX,
        .upper_part = 1,
        .has_limb_pose = true,
    }};
    em_scene_asset_t asset = make_minimal_scene(&actions, nodes, 3, parts, 2, pts, 8, NULL, 0);
    asset.viewbox_w = 240.0f;
    asset.viewbox_h = 240.0f;
    asset.pointer_pivot_x = 120.0f;
    asset.pointer_pivot_y = 120.0f;
    asset.pointer_extent_x = 80.0f;
    asset.pointer_extent_y = 80.0f;
    asset.resources = resources;
    asset.resource_count = 1;
    asset.chains = chains;
    asset.chain_count = 1;

    em_scene_player_t player;
    assert(em_scene_player_init(&player, disp, &asset) == ESP_OK);
    em_scene_player_set_pointer(&player, 200.0f, 40.0f, true);
    assert(player.pointer_active && fabsf(player.pointer_target_x) > 0.5f);
    em_scene_player_set_pointer(&player, 200.0f, 40.0f, false);
    assert(!player.pointer_active && player.pointer_target_x == 0.0f && player.pointer_target_y == 0.0f);

    /* Compress forearm severely via authored limb_pose (posed = 4px vs length = 40px, stretch = 0.10):
     * without cap preservation, total span [130..190] = 60px would collapse to 6.0px;
     * with cap_scale >= 0.72 on both 10px joint caps, span stays >= 4 + 2*7.2 = 18.4px. */
    assert(em_scene_player_set_channel_override(&player, 4, -36.0f, 1.0f) == ESP_OK);
    assert(em_scene_player_advance(&player, 0.02f) == ESP_OK);
    assert(em_scene_player_commit(&player) == ESP_OK);
    float fore_span = hypotf(player.scratch_pts[6].x - player.scratch_pts[4].x,
                             player.scratch_pts[6].y - player.scratch_pts[4].y);
    assert(fore_span >= 18.0f);

    em_scene_player_deinit(&player);
    em_canvas_destroy(canvas);
}

static void test_scene_player_init_config_and_bilinear(void)
{
    em_canvas_t *canvas = em_canvas_create(64, 64);
    assert(canvas);
    em_disp_t *disp = em_canvas_display(canvas);
    static const em_action_asset_t actions = {
        .schema_version = EM_ACTION_SCHEMA_VERSION,
        .viewbox_w = 64,
        .viewbox_h = 64,
    };
    static const em_scene_node_t nodes[1] = {{
        .id = "root",
        .parent = -1,
        .part_idx = 0,
        .clip_node_idx = -1,
        .base_sx = 1,
        .base_sy = 1,
    }};
    static const em_scene_part_t parts[1] = {{
        .id = "body",
        .kind = EM_SCENE_PART_MESH_GRID,
        .point_offset = 0,
        .point_count = 4,
        .opacity = 255,
        .mesh_cols = 1,
        .mesh_rows = 1,
        .texture_idx = 1,
    }};
    static const em_scene_point_t pts[4] = {{0, 0}, {32, 0}, {0, 32}, {32, 32}};
    static uint16_t tex[4] = {0x0000, 0xffff, 0x0000, 0xffff};
    static const em_image_dsc_t img = {
        .header = {.magic = 0x19, .cf = EM_COLOR_FORMAT_RGB565, .w = 2, .h = 2, .stride = 4},
        .data = (const uint8_t *)tex,
        .data_size = sizeof(tex),
    };
    static const em_motion_resource_t res[1] = {{.image = &img}};
    em_scene_asset_t asset = make_minimal_scene(&actions, nodes, 1, parts, 1, pts, 4, NULL, 0);
    asset.viewbox_w = 64.0f;
    asset.viewbox_h = 64.0f;
    asset.resources = res;
    asset.resource_count = 1;

    em_scene_player_t player;
    em_scene_player_config_t cfg = EM_SCENE_PLAYER_CONFIG_DEFAULT();
    cfg.max_view_scale = EM_SCENE_MAX_VIEW_SCALE;
    cfg.bilinear = true;
    assert(em_scene_player_init_with_config(&player, disp, &asset, &cfg) == ESP_OK);
    assert(player.bilinear == true);
    assert(player.max_view_scale == EM_SCENE_MAX_VIEW_SCALE);

    /* Switching views via prepare_view must preserve bilinear setting. */
    em_scene_player_t next;
    assert(em_scene_player_prepare_view(&next, &player, &asset) == ESP_OK);
    assert(next.bilinear == true);
    assert(em_scene_player_set_bilinear(&next, false) == ESP_OK);
    assert(next.bilinear == false);

    em_scene_player_deinit(&next);
    em_scene_player_deinit(&player);
    em_canvas_destroy(canvas);
}

static void test_detached_prop_across_view_switch(void)
{
    em_canvas_t *canvas = em_canvas_create(128, 128);
    assert(canvas != NULL);
    em_disp_t *disp = em_canvas_display(canvas);

    static const uint8_t tex[2U * 2U * 3U] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
                                              0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    static const em_image_dsc_t img = {
        .header = {.magic = C_ARRAY_HEADER_MAGIC, .cf = EM_COLOR_FORMAT_RGB565A8, .w = 2, .h = 2, .stride = 4},
        .data = tex,
        .data_size = sizeof(tex),
    };
    static const em_motion_resource_t resources[1] = {{.image = &img}};

    static const em_action_channel_desc_t channels[] = {
        {"arm_l_x", -80, 80, 0},
        {"arm_l_y", -80, 80, 0},
        {"held_l_release", 0, 1, 0},
        {"held_l_x", -80, 80, 0},
        {"held_l_y", -80, 80, 0},
        {"held_l_roll", -6.28f, 6.28f, 0},
        {"held_l_squash", -0.5f, 0.5f, 0},
    };
    static const em_action_key_t rel_keys[] = {{0, 1.0f}, {500, 1.0f}};
    static const em_action_key_t hx_keys[] = {{0, 12.0f}, {500, 12.0f}};
    static const em_action_key_t hy_keys[] = {{0, -24.0f}, {500, -24.0f}};
    static const em_action_track_t tracks[] = {
        {.channel_idx = 2, .interp = EM_ACTION_INTERP_LINEAR, .keys = rel_keys, .key_count = 2},
        {.channel_idx = 3, .interp = EM_ACTION_INTERP_LINEAR, .keys = hx_keys, .key_count = 2},
        {.channel_idx = 4, .interp = EM_ACTION_INTERP_LINEAR, .keys = hy_keys, .key_count = 2},
    };
    static const em_action_clip_t clips[] = {
        {.id = "toss_turn", .duration_ms = 500, .loop = false, .tracks = tracks, .track_count = 3},
    };
    static const em_action_layer_desc_t layers[] = {
        {"action", 0, EM_ACTION_LAYER_OVERRIDE, EM_ACTION_DRIVER_CLIP, 0, 0xFFFFFFFFULL, 1.0f},
    };
    /* Two distinct em_action_asset_t instances (as produced by separate EMS1 views). */
    static const em_action_asset_t actions_front = {
        .schema_version = EM_ACTION_SCHEMA_VERSION, .viewbox_w = 128, .viewbox_h = 128,
        .channels = channels, .channel_count = 7, .clips = clips, .clip_count = 1,
        .layers = layers, .layer_count = 1,
    };
    static const em_action_asset_t actions_turn = {
        .schema_version = EM_ACTION_SCHEMA_VERSION, .viewbox_w = 128, .viewbox_h = 128,
        .channels = channels, .channel_count = 7, .clips = clips, .clip_count = 1,
        .layers = layers, .layer_count = 1,
    };

    /* Front view (0°): has arm_l IK2 chain owning held_l centered at wrist (44, 92). */
    static const em_scene_point_t pts_front[12] = {
        {50, 50}, {78, 50}, {50, 90}, {78, 90},
        {42, 72}, {56, 72}, {42, 92}, {56, 92},
        {40, 88}, {48, 88}, {40, 96}, {48, 96},
    };
    static const em_scene_part_t parts_front[3] = {
        {.id = "torso", .kind = EM_SCENE_PART_MESH_GRID, .texture_idx = 1, .point_offset = 0, .point_count = 4, .opacity = 255, .mesh_cols = 1, .mesh_rows = 1},
        {.id = "arm_l", .kind = EM_SCENE_PART_MESH_GRID, .texture_idx = 1, .point_offset = 4, .point_count = 4, .opacity = 255, .mesh_cols = 1, .mesh_rows = 1},
        {.id = "held_l", .kind = EM_SCENE_PART_MESH_GRID, .texture_idx = 1, .point_offset = 8, .point_count = 4, .opacity = 255, .mesh_cols = 1, .mesh_rows = 1},
    };
    static const em_scene_node_t nodes_front[3] = {
        {.id = "torso", .parent = -1, .part_idx = 0, .clip_node_idx = -1, .base_sx = 1, .base_sy = 1},
        {.id = "arm_l", .parent = 0, .part_idx = 1, .clip_node_idx = -1, .base_sx = 1, .base_sy = 1},
        {.id = "held_l", .parent = 0, .part_idx = 2, .clip_node_idx = -1, .base_sx = 1, .base_sy = 1},
    };
    static const em_scene_chain_t chains_front[1] = {{
        .kind = EM_SCENE_CHAIN_IK2, .node_idx = 1, .parent_node_idx = 0, .aux_node_idx = -1,
        .rest = {{56, 72}, {50, 82}, {44, 92}}, .rigid_end = true, .side = -1, .bend_sign = 1,
        .ik_mix = 1, .ch_tgt_x = 0, .ch_tgt_y = 1, .ch_raise = UINT16_MAX, .ch_swing = UINT16_MAX,
        .ch_shoe_level = UINT16_MAX, .ch_limb_pose = UINT16_MAX, .ch_mid_x = UINT16_MAX,
        .ch_mid_y = UINT16_MAX, .ch_shoe_roll = UINT16_MAX, .hand_parts = {UINT16_MAX, UINT16_MAX},
        .ch_hand_curl = UINT16_MAX, .ch_spring = UINT16_MAX, .held_part = 3,
    }};
    em_scene_asset_t front = make_minimal_scene(&actions_front, nodes_front, 3, parts_front, 3, pts_front, 12, NULL, 0);
    front.resources = resources;
    front.resource_count = 1;
    front.chains = chains_front;
    front.chain_count = 1;

    /* Turn view (180°): NO arm chain; standalone held_l sits at a different rest location (80, 90). */
    static const em_scene_point_t pts_turn[8] = {
        {50, 50}, {78, 50}, {50, 90}, {78, 90},
        {76, 86}, {84, 86}, {76, 94}, {84, 94},
    };
    static const em_scene_part_t parts_turn[2] = {
        {.id = "body", .kind = EM_SCENE_PART_MESH_GRID, .texture_idx = 1, .point_offset = 0, .point_count = 4, .opacity = 255, .mesh_cols = 1, .mesh_rows = 1},
        {.id = "held_l", .kind = EM_SCENE_PART_MESH_GRID, .texture_idx = 1, .point_offset = 4, .point_count = 4, .opacity = 255, .mesh_cols = 1, .mesh_rows = 1},
    };
    static const em_scene_node_t nodes_turn[2] = {
        {.id = "body", .parent = -1, .part_idx = 0, .clip_node_idx = -1, .base_sx = 1, .base_sy = 1},
        {.id = "held_l", .parent = 0, .part_idx = 1, .clip_node_idx = -1, .base_sx = 1, .base_sy = 1},
    };
    em_scene_asset_t turn = make_minimal_scene(&actions_turn, nodes_turn, 2, parts_turn, 2, pts_turn, 8, NULL, 0);
    turn.resources = resources;
    turn.resource_count = 1;

    em_scene_player_t p0, p1;
    assert(em_scene_player_init(&p0, disp, &front) == ESP_OK);
    assert(em_scene_player_set_layer_clip(&p0, 0, 0, 0) == ESP_OK);
    assert(em_scene_player_advance(&p0, 0.25f) == ESP_OK);
    assert(em_scene_player_commit(&p0) == ESP_OK);
    const float fx = (p0.commit_q8[8].x_q8 + p0.commit_q8[11].x_q8) / 512.0f;
    const float fy = (p0.commit_q8[8].y_q8 + p0.commit_q8[11].y_q8) / 512.0f;
    assert(fabsf(fx - 56.0f) < 0.25f); /* 44 + 12 */
    assert(fabsf(fy - 68.0f) < 0.25f); /* 92 - 24 */

    /* Switch to chain-less 180° turn view: action phase & airborne world coords must match! */
    assert(em_scene_player_prepare_view(&p1, &p0, &turn) == ESP_OK);
    assert(p1.action_rt.layers[0].clip_idx == 0);
    assert(p1.action_rt.layers[0].elapsed_us == p0.action_rt.layers[0].elapsed_us);
    assert(em_scene_player_commit(&p1) == ESP_OK);
    const float tx = (p1.commit_q8[4].x_q8 + p1.commit_q8[7].x_q8) / 512.0f;
    const float ty = (p1.commit_q8[4].y_q8 + p1.commit_q8[7].y_q8) / 512.0f;
    assert(fabsf(tx - fx) < 0.25f);
    assert(fabsf(ty - fy) < 0.25f);

    em_scene_player_deinit(&p1);
    em_scene_player_deinit(&p0);
    em_canvas_destroy(canvas);
}

static void test_flip_x_spring_impulse_and_turn_yaw_continuity(void)
{
    em_canvas_t *canvas = em_canvas_create(128, 128);
    assert(canvas != NULL);
    em_disp_t *disp = em_canvas_display(canvas);

    /* 1. Verify lossless flip_x UV mirroring on an asymmetric 2x1 RGB565A8 texture (red left, blue right). */
    static const uint8_t tex_data[2 * 2 + 2] = {
        0x00, 0xF8, /* RGB565 red (0xF800 LE) */
        0x1F, 0x00, /* RGB565 blue (0x001F LE) */
        0xFF, 0xFF,
    };
    static const em_image_dsc_t img_dsc = {
        .header = {.magic = C_ARRAY_HEADER_MAGIC, .cf = EM_COLOR_FORMAT_RGB565A8, .w = 2, .h = 1, .stride = 4},
        .data_size = sizeof(tex_data),
        .data = tex_data,
    };
    static const em_motion_resource_t res_norm[1] = {{.image = &img_dsc, .flip_x = false}};
    static const em_motion_resource_t res_flip[1] = {{.image = &img_dsc, .flip_x = true}};
    static const em_action_channel_desc_t chs[3] = {
        {.id = "cloth_swing", .min_val = -1.0f, .max_val = 1.0f, .default_val = 0.0f},
        {.id = "body_x", .min_val = -50.0f, .max_val = 50.0f, .default_val = 0.0f},
        {.id = "__spring_0", .min_val = -200.0f, .max_val = 200.0f, .default_val = 0.0f},
    };
    static const em_action_layer_desc_t layers[1] = {
        {.id = "base", .priority = 0, .mode = EM_ACTION_LAYER_OVERRIDE,
         .driver = EM_ACTION_DRIVER_CLIP, .default_clip = -1, .channel_mask = 0x7ULL, .weight = 1.0f},
    };
    static const em_action_asset_t act = {
        .schema_version = EM_ACTION_SCHEMA_VERSION,
        .viewbox_w = 128, .viewbox_h = 128,
        .channels = chs, .channel_count = 3,
        .layers = layers, .layer_count = 1,
    };
    static const em_scene_point_t pts[4] = {{16.0f, 16.0f}, {112.0f, 16.0f}, {16.0f, 112.0f}, {112.0f, 112.0f}};
    static const em_scene_part_t parts[1] = {{
        .id = "quad", .kind = EM_SCENE_PART_MESH_GRID, .texture_idx = 1,
        .point_offset = 0, .point_count = 4, .opacity = 255, .mesh_cols = 1, .mesh_rows = 1,
    }};
    static const em_scene_node_t nodes[1] = {{
        .id = "root", .parent = -1, .part_idx = 0, .clip_node_idx = -1, .base_sx = 1.0f, .base_sy = 1.0f,
    }};
    static const em_scene_spring_t springs[1] = {{
        .out_channel_idx = 2, .term_count = 1,
        .terms = {{.channel_idx = 1, .abs_val = false, .weight = 1.0f}},
        .omega = 12.0f, .zeta = 0.4f,
    }};

    em_scene_asset_t a_norm = make_minimal_scene(&act, nodes, 1, parts, 1, pts, 4, NULL, 0);
    a_norm.resources = res_norm;
    a_norm.resource_count = 1;

    em_scene_asset_t a_flip = make_minimal_scene(&act, nodes, 1, parts, 1, pts, 4, NULL, 0);
    a_flip.resources = res_flip;
    a_flip.resource_count = 1;
    a_flip.springs = springs;
    a_flip.spring_count = 1;

    em_scene_player_t p_norm, p_flip;
    assert(em_scene_player_init(&p_norm, disp, &a_norm) == ESP_OK);
    assert(em_scene_player_set_view(&p_norm, 64.0f, 64.0f, 1.0f) == ESP_OK);
    assert(em_scene_player_set_channel_override(&p_norm, 0, 0.5f, 1.0f) == ESP_OK);
    assert(em_scene_player_advance(&p_norm, 0.02f) == ESP_OK);
    assert(em_scene_player_commit(&p_norm) == ESP_OK);

    uint16_t fb_norm[128 * 128];
    uint16_t fb_flip[128 * 128];
    memset(fb_norm, 0, sizeof(fb_norm));
    memset(fb_flip, 0, sizeof(fb_flip));
    assert(em_canvas_begin_frame(canvas, fb_norm, 128) == ESP_OK);
    assert(em_scene_player_draw(&p_norm, canvas) == ESP_OK);
    em_canvas_end_frame(canvas);

    /* 2. Prepare flipped view carrying over cloth_swing momentum into front spring. */
    assert(em_scene_player_prepare_view(&p_flip, &p_norm, &a_flip) == ESP_OK);
    assert(p_flip.springs[0].x > 1.0f);
    assert(p_flip.springs[0].v > 1.0f);

    /* 3. Verify em_scene_player_impulse_springs injects directional velocity. */
    const float v_before = p_flip.springs[0].v;
    em_scene_player_impulse_springs(&p_flip, -1.0f);
    assert(p_flip.springs[0].v < v_before - 10.0f);

    assert(em_scene_player_commit(&p_flip) == ESP_OK);
    assert(em_canvas_begin_frame(canvas, fb_flip, 128) == ESP_OK);
    assert(em_scene_player_draw(&p_flip, canvas) == ESP_OK);
    em_canvas_end_frame(canvas);

    /* Normal texture has red on left (x=28) and blue on right (x=100); flip_x swaps them! */
    assert(fb_norm[64 * 128 + 28] == 0xF800U);
    assert(fb_norm[64 * 128 + 100] == 0x001FU);
    assert(fb_flip[64 * 128 + 28] == 0x001FU);
    assert(fb_flip[64 * 128 + 100] == 0xF800U);

    em_scene_player_deinit(&p_flip);
    em_scene_player_deinit(&p_norm);
    em_canvas_destroy(canvas);
}

static void test_portrait_face_fx_api(void)
{
    static const em_action_channel_desc_t channels[] = {
        {"eye_open", 0.0f, 1.0f, 1.0f},
        {"eye_smile", 0.0f, 1.0f, 0.0f},
        {"mouth_open", 0.0f, 1.0f, 0.0f},
    };
    static const em_action_clip_t clips[] = {
        {.id = "idle", .duration_ms = 1000, .loop = true},
    };
    static const em_action_layer_desc_t layers[] = {
        {"base", 0, EM_ACTION_LAYER_OVERRIDE, EM_ACTION_DRIVER_CLIP, 0, 0xFFFFFFFFULL, 1.0f},
    };
    static const em_action_asset_t actions = {
        .schema_version = EM_ACTION_SCHEMA_VERSION, .viewbox_w = 128, .viewbox_h = 128,
        .channels = channels, .channel_count = 3, .clips = clips, .clip_count = 1,
        .layers = layers, .layer_count = 1,
    };
    static const em_scene_point_t points[] = {
        {16, 16}, {112, 16}, {112, 112}, {16, 112},
    };
    static const uint32_t palette[] = {0x000000U, 0x404040U};
    static const em_scene_part_t parts[] = {
        {.kind = EM_SCENE_PART_FILL, .color_idx = 1, .opacity = 255, .point_offset = 0, .point_count = 4},
    };
    static const em_scene_node_t nodes[] = {
        {.id = "head", .parent = -1, .part_idx = 0, .clip_node_idx = -1, .pivot = {64, 64}, .base_sx = 1, .base_sy = 1},
    };
    /* Portrait face: eye_node_idx == -1, valid eye centers & eye_half_w. */
    static const em_scene_face_t face = {
        .torso_node_idx = -1, .head_node_idx = 0, .bangs_node_idx = -1,
        .arm_l_node_idx = -1, .arm_r_node_idx = -1,
        .eyes = {
            {.eye_node_idx = -1, .iris_node_idx = -1, .center = {46, 56}},
            {.eye_node_idx = -1, .iris_node_idx = -1, .center = {82, 56}},
        },
        .mouth = {64, 84}, .eye_half_w = 12.0f,
        .mouth_closed_half_w = 8.0f, .mouth_closed_stroke = 1.5f, .mouth_open_stroke = 1.5f,
        .mouth_line_color = 0xFFFFU, .mouth_in_color = 0x7800U, .tongue_color = 0xF800U,
        .ch_look_scale = UINT16_MAX, .ch_body_lean = UINT16_MAX, .ch_squash = UINT16_MAX,
        .ch_head_y = UINT16_MAX, .ch_yaw = UINT16_MAX, .ch_roll = UINT16_MAX,
        .ch_gaze_x = UINT16_MAX, .ch_gaze_y = UINT16_MAX, .ch_eye_open = 0,
        .ch_eye_smile = 1, .ch_wink_r = UINT16_MAX, .ch_mouth_open = 2,
        .ch_mouth_smile = UINT16_MAX, .ch_blush = UINT16_MAX, .ch_press_react = UINT16_MAX,
        .in_talk_level = UINT16_MAX,
    };
    em_scene_asset_t asset = make_minimal_scene(&actions, nodes, 1, parts, 1, points, 4, palette, 2);
    asset.face = &face;

    em_canvas_t *canvas = em_canvas_create(128, 128);
    assert(canvas);
    em_scene_player_t player;
    assert(em_scene_player_init(&player, em_canvas_display(canvas), &asset) == ESP_OK);

    static uint16_t fb_base[128 * 128], fb_fx[128 * 128];
    memset(fb_base, 0, sizeof(fb_base));
    assert(em_scene_player_commit(&player) == ESP_OK);
    assert(em_canvas_begin_frame(canvas, fb_base, 128) == ESP_OK);
    assert(em_scene_player_draw(&player, canvas) == ESP_OK);
    em_canvas_end_frame(canvas);

    /* Each vector expression FX must draw visible pixels on portrait scenes (eye_node_idx == -1). */
    const em_scene_face_fx_t cases[] = {
        {.sparkle = 1.0f, .mouth_cat = 0.9f},
        {.tears = 1.0f, .mouth_wave = 0.9f},
        {.anger = 1.0f},
    };
    for (size_t c = 0; c < sizeof(cases) / sizeof(cases[0]); ++c) {
        em_scene_player_set_face_fx(&player, &cases[c]);
        memset(fb_fx, 0, sizeof(fb_fx));
        assert(em_scene_player_commit(&player) == ESP_OK);
        assert(em_canvas_begin_frame(canvas, fb_fx, 128) == ESP_OK);
        assert(em_scene_player_draw(&player, canvas) == ESP_OK);
        em_canvas_end_frame(canvas);
        assert(memcmp(fb_base, fb_fx, sizeof(fb_base)) != 0);
    }

    /* Reset via NULL restores exact baseline pixels. */
    em_scene_player_set_face_fx(&player, NULL);
    memset(fb_fx, 0, sizeof(fb_fx));
    assert(em_scene_player_commit(&player) == ESP_OK);
    assert(em_canvas_begin_frame(canvas, fb_fx, 128) == ESP_OK);
    assert(em_scene_player_draw(&player, canvas) == ESP_OK);
    em_canvas_end_frame(canvas);
    assert(memcmp(fb_base, fb_fx, sizeof(fb_base)) == 0);

    em_scene_player_deinit(&player);
    em_canvas_destroy(canvas);
}

int main(void)
{
    test_validation_and_cycles();
    test_hierarchy_clip_spring_and_render();
    test_morph_deformer();
    test_ik2_and_chain_spring();
    test_mesh_grid_and_face_overlay();
    test_face_is_occluded_by_front_parts();
    test_limb_pose_and_arm_in_front();
    test_hidden_draw_order_and_image_swap();
    test_swap_view_preserves_phase_and_skin();
    test_released_held_prop_and_baked_mouth();
    test_locomotion_helper_and_turn_yaw();
    test_chained_polar_anchor_blends();
    test_sleeve_foreshortening_cap_and_pointer_release();
    test_scene_player_init_config_and_bilinear();
    test_detached_prop_across_view_switch();
    test_flip_x_spring_impulse_and_turn_yaw_continuity();
    test_portrait_face_fx_api();
    puts("emote_scene_player_tests: PASS");
    return 0;
}
