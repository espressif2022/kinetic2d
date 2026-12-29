#pragma once

#include "../../common/lcd_frame_present.h"
#include "../../common/showcase_playback.h"
#include "assets_mmap.h"
#include "avatar_background.h"
#include "emote_motion.h"
#include "emote_motion/widget/em_prop_scene.h"
#include "emote_motion/widget/em_scene_loader.h"
#include "emote_motion/widget/em_scene_locomotion.h"
#include "emote_motion/widget/em_scene_player.h"
#include "roster_picker.h"
#include "stage_turn.h"
#include "parallax_follow.h"
#include "stage_viewport.h"

#include <driver/i2c_master.h>
#include <bmi270_api.h>
#include <esp_iris.h>
#include <esp_iris_service_profiles.h>
#include <esp_lcd_panel_io.h>
#include <esp_lcd_panel_ops.h>
#include <esp_lcd_touch.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <lvgl.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

class RosterApp {
public:
    RosterApp() = default;
    ~RosterApp();

    bool Init();
    void Run();

private:
    struct OpeningAction {
        std::string id;
        std::string label;
    };

    struct CarryLookSegment {
        float from_x = 240.0f;
        float to_x = 240.0f;
        float speed_px_s = 78.0f;
        float pause_s = 1.3f;
        bool run = false;
        std::string pause_clip;
        float settle_s = 0.0f;

        bool operator==(const CarryLookSegment&) const = default;
    };

    struct StepLiftScales {
        float walk = 1.0f;
        float run = 1.0f;
        float dance_steps = 1.0f;
    };

    enum class StepLift : uint8_t { kDefault, kWalk, kRun, kDanceSteps };

    struct ModelEntry {
        std::string role_id;
        std::string role_name;
        std::string outfit_id;
        std::string outfit_name;
        std::string display_name;
        std::string prop_file;
        std::string scene_file;
        std::string scene_skin;
        std::vector<OpeningAction> opening_actions;
        std::vector<CarryLookSegment> carry_look_segments;
        StepLiftScales step_lift_scales;
        bool prop_required = false;
        bool carry_look = false;
        bool curated_front_actions = false;
        bool bilinear = false;
        bool parallax = false;
        bool floor_shadow = true;
        float default_scale = kDefaultScale;
        avatar_background::Palette palette{0xecf4ff, 0xaabfdf};
    };

    enum class ActionKind : uint8_t {
        kFront = 0,
        kTurn360,
        kSideWalk,
        kSideRun,
        kCarryLook,
        kDetachedProp,
    };

    struct ActionItem {
        ActionKind kind = ActionKind::kFront;
        std::string id;
        std::string label;
    };

    bool InitBoardAndDisplay();
    bool InitTouch();
    bool InitLvgl();
    void InitRosterControls(lv_obj_t* screen, const lv_font_t* font);
    void ApplyStageViewport();
    void ApplyNativeSceneView(float cx);
    void SetParallax(bool enabled);
    bool DrawParallax(float dt);
    bool parallax_ = false;
    bool tilt_centered_ = false;
    bmi270_handle_t imu_ = nullptr;
    bool imu_active_ = false;
    float gravity_center_[3]{};
    ParallaxFollow follow_;
    float CurrentDefaultScale() const;
    bool CurrentFloorShadow() const;
    float CurrentStageFloorY() const;
    float CurrentNativeFloorY(float viewbox_h) const;
    bool AnyModalOpen() const { return roster_picker_.IsOpen() || action_drawer_.IsOpen(); }
    void SetPureMode(bool enabled);
    void UpdateLockVisual(bool locked);
    void UpdateZoomChip();
    float CurrentActionProgress(int64_t now_us) const;
    void UpdateHudProgress(int64_t now_us, bool force);
    bool DrawScene();
    bool DrawNativePose(float cx, float yaw, const em_scene_pose_edit_t* edit = nullptr);
    bool BuildCatalog();
    bool LoadNativeScene(const ModelEntry& m);
    bool SwitchNativeView(float angle);
    void UnloadNativeScene();
    const char* NeutralClipId() const;
    float CurrentElevationPx() const;
    void ResetStagePointer();
    void ResumeStageTurn(int64_t now_us);
    bool AdvancePlayerScaled(float dt_s);
    void ApplyStepLift(StepLift lift);
    bool EnterLocoMovePhase(float from_x, float to_x, float speed_px_s, bool run);
    void EnterLocoTurnPhase(float from_yaw, float to_yaw, float dur_s, bool into_move);
    void KeepLocoFeetPlanted();
    void ApplyLocoTurnYaw(float yaw);
    void EnterLocoSettlePhase();
    void EnterLocoPausePhase(const CarryLookSegment& seg);
    bool LoadModel(size_t index, bool preserve_action = true);
    void UnloadCurrentModel(bool keep_native_scene = false);
    void StartAction(size_t action_index);
    void AdvanceActionOrModel();
    bool FinishedNativeAction(const ActionItem& action, float elapsed_s, float fallback_s) const;
    bool StepAndRenderFrame(int64_t now_us, float dt_s);
    void CompositeUiToRenderFb();
    void UpdateHudText(bool force);
    void RenderLoop();
    static bool OnColorTransDone(esp_lcd_panel_io_handle_t io,
                                 esp_lcd_panel_io_event_data_t* event, void* arg);
    static void LvglFlushCb(lv_display_t* disp, const lv_area_t* area, uint8_t* px_map);
    static void LvglTouchReadCb(lv_indev_t* indev, lv_indev_data_t* data);
    static void OnOpenPicker(lv_event_t* e);
    static void OnModelLockChanged(lv_event_t* e);
    static void OnTogglePureMode(lv_event_t* e);
    static void OnPrevAction(lv_event_t* e);
    static void OnNextAction(lv_event_t* e);
    static void OnOpenActionDrawer(lv_event_t* e);
    static void OnHudLongPress(lv_event_t* e);
    static void OnResetZoom(lv_event_t* e);
    static void OnStageTouch(lv_event_t* e);

    static esp_err_t IrisScreenBegin(const esp_iris_media_desc_t* requested,
                                     esp_iris_media_desc_t* actual, uint32_t* total_size,
                                     void* user_ctx);
    static esp_err_t IrisScreenRead(uint32_t offset, uint8_t* out, size_t capacity,
                                    size_t* out_size, void* user_ctx);
    static void IrisScreenEnd(void* user_ctx);
    static esp_err_t IrisPointerRpc(const esp_iris_rpc_request_t* request, uint8_t* response,
                                    size_t response_capacity, size_t* response_size,
                                    void* user_ctx);

    static constexpr int kWidth = 480;
    static constexpr int kHeight = 480;
    static constexpr float kDefaultScale = 0.85f;
    static constexpr float kMaxDefaultScale = 1.0f;
    static constexpr float kCenterX = 240.0f;
    static constexpr float kFloorY = 400.0f;
    static constexpr float kNativeFloorY = 418.0f;
    static constexpr float kPropFloorY = 409.0f;
    static_assert(kMaxDefaultScale * StageViewport::kMaxZoom <= EM_SCENE_MAX_VIEW_SCALE);

    bool is_v1_0_ = false;
    AssetsMmap assets_;

    esp_lcd_panel_io_handle_t panel_io_ = nullptr;
    esp_lcd_panel_handle_t panel_ = nullptr;
    i2c_master_bus_handle_t i2c_bus_ = nullptr;
    esp_lcd_panel_io_handle_t touch_io_ = nullptr;
    esp_lcd_touch_handle_t touch_ = nullptr;

    SemaphoreHandle_t dma_done_sem_ = nullptr;
    SemaphoreHandle_t fb_mutex_ = nullptr;
    uint16_t* pingpong_fb_[2] = {nullptr, nullptr};
    uint16_t* render_fb_ = nullptr;
    int draw_idx_ = 0;
    lcd_frame_present_t display_frames_{};
    ShowcasePlayback playback_;
    bool action_ready_ = false;
#ifdef K2D_SHOWCASE_FAULT_TEST
    void CheckRecoveryTransitions();
    bool inject_start_failure_ = false;
#endif
    std::atomic<unsigned> iris_lock_timeouts_{0}, iris_frames_{0}, iris_frames_during_load_{0};
    std::atomic<bool> loading_model_{false};
    unsigned model_errors_ = 0, action_skips_ = 0, view_errors_ = 0;
    size_t fb_bytes_ = 0;

    uint16_t* background_tiles_ = nullptr;
    uint32_t* ui_fb_ = nullptr;
    std::array<int16_t, kHeight> ui_row_x0_{};
    std::array<int16_t, kHeight> ui_row_x1_{};

    lv_display_t* lv_disp_ = nullptr;
    lv_indev_t* lv_indev_ = nullptr;
    lv_font_t* ui_font_ = nullptr;
    lv_obj_t* picker_btn_ = nullptr;
    lv_obj_t* roster_dot_ = nullptr;
    lv_obj_t* roster_title_ = nullptr;
    RosterPicker roster_picker_;
    ActionDrawer action_drawer_;
    lv_obj_t* model_lock_btn_ = nullptr;
    lv_obj_t* lock_shackle_ = nullptr;
    lv_obj_t* lock_body_ = nullptr;
    lv_obj_t* pure_mode_btn_ = nullptr;
    lv_obj_t* hud_box_ = nullptr;
    lv_obj_t* hud_prev_btn_ = nullptr;
    lv_obj_t* hud_next_btn_ = nullptr;
    lv_obj_t* hud_meta_label_ = nullptr;
    lv_obj_t* hud_progress_fill_ = nullptr;
    lv_obj_t* zoom_reset_btn_ = nullptr;
    lv_obj_t* zoom_reset_label_ = nullptr;
    StageViewport stage_viewport_{kWidth, kHeight};
    StageTurn stage_turn_;
    bool pure_mode_ = false;
    bool show_fps_ = false;
    bool hud_center_long_pressed_ = false;
    int last_hud_turn_deg_ = -1;
    int last_progress_px_ = -1;
    int64_t last_progress_update_us_ = 0;

    std::vector<ModelEntry> models_;
    size_t current_model_ = 0;
    std::atomic<int> pending_model_{-1};
    std::atomic<bool> model_locked_{false};

    std::unique_ptr<em_prop_scene_t, decltype(&em_prop_scene_destroy)> prop_scene_{
        nullptr, &em_prop_scene_destroy};

    em_canvas_t* scene_canvas_ = nullptr;
    em_scene_bundle_t* scene_bundle_ = nullptr;
    struct ScenePlayerDeleter {
        void operator()(em_scene_player_t* player) const {
            em_scene_player_deinit(player);
            delete player;
        }
    };
    using ScenePlayer = std::unique_ptr<em_scene_player_t, ScenePlayerDeleter>;
    ScenePlayer scene_player_;
    bool native_has_side_walk_ = false;
    bool native_has_turn_ = false;
    float native_view_yaw_ = 0.0f;
    std::string loaded_scene_file_;
    std::string native_skin_;

    enum class LocoPhase : uint8_t {
        kIdle = 0,
        kTurnIn,
        kMove,
        kSettle,
        kTurnOut,
        kPause,
    };
    LocoPhase loco_phase_ = LocoPhase::kIdle;
    size_t loco_seg_idx_ = 0;
    float loco_phase_elapsed_s_ = 0.0f;
    float loco_turn_from_yaw_ = 0.0f;
    float loco_turn_to_yaw_ = 90.0f;
    float loco_turn_dur_s_ = 0.30f;
    float loco_cur_yaw_ = 0.0f;
    float loco_cur_x_ = kCenterX;
    float loco_clip_dur_s_ = 1.0f;
    float loco_pause_dur_s_ = 1.3f;
    StepLift step_lift_ = StepLift::kDefault;
    float loco_settle_initial_swing_ = 0.0f;
    em_scene_locomotion_info_t loco_info_{};
    em_scene_locomotion_plan_t loco_plan_{};

    std::vector<ActionItem> actions_;
    size_t current_action_ = 0;
    int64_t action_start_us_ = 0;
    int64_t prop_settle_start_us_ = 0;

    float fps_ = 0.0f;
    uint32_t previous_completed_ = 0;
    int64_t fps_window_start_us_ = 0;
    int64_t last_hud_update_us_ = 0;
    size_t last_hud_model_ = SIZE_MAX;
    size_t last_hud_action_ = SIZE_MAX;

    uint16_t* iris_snapshot_fb_ = nullptr;
    size_t iris_snapshot_bytes_ = 0;
    uint16_t iris_snapshot_width_ = 0;
    std::atomic<uint16_t> iris_input_width_{kWidth};
    std::atomic<int> iris_ready_idx_{-1};

    struct RemoteTouchEvent {
        int16_t x = 0;
        int16_t y = 0;
        bool pressed = false;
    };
    portMUX_TYPE remote_touch_lock_ = portMUX_INITIALIZER_UNLOCKED;
    std::array<RemoteTouchEvent, 32> remote_touch_queue_{};
    size_t remote_touch_head_ = 0;
    size_t remote_touch_tail_ = 0;
    size_t remote_touch_count_ = 0;
    bool remote_touch_active_ = false;
    int16_t remote_touch_x_ = 0;
    int16_t remote_touch_y_ = 0;
    enum class PinchTouch { kNone, kTracking, kWaitForRelease };
    PinchTouch pinch_touch_ = PinchTouch::kNone;
    int64_t stage_press_us_ = 0;
    int64_t stage_last_tap_us_ = 0;
    lv_point_t stage_press_point_{};
    lv_point_t stage_last_point_{};
    lv_point_t stage_last_tap_point_{};
    bool stage_press_moved_ = false;
    float ambient_time_s_ = 0.0f;
};
