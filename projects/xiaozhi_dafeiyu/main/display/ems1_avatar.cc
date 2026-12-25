#include "ems1_avatar.h"

#include "emote_motion.h"
#include "emote_motion/widget/em_scene_loader.h"
#include "emote_motion/widget/em_scene_locomotion.h"
#include "emote_motion/widget/em_scene_player.h"

#include <esp_heap_caps.h>
#include <esp_log.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

static const char* const kTag = "Ems1Avatar";

static void* StageCalloc(size_t bytes) {
    void* ptr = heap_caps_calloc(1, bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!ptr) ptr = heap_caps_calloc(1, bytes, MALLOC_CAP_8BIT);
    return ptr;
}

static void AdvancePlayer(em_scene_player_t* player, float dt_s) {
    if (!player || !player->asset) return;
    float rem = dt_s;
    if (rem < 0.0f) rem = 0.0f;
    if (rem > 0.25f) rem = 0.25f;
    while (rem > 1e-5f) {
        const float step = rem > 0.08f ? 0.08f : rem;
        (void)em_scene_player_advance(player, step);
        rem -= step;
    }
}

static const char* NeutralClip(const em_scene_asset_t* asset) {
    if (asset && em_scene_player_find_clip(asset, "breathe") >= 0) return "breathe";
    return "idle";
}

static void FillThumbGradient(uint16_t* dst, int w, int h, avatar_background::Palette pal) {
    if (!dst || w <= 0 || h <= 0) return;
    const int tr = static_cast<int>((pal.top >> 16) & 0xffu);
    const int tg = static_cast<int>((pal.top >> 8) & 0xffu);
    const int tb = static_cast<int>(pal.top & 0xffu);
    const int br = static_cast<int>((pal.bottom >> 16) & 0xffu);
    const int bg = static_cast<int>((pal.bottom >> 8) & 0xffu);
    const int bb = static_cast<int>(pal.bottom & 0xffu);
    const int denom = std::max(1, h - 1);
    for (int y = 0; y < h; ++y) {
        const int r = tr + ((br - tr) * y) / denom;
        const int g = tg + ((bg - tg) * y) / denom;
        const int b = tb + ((bb - tb) * y) / denom;
        const uint16_t px = static_cast<uint16_t>(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
        std::fill_n(dst + static_cast<size_t>(y) * static_cast<size_t>(w), w, px);
    }
}

bool Ems1Avatar::SwitchView(float view_yaw) {
    if (!bundle_ || !player_ || !spare_) return false;
    const em_scene_asset_t* asset = nullptr;
    if (em_scene_bundle_prepare_skin_angle(bundle_, skin_, view_yaw, &asset) != ESP_OK) {
        return false;
    }
    if (asset == player_->asset) {
        return true;
    }
    std::memset(spare_, 0, sizeof(*spare_));
    if (em_scene_player_prepare_view(spare_, player_, asset) != ESP_OK) {
        em_scene_bundle_finish_view(bundle_, false);
        return false;
    }
    em_scene_player_deinit(player_);
    em_scene_player_t* previous = player_;
    player_ = spare_;
    spare_ = previous;
    std::memset(spare_, 0, sizeof(*spare_));
    em_scene_bundle_finish_view(bundle_, true);
    active_clip_[0] = '\0';
    clip_asset_ = nullptr;
    return true;
}

bool Ems1Avatar::Open(const void* data, size_t size, const char* skin) {
    if (!data || size < 16) return false;
    const char* req_skin = (skin && skin[0]) ? skin : "00";
    if (bundle_ && data_ == data && size_ == size && std::strcmp(skin_, req_skin) == 0 && ready()) {
        return true;
    }
    const bool same_bundle = bundle_ && data_ == data && size_ == size;
    if (!same_bundle) {
        Close();
        if (em_scene_bundle_open(data, size, &bundle_) != ESP_OK) {
            bundle_ = nullptr;
            return false;
        }
        em_scene_bundle_set_texture_cache_bytes(bundle_, 768U * 1024U);
        data_ = data;
        size_ = size;
        canvas_ = em_canvas_create(480, 480);
        player_ = static_cast<em_scene_player_t*>(StageCalloc(sizeof(em_scene_player_t)));
        spare_ = static_cast<em_scene_player_t*>(StageCalloc(sizeof(em_scene_player_t)));
        if (!canvas_ || !player_ || !spare_) {
            Close();
            return false;
        }
    }

    const int front_idx = em_scene_bundle_find_skin_view(bundle_, req_skin, 0.0f);
    if (front_idx < 0) {
        if (!same_bundle) Close();
        return false;
    }
    std::snprintf(skin_, sizeof(skin_), "%s", req_skin);
    active_clip_[0] = '\0';
    clip_asset_ = nullptr;
    std::snprintf(front_action_, sizeof(front_action_), "%s", "idle");
    front_fade_ms_ = 0;
    in_front_mode_ = true;
    for (auto& ov : overrides_) ov = {};

    if (player_->asset == nullptr) {
        const em_scene_asset_t* view = nullptr;
        if (em_scene_bundle_activate_skin_angle(bundle_, skin_, 0.0f, &view) != ESP_OK ||
            em_scene_player_init_with_view_limit(player_, em_canvas_display(canvas_), view,
                                                 EM_SCENE_MAX_VIEW_SCALE) != ESP_OK) {
            Close();
            return false;
        }
    } else if (!SwitchView(0.0f)) {
        Close();
        return false;
    }

    const int side_r_idx = em_scene_bundle_find_skin_view(bundle_, skin_, 90.0f);
    has_turn_ = (side_r_idx >= 0 && side_r_idx != front_idx);
    has_side_walk_ = has_turn_ &&
                     em_scene_player_find_clip(player_->asset, "__walk_r") >= 0 &&
                     em_scene_player_find_clip(player_->asset, "__walk_l") >= 0;
    has_speak_ = em_scene_player_find_clip(player_->asset, "speak") >= 0;

    const char* init_clip = NeutralClip(player_->asset);
    const int init_idx = em_scene_player_find_clip(player_->asset, init_clip);
    if (init_idx >= 0) {
        (void)em_scene_player_set_layer_clip(player_, 0, static_cast<int16_t>(init_idx), 0);
        std::snprintf(active_clip_, sizeof(active_clip_), "%s", init_clip);
        clip_asset_ = player_->asset;
    }
    (void)em_scene_player_set_view(player_, view_x_, view_y_, view_scale_);
    em_scene_player_set_talk_level(player_, talk_);
    ESP_LOGI(kTag, "EMS1 skin %s ready (%u B, turn=%d, walk=%d, speak=%d)", skin_,
             static_cast<unsigned>(size_), int(has_turn_), int(has_side_walk_), int(has_speak_));
    return true;
}

void Ems1Avatar::Close() {
    if (player_ && player_->asset) em_scene_player_deinit(player_);
    heap_caps_free(player_);
    heap_caps_free(spare_);
    player_ = nullptr;
    spare_ = nullptr;
    if (canvas_) em_canvas_destroy(canvas_);
    canvas_ = nullptr;
    if (bundle_) em_scene_bundle_close(bundle_);
    bundle_ = nullptr;
    data_ = nullptr;
    size_ = 0;
    skin_[0] = '\0';
    active_clip_[0] = '\0';
    clip_asset_ = nullptr;
    std::snprintf(front_action_, sizeof(front_action_), "%s", "idle");
    has_turn_ = false;
    has_side_walk_ = false;
    has_speak_ = false;
    in_front_mode_ = true;
    for (auto& ov : overrides_) ov = {};
}

bool Ems1Avatar::SupportsClip(const char* clip_id) const {
    if (!ready() || !clip_id || !clip_id[0]) return false;
    return em_scene_player_find_clip(player_->asset, clip_id) >= 0;
}

bool Ems1Avatar::SetAction(const char* action_id, uint32_t fade_ms) {
    if (!ready() || !action_id || !action_id[0]) return false;
    const char* clip_name = action_id;
    int clip_idx = em_scene_player_find_clip(player_->asset, clip_name);
    if (clip_idx < 0) return false;

    std::snprintf(front_action_, sizeof(front_action_), "%s", action_id);
    front_fade_ms_ = fade_ms;

    if (std::strcmp(action_id, "idle") == 0) {
        const char* neutral = NeutralClip(player_->asset);
        const int neutral_idx = em_scene_player_find_clip(player_->asset, neutral);
        if (neutral_idx >= 0) {
            clip_name = neutral;
            clip_idx = neutral_idx;
        }
    }
    if (in_front_mode_) {
        if (em_scene_player_set_layer_clip(player_, 0, static_cast<int16_t>(clip_idx), fade_ms) ==
            ESP_OK) {
            std::snprintf(active_clip_, sizeof(active_clip_), "%s", clip_name);
            clip_asset_ = player_->asset;
        }
    }
    return true;
}

void Ems1Avatar::SetChannelOverride(const char* channel_id, float value, float weight) {
    if (!channel_id || !channel_id[0]) return;
    if (weight <= 0.0f) {
        ClearChannelOverride(channel_id);
        return;
    }
    const float w = std::clamp(weight, 0.0f, 1.0f);
    int free_slot = -1;
    for (size_t i = 0; i < kMaxOverrides; ++i) {
        if (overrides_[i].active && std::strcmp(overrides_[i].id, channel_id) == 0) {
            overrides_[i].value = value;
            overrides_[i].weight = w;
            free_slot = static_cast<int>(i);
            break;
        }
        if (!overrides_[i].active && free_slot < 0) {
            free_slot = static_cast<int>(i);
        }
    }
    if (free_slot >= 0 && !overrides_[free_slot].active) {
        std::snprintf(overrides_[free_slot].id, sizeof(overrides_[free_slot].id), "%s", channel_id);
        overrides_[free_slot].value = value;
        overrides_[free_slot].weight = w;
        overrides_[free_slot].active = true;
    }
    if (ready() && in_front_mode_) {
        const int ch = em_scene_player_find_channel(player_->asset, channel_id);
        if (ch >= 0) {
            (void)em_scene_player_set_channel_override(player_, static_cast<uint16_t>(ch), value, w);
        }
    }
}

void Ems1Avatar::ClearChannelOverride(const char* channel_id) {
    if (!channel_id || !channel_id[0]) return;
    for (auto& ov : overrides_) {
        if (ov.active && std::strcmp(ov.id, channel_id) == 0) {
            ov.active = false;
            ov.weight = 0.0f;
            break;
        }
    }
    if (ready()) {
        const int ch = em_scene_player_find_channel(player_->asset, channel_id);
        if (ch >= 0) {
            (void)em_scene_player_set_channel_override(player_, static_cast<uint16_t>(ch), 0.0f, 0.0f);
        }
    }
}

void Ems1Avatar::ClearAllOverrides() {
    for (auto& ov : overrides_) ov.active = false;
    if (ready()) {
        em_scene_player_clear_channel_overrides(player_);
    }
}

void Ems1Avatar::ApplyOverridesToPlayer() {
    if (!ready()) return;
    em_scene_player_clear_channel_overrides(player_);
    for (const auto& ov : overrides_) {
        if (!ov.active || ov.weight <= 0.0f) continue;
        const int ch = em_scene_player_find_channel(player_->asset, ov.id);
        if (ch >= 0) {
            (void)em_scene_player_set_channel_override(player_, static_cast<uint16_t>(ch),
                                                       ov.value, ov.weight);
        }
    }
}

void Ems1Avatar::SetPointer(float x, float y, bool pressed) {
    ptr_x_ = x;
    ptr_y_ = y;
    ptr_pressed_ = pressed;
    if (ready() && in_front_mode_) {
        em_scene_player_set_pointer(player_, x, y, pressed);
    }
}

void Ems1Avatar::SetTalkLevel(float level) {
    talk_ = level;
    if (ready()) {
        em_scene_player_set_talk_level(player_, level);
    }
}

void Ems1Avatar::SetView(float x, float y, float scale) {
    view_x_ = x;
    view_y_ = y;
    view_scale_ = scale;
    if (ready()) {
        (void)em_scene_player_set_view(player_, x, y, scale);
    }
}

void Ems1Avatar::Step(float dt_s) {
    if (!ready()) return;
    AdvancePlayer(player_, dt_s);
}

bool Ems1Avatar::Draw(uint16_t* fb, int width, int height, float x, float y, float scale, float yaw,
                      bool side, bool run, bool right, float dt_s, float talk) {
    if (!ready() || !fb || !bundle_) return false;
    const bool front_mode = !side && yaw <= 0.05f;
    const float view_yaw = side ? (right ? 90.0f : 270.0f) : (front_mode ? 0.0f : yaw);
    if (!SwitchView(view_yaw)) return false;

    const char* clip_id = NeutralClip(player_->asset);
    uint32_t fade_ms = 120U;
    if (side) {
        clip_id = run ? (right ? "__run_r" : "__run_l") : (right ? "__walk_r" : "__walk_l");
        if (em_scene_player_find_clip(player_->asset, clip_id) < 0) {
            clip_id = right ? "__walk_r" : "__walk_l";
            if (em_scene_player_find_clip(player_->asset, clip_id) < 0) {
                clip_id = NeutralClip(player_->asset);
            }
        }
    } else if (front_mode) {
        if (front_action_[0] && std::strcmp(front_action_, "idle") != 0 &&
            em_scene_player_find_clip(player_->asset, front_action_) >= 0) {
            clip_id = front_action_;
            fade_ms = front_fade_ms_;
        }
    }

    const bool mode_changed = (front_mode != in_front_mode_);
    const bool clip_changed = (std::strcmp(active_clip_, clip_id) != 0 || clip_asset_ != player_->asset);
    in_front_mode_ = front_mode;

    if (mode_changed || clip_changed) {
        if (front_mode) {
            ApplyOverridesToPlayer();
            em_scene_player_set_pointer(player_, ptr_x_, ptr_y_, ptr_pressed_);
        } else {
            em_scene_player_clear_channel_overrides(player_);
            em_scene_player_set_pointer(player_, x, y, false);
        }
    }

    if (clip_changed) {
        const int clip_idx = em_scene_player_find_clip(player_->asset, clip_id);
        if (clip_idx >= 0 &&
            em_scene_player_set_layer_clip(player_, 0, static_cast<int16_t>(clip_idx), fade_ms) ==
                ESP_OK) {
            std::snprintf(active_clip_, sizeof(active_clip_), "%s", clip_id);
            clip_asset_ = player_->asset;
            if (side) {
                em_scene_locomotion_info_t loco{};
                if (em_scene_locomotion_inspect(player_, static_cast<int16_t>(clip_idx), &loco) &&
                    loco.valid) {
                    (void)em_scene_locomotion_apply_stride(player_, &loco, 1.0f);
                }
            }
        }
    }

    talk_ = talk;
    view_x_ = x;
    view_y_ = y;
    view_scale_ = scale;
    em_scene_player_set_talk_level(player_, talk);
    if (em_scene_player_set_view(player_, x, y, scale) != ESP_OK) return false;
    AdvancePlayer(player_, dt_s);
    if (em_scene_player_commit(player_) != ESP_OK) return false;
    if (em_canvas_begin_frame(canvas_, fb, static_cast<size_t>(width)) != ESP_OK) return false;
    const esp_err_t drawn = em_scene_player_draw(player_, canvas_);
    em_canvas_end_frame(canvas_);
    (void)height;
    return drawn == ESP_OK;
}

size_t Ems1Avatar::RenderThumbnails(const void* data, size_t size, const ThumbnailSpec* specs,
                                    size_t count, int width, int height) {
    if (!data || size < 16 || !specs || count == 0 || width <= 0 || height <= 0) return 0;
    em_scene_bundle_t* bundle = nullptr;
    if (em_scene_bundle_open(data, size, &bundle) != ESP_OK || !bundle) return 0;
    em_scene_bundle_set_texture_cache_bytes(bundle, 512U * 1024U);

    em_canvas_t* canvas = em_canvas_create(static_cast<uint16_t>(width), static_cast<uint16_t>(height));
    auto* player = static_cast<em_scene_player_t*>(StageCalloc(sizeof(em_scene_player_t)));
    if (!canvas || !player) {
        heap_caps_free(player);
        if (canvas) em_canvas_destroy(canvas);
        em_scene_bundle_close(bundle);
        return 0;
    }

    const float cx = static_cast<float>(width) * 0.5f;
    const float cy = static_cast<float>(height) * 0.58f;
    const float scale = std::max(0.28f, (static_cast<float>(height) / 480.0f) * 1.40f);
    size_t rendered = 0;

    for (size_t i = 0; i < count; ++i) {
        if (!specs[i].dst) continue;
        const char* skin = (specs[i].skin && specs[i].skin[0]) ? specs[i].skin : "00";
        const em_scene_asset_t* view = nullptr;
        if (em_scene_bundle_activate_skin_angle(bundle, skin, 0.0f, &view) != ESP_OK || !view) {
            continue;
        }
        std::memset(player, 0, sizeof(*player));
        if (em_scene_player_init(player, em_canvas_display(canvas), view) != ESP_OK) {
            continue;
        }
        const char* neutral = NeutralClip(view);
        const int idx = em_scene_player_find_clip(view, neutral);
        if (idx >= 0) {
            (void)em_scene_player_set_layer_clip(player, 0, static_cast<int16_t>(idx), 0);
        }
        FillThumbGradient(specs[i].dst, width, height, specs[i].palette);
        bool ok = em_scene_player_set_view(player, cx, cy, scale) == ESP_OK &&
                  em_scene_player_advance(player, 0.05f) == ESP_OK &&
                  em_scene_player_commit(player) == ESP_OK &&
                  em_canvas_begin_frame(canvas, specs[i].dst, static_cast<size_t>(width)) == ESP_OK;
        if (ok) {
            ok = em_scene_player_draw(player, canvas) == ESP_OK;
            em_canvas_end_frame(canvas);
        }
        em_scene_player_deinit(player);
        if (ok) ++rendered;
    }

    heap_caps_free(player);
    em_canvas_destroy(canvas);
    em_scene_bundle_close(bundle);
    return rendered;
}
