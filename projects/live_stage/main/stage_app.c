#include "stage_app.h"
#include "stage_bank_count.h"

#include "demo.h"
#include "stage_assets.h"
#include "sdkconfig.h"
#include "stage_bt.h"
#include "stage_ui_text.h"

#include "bsp/battery.h"
#include <cbin_font.h>
#include <driver/gpio.h>
#include <esp_cache.h>
#include <esp_heap_caps.h>
#include <esp_iris_service_profiles.h>
#include <esp_lcd_co5300.h>
#include <esp_lcd_touch_cst9220.h>
#include <esp_log.h>
#include <esp_random.h>
#include <esp_timer.h>
#include <iris_ota_support.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *const kTag = "StageApp";

#define kWidth          STAGE_DISPLAY_WIDTH
#define kHeight         STAGE_DISPLAY_HEIGHT
#define kFrameAlignment 64u
#define kTargetFrameMs  25u
#define kTextColor      0xEFF5F2u

typedef struct {
    const uint8_t *data;
    size_t size;
} asset_span_t;

static asset_span_t find_asset(mmap_assets_handle_t assets, const char *name) {
    asset_span_t empty = {NULL, 0};
    if (!assets || !name) return empty;
    const int count = mmap_assets_get_stored_files(assets);
    for (int i = 0; i < count; ++i) {
        const char *entry = mmap_assets_get_name(assets, i);
        if (entry && strcmp(entry, name) == 0) {
            asset_span_t span = {mmap_assets_get_mem(assets, i),
                                 (size_t)mmap_assets_get_size(assets, i)};
            return span;
        }
    }
    return empty;
}

static const co5300_lcd_init_cmd_t kCo5300InitCmds[] = {
    {0x11, NULL, 0, 600},
    {0xfe, (const uint8_t[]){0x20}, 1, 0},
    {0x19, (const uint8_t[]){0x10}, 1, 0},
    {0x1c, (const uint8_t[]){0xa0}, 1, 0},
    {0xfe, (const uint8_t[]){0}, 1, 0},
    {0xc4, (const uint8_t[]){0x80}, 1, 0},
    {0x3a, (const uint8_t[]){0x55}, 1, 0},
    {0x35, (const uint8_t[]){0}, 1, 0},
    {0x53, (const uint8_t[]){0x20}, 1, 0},
    {0x51, (const uint8_t[]){0xa6}, 1, 0},
    {0x63, (const uint8_t[]){0xff}, 1, 0},
    {0x2a, (const uint8_t[]){0, 0, 1, 0xdf}, 4, 0},
    {0x2b, (const uint8_t[]){0, 0, 1, 0xdf}, 4, 0},
    {0x29, NULL, 0, 600},
};

static inline float clampf_val(float v, float lo, float hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

static inline int clampi_val(int v, int lo, int hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

static inline uint16_t blend_argb8888_over_rgb565(uint32_t argb, uint16_t bg) {
    const uint8_t a = (uint8_t)(argb >> 24);
    if (a == 0) return bg;
    if (a == 255) {
        const uint8_t r = (uint8_t)(argb >> 16);
        const uint8_t g = (uint8_t)(argb >> 8);
        const uint8_t b = (uint8_t)argb;
        return (uint16_t)(((r & 0xF8U) << 8) | ((g & 0xFCU) << 3) | (b >> 3));
    }
    const int bg_r = (bg >> 11) & 0x1F;
    const int bg_g = (bg >> 5) & 0x3F;
    const int bg_b = bg & 0x1F;
    const int fg_r = (int)((argb >> 19) & 0x1F);
    const int fg_g = (int)((argb >> 10) & 0x3F);
    const int fg_b = (int)((argb >> 3) & 0x1F);
    const int inv = 255 - a;
    const int r5 = (fg_r * a + bg_r * inv + 127) / 255;
    const int g6 = (fg_g * a + bg_g * inv + 127) / 255;
    const int b5 = (fg_b * a + bg_b * inv + 127) / 255;
    return (uint16_t)((r5 << 11) | (g6 << 5) | b5);
}

static const char *device_text(const stage_app_t *app, const char *zh, const char *en) {
    return app->prefs.value[STAGE_PREF_LANGUAGE] == STAGE_LANG_EN ? en : zh;
}

static void copy_utf8_cstr(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t len = 0;
    while (src[len] != '\0') {
        const unsigned char c = (unsigned char)src[len];
        size_t n = 1;
        if ((c & 0xE0u) == 0xC0u) n = 2;
        else if ((c & 0xF0u) == 0xE0u) n = 3;
        else if ((c & 0xF8u) == 0xF0u) n = 4;
        if (len + n >= cap) break;
        len += n;
    }
    memcpy(dst, src, len);
    dst[len] = '\0';
}

static bool on_color_trans_done(esp_lcd_panel_io_handle_t io,
                                esp_lcd_panel_io_event_data_t *edata, void *arg) {
    (void)io;
    (void)edata;
    stage_app_t *self = (stage_app_t *)arg;
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(self->dma_done_sem, &woken);
    return woken == pdTRUE;
}

/* =========================== Iris Screen & Pointer =========================== */

static esp_err_t iris_screen_begin(const esp_iris_media_desc_t *requested,
                                   esp_iris_media_desc_t *actual, uint32_t *total_size,
                                   void *user_ctx) {
    stage_app_t *self = (stage_app_t *)user_ctx;
    if (!self || !actual || !total_size || !self->fb_mutex || self->iris_snapshot_fb) {
        return ESP_ERR_INVALID_STATE;
    }
    uint16_t width = (requested && requested->width)
        ? (uint16_t)clampi_val(requested->width, 96, kWidth) : (uint16_t)kWidth;
    self->iris_snapshot_bytes = sizeof(uint16_t) * width * width;
    self->iris_snapshot_fb = (uint16_t *)heap_caps_malloc(
        self->iris_snapshot_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!self->iris_snapshot_fb) return ESP_ERR_NO_MEM;
    self->iris_snapshot_width = width;
    atomic_store(&self->iris_input_width, width);
    atomic_store(&self->iris_screen_active, true);
    memset(actual, 0, sizeof(*actual));
    actual->width = width;
    actual->height = width;
    actual->stride = width * 2;
    actual->format = ESP_IRIS_PIXEL_FORMAT_RGB565;
    *total_size = (uint32_t)self->iris_snapshot_bytes;
    return ESP_OK;
}

static esp_err_t iris_screen_read(uint32_t offset, uint8_t *out, size_t capacity,
                                  size_t *out_size, void *user_ctx) {
    stage_app_t *self = (stage_app_t *)user_ctx;
    if (!self || !self->iris_snapshot_fb || offset > self->iris_snapshot_bytes) {
        return ESP_ERR_INVALID_ARG;
    }
    if (offset == 0) {
        if (xSemaphoreTake(self->fb_mutex, pdMS_TO_TICKS(250)) != pdTRUE) {
            atomic_fetch_add(&self->iris_lock_timeouts, 1);
            return ESP_ERR_TIMEOUT;
        }
        const int ready = atomic_load(&self->iris_ready_idx);
        if (ready < 0) {
            xSemaphoreGive(self->fb_mutex);
            return ESP_ERR_INVALID_STATE;
        }
        const uint16_t *src = self->pingpong_fb[ready];
        const uint16_t width = self->iris_snapshot_width;
        uint16_t *dst = self->iris_snapshot_fb;
        if (width == kWidth) {
            stage_swap_rgb565(dst, src, (size_t)kWidth * kHeight);
        } else {
            for (int y = 0; y < width; ++y) {
                const uint16_t *row = src + (y * kHeight / width) * kWidth;
                for (int x = 0; x < width; ++x) {
                    *dst++ = __builtin_bswap16(row[x * kWidth / width]);
                }
            }
        }
        xSemaphoreGive(self->fb_mutex);
    }
    const size_t rem = self->iris_snapshot_bytes - offset;
    *out_size = capacity < rem ? capacity : rem;
    memcpy(out, (const uint8_t *)self->iris_snapshot_fb + offset, *out_size);
    return ESP_OK;
}

static void iris_screen_end(void *user_ctx) {
    stage_app_t *self = (stage_app_t *)user_ctx;
    if (self && self->iris_snapshot_fb) {
        heap_caps_free(self->iris_snapshot_fb);
        atomic_store(&self->iris_screen_active, false);
        atomic_store(&self->iris_input_width, (uint16_t)kWidth);
        self->iris_snapshot_fb = NULL;
        self->iris_snapshot_bytes = 0;
    }
}

static esp_err_t iris_pointer_rpc(const esp_iris_rpc_request_t *request, uint8_t *response,
                                  size_t response_capacity, size_t *response_size,
                                  void *user_ctx) {
    stage_app_t *self = (stage_app_t *)user_ctx;
    if (!self || !request || !request->payload ||
        request->payload_size != ESP_IRIS_POINTER_MESSAGE_SIZE ||
        !response || response_capacity < ESP_IRIS_POINTER_MESSAGE_SIZE || !response_size) {
        return ESP_ERR_INVALID_ARG;
    }
    const uint8_t phase = request->payload[0];
    int16_t x = 0, y = 0;
    memcpy(&x, request->payload + 2, sizeof(x));
    memcpy(&y, request->payload + 4, sizeof(y));

    const int input_max = (int)atomic_load(&self->iris_input_width) - 1;
    stage_remote_touch_t ev;
    ev.x = (int16_t)((clampi_val(x, 0, input_max) * (kWidth - 1) + input_max / 2) / input_max);
    ev.y = (int16_t)((clampi_val(y, 0, input_max) * (kHeight - 1) + input_max / 2) / input_max);
    ev.pressed = (phase == 0 || phase == 1);

    taskENTER_CRITICAL(&self->remote_touch_lock);
    if (self->remote_touch_count < STAGE_REMOTE_TOUCH_QUEUE_CAP) {
        self->remote_touch_queue[self->remote_touch_tail] = ev;
        self->remote_touch_tail = (self->remote_touch_tail + 1) % STAGE_REMOTE_TOUCH_QUEUE_CAP;
        ++self->remote_touch_count;
    }
    taskEXIT_CRITICAL(&self->remote_touch_lock);

    memcpy(response, request->payload, ESP_IRIS_POINTER_MESSAGE_SIZE);
    *response_size = ESP_IRIS_POINTER_MESSAGE_SIZE;
    return ESP_OK;
}

/* =========================== HUD & Status =========================== */

static void update_status_bar(stage_app_t *self) {
    if (!self->status_text) return;
    const char *text = self->bt_pill_text[0] != '\0'
        ? self->bt_pill_text
        : device_text(self, STAGE_UI_BT_PILL_WAIT, STAGE_UI_BT_PILL_WAIT_EN);
    lv_label_set_text(self->status_text, text);
}

static int dial_time(const stage_app_t *self, int64_t now);

static void update_hud_text(stage_app_t *self, bool force) {
    if (!self->hud_meta_label) return;
    const int64_t now_us = esp_timer_get_time();
    const char *label = NULL;
    if (self->hud_toast_text[0] != '\0' && now_us < self->hud_toast_until_us) {
        label = self->hud_toast_text;
    } else if (self->prefs.value[STAGE_PREF_MODE] == 2) {
        int mins = dial_time(self, now_us);
        if (self->dial_set) snprintf(self->dial_text, sizeof(self->dial_text), "%02d:%02d", mins / 60, mins % 60);
        label = self->dial_set ? self->dial_text : device_text(self, "校时", "Set time");
    } else if (self->free_start_us) {
        label = device_text(self, "自由舞蹈", "Free dance");
    } else {
        label = (self->bt_was_connected && self->bt_status_text[0] != '\0')
            ? self->bt_status_text
            : device_text(self, STAGE_UI_BT_WAIT, STAGE_UI_BT_WAIT_EN);
    }
    if (force || strcmp(self->hud_last_text, label) != 0) {
        snprintf(self->hud_last_text, sizeof(self->hud_last_text), "%s", label);
        lv_label_set_text(self->hud_meta_label, label);
    }
}

static void show_hud_toast(stage_app_t *self, const char *msg, int duration_ms) {
    if (!self || !msg) return;
    copy_utf8_cstr(self->hud_toast_text, sizeof(self->hud_toast_text), msg);
    self->hud_toast_until_us = esp_timer_get_time() + (int64_t)duration_ms * 1000LL;
    update_hud_text(self, true);
}

static void poll_bt_status(stage_app_t *self) {
    stage_bt_status_t st;
    stage_bt_get_status(&st, false);
    const unsigned cur_vol = atomic_load(&self->audio.volume);
    if (cur_vol != self->prefs.value[STAGE_PREF_VOLUME]) {
        self->prefs.value[STAGE_PREF_VOLUME] = cur_vol;
        self->prefs_changed |= 1u << STAGE_PREF_VOLUME;
        self->prefs_changed_us = esp_timer_get_time();
        if (self->preference_sliders[STAGE_PREF_VOLUME]) {
            lv_slider_set_value(self->preference_sliders[STAGE_PREF_VOLUME], (int32_t)cur_vol, LV_ANIM_OFF);
        }
        if (self->preference_labels[STAGE_PREF_VOLUME]) {
            lv_label_set_text_fmt(self->preference_labels[STAGE_PREF_VOLUME], "%u%%", cur_vol);
        }
    }
    if (st.revision == self->bt_last_rev) return;
    self->bt_last_rev = st.revision;
    if (!self->bt_is_playing && (st.playing || st.streaming))
        self->controls_until_us = esp_timer_get_time() + 5000000;
    self->bt_is_playing = st.playing || st.streaming;

    if (!st.connected) {
        copy_utf8_cstr(self->bt_pill_text, sizeof(self->bt_pill_text),
                       device_text(self, STAGE_UI_BT_PILL_WAIT, STAGE_UI_BT_PILL_WAIT_EN));
        self->bt_status_text[0] = '\0';
    } else {
        const char *state_str = self->bt_is_playing
            ? device_text(self, STAGE_UI_BT_PLAY, STAGE_UI_BT_PLAY_EN)
            : (st.title[0] != '\0'
                ? device_text(self, STAGE_UI_BT_PAUSE, STAGE_UI_BT_PAUSE_EN)
                : device_text(self, STAGE_UI_BT_CONN, STAGE_UI_BT_CONN_EN));
        copy_utf8_cstr(self->bt_pill_text, sizeof(self->bt_pill_text), state_str);

        if (st.title[0] != '\0' && st.artist[0] != '\0') {
            char combined[200];
            snprintf(combined, sizeof(combined), "%s · %s", st.title, st.artist);
            copy_utf8_cstr(self->bt_status_text, sizeof(self->bt_status_text), combined);
        } else if (st.title[0] != '\0') {
            copy_utf8_cstr(self->bt_status_text, sizeof(self->bt_status_text), st.title);
        } else if (st.peer_name[0] != '\0') {
            copy_utf8_cstr(self->bt_status_text, sizeof(self->bt_status_text), st.peer_name);
        } else {
            copy_utf8_cstr(self->bt_status_text, sizeof(self->bt_status_text), state_str);
        }
    }
    update_status_bar(self);

    const bool conn_changed = (st.connected != self->bt_was_connected);
    const bool title_changed = (st.title[0] != '\0' && strcmp(st.title, self->bt_last_title) != 0);
    // Metadata may arrive mid-phrase. Only explicit gestures force a bank change.
    if (conn_changed || title_changed) {
        self->bt_was_connected = st.connected;
        snprintf(self->bt_last_title, sizeof(self->bt_last_title), "%s", st.title);
        show_hud_toast(self,
                       st.connected ? self->bt_status_text
                                    : device_text(self, STAGE_UI_BT_WAIT, STAGE_UI_BT_WAIT_EN),
                       3200);
    } else {
        update_hud_text(self, true);
    }
}

/* =========================== LVGL & Touch =========================== */

static uint32_t lvgl_tick_cb(void) {
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static void lvgl_flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map) {
    (void)px_map;
    stage_app_t *self = (stage_app_t *)lv_display_get_user_data(disp);
    if (self && area) {
        const int y1 = area->y1 > 0 ? area->y1 : 0;
        const int y2 = area->y2 < (kHeight - 1) ? area->y2 : (kHeight - 1);
        for (int y = y1; y <= y2; ++y) {
            const uint32_t *row = self->ui_fb + (size_t)y * kWidth;
            int x0 = kWidth;
            int x1 = -1;
            for (int x = 0; x < kWidth; ++x) {
                if ((row[x] >> 24) != 0) { x0 = x; break; }
            }
            if (x0 < kWidth) {
                for (int x = kWidth - 1; x >= x0; --x) {
                    if ((row[x] >> 24) != 0) { x1 = x; break; }
                }
            }
            self->ui_row_x0[y] = (int16_t)x0;
            self->ui_row_x1[y] = (int16_t)x1;
        }
    }
    lv_display_flush_ready(disp);
}

static void read_pointer(lv_indev_t *indev, lv_indev_data_t *data) {
    stage_app_t *self = (stage_app_t *)lv_indev_get_user_data(indev);
    data->state = LV_INDEV_STATE_RELEASED;
    if (!self) return;

    bool has_remote = false;
    stage_remote_touch_t ev = {0, 0, false};
    taskENTER_CRITICAL(&self->remote_touch_lock);
    if (self->remote_touch_count > 0) {
        ev = self->remote_touch_queue[self->remote_touch_head];
        self->remote_touch_head = (self->remote_touch_head + 1) % STAGE_REMOTE_TOUCH_QUEUE_CAP;
        --self->remote_touch_count;
        has_remote = true;
    }
    taskEXIT_CRITICAL(&self->remote_touch_lock);

    if (has_remote) {
        self->remote_touch_active = ev.pressed;
        self->remote_touch_x = ev.x;
        self->remote_touch_y = ev.y;
    }
    if (has_remote || self->remote_touch_active) {
        data->point.x = self->remote_touch_x;
        data->point.y = self->remote_touch_y;
        data->state = self->remote_touch_active ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
        return;
    }

    if (!self->touch) return;
    if (esp_lcd_touch_read_data(self->touch) != ESP_OK) return;
    esp_lcd_touch_point_data_t pt;
    memset(&pt, 0, sizeof(pt));
    uint8_t count = 0;
    if (esp_lcd_touch_get_data(self->touch, &pt, &count, 1) == ESP_OK && count > 0) {
        data->point.x = clampi_val((int)pt.x, 0, kWidth - 1);
        data->point.y = clampi_val((int)pt.y, 0, kHeight - 1);
        data->state = LV_INDEV_STATE_PRESSED;
    }
}

static void lvgl_touch_read_cb(lv_indev_t *indev, lv_indev_data_t *data) {
    read_pointer(indev, data);
    stage_app_t *self = (stage_app_t *)lv_indev_get_user_data(indev);
    if (!self) return;
    if (data->state == LV_INDEV_STATE_PRESSED) {
        self->last_touch_us = esp_timer_get_time();
        if (self->screen_off || self->immersive) self->swallow_wake_touch = true;
    } else {
        self->swallow_wake_touch = false;
    }
    if (self->swallow_wake_touch) data->state = LV_INDEV_STATE_RELEASED;
}

static void on_device_open(lv_event_t *event) {
    stage_app_t *self = lv_event_get_user_data(event);
    lv_screen_load(self->device_screen);
}

static void on_device_back(lv_event_t *event) {
    stage_app_t *self = lv_event_get_user_data(event);
    lv_screen_load(self->scene_screen);
}

static void switch_role(stage_app_t *self) {
    if (!self->dual_role || !demo_select_role(!self->alternate_role)) return;
    self->alternate_role = !self->alternate_role;
    self->pat_active = self->pat_trigger = false;
    show_hud_toast(self, self->alternate_role ? device_text(self, "柠小柚", "Ningxiaoyou")
                                              : device_text(self, "小悠", "Xiaoyou"), 1400);
    ESP_LOGI(kTag, "Active role: %s", self->alternate_role ? "alternate" : "primary");
}

static void on_avatar_touch(lv_event_t *e) {
    stage_app_t *self = (stage_app_t *)lv_event_get_user_data(e);
    const lv_event_code_t code = lv_event_get_code(e);
    lv_indev_t *indev = lv_indev_active();
    lv_point_t pt = {kWidth / 2, kHeight / 2};
    if (indev) lv_indev_get_point(indev, &pt);

    if (code == LV_EVENT_PRESSED) {
        self->dragging = true;
        self->drag_rotating = false;
        self->grab_yaw = self->display_yaw;
        self->drag_start_x = pt.x;
        self->drag_start_y = pt.y;
        self->drag_x = pt.x;
        self->drag_y = pt.y;
        return;
    }
    if (!self->dragging) return;
    if (code == LV_EVENT_PRESSING || code == LV_EVENT_RELEASED) {
        const float dx = pt.x - self->drag_start_x;
        const float dy = pt.y - self->drag_start_y;
        if (fabsf(dx) >= 8 && fabsf(dx) > fabsf(dy)) self->drag_rotating = true;
        if (self->drag_rotating) {
            self->display_yaw = self->grab_yaw + dx * (90.0f / 96.0f);
        }
        self->drag_x = pt.x;
        self->drag_y = pt.y;
    }
    if (code == LV_EVENT_PRESS_LOST || code == LV_EVENT_RELEASED) {
        self->dragging = false;
        if (self->drag_rotating) {
            self->drag_rotating = false;
            self->manual_yaw = true;
            self->returning_to_dance = false;
            lv_obj_clear_flag(self->follow_dance, LV_OBJ_FLAG_HIDDEN);
            ESP_LOGI(kTag, "Drag turn %.1f deg", self->display_yaw - self->grab_yaw);
            return;
        }
        if (code == LV_EVENT_PRESS_LOST) return;
        if (self->dual_role && abs(pt.y - self->drag_start_y) >= 72 &&
            abs(pt.y - self->drag_start_y) > 2 * abs(pt.x - self->drag_start_x)) {
            switch_role(self);
            return;
        }
        const float dist = hypotf((float)(pt.x - self->drag_start_x),
                                  (float)(pt.y - self->drag_start_y));
        if (dist < 22.0f) {
            if (fabsf((float)pt.x - STAGE_CENTER_X) <= 72.0f && pt.y >= 90 && pt.y <= 220) {
                self->pat_active = true;
                self->pat_trigger = true;
                self->pat_time_s = 0.0f;
                self->fx.spotlight_s = 2.0f;
                show_hud_toast(self, device_text(self, STAGE_UI_PAT_REACT, STAGE_UI_PAT_REACT_EN), 2000);
            } else {
                stage_vmd_next_bank();
                self->fx.spotlight_s = 2.6f;
                show_hud_toast(self, device_text(self, STAGE_UI_STAGE_GLOW, STAGE_UI_STAGE_GLOW_EN), 1800);
            }
        }
    }
}

static void on_follow_dance(lv_event_t *event) {
    stage_app_t *self = lv_event_get_user_data(event);
    self->manual_yaw = false;
    self->returning_to_dance = true;
    lv_obj_add_flag(self->follow_dance, LV_OBJ_FLAG_HIDDEN);
}

static void open_stage_menu(lv_event_t *event);

static void on_hud_touch(lv_event_t *e) {
    stage_app_t *self = (stage_app_t *)lv_event_get_user_data(e);
    const lv_event_code_t code = lv_event_get_code(e);
    lv_indev_t *indev = lv_indev_active();
    lv_point_t pt = {kWidth / 2, kHeight - 24};
    if (indev) lv_indev_get_point(indev, &pt);

    if (code == LV_EVENT_PRESSED) {
        self->hud_touch_active = true;
        self->hud_touch_start_x = pt.x;
        return;
    }
    if (code == LV_EVENT_PRESS_LOST) {
        self->hud_touch_active = false;
        return;
    }
    if (code == LV_EVENT_RELEASED && self->hud_touch_active) {
        self->hud_touch_active = false;
        if (self->prefs.value[STAGE_PREF_MODE] == 2) {
            open_stage_menu(e);
            return;
        }
        if (!self->bt_was_connected) {
            show_hud_toast(self, device_text(self, STAGE_UI_BT_WAIT, STAGE_UI_BT_WAIT_EN), 2200);
            return;
        }
        const int dx = pt.x - self->hud_touch_start_x;
        if (dx <= -28) {
            stage_bt_next_track();
            show_hud_toast(self, device_text(self, STAGE_UI_BT_NEXT, STAGE_UI_BT_NEXT_EN), 1400);
        } else if (dx >= 28) {
            stage_bt_prev_track();
            show_hud_toast(self, device_text(self, STAGE_UI_BT_PREV, STAGE_UI_BT_PREV_EN), 1400);
        } else {
            stage_bt_toggle_play_pause();
            const char *msg = self->bt_is_playing
                ? device_text(self, STAGE_UI_BT_PAUSE, STAGE_UI_BT_PAUSE_EN)
                : device_text(self, STAGE_UI_BT_PLAY, STAGE_UI_BT_PLAY_EN);
            show_hud_toast(self, msg, 1400);
        }
    }
}

/* =========================== Battery & Ring =========================== */

static void battery_task(void *arg) {
    stage_app_t *self = (stage_app_t *)arg;
    bool ready = false;
    for (;;) {
        if (!ready) ready = (bsp_battery_init() == ESP_OK);
        bsp_battery_status_t gauge;
        memset(&gauge, 0, sizeof(gauge));
        if (ready && bsp_battery_read(&gauge) == ESP_OK &&
            gauge.state_of_charge <= 100 && gauge.voltage_mv >= 2400) {
            const int charging = gauge.current_ma > 0 ? 1 : 0;
            atomic_store(&self->battery_sample, 2 * (int)gauge.state_of_charge + charging);
        } else {
            atomic_store(&self->battery_sample, -1);
        }
        vTaskDelay(pdMS_TO_TICKS(10000));
    }
}

static void update_battery(stage_app_t *self) {
    if (!self->status_pill) return;
    const int sample = atomic_load(&self->battery_sample);
    const int level = sample < 0 ? -1 : sample / 2;
    const bool charging = sample >= 0 && (sample % 2 != 0);
    if (level != self->battery_level || charging != self->battery_charging) {
        self->battery_level = level;
        self->battery_charging = charging;
        lv_obj_invalidate(self->status_pill);
    }
}

static void draw_ring_line(lv_layer_t *layer, lv_color_t color, lv_opa_t opacity, int width,
                           int from, int to, int y, float *remaining) {
    const int length = abs(to - from);
    const int rem_i = (int)lroundf(*remaining);
    const int shown = length < rem_i ? length : rem_i;
    if (shown <= 0) return;
    lv_draw_line_dsc_t stroke;
    lv_draw_line_dsc_init(&stroke);
    stroke.color = color;
    stroke.opa = opacity;
    stroke.width = width;
    stroke.p1.x = from;
    stroke.p1.y = y;
    stroke.p2.x = from + (to > from ? shown : -shown);
    stroke.p2.y = y;
    lv_draw_line(layer, &stroke);
    *remaining -= (float)shown;
}

static void draw_ring_arc(lv_layer_t *layer, lv_color_t color, lv_opa_t opacity, int width,
                          int radius, int x, int center_y, int start, float half_turn,
                          float *remaining) {
    long angle = lroundf(180.0f * (*remaining) / half_turn);
    if (angle < 0) angle = 0;
    if (angle > 180) angle = 180;
    if (angle == 0) return;
    lv_draw_arc_dsc_t stroke;
    lv_draw_arc_dsc_init(&stroke);
    stroke.color = color;
    stroke.opa = opacity;
    stroke.width = width;
    stroke.radius = radius;
    stroke.center.x = x;
    stroke.center.y = center_y;
    stroke.start_angle = start;
    stroke.end_angle = start + (int)angle;
    lv_draw_arc(layer, &stroke);
    *remaining -= half_turn * (float)angle / 180.0f;
}

static void on_draw_battery_ring(lv_event_t *e) {
    const stage_app_t *self = (const stage_app_t *)lv_event_get_user_data(e);
    if (self->battery_level <= 0) return;
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_area_t bounds;
    lv_obj_get_coords(self->status_pill, &bounds);
    const int radius = lv_area_get_height(&bounds) / 2;
    const int center_y = bounds.y1 + radius;
    const int left = bounds.x1 + radius;
    const int right = bounds.x2 - radius;
    const int center_x = (left + right) / 2;
    const int width = 3;
    const float half_turn = ((float)radius - (float)width * 0.5f) * 3.14159265f;
    float remaining = (2.0f * (float)(right - left) + 2.0f * half_turn) *
                      (float)self->battery_level / 100.0f;
    const lv_color_t color = self->battery_level <= 20 ? lv_color_make(255, 82, 104)
                           : self->battery_level <= 50 ? lv_color_make(255, 166, 62)
                           : lv_color_make(47, 214, 138);
    const lv_opa_t opacity = self->battery_charging ? LV_OPA_COVER : LV_OPA_90;

    const int top = bounds.y1 + width / 2;
    const int bottom = bounds.y2 - width / 2;
    draw_ring_line(layer, color, opacity, width, center_x, right, top, &remaining);
    draw_ring_arc(layer, color, opacity, width, radius, right, center_y, 270, half_turn, &remaining);
    draw_ring_line(layer, color, opacity, width, right, left, bottom, &remaining);
    draw_ring_arc(layer, color, opacity, width, radius, left, center_y, 90, half_turn, &remaining);
    draw_ring_line(layer, color, opacity, width, left, center_x, top, &remaining);
}

/* =========================== Device Settings Screen =========================== */

static void show_preference(stage_app_t *self, stage_pref_id_t id) {
    unsigned value = self->prefs.value[id];
    if (id != STAGE_PREF_TIMEOUT) {
        lv_label_set_text_fmt(self->preference_labels[id], "%u%%", value);
    } else if (value) {
        lv_label_set_text_fmt(self->preference_labels[id], device_text(self, "%u s", "%u s"), value);
    } else {
        lv_label_set_text(self->preference_labels[id],
                          device_text(self, STAGE_UI_NEVER, STAGE_UI_NEVER_EN));
    }
}

static void update_device_language(stage_app_t *self) {
    static const char *const zh[] = {STAGE_UI_VOLUME, STAGE_UI_BRIGHTNESS, STAGE_UI_TIMEOUT};
    static const char *const en[] = {STAGE_UI_VOLUME_EN, STAGE_UI_BRIGHTNESS_EN, STAGE_UI_TIMEOUT_EN};
    lv_label_set_text(self->device_back_label, device_text(self, STAGE_UI_BACK, STAGE_UI_BACK_EN));
    lv_label_set_text(self->device_title, device_text(self, STAGE_UI_DEVICE, STAGE_UI_DEVICE_EN));
    lv_label_set_text(self->device_language_label,
                      device_text(self, STAGE_UI_LANGUAGE, STAGE_UI_LANGUAGE_EN));
    lv_label_set_text(self->device_vibe_label,
                      device_text(self, STAGE_UI_FOLLOW_VIBE, STAGE_UI_FOLLOW_VIBE_EN));
    for (int id = 0; id < STAGE_PREF_LANGUAGE; ++id) {
        lv_label_set_text(self->preference_names[id], device_text(self, zh[id], en[id]));
        show_preference(self, (stage_pref_id_t)id);
    }
    for (unsigned i = 0; i < 2; ++i) {
        const bool active = self->prefs.value[STAGE_PREF_LANGUAGE] == i + STAGE_LANG_EN;
        lv_obj_t *button = self->device_language_buttons[i];
        lv_obj_set_style_bg_color(button, lv_color_hex(active ? 0xdcbf8d : 0x253545), 0);
        lv_obj_set_style_text_color(lv_obj_get_child(button, 0),
                                    lv_color_hex(active ? 0x17212d : 0xefe5d2), 0);
    }
    update_status_bar(self);
    update_hud_text(self, true);
}

static void on_device_language_changed(lv_event_t *event) {
    stage_app_t *self = lv_event_get_user_data(event);
    const uint32_t value = (uint32_t)(uintptr_t)lv_obj_get_user_data(lv_event_get_target_obj(event));
    if (self->prefs.value[STAGE_PREF_LANGUAGE] == value) return;
    self->prefs.value[STAGE_PREF_LANGUAGE] = value;
    self->prefs_changed |= 1u << STAGE_PREF_LANGUAGE;
    self->prefs_changed_us = esp_timer_get_time();
    update_device_language(self);
}

static void on_preference_changed(lv_event_t *event) {
    stage_app_t *self = lv_event_get_user_data(event);
    lv_obj_t *slider = lv_event_get_target_obj(event);
    stage_pref_id_t id = (stage_pref_id_t)(uintptr_t)lv_obj_get_user_data(slider);
    uint32_t value = (uint32_t)lv_slider_get_value(slider);
    if (self->prefs.value[id] == value) return;
    self->prefs.value[id] = value;
    self->prefs_changed |= 1u << id;
    self->prefs_changed_us = esp_timer_get_time();
    if (id == STAGE_PREF_VOLUME) atomic_store(&self->audio.volume, value);
    show_preference(self, id);
}

static lv_obj_t *device_label(lv_obj_t *parent, const lv_font_t *font, uint32_t color) {
    lv_obj_t *label = lv_label_create(parent);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(color), 0);
    return label;
}

static lv_obj_t *device_button(lv_obj_t *parent, int width, int height,
                               lv_event_cb_t callback, stage_app_t *self) {
    lv_obj_t *button = lv_button_create(parent);
    lv_obj_set_size(button, width, height);
    lv_obj_set_style_bg_color(button, lv_color_hex(0x253545), 0);
    lv_obj_set_style_bg_color(button, lv_color_hex(0x3e5267), LV_STATE_PRESSED);
    lv_obj_set_style_radius(button, 11, 0);
    lv_obj_set_style_shadow_width(button, 0, 0);
    lv_obj_add_event_cb(button, callback, LV_EVENT_CLICKED, self);
    return button;
}

/* The desk clock is set locally. Uptime is never presented as wall time. */
static int dial_time(const stage_app_t *self, int64_t now) {
    if (!self->dial_set) return 0;
    return (self->dial_minutes + (int)((now - self->dial_origin_us) / 60000000)) % 1440;
}

static void refresh_stage_menu(stage_app_t *self) {
    static const char *const modes[] = {"蓝牙跟拍", "自由舞蹈", "桌面陪伴"};
    static const char *const modes_en[] = {"Bluetooth", "Free dance", "Desk"};
    static const char *const themes[] = {"星夜", "霓虹", "暖霞"};
    static const char *const themes_en[] = {"Starlight", "Neon", "Sunset"};
    const unsigned mode = self->prefs.value[STAGE_PREF_MODE];
    const unsigned theme = self->prefs.value[STAGE_PREF_THEME];
    const int mins = dial_time(self, esp_timer_get_time());
    lv_label_set_text(self->stage_labels[0], device_text(self, modes[mode], modes_en[mode]));
    lv_label_set_text_fmt(self->stage_labels[1], "%s   %s", device_text(self, "灯光", "Light"),
                          device_text(self, themes[theme], themes_en[theme]));
    lv_label_set_text_fmt(self->stage_labels[2], "%s   %u/%u",
                          device_text(self, "切换舞蹈", "Dance"),
                          stage_vmd_bank_index() + 1u, demo_bank_count());
    lv_label_set_text_fmt(self->stage_labels[3], "%02d  +%s", mins / 60, device_text(self, "时", "h"));
    lv_label_set_text_fmt(self->stage_labels[4], "%02d  +%s", mins % 60, device_text(self, "分", "m"));
    if (self->dual_role) {
        lv_label_set_text(self->stage_labels[6], self->alternate_role ?
            device_text(self, "切换  小悠", "Switch to Xiaoyou") :
            device_text(self, "切换  柠小柚", "Switch to Ningxiaoyou"));
    }
    lv_label_set_text(self->stage_labels[5], device_text(self, "完成", "Done"));
}

static void open_stage_menu(lv_event_t *event) {
    stage_app_t *self = lv_event_get_user_data(event);
    refresh_stage_menu(self);
    lv_screen_load(self->stage_screen);
}

static void stage_option(lv_event_t *event) {
    stage_app_t *self = lv_event_get_user_data(event);
    const int index = (int)(uintptr_t)lv_obj_get_user_data(lv_event_get_target_obj(event));
    const int64_t now = esp_timer_get_time();
    if (index < 2) {
        const stage_pref_id_t id = index ? STAGE_PREF_THEME : STAGE_PREF_MODE;
        uint32_t next = (self->prefs.value[id] + 1) % 3;
        if (id == STAGE_PREF_THEME && next) {
            if (!self->graded_bg) return;
            stage_fx_theme(self->graded_bg, self->stage_bg, next);
        }
        self->prefs.value[id] = next;
        self->prefs_changed |= 1u << id;
        self->prefs_changed_us = now;
        if (id == STAGE_PREF_MODE) self->free_start_us = 0;
    } else if (index == 2) {
        stage_vmd_next_bank();
        self->fx.spotlight_s = 2.0f;
    } else if (index == 6) {
        switch_role(self);
        lv_screen_load(self->scene_screen);
    } else if (index == 3 || index == 4) {
        int m = dial_time(self, now);
        self->dial_minutes = (index == 3 ? m + 60 : m - m % 60 + (m + 1) % 60) % 1440;
        self->dial_origin_us = now;
        self->dial_set = true;
    } else {
        lv_screen_load(self->scene_screen);
    }
    refresh_stage_menu(self);
}

static void init_stage_menu(stage_app_t *self, const lv_font_t *font) {
    self->stage_button = device_button(self->scene_screen, 68, 40, open_stage_menu, self);
    lv_obj_align(self->stage_button, LV_ALIGN_TOP_LEFT, 48, 26);
    lv_obj_t *icon = device_label(self->stage_button, &lv_font_montserrat_16, 0xb6edff);
    lv_label_set_text(icon, LV_SYMBOL_AUDIO);
    lv_obj_center(icon);
    self->stage_screen = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(self->stage_screen, lv_color_hex(0x10182b), 0);
    lv_obj_clear_flag(self->stage_screen, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *title = device_label(self->stage_screen, font, 0xb6edff);
    lv_label_set_text(title, "LIVE STAGE");
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 46);
    const int y[] = {88, 150, 212, 280, 280, 362};
    const int dual_y[] = {78, 134, 190, 302, 302, 361, 246};
    for (int i = 0; i < (self->dual_role ? 7 : 6); ++i) {
        const bool time = i == 3 || i == 4;
        lv_obj_t *b = device_button(self->stage_screen, time ? 126 : 268, 50, stage_option, self);
        lv_obj_set_user_data(b, (void *)(uintptr_t)i);
        lv_obj_align(b, LV_ALIGN_TOP_MID, time ? (i == 3 ? -71 : 71) : 0, self->dual_role ? dual_y[i] : y[i]);
        if (!i || i == 5) lv_obj_set_style_bg_color(b, lv_color_hex(0x245575), 0);
        self->stage_labels[i] = device_label(b, font, 0xf1f5ff);
        lv_obj_center(self->stage_labels[i]);
        if (time) lv_obj_add_event_cb(b, stage_option, LV_EVENT_LONG_PRESSED_REPEAT, self);
    }
    self->dial_origin_us = esp_timer_get_time();
}

static void add_preference_row(stage_app_t *self, lv_obj_t *group, const lv_font_t *font,
                               stage_pref_id_t id, int min, int max) {
    lv_obj_t *row = lv_obj_create(group);
    lv_obj_remove_style_all(row);
    lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(row, 384, 64);
    lv_obj_set_style_bg_color(row, lv_color_hex(0x202d3b), 0);
    lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(row, 12, 0);

    self->preference_names[id] = device_label(row, font, 0xf1ebdc);
    lv_obj_align(self->preference_names[id], LV_ALIGN_TOP_LEFT, 14, 9);
    self->preference_labels[id] = device_label(row, font, 0xf1ca89);
    lv_obj_align(self->preference_labels[id], LV_ALIGN_TOP_RIGHT, -14, 9);

    lv_obj_t *slider = lv_slider_create(row);
    self->preference_sliders[id] = slider;
    lv_obj_set_size(slider, 336, 6);
    lv_obj_align(slider, LV_ALIGN_BOTTOM_MID, 0, -16);
    lv_obj_set_ext_click_area(slider, 15);
    lv_obj_set_style_bg_color(slider, lv_color_hex(0x4b5866), LV_PART_MAIN);
    lv_obj_set_style_bg_color(slider, lv_color_hex(0x66ccff), LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(slider, lv_color_hex(0xf0d5a3), LV_PART_KNOB);
    lv_obj_set_style_pad_all(slider, 7, LV_PART_KNOB);
    lv_slider_set_range(slider, min, max);
    lv_slider_set_value(slider, (int32_t)self->prefs.value[id], LV_ANIM_OFF);
    lv_obj_set_user_data(slider, (void *)(uintptr_t)id);
    lv_obj_add_event_cb(slider, on_preference_changed, LV_EVENT_VALUE_CHANGED, self);
}

static void on_follow_vibe(lv_event_t *event) {
    stage_app_t *self = lv_event_get_user_data(event);
    self->prefs_changed &= ~((1u << STAGE_PREF_BRIGHTNESS) | (1u << STAGE_PREF_TIMEOUT));
    stage_preferences_follow_vibe(&self->prefs);
    for (int id = STAGE_PREF_BRIGHTNESS; id <= STAGE_PREF_TIMEOUT; ++id) {
        lv_slider_set_value(self->preference_sliders[id], (int32_t)self->prefs.value[id], LV_ANIM_OFF);
        show_preference(self, (stage_pref_id_t)id);
    }
}

static void init_device_screen(stage_app_t *self, const lv_font_t *font) {
    lv_obj_t *button = device_button(self->scene_screen, 44, 44, on_device_open, self);
    self->gear = button;
    lv_obj_align(button, LV_ALIGN_TOP_RIGHT, -24, 24);
    lv_obj_set_style_radius(button, LV_RADIUS_CIRCLE, 0);
    lv_obj_t *label = device_label(button, &lv_font_montserrat_16, 0xfff1d8);
    lv_label_set_text(label, LV_SYMBOL_SETTINGS);
    lv_obj_center(label);

    self->device_screen = lv_obj_create(NULL);
    lv_obj_t *screen = self->device_screen;
    lv_obj_set_style_bg_color(screen, lv_color_hex(0x141d27), 0);
    lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);
    lv_obj_clear_flag(screen, LV_OBJ_FLAG_SCROLLABLE);

    button = device_button(screen, 98, 44, on_device_back, self);
    lv_obj_align(button, LV_ALIGN_TOP_LEFT, 24, 24);
    label = device_label(button, &lv_font_montserrat_16, 0xfff1d8);
    lv_label_set_text(label, LV_SYMBOL_LEFT);
    lv_obj_align(label, LV_ALIGN_LEFT_MID, 0, 0);
    self->device_back_label = device_label(button, font, 0xfff1d8);
    lv_obj_align(self->device_back_label, LV_ALIGN_LEFT_MID, 20, 0);
    self->device_title = device_label(screen, font, 0xfff1d8);
    lv_obj_align(self->device_title, LV_ALIGN_TOP_MID, 0, 35);

    lv_obj_t *group = lv_obj_create(screen);
    lv_obj_remove_style_all(group);
    lv_obj_clear_flag(group, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(group, 384, LV_SIZE_CONTENT);
    lv_obj_align(group, LV_ALIGN_TOP_MID, 0, 91);
    lv_obj_set_style_pad_row(group, 10, 0);
    lv_obj_set_flex_flow(group, LV_FLEX_FLOW_COLUMN);

    add_preference_row(self, group, font, STAGE_PREF_VOLUME, 0, 100);
    add_preference_row(self, group, font, STAGE_PREF_BRIGHTNESS, 20, 100);
    add_preference_row(self, group, font, STAGE_PREF_TIMEOUT, 0, 600);

    lv_obj_t *language = lv_obj_create(group);
    lv_obj_remove_style_all(language);
    lv_obj_clear_flag(language, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(language, 384, 48);
    self->device_language_label = device_label(language, font, 0xf1ebdc);
    lv_obj_align(self->device_language_label, LV_ALIGN_LEFT_MID, 14, 0);
    for (unsigned i = 0; i < 2; ++i) {
        button = device_button(language, 88, 44, on_device_language_changed, self);
        self->device_language_buttons[i] = button;
        lv_obj_set_user_data(button, (void *)(uintptr_t)(i + STAGE_LANG_EN));
        lv_obj_align(button, LV_ALIGN_RIGHT_MID, i ? -96 : 0, 0);
        label = device_label(button, font, 0xf1ebdc);
        lv_label_set_text(label, i ? STAGE_UI_LANG_ZH : STAGE_UI_LANG_EN);
        lv_obj_center(label);
    }

    button = device_button(group, 384, 44, on_follow_vibe, self);
    self->device_vibe_label = device_label(button, font, 0xf1ebdc);
    lv_obj_center(self->device_vibe_label);
    update_device_language(self);
}

static void apply_display_preferences(stage_app_t *app, int64_t now_us) {
    const int64_t timeout_us = (int64_t)app->prefs.value[STAGE_PREF_TIMEOUT] * 1000000;
    const bool off = timeout_us > 0 && now_us - app->last_touch_us >= timeout_us;
    if (off != app->screen_off && esp_lcd_panel_disp_on_off(app->panel, !off) == ESP_OK) {
        app->screen_off = off;
        app->applied_brightness = -1;
    }
    const int brightness = (int)app->prefs.value[STAGE_PREF_BRIGHTNESS];
    if (!app->screen_off && brightness != app->applied_brightness) {
        const uint8_t level = (uint8_t)(brightness * 255 / 100);
        const int brightness_command = (0x02 << 24) | (0x51 << 8);
        if (esp_lcd_panel_io_tx_param(app->panel_io, brightness_command, &level, sizeof(level)) == ESP_OK) {
            app->applied_brightness = brightness;
        }
    }
}

/* =========================== Hardware & Asset Init =========================== */

static void composite_ui_to_render_fb(stage_app_t *self) {
    for (int y = 0; y < kHeight; ++y) {
        const int x0 = self->ui_row_x0[y];
        const int x1 = self->ui_row_x1[y];
        if (x0 > x1) continue;
        const uint32_t *ui_row = self->ui_fb + (size_t)y * kWidth;
        uint16_t *dst_row = self->render_fb + (size_t)y * kWidth;
        for (int x = x0; x <= x1; ++x) {
            const uint32_t argb = ui_row[x];
            if ((argb >> 24) != 0) {
                dst_row[x] = blend_argb8888_over_rgb565(argb, dst_row[x]);
            }
        }
    }
}

static bool init_board_and_display(stage_app_t *self) {
    ESP_ERROR_CHECK_WITHOUT_ABORT(esp_iris_boot_probe());
    const esp_iris_screen_backend_t screen_backend = {
        .begin = iris_screen_begin,
        .read = iris_screen_read,
        .end = iris_screen_end,
        .user_ctx = self,
    };
    ESP_ERROR_CHECK_WITHOUT_ABORT(esp_iris_screen_register(&screen_backend));
    ESP_ERROR_CHECK_WITHOUT_ABORT(esp_iris_rpc_register(
        ESP_IRIS_POINTER_SERVICE_ID, ESP_IRIS_POINTER_METHOD_ID, iris_pointer_rpc, self));
    iris_ota_support_start();

    bsp_board_variant_t variant = BSP_BOARD_VARIANT_V1_0;
    ESP_ERROR_CHECK(bsp_board_variant_get(&variant));
    self->is_v1_0 = (variant == BSP_BOARD_VARIANT_V1_0);

    ESP_ERROR_CHECK(bsp_power_init());
    ESP_ERROR_CHECK(bsp_power_set_vcc_3v3(true));
    ESP_ERROR_CHECK(bsp_power_set_codec_3v3(true));
    vTaskDelay(pdMS_TO_TICKS(10));

    self->dma_done_sem = xSemaphoreCreateCounting(8, 0);
    self->fb_mutex = xSemaphoreCreateMutex();
    if (!self->dma_done_sem || !self->fb_mutex) return false;

    self->fb_bytes = ((size_t)kWidth * kHeight * sizeof(uint16_t) + kFrameAlignment - 1u) &
                     ~(kFrameAlignment - 1u);
    const uint32_t fb_caps =
        MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA | MALLOC_CAP_8BIT | MALLOC_CAP_CACHE_ALIGNED;
    self->pingpong_fb[0] = (uint16_t *)heap_caps_aligned_alloc(64, self->fb_bytes, fb_caps);
    self->pingpong_fb[1] = (uint16_t *)heap_caps_aligned_alloc(64, self->fb_bytes, fb_caps);
    self->ui_fb = (uint32_t *)heap_caps_aligned_alloc(
        16, (size_t)kWidth * kHeight * sizeof(uint32_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!self->pingpong_fb[0] || !self->pingpong_fb[1] || !self->ui_fb) {
        ESP_LOGE(kTag, "Failed to allocate PSRAM framebuffers");
        return false;
    }
    memset(self->ui_fb, 0, (size_t)kWidth * kHeight * sizeof(uint32_t));
    for (int y = 0; y < kHeight; ++y) {
        self->ui_row_x0[y] = kWidth;
        self->ui_row_x1[y] = -1;
    }
    self->render_fb = self->pingpong_fb[0];

    spi_bus_config_t bus;
    memset(&bus, 0, sizeof(bus));
    bus.data0_io_num = BSP_LCD_DATA0;
    bus.data1_io_num = BSP_LCD_DATA1;
    bus.sclk_io_num = self->is_v1_0 ? BSP_LCD_SCL_V1_0 : BSP_LCD_SCL_V1_2;
    bus.data2_io_num = BSP_LCD_DATA2;
    bus.data3_io_num = BSP_LCD_DATA3;
    bus.data4_io_num = GPIO_NUM_NC;
    bus.data5_io_num = GPIO_NUM_NC;
    bus.data6_io_num = GPIO_NUM_NC;
    bus.data7_io_num = GPIO_NUM_NC;
    bus.max_transfer_sz = (int)self->fb_bytes;
    bus.flags = SPICOMMON_BUSFLAG_QUAD;
    ESP_ERROR_CHECK(spi_bus_initialize(BSP_LCD_SPI_HOST, &bus, SPI_DMA_CH_AUTO));

    esp_lcd_panel_io_spi_config_t io_cfg;
    memset(&io_cfg, 0, sizeof(io_cfg));
    io_cfg.cs_gpio_num = BSP_LCD_CS;
    io_cfg.dc_gpio_num = GPIO_NUM_NC;
    io_cfg.spi_mode = 0;
    io_cfg.pclk_hz = 40 * 1000 * 1000;
    io_cfg.trans_queue_depth = 16;
    io_cfg.lcd_cmd_bits = 32;
    io_cfg.lcd_param_bits = 8;
    io_cfg.flags.quad_mode = true;
    io_cfg.flags.psram_dma_direct = true;
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(BSP_LCD_SPI_HOST, &io_cfg, &self->panel_io));

    co5300_vendor_config_t vendor;
    memset(&vendor, 0, sizeof(vendor));
    vendor.init_cmds = kCo5300InitCmds;
    vendor.init_cmds_size = sizeof(kCo5300InitCmds) / sizeof(kCo5300InitCmds[0]);
    vendor.flags.use_qspi_interface = true;

    esp_lcd_panel_dev_config_t panel_cfg;
    memset(&panel_cfg, 0, sizeof(panel_cfg));
    panel_cfg.rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB;
    panel_cfg.bits_per_pixel = 16;
    panel_cfg.reset_gpio_num = self->is_v1_0 ? BSP_LCD_RST_V1_0 : BSP_LCD_RST_V1_2;
    panel_cfg.vendor_config = &vendor;
    ESP_ERROR_CHECK(esp_lcd_new_panel_co5300(self->panel_io, &panel_cfg, &self->panel));
    ESP_ERROR_CHECK(esp_lcd_panel_reset(self->panel));
    ESP_ERROR_CHECK(esp_lcd_panel_init(self->panel));
    ESP_ERROR_CHECK(esp_lcd_panel_mirror(self->panel, false, false));
    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(self->panel, true));

    const esp_lcd_panel_io_callbacks_t cbs = {.on_color_trans_done = on_color_trans_done};
    ESP_ERROR_CHECK(esp_lcd_panel_io_register_event_callbacks(self->panel_io, &cbs, self));
    return true;
}

static bool init_touch(stage_app_t *self) {
    esp_err_t err = bsp_i2c_init();
    self->i2c_bus = bsp_i2c_get_handle();
    if (err != ESP_OK) {
        ESP_LOGW(kTag, "I2C bus init failed: %s", esp_err_to_name(err));
        return false;
    }

    esp_lcd_panel_io_i2c_config_t io_cfg;
    memset(&io_cfg, 0, sizeof(io_cfg));
    io_cfg.dev_addr = ESP_LCD_TOUCH_IO_I2C_CST9220_ADDRESS;
    io_cfg.scl_speed_hz = 400 * 1000;
    io_cfg.control_phase_bytes = 1;
    io_cfg.dc_bit_offset = 0;
    io_cfg.lcd_cmd_bits = 8;
    io_cfg.lcd_param_bits = 8;
    io_cfg.flags.disable_control_phase = true;
    if (esp_lcd_new_panel_io_i2c(self->i2c_bus, &io_cfg, &self->touch_io) != ESP_OK) return false;

    esp_lcd_touch_config_t touch_cfg;
    memset(&touch_cfg, 0, sizeof(touch_cfg));
    touch_cfg.x_max = kWidth - 1;
    touch_cfg.y_max = kHeight - 1;
    touch_cfg.rst_gpio_num = BSP_LCD_TOUCH_RST;
    touch_cfg.int_gpio_num = BSP_LCD_TOUCH_INT;
    if (esp_lcd_touch_new_i2c_cst9220(self->touch_io, &touch_cfg, &self->touch) != ESP_OK) {
        esp_lcd_panel_io_del(self->touch_io);
        self->touch_io = NULL;
        return false;
    }
    return true;
}

static bool init_lvgl(stage_app_t *self) {
    lv_init();
    lv_tick_set_cb(lvgl_tick_cb);

    self->lv_disp = lv_display_create(kWidth, kHeight);
    if (!self->lv_disp) return false;
    lv_display_set_user_data(self->lv_disp, self);
    lv_display_set_color_format(self->lv_disp, LV_COLOR_FORMAT_ARGB8888);
    lv_display_set_buffers(self->lv_disp, self->ui_fb, NULL,
                           (uint32_t)kWidth * kHeight * sizeof(uint32_t),
                           LV_DISPLAY_RENDER_MODE_DIRECT);
    lv_display_set_flush_cb(self->lv_disp, lvgl_flush_cb);

    self->lv_indev = lv_indev_create();
    lv_indev_set_type(self->lv_indev, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(self->lv_indev, lvgl_touch_read_cb);
    lv_indev_set_user_data(self->lv_indev, self);

    const lv_font_t *font = self->ui_font ? self->ui_font : &lv_font_montserrat_16;
    lv_obj_t *scr = lv_screen_active();
    self->scene_screen = scr;
    lv_obj_set_style_bg_opa(scr, LV_OPA_TRANSP, 0);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    self->avatar_hitbox = lv_obj_create(scr);
    lv_obj_remove_style_all(self->avatar_hitbox);
    lv_obj_set_size(self->avatar_hitbox, 480, 430);
    lv_obj_align(self->avatar_hitbox, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_clear_flag(self->avatar_hitbox, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(self->avatar_hitbox, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_PRESS_LOCK);
    lv_obj_add_event_cb(self->avatar_hitbox, on_avatar_touch, LV_EVENT_PRESSED, self);
    lv_obj_add_event_cb(self->avatar_hitbox, on_avatar_touch, LV_EVENT_PRESSING, self);
    lv_obj_add_event_cb(self->avatar_hitbox, on_avatar_touch, LV_EVENT_PRESS_LOST, self);
    lv_obj_add_event_cb(self->avatar_hitbox, on_avatar_touch, LV_EVENT_RELEASED, self);

    /* Top BT status pill with battery ring */
    lv_obj_t *status = lv_button_create(scr);
    lv_obj_set_size(status, 178, 36);
    lv_obj_align(status, LV_ALIGN_TOP_MID, 0, 28);
    lv_obj_set_style_bg_color(status, lv_color_make(19, 27, 38), 0);
    lv_obj_set_style_bg_opa(status, 225, 0);
    lv_obj_set_style_radius(status, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_shadow_width(status, 0, 0);
    lv_obj_set_style_border_width(status, 3, 0);
    lv_obj_set_style_pad_all(status, 0, 0);
    lv_obj_set_style_border_color(status, lv_color_make(74, 85, 104), 0);
    lv_obj_add_event_cb(status, on_device_open, LV_EVENT_CLICKED, self);
    lv_obj_add_event_cb(status, on_draw_battery_ring, LV_EVENT_DRAW_MAIN_END, self);
    self->status_pill = status;

    self->status_text = lv_label_create(status);
    lv_obj_set_width(self->status_text, 152);
    lv_obj_set_style_text_font(self->status_text, font, 0);
    lv_obj_set_style_text_align(self->status_text, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(self->status_text, LV_LABEL_LONG_CLIP);
    lv_obj_align(self->status_text, LV_ALIGN_CENTER, 0, 0);

    init_device_screen(self, font);
    init_stage_menu(self, font);

    self->follow_dance = device_button(scr, 124, 34, on_follow_dance, self);
    lv_obj_align(self->follow_dance, LV_ALIGN_BOTTOM_MID, 0, -52);
    lv_obj_t *follow_label = device_label(self->follow_dance, font, kTextColor);
    lv_label_set_text(follow_label, device_text(self, "跟随编舞", "Follow dance"));
    lv_obj_center(follow_label);
    lv_obj_add_flag(self->follow_dance, LV_OBJ_FLAG_HIDDEN);

    /* Bottom interactive BT pairing / song title & AVRCP transport pill */
    self->hud_box = lv_obj_create(scr);
    lv_obj_set_size(self->hud_box, 376, 36);
    lv_obj_align(self->hud_box, LV_ALIGN_BOTTOM_MID, 0, -10);
    lv_obj_set_ext_click_area(self->hud_box, 10);
    lv_obj_set_style_bg_color(self->hud_box, lv_color_make(14, 18, 28), 0);
    lv_obj_set_style_bg_color(self->hud_box, lv_color_make(28, 38, 56), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(self->hud_box, 195, 0);
    lv_obj_set_style_border_color(self->hud_box, lv_color_make(120, 210, 255), 0);
    lv_obj_set_style_border_opa(self->hud_box, 100, 0);
    lv_obj_set_style_border_width(self->hud_box, 1, 0);
    lv_obj_set_style_radius(self->hud_box, 18, 0);
    lv_obj_set_style_pad_all(self->hud_box, 0, 0);
    lv_obj_clear_flag(self->hud_box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(self->hud_box, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_PRESS_LOCK);
    lv_obj_add_event_cb(self->hud_box, on_hud_touch, LV_EVENT_PRESSED, self);
    lv_obj_add_event_cb(self->hud_box, on_hud_touch, LV_EVENT_PRESS_LOST, self);
    lv_obj_add_event_cb(self->hud_box, on_hud_touch, LV_EVENT_RELEASED, self);

    self->hud_meta_label = lv_label_create(self->hud_box);
    lv_obj_clear_flag(self->hud_meta_label, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_width(self->hud_meta_label, 354);
    lv_label_set_long_mode(self->hud_meta_label, LV_LABEL_LONG_CLIP);
    lv_obj_set_style_text_align(self->hud_meta_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(self->hud_meta_label, font, 0);
    lv_obj_set_style_text_color(self->hud_meta_label, lv_color_hex(kTextColor), 0);
    lv_obj_align(self->hud_meta_label, LV_ALIGN_CENTER, 0, 0);

    update_status_bar(self);
    update_hud_text(self, true);
    lv_timer_handler();
    return true;
}

static bool load_stage_assets(stage_app_t *self) {
    const mmap_assets_config_t cfg = {
        .partition_label = "assets",
        .max_files = 16,
        .checksum = 0,
        .flags = {.mmap_enable = 1, .full_check = 0},
    };
    if (mmap_assets_new(&cfg, &self->assets) != ESP_OK || !self->assets) {
        ESP_LOGE(kTag, "Could not mount assets partition");
        return false;
    }

    const asset_span_t font_span = find_asset(self->assets, "font_stage_ui.bin");
    if (font_span.data && font_span.size > 0) {
        self->ui_font = cbin_font_create((uint8_t *)font_span.data);
    }

    const asset_span_t bg = find_asset(self->assets, "live_stage.bg");
    uint32_t decoded_size = 0;
    if (bg.data && bg.size > 8 && memcmp(bg.data, "ZBG1", 4) == 0) {
        memcpy(&decoded_size, bg.data + 4, 4);
    }
    if (decoded_size != self->fb_bytes) {
        ESP_LOGE(kTag, "Invalid live_stage.bg size");
        return false;
    }
    self->stage_bg = heap_caps_malloc(self->fb_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!self->stage_bg ||
        !stage_asset_inflate(bg.data + 8, bg.size - 8, (uint8_t *)self->stage_bg, self->fb_bytes)) {
        ESP_LOGE(kTag, "Failed to inflate live_stage.bg");
        return false;
    }

    self->graded_bg = heap_caps_malloc(self->fb_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!self->graded_bg) self->prefs.value[STAGE_PREF_THEME] = 0;
    else if (self->prefs.value[STAGE_PREF_THEME])
        stage_fx_theme(self->graded_bg, self->stage_bg, self->prefs.value[STAGE_PREF_THEME]);

    const asset_span_t primary = find_asset(self->assets, "stage_primary.rig2");
    const asset_span_t alternate = find_asset(self->assets, "stage_role.rig2");
    const asset_span_t scene = primary.data ? primary : alternate;
    const asset_span_t dance = find_asset(self->assets, "dance.bin");
    const asset_span_t extra = find_asset(self->assets, "extra.bin");
    const asset_span_t fingers = find_asset(self->assets, "fingers.bin");
    const asset_span_t hands = find_asset(self->assets, "hands.bin");
    const asset_span_t idle_vrma = find_asset(self->assets, "idle_vrma.bin");
    if (!scene.data || !dance.data || !extra.data || !fingers.data || !idle_vrma.data) {
        ESP_LOGE(kTag, "Missing Tianyi VMD assets in assets partition");
        return false;
    }
#ifdef CONFIG_TIANYI_STAGE_CORRECTIONS
    demo_stage_art_only();
#endif
    ESP_LOGI(kTag, "Stage role %.4s bytes=%u", (const char *)scene.data, (unsigned)scene.size);
    if (!demo_init(scene.data, scene.size, dance.data, dance.size) ||
        !demo_extra(extra.data, extra.size) ||
        !demo_fingers(fingers.data, fingers.size) ||
        !demo_hand_atlas(hands.data, hands.size) ||
        !demo_idle_clips(idle_vrma.data, idle_vrma.size)) {
        ESP_LOGE(kTag, "Failed to initialize Tianyi VMD renderer");
        return false;
    }
    if (primary.data && alternate.data) {
        self->dual_role = demo_attach_role(alternate.data, alternate.size);
        if (!self->dual_role) ESP_LOGE(kTag, "Alternate load failed; staying on primary");
        else ESP_LOGI(kTag, "Dual stage ready %.4s + RIG2 (%u bytes)",
                      (const char *)scene.data, (unsigned)alternate.size);
    }
    return true;
}

/* =========================== Main Loop =========================== */

static void apply_touch_overrides(stage_app_t *self, float dt) {
    if (self->dragging && !self->drag_rotating) {
        const float tx = clampf_val(((float)self->drag_x - STAGE_CENTER_X) / 140.0f, -1.0f, 1.0f);
        const float ty = clampf_val(((float)self->drag_y - (STAGE_CENTER_Y - 76.0f)) / 140.0f, -1.0f, 1.0f);
        demo_look(tx * 0.85f, ty * 0.65f);
    }
    if (self->pat_active) {
        self->pat_time_s += dt;
        if (self->pat_time_s >= 1.85f) {
            self->pat_active = false;
        }
    }
}

bool stage_app_init(stage_app_t *app) {
    memset(app, 0, sizeof(*app));
    app->remote_touch_lock = (portMUX_TYPE)portMUX_INITIALIZER_UNLOCKED;
    atomic_init(&app->battery_sample, -1);
    app->battery_level = -1;
    atomic_init(&app->iris_lock_timeouts, 0);
    atomic_init(&app->iris_ready_idx, -1);
    atomic_init(&app->iris_screen_active, false);
    atomic_init(&app->iris_input_width, (uint16_t)kWidth);
    app->applied_brightness = -1;

    stage_preferences_load(&app->prefs);
    if (!init_board_and_display(app)) return false;
    (void)init_touch(app);
    if (!load_stage_assets(app)) return false;
    if (!init_lvgl(app)) return false;

    stage_vmd_init(esp_random() ^ (uint32_t)esp_timer_get_time());
    if (!stage_audio_start(&app->audio, app->prefs.value[STAGE_PREF_VOLUME])) {
        show_hud_toast(app, device_text(app, STAGE_UI_BT_ERROR, STAGE_UI_BT_ERROR_EN), 4000);
    } else {
        show_hud_toast(app, device_text(app, STAGE_UI_BT_WAIT, STAGE_UI_BT_WAIT_EN), 3200);
    }
    xTaskCreate(battery_task, "stage_bat", 3072, app, 1, NULL);
    ESP_LOGI(kTag, "Live Stage BT Speaker ready");
    return true;
}

static void update_controls(stage_app_t *app, int64_t now) {
    const bool hide = (app->bt_is_playing || app->free_start_us) &&
        app->prefs.value[STAGE_PREF_MODE] != 2 && lv_screen_active() == app->scene_screen &&
        now - app->last_touch_us >= 5000000 && now >= app->controls_until_us &&
        now >= app->hud_toast_until_us && !app->manual_yaw && !app->dragging;
    if (hide == app->immersive) return;
    app->immersive = hide;
    lv_obj_t *controls[] = {app->status_pill, app->hud_box, app->gear, app->stage_button};
    for (unsigned i = 0; i < sizeof(controls) / sizeof(controls[0]); ++i) {
        if (hide) lv_obj_add_flag(controls[i], LV_OBJ_FLAG_HIDDEN);
        else lv_obj_clear_flag(controls[i], LV_OBJ_FLAG_HIDDEN);
    }
}

void stage_app_run(stage_app_t *app) {
    int64_t prev_us = esp_timer_get_time();
    app->fps_window_start_us = prev_us;
    app->last_touch_us = prev_us;
    int64_t perf_log_us = prev_us;
    uint32_t log_done = app->display_frames.completed;
    int64_t last_sound_us = 0;

    for (;;) {
        const int64_t now_us = esp_timer_get_time();
        const float dt_s = clampf_val((float)(now_us - prev_us) * 1e-6f, 0.004f, 0.06f);
        prev_us = now_us;

        lv_timer_handler();
        if (app->prefs_changed && now_us - app->prefs_changed_us >= 600000) {
            stage_preferences_save(&app->prefs, app->prefs_changed);
            app->prefs_changed = 0;
        }
        update_battery(app);
        poll_bt_status(app);
        update_hud_text(app, false);
        update_controls(app, now_us);

        bool ready = false;
        if (xSemaphoreTake(app->fb_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
            const int64_t render_start = esp_timer_get_time();
            app->render_fb = app->pingpong_fb[app->draw_idx];

            if (app->fx.spotlight_s > 0.0f) {
                app->fx.spotlight_s = fmaxf(0.0f, app->fx.spotlight_s - dt_s);
            }
            const float raw_lvl = (float)stage_audio_level(&app->audio) * (1.0f / 255.0f);
            app->fx.bt_level += (raw_lvl - app->fx.bt_level) * (raw_lvl > app->fx.bt_level ? 0.35f : 0.12f);

            const float clock_s = (float)(now_us % 600000000LL) * 1e-6f;
            const unsigned mode = app->prefs.value[STAGE_PREF_MODE];
            if (!app->bt_is_playing || mode == 2) last_sound_us = 0;
            else if (raw_lvl > .025f) last_sound_us = now_us;
            bool running = false;
            float period_blocks = 50.0f;
            float beat_target = -1.0f;
            float energy = app->fx.bt_level;
            float vocal = 0.0f;
            float vocal_round = 0.0f;
            float vocal_wide = 0.5f;

            if (mode == 2) {
                app->free_start_us = 0;
                app->fx.bt_level = 0.0f;
                running = false;
            } else if (app->bt_is_playing) {
                app->free_start_us = 0;
                running = stage_audio_ready(&app->audio) && last_sound_us != 0 &&
                          now_us - last_sound_us < 1500000;
                period_blocks = stage_audio_period_blocks(&app->audio);
                beat_target = (float)stage_audio_beat_index(&app->audio) + stage_audio_beat_phase(&app->audio);
                vocal = clampf_val((float)stage_audio_vocal_level(&app->audio) * (1.4f / 255.0f), 0.0f, 1.0f);
                vocal_round = (float)stage_audio_vocal_round(&app->audio) * (1.0f / 255.0f);
                vocal_wide = (float)stage_audio_vocal_wide(&app->audio) * (1.0f / 255.0f);
            } else if (mode == 1) {
                if (!app->free_start_us) app->free_start_us = now_us;
                const int64_t age = now_us - app->free_start_us;
                running = true;
                period_blocks = 50.0f;
                beat_target = (float)age * 2e-6f;
                energy = ((age / 16000000) % 2) ? 0.72f : 0.42f;
                app->fx.bt_level = energy;
            } else {
                app->free_start_us = 0;
                running = false;
            }

            apply_touch_overrides(app, dt_s);
            const bool manual = app->drag_rotating || app->manual_yaw;
            if (app->manual_yaw && !app->drag_rotating) {
                /* Snap smoothly onto the nearest 22.5-degree head slice once released
                 * so static holds stay crisp instead of resting mid-crossfade. */
                const float snapped = roundf(app->display_yaw / 22.5f) * 22.5f;
                const float diff = snapped - app->display_yaw;
                if (fabsf(diff) > 0.15f) {
                    app->display_yaw += diff * (1.0f - expf(-14.0f * dt_s));
                } else {
                    app->display_yaw = snapped;
                }
            } else if (!manual) {
                if (app->returning_to_dance && fabsf(app->display_yaw) > 0.5f) {
                    app->display_yaw *= expf(-9.0f * dt_s);
                } else {
                    app->display_yaw = 0.0f;
                    app->returning_to_dance = false;
                }
            }

            const float beat_frac = beat_target >= 0.0f ? (beat_target - floorf(beat_target)) : 0.0f;
            app->fx.beat = running ? expf(-5.0f * beat_frac) : 0.0f;
            const uint16_t *bg = app->prefs.value[STAGE_PREF_THEME] ? app->graded_bg : app->stage_bg;
            stage_fx_draw_backdrop(app->render_fb, bg, clock_s, &app->fx);

            const bool pat_now = app->pat_trigger;
            app->pat_trigger = false;
            const float actor_x = stage_vmd_step(running, period_blocks, beat_target, energy,
                                                 vocal, vocal_round, vocal_wide,
                                                 app->display_yaw, pat_now, dt_s, app->render_fb);
            if (isfinite(actor_x)) {
                app->fx.actor_x = actor_x;
                if (app->pat_active) {
                    stage_fx_draw_pat_sparkles(app->render_fb, (int)STAGE_CENTER_X, 166, app->pat_time_s);
                }
                stage_fx_draw_foreground(app->render_fb, clock_s, actor_x, STAGE_CENTER_Y, &app->fx);
                composite_ui_to_render_fb(app);
                app->display_frames.render_us += esp_timer_get_time() - render_start;
                ++app->display_frames.rendered;
                stage_swap_rgb565(app->render_fb, app->render_fb, (size_t)kWidth * kHeight);
                ready = esp_cache_msync(app->render_fb, app->fb_bytes,
                                        ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED) == ESP_OK;
                if (!ready) ++app->display_frames.sync_errors;
            } else {
                app->display_frames.render_us += esp_timer_get_time() - render_start;
                ++app->display_frames.render_errors;
            }
            xSemaphoreGive(app->fb_mutex);
        } else {
            ++app->display_frames.lock_timeouts;
        }

        bool idle = true;
        if (app->display_frames.in_flight) {
            const int64_t wait_start = esp_timer_get_time();
            idle = lcd_frame_wait(&app->display_frames, app->dma_done_sem, pdMS_TO_TICKS(500));
            app->display_frames.dma_wait_us += esp_timer_get_time() - wait_start;
        }
        if (idle) apply_display_preferences(app, now_us);
        const bool submitted = lcd_frame_submit(&app->display_frames, app->panel,
                                                app->pingpong_fb[app->draw_idx], kWidth, kHeight,
                                                ready, !app->screen_off);
        // With the panel off, Iris can still read successfully rendered frames.
        if (submitted || (ready && idle && app->screen_off && atomic_load(&app->iris_screen_active))) {
            atomic_store(&app->iris_ready_idx, app->draw_idx);
            app->draw_idx ^= 1;
        }

        const int64_t sample_us = esp_timer_get_time();
        const int64_t win_us = sample_us - app->fps_window_start_us;
        if (win_us >= 500000) {
            app->fps = (float)(app->display_frames.completed - app->previous_completed) * 1e6f / (float)win_us;
            app->previous_completed = app->display_frames.completed;
            app->fps_window_start_us = sample_us;
            if (sample_us - perf_log_us >= 5000000) {
                const lcd_frame_present_t *stats = &app->display_frames;
                const float interval_fps = (stats->completed - log_done) * 1e6f / (sample_us - perf_log_us);
                log_done = stats->completed;
                ESP_LOGI(kTag, "LiveStage LCD DMA %.1f FPS iris=%d bt=%d rendered=%u submitted=%u "
                         "done=%u skipped=%u lock_timeout=%u draw_err=%u sync_err=%u "
                         "dma_timeout=%u submit_err=%u bytes=%llu render_us=%llu dma_wait_us=%llu screen_off_frames=%u iris_timeout=%u",
                         interval_fps, (int)atomic_load(&app->iris_screen_active), (int)app->bt_was_connected,
                         (unsigned)stats->rendered, (unsigned)stats->submitted, (unsigned)stats->completed,
                         (unsigned)stats->skipped, (unsigned)stats->lock_timeouts, (unsigned)stats->render_errors,
                         (unsigned)stats->sync_errors, (unsigned)stats->dma_timeouts, (unsigned)stats->submit_errors,
                         (unsigned long long)stats->submitted_bytes, (unsigned long long)stats->render_us,
                         (unsigned long long)stats->dma_wait_us, (unsigned)stats->screen_off_frames,
                         atomic_load(&app->iris_lock_timeouts));
                ESP_LOGI(kTag, "free bytes internal=%u psram=%u min_psram=%u",
                         (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                         (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
                         (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM));
                perf_log_us = sample_us;
            }
        }

        const int64_t elapsed_ms = (esp_timer_get_time() - now_us) / 1000;
        const int32_t sleep_ms = (int32_t)kTargetFrameMs - (int32_t)elapsed_ms;
        vTaskDelay(pdMS_TO_TICKS(sleep_ms > 2 ? sleep_ms : 2));
    }
}
