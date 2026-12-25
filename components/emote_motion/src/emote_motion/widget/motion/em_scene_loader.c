/* SPDX-License-Identifier: Apache-2.0 */

#include "emote_motion/widget/em_scene_loader.h"
#include "em_scene_ems1_priv.h"
#include "puff/em_puff.h"

#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"

#ifdef ESP_PLATFORM
#include "esp_rom_crc.h"
#endif

_Static_assert(sizeof(em_scene_point_t) == 8 &&
               offsetof(em_scene_point_t, x) == 0 &&
               offsetof(em_scene_point_t, y) == 4,
               "em_scene_point_t must match EMS1 point wire layout");
_Static_assert(sizeof(em_action_key_t) == 8 &&
               offsetof(em_action_key_t, time_ms) == 0 &&
               offsetof(em_action_key_t, value) == 4,
               "em_action_key_t must match EMS1 key wire layout");
_Static_assert(sizeof(em_action_marker_t) == 8 &&
               offsetof(em_action_marker_t, time_ms) == 0 &&
               offsetof(em_action_marker_t, id) == 4,
               "em_action_marker_t must match EMS1 marker wire layout");

static inline uint16_t rd_u16(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static inline int16_t rd_i16(const uint8_t *p)
{
    return (int16_t)rd_u16(p);
}

static inline uint32_t rd_u32(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static inline uint64_t rd_u64(const uint8_t *p)
{
    return (uint64_t)rd_u32(p) | ((uint64_t)rd_u32(p + 4) << 32);
}

static inline float rd_f32(const uint8_t *p)
{
    uint32_t u = rd_u32(p);
    float f = 0.0f;
    memcpy(&f, &u, sizeof(f));
    return f;
}

static uint32_t ems1_crc32(const uint8_t *data, size_t len)
{
#if defined(ESP_PLATFORM) && SIZE_MAX <= UINT32_MAX
    return esp_rom_crc32_le(0, data, (uint32_t)len);
#else
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (int b = 0; b < 8; ++b) {
            crc = (crc & 1u) ? ((crc >> 1) ^ 0xEDB88320u) : (crc >> 1);
        }
    }
    return ~crc;
#endif
}

static bool ems1_inflate_zlib(const uint8_t *src, size_t src_size, uint8_t *dst, size_t dst_size)
{
    if (!src || !dst || src_size < 6 || src_size > ULONG_MAX || dst_size > ULONG_MAX) {
        return false;
    }
    if ((src[0] & 15U) != 8U || (src[0] >> 4) > 7U || (src[1] & 32U) != 0U ||
        (((unsigned)src[0] << 8) + (unsigned)src[1]) % 31U != 0U) {
        return false;
    }
    unsigned long in = (unsigned long)src_size - 6UL;
    unsigned long out = (unsigned long)dst_size;
    if (em_puff(dst, &out, src + 2, &in) != 0 || out != dst_size || in != src_size - 6UL) {
        return false;
    }
    enum { ADLER_MOD = 65521U, ADLER_CHUNK = 5552U };
    uint32_t a = 1U;
    uint32_t b = 0U;
    size_t rem = dst_size;
    const uint8_t *cur = dst;
    while (rem > 0U) {
        size_t chunk = rem < ADLER_CHUNK ? rem : ADLER_CHUNK;
        for (size_t i = 0; i < chunk; ++i) {
            a += cur[i];
            b += a;
        }
        a %= ADLER_MOD;
        b %= ADLER_MOD;
        cur += chunk;
        rem -= chunk;
    }
    const uint8_t *sum = src + src_size - 4;
    return (b >> 8) == sum[0] && (b & 255U) == sum[1] &&
           (a >> 8) == sum[2] && (a & 255U) == sum[3];
}

static bool span_in_bounds(size_t off, size_t len, size_t total)
{
    return off <= total && len <= total - off;
}

static bool array_in_bounds(size_t off, size_t count, size_t elem_size, size_t total)
{
    if (count > SIZE_MAX / elem_size) {
        return false;
    }
    return span_in_bounds(off, count * elem_size, total);
}

typedef struct {
    uint16_t width;
    uint16_t height;
    uint8_t color_format;
    uint8_t codec;
    uint32_t payload_off;
    uint32_t comp_size;
    uint32_t raw_size;
    uint8_t *psram_buf;
    em_image_dsc_t img_dsc;
    uint64_t last_used_seq;
    bool staged;
    bool staged_decode;
} ems1_tex_slot_t;

typedef struct {
    float angle_deg;
    uint32_t view_off;
    uint32_t view_size;
    const char *skin;
} ems1_view_entry_t;

typedef struct {
    em_scene_asset_t asset;
    uint32_t *palette_owned;
    em_scene_point_t *rest_points_owned;
    em_scene_point_t *morph_deltas_owned;
    em_motion_resource_t *resources;
    em_scene_part_t *parts;
    em_scene_node_t *nodes;
    em_scene_deformer_t *deformers;
    em_scene_filter_t *filters;
    em_scene_node_binding_t *node_bindings;
    em_scene_spring_t *springs;
    em_scene_chain_t *chains;
    em_scene_ik_binding_t *ik_bindings;
    em_scene_anchor_blend_t *anchor_blends;
    em_scene_face_t *face;
    em_scene_presentation_t *presentation;
    em_scene_order_rule_t *pres_order;
    em_scene_variant_t *pres_variants;
    em_scene_outfit_t *pres_outfits;
    em_scene_attachment_t *pres_attachments;
    uint32_t metadata_bytes;
} ems1_view_storage_t;

struct em_scene_bundle {
    const uint8_t *blob;
    size_t blob_size;
    bool zero_copy_xip;

    const char *strings;
    uint32_t strings_size;

    uint32_t texture_count;
    const uint8_t *tex_data;
    uint32_t tex_data_size;
    ems1_tex_slot_t *textures;
    uint32_t total_raw_tex_bytes;
    uint32_t decoded_tex_bytes;
    uint32_t decoded_tex_count;
    size_t cache_budget_bytes;
    uint64_t use_seq;

    uint32_t view_count;
    ems1_view_entry_t *views;
    uint32_t active_view_idx;
    uint32_t staged_view_idx;
    unsigned active_slot;
    bool has_active_view;
    bool has_staged_view;
    ems1_view_storage_t view_slots[2];

    /* Shared em_action_asset_t storage */
    em_action_asset_t actions;
    em_action_input_desc_t *act_inputs;
    em_action_channel_desc_t *act_channels;
    em_action_clip_t *act_clips;
    em_action_track_t *act_tracks;
    em_action_marker_t *act_markers_owned;
    em_action_key_t *act_keys_owned;
    em_action_layer_desc_t *act_layers;
    em_action_binding_t *act_bindings;
    em_action_event_desc_t *act_events;
    uint32_t shared_metadata_bytes;
};

static bool resolve_str(const em_scene_bundle_t *b, uint32_t str_off, bool allow_null, const char **out)
{
    if (str_off == EMS1_STR_NONE) {
        if (!allow_null) {
            return false;
        }
        *out = NULL;
        return true;
    }
    if (str_off >= b->strings_size) {
        return false;
    }
    *out = b->strings + str_off;
    return true;
}

static void free_view_storage(ems1_view_storage_t *vs)
{
    if (!vs) {
        return;
    }
    free(vs->palette_owned);
    free(vs->rest_points_owned);
    free(vs->morph_deltas_owned);
    free(vs->resources);
    free(vs->parts);
    free(vs->nodes);
    free(vs->deformers);
    free(vs->filters);
    free(vs->node_bindings);
    free(vs->springs);
    free(vs->chains);
    free(vs->ik_bindings);
    free(vs->anchor_blends);
    free(vs->face);
    free(vs->presentation);
    free(vs->pres_order);
    free(vs->pres_variants);
    free(vs->pres_outfits);
    free(vs->pres_attachments);
    memset(vs, 0, sizeof(*vs));
}

static bool parse_actions_section(em_scene_bundle_t *b, uint32_t off, uint32_t size)
{
    if (size < EMS1_ACTION_HDR_SIZE || !span_in_bounds(off, size, b->blob_size)) {
        return false;
    }
    const uint8_t *sec = b->blob + off;
    uint32_t schema_ver = rd_u32(sec + 0);
    const bool wide_mask = schema_ver == EMS1_ACTION_WIDE_MASK_VERSION;
    if (schema_ver != EM_ACTION_SCHEMA_VERSION && !wide_mask) {
        return false;
    }
    const size_t layer_size = wide_mask ? EMS1_ACTION_LAYER_V2_SIZE : EMS1_ACTION_LAYER_SIZE;
    uint16_t vb_w = rd_u16(sec + 4);
    uint16_t vb_h = rd_u16(sec + 6);
    uint16_t input_count = rd_u16(sec + 8);
    uint16_t channel_count = rd_u16(sec + 10);
    uint16_t clip_count = rd_u16(sec + 12);
    uint16_t layer_count = rd_u16(sec + 14);
    uint16_t binding_count = rd_u16(sec + 16);
    uint16_t event_count = rd_u16(sec + 18);
    if (input_count > EM_ACTION_MAX_INPUTS ||
        channel_count > (wide_mask ? EM_ACTION_MAX_CHANNELS : 64U) ||
        layer_count > EM_ACTION_MAX_LAYERS) {
        return false;
    }
    uint32_t track_total = rd_u32(sec + 20);
    uint32_t marker_total = rd_u32(sec + 24);
    uint32_t key_total = rd_u32(sec + 28);

    uint32_t inputs_off = rd_u32(sec + 32);
    uint32_t channels_off = rd_u32(sec + 36);
    uint32_t clips_off = rd_u32(sec + 40);
    uint32_t tracks_off = rd_u32(sec + 44);
    uint32_t markers_off = rd_u32(sec + 48);
    uint32_t keys_off = rd_u32(sec + 52);
    uint32_t layers_off = rd_u32(sec + 56);
    uint32_t bindings_off = rd_u32(sec + 60);
    uint32_t events_off = rd_u32(sec + 64);

    if (!array_in_bounds(inputs_off, input_count, EMS1_ACTION_INPUT_SIZE, size) ||
        !array_in_bounds(channels_off, channel_count, EMS1_ACTION_CHANNEL_SIZE, size) ||
        !array_in_bounds(clips_off, clip_count, EMS1_ACTION_CLIP_SIZE, size) ||
        !array_in_bounds(tracks_off, track_total, EMS1_ACTION_TRACK_SIZE, size) ||
        !array_in_bounds(markers_off, marker_total, EMS1_ACTION_MARKER_SIZE, size) ||
        !array_in_bounds(keys_off, key_total, EMS1_ACTION_KEY_SIZE, size) ||
        !array_in_bounds(layers_off, layer_count, layer_size, size) ||
        !array_in_bounds(bindings_off, binding_count, EMS1_ACTION_BINDING_SIZE, size) ||
        !array_in_bounds(events_off, event_count, EMS1_ACTION_EVENT_SIZE, size)) {
        return false;
    }

    if (((off + keys_off) & 3U) != 0U || ((off + markers_off) & 3U) != 0U) {
        return false;
    }

    b->act_inputs = input_count ? calloc(input_count, sizeof(*b->act_inputs)) : NULL;
    b->act_channels = channel_count ? calloc(channel_count, sizeof(*b->act_channels)) : NULL;
    b->act_clips = clip_count ? calloc(clip_count, sizeof(*b->act_clips)) : NULL;
    b->act_tracks = track_total ? calloc(track_total, sizeof(*b->act_tracks)) : NULL;
    b->act_layers = layer_count ? calloc(layer_count, sizeof(*b->act_layers)) : NULL;
    b->act_bindings = binding_count ? calloc(binding_count, sizeof(*b->act_bindings)) : NULL;
    b->act_events = event_count ? calloc(event_count, sizeof(*b->act_events)) : NULL;

    if ((input_count && !b->act_inputs) ||
        (channel_count && !b->act_channels) ||
        (clip_count && !b->act_clips) ||
        (track_total && !b->act_tracks) ||
        (layer_count && !b->act_layers) ||
        (binding_count && !b->act_bindings) ||
        (event_count && !b->act_events)) {
        return false;
    }

    const em_action_key_t *keys_ptr = NULL;
    if (key_total > 0U) {
        if (b->zero_copy_xip) {
            keys_ptr = (const em_action_key_t *)(const void *)(sec + keys_off);
        } else {
            b->act_keys_owned = calloc(key_total, sizeof(*b->act_keys_owned));
            if (!b->act_keys_owned) {
                return false;
            }
            for (uint32_t i = 0; i < key_total; ++i) {
                const uint8_t *kp = sec + keys_off + (size_t)i * EMS1_ACTION_KEY_SIZE;
                b->act_keys_owned[i].time_ms = rd_u32(kp + 0);
                b->act_keys_owned[i].value = rd_f32(kp + 4);
            }
            keys_ptr = b->act_keys_owned;
            b->shared_metadata_bytes += key_total * (uint32_t)sizeof(em_action_key_t);
        }
    }

    const em_action_marker_t *markers_ptr = NULL;
    if (marker_total > 0U) {
        if (b->zero_copy_xip) {
            markers_ptr = (const em_action_marker_t *)(const void *)(sec + markers_off);
        } else {
            b->act_markers_owned = calloc(marker_total, sizeof(*b->act_markers_owned));
            if (!b->act_markers_owned) {
                return false;
            }
            for (uint32_t i = 0; i < marker_total; ++i) {
                const uint8_t *mp = sec + markers_off + (size_t)i * EMS1_ACTION_MARKER_SIZE;
                b->act_markers_owned[i].time_ms = rd_u32(mp + 0);
                b->act_markers_owned[i].id = rd_u16(mp + 4);
            }
            markers_ptr = b->act_markers_owned;
            b->shared_metadata_bytes += marker_total * (uint32_t)sizeof(em_action_marker_t);
        }
    }

    for (uint16_t i = 0; i < input_count; ++i) {
        const uint8_t *p = sec + inputs_off + (size_t)i * EMS1_ACTION_INPUT_SIZE;
        if (!resolve_str(b, rd_u32(p + 0), false, &b->act_inputs[i].id)) {
            return false;
        }
        b->act_inputs[i].min_val = rd_f32(p + 4);
        b->act_inputs[i].max_val = rd_f32(p + 8);
        b->act_inputs[i].default_val = rd_f32(p + 12);
    }

    for (uint16_t i = 0; i < channel_count; ++i) {
        const uint8_t *p = sec + channels_off + (size_t)i * EMS1_ACTION_CHANNEL_SIZE;
        if (!resolve_str(b, rd_u32(p + 0), false, &b->act_channels[i].id)) {
            return false;
        }
        b->act_channels[i].min_val = rd_f32(p + 4);
        b->act_channels[i].max_val = rd_f32(p + 8);
        b->act_channels[i].default_val = rd_f32(p + 12);
    }

    for (uint32_t i = 0; i < track_total; ++i) {
        const uint8_t *p = sec + tracks_off + (size_t)i * EMS1_ACTION_TRACK_SIZE;
        uint16_t ch = rd_u16(p + 0);
        uint8_t interp = p[2];
        uint32_t koff = rd_u32(p + 4);
        uint32_t kcnt = rd_u32(p + 8);
        if (ch >= channel_count || interp > EM_ACTION_INTERP_SMOOTH ||
            kcnt > UINT16_MAX || !span_in_bounds(koff, kcnt, key_total)) {
            return false;
        }
        b->act_tracks[i].channel_idx = ch;
        b->act_tracks[i].interp = (em_action_interp_t)interp;
        b->act_tracks[i].keys = kcnt ? (keys_ptr + koff) : NULL;
        b->act_tracks[i].key_count = (uint16_t)kcnt;
    }

    for (uint16_t i = 0; i < clip_count; ++i) {
        const uint8_t *p = sec + clips_off + (size_t)i * EMS1_ACTION_CLIP_SIZE;
        if (!resolve_str(b, rd_u32(p + 0), false, &b->act_clips[i].id)) {
            return false;
        }
        b->act_clips[i].duration_ms = rd_u32(p + 4);
        b->act_clips[i].loop = p[8] != 0U;
        uint32_t toff = rd_u32(p + 12);
        uint16_t tcnt = rd_u16(p + 16);
        uint16_t mcnt = rd_u16(p + 18);
        uint32_t moff = rd_u32(p + 20);
        if (!span_in_bounds(toff, tcnt, track_total) ||
            !span_in_bounds(moff, mcnt, marker_total)) {
            return false;
        }
        b->act_clips[i].tracks = tcnt ? (b->act_tracks + toff) : NULL;
        b->act_clips[i].track_count = tcnt;
        b->act_clips[i].markers = mcnt ? (markers_ptr + moff) : NULL;
        b->act_clips[i].marker_count = mcnt;
    }

    for (uint16_t i = 0; i < layer_count; ++i) {
        const uint8_t *p = sec + layers_off + (size_t)i * layer_size;
        if (!resolve_str(b, rd_u32(p + 0), false, &b->act_layers[i].id)) {
            return false;
        }
        uint8_t mode = p[5];
        uint8_t driver = p[6];
        int16_t def_clip = rd_i16(p + 8);
        if (mode > EM_ACTION_LAYER_ADD || driver > EM_ACTION_DRIVER_BINDINGS ||
            def_clip < -1 || def_clip >= (int16_t)clip_count) {
            return false;
        }
        b->act_layers[i].priority = p[4];
        b->act_layers[i].mode = (em_action_layer_mode_t)mode;
        b->act_layers[i].driver = (em_action_driver_t)driver;
        b->act_layers[i].default_clip = def_clip;
        b->act_layers[i].weight = rd_f32(p + 12);
        b->act_layers[i].channel_mask = rd_u64(p + 16);
        b->act_layers[i].channel_mask_hi = wide_mask ? rd_u32(p + 24) : 0U;
    }

    for (uint16_t i = 0; i < binding_count; ++i) {
        const uint8_t *p = sec + bindings_off + (size_t)i * EMS1_ACTION_BINDING_SIZE;
        uint8_t op = p[0];
        if (op > EM_ACTION_OP_EYE_OPEN_PRODUCT) {
            return false;
        }
        b->act_bindings[i].op = (em_action_op_t)op;
        b->act_bindings[i].src_a = rd_u16(p + 2);
        b->act_bindings[i].src_b = rd_u16(p + 4);
        b->act_bindings[i].target_channel = rd_u16(p + 6);
        b->act_bindings[i].layer_idx = rd_i16(p + 8);
        b->act_bindings[i].scale = rd_f32(p + 12);
        b->act_bindings[i].bias = rd_f32(p + 16);
    }

    for (uint16_t i = 0; i < event_count; ++i) {
        const uint8_t *p = sec + events_off + (size_t)i * EMS1_ACTION_EVENT_SIZE;
        if (!resolve_str(b, rd_u32(p + 0), false, &b->act_events[i].id)) {
            return false;
        }
        uint16_t li = rd_u16(p + 4);
        uint16_t ci = rd_u16(p + 6);
        uint8_t ret = p[12];
        if (li >= layer_count || ci >= clip_count || ret > EM_ACTION_RETRIGGER_COALESCE) {
            return false;
        }
        b->act_events[i].layer_idx = li;
        b->act_events[i].clip_idx = ci;
        b->act_events[i].fade_ms = rd_u32(p + 8);
        b->act_events[i].retrigger = (em_action_retrigger_t)ret;
    }

    b->actions = (em_action_asset_t){
        .schema_version = EM_ACTION_SCHEMA_VERSION,
        .viewbox_w = vb_w,
        .viewbox_h = vb_h,
        .inputs = b->act_inputs,
        .input_count = input_count,
        .channels = b->act_channels,
        .channel_count = channel_count,
        .clips = b->act_clips,
        .clip_count = clip_count,
        .layers = b->act_layers,
        .layer_count = layer_count,
        .bindings = b->act_bindings,
        .binding_count = binding_count,
        .events = b->act_events,
        .event_count = event_count,
    };

    b->shared_metadata_bytes +=
        (uint32_t)input_count * (uint32_t)sizeof(em_action_input_desc_t) +
        (uint32_t)channel_count * (uint32_t)sizeof(em_action_channel_desc_t) +
        (uint32_t)clip_count * (uint32_t)sizeof(em_action_clip_t) +
        (uint32_t)track_total * (uint32_t)sizeof(em_action_track_t) +
        (uint32_t)layer_count * (uint32_t)sizeof(em_action_layer_desc_t) +
        (uint32_t)binding_count * (uint32_t)sizeof(em_action_binding_t) +
        (uint32_t)event_count * (uint32_t)sizeof(em_action_event_desc_t);
    return true;
}

esp_err_t em_scene_bundle_open(const void *data, size_t size, em_scene_bundle_t **out_bundle)
{
    if (!data || !out_bundle || size < EMS1_HEADER_SIZE) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_bundle = NULL;
    const uint8_t *blob = (const uint8_t *)data;

    if (rd_u32(blob + 0) != EMS1_MAGIC) {
        return ESP_ERR_INVALID_ARG;
    }
    if (rd_u16(blob + 4) != EMS1_VERSION || rd_u16(blob + 6) != 0U ||
        rd_u32(blob + 8) != EMS1_HEADER_SIZE) {
        return ESP_ERR_INVALID_ARG;
    }
    uint32_t total_size = rd_u32(blob + 12);
    if (total_size < EMS1_HEADER_SIZE || (size_t)total_size != size) {
        return ESP_ERR_INVALID_SIZE;
    }
    uint32_t expected_crc = rd_u32(blob + 16);
    if (ems1_crc32(blob + 20, size - 20U) != expected_crc) {
        return ESP_ERR_INVALID_CRC;
    }

    uint32_t view_count = rd_u32(blob + 20);
    uint32_t views_off = rd_u32(blob + 24);
    uint32_t strings_off = rd_u32(blob + 28);
    uint32_t strings_size = rd_u32(blob + 32);
    uint32_t textures_off = rd_u32(blob + 36);
    uint32_t texture_count = rd_u32(blob + 40);
    uint32_t tex_data_off = rd_u32(blob + 44);
    uint32_t tex_data_size = rd_u32(blob + 48);
    uint32_t actions_off = rd_u32(blob + 52);
    uint32_t actions_size = rd_u32(blob + 56);

    if (view_count == 0U || view_count > 1024U ||
        !array_in_bounds(views_off, view_count, EMS1_VIEW_DESC_SIZE, size) ||
        !span_in_bounds(strings_off, strings_size, size) ||
        !array_in_bounds(textures_off, texture_count, EMS1_TEX_DESC_SIZE, size) ||
        !span_in_bounds(tex_data_off, tex_data_size, size) ||
        !span_in_bounds(actions_off, actions_size, size)) {
        return ESP_ERR_INVALID_ARG;
    }

    if (strings_size > 0U && blob[strings_off + strings_size - 1U] != '\0') {
        return ESP_ERR_INVALID_ARG;
    }

    em_scene_bundle_t *b = calloc(1, sizeof(*b));
    if (!b) {
        return ESP_ERR_NO_MEM;
    }
    b->blob = blob;
    b->blob_size = size;
    b->zero_copy_xip = (((uintptr_t)blob & 3U) == 0U);
    b->strings = (const char *)(blob + strings_off);
    b->strings_size = strings_size;
    b->tex_data = blob + tex_data_off;
    b->tex_data_size = tex_data_size;
    b->texture_count = texture_count;
    b->view_count = view_count;

    if (texture_count > 0U) {
        b->textures = calloc(texture_count, sizeof(*b->textures));
        if (!b->textures) {
            em_scene_bundle_close(b);
            return ESP_ERR_NO_MEM;
        }
        for (uint32_t i = 0; i < texture_count; ++i) {
            const uint8_t *tp = blob + textures_off + (size_t)i * EMS1_TEX_DESC_SIZE;
            uint16_t w = rd_u16(tp + 0);
            uint16_t h = rd_u16(tp + 2);
            uint8_t cf = tp[4];
            uint8_t codec = tp[5];
            uint16_t flags = rd_u16(tp + 6);
            uint32_t po = rd_u32(tp + 8);
            uint32_t cs = rd_u32(tp + 12);
            uint32_t rs = rd_u32(tp + 16);
            size_t bpp = (cf == EM_COLOR_FORMAT_RGB565A8) ? 3U :
                         (cf == EM_COLOR_FORMAT_RGB565) ? 2U : 0U;
            if (w == 0U || h == 0U || bpp == 0U || flags != 0U ||
                (codec != EMS1_CODEC_RAW && codec != EMS1_CODEC_ZLIB)) {
                em_scene_bundle_close(b);
                return ESP_ERR_INVALID_ARG;
            }
            size_t expected_raw = (size_t)w * (size_t)h * bpp;
            if ((size_t)rs != expected_raw ||
                !span_in_bounds(po, cs, tex_data_size) ||
                (codec == EMS1_CODEC_RAW && cs != rs) ||
                (codec == EMS1_CODEC_ZLIB && cs < 6U)) {
                em_scene_bundle_close(b);
                return ESP_ERR_INVALID_ARG;
            }
            b->textures[i].width = w;
            b->textures[i].height = h;
            b->textures[i].color_format = cf;
            b->textures[i].codec = codec;
            b->textures[i].payload_off = po;
            b->textures[i].comp_size = cs;
            b->textures[i].raw_size = rs;
            b->textures[i].img_dsc.header = (em_image_header_t){
                .magic = C_ARRAY_HEADER_MAGIC,
                .cf = cf,
                .w = w,
                .h = h,
                .stride = (uint32_t)(w * 2U),
            };
            b->textures[i].img_dsc.data_size = rs;
            if (codec == EMS1_CODEC_RAW) {
                b->textures[i].img_dsc.data = b->tex_data + po;
            }
            b->total_raw_tex_bytes += rs;
        }
    }

    b->views = calloc(view_count, sizeof(*b->views));
    if (!b->views) {
        em_scene_bundle_close(b);
        return ESP_ERR_NO_MEM;
    }
    for (uint32_t i = 0; i < view_count; ++i) {
        const uint8_t *vp = blob + views_off + (size_t)i * EMS1_VIEW_DESC_SIZE;
        float ang = rd_f32(vp + 0);
        uint32_t voff = rd_u32(vp + 4);
        uint32_t vsz = rd_u32(vp + 8);
        uint32_t skin_idx = rd_u32(vp + 12);
        const char *skin = NULL;
        if (!isfinite(ang) || !resolve_str(b, skin_idx, false, &skin) ||
            vsz < EMS1_VIEW_HDR_SIZE || !span_in_bounds(voff, vsz, size)) {
            em_scene_bundle_close(b);
            return ESP_ERR_INVALID_ARG;
        }
        b->views[i].angle_deg = ang;
        b->views[i].view_off = voff;
        b->views[i].view_size = vsz;
        b->views[i].skin = skin;
    }

    if (!parse_actions_section(b, actions_off, actions_size)) {
        em_scene_bundle_close(b);
        return ESP_ERR_INVALID_ARG;
    }

    *out_bundle = b;
    return ESP_OK;
}

void em_scene_bundle_close(em_scene_bundle_t *bundle)
{
    if (!bundle) {
        return;
    }
    free_view_storage(&bundle->view_slots[0]);
    free_view_storage(&bundle->view_slots[1]);
    if (bundle->textures) {
        for (uint32_t i = 0; i < bundle->texture_count; ++i) {
            if (bundle->textures[i].psram_buf) {
                heap_caps_free(bundle->textures[i].psram_buf);
                bundle->textures[i].psram_buf = NULL;
            }
        }
        free(bundle->textures);
    }
    free(bundle->views);
    free(bundle->act_inputs);
    free(bundle->act_channels);
    free(bundle->act_clips);
    free(bundle->act_tracks);
    free(bundle->act_markers_owned);
    free(bundle->act_keys_owned);
    free(bundle->act_layers);
    free(bundle->act_bindings);
    free(bundle->act_events);
    free(bundle);
}

void em_scene_bundle_set_texture_cache_bytes(em_scene_bundle_t *bundle, size_t max_bytes)
{
    if (!bundle) {
        return;
    }
    bundle->cache_budget_bytes = max_bytes;
}

uint32_t em_scene_bundle_view_count(const em_scene_bundle_t *bundle)
{
    return bundle ? bundle->view_count : 0U;
}

float em_scene_bundle_view_angle(const em_scene_bundle_t *bundle, uint32_t view_idx)
{
    if (!bundle || view_idx >= bundle->view_count) {
        return 0.0f;
    }
    return bundle->views[view_idx].angle_deg;
}

const char *em_scene_bundle_view_skin(const em_scene_bundle_t *bundle, uint32_t view_idx)
{
    if (!bundle || view_idx >= bundle->view_count) {
        return "";
    }
    return bundle->views[view_idx].skin ? bundle->views[view_idx].skin : "";
}

uint32_t em_scene_bundle_skin_view_count(const em_scene_bundle_t *bundle, const char *skin)
{
    if (!bundle || bundle->view_count == 0U) {
        return 0U;
    }
    if (!skin || !skin[0]) {
        return bundle->view_count;
    }
    uint32_t exact = 0U;
    uint32_t fallback = 0U;
    for (uint32_t i = 0; i < bundle->view_count; ++i) {
        const char *vs = bundle->views[i].skin ? bundle->views[i].skin : "";
        if (strcmp(vs, skin) == 0) {
            exact++;
        } else if (vs[0] == '\0') {
            fallback++;
        }
    }
    return exact > 0U ? exact : fallback;
}

size_t em_scene_bundle_skin_texture_bytes(const em_scene_bundle_t *bundle, const char *skin)
{
    if (!bundle || !bundle->texture_count) return 0;
    const int first = em_scene_bundle_find_skin_view(bundle, skin, 0);
    if (first < 0) return 0;
    const char *selected = em_scene_bundle_view_skin(bundle, (uint32_t)first);
    uint8_t *seen = calloc(bundle->texture_count, 1);
    if (!seen) return 0;
    size_t bytes = 0;
    for (uint32_t i = 0; i < bundle->view_count; ++i) {
        if (skin && *skin && strcmp(em_scene_bundle_view_skin(bundle, i), selected)) continue;
        const ems1_view_entry_t *view = &bundle->views[i];
        const uint8_t *data = bundle->blob + view->view_off;
        const uint16_t count = rd_u16(data + 62);
        const uint32_t offset = rd_u32(data + 92);
        if (!array_in_bounds(offset, count, EMS1_RESOURCE_SIZE, view->view_size)) goto invalid;
        for (uint16_t j = 0; j < count; ++j) {
            const uint32_t idx = rd_u32(data + offset + (size_t)j * EMS1_RESOURCE_SIZE);
            if (idx >= bundle->texture_count) goto invalid;
            const ems1_tex_slot_t *tex = &bundle->textures[idx];
            if (seen[idx] || tex->codec == EMS1_CODEC_RAW) continue;
            if (tex->raw_size > SIZE_MAX - bytes) goto invalid;
            bytes += tex->raw_size;
            seen[idx] = 1;
        }
    }
    free(seen);
    return bytes;

invalid:
    free(seen);
    return 0;
}

static int find_view_matching(const em_scene_bundle_t *bundle, const char *skin, float angle_deg,
                              bool exact_skin_only)
{
    float norm = fmodf(angle_deg, 360.0f);
    if (norm < 0.0f) {
        norm += 360.0f;
    }
    int best_idx = -1;
    float best_diff = 360.0f;
    for (uint32_t i = 0; i < bundle->view_count; ++i) {
        const char *vs = bundle->views[i].skin ? bundle->views[i].skin : "";
        if (skin && skin[0]) {
            if (exact_skin_only) {
                if (strcmp(vs, skin) != 0) {
                    continue;
                }
            } else if (vs[0] != '\0') {
                continue;
            }
        }
        float va = fmodf(bundle->views[i].angle_deg, 360.0f);
        if (va < 0.0f) {
            va += 360.0f;
        }
        float diff = fabsf(va - norm);
        if (diff > 180.0f) {
            diff = 360.0f - diff;
        }
        if (best_idx < 0 || diff < best_diff) {
            best_diff = diff;
            best_idx = (int)i;
        }
    }
    return best_idx;
}

int em_scene_bundle_find_skin_view(const em_scene_bundle_t *bundle, const char *skin, float angle_deg)
{
    if (!bundle || bundle->view_count == 0U || !isfinite(angle_deg)) {
        return -1;
    }
    int idx = find_view_matching(bundle, skin, angle_deg, true);
    if (idx < 0 && skin && skin[0]) {
        idx = find_view_matching(bundle, skin, angle_deg, false);
    }
    return idx;
}

int em_scene_bundle_find_view(const em_scene_bundle_t *bundle, float angle_deg)
{
    return em_scene_bundle_find_skin_view(bundle, NULL, angle_deg);
}

static void release_decoded_texture(em_scene_bundle_t *b, ems1_tex_slot_t *t)
{
    heap_caps_free(t->psram_buf);
    t->psram_buf = NULL;
    t->img_dsc.data = NULL;
    t->last_used_seq = 0U;
    b->decoded_tex_bytes -= t->raw_size;
    b->decoded_tex_count--;
}

static void evict_unused_textures(em_scene_bundle_t *b)
{
    if (!b->textures) {
        return;
    }
    while (b->decoded_tex_bytes > b->cache_budget_bytes) {
        int victim = -1;
        uint64_t oldest_seq = UINT64_MAX;
        for (uint32_t i = 0; i < b->texture_count; ++i) {
            ems1_tex_slot_t *t = &b->textures[i];
            if (t->psram_buf && !t->staged && t->last_used_seq < b->use_seq &&
                t->last_used_seq < oldest_seq) {
                oldest_seq = t->last_used_seq;
                victim = (int)i;
            }
        }
        if (victim < 0) {
            break;
        }
        release_decoded_texture(b, &b->textures[victim]);
    }
}

static esp_err_t parse_view_into_storage(em_scene_bundle_t *b,
                                         uint32_t view_idx,
                                         ems1_view_storage_t *vs,
                                         uint32_t *out_tex_indices,
                                         uint16_t *out_res_count)
{
    memset(vs, 0, sizeof(*vs));
    const ems1_view_entry_t *ve = &b->views[view_idx];
    const uint8_t *vbase = b->blob + ve->view_off;
    const size_t vsize = ve->view_size;

    uint32_t schema_ver = rd_u32(vbase + 0);
    if (schema_ver < EMS1_VIEW_SCHEMA_BASE || schema_ver > EMS1_VIEW_SCHEMA_ANCHOR_CHAIN) {
        return ESP_ERR_INVALID_ARG;
    }

    float vb_x = rd_f32(vbase + 4);
    float vb_y = rd_f32(vbase + 8);
    float vb_w = rd_f32(vbase + 12);
    float vb_h = rd_f32(vbase + 16);
    float def_cx = rd_f32(vbase + 20);
    float def_cy = rd_f32(vbase + 24);
    float def_sc = rd_f32(vbase + 28);
    float ptr_px = rd_f32(vbase + 32);
    float ptr_py = rd_f32(vbase + 36);
    float ptr_ex = rd_f32(vbase + 40);
    float ptr_ey = rd_f32(vbase + 44);

    uint8_t def_sw = vbase[48];
    bool ptr_en = vbase[49] != 0U;
    bool has_face = vbase[50] != 0U;
    bool has_pres = vbase[51] != 0U;
    float ptr_split = rd_f32(vbase + 52);
    uint16_t ptr_ev_l = rd_u16(vbase + 56);
    uint16_t ptr_ev_r = rd_u16(vbase + 58);

    uint16_t palette_cnt = rd_u16(vbase + 60);
    uint16_t resource_cnt = rd_u16(vbase + 62);
    uint16_t point_cnt = rd_u16(vbase + 64);
    uint16_t part_cnt = rd_u16(vbase + 66);
    uint16_t node_cnt = rd_u16(vbase + 68);
    uint16_t deformer_cnt = rd_u16(vbase + 70);
    uint16_t morph_cnt = rd_u16(vbase + 72);
    uint16_t filter_cnt = rd_u16(vbase + 74);
    uint16_t nb_cnt = rd_u16(vbase + 76);
    uint16_t spring_cnt = rd_u16(vbase + 78);
    uint16_t chain_cnt = rd_u16(vbase + 80);
    uint16_t ik_cnt = rd_u16(vbase + 82);
    uint16_t ab_cnt = rd_u16(vbase + 84);

    if (part_cnt == 0U || part_cnt > EM_MOTION_PLAYER_MAX_SEGMENTS ||
        point_cnt == 0U || point_cnt > EM_MOTION_SCENE_MAX_POINTS ||
        node_cnt == 0U || node_cnt > EM_SCENE_MAX_NODES ||
        filter_cnt > EM_SCENE_MAX_FILTERS ||
        spring_cnt > EM_SCENE_MAX_SPRINGS ||
        resource_cnt > EM_MOTION_PLAYER_MAX_SEGMENTS) {
        return ESP_ERR_INVALID_ARG;
    }

    uint32_t palette_off = rd_u32(vbase + 88);
    uint32_t resources_off = rd_u32(vbase + 92);
    uint32_t points_off = rd_u32(vbase + 96);
    uint32_t parts_off = rd_u32(vbase + 100);
    uint32_t nodes_off = rd_u32(vbase + 104);
    uint32_t deformers_off = rd_u32(vbase + 108);
    uint32_t morph_off = rd_u32(vbase + 112);
    uint32_t filters_off = rd_u32(vbase + 116);
    uint32_t nb_off = rd_u32(vbase + 120);
    uint32_t springs_off = rd_u32(vbase + 124);
    uint32_t chains_off = rd_u32(vbase + 128);
    uint32_t ik_off = rd_u32(vbase + 132);
    uint32_t face_off = rd_u32(vbase + 136);
    uint32_t pres_off = rd_u32(vbase + 140);
    uint32_t ab_off = rd_u32(vbase + 144);

    if (!array_in_bounds(palette_off, palette_cnt, 4U, vsize) ||
        !array_in_bounds(resources_off, resource_cnt, EMS1_RESOURCE_SIZE, vsize) ||
        !array_in_bounds(points_off, point_cnt, sizeof(em_scene_point_t), vsize) ||
        !array_in_bounds(parts_off, part_cnt, EMS1_PART_SIZE, vsize) ||
        !array_in_bounds(nodes_off, node_cnt, EMS1_NODE_SIZE, vsize) ||
        !array_in_bounds(deformers_off, deformer_cnt, EMS1_DEFORMER_SIZE, vsize) ||
        !array_in_bounds(morph_off, morph_cnt, sizeof(em_scene_point_t), vsize) ||
        !array_in_bounds(filters_off, filter_cnt, EMS1_FILTER_SIZE, vsize) ||
        !array_in_bounds(nb_off, nb_cnt, EMS1_NODE_BINDING_SIZE, vsize) ||
        !array_in_bounds(springs_off, spring_cnt, EMS1_SPRING_SIZE, vsize) ||
        !array_in_bounds(chains_off, chain_cnt, EMS1_CHAIN_SIZE, vsize) ||
        !array_in_bounds(ik_off, ik_cnt, EMS1_IK_BINDING_SIZE, vsize) ||
        !array_in_bounds(ab_off, ab_cnt, EMS1_ANCHOR_BLEND_SIZE, vsize) ||
        (has_face && !span_in_bounds(face_off, EMS1_FACE_SIZE, vsize)) ||
        (has_pres && !span_in_bounds(pres_off, EMS1_PRES_HDR_SIZE, vsize))) {
        return ESP_ERR_INVALID_ARG;
    }

    if (((ve->view_off + palette_off) & 3U) != 0U ||
        ((ve->view_off + points_off) & 3U) != 0U ||
        ((ve->view_off + morph_off) & 3U) != 0U) {
        return ESP_ERR_INVALID_ARG;
    }

    /* Palette (zero-copy when 4-byte aligned) */
    const uint32_t *palette_ptr = NULL;
    if (palette_cnt > 0U) {
        if (b->zero_copy_xip) {
            palette_ptr = (const uint32_t *)(const void *)(vbase + palette_off);
        } else {
            vs->palette_owned = calloc(palette_cnt, sizeof(uint32_t));
            if (!vs->palette_owned) {
                return ESP_ERR_NO_MEM;
            }
            for (uint16_t i = 0; i < palette_cnt; ++i) {
                vs->palette_owned[i] = rd_u32(vbase + palette_off + (size_t)i * 4U);
            }
            palette_ptr = vs->palette_owned;
            vs->metadata_bytes += palette_cnt * 4U;
        }
    }

    /* Rest points (zero-copy when 4-byte aligned) */
    const em_scene_point_t *points_ptr = NULL;
    if (b->zero_copy_xip) {
        points_ptr = (const em_scene_point_t *)(const void *)(vbase + points_off);
    } else {
        vs->rest_points_owned = calloc(point_cnt, sizeof(em_scene_point_t));
        if (!vs->rest_points_owned) {
            return ESP_ERR_NO_MEM;
        }
        for (uint16_t i = 0; i < point_cnt; ++i) {
            const uint8_t *pp = vbase + points_off + (size_t)i * 8U;
            vs->rest_points_owned[i].x = rd_f32(pp + 0);
            vs->rest_points_owned[i].y = rd_f32(pp + 4);
        }
        points_ptr = vs->rest_points_owned;
        vs->metadata_bytes += point_cnt * (uint32_t)sizeof(em_scene_point_t);
    }

    /* Morph deltas (zero-copy when 4-byte aligned) */
    const em_scene_point_t *morph_ptr = NULL;
    if (morph_cnt > 0U) {
        if (b->zero_copy_xip) {
            morph_ptr = (const em_scene_point_t *)(const void *)(vbase + morph_off);
        } else {
            vs->morph_deltas_owned = calloc(morph_cnt, sizeof(em_scene_point_t));
            if (!vs->morph_deltas_owned) {
                return ESP_ERR_NO_MEM;
            }
            for (uint16_t i = 0; i < morph_cnt; ++i) {
                const uint8_t *mp = vbase + morph_off + (size_t)i * 8U;
                vs->morph_deltas_owned[i].x = rd_f32(mp + 0);
                vs->morph_deltas_owned[i].y = rd_f32(mp + 4);
            }
            morph_ptr = vs->morph_deltas_owned;
            vs->metadata_bytes += morph_cnt * (uint32_t)sizeof(em_scene_point_t);
        }
    }

    vs->resources = resource_cnt ? calloc(resource_cnt, sizeof(*vs->resources)) : NULL;
    vs->parts = calloc(part_cnt, sizeof(*vs->parts));
    vs->nodes = calloc(node_cnt, sizeof(*vs->nodes));
    vs->deformers = deformer_cnt ? calloc(deformer_cnt, sizeof(*vs->deformers)) : NULL;
    vs->filters = filter_cnt ? calloc(filter_cnt, sizeof(*vs->filters)) : NULL;
    vs->node_bindings = nb_cnt ? calloc(nb_cnt, sizeof(*vs->node_bindings)) : NULL;
    vs->springs = spring_cnt ? calloc(spring_cnt, sizeof(*vs->springs)) : NULL;
    vs->chains = chain_cnt ? calloc(chain_cnt, sizeof(*vs->chains)) : NULL;
    vs->ik_bindings = ik_cnt ? calloc(ik_cnt, sizeof(*vs->ik_bindings)) : NULL;
    vs->anchor_blends = ab_cnt ? calloc(ab_cnt, sizeof(*vs->anchor_blends)) : NULL;

    if ((resource_cnt && !vs->resources) || !vs->parts || !vs->nodes ||
        (deformer_cnt && !vs->deformers) || (filter_cnt && !vs->filters) ||
        (nb_cnt && !vs->node_bindings) || (spring_cnt && !vs->springs) ||
        (chain_cnt && !vs->chains) || (ik_cnt && !vs->ik_bindings) ||
        (ab_cnt && !vs->anchor_blends)) {
        return ESP_ERR_NO_MEM;
    }

    *out_res_count = resource_cnt;
    for (uint16_t i = 0; i < resource_cnt; ++i) {
        const uint8_t *rp = vbase + resources_off + (size_t)i * EMS1_RESOURCE_SIZE;
        uint32_t tidx = rd_u32(rp + 0);
        if (tidx >= b->texture_count) {
            return ESP_ERR_INVALID_ARG;
        }
        out_tex_indices[i] = tidx;
        vs->resources[i].image = &b->textures[tidx].img_dsc;
        vs->resources[i].uv_x = rd_u16(rp + 4);
        vs->resources[i].uv_y = rd_u16(rp + 6);
        uint16_t raw_uv_w = rd_u16(rp + 8);
        vs->resources[i].uv_w = (uint16_t)(raw_uv_w & (uint16_t)~EMS1_RESOURCE_FLAG_FLIP_X);
        vs->resources[i].uv_h = rd_u16(rp + 10);
        vs->resources[i].flip_x = (raw_uv_w & EMS1_RESOURCE_FLAG_FLIP_X) != 0U;
    }

    for (uint16_t i = 0; i < part_cnt; ++i) {
        const uint8_t *pp = vbase + parts_off + (size_t)i * EMS1_PART_SIZE;
        if (!resolve_str(b, rd_u32(pp + 0), false, &vs->parts[i].id)) {
            return ESP_ERR_INVALID_ARG;
        }
        vs->parts[i].point_offset = rd_u16(pp + 4);
        vs->parts[i].point_count = rd_u16(pp + 6);
        vs->parts[i].kind = pp[8];
        vs->parts[i].fill_rule = pp[9];
        vs->parts[i].color_idx = pp[10];
        vs->parts[i].texture_idx = pp[11];
        vs->parts[i].stroke_width = pp[12];
        vs->parts[i].opacity = pp[13];
        vs->parts[i].is_ellipse = pp[14] != 0U;
        vs->parts[i].mesh_cols = pp[15];
        vs->parts[i].mesh_rows = pp[16];
        vs->parts[i].marker_x = pp[17];
        vs->parts[i].marker_y = pp[18];
        vs->parts[i].marker_radius = pp[19];
        for (int e = 0; e < 4; ++e) {
            vs->parts[i].ellipse[e] = rd_f32(pp + 20 + e * 4);
        }
    }

    for (uint16_t i = 0; i < node_cnt; ++i) {
        const uint8_t *np = vbase + nodes_off + (size_t)i * EMS1_NODE_SIZE;
        if (!resolve_str(b, rd_u32(np + 0), false, &vs->nodes[i].id)) {
            return ESP_ERR_INVALID_ARG;
        }
        vs->nodes[i].parent = rd_i16(np + 4);
        vs->nodes[i].part_idx = rd_i16(np + 6);
        vs->nodes[i].clip_node_idx = rd_i16(np + 8);
        vs->nodes[i].mask_w = rd_u16(np + 10);
        vs->nodes[i].mask_h = rd_u16(np + 12);
        vs->nodes[i].pivot[0] = rd_f32(np + 14);
        vs->nodes[i].pivot[1] = rd_f32(np + 18);
        vs->nodes[i].base_tx = rd_f32(np + 22);
        vs->nodes[i].base_ty = rd_f32(np + 26);
        vs->nodes[i].base_rot = rd_f32(np + 30);
        vs->nodes[i].base_sx = rd_f32(np + 34);
        vs->nodes[i].base_sy = rd_f32(np + 38);
        vs->nodes[i].depth_x = rd_f32(np + 42);
        vs->nodes[i].depth_y = rd_f32(np + 46);
        vs->nodes[i].ignore_parent_rot_scale = np[50] != 0U;
    }

    for (uint16_t i = 0; i < deformer_cnt; ++i) {
        const uint8_t *dp = vbase + deformers_off + (size_t)i * EMS1_DEFORMER_SIZE;
        vs->deformers[i].kind = dp[0];
        vs->deformers[i].node_idx = rd_u16(dp + 4);
        vs->deformers[i].channel_idx = rd_u16(dp + 6);
        vs->deformers[i].disp_x = rd_f32(dp + 8);
        vs->deformers[i].disp_y = rd_f32(dp + 12);
        vs->deformers[i].x_pow = rd_f32(dp + 16);
        vs->deformers[i].y_pow = rd_f32(dp + 20);
        vs->deformers[i].morph_offset = rd_u16(dp + 24);
        vs->deformers[i].morph_count = rd_u16(dp + 26);
        vs->deformers[i].morph_scale = rd_f32(dp + 28);
    }

    for (uint16_t i = 0; i < filter_cnt; ++i) {
        const uint8_t *fp = vbase + filters_off + (size_t)i * EMS1_FILTER_SIZE;
        vs->filters[i].kind = fp[0];
        vs->filters[i].in_a = rd_u16(fp + 4);
        vs->filters[i].in_b = rd_u16(fp + 6);
        vs->filters[i].out_a = rd_u16(fp + 8);
        vs->filters[i].out_b = rd_u16(fp + 10);
        vs->filters[i].p0 = rd_f32(fp + 12);
        vs->filters[i].p1 = rd_f32(fp + 16);
        vs->filters[i].p2 = rd_f32(fp + 20);
        vs->filters[i].p3 = rd_f32(fp + 24);
        vs->filters[i].p4 = rd_f32(fp + 28);
    }

    for (uint16_t i = 0; i < nb_cnt; ++i) {
        const uint8_t *bp = vbase + nb_off + (size_t)i * EMS1_NODE_BINDING_SIZE;
        vs->node_bindings[i].channel_idx = rd_u16(bp + 0);
        vs->node_bindings[i].node_idx = rd_i16(bp + 2);
        vs->node_bindings[i].attr = bp[4];
        vs->node_bindings[i].additive = bp[5] != 0U;
        vs->node_bindings[i].abs_val = bp[6] != 0U;
        vs->node_bindings[i].scale = rd_f32(bp + 8);
        vs->node_bindings[i].bias = rd_f32(bp + 12);
    }

    for (uint16_t i = 0; i < spring_cnt; ++i) {
        const uint8_t *sp = vbase + springs_off + (size_t)i * EMS1_SPRING_SIZE;
        vs->springs[i].out_channel_idx = rd_u16(sp + 0);
        vs->springs[i].term_count = sp[2];
        if (vs->springs[i].term_count > EM_SCENE_SPRING_MAX_TERMS) {
            return ESP_ERR_INVALID_ARG;
        }
        vs->springs[i].omega = rd_f32(sp + 4);
        vs->springs[i].zeta = rd_f32(sp + 8);
        vs->springs[i].osc_amp = rd_f32(sp + 12);
        vs->springs[i].osc_freq = rd_f32(sp + 16);
        for (uint8_t t = 0; t < EM_SCENE_SPRING_MAX_TERMS; ++t) {
            const uint8_t *tp = sp + 20 + (size_t)t * 8U;
            vs->springs[i].terms[t].channel_idx = rd_u16(tp + 0);
            vs->springs[i].terms[t].abs_val = tp[2] != 0U;
            vs->springs[i].terms[t].weight = rd_f32(tp + 4);
        }
    }

    for (uint16_t i = 0; i < chain_cnt; ++i) {
        const uint8_t *cp = vbase + chains_off + (size_t)i * EMS1_CHAIN_SIZE;
        em_scene_chain_t *c = &vs->chains[i];
        c->kind = cp[0];
        c->rigid_end = cp[1] != 0U;
        c->side = (int8_t)cp[2];
        c->is_leg = cp[3] != 0U;
        c->has_limb_pose = cp[4] != 0U;
        c->has_shoe_roll = cp[5] != 0U;
        c->has_hand_parts = cp[6] != 0U;
        c->has_hand_curl = cp[7] != 0U;

        c->node_idx = rd_u16(cp + 8);
        c->parent_node_idx = rd_i16(cp + 10);
        c->aux_node_idx = rd_i16(cp + 12);
        c->ch_tgt_x = rd_u16(cp + 14);
        c->ch_tgt_y = rd_u16(cp + 16);
        c->ch_raise = rd_u16(cp + 18);
        c->ch_swing = rd_u16(cp + 20);
        c->ch_shoe_level = rd_u16(cp + 22);
        c->ch_limb_pose = rd_u16(cp + 24);
        c->ch_mid_x = rd_u16(cp + 26);
        c->ch_mid_y = rd_u16(cp + 28);
        c->ch_shoe_roll = rd_u16(cp + 30);
        c->hand_parts[0] = rd_u16(cp + 32);
        c->hand_parts[1] = rd_u16(cp + 34);
        c->ch_hand_curl = rd_u16(cp + 36);
        c->ch_spring = rd_u16(cp + 38);
        c->upper_part = rd_u16(cp + 40);
        c->held_part = rd_u16(cp + 42);

        const uint8_t *fp = cp + 44;
        for (int r = 0; r < 3; ++r) {
            c->rest[r].x = rd_f32(fp + r * 8 + 0);
            c->rest[r].y = rd_f32(fp + r * 8 + 4);
        }
        c->bend_sign = rd_f32(fp + 24);
        c->ik_mix = rd_f32(fp + 28);
        c->raise_angles_deg[0] = rd_f32(fp + 32);
        c->raise_angles_deg[1] = rd_f32(fp + 36);
        c->swing_deg[0] = rd_f32(fp + 40);
        c->swing_deg[1] = rd_f32(fp + 44);
        c->shoe_sock_y = rd_f32(fp + 48);
        c->shoe_sole_y = rd_f32(fp + 52);
        c->p1_aux_mix = rd_f32(fp + 56);
        c->p2_aux_mix = rd_f32(fp + 60);
        c->p1_dx_gain = rd_f32(fp + 64);
        c->p1_dy_gain = rd_f32(fp + 68);
        c->p2_dx_gain = rd_f32(fp + 72);
        c->p2_dy_gain = rd_f32(fp + 76);
        c->p2_abs_dx_gain = rd_f32(fp + 80);
        c->p2_abs_dy_gain = rd_f32(fp + 84);
    }

    for (uint16_t i = 0; i < ik_cnt; ++i) {
        const uint8_t *ip = vbase + ik_off + (size_t)i * EMS1_IK_BINDING_SIZE;
        vs->ik_bindings[i].upper = rd_u16(ip + 0);
        vs->ik_bindings[i].lower = rd_u16(ip + 2);
        vs->ik_bindings[i].tip = rd_u16(ip + 4);
        vs->ik_bindings[i].target_x = rd_u16(ip + 6);
        vs->ik_bindings[i].target_y = rd_u16(ip + 8);
        vs->ik_bindings[i].bend_sign = rd_f32(ip + 12);
    }

    for (uint16_t i = 0; i < ab_cnt; ++i) {
        const uint8_t *ap = vbase + ab_off + (size_t)i * EMS1_ANCHOR_BLEND_SIZE;
        vs->anchor_blends[i].node = rd_u16(ap + 0);
        vs->anchor_blends[i].first = rd_u16(ap + 2);
        vs->anchor_blends[i].second = rd_u16(ap + 4);
        vs->anchor_blends[i].weight_channel =
            schema_ver >= EMS1_VIEW_SCHEMA_WEIGHTED_ANCHORS ? rd_u16(ap + 6) : 0U;
        vs->anchor_blends[i].from.x = rd_f32(ap + 8);
        vs->anchor_blends[i].from.y = rd_f32(ap + 12);
        vs->anchor_blends[i].to.x = rd_f32(ap + 16);
        vs->anchor_blends[i].to.y = rd_f32(ap + 20);
    }

    if (has_face) {
        const uint8_t *fp = vbase + face_off;
        /* Byte 45 was reserved. Nonzero counts append a 16-byte projection
         * header followed by one 24-byte record per projected part. */
        const unsigned count = fp[45];
        if (count > part_cnt || (count && !span_in_bounds(face_off,
                EMS1_FACE_SIZE + 16U + count * 24U, vsize))) return ESP_ERR_INVALID_ARG;
        vs->face = calloc(1, sizeof(*vs->face) + count * sizeof(em_scene_turn_part_t));
        if (!vs->face) {
            return ESP_ERR_NO_MEM;
        }
        em_scene_face_t *fc = vs->face;
        if (count) {
            const uint8_t *data = fp + EMS1_FACE_SIZE;
            const float ref = rd_f32(data), limit = rd_f32(data + 4);
            const float dx = rd_f32(data + 8), loss = rd_f32(data + 12);
            if (!(ref > 0 && ref < limit && limit <= 90 && limit <= 2 * ref &&
                  fabsf(dx) <= 1024 && loss >= 0 && loss <= 1)) return ESP_ERR_INVALID_ARG;
            fc->turn_reference_deg = ref;
            fc->turn_limit_deg = limit;
            fc->turn_face_dx = dx;
            fc->turn_width_loss = loss;
            em_scene_turn_part_t *parts = (em_scene_turn_part_t *)(fc + 1);
            fc->turn_parts = parts;
            fc->turn_part_count = count;
            bool seen[EM_MOTION_PLAYER_MAX_SEGMENTS] = {0};
            for (unsigned i = 0; i < count; ++i) {
                const uint8_t *r = data + 16 + 24 * i;
                const uint16_t idx = rd_u16(r);
                if (idx >= part_cnt || seen[idx] || rd_u16(r + 2) > 2) return ESP_ERR_INVALID_ARG;
                seen[idx] = true;
                for (unsigned j = 0; j < 5; ++j) {
                    if (!(fabsf(rd_f32(r + 4 + 4*j)) <= 1024)) return ESP_ERR_INVALID_ARG;
                }
                parts[i] = (em_scene_turn_part_t){idx, rd_u16(r + 2), rd_f32(r + 4),
                    rd_f32(r + 8), rd_f32(r + 12), rd_f32(r + 16), rd_f32(r + 20)};
            }
            vs->metadata_bytes += count * sizeof(*parts);
        }
        fc->torso_node_idx = rd_i16(fp + 0);
        fc->head_node_idx = rd_i16(fp + 2);
        fc->bangs_node_idx = rd_i16(fp + 4);
        fc->arm_l_node_idx = rd_i16(fp + 6);
        fc->arm_r_node_idx = rd_i16(fp + 8);
        for (int s = 0; s < 2; ++s) {
            const uint8_t *ep = fp + 10 + s * 16;
            fc->eyes[s].eye_node_idx = rd_i16(ep + 0);
            fc->eyes[s].iris_node_idx = rd_i16(ep + 2);
            fc->eyes[s].center.x = rd_f32(ep + 4);
            fc->eyes[s].center.y = rd_f32(ep + 8);
            fc->eyes[s].eyelid_part = rd_u16(ep + 12);
            fc->eyes[s].brow_part = rd_u16(ep + 14);
        }
        fc->tapered_lids = fp[44] != 0U; /* Former padding, zero in legacy bundles. */
        fc->baked_mouth = fp[42] != 0U;
        fc->has_arm_in_front = fp[43] != 0U;
        const uint8_t *up = fp + 46;
        fc->lash_color = rd_u16(up + 0);
        fc->mouth_line_color = rd_u16(up + 2);
        fc->mouth_in_color = rd_u16(up + 4);
        fc->tongue_color = rd_u16(up + 6);
        fc->blush_color = rd_u16(up + 8);
        fc->ch_body_lean = rd_u16(up + 10);
        fc->ch_squash = rd_u16(up + 12);
        fc->ch_head_y = rd_u16(up + 14);
        fc->ch_yaw = rd_u16(up + 16);
        fc->ch_roll = rd_u16(up + 18);
        fc->ch_gaze_x = rd_u16(up + 20);
        fc->ch_gaze_y = rd_u16(up + 22);
        fc->ch_eye_open = rd_u16(up + 24);
        fc->ch_eye_smile = rd_u16(up + 26);
        fc->ch_wink_r = rd_u16(up + 28);
        fc->ch_mouth_open = rd_u16(up + 30);
        fc->ch_mouth_smile = rd_u16(up + 32);
        fc->ch_blush = rd_u16(up + 34);
        fc->ch_look_scale = rd_u16(up + 36);
        fc->ch_press_react = rd_u16(up + 38);
        fc->in_talk_level = rd_u16(up + 40);
        fc->ch_arm_in_front = rd_u16(up + 42);
        fc->ch_brow_raise = rd_u16(up + 44);
        fc->ch_brow_inner_raise = rd_u16(up + 46);
        const uint8_t *fl = fp + 94;
        fc->head_yaw_px = rd_f32(fl + 0);
        fc->head_bg_yaw_gain = rd_f32(fl + 4);
        fc->head_bangs_yaw_gain = rd_f32(fl + 8);
        fc->head_yaw_sx_loss = rd_f32(fl + 12);
        fc->head_squash_y_gain = rd_f32(fl + 16);
        fc->eye_yaw_px = rd_f32(fl + 20);
        fc->gaze_x_px = rd_f32(fl + 24);
        fc->gaze_y_px = rd_f32(fl + 28);
        fc->eye_open_threshold = rd_f32(fl + 32);
        fc->eye_happy_threshold = rd_f32(fl + 36);
        fc->look_rate = rd_f32(fl + 40);
        fc->tilt_look_gain = rd_f32(fl + 44);
        fc->pointer_radius = rd_f32(fl + 48);
        fc->mouth.x = rd_f32(fl + 52);
        fc->mouth.y = rd_f32(fl + 56);
        fc->cheeks[0].x = rd_f32(fl + 60);
        fc->cheeks[0].y = rd_f32(fl + 64);
        fc->cheeks[1].x = rd_f32(fl + 68);
        fc->cheeks[1].y = rd_f32(fl + 72);
        fc->blush_rx = rd_f32(fl + 76);
        fc->blush_ry = rd_f32(fl + 80);
        fc->blush_max_alpha = rd_f32(fl + 84);
        fc->eye_half_w = rd_f32(fl + 88);
        fc->eye_stroke = rd_f32(fl + 92);
        fc->mouth_closed_half_w = rd_f32(fl + 96);
        fc->mouth_closed_stroke = rd_f32(fl + 100);
        fc->mouth_open_stroke = rd_f32(fl + 104);
        vs->metadata_bytes += (uint32_t)sizeof(em_scene_face_t);
    }

    if (has_pres) {
        const uint8_t *ph = vbase + pres_off;
        uint32_t oc = rd_u32(ph + 0);
        uint32_t vc = rd_u32(ph + 4);
        uint32_t ofc = rd_u32(ph + 8);
        uint32_t ac = rd_u32(ph + 12);
        uint32_t oo = rd_u32(ph + 16);
        uint32_t vo = rd_u32(ph + 20);
        uint32_t ofo = rd_u32(ph + 24);
        uint32_t ao = rd_u32(ph + 28);
        if (!array_in_bounds(oo, oc, EMS1_ORDER_RULE_SIZE, vsize) ||
            !array_in_bounds(vo, vc, EMS1_VARIANT_SIZE, vsize) ||
            !array_in_bounds(ofo, ofc, EMS1_OUTFIT_SIZE, vsize) ||
            !array_in_bounds(ao, ac, EMS1_ATTACHMENT_SIZE, vsize)) {
            return ESP_ERR_INVALID_ARG;
        }
        vs->presentation = calloc(1, sizeof(*vs->presentation));
        vs->pres_order = oc ? calloc(oc, sizeof(*vs->pres_order)) : NULL;
        vs->pres_variants = vc ? calloc(vc, sizeof(*vs->pres_variants)) : NULL;
        vs->pres_outfits = ofc ? calloc(ofc, sizeof(*vs->pres_outfits)) : NULL;
        vs->pres_attachments = ac ? calloc(ac, sizeof(*vs->pres_attachments)) : NULL;
        if (!vs->presentation ||
            (oc && !vs->pres_order) ||
            (vc && !vs->pres_variants) ||
            (ofc && !vs->pres_outfits) ||
            (ac && !vs->pres_attachments)) {
            return ESP_ERR_NO_MEM;
        }
        for (uint32_t i = 0; i < oc; ++i) {
            const uint8_t *p = vbase + oo + (size_t)i * EMS1_ORDER_RULE_SIZE;
            vs->pres_order[i].channel = rd_u16(p + 0);
            vs->pres_order[i].part = rd_u16(p + 2);
            vs->pres_order[i].anchor = rd_u16(p + 4);
            vs->pres_order[i].before = p[6] != 0U;
            vs->pres_order[i].threshold = rd_f32(p + 8);
        }
        for (uint32_t i = 0; i < vc; ++i) {
            const uint8_t *p = vbase + vo + (size_t)i * EMS1_VARIANT_SIZE;
            vs->pres_variants[i].channel = rd_u16(p + 0);
            vs->pres_variants[i].first = rd_u16(p + 2);
            vs->pres_variants[i].second = rd_u16(p + 4);
            vs->pres_variants[i].threshold = rd_f32(p + 8);
        }
        for (uint32_t i = 0; i < ofc; ++i) {
            const uint8_t *p = vbase + ofo + (size_t)i * EMS1_OUTFIT_SIZE;
            vs->pres_outfits[i].slot = rd_u16(p + 0);
            vs->pres_outfits[i].part = rd_u16(p + 2);
            if (!resolve_str(b, rd_u32(p + 4), false, &vs->pres_outfits[i].skin)) {
                return ESP_ERR_INVALID_ARG;
            }
        }
        for (uint32_t i = 0; i < ac; ++i) {
            const uint8_t *p = vbase + ao + (size_t)i * EMS1_ATTACHMENT_SIZE;
            if (!resolve_str(b, rd_u32(p + 0), false, &vs->pres_attachments[i].skin)) {
                return ESP_ERR_INVALID_ARG;
            }
            vs->pres_attachments[i].threshold = rd_f32(p + 4);
            vs->pres_attachments[i].channel = rd_u16(p + 8);
            vs->pres_attachments[i].slot = rd_u16(p + 10);
            vs->pres_attachments[i].parts[0] = rd_u16(p + 12);
            vs->pres_attachments[i].parts[1] = rd_u16(p + 14);
        }
        vs->presentation->order = vs->pres_order;
        vs->presentation->order_count = oc;
        vs->presentation->variants = vs->pres_variants;
        vs->presentation->variant_count = vc;
        vs->presentation->outfits = vs->pres_outfits;
        vs->presentation->outfit_count = ofc;
        vs->presentation->attachments = vs->pres_attachments;
        vs->presentation->attachment_count = ac;
        vs->metadata_bytes += (uint32_t)(sizeof(em_scene_presentation_t) +
                                         oc * sizeof(em_scene_order_rule_t) +
                                         vc * sizeof(em_scene_variant_t) +
                                         ofc * sizeof(em_scene_outfit_t) +
                                         ac * sizeof(em_scene_attachment_t));
    }

    const uint16_t expressions = rd_u16(vbase + 86);
    if (expressions & ~(EM_SCENE_PROFILE_BLINK | EM_SCENE_PROFILE_SMILE))
        return ESP_ERR_INVALID_ARG;
    vs->asset = (em_scene_asset_t){
        .profile_expressions = expressions,
        .schema_version = EM_SCENE_ASSET_SCHEMA_VERSION,
        .viewbox_x = vb_x,
        .viewbox_y = vb_y,
        .viewbox_w = vb_w,
        .viewbox_h = vb_h,
        .default_center_x = def_cx,
        .default_center_y = def_cy,
        .default_scale = def_sc,
        .pointer_pivot_x = ptr_px,
        .pointer_pivot_y = ptr_py,
        .pointer_extent_x = ptr_ex,
        .pointer_extent_y = ptr_ey,
        .default_stroke_width = def_sw,
        .palette = palette_ptr,
        .palette_count = palette_cnt,
        .resources = vs->resources,
        .resource_count = resource_cnt,
        .rest_points = points_ptr,
        .point_count = point_cnt,
        .parts = vs->parts,
        .part_count = part_cnt,
        .nodes = vs->nodes,
        .node_count = node_cnt,
        .deformers = vs->deformers,
        .deformer_count = deformer_cnt,
        .morph_deltas = morph_ptr,
        .morph_delta_count = morph_cnt,
        .filters = vs->filters,
        .filter_count = filter_cnt,
        .node_bindings = vs->node_bindings,
        .node_binding_count = nb_cnt,
        .springs = vs->springs,
        .spring_count = spring_cnt,
        .chains = vs->chains,
        .chain_count = chain_cnt,
        .pointer_rule = {
            .enabled = ptr_en,
            .split_x = ptr_split,
            .event_left = ptr_ev_l,
            .event_right = ptr_ev_r,
        },
        .actions = &b->actions,
        .face = vs->face,
        .ik_bindings = vs->ik_bindings,
        .ik_binding_count = ik_cnt,
        .presentation = vs->presentation,
        .anchor_blends = vs->anchor_blends,
        .anchor_blend_count = ab_cnt,
    };

    vs->metadata_bytes +=
        (uint32_t)resource_cnt * (uint32_t)sizeof(em_motion_resource_t) +
        (uint32_t)part_cnt * (uint32_t)sizeof(em_scene_part_t) +
        (uint32_t)node_cnt * (uint32_t)sizeof(em_scene_node_t) +
        (uint32_t)deformer_cnt * (uint32_t)sizeof(em_scene_deformer_t) +
        (uint32_t)filter_cnt * (uint32_t)sizeof(em_scene_filter_t) +
        (uint32_t)nb_cnt * (uint32_t)sizeof(em_scene_node_binding_t) +
        (uint32_t)spring_cnt * (uint32_t)sizeof(em_scene_spring_t) +
        (uint32_t)chain_cnt * (uint32_t)sizeof(em_scene_chain_t) +
        (uint32_t)ik_cnt * (uint32_t)sizeof(em_scene_ik_binding_t) +
        (uint32_t)ab_cnt * (uint32_t)sizeof(em_scene_anchor_blend_t);
    return ESP_OK;
}

void em_scene_bundle_finish_view(em_scene_bundle_t *bundle, bool commit)
{
    if (!bundle || !bundle->has_staged_view) {
        return;
    }
    const unsigned staged_slot = bundle->active_slot ^ 1U;
    if (commit) {
        free_view_storage(&bundle->view_slots[bundle->active_slot]);
        bundle->active_slot = staged_slot;
        bundle->active_view_idx = bundle->staged_view_idx;
        bundle->has_active_view = true;
        bundle->use_seq++;
    } else {
        free_view_storage(&bundle->view_slots[staged_slot]);
    }
    for (uint32_t i = 0; i < bundle->texture_count; i++) {
        ems1_tex_slot_t *t = &bundle->textures[i];
        if (t->staged) {
            if (commit) {
                t->last_used_seq = bundle->use_seq;
            } else if (t->staged_decode) {
                release_decoded_texture(bundle, t);
            }
            t->staged = false;
            t->staged_decode = false;
        }
    }
    bundle->has_staged_view = false;
    if (commit) {
        evict_unused_textures(bundle);
    }
}

static esp_err_t prepare_view(em_scene_bundle_t *bundle, uint32_t view_idx,
                             const em_scene_asset_t **out_asset)
{
    if (!bundle || !out_asset || view_idx >= bundle->view_count) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_asset = NULL;
    if (bundle->has_staged_view) {
        return ESP_ERR_INVALID_STATE;
    }
    if (bundle->has_active_view && bundle->active_view_idx == view_idx) {
        *out_asset = &bundle->view_slots[bundle->active_slot].asset;
        return ESP_OK;
    }

    ems1_view_storage_t *next_vs = &bundle->view_slots[bundle->active_slot ^ 1U];
    uint32_t needed_tex[EM_MOTION_PLAYER_MAX_SEGMENTS];
    uint16_t res_count = 0U;

    esp_err_t err = parse_view_into_storage(bundle, view_idx, next_vs, needed_tex, &res_count);
    if (err != ESP_OK) {
        free_view_storage(next_vs);
        return err;
    }

    bundle->staged_view_idx = view_idx;
    bundle->has_staged_view = true;
    for (uint16_t i = 0; i < res_count; ++i) {
        bundle->textures[needed_tex[i]].staged = true;
    }

    /* Preserve both views' textures until the caller publishes the replacement. */
    for (uint16_t i = 0; i < res_count; ++i) {
        uint32_t tidx = needed_tex[i];
        ems1_tex_slot_t *t = &bundle->textures[tidx];
        if (t->codec == EMS1_CODEC_RAW || t->psram_buf != NULL) {
            continue;
        }
        uint8_t *buf = (uint8_t *)heap_caps_malloc(t->raw_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!buf) {
            /* Evict old cached textures first to free PSRAM if possible. */
            evict_unused_textures(bundle);
            buf = (uint8_t *)heap_caps_malloc(t->raw_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        }
        if (!buf) {
            err = ESP_ERR_NO_MEM;
            em_scene_bundle_finish_view(bundle, false);
            return err;
        }
        if (!ems1_inflate_zlib(bundle->tex_data + t->payload_off, t->comp_size, buf, t->raw_size)) {
            heap_caps_free(buf);
            err = ESP_ERR_INVALID_CRC;
            em_scene_bundle_finish_view(bundle, false);
            return err;
        }
        t->psram_buf = buf;
        t->img_dsc.data = buf;
        bundle->decoded_tex_bytes += t->raw_size;
        bundle->decoded_tex_count++;
        t->staged_decode = true;
    }

    *out_asset = &next_vs->asset;
    return ESP_OK;
}

esp_err_t em_scene_bundle_activate_view(em_scene_bundle_t *bundle,
                                        uint32_t view_idx,
                                        const em_scene_asset_t **out_asset)
{
    esp_err_t err = prepare_view(bundle, view_idx, out_asset);
    if (err == ESP_OK) {
        em_scene_bundle_finish_view(bundle, true);
    }
    return err;
}

esp_err_t em_scene_bundle_prepare_skin_angle(em_scene_bundle_t *bundle, const char *skin,
                                             float angle_deg, const em_scene_asset_t **out_asset)
{
    const int idx = em_scene_bundle_find_skin_view(bundle, skin, angle_deg);
    return idx < 0 ? ESP_ERR_INVALID_ARG : prepare_view(bundle, (uint32_t)idx, out_asset);
}

esp_err_t em_scene_bundle_prepare_angle(em_scene_bundle_t *bundle, float angle_deg,
                                       const em_scene_asset_t **out_asset)
{
    return em_scene_bundle_prepare_skin_angle(bundle, NULL, angle_deg, out_asset);
}

esp_err_t em_scene_bundle_activate_skin_angle(em_scene_bundle_t *bundle,
                                              const char *skin,
                                              float angle_deg,
                                              const em_scene_asset_t **out_asset)
{
    int idx = em_scene_bundle_find_skin_view(bundle, skin, angle_deg);
    if (idx < 0) {
        return ESP_ERR_INVALID_ARG;
    }
    return em_scene_bundle_activate_view(bundle, (uint32_t)idx, out_asset);
}

esp_err_t em_scene_bundle_activate_angle(em_scene_bundle_t *bundle,
                                         float angle_deg,
                                         const em_scene_asset_t **out_asset)
{
    return em_scene_bundle_activate_skin_angle(bundle, NULL, angle_deg, out_asset);
}

void em_scene_bundle_get_stats(const em_scene_bundle_t *bundle, em_scene_loader_stats_t *out_stats)
{
    if (!bundle || !out_stats) {
        return;
    }
    *out_stats = (em_scene_loader_stats_t){
        .view_count = bundle->view_count,
        .texture_count = bundle->texture_count,
        .total_raw_texture_bytes = bundle->total_raw_tex_bytes,
        .decoded_texture_bytes = bundle->decoded_tex_bytes,
        .decoded_texture_count = bundle->decoded_tex_count,
        .metadata_heap_bytes = bundle->shared_metadata_bytes + bundle->view_slots[0].metadata_bytes +
                               bundle->view_slots[1].metadata_bytes,
        .active_view_idx = bundle->has_active_view ? bundle->active_view_idx : 0U,
        .zero_copy_xip = bundle->zero_copy_xip,
    };
}
