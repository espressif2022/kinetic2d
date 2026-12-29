#ifndef LIVE_STAGE_APP_H
#define LIVE_STAGE_APP_H

#include "bsp/esp_mosaico.h"
#include <driver/i2c_master.h>
#include <esp_iris.h>
#include <esp_lcd_panel_io.h>
#include <esp_lcd_panel_ops.h>
#include <esp_lcd_touch.h>
#include <esp_mmap_assets.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <lvgl.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "../../common/lcd_frame_present.h"
#include "stage_audio.h"
#include "stage_fx.h"
#include "stage_preferences.h"
#include "stage_vmd.h"

#define STAGE_DISPLAY_WIDTH          480
#define STAGE_DISPLAY_HEIGHT         480
#define STAGE_REMOTE_TOUCH_QUEUE_CAP 32

typedef struct {
    int16_t x;
    int16_t y;
    bool pressed;
} stage_remote_touch_t;

typedef struct {
    bool is_v1_0;
    esp_lcd_panel_io_handle_t panel_io;
    esp_lcd_panel_handle_t panel;
    i2c_master_bus_handle_t i2c_bus;
    esp_lcd_panel_io_handle_t touch_io;
    esp_lcd_touch_handle_t touch;

    SemaphoreHandle_t dma_done_sem;
    SemaphoreHandle_t fb_mutex;
    uint16_t *pingpong_fb[2];
    uint16_t *render_fb;
    uint32_t *ui_fb;
    size_t fb_bytes;
    int draw_idx;
    lcd_frame_present_t display_frames;

    int16_t ui_row_x0[STAGE_DISPLAY_HEIGHT];
    int16_t ui_row_x1[STAGE_DISPLAY_HEIGHT];

    lv_display_t *lv_disp;
    lv_indev_t *lv_indev;
    lv_obj_t *scene_screen;
    lv_obj_t *avatar_hitbox;
    lv_obj_t *status_pill;
    lv_obj_t *gear;
    lv_obj_t *stage_button;
    lv_obj_t *stage_screen;
    lv_obj_t *stage_labels[7];
    bool dual_role, alternate_role;
    uint16_t *graded_bg;
    int64_t free_start_us;
    int64_t dial_origin_us;
    int dial_minutes;
    bool dial_set;
    char dial_text[32];
    bool immersive;
    int64_t controls_until_us;
    lv_obj_t *status_text;
    lv_obj_t *hud_box;
    lv_obj_t *follow_dance;
    lv_obj_t *hud_meta_label;
    lv_obj_t *device_screen;
    lv_obj_t *device_back_label;
    lv_obj_t *device_title;
    lv_obj_t *device_language_label;
    lv_obj_t *device_language_buttons[2];
    lv_obj_t *device_vibe_label;
    lv_obj_t *preference_names[STAGE_PREF_LANGUAGE];
    lv_obj_t *preference_labels[STAGE_PREF_LANGUAGE];
    lv_obj_t *preference_sliders[STAGE_PREF_LANGUAGE];
    lv_font_t *ui_font;

    stage_preferences_t prefs;
    unsigned prefs_changed;
    int64_t prefs_changed_us;
    int64_t last_touch_us;
    int applied_brightness;
    bool screen_off;
    bool swallow_wake_touch;

    mmap_assets_handle_t assets;
    uint16_t *stage_bg;
    stage_audio_t audio;
    stage_fx_state_t fx;

    uint32_t bt_last_rev;
    bool bt_was_connected;
    bool bt_is_playing;
    char bt_last_title[96];
    char bt_pill_text[64];
    char bt_status_text[160];
    char hud_toast_text[160];
    int64_t hud_toast_until_us;
    char hud_last_text[160];
    int hud_touch_start_x;
    bool hud_touch_active;

    bool dragging;
    bool drag_rotating;
    bool manual_yaw;
    bool returning_to_dance;
    float grab_yaw;
    float display_yaw;
    int drag_start_x;
    int drag_start_y;
    int drag_x;
    int drag_y;
    float drag_blend;
    float pat_time_s;
    bool pat_active;
    bool pat_trigger;

    _Atomic int battery_sample;
    int battery_level;
    bool battery_charging;

    uint16_t *iris_snapshot_fb;
    size_t iris_snapshot_bytes;
    uint16_t iris_snapshot_width;
    _Atomic unsigned iris_lock_timeouts;
    _Atomic int iris_ready_idx;
    _Atomic bool iris_screen_active;
    _Atomic uint16_t iris_input_width;
    portMUX_TYPE remote_touch_lock;
    stage_remote_touch_t remote_touch_queue[STAGE_REMOTE_TOUCH_QUEUE_CAP];
    uint8_t remote_touch_head;
    uint8_t remote_touch_tail;
    uint8_t remote_touch_count;
    bool remote_touch_active;
    int16_t remote_touch_x;
    int16_t remote_touch_y;

    float fps;
    uint32_t previous_completed;
    int64_t fps_window_start_us;
} stage_app_t;

bool stage_app_init(stage_app_t *app);
void stage_app_run(stage_app_t *app);

#endif /* LIVE_STAGE_APP_H */
