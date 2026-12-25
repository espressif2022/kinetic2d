/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "emote_motion/widget/em_action.h"

#include <math.h>
#include <string.h>

static float clampf(float v, float lo, float hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

static bool finite_range(float min_val, float max_val, float def_val)
{
    return isfinite(min_val) && isfinite(max_val) && isfinite(def_val) &&
           min_val <= max_val;
}

static float sample_track(const em_action_track_t *track, uint32_t pos_ms)
{
    const em_action_key_t *keys = track->keys;
    uint16_t n = track->key_count;
    if (n == 0) {
        return 0.0f;
    }
    if (n == 1 || pos_ms <= keys[0].time_ms) {
        return keys[0].value;
    }
    if (pos_ms >= keys[n - 1].time_ms) {
        return keys[n - 1].value;
    }
    for (uint16_t i = 0; i + 1 < n; i++) {
        uint32_t t0 = keys[i].time_ms;
        uint32_t t1 = keys[i + 1].time_ms;
        if (pos_ms >= t0 && pos_ms <= t1) {
            if (t1 == t0 || track->interp == EM_ACTION_INTERP_HOLD) {
                return keys[i].value;
            }
            float u = (float)(pos_ms - t0) / (float)(t1 - t0);
            if (track->interp == EM_ACTION_INTERP_SMOOTH) {
                u = u * u * (3.0f - 2.0f * u);
            }
            return keys[i].value + (keys[i + 1].value - keys[i].value) * u;
        }
    }
    return keys[n - 1].value;
}

static void emit_markers_range(em_action_runtime_t *rt,
                               uint16_t layer_idx,
                               uint16_t clip_idx,
                               uint32_t action_instance,
                               uint32_t loop_idx,
                               uint32_t from_ms,
                               uint32_t to_ms,
                               bool inclusive_from)
{
    if (!rt->marker_cb) {
        return;
    }
    const em_action_clip_t *clip = &rt->asset->clips[clip_idx];
    for (uint16_t i = 0; i < clip->marker_count; i++) {
        uint32_t mt = clip->markers[i].time_ms;
        bool hit = inclusive_from ? (mt >= from_ms && mt <= to_ms)
                                  : (mt > from_ms && mt <= to_ms);
        if (hit) {
            em_action_marker_event_t ev = {
                .action_instance = action_instance,
                .loop_index = loop_idx,
                .layer_idx = layer_idx,
                .clip_idx = clip_idx,
                .marker_id = clip->markers[i].id,
            };
            rt->marker_cb(&ev, rt->marker_user);
        }
    }
}

static inline uint64_t channel_bit(uint16_t channel)
{
    return UINT64_C(1) << (channel % 64U);
}

static inline bool mask_contains(em_action_channel_mask_t mask, uint16_t channel)
{
    return (mask.words[channel / 64U] & channel_bit(channel)) != 0U;
}

static inline bool mask_any(em_action_channel_mask_t mask)
{
    return (mask.words[0] | mask.words[1]) != 0U;
}

static inline bool layer_contains(const em_action_layer_desc_t *layer, uint16_t channel)
{
    const em_action_channel_mask_t mask = {{layer->channel_mask, layer->channel_mask_hi}};
    return !mask_any(mask) || mask_contains(mask, channel);
}

static void snapshot_layer_fade(em_action_layer_state_t *ls, uint16_t channel_count, uint64_t duration_us)
{
    float from = 1.0f - ls->last_target_weight;
    float to = ls->last_target_weight;
    em_action_channel_mask_t effect_mask = {0};
    for (uint16_t c = 0; c < channel_count; c++) {
        float prev = mask_contains(ls->fade_from_mask, c) ? from : 0.0f;
        float next = mask_contains(ls->last_eval_mask, c) ? to : 0.0f;
        float weight = ls->fade_from_weight[c] * prev + next;
        ls->fade_from[c] = ls->fade_from[c] * prev + ls->last_eval[c] * next;
        ls->fade_from_weight[c] = weight;
        if (weight > 0.0f) {
            effect_mask.words[c / 64U] |= channel_bit(c);
        }
    }
    ls->fade_from_mask = effect_mask;
    ls->last_target_weight = 0.0f;
    ls->fade_elapsed_us = 0;
    ls->fade_duration_us = duration_us;
}

static void start_layer_clip_internal(em_action_runtime_t *rt,
                                      uint16_t layer_idx,
                                      int16_t clip_idx,
                                      uint32_t fade_ms,
                                      bool *just_started_out)
{
    em_action_layer_state_t *ls = &rt->layers[layer_idx];
    if (fade_ms > 0) {
        snapshot_layer_fade(ls, rt->asset->channel_count, (uint64_t)fade_ms * 1000ULL);
    } else {
        ls->fade_elapsed_us = 0;
        ls->fade_duration_us = 0;
    }

    ls->clip_idx = clip_idx;
    ls->coalesced_pending = false;
    if (clip_idx < 0) {
        ls->active = fade_ms > 0 && mask_any(ls->fade_from_mask);
        ls->fading_out = ls->active;
        ls->pending_start_markers = false;
        return;
    }

    ls->active = true;
    ls->fading_out = false;
    ls->pending_start_markers = true;
    ls->elapsed_us = 0;
    ls->action_instance = ++rt->next_instance_id;
    if (just_started_out) {
        just_started_out[layer_idx] = true;
    }
}

esp_err_t em_action_runtime_init(em_action_runtime_t *rt,
                                 const em_action_asset_t *asset,
                                 em_action_marker_cb_t marker_cb,
                                 void *marker_user)
{
    if (!rt || !asset || asset->schema_version != EM_ACTION_SCHEMA_VERSION) {
        return ESP_ERR_INVALID_ARG;
    }
    if (asset->input_count > EM_ACTION_MAX_INPUTS ||
        asset->channel_count > EM_ACTION_MAX_CHANNELS ||
        asset->layer_count > EM_ACTION_MAX_LAYERS) {
        return ESP_ERR_INVALID_SIZE;
    }
    if ((asset->input_count > 0 && !asset->inputs) ||
        (asset->channel_count > 0 && !asset->channels) ||
        (asset->clip_count > 0 && !asset->clips) ||
        (asset->layer_count > 0 && !asset->layers) ||
        (asset->binding_count > 0 && !asset->bindings) ||
        (asset->event_count > 0 && !asset->events)) {
        return ESP_ERR_INVALID_ARG;
    }

    for (uint16_t i = 0; i < asset->input_count; i++) {
        if (!finite_range(asset->inputs[i].min_val,
                          asset->inputs[i].max_val,
                          asset->inputs[i].default_val)) {
            return ESP_ERR_INVALID_ARG;
        }
    }
    for (uint16_t i = 0; i < asset->channel_count; i++) {
        if (!finite_range(asset->channels[i].min_val,
                          asset->channels[i].max_val,
                          asset->channels[i].default_val)) {
            return ESP_ERR_INVALID_ARG;
        }
    }
    for (uint16_t i = 0; i < asset->clip_count; i++) {
        const em_action_clip_t *c = &asset->clips[i];
        if (c->loop && c->duration_ms == 0) {
            return ESP_ERR_INVALID_ARG;
        }
        if (c->track_count > 0 && !c->tracks) {
            return ESP_ERR_INVALID_ARG;
        }
        if (c->marker_count > 0 && !c->markers) {
            return ESP_ERR_INVALID_ARG;
        }
        for (uint16_t t = 0; t < c->track_count; t++) {
            const em_action_track_t *tr = &c->tracks[t];
            if (tr->channel_idx >= asset->channel_count ||
                tr->key_count == 0 || !tr->keys) {
                return ESP_ERR_INVALID_ARG;
            }
            for (uint16_t k = 0; k < tr->key_count; k++) {
                if (!isfinite(tr->keys[k].value)) {
                    return ESP_ERR_INVALID_ARG;
                }
                if (k > 0 && tr->keys[k].time_ms < tr->keys[k - 1].time_ms) {
                    return ESP_ERR_INVALID_ARG;
                }
            }
        }
    }
    for (uint16_t i = 0; i < asset->layer_count; i++) {
        const em_action_layer_desc_t *l = &asset->layers[i];
        if (l->default_clip < -1 || l->default_clip >= (int16_t)asset->clip_count) {
            return ESP_ERR_INVALID_ARG;
        }
        if (!isfinite(l->weight) || l->weight < 0.0f || l->weight > 1.0f) {
            return ESP_ERR_INVALID_ARG;
        }
    }
    for (uint16_t i = 0; i < asset->binding_count; i++) {
        const em_action_binding_t *b = &asset->bindings[i];
        if (b->target_channel >= asset->channel_count) {
            return ESP_ERR_INVALID_ARG;
        }
        if (!isfinite(b->scale) || !isfinite(b->bias)) {
            return ESP_ERR_INVALID_ARG;
        }
        if (b->op == EM_ACTION_OP_LINEAR) {
            if (b->src_a >= asset->input_count ||
                b->layer_idx < 0 || b->layer_idx >= (int16_t)asset->layer_count) {
                return ESP_ERR_INVALID_ARG;
            }
        } else if (b->op == EM_ACTION_OP_EYE_OPEN_PRODUCT) {
            if (b->src_a >= asset->channel_count ||
                b->src_b >= asset->channel_count) {
                return ESP_ERR_INVALID_ARG;
            }
        } else {
            return ESP_ERR_INVALID_ARG;
        }
    }
    for (uint16_t i = 0; i < asset->event_count; i++) {
        const em_action_event_desc_t *e = &asset->events[i];
        if (e->layer_idx >= asset->layer_count || e->clip_idx >= asset->clip_count) {
            return ESP_ERR_INVALID_ARG;
        }
    }

    memset(rt, 0, sizeof(*rt));
    rt->asset = asset;
    rt->marker_cb = marker_cb;
    rt->marker_user = marker_user;

    for (uint16_t i = 0; i < asset->input_count; i++) {
        rt->inputs[i] = clampf(asset->inputs[i].default_val,
                               asset->inputs[i].min_val,
                               asset->inputs[i].max_val);
    }
    for (uint16_t i = 0; i < asset->channel_count; i++) {
        rt->channels[i] = clampf(asset->channels[i].default_val,
                                 asset->channels[i].min_val,
                                 asset->channels[i].max_val);
    }

    /* Stable priority sort ascending. */
    for (uint16_t i = 0; i < asset->layer_count; i++) {
        uint8_t idx = (uint8_t)i;
        uint16_t j = i;
        while (j > 0 && asset->layers[rt->layer_order[j - 1]].priority >
                        asset->layers[idx].priority) {
            rt->layer_order[j] = rt->layer_order[j - 1];
            j--;
        }
        rt->layer_order[j] = idx;
    }

    for (uint16_t i = 0; i < asset->layer_count; i++) {
        rt->layers[i].clip_idx = -1;
        if (asset->layers[i].driver == EM_ACTION_DRIVER_CLIP &&
            asset->layers[i].default_clip >= 0) {
            start_layer_clip_internal(rt, i, asset->layers[i].default_clip, 0, NULL);
        }
    }
    return ESP_OK;
}

esp_err_t em_action_set_input(em_action_runtime_t *rt, uint16_t input_idx, float value)
{
    if (!rt || !rt->asset || input_idx >= rt->asset->input_count || !isfinite(value)) {
        return ESP_ERR_INVALID_ARG;
    }
    const em_action_input_desc_t *in = &rt->asset->inputs[input_idx];
    rt->inputs[input_idx] = clampf(value, in->min_val, in->max_val);
    return ESP_OK;
}

esp_err_t em_action_post_event(em_action_runtime_t *rt, uint16_t event_idx)
{
    if (!rt || !rt->asset || event_idx >= rt->asset->event_count) {
        return ESP_ERR_INVALID_ARG;
    }
    if (rt->eq_count >= EM_ACTION_MAX_EVENTS) {
        rt->stats.dropped_events++;
        return ESP_ERR_NO_MEM;
    }
    uint8_t tail = (uint8_t)((rt->eq_head + rt->eq_count) % EM_ACTION_MAX_EVENTS);
    rt->event_queue[tail] = event_idx;
    rt->eq_count++;
    return ESP_OK;
}

esp_err_t em_action_set_layer_clip(em_action_runtime_t *rt,
                                   uint16_t layer_idx,
                                   int16_t clip_idx,
                                   uint32_t fade_ms)
{
    if (!rt || !rt->asset || layer_idx >= rt->asset->layer_count ||
        clip_idx < -1 || clip_idx >= (int16_t)rt->asset->clip_count) {
        return ESP_ERR_INVALID_ARG;
    }
    start_layer_clip_internal(rt, layer_idx, clip_idx, fade_ms, NULL);
    return ESP_OK;
}

static void apply_layer_value(float *channels,
                              uint16_t ch,
                              em_action_layer_mode_t mode,
                              float weight,
                              float val)
{
    if (mode == EM_ACTION_LAYER_ADD) {
        channels[ch] += val * weight;
    } else {
        channels[ch] = channels[ch] * (1.0f - weight) + val * weight;
    }
}

static bool mix_layer_fade(float *channels, uint16_t channel_count,
                           const em_action_layer_desc_t *layer, const em_action_layer_state_t *ls,
                           const float *target, em_action_channel_mask_t target_mask, float t)
{
    bool touched = false;
    for (uint16_t ch = 0; ch < channel_count; ch++) {
        float from = mask_contains(ls->fade_from_mask, ch) ? 1.0f - t : 0.0f;
        float to = mask_contains(target_mask, ch) ? t : 0.0f;
        float influence = ls->fade_from_weight[ch] * from + to;
        if (influence <= 0.0f) {
            continue;
        }
        // Interpolate the layer's effect, including how much of the live lower
        // layers it covers. Additive layers only contribute the weighted value.
        float value = (ls->fade_from[ch] * from + target[ch] * to) * layer->weight;
        if (layer->mode == EM_ACTION_LAYER_OVERRIDE) {
            channels[ch] *= 1.0f - layer->weight * influence;
        }
        channels[ch] += value;
        touched = true;
    }
    return touched;
}

esp_err_t em_action_advance_us(em_action_runtime_t *rt, int64_t monotonic_now_us)
{
    return em_action_advance_us_holding(rt, monotonic_now_us, 0);
}

esp_err_t em_action_advance_us_holding(em_action_runtime_t *rt, int64_t monotonic_now_us, uint16_t held_layers)
{
    if (!rt || !rt->asset || monotonic_now_us < 0) {
        return ESP_ERR_INVALID_ARG;
    }
    int64_t dt_us = 0;
    if (!rt->has_time) {
        rt->has_time = true;
        rt->last_now_us = monotonic_now_us;
    } else {
        if (monotonic_now_us < rt->last_now_us) {
            return ESP_ERR_INVALID_ARG;
        }
        dt_us = monotonic_now_us - rt->last_now_us;
        rt->last_now_us = monotonic_now_us;
    }
    rt->stats.last_dt_us = dt_us;

    bool just_started[EM_ACTION_MAX_LAYERS] = {0};

    while (rt->eq_count > 0) {
        uint16_t ev_idx = rt->event_queue[rt->eq_head];
        rt->eq_head = (uint8_t)((rt->eq_head + 1U) % EM_ACTION_MAX_EVENTS);
        rt->eq_count--;

        const em_action_event_desc_t *ev = &rt->asset->events[ev_idx];
        em_action_layer_state_t *ls = &rt->layers[ev->layer_idx];
        bool busy = ls->active && !ls->fading_out;

        if (ev->retrigger == EM_ACTION_RETRIGGER_IGNORE_IF_ACTIVE && busy) {
            continue;
        }
        if (ev->retrigger == EM_ACTION_RETRIGGER_COALESCE && busy) {
            ls->coalesced_pending = true;
            continue;
        }
        start_layer_clip_internal(rt, ev->layer_idx, (int16_t)ev->clip_idx,
                                  ev->fade_ms, just_started);
    }

    for (uint16_t c = 0; c < rt->asset->channel_count; c++) {
        rt->channels[c] = rt->asset->channels[c].default_val;
    }

    uint32_t active_layers = 0;

    for (uint16_t oi = 0; oi < rt->asset->layer_count; oi++) {
        uint16_t lidx = rt->layer_order[oi];
        const em_action_layer_desc_t *ld = &rt->asset->layers[lidx];
        em_action_layer_state_t *ls = &rt->layers[lidx];
        float layer_weight = ld->weight;

        if (ld->driver == EM_ACTION_DRIVER_BINDINGS) {
            if (layer_weight <= 0.0f) {
                continue;
            }
            bool touched = false;
            for (uint16_t b = 0; b < rt->asset->binding_count; b++) {
                const em_action_binding_t *bind = &rt->asset->bindings[b];
                if (bind->op != EM_ACTION_OP_LINEAR || bind->layer_idx != (int16_t)lidx) {
                    continue;
                }
                if (!layer_contains(ld, bind->target_channel)) {
                    continue;
                }
                float val = rt->inputs[bind->src_a] * bind->scale + bind->bias;
                apply_layer_value(rt->channels, bind->target_channel, ld->mode, layer_weight, val);
                touched = true;
            }
            if (touched) {
                active_layers++;
            }
            continue;
        }

        if (!ls->active) {
            ls->last_target_weight = 1.0f;
            ls->last_eval_mask = (em_action_channel_mask_t){0};
            continue;
        }

        const em_action_clip_t *clip = ls->clip_idx >= 0 ? &rt->asset->clips[ls->clip_idx] : NULL;
        uint64_t dur_us = clip ? (uint64_t)clip->duration_ms * 1000ULL : 0;
        const bool held = (held_layers & (1U << lidx)) != 0;
        uint64_t adv_us = (held || just_started[lidx]) ? 0ULL : (uint64_t)dt_us;
        uint64_t prev_us = ls->elapsed_us;
        ls->elapsed_us += adv_us;

        /* Marker traversal across true elapsed monotonic interval. */
        if (clip && clip->marker_count > 0 && clip->duration_ms > 0) {
            bool start_incl = ls->pending_start_markers;
            ls->pending_start_markers = false;
            if (adv_us == 0) {
                if (start_incl) {
                    emit_markers_range(rt, lidx, (uint16_t)ls->clip_idx,
                                       ls->action_instance, 0, 0, 0, true);
                }
            } else {
                if (clip->loop) {
                    uint32_t prev_loop = (uint32_t)(prev_us / dur_us);
                    uint32_t new_loop = (uint32_t)(ls->elapsed_us / dur_us);
                    uint32_t prev_ms = (uint32_t)((prev_us % dur_us) / 1000ULL);
                    uint32_t new_ms = (uint32_t)((ls->elapsed_us % dur_us) / 1000ULL);
                    if (new_loop == prev_loop) {
                        emit_markers_range(rt, lidx, (uint16_t)ls->clip_idx,
                                           ls->action_instance, prev_loop,
                                           prev_ms, new_ms, start_incl);
                    } else {
                        emit_markers_range(rt, lidx, (uint16_t)ls->clip_idx,
                                           ls->action_instance, prev_loop,
                                           prev_ms, clip->duration_ms, start_incl);
                        for (uint32_t lp = prev_loop + 1; lp < new_loop; lp++) {
                            emit_markers_range(rt, lidx, (uint16_t)ls->clip_idx,
                                               ls->action_instance, lp,
                                               0, clip->duration_ms, true);
                        }
                        emit_markers_range(rt, lidx, (uint16_t)ls->clip_idx,
                                           ls->action_instance, new_loop,
                                           0, new_ms, true);
                    }
                } else {
                    uint32_t prev_ms = (uint32_t)(prev_us >= dur_us ? clip->duration_ms : prev_us / 1000ULL);
                    uint32_t new_ms = (uint32_t)(ls->elapsed_us >= dur_us ? clip->duration_ms : ls->elapsed_us / 1000ULL);
                    emit_markers_range(rt, lidx, (uint16_t)ls->clip_idx,
                                       ls->action_instance, 0,
                                       prev_ms, new_ms, start_incl);
                }
            }
        } else {
            ls->pending_start_markers = false;
        }

        if (clip && !clip->loop && ls->elapsed_us >= dur_us && ls->coalesced_pending) {
            uint64_t overshoot = ls->elapsed_us - dur_us;
            ls->coalesced_pending = false;
            ls->action_instance = ++rt->next_instance_id;
            ls->elapsed_us = dur_us > 0 ? (overshoot % dur_us) : 0;
            if (clip->marker_count > 0 && clip->duration_ms > 0) {
                uint32_t restart_ms = (uint32_t)(ls->elapsed_us / 1000ULL);
                emit_markers_range(rt, lidx, (uint16_t)ls->clip_idx,
                                   ls->action_instance, 0,
                                   0, restart_ms, true);
            }
        }

        uint32_t pos_ms = 0;
        if (dur_us > 0) {
            if (clip->loop) {
                pos_ms = (uint32_t)((ls->elapsed_us % dur_us) / 1000ULL);
            } else {
                pos_ms = ls->elapsed_us >= dur_us ? clip->duration_ms
                                                  : (uint32_t)(ls->elapsed_us / 1000ULL);
            }
        }

        float eval_vals[EM_ACTION_MAX_CHANNELS] = {0};
        em_action_channel_mask_t eval_mask = {0};

        uint16_t track_count = clip ? clip->track_count : 0;
        for (uint16_t t = 0; t < track_count; t++) {
            const em_action_track_t *tr = &clip->tracks[t];
            uint16_t ch = tr->channel_idx;
            if (!layer_contains(ld, ch)) {
                continue;
            }
            eval_vals[ch] = sample_track(tr, pos_ms);
            eval_mask.words[ch / 64U] |= channel_bit(ch);
        }

        bool finished = clip && !clip->loop && ls->elapsed_us >= dur_us;
        uint64_t fade_dt = adv_us;
        if (finished && ls->fade_duration_us > 0) {
            uint64_t after_clip_us = ls->elapsed_us - dur_us;
            uint64_t fade_at_clip_end = ls->fade_elapsed_us + adv_us - after_clip_us;
            if (fade_at_clip_end < ls->fade_duration_us) {
                // Freeze the effect at the exact end of the one-shot. A frame
                // that lands later has already consumed part of the release.
                memcpy(ls->last_eval, eval_vals, sizeof(eval_vals));
                ls->last_eval_mask = eval_mask;
                ls->last_target_weight = (float)fade_at_clip_end / (float)ls->fade_duration_us;
                snapshot_layer_fade(ls, rt->asset->channel_count, ls->fade_duration_us - fade_at_clip_end);
                ls->clip_idx = -1;
                ls->fading_out = true;
                clip = NULL;
                eval_mask = (em_action_channel_mask_t){0};
                fade_dt = after_clip_us;
            }
        }

        float fade_t = 1.0f;
        if (ls->fade_duration_us > 0) {
            ls->fade_elapsed_us += fade_dt;
            if (ls->fade_elapsed_us >= ls->fade_duration_us) {
                ls->fade_duration_us = 0;
            } else {
                fade_t = (float)ls->fade_elapsed_us / (float)ls->fade_duration_us;
            }
        }

        if (layer_weight > 0.0f) {
            if (fade_t < 1.0f) {
                active_layers += mix_layer_fade(rt->channels, rt->asset->channel_count, ld, ls,
                                               eval_vals, eval_mask, fade_t);
            } else if (mask_any(eval_mask)) {
                active_layers++;
                for (uint16_t ch = 0; ch < rt->asset->channel_count; ch++) {
                    if (mask_contains(eval_mask, ch)) {
                        apply_layer_value(rt->channels, ch, ld->mode, layer_weight, eval_vals[ch]);
                    }
                }
            }
        }

        memcpy(ls->last_eval, eval_vals, sizeof(eval_vals));
        ls->last_eval_mask = eval_mask;
        ls->last_target_weight = fade_t;

        if ((!clip || finished) && ls->fade_duration_us == 0) {
            ls->active = false;
            ls->fading_out = false;
        }
    }

    for (uint16_t b = 0; b < rt->asset->binding_count; b++) {
        const em_action_binding_t *bind = &rt->asset->bindings[b];
        if (bind->op != EM_ACTION_OP_EYE_OPEN_PRODUCT) {
            continue;
        }
        const em_action_channel_desc_t *ch = &rt->asset->channels[bind->target_channel];
        float base_open = rt->channels[bind->src_a];
        float close = rt->channels[bind->src_b];
        rt->channels[bind->target_channel] = clampf(base_open * (1.0f - close),
                                                    ch->min_val, ch->max_val);
    }

    for (uint16_t c = 0; c < rt->asset->channel_count; c++) {
        const em_action_channel_desc_t *ch = &rt->asset->channels[c];
        rt->channels[c] = clampf(rt->channels[c], ch->min_val, ch->max_val);
    }

    rt->stats.active_layers = active_layers;
    rt->stats.eval_count++;
    return ESP_OK;
}

float em_action_get_channel(const em_action_runtime_t *rt, uint16_t channel_idx)
{
    if (!rt || !rt->asset || channel_idx >= rt->asset->channel_count) {
        return 0.0f;
    }
    return rt->channels[channel_idx];
}

void em_action_get_stats(const em_action_runtime_t *rt, em_action_stats_t *out_stats)
{
    if (!rt || !out_stats) {
        return;
    }
    *out_stats = rt->stats;
}
