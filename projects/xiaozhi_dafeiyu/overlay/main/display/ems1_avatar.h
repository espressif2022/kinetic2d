#pragma once

#include "avatar_background.h"
#include "emote_motion.h"
#include "emote_motion/widget/em_scene_asset.h"
#include "emote_motion/widget/em_scene_loader.h"
#include "emote_motion/widget/em_scene_player.h"

#include <stddef.h>
#include <stdint.h>

/* Full native EMS1 playback (front actions, talk lip-sync, gaze pointer, channel
 * overrides, 360-degree turns, side-walk/run locomotion, and live wardrobe thumbnails)
 * from XIP-mapped EMS1 bundles in the assets partition. */
struct Ems1Avatar {
    ~Ems1Avatar() { Close(); }

    bool Open(const void* data, size_t size, const char* skin);
    void Close();

    bool ready() const { return player_ != nullptr && player_->asset != nullptr; }
    const em_scene_asset_t* asset() const { return player_ != nullptr ? player_->asset : nullptr; }
    bool has_turn() const { return has_turn_; }
    bool has_side_walk() const { return has_side_walk_; }
    bool has_speak() const { return has_speak_; }

    bool SupportsClip(const char* clip_id) const;
    bool SetAction(const char* action_id, uint32_t fade_ms);
    const char* CurrentAction() const { return front_action_[0] ? front_action_ : "idle"; }

    void SetChannelOverride(const char* channel_id, float value, float weight = 1.0f);
    void ClearChannelOverride(const char* channel_id);
    void ClearAllOverrides();

    void SetPointer(float x, float y, bool pressed);
    void SetTalkLevel(float level);
    void SetView(float x, float y, float scale);
    void Step(float dt_s);

    bool Draw(uint16_t* fb, int width, int height, float x, float y, float scale, float yaw,
              bool side, bool run, bool right, float dt_s, float talk);

    struct ThumbnailSpec {
        const char* skin;
        avatar_background::Palette palette;
        uint16_t* dst;
    };
    static size_t RenderThumbnails(const void* data, size_t size, const ThumbnailSpec* specs,
                                   size_t count, int width, int height);

private:
    static constexpr size_t kMaxOverrides = 32;
    struct ChannelOverride {
        char id[24] = {};
        float value = 0.0f;
        float weight = 0.0f;
        bool active = false;
    };

    bool SwitchView(float view_yaw);
    void ApplyOverridesToPlayer();

    em_scene_bundle_t* bundle_ = nullptr;
    em_canvas_t* canvas_ = nullptr;
    em_scene_player_t* player_ = nullptr;
    em_scene_player_t* spare_ = nullptr;
    const void* data_ = nullptr;
    size_t size_ = 0;
    char skin_[8] = {};
    char front_action_[24] = "idle";
    uint32_t front_fade_ms_ = 260;
    char active_clip_[24] = {};
    const em_scene_asset_t* clip_asset_ = nullptr;
    bool has_turn_ = false;
    bool has_side_walk_ = false;
    bool has_speak_ = false;
    bool in_front_mode_ = true;
    float view_x_ = 240.0f;
    float view_y_ = 252.0f;
    float view_scale_ = 0.95f;
    float ptr_x_ = 240.0f;
    float ptr_y_ = 240.0f;
    bool ptr_pressed_ = false;
    float talk_ = 0.0f;
    ChannelOverride overrides_[kMaxOverrides]{};
};
