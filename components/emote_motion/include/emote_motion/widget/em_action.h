/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define EM_ACTION_SCHEMA_VERSION 1U
#define EM_ACTION_MAX_INPUTS     16U
#define EM_ACTION_MAX_CHANNELS   96U
#define EM_ACTION_MAX_LAYERS     16U
#define EM_ACTION_MAX_EVENTS     16U

typedef enum {
    EM_ACTION_INTERP_HOLD = 0,
    EM_ACTION_INTERP_LINEAR = 1,
    EM_ACTION_INTERP_SMOOTH = 2,
} em_action_interp_t;

typedef enum {
    EM_ACTION_LAYER_OVERRIDE = 0,
    EM_ACTION_LAYER_ADD = 1,
} em_action_layer_mode_t;

typedef enum {
    EM_ACTION_DRIVER_CLIP = 0,
    EM_ACTION_DRIVER_BINDINGS = 1,
} em_action_driver_t;

typedef enum {
    EM_ACTION_OP_LINEAR = 0,           /* target = input[src_a] * scale + bias (applied via layer mode) */
    EM_ACTION_OP_EYE_OPEN_PRODUCT = 1, /* target = clamp(ch[src_a] * (1 - ch[src_b]), min, max) */
} em_action_op_t;

typedef enum {
    EM_ACTION_RETRIGGER_RESTART = 0,
    EM_ACTION_RETRIGGER_IGNORE_IF_ACTIVE = 1,
    EM_ACTION_RETRIGGER_COALESCE = 2,
} em_action_retrigger_t;

typedef struct {
    const char *id;
    float min_val;
    float max_val;
    float default_val;
} em_action_input_desc_t;

typedef struct {
    const char *id;
    float min_val;
    float max_val;
    float default_val;
} em_action_channel_desc_t;

typedef struct {
    uint32_t time_ms;
    float value;
} em_action_key_t;

typedef struct {
    uint16_t channel_idx;
    em_action_interp_t interp;
    const em_action_key_t *keys;
    uint16_t key_count;
} em_action_track_t;

typedef struct {
    uint32_t time_ms;
    uint16_t id;
} em_action_marker_t;

typedef struct {
    const char *id;
    uint32_t duration_ms;
    bool loop;
    const em_action_track_t *tracks;
    uint16_t track_count;
    const em_action_marker_t *markers;
    uint16_t marker_count;
} em_action_clip_t;

typedef struct {
    const char *id;
    uint8_t priority;
    em_action_layer_mode_t mode;
    em_action_driver_t driver;
    int16_t default_clip; /* -1 for none */
    uint64_t channel_mask;
    float weight;         /* 0..1; 0 defaults to 1.0 when zero-init? No: explicit 1.0f */
    uint32_t channel_mask_hi; /* Channels 64–95. Both masks zero allow every channel. */
} em_action_layer_desc_t;

typedef struct {
    em_action_op_t op;
    uint16_t src_a;
    uint16_t src_b;
    uint16_t target_channel;
    int16_t layer_idx; /* >= 0 for DRIVER_BINDINGS layer; -1 for post-layer pass */
    float scale;
    float bias;
} em_action_binding_t;

typedef struct {
    const char *id;
    uint16_t layer_idx;
    uint16_t clip_idx;
    uint32_t fade_ms;
    em_action_retrigger_t retrigger;
} em_action_event_desc_t;

typedef struct {
    uint32_t schema_version;
    uint16_t viewbox_w;
    uint16_t viewbox_h;
    const em_action_input_desc_t *inputs;
    uint16_t input_count;
    const em_action_channel_desc_t *channels;
    uint16_t channel_count;
    const em_action_clip_t *clips;
    uint16_t clip_count;
    const em_action_layer_desc_t *layers;
    uint16_t layer_count;
    const em_action_binding_t *bindings;
    uint16_t binding_count;
    const em_action_event_desc_t *events;
    uint16_t event_count;
} em_action_asset_t;

typedef struct {
    uint32_t action_instance;
    uint32_t loop_index;
    uint16_t layer_idx;
    uint16_t clip_idx;
    uint16_t marker_id;
} em_action_marker_event_t;

typedef void (*em_action_marker_cb_t)(const em_action_marker_event_t *event, void *user_ctx);

typedef struct {
    uint32_t eval_count;
    uint32_t dropped_events;
    uint32_t active_layers;
    int64_t last_dt_us;
} em_action_stats_t;

typedef struct {
    uint64_t words[2];
} em_action_channel_mask_t;

typedef struct {
    int16_t clip_idx;
    bool active;
    bool fading_out;
    bool coalesced_pending;
    bool pending_start_markers;
    uint32_t action_instance;
    uint64_t elapsed_us;
    uint64_t fade_elapsed_us;
    uint64_t fade_duration_us;
    /* Premultiplied values and per-channel influence at the start of the fade. */
    float fade_from[EM_ACTION_MAX_CHANNELS];
    float fade_from_weight[EM_ACTION_MAX_CHANNELS];
    em_action_channel_mask_t fade_from_mask;
    /* Raw target samples and blend fraction from the last published pose. */
    float last_eval[EM_ACTION_MAX_CHANNELS];
    em_action_channel_mask_t last_eval_mask;
    float last_target_weight;
} em_action_layer_state_t;

typedef struct {
    const em_action_asset_t *asset;
    em_action_marker_cb_t marker_cb;
    void *marker_user;
    bool has_time;
    int64_t last_now_us;
    uint32_t next_instance_id;
    float inputs[EM_ACTION_MAX_INPUTS];
    float channels[EM_ACTION_MAX_CHANNELS];
    uint8_t layer_order[EM_ACTION_MAX_LAYERS];
    em_action_layer_state_t layers[EM_ACTION_MAX_LAYERS];
    uint16_t event_queue[EM_ACTION_MAX_EVENTS];
    uint8_t eq_head;
    uint8_t eq_count;
    em_action_stats_t stats;
} em_action_runtime_t;

esp_err_t em_action_runtime_init(em_action_runtime_t *rt,
                                 const em_action_asset_t *asset,
                                 em_action_marker_cb_t marker_cb,
                                 void *marker_user);

esp_err_t em_action_set_input(em_action_runtime_t *rt, uint16_t input_idx, float value);
esp_err_t em_action_post_event(em_action_runtime_t *rt, uint16_t event_idx);
/* A nonzero fade uses the layer's last evaluated influence on each channel.
 * A clip index of -1 releases that pose without advancing its clip or markers. */
esp_err_t em_action_set_layer_clip(em_action_runtime_t *rt,
                                   uint16_t layer_idx,
                                   int16_t clip_idx,
                                   uint32_t fade_ms);
esp_err_t em_action_advance_us(em_action_runtime_t *rt, int64_t monotonic_now_us);
/* Bit i freezes clip time, markers and fades on layer i. Other layers,
 * input bindings and simulation clocks continue to advance. */
esp_err_t em_action_advance_us_holding(em_action_runtime_t *rt, int64_t monotonic_now_us, uint16_t held_layers);
float em_action_get_channel(const em_action_runtime_t *rt, uint16_t channel_idx);
void em_action_get_stats(const em_action_runtime_t *rt, em_action_stats_t *out_stats);

#ifdef __cplusplus
}
#endif
