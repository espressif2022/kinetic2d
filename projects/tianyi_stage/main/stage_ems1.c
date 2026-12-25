#include "stage_ems1.h"
#include "stage_cruise.h"
#include "stage_fx.h"

#include "emote_motion.h"
#include "emote_motion/widget/em_scene_locomotion.h"
#include "emote_motion/widget/em_scene_loader.h"
#include "emote_motion/widget/em_scene_player.h"

#include <esp_heap_caps.h>
#include <esp_log.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *const kTag = "StageEMS1";

/* Tianyi's live-stage scale matching the 480x480 stage framing. */
#define BASE_STAGE_SCALE  0.795f
#define TIANYI_SCALE      0.885f

struct stage_ems1 {
    em_scene_bundle_t *bundle;
    float turn_limit_deg;
    em_canvas_t *canvas;
    em_scene_player_t *player;
    em_scene_player_t *spare;
    char action_id[48];
    bool show_mic;
    unsigned mic_style;
    em_image_dsc_t mic_image;
    uint16_t *mic_data;
    const char *skin;
    unsigned cruise_beats;
    float leg_length;
    float zoom;
    int gait_channels[5];
};

static void *stage_calloc(size_t size) {
    void *ptr = heap_caps_calloc(1, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!ptr) ptr = calloc(1, size);
    return ptr;
}

static void advance_player(em_scene_player_t *player, float dt_s) {
    float rem = dt_s;
    while (rem > 1e-5f) {
        const float step = rem > 0.08f ? 0.08f : rem;
        (void)em_scene_player_advance(player, step);
        rem -= step;
    }
}

static void apply_part_visibility(stage_ems1_t *stage, bool show_mic) {
    if (!stage || !stage->player || !stage->player->asset) return;
    const em_scene_asset_t *asset = stage->player->asset;
    const int held_idx = em_scene_player_find_part(asset, "held_l");
    if (held_idx >= 0) {
        (void)em_scene_player_set_part_hidden(stage->player, (uint16_t)held_idx, !show_mic);
    }
}

/* Recolor only the texture copy. The compiler locates the grille per view. */
static bool bind_mic(stage_ems1_t *stage, unsigned style) {
    em_scene_player_t *player = stage->player;
    const int idx = em_scene_player_find_part(player->asset, "held_l");
    if (idx < 0) return true;
    const unsigned tex = player->asset->parts[idx].texture_idx;
    if (!tex || tex > player->asset->resource_count) return false;
    const em_image_dsc_t *src = player->asset->resources[tex-1].image;
    if (!src || !src->data) return false;
    if (!style) return em_scene_player_set_part_image(player, idx, src) == ESP_OK;
    const int w = src->header.w, h = src->header.h;
    if (src->header.cf != EM_COLOR_FORMAT_RGB565A8 || w > 96 || h > 96 ||
        src->header.stride != 2u * w || src->data_size != 3u*w*h) return false;
    const uint8_t *alpha = src->data + w*h*2;
    const em_scene_part_t *part = &player->asset->parts[idx];
    const int cx = part->marker_x, cy = part->marker_y, radius = part->marker_radius;
    if (!radius || cx >= w || cy >= h) return false;
    if (!stage->mic_data) stage->mic_data = stage_calloc(96*96*3);
    if (!stage->mic_data) return false;
    stage->mic_image = *src;
    stage->mic_image.data = (const uint8_t *)stage->mic_data;
    memcpy(stage->mic_data, src->data, src->data_size);
    for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) {
        if (!alpha[y*w+x]) continue;
        const float u = (float)(x-cx)/radius, v = (float)(y-cy)/radius;
        const float d = u*u + v*v;
        uint16_t pixel = stage->mic_data[y*w+x];
        unsigned luma = ((pixel>>11) + ((pixel>>5)&63) + (pixel&31)) * 2;
        unsigned base = d < 1.1f ? (style == 1 ? 0xff499d : 0x29deff)
                                  : (style == 1 ? 0x9a2764 : 0x352595);
        if ((d > .82f && d < 1.26f) || (d > 1.65f && d < 2.3f)) base = 0xffce57;
        unsigned r = (base>>16)*luma/255, g = ((base>>8)&255)*luma/255, b = (base&255)*luma/255;
        if (style == 1 ? (u*u + (v+.16f-.55f*fabsf(u))*(v+.16f-.55f*fabsf(u)) < .28f)
                       : (fabsf(u)+fabsf(v) < .72f && fabsf(u*v) < .061f)) {
            r = 255; g = 251; b = 216;
        }
        stage->mic_data[y*w+x] = (uint16_t)(((r>>3)<<11) | ((g>>2)<<5) | (b>>3));
    }
    return em_scene_player_set_part_image(player, idx, &stage->mic_image) == ESP_OK;
}

bool stage_ems1_mic_style(stage_ems1_t *stage, unsigned style) {
    if (!stage || style > 2 || !bind_mic(stage, style)) return false;
    stage->mic_style = style;
    return true;
}

static bool switch_view(stage_ems1_t *stage, float angle) {
    const em_scene_asset_t *asset = NULL;
    if (em_scene_bundle_prepare_skin_angle(stage->bundle, stage->skin, angle, &asset) != ESP_OK) {
        return false;
    }
    if (asset == stage->player->asset) {
        return true;
    }
    memset(stage->spare, 0, sizeof(*stage->spare));
    if (em_scene_player_prepare_view(stage->spare, stage->player, asset) != ESP_OK) {
        em_scene_bundle_finish_view(stage->bundle, false);
        return false;
    }
    em_scene_player_deinit(stage->player);
    em_scene_player_t *previous = stage->player;
    stage->player = stage->spare;
    stage->spare = previous;
    memset(stage->spare, 0, sizeof(*stage->spare));
    em_scene_player_set_bilinear(stage->player, false);
    if (stage->mic_style) bind_mic(stage, stage->mic_style);
    stage->leg_length = 0;
    if (asset->ik_binding_count && fabsf(fabsf(remainderf(angle, 360)) - 90) < 6) {
        em_scene_locomotion_info_t info;
        if (em_scene_locomotion_inspect(stage->player, -1, &info)) {
            stage->leg_length = info.leg_length_px;
            const char *names[] = {"left_step_x", "right_step_x", "left_step_y", "right_step_y", "body_height"};
            for (unsigned i = 0; i < 5; ++i) {
                stage->gait_channels[i] = em_scene_player_find_channel(asset, names[i]);
                if (stage->gait_channels[i] < 0) stage->leg_length = 0;
            }
        }
    }
    em_scene_bundle_finish_view(stage->bundle, true);
    return true;
}

/* Select only complete skins from the same bundle. The scene player
 * carries the current action, filters and springs into the new view. */
bool stage_ems1_next_skin(stage_ems1_t *stage, float angle) {
    const uint32_t count = em_scene_bundle_view_count(stage->bundle);
    const char *first = NULL;
    bool found = false;
    for (uint32_t i = 0; i < count; ++i) {
        if (fabsf(em_scene_bundle_view_angle(stage->bundle, i)) > .01f) continue;
        const char *skin = em_scene_bundle_view_skin(stage->bundle, i);
        if (!strcmp(skin, stage->skin)) { found = true; continue; }
        if (!*skin || em_scene_bundle_skin_view_count(stage->bundle, skin) < 32) continue;
        bool complete = true;
        for (int j = 0; j < 32; ++j) {
            float yaw = j * 11.25f;
            int view = em_scene_bundle_find_skin_view(stage->bundle, skin, yaw);
            if (view < 0 || strcmp(em_scene_bundle_view_skin(stage->bundle, view), skin) ||
                fabsf(remainderf(em_scene_bundle_view_angle(stage->bundle, view) - yaw, 360)) > .01f) {
                complete = false;
                break;
            }
        }
        if (!complete) continue;
        if (found) { first = skin; break; }
        if (!first) first = skin;
    }
    if (!first) return false;
    const char *old = stage->skin;
    stage->skin = first;
    if (switch_view(stage, angle)) return true;
    stage->skin = old;
    return false;
}

stage_ems1_t *stage_ems1_open(const void *data, size_t size) {
    if (!data || size < 16) return NULL;
    stage_ems1_t *stage = stage_calloc(sizeof(*stage));
    if (!stage) return NULL;
    if (em_scene_bundle_open(data, size, &stage->bundle) != ESP_OK) {
        free(stage);
        return NULL;
    }
    em_scene_bundle_set_texture_cache_bytes(stage->bundle, 2048U * 1024U);
    stage->canvas = em_canvas_create(480, 480);
    stage->player = stage_calloc(sizeof(*stage->player));
    stage->spare = stage_calloc(sizeof(*stage->spare));
    stage->skin = em_scene_bundle_view_skin(stage->bundle, 0);
    stage->show_mic = true;

    const em_scene_asset_t *front = NULL;
    if (!stage->canvas || !stage->player || !stage->spare ||
        em_scene_bundle_activate_skin_angle(stage->bundle, stage->skin, 0.0f, &front) != ESP_OK ||
        em_scene_player_init_with_view_limit(stage->player, em_canvas_display(stage->canvas), front,
                                             EM_SCENE_MAX_VIEW_SCALE) != ESP_OK) {
        stage_ems1_close(stage);
        return NULL;
    }
    stage->turn_limit_deg = front->face ? front->face->turn_limit_deg : 0;
    em_scene_player_set_bilinear(stage->player, false);
    (void)stage_ems1_set_action(stage, "idle", 0);
    apply_part_visibility(stage, stage->show_mic);
    ESP_LOGI(kTag, "Tianyi EMS1 stage ready, views=%u",
             (unsigned)em_scene_bundle_view_count(stage->bundle));
    return stage;
}

void stage_ems1_close(stage_ems1_t *stage) {
    if (!stage) return;
    if (stage->player) {
        if (stage->player->asset) em_scene_player_deinit(stage->player);
        free(stage->player);
    }
    free(stage->mic_data);
    free(stage->spare);
    if (stage->canvas) em_canvas_destroy(stage->canvas);
    if (stage->bundle) em_scene_bundle_close(stage->bundle);
    free(stage);
}

bool stage_ems1_set_action(stage_ems1_t *stage, const char *action_id, uint32_t fade_ms) {
    if (!stage || !stage->player || !stage->player->asset || !action_id) return false;
    const int idx = em_scene_player_find_clip(stage->player->asset, action_id);
    if (idx < 0) return false;
    if (em_scene_player_set_layer_clip(stage->player, 0, (int16_t)idx, fade_ms) != ESP_OK) {
        return false;
    }
    stage->cruise_beats = 8;
    snprintf(stage->action_id, sizeof(stage->action_id), "%s", action_id);
    return true;
}

void stage_ems1_set_mic(stage_ems1_t *stage, bool visible) {
    if (!stage) return;
    stage->show_mic = visible;
    apply_part_visibility(stage, visible);
}

void stage_ems1_override_channel(stage_ems1_t *stage, const char *channel, float value, float weight) {
    if (!stage || !stage->player || !stage->player->asset || !channel) return;
    const int ch = em_scene_player_find_channel(stage->player->asset, channel);
    if (ch < 0) return;
    (void)em_scene_player_set_channel_override(stage->player, (uint16_t)ch, value, weight);
}

void stage_ems1_clear_overrides(stage_ems1_t *stage) {
    if (!stage || !stage->player) return;
    em_scene_player_clear_channel_overrides(stage->player);
}

float stage_ems1_channel_value(const stage_ems1_t *stage, const char *channel) {
    if (!stage || !stage->player || !stage->player->asset || !channel) return 0.0f;
    const int ch = em_scene_player_find_channel(stage->player->asset, channel);
    if (ch < 0) return 0.0f;
    return em_scene_player_get_channel(stage->player, (uint16_t)ch);
}

bool stage_ems1_get_playback(const stage_ems1_t *stage, stage_playback_t *out) {
    if (!stage || !stage->player || !out) return false;
    em_scene_playback_t pb;
    if (!em_scene_player_get_layer_playback(stage->player, 0, &pb)) return false;
    out->clip_idx = pb.clip_idx;
    out->position_ms = pb.position_ms;
    out->duration_ms = pb.duration_ms;
    out->completed_loops = pb.completed_loops;
    out->loop = pb.loop;
    out->finished = pb.finished;
    return true;
}

bool stage_ems1_part_center(const stage_ems1_t *stage, const char *part, float *x, float *y) {
    if (!stage || !stage->player || !stage->player->asset || !part || !x || !y) return false;
    const em_scene_player_t *player = stage->player;
    const int idx = em_scene_player_find_part(player->asset, part);
    if (idx < 0 || !player->part_visible[idx]) return false;
    const em_scene_part_t *mesh = &player->asset->parts[idx];
    if (!mesh->point_count) return false;
    float sum_x = 0.0f, sum_y = 0.0f;
    for (unsigned j = 0; j < mesh->point_count; ++j) {
        const em_mesh_img_point_q8_t point = player->commit_q8[mesh->point_offset + j];
        sum_x += point.x_q8;
        sum_y += point.y_q8;
    }
    const float scale = player->view_scale / (256.0f * (float)mesh->point_count);
    *x = player->view_x + sum_x * scale;
    *y = player->view_y + sum_y * scale;
    return true;
}

float stage_ems1_scale(const stage_ems1_t *stage) {
    return TIANYI_SCALE + stage->zoom;
}

void stage_ems1_camera(stage_ems1_t *stage, bool automatic, float dt) {
    /* Reserve headroom for jumps, props and turns. Ease back before the
     * first side view, keeping the foot contact line fixed. */
    float target = 0;
    if (automatic && !strcmp(stage->action_id, "idol_mic_sing")) target = .065f;
    if (automatic && !strcmp(stage->action_id, "idol_heart_beam")) target = .045f;
    const float tau = target > stage->zoom ? 1.1f : .11f;
    stage->zoom += (target - stage->zoom) * (1.f - expf(-dt / tau));
    if (fabsf(target - stage->zoom) < .001f) stage->zoom = target;
}

void stage_ems1_set_cruise_beats(stage_ems1_t *stage, unsigned beats) {
    if (stage && (beats == 8 || beats == 12 || beats == 16)) stage->cruise_beats = beats;
}

/* Plan each landing in stage pixels. During stance the target stays fixed
 * while the root moves. The final swing closes both feet before the turn. */
static bool plant_cruise_feet(stage_ems1_t *stage, float stage_x, em_scene_pose_edit_t edits[5]) {
    em_scene_player_t *player = stage->player;
    stage_playback_t pb;
    if (!stage_ems1_get_playback(stage, &pb) || pb.duration_ms != CRUISE_DURATION_MS) return false;
    for (int pass = 0; pass < 2; ++pass) {
        const cruise_pass_t *path = &cruise_passes[pass];
        if (pb.position_ms < path->start || pb.position_ms > path->end) continue;
        const int steps = stage->cruise_beats == 12 ? 3 : 4;
        const float phase = steps * (pb.position_ms - path->start) / (path->end - path->start);
        const int k = phase >= steps ? steps - 1 : (int)phase;
        const float u = phase - k;
        const float ease = u * u * (3 - 2 * u);
        const float lift = sinf(3.14159265f * u);
        const float stride = path->distance / (steps - 1);
        const float stance = path->origin + k * stride;
        const float from = k ? stance - stride : stance;
        const float to = k + 1 < steps ? stance + stride : stance;
        const float swing = from + ease * (to - from);
        const float left = k % 2 ? swing : stance;
        const float right = k % 2 ? stance : swing;
        /* Lower the hips slightly
         * to keep the support ankle reachable even at maximum extension. */
        const float leg = stage->leg_length * player->view_scale;
        const float settle = fminf(1, 4 * fminf(phase, steps - phase));
        const float height = settle * (3.5f - 2.0f * lift * lift);
        const float values[] = {(left - stage_x) / leg, (right - stage_x) / leg,
                                k % 2 ? -0.19f * lift : 0, k % 2 ? 0 : -0.19f * lift, height};
        for (int i = 0; i < 5; ++i) {
            edits[i] = (em_scene_pose_edit_t){.channel = stage->gait_channels[i], .value = values[i]};
        }
        return true;
    }
    return false;
}

bool stage_ems1_step(stage_ems1_t *stage, float dt_s) {
    if (!stage || !stage->player) return false;
    advance_player(stage->player, dt_s);
    return true;
}

bool stage_ems1_render(stage_ems1_t *stage, uint16_t *fb, int width, int height,
                       float x, float y) {
    return stage_ems1_render_yaw(stage, fb, width, height, x, y,
                                 stage_ems1_channel_value(stage, "stage_yaw"), false);
}

bool stage_ems1_render_yaw(stage_ems1_t *stage, uint16_t *fb, int width, int height,
                           float x, float y, float stage_yaw, bool manual) {
    if (!stage || !stage->player || !fb) return false;
    const float stage_x = stage_ems1_channel_value(stage, "stage_x");
    float target_yaw = fmodf(stage_yaw, 360.0f);
    if (target_yaw < 0.0f) target_yaw += 360.0f;
    const float front_angle = remainderf(stage_yaw, 360.0f);
    const bool live_front = manual && fabsf(front_angle) < stage->turn_limit_deg;
    if (live_front) target_yaw = 0.0f;
    if (target_yaw < 5.5f || target_yaw > 354.5f) target_yaw = 0.0f;

    /* Standard EMS1 32-view switching: preserves action_rt, springs, filters,
     * and canonical L4 detached-prop world origin natively in em_scene_player. */
    if (!switch_view(stage, target_yaw)) return false;
    apply_part_visibility(stage, stage->show_mic);

    const float scale = stage_ems1_scale(stage);
    const float sole_y = y + STAGE_SOLE_OFFSET;
    y -= (scale - BASE_STAGE_SCALE) * 178.0f;
    if (em_scene_player_set_view(stage->player, x + stage_x, y, scale) != ESP_OK) return false;
    em_scene_pose_edit_t edits[5];
    const bool planted = !manual && stage->leg_length > 0 &&
        !strcmp(stage->action_id, STAGE_CRUISE_ID) && plant_cruise_feet(stage, stage_x, edits);
    esp_err_t committed = live_front
        ? em_scene_player_commit_turn(stage->player, front_angle)
        : em_scene_player_commit_pose(stage->player, edits, planted ? 5 : 0);
    if (committed != ESP_OK) return false;
    /* Shadows need the current frame's committed IK positions, before the
     * avatar is composited. Do not run the fixed-size effect on other canvases. */
    if (width == 480 && height == 480)
        stage_fx_draw_shadow(fb, stage, x, sole_y, planted);
    esp_err_t drawn = em_canvas_begin_frame(stage->canvas, fb, (size_t)width);
    if (drawn == ESP_OK) {
        drawn = em_scene_player_draw(stage->player, stage->canvas);
        em_canvas_end_frame(stage->canvas);
    }
    return drawn == ESP_OK;
}
