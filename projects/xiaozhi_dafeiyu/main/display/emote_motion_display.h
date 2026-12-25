#ifndef EMOTE_MOTION_DISPLAY_H
#define EMOTE_MOTION_DISPLAY_H

struct Ems1Avatar;

#include "avatar_background.h"
#include "display.h"
#include "lvgl_display/dynamic_glyph_cache.h"
#include "lvgl_display/lvgl_font.h"

#include <esp_display_present.h>
#include <esp_iris.h>
#include <esp_lcd_panel_io.h>
#include <esp_lcd_panel_ops.h>
#include <esp_lcd_touch.h>
#include <freertos/FreeRTOS.h>
#if MOTION_RIG_IRIS_TOUCH_TEST
#include <freertos/queue.h>
#endif
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <lvgl.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

class EmoteMotionDisplay : public Display {
public:
    EmoteMotionDisplay(esp_lcd_panel_io_handle_t panel_io, esp_lcd_panel_handle_t panel,
                       int width, int height);
    ~EmoteMotionDisplay() override;

    void SetTouchHandle(esp_lcd_touch_handle_t touch) { touch_ = touch; }
    void SetLongPressCallback(std::function<void()> cb) { on_long_press_ = std::move(cb); }
    void SetTeSyncConfig(int gpio_num, uint32_t bus_freq_hz, uint8_t data_lines = 4) {
        te_gpio_ = gpio_num;
        te_bus_freq_hz_ = bus_freq_hz;
        te_data_lines_ = data_lines;
    }

    void SetupUI() override;
    void SetStatus(const char* status) override;
    bool SetEmotion(const char* emotion) override;
    void SetTalkLevel(float level) override;
    void SetChatMessage(const char* role, const char* content) override;
    void ShowNotification(const char* notification, int duration_ms = 3000) override;
    void SetPowerSaveMode(bool on) override;
    void UpdateStatusBar(bool update_all = false) override;
    bool SupportsGuiOperations() const override { return true; }
    bool SetTextFont(std::shared_ptr<LvglFont> text_font) override;
    bool AddTextGlyphs(const std::vector<TextGlyph>& glyphs, uint8_t bpp) override;
    void ClearTextGlyphs() override;
    bool SnapshotToJpeg(std::string& jpeg_data, int quality = 80) override;

    // Runtime avatar control APIs (thread-safe, used by MCP tools)
    bool PerformAction(const char* action_id, int duration_ms = 4500, uint32_t fade_ms = 280,
                       const char** accepted_action = nullptr);
    bool PlayActionSequence(std::string_view actions);
    static std::string GetSupportedActionsJson();
    bool SetPartsFromJson(const char* parts_json, int duration_ms = 5000, bool reset_others = false,
                          uint32_t fade_ms = 220, std::string* out_applied = nullptr,
                          std::string* out_error = nullptr);
    void ClearPartControls(uint32_t fade_ms = 260);
    void SetZoomPercent(int zoom_percent);
    int GetZoomPercent() const;
    std::string GetCurrentAction() const;
    bool SwitchAvatarMcp(const char* role_or_alias, const char* outfit_or_name,
                         std::string* out_message = nullptr, std::string* out_error = nullptr);
    bool LocomoteToPercent(int target_x_percent, const char* gait = "auto",
                           const char* arrive_action = nullptr, std::string* out_error = nullptr);
    bool SetMood(const char* mood, int intensity_percent = 75, int duration_ms = 12000,
                 std::string* out_error = nullptr);
    std::string GetAvatarStateJson() const;

protected:
    bool Lock(int timeout_ms = 0) override;
    void Unlock() override;

private:
    enum class BadgeState : uint8_t {
        kIdle = 0,
        kConnecting,
        kListening,
        kSpeaking,
        kWifiConfig,
        kUpdating,
        kAlert,
    };

    enum class UiPage : uint8_t {
        kNone = 0,
        kSettingsHome,
        kSettingsGuide,
        kSettingsRoles,
        kSettingsWardrobe,
        kSettingsWifi,
        kSettingsWifiKbd,
    };

    enum class KbdMode : uint8_t {
        kLower = 0,
        kUpper,
        kSymbol,
    };

    struct ScannedAp {
        std::string ssid;
        int8_t rssi = -100;
        bool secured = true;
    };

    static esp_err_t IrisScreenBegin(const esp_iris_media_desc_t* requested,
                                     esp_iris_media_desc_t* actual,
                                     uint32_t* total_size, void* user_ctx);
    static esp_err_t IrisScreenRead(uint32_t offset, uint8_t* out, size_t capacity,
                                    size_t* out_size, void* user_ctx);
    static void IrisScreenEnd(void* user_ctx);
#if MOTION_RIG_IRIS_TOUCH_TEST
    struct IrisPointerSample {
        uint16_t x;
        uint16_t y;
        uint8_t phase;
    };
    static esp_err_t IrisPointerRpc(const esp_iris_rpc_request_t* request, uint8_t* response,
                                   size_t capacity, size_t* response_size, void* user_ctx);
    bool ReadIrisPointer(esp_lcd_touch_point_data_t* point, uint8_t* count, int64_t now_us);
#endif

    // IDs are part of the persisted voice combo format.
    enum class AvatarSequenceAction : uint8_t {
        Turn = 0, Dance = 1, Wave = 2, Hop = 3, Cheer = 4, Bow = 5, Nod = 6, None = 7
    };
    struct AvatarSequenceClip {
        const char* name;
        int duration_ms;
    };
    AvatarSequenceClip GetAvatarSequenceClip(AvatarSequenceAction action) const;
    bool RequestAvatarTurn(uint8_t rounds);
    bool QueueAvatarSequence(uint16_t packed);
    void QueueAvatarVoiceCommand(const char* transcript);
    bool QueueAvatarGreeting();
    void SaveNamedVoiceCombo(std::string_view name);
    bool QueueNamedVoiceCombo(std::string_view name);
    bool PlayAvatarSequenceAction(AvatarSequenceAction action, bool from_voice, bool baseline = false);
    void StepAvatarVoiceActions(float dt, bool can_play);
#if MOTION_RIG_DAFEIYU_TURN_TEST
    static esp_err_t IrisTurnTestRpc(const esp_iris_rpc_request_t* request, uint8_t* response,
                                    size_t capacity, size_t* response_size, void* user_ctx);
    void PlayDafeiyuTestTap();
    void BeginGestureFrameRun(const char* name, int duration_ms, bool baseline);
    void FinishGestureFrameRun(int64_t now_us);
    struct GestureFrameRun {
        const char* name = nullptr;
        int64_t start_us = 0;
        int64_t deadline_us = 0;
        int64_t last_commit_us = 0;
        int64_t max_gap_us = 0;
        int64_t render_us = 0;
        int64_t present_us = 0;
        uint64_t submitted_bytes = 0;
        unsigned over_budget = 0;
        unsigned skipped = 0;
        unsigned frames = 0;
        unsigned missed = 0;
        unsigned speaking = 0;
        unsigned audible = 0;
        bool baseline = false;
    };
    GestureFrameRun gesture_frame_run_;
    std::atomic<uint8_t> iris_gesture_request_{0};
    std::atomic<uint8_t> iris_motion_request_{0};
    bool solid_background_for_test_ = false;
    std::atomic<bool> lingya_side_turn_pending_{false};
    size_t dafeiyu_test_tap_index_ = 0;
#endif
    std::unique_ptr<Ems1Avatar> ems1_avatar_;
    std::atomic<uint8_t> avatar_turn_request_{0};
    std::atomic<uint16_t> pending_voice_sequence_{0};
    std::atomic<uint16_t> last_completed_voice_combo_{0};
    std::atomic<bool> voice_combo_active_{false};
    uint16_t voice_combo_original_ = 0;
    uint16_t voice_combo_remaining_ = 0;
    AvatarSequenceAction voice_combo_step_ = AvatarSequenceAction::None;
    float voice_combo_clip_time_left_ = 0.0f;
    unsigned voice_combo_step_number_ = 0;
    int64_t voice_action_lock_until_us_ = 0;  // Protected by state_mux_.

    static void RenderTaskEntry(void* arg);
    void RenderTaskLoop();
    void LoadRoleAppearance(const char* role_id);
    void ResetNewRolePose();
    void DrawAvatarBackground();
    void PlayAvatarWalk(int64_t now_us);
    void UpdateWalk(int64_t now_us);
    float ClampWalkCenterX(float x) const;
    void ResetWalkFollowState(int64_t now_us);
    void UpdateWalkFollow(float dt, int64_t now_us, bool allow_walk);
    void ApplyTouchInput(int64_t now_us);
    float ViewCenterYForScale(float scale) const;
    void UpdateViewSmooth(float dt);
    void DrawOverlayHud(float time_s, int64_t now_us);
    void DrawPillBatteryRing(int pill_x, int pill_y, int pill_w, int pill_h, int pct,
                             bool available, bool charging, float time_s, uint8_t sr, uint8_t sg,
                             uint8_t sb);
    void DrawGearButton(int cx, int cy, int r);
    void DrawWardrobeIcon(int x, int y, lv_color_t color);
    void DrawWardrobeButton(const lv_font_t* font, const lv_area_t& area, const char* text);
    void PrepareHomeWardrobeButton(const lv_font_t* font);
    void DrawSettingsOverlay(int64_t now_us);
    void DrawBackArrowButton();
    void DrawSettingsHeader(const lv_font_t* font, const char* title);
    void DrawSettingsCard(int y1, int y2);
    void DrawSettingsHome(const lv_font_t* font);
    void DrawSettingsGuide(const lv_font_t* font);
    void DrawSettingsRoles(const lv_font_t* font);
    void DrawSettingsWardrobe(const lv_font_t* font);
    void LoadWardrobeCatalog();
    void LoadWardrobeThumbnails();
    void ReleaseWardrobeThumbnails();
    int WardrobeMaxScrollY() const;
    void ScrollWardrobeToOutfit(unsigned outfit);
    unsigned FindOutfit(std::string_view role, std::string_view id) const;
    void DrawRoleSwitchModal(const lv_font_t* font);
    void DrawSettingsWifi(const lv_font_t* font);
    void DrawSettingsWifiKbd(const lv_font_t* font);
    bool SwitchAvatarRig(const char* role_id);
    bool StartRoleSwitchAsync(const char* role_id, const char* role_name, int outfit = -1);
    bool ApplyOutfit(const char* role_id, unsigned outfit, bool persist = false);
    static void WardrobeTaskEntry(void* arg);
    static void RoleSwitchTaskEntry(void* arg);
    void RoleSwitchTaskRun();
    void ApplyRigActionSafe(const char* action_id, uint32_t fade_ms);
    void OpenSettings();
    void OpenSettingsMenu(UiPage page);
    void OpenWardrobe();
    void CloseSettings();
    void RefreshSettingsFromSystem();
    void RefreshWifiSnapshot();
    void StartAsyncWifiScan();
    static void WifiScanTaskEntry(void* arg);
    void ConnectWifiAsync(const std::string& ssid, const std::string& password);
    void SwitchSavedWifiAsync(const std::string& ssid);
    void StartWifiSelection(const std::string& ssid, const std::string* password);
    void DeleteSavedWifi(const std::string& ssid);
    void ApplyVolumeValue(int vol, bool persist);
    void ApplyBrightnessValue(int bri, bool persist);
    void SetSettingsMsg(const char* msg, int duration_ms = 2600);
    void HandleSettingsTouchPress(int16_t x, int16_t y);
    void HandleSettingsTouchMove(int16_t x, int16_t y, int64_t now_us);
    void HandleSettingsTouchRelease(int16_t x, int16_t y, bool moved_far, int64_t now_us);
    void HandleSettingsTap(int16_t x, int16_t y);
    void RequestAction(const char* action_id, uint32_t fade_ms);
    enum class AvatarActionSource { Mcp, Touch, Voice };
    bool QueueTimedAvatarAction(const char* action_id, int duration_ms, uint32_t fade_ms,
                                AvatarActionSource source);
    void PlayLingyaClip(size_t index, AvatarActionSource source, bool baseline = false);
    void SetBannerText(const char* text, int duration_ms, bool is_alert);
    void ClearBannerText();

    enum class AvatarMood : uint8_t {
        kNeutral = 0,
        kHappy,
        kShy,
        kThink,
        kSad,
        kAngry,
        kSleepy,
        kCurious,
        kProud,
    };
    enum class WalkGait : uint8_t {
        kAuto = 0,
        kWalk,
        kRun,
    };
    enum class TouchZone : uint8_t {
        kOutside = 0,
        kHead,
        kFaceLeft,
        kFaceCenter,
        kFaceRight,
        kTorso,
        kLower,
    };
    struct TouchPartOp {
        size_t slot_idx;
        const char* channel_id;
        float value;
    };
    TouchZone ClassifyTouchZone(int16_t x, int16_t y) const;
    void ApplyTouchPartBurst(const TouchPartOp* ops, size_t count, int duration_ms, uint32_t fade_ms);
    void ApplyMoodOverrides(AvatarMood mood, float intensity, uint32_t fade_ms);
    void ClearMoodOverrides(uint32_t fade_ms);
    void UpdateDizzy(int64_t now_us);
    void SyncReportedRole(const char* role_id);

    esp_lcd_panel_io_handle_t panel_io_ = nullptr;
    esp_lcd_panel_handle_t panel_ = nullptr;
    esp_lcd_touch_handle_t touch_ = nullptr;
    esp_display_presenter_t* presenter_ = nullptr;
    int te_gpio_ = -1;
    uint32_t te_bus_freq_hz_ = 0;
    uint8_t te_data_lines_ = 4;
    std::function<void()> on_long_press_;

    SemaphoreHandle_t io_mutex_ = nullptr;
    SemaphoreHandle_t fb_mutex_ = nullptr;
    SemaphoreHandle_t font_mutex_ = nullptr;
    TaskHandle_t render_task_ = nullptr;

    uint16_t* pingpong_fb_[2] = {nullptr, nullptr};
    uint8_t pingpong_draw_idx_ = 0;
    bool pingpong_ready_ = false;
    bool render_fb_swapped_ = false;
    SemaphoreHandle_t pingpong_dma_sem_ = nullptr;
    uint64_t pingpong_submitted_id_ = 0;
    uint64_t pingpong_quiesced_id_ = 0;
    std::atomic<uint64_t> pingpong_inflight_id_{0};
    std::atomic<uint64_t> pingpong_completed_id_{0};
    static bool OnPingPongTransDone(esp_lcd_panel_io_handle_t panel_io,
                                    esp_lcd_panel_io_event_data_t* edata, void* user_ctx);
    bool PingPongQuiesce(uint32_t timeout_ms);

    struct WardrobeOutfit {
        std::string id;
        std::string name;
        std::string scene_file;
        std::string scene_skin;
        uint16_t background = 0xffdd;
        avatar_background::Palette gradient = {0xfff9ed, 0xe8cba8};
    };
    using AssetCopy = std::unique_ptr<void, decltype(&std::free)>;
    uint16_t background_color_ = 0xd6fd;
    float turn_yaw_ = 0.0f;
    bool walk_dragging_ = false;
    bool walk_facing_right_ = true;
    float walk_target_cx_ = 240.0f;
    float walk_stride_phase_ = 0.0f;
    float walk_move_blend_ = 0.0f;
    float walk_run_blend_ = 0.0f;
    float walk_drag_speed_px_s_ = 0.0f;
    float walk_bob_y_ = 0.0f;
    float walk_sway_yaw_ = 0.0f;
    int64_t walk_last_activity_us_ = 0;
    int64_t walk_last_touch_us_ = 0;
    int16_t walk_last_touch_x_ = 240;
    int64_t walk_start_us_ = 0;
    bool walk_has_overrides_ = false;
    uint16_t* render_fb_ = nullptr;
    uint16_t* presented_fb_ = nullptr;  // optional PSRAM history for changed-row submission
    uint16_t* background_tiles_ = nullptr;
    uint16_t* capture_fb_ = nullptr;
    size_t fb_bytes_ = 0;
    bool iris_screen_registered_ = false;
#if MOTION_RIG_IRIS_TOUCH_TEST
    QueueHandle_t iris_pointer_queue_ = nullptr;
    IrisPointerSample iris_pointer_{};
    int64_t iris_pointer_expires_us_ = 0;
#endif

    // LVGL HUD rendering objects (canvas points directly to render_fb_)
    lv_display_t* lv_disp_ = nullptr;
    uint16_t* lv_dummy_buf_ = nullptr;
    lv_obj_t* hud_canvas_ = nullptr;
    AssetCopy home_wardrobe_pixels_{nullptr, &std::free};
    lv_image_dsc_t home_wardrobe_image_{};
    bool home_wardrobe_dirty_ = true;
    std::shared_ptr<LvglFont> text_font_;
    std::unique_ptr<DynamicGlyphCache> dynamic_glyph_cache_;
    lv_layer_t hud_layer_{};
    lv_draw_rect_dsc_t rect_dsc_{};
    lv_draw_label_dsc_t label_dsc_{};
    char hud_label_buf_[48] = {};
    char hud_banner_buf_[256] = {};

    portMUX_TYPE state_mux_ = portMUX_INITIALIZER_UNLOCKED;
    char target_action_[24] = "idle";
    char fallback_action_[24] = "idle";
    uint32_t target_fade_ms_ = 280;
    uint32_t action_seq_ = 0;
    uint32_t front_action_seq_ = 0;
    uint32_t applied_action_seq_ = 0;
    bool mcp_action_persistent_ = false;
    int64_t mcp_action_lock_until_us_ = 0;

    static constexpr size_t kMaxPartSlots = 32;
    struct PartSlot {
        const char* channel_id = nullptr;
        bool has_pending = false;
        float pending_val = 0.0f;
        uint32_t pending_fade_ms = 220;
    };
    PartSlot part_slots_[kMaxPartSlots]{};
    bool part_clear_all_pending_ = false;
    uint32_t part_clear_fade_ms_ = 260;
    bool part_override_persistent_ = false;
    int64_t part_override_expire_us_ = 0;

    float pending_zoom_scale_ = 0.85f;
    uint32_t zoom_seq_ = 0;
    uint32_t applied_zoom_seq_ = 0;
    std::atomic<int> reported_zoom_percent_{85};

    char status_label_[48] = "READY";
    char banner_text_[256] = "";
    int64_t banner_set_us_ = 0;
    int64_t banner_expire_us_ = 0;  // 0 = persistent while in alert/wifi mode
    bool banner_is_alert_ = false;

    std::atomic<float> target_talk_level_{0.0f};
    std::atomic<bool> power_save_{false};
    std::atomic<bool> stop_requested_{false};
    std::atomic<uint8_t> badge_state_{static_cast<uint8_t>(BadgeState::kIdle)};
    std::atomic<int> battery_level_{100};
    std::atomic<bool> battery_charging_{false};
    std::atomic<bool> battery_available_{false};
    int64_t last_battery_poll_us_ = 0;

    std::atomic<int> volume_percent_{70};
    std::atomic<int> brightness_percent_{80};
    int last_pill_x_ = 165;
    int last_pill_w_ = 150;

    UiPage ui_page_ = UiPage::kNone;
    UiPage settings_menu_parent_ = UiPage::kSettingsHome;
    UiPage wardrobe_parent_ = UiPage::kNone;
    KbdMode kbd_mode_ = KbdMode::kLower;
    bool pw_visible_ = false;
    bool active_slider_vol_ = false;
    bool active_slider_bri_ = false;
    int64_t last_hw_apply_us_ = 0;
    int wifi_scroll_y_ = 0;
    int roles_scroll_y_ = 0;
    int16_t list_drag_prev_y_ = 0;
    std::string active_role_id_ = "dafeiyu";
    struct Wardrobe {
        std::vector<WardrobeOutfit> outfits;
        std::atomic<unsigned> selected{0};
    };
    static constexpr size_t kMaxRoles = 3;
    Wardrobe wardrobes_[kMaxRoles];
    Wardrobe& WardrobeFor(std::string_view role);
    const Wardrobe& WardrobeFor(std::string_view role) const;
    struct WardrobeThumb {
        lv_image_dsc_t image{};
        AssetCopy pixels{nullptr, &std::free};
    };
    unsigned wardrobe_selection_ = 0;
    int wardrobe_scroll_y_ = 0;
    float wardrobe_scroll_vel_ = 0.0f;
    int64_t wardrobe_last_drag_us_ = 0;
    std::vector<WardrobeThumb> wardrobe_thumbs_;
    int role_switch_outfit_ = -1;
    TaskHandle_t wardrobe_task_ = nullptr;
    int64_t role_switch_requested_us_ = 0;
    std::atomic<bool> rig_has_speak_{false};
    std::atomic<bool> sleeve_salute_ready_{false};
    std::atomic<bool> role_switching_{false};
    std::atomic<bool> role_switch_failed_{false};
    std::atomic<uint8_t> role_switch_stage_{0};
    std::atomic<int> role_switch_target_pct_{0};
    float role_switch_visual_pct_ = 0.0f;
    int64_t role_switch_done_us_ = 0;
    std::string role_switch_target_id_;
    std::string role_switch_target_name_;
    std::string wifi_target_ssid_;
    std::string wifi_pw_buf_;
    std::string settings_msg_;
    int64_t settings_msg_expire_us_ = 0;

    std::mutex wifi_ui_mutex_;
    std::vector<std::string> wifi_saved_ssids_;
    std::vector<ScannedAp> wifi_scanned_aps_;
    std::string wifi_connected_ssid_;
    std::atomic<bool> wifi_scanning_{false};
    std::atomic<bool> wifi_connecting_{false};
    enum class WifiSelectionResult { None, Connected, Failed };
    std::atomic<WifiSelectionResult> wifi_selection_result_{WifiSelectionResult::None};
    enum class WifiScanResult { None, Success, Busy, Failed };
    std::atomic<WifiScanResult> wifi_scan_result_{WifiScanResult::None};
    std::atomic<int> wifi_scan_count_{0};

    // Touch gesture tracking (render task only)
    bool was_pressed_ = false;
    int64_t press_start_us_ = 0;
    int16_t press_start_x_ = 0;
    int16_t press_start_y_ = 0;
    int16_t last_touch_x_ = 240;
    int16_t last_touch_y_ = 240;
    bool moved_far_ = false;
    bool long_press_fired_ = false;
    uint8_t tap_reaction_idx_ = 0;
    int64_t last_tap_us_ = 0;
    TouchZone touch_zone_ = TouchZone::kOutside;
    bool touch_head_rub_fired_ = false;
    uint8_t head_pat_count_ = 0;
    int64_t last_head_pat_us_ = 0;
    uint8_t closeup_react_idx_ = 0;
    uint8_t rapid_tap_count_ = 0;
    int64_t rapid_tap_last_us_ = 0;
    bool tickle_flee_active_ = false;
    int16_t tickle_flee_from_x_ = 240;
    uint8_t recent_spin_count_ = 0;
    int64_t last_spin_us_ = 0;
    bool dizzy_pending_after_turn_ = false;
    int64_t dizzy_start_us_ = 0;
    int64_t dizzy_until_us_ = 0;

    // MCP switch / locomote / mood state
    bool mcp_switch_pending_ = false;
    char mcp_switch_role_id_[16] = {};
    char mcp_switch_role_name_[24] = {};
    int mcp_switch_outfit_ = -1;
    int64_t last_mcp_switch_us_ = 0;

    bool mcp_walk_pending_ = false;
    int mcp_walk_target_pct_ = 50;
    WalkGait mcp_walk_gait_ = WalkGait::kAuto;
    char mcp_walk_pending_arrive_[24] = {};
    char mcp_walk_arrive_action_[24] = {};
    WalkGait walk_gait_mode_ = WalkGait::kAuto;
    bool walk_hold_extended_ = false;
    bool mcp_walk_active_ = false;
    std::atomic<bool> mcp_walk_in_flight_{false};

    AvatarMood active_mood_ = AvatarMood::kNeutral;
    float mood_intensity_ = 0.75f;
    int64_t mood_expire_us_ = 0;
    bool mood_dirty_ = false;
    bool mood_applied_ = false;

    std::atomic<uint8_t> reported_role_index_{0};
    std::atomic<int> reported_x_percent_{50};
    std::atomic<uint8_t> reported_facing_{0};
    std::atomic<uint8_t> reported_mood_{0};
    std::atomic<bool> reported_ui_open_{false};
    std::atomic<bool> side_walk_ready_atomic_{false};

    // View & two-finger pinch-zoom state (render task only)
    float default_view_cx_ = 240.0f;
    float default_view_cy_ = 230.4f;
    float view_cx_ = 240.0f;
    float view_cy_ = 230.4f;
    float view_scale_ = 0.95f;
    float target_view_scale_ = 0.95f;
    bool view_reset_animating_ = false;
    bool pinch_active_ = false;
    bool suppress_single_touch_ = false;
    float pinch_start_dist_ = 0.0f;
    float pinch_start_scale_ = 0.95f;
};

#endif
