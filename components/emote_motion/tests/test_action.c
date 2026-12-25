/* SPDX-License-Identifier: Apache-2.0 */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "emote_motion/widget/em_action.h"

typedef struct {
    em_action_marker_event_t events[32];
    size_t count;
} marker_log_t;

static void record_marker(const em_action_marker_event_t *ev, void *user)
{
    marker_log_t *log = user;
    assert(log->count < 32);
    log->events[log->count++] = *ev;
}

static bool approx(float a, float b, float eps)
{
    return fabsf(a - b) <= eps;
}

static void test_validation_and_limits(void)
{
    em_action_runtime_t rt;
    em_action_asset_t bad = {.schema_version = 99};
    assert(em_action_runtime_init(&rt, &bad, NULL, NULL) == ESP_ERR_INVALID_ARG);

    em_action_channel_desc_t chs[] = {{"c", 1.0f, 0.0f, 0.0f}};
    em_action_asset_t bad_range = {
        .schema_version = EM_ACTION_SCHEMA_VERSION,
        .channels = chs,
        .channel_count = 1,
    };
    assert(em_action_runtime_init(&rt, &bad_range, NULL, NULL) == ESP_ERR_INVALID_ARG);

    em_action_channel_desc_t ch_ok[] = {{"c", 0.0f, 1.0f, 0.0f}};
    em_action_key_t bad_keys[] = {{100, 0.0f}, {50, 1.0f}};
    em_action_track_t bad_tracks[] = {{0, EM_ACTION_INTERP_LINEAR, bad_keys, 2}};
    em_action_clip_t bad_clips[] = {{"c", 100, false, bad_tracks, 1, NULL, 0}};
    em_action_asset_t bad_mono = {
        .schema_version = EM_ACTION_SCHEMA_VERSION,
        .channels = ch_ok,
        .channel_count = 1,
        .clips = bad_clips,
        .clip_count = 1,
    };
    assert(em_action_runtime_init(&rt, &bad_mono, NULL, NULL) == ESP_ERR_INVALID_ARG);

    em_action_asset_t too_many = {
        .schema_version = EM_ACTION_SCHEMA_VERSION,
        .channel_count = EM_ACTION_MAX_CHANNELS + 1,
    };
    assert(em_action_runtime_init(&rt, &too_many, NULL, NULL) == ESP_ERR_INVALID_SIZE);
}

static void test_layers_bindings_events_and_jitter(void)
{
    enum { IN_LOOK_X = 0, IN_TALK = 1 };
    enum { CH_HEAD = 0, CH_EYE_BASE = 1, CH_BLINK_L = 2, CH_MOUTH = 3, CH_EYE_OUT = 4 };
    enum { CLIP_IDLE = 0, CLIP_BLINK = 1, CLIP_NOD = 2 };
    enum { LAYER_BASE = 0, LAYER_LOOK = 1, LAYER_TALK = 2, LAYER_BLINK = 3 };
    enum { EV_BLINK_IGNORE = 0, EV_BLINK_RESTART = 1, EV_BLINK_COALESCE = 2 };

    static const em_action_input_desc_t inputs[] = {
        {"look_x", -1.0f, 1.0f, 0.0f},
        {"talk_level", 0.0f, 1.0f, 0.0f},
    };
    static const em_action_channel_desc_t channels[] = {
        {"head_angle", -0.25f, 0.25f, 0.0f},
        {"eye_base_open", 0.0f, 1.0f, 1.0f},
        {"blink_close_l", 0.0f, 1.0f, 0.0f},
        {"mouth_open", 0.0f, 1.0f, 0.0f},
        {"eye_clip_l.open", 0.0f, 1.0f, 1.0f},
    };
    static const em_action_key_t idle_keys[] = {{0, -0.02f}, {1500, 0.02f}, {3000, -0.02f}};
    static const em_action_track_t idle_tracks[] = {{CH_HEAD, EM_ACTION_INTERP_LINEAR, idle_keys, 3}};
    static const em_action_marker_t idle_markers[] = {{0, 10}, {1500, 11}};

    static const em_action_key_t blink_keys[] = {{0, 0.0f}, {100, 1.0f}, {140, 1.0f}, {240, 0.0f}};
    static const em_action_track_t blink_tracks[] = {{CH_BLINK_L, EM_ACTION_INTERP_LINEAR, blink_keys, 4}};
    static const em_action_marker_t blink_markers[] = {{100, 20}};

    static const em_action_key_t nod_keys[] = {{0, 0.20f}, {200, 0.20f}};
    static const em_action_track_t nod_tracks[] = {{CH_HEAD, EM_ACTION_INTERP_LINEAR, nod_keys, 2}};

    static const em_action_clip_t clips[] = {
        {"idle", 3000, true, idle_tracks, 1, idle_markers, 2},
        {"blink_l", 240, false, blink_tracks, 1, blink_markers, 1},
        {"nod", 200, true, nod_tracks, 1, NULL, 0},
    };
    /* Intentionally out-of-order priorities to verify priority sort. */
    static const em_action_layer_desc_t layers[] = {
        {"base", 0, EM_ACTION_LAYER_OVERRIDE, EM_ACTION_DRIVER_CLIP, CLIP_IDLE,
         (1U << CH_HEAD) | (1U << CH_EYE_BASE), 1.0f},
        {"look", 1, EM_ACTION_LAYER_ADD, EM_ACTION_DRIVER_BINDINGS, -1,
         (1U << CH_HEAD), 1.0f},
        {"talk", 2, EM_ACTION_LAYER_OVERRIDE, EM_ACTION_DRIVER_BINDINGS, -1,
         (1U << CH_MOUTH), 1.0f},
        {"blink", 3, EM_ACTION_LAYER_OVERRIDE, EM_ACTION_DRIVER_CLIP, -1,
         (1U << CH_BLINK_L), 1.0f},
    };
    static const em_action_binding_t bindings[] = {
        {EM_ACTION_OP_LINEAR, IN_LOOK_X, 0, CH_HEAD, LAYER_LOOK, 0.08f, 0.0f},
        {EM_ACTION_OP_LINEAR, IN_TALK, 0, CH_MOUTH, LAYER_TALK, 1.0f, 0.0f},
        {EM_ACTION_OP_EYE_OPEN_PRODUCT, CH_EYE_BASE, CH_BLINK_L, CH_EYE_OUT, -1, 1.0f, 0.0f},
    };
    static const em_action_event_desc_t events[] = {
        {"blink_ignore", LAYER_BLINK, CLIP_BLINK, 0, EM_ACTION_RETRIGGER_IGNORE_IF_ACTIVE},
        {"blink_restart", LAYER_BLINK, CLIP_BLINK, 0, EM_ACTION_RETRIGGER_RESTART},
        {"blink_coalesce", LAYER_BLINK, CLIP_BLINK, 0, EM_ACTION_RETRIGGER_COALESCE},
    };
    static const em_action_asset_t asset = {
        .schema_version = EM_ACTION_SCHEMA_VERSION,
        .viewbox_w = 480,
        .viewbox_h = 480,
        .inputs = inputs,
        .input_count = 2,
        .channels = channels,
        .channel_count = 5,
        .clips = clips,
        .clip_count = 3,
        .layers = layers,
        .layer_count = 4,
        .bindings = bindings,
        .binding_count = 3,
        .events = events,
        .event_count = 3,
    };

    em_action_runtime_t rt;
    marker_log_t mlog = {0};
    assert(em_action_runtime_init(&rt, &asset, record_marker, &mlog) == ESP_OK);

    assert(em_action_set_input(&rt, IN_LOOK_X, 2.5f) == ESP_OK); /* clamped to 1.0 */
    assert(em_action_set_input(&rt, IN_TALK, 0.6f) == ESP_OK);
    assert(em_action_set_input(&rt, IN_TALK, NAN) == ESP_ERR_INVALID_ARG);

    /* Start at t=0, advance with 20..150ms jittered steps up to t=1500ms. */
    int64_t now_us = 0;
    assert(em_action_advance_us(&rt, now_us) == ESP_OK);
    assert(approx(em_action_get_channel(&rt, CH_HEAD), -0.02f + 0.08f, 1e-5f));
    assert(approx(em_action_get_channel(&rt, CH_MOUTH), 0.6f, 1e-5f));
    assert(approx(em_action_get_channel(&rt, CH_EYE_OUT), 1.0f, 1e-5f));

    /* Backward monotonic clock must fail. */
    assert(em_action_advance_us(&rt, -1) == ESP_ERR_INVALID_ARG);

    const uint32_t jitter_ms[] = {20, 145, 35, 120, 80, 150, 50, 100, 45, 95, 130, 60, 110, 70, 90, 200};
    for (size_t i = 0; i < sizeof(jitter_ms) / sizeof(jitter_ms[0]); i++) {
        int64_t next_us = now_us + (int64_t)jitter_ms[i] * 1000LL;
        if (next_us > 1500000LL) {
            next_us = 1500000LL;
        }
        now_us = next_us;
        assert(em_action_advance_us(&rt, now_us) == ESP_OK);
        if (now_us == 1500000LL) {
            break;
        }
    }
    assert(now_us == 1500000LL);
    /* Idle key at 1500ms is +0.02, plus look 0.08 = 0.10 despite jitter > 100ms! */
    assert(approx(em_action_get_channel(&rt, CH_HEAD), 0.10f, 1e-4f));

    /* Trigger blink_ignore and verify retrigger while active is ignored. */
    assert(em_action_post_event(&rt, EV_BLINK_IGNORE) == ESP_OK);
    assert(em_action_advance_us(&rt, now_us + 20000) == ESP_OK);
    now_us += 20000;
    uint32_t blink_inst = rt.layers[LAYER_BLINK].action_instance;
    assert(em_action_advance_us(&rt, now_us + 100000) == ESP_OK);
    now_us += 100000;
    assert(approx(em_action_get_channel(&rt, CH_BLINK_L), 1.0f, 1e-4f));
    assert(approx(em_action_get_channel(&rt, CH_EYE_OUT), 0.0f, 1e-4f));

    /* Post EV_BLINK_IGNORE while active -> ignored, same instance, still finishes at 240ms. */
    assert(em_action_post_event(&rt, EV_BLINK_IGNORE) == ESP_OK);
    assert(em_action_advance_us(&rt, now_us + 20000) == ESP_OK);
    now_us += 20000;
    assert(rt.layers[LAYER_BLINK].action_instance == blink_inst);

    /* Now coalesce during active blink -> must replay once when blink ends at +120ms. */
    assert(em_action_post_event(&rt, EV_BLINK_COALESCE) == ESP_OK);
    assert(em_action_advance_us(&rt, now_us + 140000) == ESP_OK); /* 120 + 140 = 260ms -> restarted at 20ms */
    now_us += 140000;
    assert(rt.layers[LAYER_BLINK].active);
    assert(rt.layers[LAYER_BLINK].action_instance == blink_inst + 1);
    assert(approx(em_action_get_channel(&rt, CH_BLINK_L), 0.2f, 1e-3f));

    /* Restart mid-blink resets elapsed_us to 0 and bumps action_instance. */
    assert(em_action_post_event(&rt, EV_BLINK_RESTART) == ESP_OK);
    assert(em_action_advance_us(&rt, now_us + 20000) == ESP_OK);
    now_us += 20000;
    assert(rt.layers[LAYER_BLINK].action_instance == blink_inst + 2);
    assert(rt.layers[LAYER_BLINK].elapsed_us == 0);

    /* Finish blink. */
    assert(em_action_advance_us(&rt, now_us + 240000) == ESP_OK);
    now_us += 240000;
    assert(!rt.layers[LAYER_BLINK].active);
    assert(approx(em_action_get_channel(&rt, CH_EYE_OUT), 1.0f, 1e-4f));

    /* Crossfade base layer from idle (~0.008) to nod (+0.20) over 100ms. */
    assert(em_action_set_layer_clip(&rt, LAYER_BASE, CLIP_NOD, 100) == ESP_OK);
    assert(em_action_advance_us(&rt, now_us + 50000) == ESP_OK);
    now_us += 50000;
    float mid_head = em_action_get_channel(&rt, CH_HEAD) - 0.08f;
    assert(mid_head > 0.05f && mid_head < 0.19f);
    /* Freeze mid-fade while another clip crosses its marker exactly once. */
    const size_t before_blink = mlog.count;
    assert(em_action_set_layer_clip(&rt, LAYER_BLINK, CLIP_BLINK, 0) == ESP_OK);
    for (int tick = 0; tick < 6; ++tick) {
        now_us += 20000;
        assert(em_action_advance_us_holding(&rt, now_us, 1U << LAYER_BASE) == ESP_OK);
        assert(rt.layers[LAYER_BASE].elapsed_us == 50000);
        assert(rt.layers[LAYER_BASE].fade_elapsed_us == 50000);
        assert(approx(em_action_get_channel(&rt, CH_HEAD), mid_head + .08f, 1e-5f));
    }
    assert(rt.layers[LAYER_BLINK].elapsed_us == 120000);
    assert(mlog.count == before_blink + 1);
    assert(em_action_advance_us(&rt, now_us + 50000) == ESP_OK);
    now_us += 50000;
    /* Clamped to 0.25 even though nod (0.20) + look (0.08) = 0.28! */
    assert(approx(em_action_get_channel(&rt, CH_HEAD), 0.25f, 1e-4f));

    /* Bounded event queue overflow counts dropped events without crashing. */
    for (unsigned i = 0; i < EM_ACTION_MAX_EVENTS; i++) {
        assert(em_action_post_event(&rt, EV_BLINK_IGNORE) == ESP_OK);
    }
    assert(em_action_post_event(&rt, EV_BLINK_IGNORE) == ESP_ERR_NO_MEM);
    em_action_stats_t stats = {0};
    em_action_get_stats(&rt, &stats);
    assert(stats.dropped_events == 1);

    /* Markers fired for idle (t=0, t=1500) and blink peaks without duplicates. */
    assert(mlog.count >= 4);
    for (size_t i = 0; i + 1 < mlog.count; i++) {
        for (size_t j = i + 1; j < mlog.count; j++) {
            assert(!(mlog.events[i].action_instance == mlog.events[j].action_instance &&
                     mlog.events[i].loop_index == mlog.events[j].loop_index &&
                     mlog.events[i].marker_id == mlog.events[j].marker_id));
        }
    }
}

static void test_96_channels_and_masks(void)
{
    static em_action_channel_desc_t channels[96];
    for (unsigned i = 0; i < 96; i++) {
        channels[i] = (em_action_channel_desc_t){"c", -10.0f, 10.0f, 0.0f};
    }
    static const em_action_input_desc_t inputs[] = {
        {"in_hi", -1.0f, 1.0f, 0.5f},
    };
    static const em_action_key_t k40[] = {{0, 2.0f}, {200, 4.0f}};
    static const em_action_key_t k47[] = {{0, 1.0f}, {200, 3.0f}};
    static const em_action_track_t clip_a_tracks[] = {
        {40, EM_ACTION_INTERP_LINEAR, k40, 2},
        {47, EM_ACTION_INTERP_LINEAR, k47, 2},
        {64, EM_ACTION_INTERP_LINEAR, k40, 2},
        {65, EM_ACTION_INTERP_LINEAR, k47, 2},
    };
    static const em_action_key_t k40_b[] = {{0, 6.0f}, {200, 6.0f}};
    static const em_action_track_t clip_b_tracks[] = {
        {40, EM_ACTION_INTERP_LINEAR, k40_b, 2},
        {64, EM_ACTION_INTERP_LINEAR, k40_b, 2},
    };
    static const em_action_clip_t clips[] = {
        {"a", 200, false, clip_a_tracks, 4, NULL, 0},
        {"b", 200, false, clip_b_tracks, 2, NULL, 0},
    };
    static const em_action_layer_desc_t layers[] = {
        {"base", 0, EM_ACTION_LAYER_OVERRIDE, EM_ACTION_DRIVER_CLIP, 0, UINT64_C(1) << 40, 1.0f, 1U},
        {"bind_hi", 1, EM_ACTION_LAYER_ADD, EM_ACTION_DRIVER_BINDINGS, -1, UINT64_C(1) << 45, 1.0f, UINT32_C(1) << 31},
    };
    static const em_action_binding_t bindings[] = {
        {EM_ACTION_OP_LINEAR, 0, 0, 45, 1, 4.0f, 1.0f},
        {EM_ACTION_OP_LINEAR, 0, 0, 46, 1, 4.0f, 1.0f},
        {EM_ACTION_OP_LINEAR, 0, 0, 94, 1, 4.0f, 1.0f},
        {EM_ACTION_OP_LINEAR, 0, 0, 95, 1, 4.0f, 1.0f},
    };
    em_action_asset_t asset = {
        .schema_version = EM_ACTION_SCHEMA_VERSION,
        .inputs = inputs,
        .input_count = 1,
        .channels = channels,
        .channel_count = 96,
        .clips = clips,
        .clip_count = 2,
        .layers = layers,
        .layer_count = 2,
        .bindings = bindings,
        .binding_count = 4,
    };
    em_action_runtime_t rt;
    assert(em_action_runtime_init(&rt, &asset, NULL, NULL) == ESP_OK);
    assert(em_action_advance_us(&rt, 0) == ESP_OK);
    assert(approx(em_action_get_channel(&rt, 40), 2.0f, 1e-4f));
    assert(approx(em_action_get_channel(&rt, 47), 0.0f, 1e-4f));
    assert(approx(em_action_get_channel(&rt, 45), 3.0f, 1e-4f));
    assert(approx(em_action_get_channel(&rt, 46), 0.0f, 1e-4f));
    assert(approx(em_action_get_channel(&rt, 64), 2.0f, 1e-4f));
    assert(approx(em_action_get_channel(&rt, 65), 0.0f, 1e-4f));
    assert(approx(em_action_get_channel(&rt, 94), 0.0f, 1e-4f));
    assert(approx(em_action_get_channel(&rt, 95), 3.0f, 1e-4f));

    assert(em_action_set_layer_clip(&rt, 0, 1, 100) == ESP_OK);
    assert(em_action_advance_us(&rt, 50000) == ESP_OK);
    assert(approx(em_action_get_channel(&rt, 40), 4.0f, 1e-4f));
    assert(approx(em_action_get_channel(&rt, 64), 4.0f, 1e-4f));
    assert(em_action_advance_us(&rt, 100000) == ESP_OK);
    assert(approx(em_action_get_channel(&rt, 40), 6.0f, 1e-4f));
    assert(approx(em_action_get_channel(&rt, 64), 6.0f, 1e-4f));
}

static void test_sparse_fades_and_interruptions(void)
{
    enum { ARM, HEAD };
    static const em_action_input_desc_t inputs[] = {{"base_arm", 0, 1, 0.2f}};
    static const em_action_channel_desc_t channels[] = {
        {"arm", 0, 1, 0.2f}, {"head", 0, 1, 0.1f},
    };
    static const em_action_key_t arm_key[] = {{0, 0.8f}};
    static const em_action_key_t head_key[] = {{0, 0.9f}};
    static const em_action_track_t arm_track[] = {{ARM, EM_ACTION_INTERP_HOLD, arm_key, 1}};
    static const em_action_track_t head_track[] = {{HEAD, EM_ACTION_INTERP_HOLD, head_key, 1}};
    static const em_action_marker_t short_markers[] = {{0, 1}, {30, 2}};
    static const em_action_clip_t clips[] = {
        {"lift", 1000, true, arm_track, 1, NULL, 0},
        {"nod", 1000, true, head_track, 1, NULL, 0},
        {"short_nod", 30, false, head_track, 1, short_markers, 2},
    };
    static const em_action_binding_t base[] = {
        {EM_ACTION_OP_LINEAR, 0, 0, ARM, 0, 1.0f, 0.0f},
    };
    em_action_layer_desc_t layers[] = {
        {"base", 0, EM_ACTION_LAYER_OVERRIDE, EM_ACTION_DRIVER_BINDINGS, -1, 0, 1.0f},
        {"motion", 1, EM_ACTION_LAYER_OVERRIDE, EM_ACTION_DRIVER_CLIP, 0, 0, 0.5f},
    };
    const em_action_asset_t asset = {
        .schema_version = EM_ACTION_SCHEMA_VERSION,
        .inputs = inputs, .input_count = 1,
        .channels = channels, .channel_count = 2,
        .clips = clips, .clip_count = 3,
        .layers = layers, .layer_count = 2,
        .bindings = base, .binding_count = 1,
    };
    em_action_runtime_t rt;
    assert(em_action_runtime_init(&rt, &asset, NULL, NULL) == ESP_OK);
    assert(em_action_advance_us(&rt, 0) == ESP_OK);
    assert(approx(em_action_get_channel(&rt, ARM), 0.5f, 1e-5f));

    assert(em_action_set_layer_clip(&rt, 1, 1, 100) == ESP_OK);
    assert(em_action_advance_us(&rt, 25000) == ESP_OK);
    assert(approx(em_action_get_channel(&rt, ARM), 0.425f, 1e-5f));
    assert(approx(em_action_get_channel(&rt, HEAD), 0.2f, 1e-5f));
    /* The outgoing track releases toward a live lower layer. */
    assert(em_action_set_input(&rt, 0, 0.4f) == ESP_OK);
    assert(em_action_advance_us(&rt, 50000) == ESP_OK);
    assert(approx(em_action_get_channel(&rt, ARM), 0.5f, 1e-5f));
    assert(approx(em_action_get_channel(&rt, HEAD), 0.3f, 1e-5f));

    /* Two switches before the next frame still start at the last evaluated pose. */
    assert(em_action_set_layer_clip(&rt, 1, -1, 0) == ESP_OK);
    assert(em_action_set_layer_clip(&rt, 1, 0, 100) == ESP_OK);
    assert(em_action_advance_us(&rt, 50000) == ESP_OK);
    assert(approx(em_action_get_channel(&rt, ARM), 0.5f, 1e-5f));
    assert(approx(em_action_get_channel(&rt, HEAD), 0.3f, 1e-5f));
    assert(em_action_advance_us(&rt, 100000) == ESP_OK);
    assert(approx(em_action_get_channel(&rt, ARM), 0.55f, 1e-5f));
    assert(approx(em_action_get_channel(&rt, HEAD), 0.2f, 1e-5f));

    /* Fade out an already mixed pose. */
    assert(em_action_set_layer_clip(&rt, 1, -1, 100) == ESP_OK);
    assert(em_action_advance_us(&rt, 150000) == ESP_OK);
    assert(approx(em_action_get_channel(&rt, ARM), 0.475f, 1e-5f));
    assert(approx(em_action_get_channel(&rt, HEAD), 0.15f, 1e-5f));
    assert(em_action_advance_us(&rt, 200000) == ESP_OK);
    assert(approx(em_action_get_channel(&rt, ARM), 0.4f, 1e-5f));
    assert(approx(em_action_get_channel(&rt, HEAD), 0.1f, 1e-5f));
    assert(!rt.layers[1].active);

    /* Additive fades blend deltas. A new layer must fade in from zero influence. */
    layers[1].mode = EM_ACTION_LAYER_ADD;
    layers[1].default_clip = -1;
    assert(em_action_runtime_init(&rt, &asset, NULL, NULL) == ESP_OK);
    assert(em_action_advance_us(&rt, 0) == ESP_OK);
    assert(em_action_set_layer_clip(&rt, 1, 0, 100) == ESP_OK);
    assert(em_action_advance_us(&rt, 50000) == ESP_OK);
    assert(approx(em_action_get_channel(&rt, ARM), 0.4f, 1e-5f));
    assert(em_action_set_layer_clip(&rt, 1, 1, 100) == ESP_OK);
    assert(em_action_advance_us(&rt, 100000) == ESP_OK);
    assert(approx(em_action_get_channel(&rt, ARM), 0.3f, 1e-5f));
    assert(approx(em_action_get_channel(&rt, HEAD), 0.325f, 1e-5f));

    /* A one-shot shorter than the fade releases its final mix without emitting markers again. */
    layers[1].mode = EM_ACTION_LAYER_OVERRIDE;
    layers[1].default_clip = 0;
    marker_log_t markers = {0};
    assert(em_action_runtime_init(&rt, &asset, record_marker, &markers) == ESP_OK);
    assert(em_action_advance_us(&rt, 0) == ESP_OK);
    assert(em_action_set_layer_clip(&rt, 1, 2, 100) == ESP_OK);
    assert(em_action_advance_us(&rt, 30000) == ESP_OK);
    assert(approx(em_action_get_channel(&rt, ARM), 0.41f, 1e-5f));
    assert(approx(em_action_get_channel(&rt, HEAD), 0.22f, 1e-5f));
    assert(rt.layers[1].fading_out);
    assert(em_action_advance_us(&rt, 65000) == ESP_OK);
    assert(approx(em_action_get_channel(&rt, ARM), 0.305f, 1e-5f));
    assert(approx(em_action_get_channel(&rt, HEAD), 0.16f, 1e-5f));
    assert(em_action_advance_us(&rt, 100000) == ESP_OK);
    assert(approx(em_action_get_channel(&rt, ARM), 0.2f, 1e-5f));
    assert(approx(em_action_get_channel(&rt, HEAD), 0.1f, 1e-5f));
    assert(markers.count == 2);
    assert(markers.events[0].marker_id == 1 && markers.events[1].marker_id == 2);

    /* Stepping past the end in one advance has the same release curve. */
    assert(em_action_runtime_init(&rt, &asset, NULL, NULL) == ESP_OK);
    assert(em_action_advance_us(&rt, 0) == ESP_OK);
    assert(em_action_set_layer_clip(&rt, 1, 2, 100) == ESP_OK);
    assert(em_action_advance_us(&rt, 65000) == ESP_OK);
    assert(approx(em_action_get_channel(&rt, ARM), 0.305f, 1e-5f));
    assert(approx(em_action_get_channel(&rt, HEAD), 0.16f, 1e-5f));
}

int main(void)
{
    test_validation_and_limits();
    test_layers_bindings_events_and_jitter();
    test_96_channels_and_masks();
    test_sparse_fades_and_interruptions();
    puts("em_action runtime: layers, bindings, retrigger, crossfade, markers, jitter, 96ch OK");
    return 0;
}
