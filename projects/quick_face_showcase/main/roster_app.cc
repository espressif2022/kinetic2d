#include "roster_app.h"

#include "action_labels.h"
#include "config.h"

#include <cJSON.h>
#include <cbin_font.h>
#include <driver/gpio.h>
#include <esp_cache.h>
#include <esp_efuse.h>
#include <esp_efuse_table.h>
#include <esp_heap_caps.h>
#include <esp_lcd_co5300.h>
#include <esp_lcd_touch_cst9220.h>
#include <esp_log.h>
#include <esp_timer.h>
extern "C" {
#include <iris_ota_support.h>
}

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <new>
#include <utility>

namespace {
constexpr const char* kTag = "QuickFaceShowcase";
constexpr uint32_t kFrameAlignment = 64;
constexpr uint32_t kTargetFrameMs = 25;

constexpr uint32_t kGlassText = 0x1C2734;
constexpr uint32_t kGlassIcon = 0x46586B;
constexpr uint32_t kGlassBg = 0xFFFFFF;
constexpr uint32_t kGlassPressedBg = 0xE2EBF4;
constexpr uint32_t kLockCheckedBg = 0x248A6C;
constexpr uint32_t kLockCheckedBorder = 0xAAEED6;
constexpr int kHudProgressWidth = 208;
constexpr int64_t kTapMaxUs = 260000;
constexpr int64_t kDoubleTapGapUs = 340000;
constexpr int kDragThreshold = 8;
constexpr int kDoubleTapRadius = 24;

uint32_t AccentFromPalette(uint32_t rgb) {
    const float r = static_cast<float>((rgb >> 16) & 0xFF);
    const float g = static_cast<float>((rgb >> 8) & 0xFF);
    const float b = static_cast<float>(rgb & 0xFF);
    const float m = (r + g + b) / 3.0f;
    const auto adj = [m](float c) -> uint32_t {
        const float v = (m + (c - m) * 1.75f) * 0.76f;
        return static_cast<uint32_t>(v < 0.0f ? 0.0f : (v > 255.0f ? 255.0f : v + 0.5f));
    };
    return (adj(r) << 16) | (adj(g) << 8) | adj(b);
}

int SquaredDistance(lv_point_t a, lv_point_t b) {
    const int dx = a.x - b.x;
    const int dy = a.y - b.y;
    return dx * dx + dy * dy;
}

void StyleGlassPill(lv_obj_t* control, int radius = LV_RADIUS_CIRCLE) {
    lv_obj_set_style_bg_color(control, lv_color_hex(kGlassBg), 0);
    lv_obj_set_style_bg_opa(control, 206, 0);
    lv_obj_set_style_bg_color(control, lv_color_hex(kGlassPressedBg), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(control, 236, LV_STATE_PRESSED);
    lv_obj_set_style_border_color(control, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_border_opa(control, 240, 0);
    lv_obj_set_style_border_width(control, 1, 0);
    lv_obj_set_style_radius(control, radius, 0);
    lv_obj_set_style_shadow_width(control, 0, 0);
}

const co5300_lcd_init_cmd_t kCo5300InitCmds[] = {
    {0x11, nullptr, 0, 600},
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
    {0x29, nullptr, 0, 600},
};

bool ParseHexRgb(const char* str, uint32_t& out_rgb) {
    if (!str) return false;
    if (str[0] == '#') ++str;
    if (std::strlen(str) != 6) return false;
    uint32_t value = 0;
    for (int i = 0; i < 6; ++i) {
        const char ch = str[i];
        uint32_t nibble = 0;
        if (ch >= '0' && ch <= '9') {
            nibble = static_cast<uint32_t>(ch - '0');
        } else if (ch >= 'a' && ch <= 'f') {
            nibble = static_cast<uint32_t>(ch - 'a' + 10);
        } else if (ch >= 'A' && ch <= 'F') {
            nibble = static_cast<uint32_t>(ch - 'A' + 10);
        } else {
            return false;
        }
        value = (value << 4) | nibble;
    }
    out_rgb = value;
    return true;
}

const char* JsonStr(cJSON* obj, const char* key, const char* fallback = "") {
    if (!obj) return fallback;
    const char* s = cJSON_GetStringValue(cJSON_GetObjectItem(obj, key));
    return s ? s : fallback;
}

// One idle loop and two speech loops for each Quick Face portrait.
float ClipSeconds(const std::string& action, uint32_t duration_ms) {
    const unsigned loops = action == "speak" ? 2U : 1U;
    return duration_ms * 0.001f * loops;
}

float SyntheticExpressionDuration(std::string_view id) {
    if (id == "sparkle") return 2.0f;
    if (id == "angry") return 1.8f;
    if (id == "cry") return 2.2f;
    return 0.0f;
}

float SmoothEnvelope(float elapsed_s, float duration_s, float fade_in = 0.22f, float fade_out = 0.30f) {
    if (duration_s <= 0.0f) return 0.0f;
    const float a = std::clamp(elapsed_s / std::max(0.05f, fade_in), 0.0f, 1.0f);
    const float b = std::clamp((duration_s - elapsed_s) / std::max(0.05f, fade_out), 0.0f, 1.0f);
    return std::min(a, b);
}

void ApplyPortraitExpressionFx(em_scene_player_t* player, std::string_view action_id, float elapsed_s) {
    if (!player || !player->asset) return;
    em_scene_face_fx_t fx{};
    auto drive = [&](const char* name, float value, float weight = 1.0f) {
        const int ch = em_scene_player_find_channel(player->asset, name);
        if (ch >= 0) em_scene_player_set_channel_override(player, ch, value, weight);
    };
    const bool has_native_clip = em_scene_player_find_clip(player->asset, std::string(action_id).c_str()) >= 0;
    if (!has_native_clip && action_id == "sparkle") {
        const float dur = SyntheticExpressionDuration(action_id);
        const float env = SmoothEnvelope(elapsed_s, dur, 0.18f, 0.32f);
        const float twinkle = 0.84f + 0.16f * std::sin(elapsed_s * 14.0f);
        fx.sparkle = env * twinkle;
        fx.mouth_cat = env * 0.90f;
        drive("eye_open", 1.0f, env);
        drive("blush", 0.45f * env, env);
        drive("head_y", -4.2f * env * (0.5f + 0.5f * std::sin(elapsed_s * 7.0f)), env);
        drive("roll", 0.055f * env * std::sin(elapsed_s * 4.5f), env);
    } else if (!has_native_clip && action_id == "angry") {
        const float dur = SyntheticExpressionDuration(action_id);
        const float env = SmoothEnvelope(elapsed_s, dur, 0.16f, 0.28f);
        fx.anger = env;
        drive("eye_open", 1.0f, env);
        drive("mouth_smile", -0.88f * env, env);
        drive("blush", 0.42f * env, env);
        drive("head_y", 3.2f * env, env);
        drive("roll", 0.055f * env * std::sin(elapsed_s * 18.0f), env);
    } else if (!has_native_clip && action_id == "cry") {
        const float dur = SyntheticExpressionDuration(action_id);
        const float env = SmoothEnvelope(elapsed_s, dur, 0.22f, 0.32f);
        fx.tears = env;
        fx.mouth_wave = env * 0.95f;
        drive("eye_open", 1.0f, env);
        drive("blush", 0.38f * env, env);
        drive("head_y", env * (4.5f + 1.4f * std::sin(elapsed_s * 9.0f)), env);
        drive("roll", -0.055f * env * std::cos(elapsed_s * 4.5f), env);
    } else if (action_id == "sad" && em_scene_player_find_channel(player->asset, "fx_tears") < 0) {
        fx.tears = 0.85f * SmoothEnvelope(elapsed_s, 2.4f, 0.30f, 0.40f);
    } else if (action_id == "shy" && em_scene_player_find_channel(player->asset, "mouth_wave") < 0) {
        const float env = SmoothEnvelope(elapsed_s, 2.2f, 0.30f, 0.35f);
        fx.mouth_wave = 0.82f * env;
        drive("mouth_open", 0.0f, env);
    }
    em_scene_player_set_face_fx(player, &fx);
}

void ConfigureOutputPin(gpio_num_t pin, int level, gpio_mode_t mode = GPIO_MODE_OUTPUT) {
    gpio_config_t cfg{};
    cfg.pin_bit_mask = BIT64(pin);
    cfg.mode = mode;
    cfg.pull_up_en = GPIO_PULLUP_DISABLE;
    cfg.pull_down_en = GPIO_PULLDOWN_DISABLE;
    cfg.intr_type = GPIO_INTR_DISABLE;
    ESP_ERROR_CHECK(gpio_set_level(pin, level));
    ESP_ERROR_CHECK(gpio_config(&cfg));
}

void SwapRgb565(uint16_t* dst, const uint16_t* src, size_t pixel_count) {
    if (!dst || !src || pixel_count == 0) return;
    if ((reinterpret_cast<uintptr_t>(dst) & 3u) == 0u &&
        (reinterpret_cast<uintptr_t>(src) & 3u) == 0u) {
        const auto* src32 = reinterpret_cast<const uint32_t*>(src);
        auto* dst32 = reinterpret_cast<uint32_t*>(dst);
        const size_t pairs = pixel_count / 2;
#if defined(__GNUC__)
#pragma GCC unroll 8
#endif
        for (size_t i = 0; i < pairs; ++i) {
            const uint32_t v = src32[i];
            dst32[i] = ((v & 0x00FF00FFu) << 8) | ((v & 0xFF00FF00u) >> 8);
        }
        if ((pixel_count & 1u) != 0u) {
            const uint16_t v = src[pixel_count - 1];
            dst[pixel_count - 1] = static_cast<uint16_t>((v << 8) | (v >> 8));
        }
        return;
    }
    for (size_t i = 0; i < pixel_count; ++i) {
        const uint16_t v = src[i];
        dst[i] = static_cast<uint16_t>((v << 8) | (v >> 8));
    }
}

void DrawFloorShadow(uint16_t* fb, int fb_w, int fb_h, float cx, float cy,
                     float scale_ratio, float yaw_degrees, float elevation_px = 0.0f) {
    if (!fb || fb_w <= 0 || fb_h <= 0 || scale_ratio <= 0.0f) return;
    const float elev = std::max(0.0f, elevation_px);
    const float air_scale = 1.0f / (1.0f + elev * 0.014f);
    const float rx_scale = 1.0f + 0.30f * std::fabs(std::cos(yaw_degrees * (3.14159265f / 180.0f)));
    const float rx = 24.0f * scale_ratio * rx_scale * air_scale;
    const float ry = 5.4f * scale_ratio * (0.75f + 0.25f * air_scale);
    const float max_alpha = 78.0f / (1.0f + elev * 0.025f);
    if (rx <= 0.5f || ry <= 0.5f) return;

    const int x0 = std::max(0, static_cast<int>(std::floor(cx - rx)));
    const int x1 = std::min(fb_w - 1, static_cast<int>(std::ceil(cx + rx)));
    const int y0 = std::max(0, static_cast<int>(std::floor(cy - ry)));
    const int y1 = std::min(fb_h - 1, static_cast<int>(std::ceil(cy + ry)));
    if (x0 > x1 || y0 > y1) return;

    const float inv_rx2 = 1.0f / (rx * rx);
    const float inv_ry2 = 1.0f / (ry * ry);
    constexpr uint32_t sr5 = 4u, sg6 = 8u, sb5 = 5u;

    for (int py = y0; py <= y1; ++py) {
        const float dy = (static_cast<float>(py) + 0.5f) - cy;
        const float dy2 = dy * dy * inv_ry2;
        if (dy2 >= 1.0f) continue;
        uint16_t* dst = fb + py * fb_w + x0;
        for (int px = x0; px <= x1; ++px, ++dst) {
            const float dx = (static_cast<float>(px) + 0.5f) - cx;
            const float d2 = dx * dx * inv_rx2 + dy2;
            if (d2 >= 1.0f) continue;
            const float falloff = d2 < 0.55f ? 1.0f : (1.0f - d2) / 0.45f;
            const uint32_t alpha = static_cast<uint32_t>(max_alpha * falloff);
            if (alpha == 0u) continue;
            const uint32_t inv_a = 255u - alpha;
            const uint16_t d = *dst;
            const uint32_t dr = (d >> 11) & 31u;
            const uint32_t dg = (d >> 5) & 63u;
            const uint32_t db = d & 31u;
            const uint32_t or5 = (sr5 * alpha + dr * inv_a + 127u) / 255u;
            const uint32_t og6 = (sg6 * alpha + dg * inv_a + 127u) / 255u;
            const uint32_t ob5 = (sb5 * alpha + db * inv_a + 127u) / 255u;
            *dst = static_cast<uint16_t>((or5 << 11) | (og6 << 5) | ob5);
        }
    }
}

inline uint16_t BlendArgb8888OverRgb565(uint32_t argb, uint16_t bg) {
    const uint8_t a = static_cast<uint8_t>(argb >> 24);
    if (a == 0) return bg;
    if (a == 255) {
        const uint8_t r = static_cast<uint8_t>(argb >> 16);
        const uint8_t g = static_cast<uint8_t>(argb >> 8);
        const uint8_t b = static_cast<uint8_t>(argb);
        return static_cast<uint16_t>(((r & 0xF8U) << 8) | ((g & 0xFCU) << 3) | (b >> 3));
    }
    const int bg_r = (bg >> 11) & 0x1F;
    const int bg_g = (bg >> 5) & 0x3F;
    const int bg_b = bg & 0x1F;
    const int fg_r = (argb >> 19) & 0x1F;
    const int fg_g = (argb >> 10) & 0x3F;
    const int fg_b = (argb >> 3) & 0x1F;
    const int inv = 255 - a;
    const int r5 = (fg_r * a + bg_r * inv + 127) / 255;
    const int g6 = (fg_g * a + bg_g * inv + 127) / 255;
    const int b5 = (fg_b * a + bg_b * inv + 127) / 255;
    return static_cast<uint16_t>((r5 << 11) | (g6 << 5) | b5);
}
}  // namespace

RosterApp::~RosterApp() {
    if (imu_) bmi270_sensor_del(&imu_);
    UnloadCurrentModel(false);
    if (scene_canvas_) {
        em_canvas_destroy(scene_canvas_);
        scene_canvas_ = nullptr;
    }
    if (ui_font_) {
        cbin_font_delete(ui_font_);
        ui_font_ = nullptr;
    }
    for (auto*& fb : pingpong_fb_) {
        if (fb) {
            heap_caps_free(fb);
            fb = nullptr;
        }
    }
    if (background_tiles_) {
        heap_caps_free(background_tiles_);
        background_tiles_ = nullptr;
    }
    if (ui_fb_) {
        heap_caps_free(ui_fb_);
        ui_fb_ = nullptr;
    }
    if (dma_done_sem_) vSemaphoreDelete(dma_done_sem_);
    if (fb_mutex_) vSemaphoreDelete(fb_mutex_);
}

bool RosterApp::OnColorTransDone(esp_lcd_panel_io_handle_t, esp_lcd_panel_io_event_data_t*,
                                 void* arg) {
    auto* self = static_cast<RosterApp*>(arg);
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(self->dma_done_sem_, &woken);
    return woken == pdTRUE;
}

esp_err_t RosterApp::IrisScreenBegin(const esp_iris_media_desc_t* requested,
                                     esp_iris_media_desc_t* actual, uint32_t* total_size,
                                     void* user_ctx) {
    auto* self = static_cast<RosterApp*>(user_ctx);
    if (!self || !actual || !total_size || !self->fb_mutex_ || self->iris_snapshot_fb_) {
        return ESP_ERR_INVALID_STATE;
    }
    const uint16_t width = requested && requested->width
        ? std::clamp<uint16_t>(requested->width, 96, kWidth) : kWidth;
    self->iris_snapshot_bytes_ = sizeof(uint16_t) * width * width;
    self->iris_snapshot_fb_ = static_cast<uint16_t*>(
        heap_caps_malloc(self->iris_snapshot_bytes_, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!self->iris_snapshot_fb_) return ESP_ERR_NO_MEM;
    self->iris_snapshot_width_ = width;
    self->iris_input_width_.store(width);
    *actual = esp_iris_media_desc_t{};
    actual->width = width;
    actual->height = width;
    actual->stride = width * 2;
    actual->format = ESP_IRIS_PIXEL_FORMAT_RGB565;
    *total_size = static_cast<uint32_t>(self->iris_snapshot_bytes_);
    return ESP_OK;
}

esp_err_t RosterApp::IrisScreenRead(uint32_t offset, uint8_t* out, size_t capacity,
                                    size_t* out_size, void* user_ctx) {
    auto* self = static_cast<RosterApp*>(user_ctx);
    if (!self || !self->iris_snapshot_fb_ || offset > self->iris_snapshot_bytes_) {
        return ESP_ERR_INVALID_ARG;
    }
    if (offset == 0) {
        if (xSemaphoreTake(self->fb_mutex_, pdMS_TO_TICKS(100)) != pdTRUE) {
            ++self->iris_lock_timeouts_;
            return ESP_ERR_TIMEOUT;
        }
        const int ready = self->iris_ready_idx_.load();
        if (ready < 0) {
            xSemaphoreGive(self->fb_mutex_);
            return ESP_ERR_INVALID_STATE;
        }
        const auto* src = self->pingpong_fb_[ready];
        const auto width = self->iris_snapshot_width_;
        auto* dst = self->iris_snapshot_fb_;
        if (width == kWidth) {
            SwapRgb565(dst, src, kWidth * kHeight);
        } else {
            for (int y = 0; y < width; ++y) {
                const auto* row = src + (y * kHeight / width) * kWidth;
                for (int x = 0; x < width; ++x) {
                    *dst++ = __builtin_bswap16(row[x * kWidth / width]);
                }
            }
        }
        ++self->iris_frames_;
        if (self->loading_model_.load()) ++self->iris_frames_during_load_;
        xSemaphoreGive(self->fb_mutex_);
    }
    const size_t rem = self->iris_snapshot_bytes_ - offset;
    *out_size = capacity < rem ? capacity : rem;
    std::memcpy(out, reinterpret_cast<const uint8_t*>(self->iris_snapshot_fb_) + offset, *out_size);
    return ESP_OK;
}

void RosterApp::IrisScreenEnd(void* user_ctx) {
    auto* self = static_cast<RosterApp*>(user_ctx);
    if (self && self->iris_snapshot_fb_) {
        heap_caps_free(self->iris_snapshot_fb_);
        self->iris_input_width_.store(kWidth);
        self->iris_snapshot_fb_ = nullptr;
        self->iris_snapshot_bytes_ = 0;
    }
}

esp_err_t RosterApp::IrisPointerRpc(const esp_iris_rpc_request_t* request, uint8_t* response,
                                    size_t response_capacity, size_t* response_size,
                                    void* user_ctx) {
    auto* self = static_cast<RosterApp*>(user_ctx);
    if (!self || !request || !request->payload ||
        request->payload_size != ESP_IRIS_POINTER_MESSAGE_SIZE ||
        !response || response_capacity < ESP_IRIS_POINTER_MESSAGE_SIZE || !response_size) {
        return ESP_ERR_INVALID_ARG;
    }

    const uint8_t phase = request->payload[0];
    int16_t x = 0;
    int16_t y = 0;
    std::memcpy(&x, request->payload + 2, sizeof(x));
    std::memcpy(&y, request->payload + 4, sizeof(y));

    const int input_max = self->iris_input_width_.load() - 1;
    auto native = [input_max](int value) -> int16_t {
        return (std::clamp(value, 0, input_max) * (kWidth - 1) + input_max / 2) / input_max;
    };
    RemoteTouchEvent ev{};
    ev.x = native(x);
    ev.y = native(y);
    ev.pressed = (phase == 0 || phase == 1);

    taskENTER_CRITICAL(&self->remote_touch_lock_);
    if (self->remote_touch_count_ < self->remote_touch_queue_.size()) {
        self->remote_touch_queue_[self->remote_touch_tail_] = ev;
        self->remote_touch_tail_ = (self->remote_touch_tail_ + 1) % self->remote_touch_queue_.size();
        ++self->remote_touch_count_;
    }
    taskEXIT_CRITICAL(&self->remote_touch_lock_);

    std::memcpy(response, request->payload, ESP_IRIS_POINTER_MESSAGE_SIZE);
    *response_size = ESP_IRIS_POINTER_MESSAGE_SIZE;
    return ESP_OK;
}

bool RosterApp::InitBoardAndDisplay() {
    ESP_ERROR_CHECK_WITHOUT_ABORT(esp_iris_boot_probe());
    const esp_iris_screen_backend_t screen_backend = {
        .begin = IrisScreenBegin,
        .read = IrisScreenRead,
        .end = IrisScreenEnd,
        .user_ctx = this,
    };
    ESP_ERROR_CHECK_WITHOUT_ABORT(esp_iris_screen_register(&screen_backend));
    ESP_ERROR_CHECK_WITHOUT_ABORT(esp_iris_rpc_register(
        ESP_IRIS_POINTER_SERVICE_ID, ESP_IRIS_POINTER_METHOD_ID, IrisPointerRpc, this));
    iris_ota_support_start();

    uint16_t revision = 0;
    ESP_ERROR_CHECK(esp_efuse_read_field_blob(ESP_EFUSE_USER_DATA, &revision, 16));
    if (revision < 0x100 || revision > 0x102) {
        ESP_LOGE(kTag, "Unsupported board revision 0x%04x", revision);
        return false;
    }
    is_v1_0_ = (revision == 0x100);

    ConfigureOutputPin(POWER_VCC_3V3_GPIO, 0);
    if (is_v1_0_) {
        ConfigureOutputPin(POWER_CODEC_3V3_V1_0_GPIO, 1);
    }
    ConfigureOutputPin(POWER_SHUTDOWN_GPIO, 1, GPIO_MODE_OUTPUT_OD);
    vTaskDelay(pdMS_TO_TICKS(10));

    dma_done_sem_ = xSemaphoreCreateCounting(8, 0);
    fb_mutex_ = xSemaphoreCreateMutex();
    if (!dma_done_sem_ || !fb_mutex_) return false;

    fb_bytes_ = (static_cast<size_t>(kWidth) * kHeight * sizeof(uint16_t) + kFrameAlignment - 1) &
                ~(kFrameAlignment - 1);
    constexpr uint32_t kFbCaps =
        MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA | MALLOC_CAP_8BIT | MALLOC_CAP_CACHE_ALIGNED;
    pingpong_fb_[0] = static_cast<uint16_t*>(heap_caps_aligned_alloc(64, fb_bytes_, kFbCaps));
    pingpong_fb_[1] = static_cast<uint16_t*>(heap_caps_aligned_alloc(64, fb_bytes_, kFbCaps));
    background_tiles_ = static_cast<uint16_t*>(heap_caps_malloc(
        avatar_background::kTileWidth * kHeight * sizeof(uint16_t),
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    ui_fb_ = static_cast<uint32_t*>(heap_caps_aligned_alloc(
        16, static_cast<size_t>(kWidth) * kHeight * sizeof(uint32_t),
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!pingpong_fb_[0] || !pingpong_fb_[1] || !background_tiles_ || !ui_fb_) {
        ESP_LOGE(kTag, "Failed to allocate PSRAM framebuffers");
        return false;
    }
    std::memset(ui_fb_, 0, static_cast<size_t>(kWidth) * kHeight * sizeof(uint32_t));
    ui_row_x0_.fill(kWidth);
    ui_row_x1_.fill(-1);
    render_fb_ = pingpong_fb_[0];

    spi_bus_config_t bus{};
    bus.data0_io_num = DISPLAY_QSPI_D0;
    bus.data1_io_num = DISPLAY_QSPI_D1;
    bus.sclk_io_num = is_v1_0_ ? DISPLAY_QSPI_SCLK_V1_0 : DISPLAY_QSPI_SCLK_V1_2;
    bus.data2_io_num = DISPLAY_QSPI_D2;
    bus.data3_io_num = DISPLAY_QSPI_D3;
    bus.data4_io_num = GPIO_NUM_NC;
    bus.data5_io_num = GPIO_NUM_NC;
    bus.data6_io_num = GPIO_NUM_NC;
    bus.data7_io_num = GPIO_NUM_NC;
    bus.max_transfer_sz = static_cast<int>(fb_bytes_);
    bus.flags = SPICOMMON_BUSFLAG_QUAD;
    ESP_ERROR_CHECK(spi_bus_initialize(DISPLAY_QSPI_HOST, &bus, SPI_DMA_CH_AUTO));

    esp_lcd_panel_io_spi_config_t io_cfg{};
    io_cfg.cs_gpio_num = DISPLAY_QSPI_CS;
    io_cfg.dc_gpio_num = GPIO_NUM_NC;
    io_cfg.spi_mode = 0;
    io_cfg.pclk_hz = DISPLAY_QSPI_PCLK_HZ;
    io_cfg.trans_queue_depth = 16;
    io_cfg.lcd_cmd_bits = 32;
    io_cfg.lcd_param_bits = 8;
    io_cfg.flags.quad_mode = true;
    io_cfg.flags.psram_dma_direct = true;
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(DISPLAY_QSPI_HOST, &io_cfg, &panel_io_));

    co5300_vendor_config_t vendor{};
    vendor.init_cmds = kCo5300InitCmds;
    vendor.init_cmds_size = sizeof(kCo5300InitCmds) / sizeof(kCo5300InitCmds[0]);
    vendor.flags.use_qspi_interface = true;

    esp_lcd_panel_dev_config_t panel_cfg{};
    panel_cfg.rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB;
    panel_cfg.bits_per_pixel = 16;
    panel_cfg.reset_gpio_num = is_v1_0_ ? DISPLAY_QSPI_RST_V1_0 : DISPLAY_QSPI_RST_V1_2;
    panel_cfg.vendor_config = &vendor;
    ESP_ERROR_CHECK(esp_lcd_new_panel_co5300(panel_io_, &panel_cfg, &panel_));
    ESP_ERROR_CHECK(esp_lcd_panel_reset(panel_));
    ESP_ERROR_CHECK(esp_lcd_panel_init(panel_));
    ESP_ERROR_CHECK(esp_lcd_panel_mirror(panel_, DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y));
    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel_, true));

    const esp_lcd_panel_io_callbacks_t cbs = {.on_color_trans_done = OnColorTransDone};
    ESP_ERROR_CHECK(esp_lcd_panel_io_register_event_callbacks(panel_io_, &cbs, this));
    ESP_LOGI(kTag, "Display ready: revision=0x%04x (%s) %dx%d", revision,
             is_v1_0_ ? "v1.0" : "v1.2", kWidth, kHeight);
    return true;
}

bool RosterApp::InitTouch() {
    i2c_master_bus_config_t bus_cfg{};
    bus_cfg.i2c_port = I2C_NUM_0;
    bus_cfg.sda_io_num = is_v1_0_ ? I2C_SDA_V1_0 : I2C_SDA_V1_2;
    bus_cfg.scl_io_num = is_v1_0_ ? I2C_SCL_V1_0 : I2C_SCL_V1_2;
    bus_cfg.clk_source = I2C_CLK_SRC_DEFAULT;
    bus_cfg.glitch_ignore_cnt = 7;
    bus_cfg.flags.enable_internal_pullup = true;
    esp_err_t err = i2c_new_master_bus(&bus_cfg, &i2c_bus_);
    if (err != ESP_OK) {
        ESP_LOGW(kTag, "I2C bus init failed: %s; continuing without touch", esp_err_to_name(err));
        return false;
    }

    esp_lcd_panel_io_i2c_config_t io_cfg{};
    io_cfg.dev_addr = ESP_LCD_TOUCH_IO_I2C_CST9220_ADDRESS;
    io_cfg.scl_speed_hz = 400 * 1000;
    io_cfg.control_phase_bytes = 1;
    io_cfg.dc_bit_offset = 0;
    io_cfg.lcd_cmd_bits = 8;
    io_cfg.lcd_param_bits = 8;
    io_cfg.flags.disable_control_phase = true;
    err = esp_lcd_new_panel_io_i2c(i2c_bus_, &io_cfg, &touch_io_);
    if (err != ESP_OK) {
        ESP_LOGW(kTag, "CST9220 IO init failed: %s; continuing without touch",
                 esp_err_to_name(err));
        return false;
    }

    esp_lcd_touch_config_t touch_cfg{};
    touch_cfg.x_max = kWidth - 1;
    touch_cfg.y_max = kHeight - 1;
    touch_cfg.rst_gpio_num = GPIO_NUM_NC;
    touch_cfg.int_gpio_num = TOUCH_INT_PIN;
    err = esp_lcd_touch_new_i2c_cst9220(touch_io_, &touch_cfg, &touch_);
    if (err != ESP_OK) {
        ESP_LOGW(kTag, "CST9220 init failed: %s; continuing without touch", esp_err_to_name(err));
        esp_lcd_panel_io_del(touch_io_);
        touch_io_ = nullptr;
        return false;
    }
    ESP_LOGI(kTag, "CST9220 touch ready");
    return true;
}

void RosterApp::LvglFlushCb(lv_display_t* disp, const lv_area_t* area, uint8_t*) {
    auto* self = static_cast<RosterApp*>(lv_display_get_user_data(disp));
    if (self && area) {
        const int y1 = std::max<int>(0, area->y1);
        const int y2 = std::min<int>(kHeight - 1, area->y2);
        for (int y = y1; y <= y2; ++y) {
            const uint32_t* row = self->ui_fb_ + static_cast<size_t>(y) * kWidth;
            int x0 = kWidth;
            int x1 = -1;
            for (int x = 0; x < kWidth; ++x) {
                if ((row[x] >> 24) != 0) {
                    x0 = x;
                    break;
                }
            }
            if (x0 < kWidth) {
                for (int x = kWidth - 1; x >= x0; --x) {
                    if ((row[x] >> 24) != 0) {
                        x1 = x;
                        break;
                    }
                }
            }
            self->ui_row_x0_[y] = static_cast<int16_t>(x0);
            self->ui_row_x1_[y] = static_cast<int16_t>(x1);
        }
    }
    lv_display_flush_ready(disp);
}

void RosterApp::LvglTouchReadCb(lv_indev_t* indev, lv_indev_data_t* data) {
    auto* self = static_cast<RosterApp*>(lv_indev_get_user_data(indev));
    data->state = LV_INDEV_STATE_RELEASED;
    if (!self) return;

    bool has_remote = false;
    RemoteTouchEvent ev{};
    taskENTER_CRITICAL(&self->remote_touch_lock_);
    if (self->remote_touch_count_ > 0) {
        ev = self->remote_touch_queue_[self->remote_touch_head_];
        self->remote_touch_head_ = (self->remote_touch_head_ + 1) % self->remote_touch_queue_.size();
        --self->remote_touch_count_;
        has_remote = true;
    }
    taskEXIT_CRITICAL(&self->remote_touch_lock_);

    if (has_remote) {
        self->remote_touch_active_ = ev.pressed;
        self->remote_touch_x_ = ev.x;
        self->remote_touch_y_ = ev.y;
    }
    if (has_remote || self->remote_touch_active_) {
        data->point.x = self->remote_touch_x_;
        data->point.y = self->remote_touch_y_;
        data->state = self->remote_touch_active_ ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
        return;
    }

    if (!self->touch_) return;
    const esp_err_t read = esp_lcd_touch_read_data(self->touch_);
    if (read != ESP_OK && read != ESP_ERR_NOT_FINISHED) return;
    esp_lcd_touch_point_data_t touches[3]{};
    uint8_t count = 0;
    if (esp_lcd_touch_get_data(self->touch_, touches, &count, 3) != ESP_OK) return;
    const auto point = [](const esp_lcd_touch_point_data_t& touch) -> lv_point_t {
        return {std::clamp<int32_t>(touch.x, 0, kWidth - 1),
                std::clamp<int32_t>(touch.y, 0, kHeight - 1)};
    };
    if (self->pinch_touch_ == PinchTouch::kNone && count >= 2) {
        auto* stage = lv_display_get_screen_active(self->lv_disp_);
        auto a = point(touches[0]);
        auto b = point(touches[1]);
        const bool already_pressed = lv_indev_get_state(indev) == LV_INDEV_STATE_PRESSED;
        const bool can_pinch = count == 2 && !self->AnyModalOpen() &&
            (!already_pressed || self->stage_press_us_ != 0) &&
            lv_indev_search_obj(stage, &a) == stage && lv_indev_search_obj(stage, &b) == stage;
        // A pinch owns this contact sequence until all fingers are lifted.
        self->ResetStagePointer();
        if (already_pressed) lv_indev_wait_release(indev);
        self->pinch_touch_ = can_pinch ? PinchTouch::kTracking : PinchTouch::kWaitForRelease;
        if (can_pinch) self->stage_viewport_.BeginPinch({float(a.x), float(a.y)}, {float(b.x), float(b.y)});
        return;
    }
    if (self->pinch_touch_ != PinchTouch::kNone) {
        if (count == 0) {
            self->pinch_touch_ = PinchTouch::kNone;
        } else if (count != 2 || self->AnyModalOpen()) {
            self->pinch_touch_ = PinchTouch::kWaitForRelease;
        } else if (self->pinch_touch_ == PinchTouch::kTracking) {
            const auto a = point(touches[0]);
            const auto b = point(touches[1]);
            self->stage_viewport_.UpdatePinch({float(a.x), float(a.y)}, {float(b.x), float(b.y)});
            self->ApplyStageViewport();
        }
        return;
    }
    if (count == 1) {
        data->point = point(touches[0]);
        data->state = LV_INDEV_STATE_PRESSED;
    }
}

void RosterApp::UpdateLockVisual(bool locked) {
    const lv_color_t col = lv_color_hex(locked ? 0xFFFFFF : kGlassIcon);
    if (lock_shackle_) {
        lv_obj_set_style_border_color(lock_shackle_, col, 0);
        lv_obj_align(lock_shackle_, LV_ALIGN_CENTER, locked ? 0 : 2, locked ? -5 : -6);
    }
    if (lock_body_) {
        lv_obj_set_style_bg_color(lock_body_, col, 0);
    }
}

void RosterApp::SetPureMode(bool enabled) {
    pure_mode_ = enabled;
    const auto apply_vis = [enabled](lv_obj_t* obj) {
        if (obj) lv_obj_set_flag(obj, LV_OBJ_FLAG_HIDDEN, enabled);
    };
    apply_vis(picker_btn_);
    apply_vis(model_lock_btn_);
    apply_vis(pure_mode_btn_);
    apply_vis(hud_box_);
    if (enabled) {
        roster_picker_.Close();
        action_drawer_.Close();
    }
    UpdateZoomChip();
}

void RosterApp::UpdateZoomChip() {
    if (!zoom_reset_btn_ || !zoom_reset_label_) return;
    const float z = stage_viewport_.Zoom();
    const bool show = !pure_mode_ && std::fabs(z - 1.0f) > 0.02f;
    lv_obj_set_flag(zoom_reset_btn_, LV_OBJ_FLAG_HIDDEN, !show);
    if (show) {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%d%% · 复位", static_cast<int>(std::lround(z * 100.0f)));
        lv_label_set_text(zoom_reset_label_, buf);
    }
}

void RosterApp::OnModelLockChanged(lv_event_t* e) {
    auto* self = static_cast<RosterApp*>(lv_event_get_user_data(e));
    if (!self || !self->model_lock_btn_) return;
    const bool locked = lv_obj_has_state(self->model_lock_btn_, LV_STATE_CHECKED);
    self->model_locked_.store(locked);
    self->UpdateLockVisual(locked);
}

void RosterApp::OnTogglePureMode(lv_event_t* e) {
    auto& self = *static_cast<RosterApp*>(lv_event_get_user_data(e));
    self.ResetStagePointer();
    self.SetPureMode(!self.pure_mode_);
}

void RosterApp::OnOpenPicker(lv_event_t* e) {
    auto& self = *static_cast<RosterApp*>(lv_event_get_user_data(e));
    self.ResetStagePointer();
    self.action_drawer_.Close();
    self.roster_picker_.Open(self.current_model_);
}

void RosterApp::OnPrevAction(lv_event_t* e) {
    auto& self = *static_cast<RosterApp*>(lv_event_get_user_data(e));
    self.ResetStagePointer();
    if (!self.actions_.empty()) {
        self.StartAction((self.current_action_ + self.actions_.size() - 1) % self.actions_.size());
    }
}

void RosterApp::OnNextAction(lv_event_t* e) {
    auto& self = *static_cast<RosterApp*>(lv_event_get_user_data(e));
    self.ResetStagePointer();
    self.StartAction(self.current_action_ + 1);
}

void RosterApp::OnOpenActionDrawer(lv_event_t* e) {
    auto& self = *static_cast<RosterApp*>(lv_event_get_user_data(e));
    if (self.hud_center_long_pressed_) {
        self.hud_center_long_pressed_ = false;
        return;
    }
    self.ResetStagePointer();
    if (self.actions_.empty() || self.current_model_ >= self.models_.size()) return;
    self.roster_picker_.Close();
    std::vector<std::string> labels;
    labels.reserve(self.actions_.size());
    for (const auto& a : self.actions_) labels.push_back(a.label);
    const bool has_parallax = self.models_[self.current_model_].parallax;
    if (has_parallax) labels.insert(labels.begin(), self.parallax_ ? "退出视差" : "2.5D 视差");
    const size_t selected = self.parallax_ ? 0 : self.current_action_ + (has_parallax ? 1 : 0);
    self.action_drawer_.Open(self.models_[self.current_model_].role_name, labels, selected);
}

void RosterApp::OnHudLongPress(lv_event_t* e) {
    auto& self = *static_cast<RosterApp*>(lv_event_get_user_data(e));
    self.hud_center_long_pressed_ = true;
    self.show_fps_ = !self.show_fps_;
    self.UpdateHudText(true);
}

void RosterApp::OnResetZoom(lv_event_t* e) {
    auto& self = *static_cast<RosterApp*>(lv_event_get_user_data(e));
    self.ResetStagePointer();
    self.stage_viewport_.Reset();
    self.ApplyStageViewport();
}

void RosterApp::OnStageTouch(lv_event_t* e) {
    auto& self = *static_cast<RosterApp*>(lv_event_get_user_data(e));
    const lv_event_code_t code = lv_event_get_code(e);
    if (lv_event_get_target(e) != lv_event_get_current_target(e)) return;
    if (code == LV_EVENT_PRESS_LOST || !self.scene_player_ || self.AnyModalOpen()) {
        self.ResetStagePointer();
        return;
    }
    if (code != LV_EVENT_PRESSED && self.stage_press_us_ == 0) return;

    lv_point_t pt{};
    lv_indev_get_point(self.lv_indev_, &pt);
    if (code == LV_EVENT_PRESSED) {
        self.stage_press_us_ = esp_timer_get_time();
        self.stage_press_point_ = self.stage_last_point_ = pt;
        self.stage_press_moved_ = false;
        if (!self.parallax_ && !self.stage_viewport_.IsMagnified()) {
            em_scene_player_set_pointer(self.scene_player_.get(), float(pt.x), float(pt.y), true);
        }
        return;
    }

    self.stage_press_moved_ |= SquaredDistance(pt, self.stage_press_point_) >= kDragThreshold * kDragThreshold;
    const int dx = pt.x - self.stage_press_point_.x;
    const int dy = pt.y - self.stage_press_point_.y;
    if (!self.parallax_ && self.native_has_turn_ && !self.stage_viewport_.IsMagnified() &&
        (self.stage_turn_.Dragging() || (std::abs(dx) >= kDragThreshold && std::abs(dx) > std::abs(dy)))) {
        if (!self.stage_turn_.Dragging()) {
            self.stage_turn_.BeginDrag(esp_timer_get_time(), self.native_view_yaw_);
            em_scene_player_set_pointer(self.scene_player_.get(), float(pt.x), float(pt.y), false);
            self.scene_player_->look_x = 0.0f;
            self.scene_player_->look_y = 0.0f;
            self.UpdateHudText(true);
        }
        self.stage_turn_.SetDragOffset(360.0f * dx / kWidth);
        self.UpdateHudText(false);
        if (code == LV_EVENT_RELEASED) self.ResetStagePointer();
        return;
    }
    if (self.stage_viewport_.IsMagnified()) {
        if (self.stage_press_moved_ && SquaredDistance(pt, self.stage_last_point_) > 0) {
            self.stage_viewport_.PanBy(float(pt.x - self.stage_last_point_.x),
                                       float(pt.y - self.stage_last_point_.y));
            self.stage_last_point_ = pt;
            self.ApplyStageViewport();
        }
    } else if (!self.parallax_) {
        em_scene_player_set_pointer(self.scene_player_.get(), float(pt.x), float(pt.y), code == LV_EVENT_PRESSING);
    }
    self.stage_last_point_ = pt;
    if (code != LV_EVENT_RELEASED) return;

    const int64_t now_us = esp_timer_get_time();
    const bool tap = !self.stage_press_moved_ && now_us - self.stage_press_us_ <= kTapMaxUs;
    self.stage_press_us_ = 0;
    if (tap && self.pure_mode_) {
        self.SetPureMode(false);
        self.stage_last_tap_us_ = 0;
        return;
    }
    if (tap && self.stage_last_tap_us_ != 0 && now_us - self.stage_last_tap_us_ <= kDoubleTapGapUs &&
        SquaredDistance(pt, self.stage_last_tap_point_) <= kDoubleTapRadius * kDoubleTapRadius) {
        self.stage_viewport_.Reset();
        self.ApplyStageViewport();
        self.stage_last_tap_us_ = 0;
    } else {
        self.stage_last_tap_us_ = tap ? now_us : 0;
        self.stage_last_tap_point_ = pt;
    }
}

void RosterApp::InitRosterControls(lv_obj_t* scr, const lv_font_t* font) {
    // Symmetric top bar centered on x=240: [Lock 40] -10- [Title 268] -10- [Pure 40] (x=56..424).
    constexpr int kControlY = 14;
    constexpr int kControlHeight = 40;
    constexpr int kIconWidth = 40;
    constexpr int kTitleWidth = 268;
    constexpr int kGap = 10;
    constexpr int kLeft = (kWidth - kIconWidth * 2 - kTitleWidth - kGap * 2) / 2;
    const auto text = lv_color_hex(kGlassText);
    const auto icon = lv_color_hex(kGlassIcon);

    model_lock_btn_ = lv_button_create(scr);
    lv_obj_set_pos(model_lock_btn_, kLeft, kControlY);
    lv_obj_set_size(model_lock_btn_, kIconWidth, kControlHeight);
    lv_obj_add_flag(model_lock_btn_, LV_OBJ_FLAG_CHECKABLE);
    StyleGlassPill(model_lock_btn_);
    lv_obj_set_style_bg_color(model_lock_btn_, lv_color_hex(kLockCheckedBg), LV_STATE_CHECKED);
    lv_obj_set_style_bg_opa(model_lock_btn_, 228, LV_STATE_CHECKED);
    lv_obj_set_style_border_color(model_lock_btn_, lv_color_hex(kLockCheckedBorder), LV_STATE_CHECKED);
    lv_obj_set_style_pad_all(model_lock_btn_, 0, 0);
    lv_obj_add_event_cb(model_lock_btn_, OnModelLockChanged, LV_EVENT_VALUE_CHANGED, this);

    lock_shackle_ = lv_obj_create(model_lock_btn_);
    lv_obj_remove_style_all(lock_shackle_);
    lv_obj_set_size(lock_shackle_, 10, 9);
    lv_obj_set_style_radius(lock_shackle_, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(lock_shackle_, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(lock_shackle_, 2, 0);
    lv_obj_set_style_border_color(lock_shackle_, icon, 0);
    lv_obj_clear_flag(lock_shackle_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_align(lock_shackle_, LV_ALIGN_CENTER, 2, -6);

    lock_body_ = lv_obj_create(model_lock_btn_);
    lv_obj_remove_style_all(lock_body_);
    lv_obj_set_size(lock_body_, 14, 11);
    lv_obj_set_style_radius(lock_body_, 3, 0);
    lv_obj_set_style_bg_opa(lock_body_, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(lock_body_, icon, 0);
    lv_obj_clear_flag(lock_body_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_align(lock_body_, LV_ALIGN_CENTER, 0, 3);

    auto* keyhole = lv_obj_create(lock_body_);
    lv_obj_remove_style_all(keyhole);
    lv_obj_set_size(keyhole, 3, 3);
    lv_obj_set_style_radius(keyhole, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(keyhole, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(keyhole, lv_color_hex(0xFFFFFF), 0);
    lv_obj_clear_flag(keyhole, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_center(keyhole);

    picker_btn_ = lv_button_create(scr);
    lv_obj_set_pos(picker_btn_, kLeft + kIconWidth + kGap, kControlY);
    lv_obj_set_size(picker_btn_, kTitleWidth, kControlHeight);
    StyleGlassPill(picker_btn_);
    lv_obj_set_style_pad_all(picker_btn_, 0, 0);
    lv_obj_add_event_cb(picker_btn_, OnOpenPicker, LV_EVENT_CLICKED, this);

    const uint32_t accent = AccentFromPalette(models_[current_model_].palette.bottom);
    roster_dot_ = lv_obj_create(picker_btn_);
    lv_obj_remove_style_all(roster_dot_);
    lv_obj_set_size(roster_dot_, 10, 10);
    lv_obj_set_style_radius(roster_dot_, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(roster_dot_, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(roster_dot_, lv_color_hex(accent), 0);
    lv_obj_set_style_border_width(roster_dot_, 1, 0);
    lv_obj_set_style_border_color(roster_dot_, lv_color_hex(0xFFFFFF), 0);
    lv_obj_clear_flag(roster_dot_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_align(roster_dot_, LV_ALIGN_LEFT_MID, 15, 0);

    roster_title_ = lv_label_create(picker_btn_);
    lv_label_set_text(roster_title_, models_[current_model_].display_name.c_str());
    lv_obj_set_width(roster_title_, kTitleWidth - 72);
    lv_label_set_long_mode(roster_title_, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_text_align(roster_title_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(roster_title_, text, 0);
    lv_obj_set_style_text_font(roster_title_, font, 0);
    lv_obj_align(roster_title_, LV_ALIGN_CENTER, 0, 0);

    auto* arrow = lv_label_create(picker_btn_);
    lv_label_set_text(arrow, LV_SYMBOL_DOWN);
    lv_obj_set_style_text_color(arrow, icon, 0);
    lv_obj_set_style_text_font(arrow, &lv_font_montserrat_16, 0);
    lv_obj_align(arrow, LV_ALIGN_RIGHT_MID, -15, 0);

    pure_mode_btn_ = lv_button_create(scr);
    lv_obj_set_pos(pure_mode_btn_, kLeft + kIconWidth + kGap * 2 + kTitleWidth, kControlY);
    lv_obj_set_size(pure_mode_btn_, kIconWidth, kControlHeight);
    StyleGlassPill(pure_mode_btn_);
    lv_obj_set_style_pad_all(pure_mode_btn_, 0, 0);
    lv_obj_add_event_cb(pure_mode_btn_, OnTogglePureMode, LV_EVENT_CLICKED, this);

    // Open 4-corner viewfinder brackets for clean fullscreen toggle.
    auto* frame_icon = lv_obj_create(pure_mode_btn_);
    lv_obj_remove_style_all(frame_icon);
    lv_obj_set_size(frame_icon, 14, 14);
    lv_obj_clear_flag(frame_icon, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_center(frame_icon);
    const struct { lv_align_t align; lv_border_side_t sides; } corners[4] = {
        {LV_ALIGN_TOP_LEFT, static_cast<lv_border_side_t>(LV_BORDER_SIDE_TOP | LV_BORDER_SIDE_LEFT)},
        {LV_ALIGN_TOP_RIGHT, static_cast<lv_border_side_t>(LV_BORDER_SIDE_TOP | LV_BORDER_SIDE_RIGHT)},
        {LV_ALIGN_BOTTOM_LEFT, static_cast<lv_border_side_t>(LV_BORDER_SIDE_BOTTOM | LV_BORDER_SIDE_LEFT)},
        {LV_ALIGN_BOTTOM_RIGHT, static_cast<lv_border_side_t>(LV_BORDER_SIDE_BOTTOM | LV_BORDER_SIDE_RIGHT)},
    };
    for (const auto& c : corners) {
        auto* corner = lv_obj_create(frame_icon);
        lv_obj_remove_style_all(corner);
        lv_obj_set_size(corner, 5, 5);
        lv_obj_set_style_bg_opa(corner, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(corner, 2, 0);
        lv_obj_set_style_border_color(corner, icon, 0);
        lv_obj_set_style_border_side(corner, c.sides, 0);
        lv_obj_clear_flag(corner, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_align(corner, c.align, 0, 0);
    }

    std::vector<RosterPicker::Role> roles;
    for (size_t i = 0; i < models_.size(); ++i) {
        const auto& model = models_[i];
        if (i == 0 || model.role_id != models_[i - 1].role_id) {
            roles.push_back({model.role_name, i, model.palette.bottom, {}, {}});
        }
        roles.back().outfits.push_back(model.outfit_name);
        roles.back().outfit_colors.push_back(model.palette.bottom);
    }
    roster_picker_.Init(scr, font, std::move(roles), [](size_t model, void* context) {
        auto& self = *static_cast<RosterApp*>(context);
        self.pending_model_.store(static_cast<int>(model), std::memory_order_release);
    }, this);

    action_drawer_.Init(scr, font, [](size_t action_index, void* context) {
        auto& self = *static_cast<RosterApp*>(context);
        self.ResetStagePointer();
        const bool has_parallax = self.models_[self.current_model_].parallax;
        if (has_parallax && action_index == 0) {
            if (self.parallax_) self.StartAction(self.current_action_);
            else self.SetParallax(true);
        } else {
            self.StartAction(action_index - (has_parallax ? 1 : 0));
        }
    }, this);
}

float RosterApp::CurrentDefaultScale() const {
    return current_model_ < models_.size() ? models_[current_model_].default_scale : kDefaultScale;
}

void RosterApp::ApplyStageViewport() {
    ApplyNativeSceneView(loco_phase_ == LocoPhase::kIdle ? kCenterX : loco_cur_x_);
    const float s = CurrentDefaultScale();
    const float prop_scale = s * stage_viewport_.Zoom();
    const float prop_tx = stage_viewport_.ScreenX(kCenterX * (1.0f - s));
    const float prop_ty = stage_viewport_.ScreenY(kFloorY - kPropFloorY * s);
    em_prop_scene_set_view_transform(prop_scene_.get(), prop_scale, prop_tx, prop_ty);
    UpdateZoomChip();
}

void RosterApp::ApplyNativeSceneView(float cx) {
    if (!scene_player_ || !scene_player_->asset) return;
    const float s = CurrentDefaultScale();
    const float floor_offset = (kNativeFloorY - scene_player_->asset->viewbox_h * 0.5f) * s;
    em_scene_player_set_view(scene_player_.get(), stage_viewport_.ScreenX(cx),
                             stage_viewport_.ScreenY(kFloorY - floor_offset),
                             s * stage_viewport_.Zoom());
}

void RosterApp::SetParallax(bool enabled) {
    if (enabled == parallax_) return;
    if (enabled) {
        if (!SwitchNativeView(0.0f)) return;
        em_scene_player_set_profile_expression(scene_player_.get(), EM_SCENE_PROFILE_SMILE, false);
        stage_turn_.Reset();
        const int clip = em_scene_player_find_clip(scene_player_->asset, NeutralClipId());
        if (clip >= 0 && em_scene_player_set_layer_clip(scene_player_.get(), 0, clip, 120) != ESP_OK) return;
        em_scene_player_set_talk_level(scene_player_.get(), 0);
        em_scene_player_set_tilt(scene_player_.get(), 0);
        if (!imu_ && i2c_bus_) {
            if (bmi270_sensor_create_from_master_bus_with_address(i2c_bus_, 0x69, &imu_,
                    bmi270_config_file, BMI2_GYRO_CROSS_SENS_ENABLE | BMI2_CRT_RTOSK_ENABLE) != ESP_OK && imu_) {
                bmi270_sensor_del(&imu_);
            }
        }
        uint8_t sensor = BMI2_ACCEL;
        imu_active_ = imu_ && bmi2_sensor_enable(&sensor, 1, imu_) == BMI2_OK;
        ESP_LOGI(kTag, "Parallax enabled, BMI270 %s", imu_active_ ? "active" : "unavailable");
        tilt_centered_ = false;
        follow_ = {};
    } else if (imu_active_) {
        uint8_t sensor = BMI2_ACCEL;
        bmi2_sensor_disable(&sensor, 1, imu_);
        imu_active_ = false;
    }
    em_scene_player_clear_channel_overrides(scene_player_.get());
    em_scene_player_set_face_fx(scene_player_.get(), nullptr);
    playback_.frame_ok();
    parallax_ = enabled;
    UpdateHudText(true);
}

bool RosterApp::DrawParallax(float dt) {
    float x = 0, y = 0;
    struct bmi2_sens_data sample{};
    if (imu_active_ && bmi2_get_sensor_data(&sample, imu_) == BMI2_OK) {
        const float ax = sample.acc.x, ay = sample.acc.y, az = sample.acc.z;
        const float norm = std::sqrt(ax * ax + ay * ay + az * az);
        if (norm > 1) {
            if (!tilt_centered_) {
                gravity_center_[0] = ax / norm;
                gravity_center_[1] = ay / norm;
                gravity_center_[2] = az / norm;
                tilt_centered_ = true;
            }
            x = 2.5f * (ax / norm - gravity_center_[0]);
            y = 2.5f * (ay * gravity_center_[2] - az * gravity_center_[1]) / norm;
        }
    }
    const auto* asset = scene_player_->asset;
    const bool touch = stage_press_us_ && !stage_viewport_.IsMagnified() && asset->face;
    if (touch) {
        const auto& eyes = asset->face->eyes;
        const float scale = CurrentDefaultScale();
        const float eye_x = (eyes[0].center.x + eyes[1].center.x) * 0.5f;
        const float eye_y = (eyes[0].center.y + eyes[1].center.y) * 0.5f;
        const float cx = stage_viewport_.ScreenX(kCenterX + (eye_x - asset->viewbox_w * 0.5f) * scale);
        const float cy = stage_viewport_.ScreenY(kFloorY + (eye_y - kNativeFloorY) * scale);
        x = (stage_last_point_.x - cx) / (92.0f * stage_viewport_.Zoom());
        y = (stage_last_point_.y - cy) / (85.0f * stage_viewport_.Zoom());
    }
    follow_.Update(x, y, touch, dt);
    auto drive = [&](const char* name, float value) {
        const int ch = em_scene_player_find_channel(scene_player_->asset, name);
        if (ch >= 0) em_scene_player_set_channel_override(scene_player_.get(), ch, value, 1.0f);
    };
    drive("gaze_x", follow_.eyes_x);
    drive("gaze_y", follow_.eyes_y);
    drive("head_x", 5 * follow_.head_x);
    drive("head_y", 4 * follow_.head_y);
    drive("roll", 0.12f * follow_.head_x);
    drive("yaw", 0.32f * follow_.head_x);
    drive("body_lean", 0.065f * follow_.shoulders);
    drive("raise_l", follow_.left_arm);
    drive("raise_r", follow_.right_arm);
    ApplyNativeSceneView(kCenterX);
    return em_scene_player_advance(scene_player_.get(), dt) == ESP_OK && DrawNativePose(kCenterX, 0);
}

bool RosterApp::DrawNativePose(float cx, float yaw, const em_scene_pose_edit_t* edit) {
    if (em_scene_player_commit_pose(scene_player_.get(), edit, edit ? 1 : 0) != ESP_OK) return false;
    (void)yaw;  // Portraits have no ground shadow.
    return DrawScene();
}

bool RosterApp::DrawScene() {
#ifdef K2D_SHOWCASE_FAULT_TEST
    // A persistent fault for one action, including when the playlist wraps.
    if (current_model_ == 0 && current_action_ == 1) return false;
#endif
    if (em_canvas_begin_frame(scene_canvas_, render_fb_, kWidth) != ESP_OK) return false;
    const bool ok = em_scene_player_draw(scene_player_.get(), scene_canvas_) == ESP_OK;
    em_canvas_end_frame(scene_canvas_);
    return ok;
}

bool RosterApp::InitLvgl() {
    lv_init();
    lv_tick_set_cb([]() -> uint32_t {
        return static_cast<uint32_t>(esp_timer_get_time() / 1000);
    });

    const AssetSpan font_span = assets_.Get("font_noto_sans_common_16_4.bin");
    if (font_span) {
        ui_font_ = cbin_font_create(const_cast<uint8_t*>(font_span.data));
        if (!ui_font_) {
            ESP_LOGW(kTag, "cbin_font_create failed; using fallback font");
        }
    }
    const lv_font_t* font = ui_font_ ? ui_font_ : &lv_font_montserrat_16;

    lv_disp_ = lv_display_create(kWidth, kHeight);
    lv_display_set_user_data(lv_disp_, this);
    lv_display_set_color_format(lv_disp_, LV_COLOR_FORMAT_ARGB8888);
    lv_display_set_buffers(lv_disp_, ui_fb_, nullptr,
                           static_cast<uint32_t>(kWidth) * kHeight * sizeof(uint32_t),
                           LV_DISPLAY_RENDER_MODE_DIRECT);
    lv_display_set_flush_cb(lv_disp_, LvglFlushCb);

    lv_obj_t* scr = lv_screen_active();
    lv_obj_set_style_bg_opa(scr, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(scr, 0, 0);
    lv_obj_set_scrollbar_mode(scr, LV_SCROLLBAR_MODE_OFF);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(scr, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(scr, LV_OBJ_FLAG_PRESS_LOCK);
    for (const auto code : {LV_EVENT_PRESSED, LV_EVENT_PRESSING, LV_EVENT_RELEASED, LV_EVENT_PRESS_LOST}) {
        lv_obj_add_event_cb(scr, OnStageTouch, code, this);
    }

    lv_indev_ = lv_indev_create();
    lv_indev_set_type(lv_indev_, LV_INDEV_TYPE_POINTER);
    lv_indev_set_user_data(lv_indev_, this);
    lv_indev_set_read_cb(lv_indev_, LvglTouchReadCb);
    lv_indev_set_display(lv_indev_, lv_disp_);

    InitRosterControls(scr, font);

    // Floating zoom-reset pill (visible only when zoom != 100%).
    zoom_reset_btn_ = lv_button_create(scr);
    lv_obj_set_size(zoom_reset_btn_, 128, 30);
    lv_obj_align(zoom_reset_btn_, LV_ALIGN_BOTTOM_MID, 0, -62);
    lv_obj_set_style_bg_color(zoom_reset_btn_, lv_color_hex(0x1E2A38), 0);
    lv_obj_set_style_bg_opa(zoom_reset_btn_, 204, 0);
    lv_obj_set_style_bg_color(zoom_reset_btn_, lv_color_hex(0x2E3F52), LV_STATE_PRESSED);
    lv_obj_set_style_border_color(zoom_reset_btn_, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_border_opa(zoom_reset_btn_, 160, 0);
    lv_obj_set_style_border_width(zoom_reset_btn_, 1, 0);
    lv_obj_set_style_radius(zoom_reset_btn_, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_shadow_width(zoom_reset_btn_, 0, 0);
    lv_obj_set_style_pad_all(zoom_reset_btn_, 0, 0);
    lv_obj_add_flag(zoom_reset_btn_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(zoom_reset_btn_, OnResetZoom, LV_EVENT_CLICKED, this);

    zoom_reset_label_ = lv_label_create(zoom_reset_btn_);
    lv_label_set_text(zoom_reset_label_, "100% · 复位");
    lv_obj_set_style_text_font(zoom_reset_label_, font, 0);
    lv_obj_set_style_text_color(zoom_reset_label_, lv_color_hex(0xFFFFFF), 0);
    lv_obj_center(zoom_reset_label_);

    // Bottom frosted action bar: [ < | Action Label (tap=drawer, hold=FPS) | > ] + 2px progress bar.
    hud_box_ = lv_obj_create(scr);
    lv_obj_remove_style_all(hud_box_);
    lv_obj_set_size(hud_box_, 324, 38);
    lv_obj_align(hud_box_, LV_ALIGN_BOTTOM_MID, 0, -16);
    StyleGlassPill(hud_box_);
    lv_obj_set_style_pad_all(hud_box_, 0, 0);
    lv_obj_clear_flag(hud_box_, LV_OBJ_FLAG_SCROLLABLE);

    const auto make_step_btn = [&](const char* sym, lv_align_t align, lv_event_cb_t cb) {
        auto* btn = lv_button_create(hud_box_);
        lv_obj_remove_style_all(btn);
        lv_obj_set_size(btn, 44, 38);
        lv_obj_align(btn, align, 0, 0);
        lv_obj_set_style_radius(btn, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(btn, lv_color_hex(0xD6E2EE), LV_STATE_PRESSED);
        lv_obj_set_style_bg_opa(btn, 180, LV_STATE_PRESSED);
        lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, this);
        auto* lbl = lv_label_create(btn);
        lv_label_set_text(lbl, sym);
        lv_obj_set_style_text_font(lbl, &lv_font_montserrat_16, 0);
        lv_obj_set_style_text_color(lbl, lv_color_hex(kGlassIcon), 0);
        lv_obj_center(lbl);
        return btn;
    };
    hud_prev_btn_ = make_step_btn(LV_SYMBOL_LEFT, LV_ALIGN_LEFT_MID, OnPrevAction);
    hud_next_btn_ = make_step_btn(LV_SYMBOL_RIGHT, LV_ALIGN_RIGHT_MID, OnNextAction);

    // Subtle vertical hairlines separating prev/next from the center action selector.
    for (int x_ofs : {44, 279}) {
        auto* div = lv_obj_create(hud_box_);
        lv_obj_remove_style_all(div);
        lv_obj_set_pos(div, x_ofs, 10);
        lv_obj_set_size(div, 1, 18);
        lv_obj_set_style_bg_color(div, lv_color_hex(0x8B9EB0), 0);
        lv_obj_set_style_bg_opa(div, 95, 0);
        lv_obj_clear_flag(div, LV_OBJ_FLAG_CLICKABLE);
    }

    auto* hud_center_btn = lv_button_create(hud_box_);
    lv_obj_remove_style_all(hud_center_btn);
    lv_obj_set_size(hud_center_btn, 232, 34);
    lv_obj_align(hud_center_btn, LV_ALIGN_CENTER, 0, -1);
    lv_obj_set_style_radius(hud_center_btn, 12, 0);
    lv_obj_set_style_bg_color(hud_center_btn, lv_color_hex(0xD6E2EE), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(hud_center_btn, 140, LV_STATE_PRESSED);
    lv_obj_add_event_cb(hud_center_btn, OnOpenActionDrawer, LV_EVENT_CLICKED, this);
    lv_obj_add_event_cb(hud_center_btn, OnHudLongPress, LV_EVENT_LONG_PRESSED, this);

    hud_meta_label_ = lv_label_create(hud_center_btn);
    lv_obj_set_width(hud_meta_label_, 224);
    lv_label_set_long_mode(hud_meta_label_, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_text_align(hud_meta_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(hud_meta_label_, font, 0);
    lv_obj_set_style_text_color(hud_meta_label_, lv_color_hex(kGlassText), 0);
    lv_obj_align(hud_meta_label_, LV_ALIGN_CENTER, 0, -2);

    // 2px ambient progress track confined strictly between the left/right dividers.
    auto* prog_track = lv_obj_create(hud_box_);
    lv_obj_remove_style_all(prog_track);
    lv_obj_set_size(prog_track, kHudProgressWidth, 2);
    lv_obj_align(prog_track, LV_ALIGN_BOTTOM_MID, 0, -4);
    lv_obj_set_style_bg_color(prog_track, lv_color_hex(0x8FA2B8), 0);
    lv_obj_set_style_bg_opa(prog_track, 75, 0);
    lv_obj_set_style_radius(prog_track, 1, 0);
    lv_obj_clear_flag(prog_track, LV_OBJ_FLAG_CLICKABLE);

    hud_progress_fill_ = lv_obj_create(prog_track);
    lv_obj_remove_style_all(hud_progress_fill_);
    lv_obj_set_size(hud_progress_fill_, 0, 2);
    lv_obj_align(hud_progress_fill_, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_set_style_bg_color(hud_progress_fill_,
                              lv_color_hex(AccentFromPalette(models_[current_model_].palette.bottom)), 0);
    lv_obj_set_style_bg_opa(hud_progress_fill_, 230, 0);
    lv_obj_set_style_radius(hud_progress_fill_, 1, 0);
    lv_obj_clear_flag(hud_progress_fill_, LV_OBJ_FLAG_CLICKABLE);

    lv_timer_handler();
    return true;
}

bool RosterApp::BuildCatalog() {
    models_.clear();
    const AssetSpan cat_span = assets_.Get("catalog.json");
    if (!cat_span) {
        ESP_LOGE(kTag, "catalog.json missing in assets partition");
        return false;
    }

    cJSON* root = cJSON_ParseWithLength(reinterpret_cast<const char*>(cat_span.data), cat_span.size);
    if (!root) {
        ESP_LOGE(kTag, "Failed to parse catalog.json");
        return false;
    }

    const auto read_opening_actions = [](cJSON* entry) {
        std::vector<OpeningAction> actions;
        cJSON* list = cJSON_GetObjectItem(entry, "opening_actions");
        if (cJSON_IsArray(list)) {
            cJSON* item = nullptr;
            cJSON_ArrayForEach(item, list) {
                const char* id = JsonStr(item, "id");
                if (*id) actions.push_back({id, JsonStr(item, "label")});
            }
        }
        return actions;
    };

    const auto read_carry_segments = [](cJSON* entry) {
        std::vector<CarryLookSegment> segs;
        cJSON* list = cJSON_GetObjectItem(entry, "carry_look_segments");
        if (cJSON_IsArray(list)) {
            cJSON* item = nullptr;
            cJSON_ArrayForEach(item, list) {
                if (!cJSON_IsObject(item)) continue;
                CarryLookSegment seg{};
                cJSON* fx = cJSON_GetObjectItem(item, "from_x");
                cJSON* tx = cJSON_GetObjectItem(item, "to_x");
                cJSON* sp = cJSON_GetObjectItem(item, "speed_px_s");
                cJSON* ss = cJSON_GetObjectItem(item, "settle_s");
                cJSON* ps = cJSON_GetObjectItem(item, "pause_s");
                if (cJSON_IsNumber(fx)) seg.from_x = static_cast<float>(fx->valuedouble);
                if (cJSON_IsNumber(tx)) seg.to_x = static_cast<float>(tx->valuedouble);
                const char* mode = JsonStr(item, "mode", "walk");
                seg.run = (std::strcmp(mode, "run") == 0);
                seg.speed_px_s = cJSON_IsNumber(sp)
                    ? static_cast<float>(sp->valuedouble)
                    : (seg.run ? 190.0f : 78.0f);
                if (cJSON_IsNumber(ss)) seg.settle_s = std::max(0.0f, static_cast<float>(ss->valuedouble));
                if (cJSON_IsNumber(ps)) seg.pause_s = static_cast<float>(ps->valuedouble);
                seg.pause_clip = JsonStr(item, "pause_clip", "wave");
                segs.push_back(std::move(seg));
            }
        }
        return segs;
    };

    const auto read_step_lift_scales = [](cJSON* entry) {
        const cJSON* scales = cJSON_GetObjectItem(entry, "step_lift_scale");
        const auto read_scale = [scales](const char* action) {
            const cJSON* value = cJSON_GetObjectItem(scales, action);
            return cJSON_IsNumber(value) && std::isfinite(value->valuedouble)
                ? static_cast<float>(std::clamp(value->valuedouble, 0.0, 1.0)) : 1.0f;
        };
        return StepLiftScales{read_scale("walk"), read_scale("run"), read_scale("dance_steps")};
    };

    std::vector<CarryLookSegment> default_carry_segments = read_carry_segments(root);
    if (default_carry_segments.empty()) {
        default_carry_segments.push_back({240.0f, 340.0f, 78.0f, 1.3f, false, "wave"});
        default_carry_segments.push_back({340.0f, 140.0f, 78.0f, 1.3f, false, "shy"});
        default_carry_segments.push_back({140.0f, 340.0f, 190.0f, 1.2f, true, "nod"});
        default_carry_segments.push_back({340.0f, 240.0f, 78.0f, 1.4f, false, "wave"});
    }

    cJSON* avatars = cJSON_GetObjectItem(root, "avatars");
    if (cJSON_IsArray(avatars)) {
        cJSON* avatar = nullptr;
        cJSON_ArrayForEach(avatar, avatars) {
            const char* role_id = JsonStr(avatar, "avatar_id");
            if (!*role_id) continue;

            const char* role_name = JsonStr(avatar, "name");
            if (!*role_name) role_name = role_id;

            const char* def_outfit_name = JsonStr(avatar, "default_name", "默认");
            const avatar_background::Palette base_pal = {0xedf8ff, 0xbddbd9};
            const char* base_scene = JsonStr(avatar, "scene_file");
            const auto read_default_scale = [](cJSON* obj, float fallback) {
                const cJSON* sc = cJSON_GetObjectItem(obj, "default_scale");
                if (cJSON_IsNumber(sc) && std::isfinite(sc->valuedouble)) {
                    return static_cast<float>(std::clamp(sc->valuedouble, 0.60,
                                                         static_cast<double>(kMaxDefaultScale)));
                }
                return fallback;
            };
            const float avatar_default_scale = read_default_scale(avatar, kDefaultScale);
            const auto read_bilinear = [](cJSON* obj, bool fallback) -> bool {
                const cJSON* val = cJSON_GetObjectItem(obj, "bilinear");
                if (cJSON_IsBool(val)) {
                    return cJSON_IsTrue(val) != 0;
                }
                return fallback;
            };
            const bool avatar_bilinear = read_bilinear(avatar, false);
            const auto read_parallax = [](cJSON* obj, bool fallback) -> bool {
                const cJSON* val = cJSON_GetObjectItem(obj, "parallax");
                if (cJSON_IsBool(val)) {
                    return cJSON_IsTrue(val) != 0;
                }
                return fallback;
            };
            const bool avatar_parallax = read_parallax(avatar, false);
            std::vector<CarryLookSegment> avatar_carry_segments = read_carry_segments(avatar);
            if (avatar_carry_segments.empty()) avatar_carry_segments = default_carry_segments;

            if (*base_scene) {
                ModelEntry def{};
                def.role_id = role_id;
                def.role_name = role_name;
                def.outfit_id = "00";
                const auto avatar_opening_actions = read_opening_actions(avatar);
                const bool avatar_curated_front =
                    cJSON_IsTrue(cJSON_GetObjectItem(avatar, "curated_front_actions"));
                def.outfit_name = def_outfit_name;
                def.display_name = role_name;
                def.prop_file = JsonStr(avatar, "prop_file");
                def.scene_file = base_scene;
                def.scene_skin = JsonStr(avatar, "scene_skin", "");
                def.opening_actions = avatar_opening_actions;
                def.carry_look_segments = avatar_carry_segments;
                def.step_lift_scales = read_step_lift_scales(avatar);
                def.prop_required = cJSON_IsTrue(cJSON_GetObjectItem(avatar, "prop_required"));
                def.carry_look = cJSON_IsTrue(cJSON_GetObjectItem(avatar, "carry_look"));
                def.curated_front_actions = avatar_curated_front;
                def.bilinear = avatar_bilinear;
                def.parallax = avatar_parallax;
                def.default_scale = avatar_default_scale;
                def.palette = base_pal;
                models_.push_back(std::move(def));
            }

            const auto avatar_opening_actions = read_opening_actions(avatar);
            const bool avatar_curated_front =
                cJSON_IsTrue(cJSON_GetObjectItem(avatar, "curated_front_actions"));
            cJSON* outfits = cJSON_GetObjectItem(avatar, "outfits");
            if (cJSON_IsArray(outfits)) {
                cJSON* item = nullptr;
                cJSON_ArrayForEach(item, outfits) {
                    const char* oid = JsonStr(item, "id");
                    const char* oname = JsonStr(item, "name");
                    const char* oscene = JsonStr(item, "scene_file");
                    if (!*oid || !*oname || !*oscene) continue;

                    ModelEntry look{};
                    look.role_id = role_id;
                    look.role_name = role_name;
                    look.outfit_id = oid;
                    look.outfit_name = oname;
                    look.display_name = std::string(role_name) + " · " + oname;
                    look.prop_file = JsonStr(item, "prop_file");
                    look.scene_file = oscene;
                    look.scene_skin = JsonStr(item, "scene_skin", "");
                    look.opening_actions = read_opening_actions(item);
                    if (look.opening_actions.empty()) {
                        look.opening_actions = avatar_opening_actions;
                    }
                    look.step_lift_scales = read_step_lift_scales(item);
                    look.carry_look_segments = read_carry_segments(item);
                    if (look.carry_look_segments.empty()) {
                        look.carry_look_segments = avatar_carry_segments;
                    }
                    look.prop_required = cJSON_IsTrue(cJSON_GetObjectItem(item, "prop_required"));
                    look.carry_look = cJSON_IsTrue(cJSON_GetObjectItem(item, "carry_look"));
                    look.curated_front_actions =
                        avatar_curated_front ||
                        cJSON_IsTrue(cJSON_GetObjectItem(item, "curated_front_actions"));
                    look.bilinear = read_bilinear(item, avatar_bilinear);
                    look.parallax = read_parallax(item, avatar_parallax);
                    look.default_scale = read_default_scale(item, avatar_default_scale);
                    look.palette = base_pal;
                    if (cJSON* bg = cJSON_GetObjectItem(item, "background")) {
                        uint32_t top_rgb = 0;
                        uint32_t bottom_rgb = 0;
                        if (ParseHexRgb(JsonStr(bg, "top"), top_rgb) &&
                            ParseHexRgb(JsonStr(bg, "bottom"), bottom_rgb)) {
                            look.palette = {top_rgb, bottom_rgb};
                        }
                    }
                    models_.push_back(std::move(look));
                }
            }
        }
    }
    current_model_ = 0;
    if (cJSON* initial = cJSON_GetObjectItem(root, "initial_look")) {
        const char* role = JsonStr(initial, "avatar_id");
        const char* outfit = JsonStr(initial, "outfit_id");
        const auto model = std::find_if(models_.begin(), models_.end(), [&](const ModelEntry& entry) {
            return entry.role_id == role && entry.outfit_id == outfit;
        });
        if (model != models_.end()) {
            current_model_ = static_cast<size_t>(model - models_.begin());
        }
    }
    cJSON_Delete(root);
    ESP_LOGI(kTag, "Catalog loaded: %zu models", models_.size());
    return !models_.empty();
}

void RosterApp::UnloadNativeScene() {
    stage_turn_.Reset();
    ResetStagePointer();
    scene_player_.reset();
    if (scene_bundle_) {
        em_scene_bundle_close(scene_bundle_);
        scene_bundle_ = nullptr;
    }
    native_has_side_walk_ = false;
    native_has_turn_ = false;
    native_view_yaw_ = 0.0f;
    loaded_scene_file_.clear();
    native_skin_.clear();
}

const char* RosterApp::NeutralClipId() const {
    if (scene_player_ && scene_player_->asset &&
        em_scene_player_find_clip(scene_player_->asset, "breathe") >= 0) {
        return "breathe";
    }
    return "idle";
}

void RosterApp::ResetStagePointer() {
    if (stage_press_us_ != 0 && scene_player_) {
        em_scene_player_set_pointer(scene_player_.get(), kCenterX, kCenterX, false);
    }
    stage_press_us_ = 0;
    stage_last_tap_us_ = 0;
    if (stage_turn_.Dragging()) {
        stage_turn_.Release(esp_timer_get_time());
    }
}

void RosterApp::ResumeStageTurn(int64_t now_us) {
    if (!stage_turn_.Active() || !SwitchNativeView(stage_turn_.ResumeYaw())) return;
    const int64_t paused_us = stage_turn_.PausedUs(now_us);
    action_start_us_ += paused_us;
    if (prop_settle_start_us_ != 0) prop_settle_start_us_ += paused_us;
    stage_turn_.Reset();
    ApplyStageViewport();
    UpdateHudText(true);
}

float RosterApp::CurrentElevationPx() const {
    if (!scene_player_ || !scene_player_->asset) return 0.0f;
    float dy = 0.0f;
    int ch = em_scene_player_find_channel(scene_player_->asset, "body_height");
    if (ch >= 0) {
        dy = em_scene_player_get_channel(scene_player_.get(), static_cast<uint16_t>(ch));
    } else {
        ch = em_scene_player_find_channel(scene_player_->asset, "body_y");
        if (ch >= 0) {
            dy = em_scene_player_get_channel(scene_player_.get(), static_cast<uint16_t>(ch));
        }
    }
    return (dy < 0.0f) ? (-dy * stage_viewport_.Zoom()) : 0.0f;
}

bool RosterApp::AdvancePlayerScaled(float dt_s) {
    if (!scene_player_) return false;
    float rem = dt_s;
    while (rem > 1e-5f) {
        const float step = std::min(rem, 0.08f);
        if (em_scene_player_advance(scene_player_.get(), step) != ESP_OK) return false;
        rem -= step;
    }
    return true;
}

void RosterApp::ApplyStepLift(StepLift lift) {
    const auto& scales = models_[current_model_].step_lift_scales;
    float scale = 1.0f;
    switch (lift) {
        case StepLift::kWalk: scale = scales.walk; break;
        case StepLift::kRun: scale = scales.run; break;
        case StepLift::kDanceSteps: scale = scales.dance_steps; break;
        case StepLift::kDefault: break;
    }
    step_lift_ = lift;
    (void)em_scene_locomotion_apply_lift_scale(scene_player_.get(), scale);
}

bool RosterApp::EnterLocoMovePhase(float from_x, float to_x, float speed_px_s, bool run) {
    if (!scene_player_ || !scene_player_->asset) return false;
    const bool right = (to_x >= from_x);
    const float target_yaw = right ? 90.0f : 270.0f;
    if (!SwitchNativeView(target_yaw)) {
        ESP_LOGW(kTag, "Side view %.1f deg unavailable; skipping move phase", target_yaw);
        return false;
    }
    loco_cur_yaw_ = target_yaw;
    loco_cur_x_ = from_x;
    ApplyNativeSceneView(loco_cur_x_);

    const char* clip_id = run ? (right ? "__run_r" : "__run_l") : (right ? "__walk_r" : "__walk_l");
    const int clip_idx = em_scene_player_find_clip(scene_player_->asset, clip_id);
    loco_clip_dur_s_ = 1.0f;
    if (clip_idx >= 0) {
        (void)em_scene_player_set_layer_clip(scene_player_.get(), 0,
                                             static_cast<int16_t>(clip_idx), 120U);
        em_scene_player_set_profile_expression(scene_player_.get(), EM_SCENE_PROFILE_SMILE, true);
        const auto& clip = scene_player_->asset->actions->clips[clip_idx];
        if (clip.duration_ms > 0U) {
            loco_clip_dur_s_ = static_cast<float>(clip.duration_ms) * 0.001f;
        }
    }
    em_scene_player_clear_channel_overrides(scene_player_.get());
    ApplyStepLift(run ? StepLift::kRun : StepLift::kWalk);
    if (em_scene_locomotion_inspect(scene_player_.get(), static_cast<int16_t>(clip_idx), &loco_info_) &&
        em_scene_locomotion_plan(&loco_info_, from_x, to_x, speed_px_s, &loco_plan_)) {
        (void)em_scene_locomotion_apply_stride(scene_player_.get(), &loco_info_, loco_plan_.stride_scale);
    } else {
        loco_info_.valid = false;
        loco_plan_.start_x = from_x;
        loco_plan_.end_x = to_x;
        loco_plan_.distance_px = std::fabs(to_x - from_x);
        loco_plan_.duration_s = loco_plan_.distance_px / std::max(1.0f, speed_px_s);
    }
    loco_phase_ = LocoPhase::kMove;
    loco_phase_elapsed_s_ = 0.0f;
    return true;
}

void RosterApp::EnterLocoTurnPhase(float from_yaw, float to_yaw, float dur_s, bool into_move) {
    if (!scene_player_ || !scene_player_->asset) return;
    if (into_move) {
        em_scene_player_clear_channel_overrides(scene_player_.get());
    } else {
        KeepLocoFeetPlanted();
        if (loco_info_.valid && loco_info_.ch_cloth_swing != UINT16_MAX) {
            (void)em_scene_player_set_channel_override(scene_player_.get(), loco_info_.ch_cloth_swing,
                                                       0.0f, 0.0f);
        }
    }
    ApplyStepLift(step_lift_);
    em_scene_player_set_profile_expression(scene_player_.get(), EM_SCENE_PROFILE_SMILE, false);
    const int clip_idx = em_scene_player_find_clip(scene_player_->asset, NeutralClipId());
    if (clip_idx >= 0) {
        (void)em_scene_player_set_layer_clip(scene_player_.get(), 0,
                                             static_cast<int16_t>(clip_idx), 140U);
    }
    loco_phase_ = into_move ? LocoPhase::kTurnIn : LocoPhase::kTurnOut;
    loco_turn_from_yaw_ = from_yaw;
    loco_turn_to_yaw_ = to_yaw;
    loco_turn_dur_s_ = std::max(0.05f, dur_s);
    loco_phase_elapsed_s_ = 0.0f;
}

void RosterApp::KeepLocoFeetPlanted() {
    if (!loco_info_.valid) return;
    for (uint16_t channel : {loco_info_.ch_left_x, loco_info_.ch_right_x}) {
        if (channel == UINT16_MAX) continue;
        const float position = em_scene_player_get_channel(scene_player_.get(), channel);
        (void)em_scene_player_set_channel_override(scene_player_.get(), channel, position, 1.0f);
    }
}

void RosterApp::ApplyLocoTurnYaw(float yaw) {
    const em_scene_asset_t* previous_view = scene_player_->asset;
    if (!SwitchNativeView(yaw)) return;
    // Release the side-view footprint when the first new angle takes over.
    if (loco_phase_ == LocoPhase::kTurnOut && previous_view != scene_player_->asset &&
        loco_info_.valid) {
        for (uint16_t channel : {loco_info_.ch_left_x, loco_info_.ch_right_x}) {
            if (channel != UINT16_MAX) {
                (void)em_scene_player_set_channel_override(scene_player_.get(), channel, 0.0f, 0.0f);
            }
        }
    }
    loco_cur_yaw_ = yaw;
}

void RosterApp::EnterLocoSettlePhase() {
    KeepLocoFeetPlanted();
    const uint16_t swing = loco_info_.ch_cloth_swing;
    loco_settle_initial_swing_ = loco_info_.valid && swing != UINT16_MAX
        ? em_scene_player_get_channel(scene_player_.get(), swing) : 0.0f;
    em_scene_player_set_profile_expression(scene_player_.get(), EM_SCENE_PROFILE_SMILE, false);
    const int clip_idx = em_scene_player_find_clip(scene_player_->asset, NeutralClipId());
    (void)em_scene_player_set_layer_clip(scene_player_.get(), 0,
                                         static_cast<int16_t>(clip_idx), 140U);
    loco_phase_ = LocoPhase::kSettle;
    loco_phase_elapsed_s_ = 0.0f;
}

void RosterApp::EnterLocoPausePhase(const CarryLookSegment& seg) {
    if (!scene_player_ || !scene_player_->asset) return;
    em_scene_player_clear_channel_overrides(scene_player_.get());
    step_lift_ = StepLift::kDefault;
    if (SwitchNativeView(0.0f)) {
        loco_cur_yaw_ = 0.0f;
    }
    int clip_idx = !seg.pause_clip.empty()
        ? em_scene_player_find_clip(scene_player_->asset, seg.pause_clip.c_str())
        : -1;
    if (clip_idx < 0) {
        clip_idx = em_scene_player_find_clip(scene_player_->asset, NeutralClipId());
    }
    loco_pause_dur_s_ = seg.pause_s;
    if (clip_idx >= 0 && em_scene_player_set_layer_clip(scene_player_.get(), 0,
                                                        static_cast<int16_t>(clip_idx), 120U) == ESP_OK) {
        const auto& clip = scene_player_->asset->actions->clips[clip_idx];
        if (std::strcmp(clip.id, "dance_steps") == 0) {
            ApplyStepLift(StepLift::kDanceSteps);
        }
        if (!clip.loop) {
            loco_pause_dur_s_ = std::max(loco_pause_dur_s_, clip.duration_ms * 0.001f);
        }
    }
    loco_phase_ = LocoPhase::kPause;
    loco_phase_elapsed_s_ = 0.0f;
}

void RosterApp::UnloadCurrentModel(bool keep_native_scene) {
    prop_scene_.reset();
    if (!keep_native_scene) {
        UnloadNativeScene();
    }
    actions_.clear();
}

bool RosterApp::LoadNativeScene(const ModelEntry& m) {
    if (m.scene_file.empty()) return false;
    const AssetSpan scene_span = assets_.Get(m.scene_file);
    if (!scene_span) {
        ESP_LOGE(kTag, "Native scene %s missing", m.scene_file.c_str());
        return false;
    }
    if (!scene_canvas_) {
        scene_canvas_ = em_canvas_create(kWidth, kHeight);
        if (!scene_canvas_) {
            ESP_LOGE(kTag, "em_canvas_create failed");
            return false;
        }
    }

    auto update_native_capabilities = [&](const em_scene_asset_t* asset) {
        // Re-evaluate on every outfit change. Active textures are already paid for.
        em_scene_loader_stats_t stats{};
        em_scene_bundle_get_stats(scene_bundle_, &stats);
        const size_t demand = em_scene_bundle_skin_texture_bytes(scene_bundle_, native_skin_.c_str());
        constexpr size_t reserve = 2U * 1024U * 1024U;
        constexpr size_t ceiling = 6656U * 1024U;
        const size_t available = heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        const size_t budget = stats.decoded_texture_bytes + (available > reserve ? available - reserve : 0);
        em_scene_bundle_set_texture_cache_bytes(scene_bundle_, std::min({demand, ceiling, budget}));

        native_has_turn_ = em_scene_bundle_skin_view_count(scene_bundle_, native_skin_.c_str()) >= 8U;
        const bool has_directional_loco =
            asset != nullptr &&
            em_scene_player_find_clip(asset, "__walk_r") >= 0 &&
            em_scene_player_find_clip(asset, "__walk_l") >= 0 &&
            em_scene_player_find_clip(asset, "__run_r") >= 0 &&
            em_scene_player_find_clip(asset, "__run_l") >= 0;
        const int v90 = em_scene_bundle_find_skin_view(scene_bundle_, native_skin_.c_str(), 90.0f);
        const int v270 = em_scene_bundle_find_skin_view(scene_bundle_, native_skin_.c_str(), 270.0f);
        native_has_side_walk_ =
            has_directional_loco &&
            v90 >= 0 && em_scene_bundle_view_angle(scene_bundle_, static_cast<uint32_t>(v90)) == 90.0f &&
            v270 >= 0 && em_scene_bundle_view_angle(scene_bundle_, static_cast<uint32_t>(v270)) == 270.0f;
    };

    const char* target_skin = m.scene_skin.c_str();
    if (!m.prop_required && m.prop_file.empty() && scene_bundle_ && scene_player_ && loaded_scene_file_ == m.scene_file) {
        const int next_idx = em_scene_bundle_find_skin_view(scene_bundle_, target_skin, 0.0f);
        if (next_idx < 0) {
            ESP_LOGW(kTag, "Skin %s unavailable in %s", target_skin, m.scene_file.c_str());
            return false;
        }
        const bool per_view_skin =
            em_scene_bundle_view_skin(scene_bundle_, static_cast<uint32_t>(next_idx))[0] != '\0';
        const bool prev_bilinear = scene_player_->bilinear;
        (void)em_scene_player_set_bilinear(scene_player_.get(), m.bilinear);
        if (per_view_skin) {
            em_scene_loader_stats_t st{};
            em_scene_bundle_get_stats(scene_bundle_, &st);
            const float cur_angle = em_scene_bundle_view_angle(scene_bundle_, st.active_view_idx);
            const std::string prev_skin = native_skin_;
            native_skin_ = target_skin;
            if (!SwitchNativeView(cur_angle) && !SwitchNativeView(0.0f)) {
                native_skin_ = prev_skin;
                (void)em_scene_player_set_bilinear(scene_player_.get(), prev_bilinear);
                ESP_LOGW(kTag, "Failed to switch skin %s in %s", target_skin, m.scene_file.c_str());
                return false;
            }
        } else {
            if (*target_skin && (!em_scene_player_has_skin(scene_player_->asset, target_skin) ||
                em_scene_player_set_skin(scene_player_.get(), target_skin) != ESP_OK)) {
                (void)em_scene_player_set_bilinear(scene_player_.get(), prev_bilinear);
                ESP_LOGW(kTag, "Skin %s unavailable in %s", target_skin, m.scene_file.c_str());
                return false;
            }
            native_skin_ = target_skin;
        }
        update_native_capabilities(scene_player_->asset);
        return true;
    }

    em_scene_bundle_t* opened = nullptr;
    esp_err_t err = em_scene_bundle_open(scene_span.data, scene_span.size, &opened);
    if (err != ESP_OK) {
        ESP_LOGW(kTag, "em_scene_bundle_open(%s) failed: %s",
                 m.scene_file.c_str(), esp_err_to_name(err));
        return false;
    }
    std::unique_ptr<em_scene_bundle_t, decltype(&em_scene_bundle_close)> next_bundle(opened, em_scene_bundle_close);
    const em_scene_asset_t* view0 = nullptr;
    err = em_scene_bundle_activate_skin_angle(next_bundle.get(), target_skin, 0.0f, &view0);
    if (err != ESP_OK) {
        ESP_LOGW(kTag, "em_scene_bundle_activate_skin_angle(%s, 0) failed: %s",
                 target_skin, esp_err_to_name(err));
        return false;
    }

    ScenePlayer next_player(new (std::nothrow) em_scene_player_t{});
    if (!next_player) return false;
    em_scene_player_config_t player_cfg = EM_SCENE_PLAYER_CONFIG_DEFAULT();
    player_cfg.max_view_scale = EM_SCENE_MAX_VIEW_SCALE;
    player_cfg.bilinear = m.bilinear;
    err = em_scene_player_init_with_config(next_player.get(), em_canvas_display(scene_canvas_), view0,
                                           &player_cfg);
    if (err != ESP_OK) {
        ESP_LOGW(kTag, "em_scene_player_init failed: %s", esp_err_to_name(err));
        return false;
    }
    const int v0_idx = em_scene_bundle_find_skin_view(next_bundle.get(), target_skin, 0.0f);
    const bool per_view_skin =
        v0_idx >= 0 && em_scene_bundle_view_skin(next_bundle.get(), static_cast<uint32_t>(v0_idx))[0] != '\0';
    if (*target_skin && !per_view_skin && em_scene_player_set_skin(next_player.get(), target_skin) != ESP_OK) {
        ESP_LOGW(kTag, "Skin %s unavailable in %s", target_skin, m.scene_file.c_str());
        return false;
    }

    // Validate the candidate's required prop while the old player, bundle
    // and action list are still intact. Commit all three together.
    decltype(prop_scene_) next_prop(nullptr, &em_prop_scene_destroy);
    if (!m.prop_file.empty()) {
        const AssetSpan prp = assets_.Get(m.prop_file);
        if (prp) {
            const uint32_t crc = em_prop_scene_crc32(scene_span.data, scene_span.size);
            next_prop.reset(em_prop_scene_create(prp.data, prp.size, next_player.get(), crc));
        }
        if (!next_prop) ESP_LOGW(kTag, "Unavailable prop %s", m.prop_file.c_str());
    }
#ifdef K2D_SHOWCASE_FAULT_TEST
    // Hold a fully staged candidate until Iris copies the last published frame.
    // This makes lock overlap reproducible even with slow USB captures.
    if (loading_model_.load() && iris_frames_during_load_.load() == 0) {
        const int64_t deadline = esp_timer_get_time() + 4000000;
        while (iris_frames_during_load_.load() == 0 && esp_timer_get_time() < deadline) {
            vTaskDelay(1);
        }
    }
#endif
    if (m.prop_required && !next_prop) return false;
    prop_scene_.reset();
    UnloadNativeScene();
    scene_bundle_ = next_bundle.release();
    scene_player_ = std::move(next_player);
    prop_scene_ = std::move(next_prop);
    loaded_scene_file_ = m.scene_file;
    native_skin_ = target_skin;
    update_native_capabilities(view0);
    ESP_LOGI(kTag, "Native EMS1 loaded: %s (skin=%s, views=%lu, side=%d, turn=%d, bilinear=%d)",
             m.scene_file.c_str(), target_skin,
             static_cast<unsigned long>(em_scene_bundle_skin_view_count(scene_bundle_, target_skin)),
             native_has_side_walk_ ? 1 : 0, native_has_turn_ ? 1 : 0,
             scene_player_->bilinear ? 1 : 0);
    return true;
}

bool RosterApp::SwitchNativeView(float angle) {
    const float prev_yaw = native_view_yaw_;
    const em_scene_asset_t* asset = nullptr;
    if (em_scene_bundle_prepare_skin_angle(scene_bundle_, native_skin_.c_str(), angle, &asset) != ESP_OK) {
        ++view_errors_;
        return false;
    }
    const bool switched = (asset != scene_player_->asset);
    if (switched) {
        ScenePlayer next(new (std::nothrow) em_scene_player_t{});
        if (!next || em_scene_player_prepare_view(next.get(), scene_player_.get(), asset) != ESP_OK) {
            next.reset();
            em_scene_bundle_finish_view(scene_bundle_, false);
            ++view_errors_;
            return false;
        }
        scene_player_ = std::move(next);
        em_scene_bundle_finish_view(scene_bundle_, true);
    }

    // Continuous 2.5D head/torso yaw continuity on the 0° front rig during small-angle turns,
    // plus physical hair/skirt spring follow-through when turning back into the front view.
    float norm_ang = std::fmod(angle, 360.0f);
    if (norm_ang < 0.0f) norm_ang += 360.0f;
    float signed_deg = (norm_ang > 180.0f) ? (norm_ang - 360.0f) : norm_ang;
    const int ch_yaw = em_scene_player_find_channel(scene_player_->asset, "yaw");
    if (scene_player_->asset->face != nullptr && ch_yaw >= 0) {
        if (std::fabs(signed_deg) > 0.25f && std::fabs(signed_deg) <= 35.0f) {
            const float yaw_norm = std::clamp(signed_deg / 35.0f, -1.0f, 1.0f);
            (void)em_scene_player_set_channel_override(
                scene_player_.get(), static_cast<uint16_t>(ch_yaw), yaw_norm, 1.0f);
        } else {
            (void)em_scene_player_set_channel_override(
                scene_player_.get(), static_cast<uint16_t>(ch_yaw), 0.0f, 0.0f);
        }
        if (switched && std::fabs(signed_deg) <= 20.0f) {
            float prev_norm = std::fmod(prev_yaw, 360.0f);
            if (prev_norm < 0.0f) prev_norm += 360.0f;
            float prev_signed = (prev_norm > 180.0f) ? (prev_norm - 360.0f) : prev_norm;
            if (std::fabs(prev_signed) > 15.0f) {
                const float dir = (prev_signed > 0.0f) ? -1.0f : 1.0f;
                em_scene_player_impulse_springs(scene_player_.get(), dir * 0.85f);
            }
        }
    }

    native_view_yaw_ = angle;
    return true;
}

bool RosterApp::LoadModel(size_t index, bool preserve_action) {
    if (index >= models_.size()) return false;
    if (parallax_) preserve_action = false;
    SetParallax(false);
#ifdef K2D_SHOWCASE_FAULT_TEST
    ModelEntry m = models_[index];
    if ((index == 1 && !preserve_action) || (index == 3 && preserve_action && current_model_ == 0)) {
        m.prop_file = "missing-required-prop.bin";
        m.prop_required = true;
    }
#else
    const ModelEntry& m = models_[index];
#endif
    const int64_t t0 = esp_timer_get_time();
    ResumeStageTurn(t0);

    std::string prev_action_id;
    ActionKind prev_action_kind = ActionKind::kFront;
    const bool had_prev_action = current_action_ < actions_.size();
    if (had_prev_action) {
        prev_action_id = actions_[current_action_].id;
        prev_action_kind = actions_[current_action_].kind;
    }
    const bool same_native_bundle =
        !m.prop_required && m.prop_file.empty() && scene_bundle_ && scene_player_ && !m.scene_file.empty() &&
        m.scene_file == loaded_scene_file_;

    if (!LoadNativeScene(m)) {
        ESP_LOGE(kTag, "Failed to load EMS1 scene for %s", m.display_name.c_str());
        return false;
    }
    if (m.prop_file.empty()) prop_scene_.reset();
    actions_.clear();

    avatar_background::Generate(background_tiles_, avatar_background::kTileWidth, kHeight,
                                m.palette);

    if (prop_scene_) {
        const uint32_t prop_clips = em_prop_scene_clip_count(prop_scene_.get());
        for (uint32_t i = 0; i < prop_clips; ++i) {
            em_prop_clip_info_t info{};
            if (em_prop_scene_clip_info(prop_scene_.get(), i, &info) && info.id && info.id[0]) {
                const char* label = (info.label && info.label[0]) ? info.label : RosterActionLabel(info.id);
                actions_.push_back({ActionKind::kDetachedProp, info.id, label});
            }
        }
    }

    const em_scene_asset_t* asset = scene_player_->asset;
    const bool has_stride_template_walk =
        asset && em_scene_player_find_clip(asset, "right_only") >= 0;
    const bool filter_curated = m.curated_front_actions && !m.opening_actions.empty();
    if (asset && asset->actions) {
        for (uint16_t i = 0; i < asset->actions->clip_count; ++i) {
            const em_action_clip_t& clip = asset->actions->clips[i];
            if (!clip.id || !clip.id[0] || clip.duration_ms == 0U) continue;
            if ((!filter_curated && std::strcmp(clip.id, "idle") == 0) ||
                std::strncmp(clip.id, "__", 2) == 0 ||
                (has_stride_template_walk && std::strcmp(clip.id, "walk") == 0) ||
                std::strcmp(clip.id, "right_only") == 0) {
                continue;
            }
            if (filter_curated) {
                const bool in_curated = std::any_of(
                    m.opening_actions.begin(), m.opening_actions.end(),
                    [&](const OpeningAction& oa) { return oa.id == clip.id; });
                if (!in_curated) continue;
            }
            if (prop_scene_ && em_prop_scene_handles(prop_scene_.get(), clip.id)) {
                continue;
            }
            actions_.push_back({ActionKind::kFront, clip.id, RosterActionLabel(clip.id)});
        }
    }
    if (native_has_turn_) {
        actions_.push_back({ActionKind::kTurn360, "turn-360", "360° 转身"});
    }
    if (native_has_side_walk_) {
        actions_.push_back({ActionKind::kSideWalk, "side-walk", "左右漫步"});
        actions_.push_back({ActionKind::kSideRun, "side-run", "左右快跑"});
    }
    if (m.carry_look && native_has_side_walk_ && native_has_turn_) {
        actions_.push_back({ActionKind::kCarryLook, "carry-look", "手办巡游"});
    }

    size_t opening_count = 0;
    for (const OpeningAction& opening : m.opening_actions) {
        auto action = std::find_if(actions_.begin() + opening_count, actions_.end(), [&](const ActionItem& item) {
            return item.id == opening.id;
        });
        if (action == actions_.end() && SyntheticExpressionDuration(opening.id) > 0.0f &&
            asset && asset->face != nullptr) {
            const char* label = !opening.label.empty() ? opening.label.c_str() : RosterActionLabel(opening.id);
            actions_.push_back({ActionKind::kFront, opening.id, label});
            action = actions_.end() - 1;
        }
        if (action == actions_.end()) {
            ESP_LOGW(kTag, "Opening action %s unavailable for %s", opening.id.c_str(),
                     m.display_name.c_str());
            continue;
        }
        if (!opening.label.empty()) action->label = opening.label;
        std::rotate(actions_.begin() + opening_count, action, action + 1);
        ++opening_count;
    }

    const bool same_choreography = prev_action_kind != ActionKind::kCarryLook ||
        models_[current_model_].carry_look_segments == m.carry_look_segments;
    current_model_ = index;
    action_drawer_.Close();
    lv_label_set_text(roster_title_, m.display_name.c_str());
    const uint32_t accent = AccentFromPalette(m.palette.bottom);
    if (roster_dot_) {
        lv_obj_set_style_bg_color(roster_dot_, lv_color_hex(accent), 0);
    }
    if (hud_progress_fill_) {
        lv_obj_set_style_bg_color(hud_progress_fill_, lv_color_hex(accent), 0);
    }

    bool preserved_action = false;
    size_t next_action = 0;
    if (preserve_action && same_native_bundle && had_prev_action) {
        const auto match = std::find_if(actions_.begin(), actions_.end(), [&](const ActionItem& item) {
            return item.kind == prev_action_kind && item.id == prev_action_id;
        });
        if (match != actions_.end()) {
            next_action = static_cast<size_t>(match - actions_.begin());
            preserved_action = playback_.can_preserve_action(action_ready_) && same_choreography && !stage_turn_.Active();
        }
    }

    ApplyStageViewport();
    if (preserved_action) {
        current_action_ = next_action;
        ApplyStepLift(step_lift_);
        UpdateHudText(true);
    } else {
        StartAction(next_action);
    }
    ESP_LOGI(kTag, "Loaded [%zu/%zu] %s (native EMS1%s, %zu actions) in %lld ms",
             index + 1, models_.size(), m.display_name.c_str(),
             same_native_bundle ? " skin-swap" : "", actions_.size(),
             static_cast<long long>((esp_timer_get_time() - t0) / 1000));
    return true;
}

void RosterApp::StartAction(size_t action_index) {
    SetParallax(false);
    if (actions_.empty() || !scene_player_) return;
    playback_.frame_ok();
    const size_t requested_action = action_index % actions_.size();
    current_action_ = requested_action;
    action_ready_ = false;
#ifdef K2D_SHOWCASE_FAULT_TEST
    if (inject_start_failure_) {
        inject_start_failure_ = false;
        return;
    }
#endif
    const ActionItem& act = actions_[requested_action];
    if (!SwitchNativeView(0.0f)) {
        ESP_LOGW(kTag, "Could not prepare native view for %s", act.id.c_str());
        return;
    }
    em_scene_player_set_profile_expression(scene_player_.get(), EM_SCENE_PROFILE_SMILE, false);
    stage_turn_.Reset();
    em_scene_player_clear_channel_overrides(scene_player_.get());
    em_scene_player_set_face_fx(scene_player_.get(), nullptr);
    step_lift_ = StepLift::kDefault;
    action_ready_ = true;
    action_start_us_ = esp_timer_get_time();
    prop_settle_start_us_ = 0;
    loco_phase_ = LocoPhase::kIdle;
    loco_seg_idx_ = 0;
    loco_phase_elapsed_s_ = 0.0f;

    if (act.kind == ActionKind::kFront || act.kind == ActionKind::kDetachedProp) {
        ApplyNativeSceneView(kCenterX);
        int clip_idx = em_scene_player_find_clip(scene_player_->asset, act.id.c_str());
        if (clip_idx < 0 && SyntheticExpressionDuration(act.id) > 0.0f) {
            clip_idx = em_scene_player_find_clip(scene_player_->asset, NeutralClipId());
        }
        if (clip_idx >= 0) {
            const uint32_t fade_ms = act.kind == ActionKind::kFront ? 140U : 0U;
            action_ready_ = em_scene_player_set_layer_clip(scene_player_.get(), 0, static_cast<int16_t>(clip_idx), fade_ms) == ESP_OK;
            if (act.kind == ActionKind::kFront && act.id == "dance_steps") {
                ApplyStepLift(StepLift::kDanceSteps);
            }
        }
    } else if (act.kind == ActionKind::kSideWalk || act.kind == ActionKind::kSideRun) {
        loco_cur_x_ = kCenterX;
        loco_cur_yaw_ = 0.0f;
        ApplyNativeSceneView(loco_cur_x_);
        EnterLocoTurnPhase(0.0f, 90.0f, 0.32f, true);
    } else if (act.kind == ActionKind::kTurn360) {
        ApplyNativeSceneView(kCenterX);
        const int clip_idx = em_scene_player_find_clip(scene_player_->asset, NeutralClipId());
        if (clip_idx >= 0) {
            (void)em_scene_player_set_layer_clip(scene_player_.get(), 0, static_cast<int16_t>(clip_idx), 80U);
        }
    } else if (act.kind == ActionKind::kCarryLook) {
        const auto& segs = models_[current_model_].carry_look_segments;
        if (!segs.empty()) {
            const auto& seg = segs[0];
            loco_cur_x_ = seg.from_x;
            loco_cur_yaw_ = 0.0f;
            ApplyNativeSceneView(loco_cur_x_);
            const float target_yaw = (seg.to_x >= seg.from_x) ? 90.0f : 270.0f;
            EnterLocoTurnPhase(0.0f, target_yaw, 0.36f, true);
        }
    }
    UpdateHudText(true);
}

void RosterApp::AdvanceActionOrModel() {
    if (current_action_ + 1 < actions_.size()) {
        StartAction(current_action_ + 1);
    } else if (models_.size() == 1 || model_locked_.load() || AnyModalOpen() || pending_model_.load() >= 0 ||
               stage_viewport_.IsMagnified() || stage_press_us_ != 0 || pinch_touch_ != PinchTouch::kNone) {
        StartAction(0);
    } else {
        playback_.schedule_next(current_model_, models_.size());
    }
}

bool RosterApp::FinishedNativeAction(const ActionItem& action, float elapsed_s,
                                     float fallback_s) const {
    if (!scene_player_ || !scene_player_->asset || !scene_player_->asset->actions) {
        return elapsed_s >= fallback_s;
    }
    const int clip_idx = em_scene_player_find_clip(scene_player_->asset, action.id.c_str());
    if (clip_idx < 0) {
        const float synth_dur = SyntheticExpressionDuration(action.id);
        return elapsed_s >= (synth_dur > 0.0f ? synth_dur : fallback_s);
    }
    const em_action_clip_t& clip = scene_player_->asset->actions->clips[clip_idx];
    if (clip.duration_ms == 0U) {
        return elapsed_s >= fallback_s;
    }
    const float dur_s = ClipSeconds(action.id, clip.duration_ms);
    if (elapsed_s >= dur_s) {
        ESP_LOGI(kTag, "Played native %s/%s: %lu ms after %.2f s",
                 models_[current_model_].role_id.c_str(), action.id.c_str(),
                 static_cast<unsigned long>(clip.duration_ms), elapsed_s);
        return true;
    }
    return false;
}

static float SimulatedSpeakTalkLevel(float elapsed_s) {
    // Natural 4-phrase conversational cadence synced to the 4.0s speak gesture cycle:
    // phrase 1 (0.05..0.92s) -> micro-pause -> phrase 2 (1.06..1.90s) ->
    // micro-pause -> phrase 3 (2.04..3.05s) -> smiling finish pause (3.05..4.00s).
    const float t = std::fmod(std::max(elapsed_s, 0.0f), 4.0f);
    float env = 0.0f;
    if (t >= 0.05f && t <= 0.92f) {
        const float u = (t - 0.05f) / 0.87f;
        env = std::sin(3.14159265f * u) * (0.48f + 0.52f * std::fabs(std::sin(16.5f * t)));
    } else if (t >= 1.06f && t <= 1.90f) {
        const float u = (t - 1.06f) / 0.84f;
        env = std::sin(3.14159265f * u) * (0.52f + 0.48f * std::fabs(std::sin(19.0f * (t - 1.06f))));
    } else if (t >= 2.04f && t <= 3.05f) {
        const float u = (t - 2.04f) / 1.01f;
        env = std::sin(3.14159265f * u) * (0.55f + 0.45f * std::fabs(std::sin(15.2f * (t - 2.04f))));
    }
    return std::clamp(env, 0.0f, 1.0f);
}

bool RosterApp::StepAndRenderFrame(int64_t now_us, float dt_s) {
    if (!scene_player_) return false;
    if (!parallax_ && (!action_ready_ || current_action_ >= actions_.size())) return false;
    if (stage_turn_.AdvanceReturn(now_us)) {
        ResumeStageTurn(now_us);
    }

    avatar_background::DrawTiled(render_fb_, background_tiles_, kWidth, kHeight);
    if (parallax_) {
        if (!DrawParallax(dt_s)) return false;
        CompositeUiToRenderFb();
        return true;
    }
    if (stage_turn_.Active()) {
        if (stage_turn_.Yaw() != native_view_yaw_) (void)SwitchNativeView(stage_turn_.Yaw());
        const float cx = loco_phase_ == LocoPhase::kIdle ? kCenterX : loco_cur_x_;
        ApplyNativeSceneView(cx);
        // A paused player does not advance, so channel overrides would only
        // take effect after release. Compose yaw for this draw without seeking.
        const int yaw = scene_player_->asset->face
            ? em_scene_player_find_channel(scene_player_->asset, "yaw") : -1;
        const float degrees = std::remainder(native_view_yaw_, 360.0f);
        if (yaw >= 0 && std::fabs(degrees) <= 35.0f) {
            const float start = std::remainder(stage_turn_.ResumeYaw(), 360.0f);
            const float base = std::fabs(start) <= 35.0f ? start : 0.0f;
            const float current = em_scene_player_get_channel(scene_player_.get(), yaw);
            const float projected = std::clamp(current + (degrees - base) / 35.0f, -1.f, 1.f);
            const em_scene_pose_edit_t edit{static_cast<uint16_t>(yaw), projected, false};
            if (!DrawNativePose(cx, native_view_yaw_, &edit)) return false;
        } else {
            if (!DrawNativePose(cx, native_view_yaw_)) return false;
        }
        CompositeUiToRenderFb();
        return true;
    }

    const ActionItem& act = actions_[current_action_];
    const float elapsed_s = static_cast<float>(now_us - action_start_us_) * 1e-6f;
    bool action_done = false;
    ambient_time_s_ += dt_s;

    float talk_level = 0.0f;
    if (act.kind == ActionKind::kFront && act.id == "speak") {
        talk_level = SimulatedSpeakTalkLevel(std::fmod(elapsed_s, 2.4f) * 1.40f);
    } else if (act.kind == ActionKind::kCarryLook && loco_phase_ == LocoPhase::kPause) {
        const auto& segs = models_[current_model_].carry_look_segments;
        if (loco_seg_idx_ < segs.size() && segs[loco_seg_idx_].pause_clip == "speak") {
            talk_level = SimulatedSpeakTalkLevel(loco_phase_elapsed_s_);
        }
    }
    em_scene_player_set_talk_level(scene_player_.get(), talk_level);

    const float zoom = stage_viewport_.Zoom();
    const float floor_y = stage_viewport_.ScreenY(kFloorY);
    const float ambient_tilt =
        (act.kind == ActionKind::kFront || act.kind == ActionKind::kDetachedProp ||
         (act.kind == ActionKind::kCarryLook && loco_phase_ == LocoPhase::kPause))
            ? (0.55f * std::sin(ambient_time_s_ * 1.15f))
            : 0.0f;
    em_scene_player_set_tilt(scene_player_.get(), ambient_tilt);

    switch (act.kind) {
        case ActionKind::kFront: {
            ApplyPortraitExpressionFx(scene_player_.get(), act.id, elapsed_s);
            if (em_scene_player_advance(scene_player_.get(), dt_s) != ESP_OK) return false;
            if (em_scene_player_commit(scene_player_.get()) != ESP_OK) return false;
            if (!DrawScene()) return false;
            action_done = FinishedNativeAction(act, elapsed_s, 1.6f);
            break;
        }
        case ActionKind::kTurn360: {
            constexpr float kTurnDuration = 3.0f;
            constexpr float kTwoPi = 6.283185307f;
            const float u = std::clamp(elapsed_s / kTurnDuration, 0.0f, 1.0f);
            const float eased = std::clamp(u - 0.28f * std::sin(kTwoPi * u) / kTwoPi, 0.0f, 1.0f);
            const float yaw = std::fmod(eased * 360.0f, 360.0f);
            (void)SwitchNativeView(yaw);
            ApplyNativeSceneView(kCenterX);
            if (!AdvancePlayerScaled(dt_s)) return false;
            if (!DrawNativePose(kCenterX, native_view_yaw_)) return false;
            if (elapsed_s >= kTurnDuration) action_done = true;
            break;
        }
        case ActionKind::kSideWalk:
        case ActionKind::kSideRun: {
            const bool is_run = (act.kind == ActionKind::kSideRun);
            const float lo_x = kCenterX;
            const float hi_x = is_run ? 340.0f : 305.0f;
            const float speed = is_run ? 190.0f : 78.0f;
            if (loco_phase_ == LocoPhase::kMove) {
                const float prev_t = loco_phase_elapsed_s_;
                loco_phase_elapsed_s_ += dt_s;
                float dt_clip = 0.0f;
                em_scene_locomotion_step_scaled(&loco_info_, &loco_plan_, CurrentDefaultScale(),
                                                loco_clip_dur_s_, prev_t,
                                                loco_phase_elapsed_s_, &loco_cur_x_, &dt_clip);
                ApplyNativeSceneView(loco_cur_x_);
                if (!AdvancePlayerScaled(loco_info_.valid ? std::max(dt_clip, 1e-4f) : dt_s)) return false;
                if (loco_phase_elapsed_s_ >= loco_plan_.duration_s) {
                    if (loco_seg_idx_ == 0U) {
                        EnterLocoTurnPhase(90.0f, 270.0f, is_run ? 0.40f : 0.48f, false);
                    } else {
                        EnterLocoTurnPhase(270.0f, 0.0f, 0.32f, false);
                    }
                }
            } else if (loco_phase_ == LocoPhase::kTurnIn || loco_phase_ == LocoPhase::kTurnOut) {
                loco_phase_elapsed_s_ += dt_s;
                const float u = std::clamp(loco_phase_elapsed_s_ / loco_turn_dur_s_, 0.0f, 1.0f);
                const float yaw = em_scene_locomotion_turn_yaw(loco_turn_from_yaw_, loco_turn_to_yaw_, u);
                ApplyLocoTurnYaw(yaw);
                ApplyNativeSceneView(loco_cur_x_);
                if (!AdvancePlayerScaled(dt_s)) return false;
                if (u >= 1.0f) {
                    if (loco_phase_ == LocoPhase::kTurnIn) {
                        if (!EnterLocoMovePhase(lo_x, hi_x, speed, is_run)) {
                            loco_phase_ = LocoPhase::kIdle;
                            action_done = true;
                        }
                    } else if (loco_seg_idx_ != 0U) {
                        em_scene_player_clear_channel_overrides(scene_player_.get());
                        action_done = true;
                    } else {
                        loco_seg_idx_ = 1U;
                        if (!EnterLocoMovePhase(hi_x, lo_x, speed, is_run)) {
                            em_scene_player_clear_channel_overrides(scene_player_.get());
                            loco_phase_ = LocoPhase::kIdle;
                            action_done = true;
                        }
                    }
                }
            } else {
                action_done = true;
            }
            if (em_scene_player_commit(scene_player_.get()) != ESP_OK) return false;
            DrawFloorShadow(render_fb_, kWidth, kHeight, stage_viewport_.ScreenX(loco_cur_x_), floor_y, zoom, loco_cur_yaw_,
                            CurrentElevationPx());
            if (!DrawScene()) return false;
            break;
        }
        case ActionKind::kCarryLook: {
            const auto& segs = models_[current_model_].carry_look_segments;
            if (segs.empty() || loco_seg_idx_ >= segs.size()) {
                action_done = true;
                break;
            }
            const CarryLookSegment& seg = segs[loco_seg_idx_];
            if (loco_phase_ == LocoPhase::kTurnIn || loco_phase_ == LocoPhase::kTurnOut) {
                loco_phase_elapsed_s_ += dt_s;
                const float u = std::clamp(loco_phase_elapsed_s_ / loco_turn_dur_s_, 0.0f, 1.0f);
                const float yaw = em_scene_locomotion_turn_yaw(loco_turn_from_yaw_, loco_turn_to_yaw_, u);
                ApplyLocoTurnYaw(yaw);
                ApplyNativeSceneView(loco_cur_x_);
                if (!AdvancePlayerScaled(dt_s)) return false;
                if (u >= 1.0f) {
                    if (loco_phase_ == LocoPhase::kTurnIn) {
                        if (!EnterLocoMovePhase(seg.from_x, seg.to_x, seg.speed_px_s, seg.run)) {
                            EnterLocoPausePhase(seg);
                        }
                    } else {
                        EnterLocoPausePhase(seg);
                    }
                }
            } else if (loco_phase_ == LocoPhase::kMove) {
                const float prev_t = loco_phase_elapsed_s_;
                loco_phase_elapsed_s_ += dt_s;
                float dt_clip = 0.0f;
                em_scene_locomotion_step_scaled(&loco_info_, &loco_plan_, CurrentDefaultScale(),
                                                loco_clip_dur_s_, prev_t,
                                                loco_phase_elapsed_s_, &loco_cur_x_, &dt_clip);
                ApplyNativeSceneView(loco_cur_x_);
                if (!AdvancePlayerScaled(loco_info_.valid ? std::max(dt_clip, 1e-4f) : dt_s)) return false;
                if (loco_phase_elapsed_s_ >= loco_plan_.duration_s) {
                    if (seg.settle_s > 0.0f) {
                        EnterLocoSettlePhase();
                    } else {
                        EnterLocoTurnPhase(loco_cur_yaw_, 0.0f, 0.38f, false);
                    }
                }
            } else if (loco_phase_ == LocoPhase::kSettle) {
                const bool settle_done = loco_phase_elapsed_s_ >= seg.settle_s;
                loco_phase_elapsed_s_ += dt_s;
                ApplyNativeSceneView(loco_cur_x_);
                if (seg.run && loco_info_.valid && loco_info_.ch_cloth_swing != UINT16_MAX) {
                    const float u = std::min(loco_phase_elapsed_s_ / seg.settle_s, 1.0f);
                    const float fade = 1.0f - u;
                    const float direction = (seg.to_x >= seg.from_x) ? 1.0f : -1.0f;
                    // Carry the last stride's swing into a forward overshoot and a smaller rebound.
                    const float swing = loco_settle_initial_swing_ * fade * fade
                        + direction * 0.95f * std::sin(6.2831853f * u) * fade;
                    (void)em_scene_player_set_channel_override(scene_player_.get(), loco_info_.ch_cloth_swing,
                                                                std::clamp(swing, -1.0f, 1.0f), 1.0f);
                }
                if (!AdvancePlayerScaled(dt_s)) return false;
                if (settle_done) {
                    EnterLocoTurnPhase(loco_cur_yaw_, 0.0f, 0.38f, false);
                }
            } else if (loco_phase_ == LocoPhase::kPause) {
                // Let the completed pose render before the next turn changes the clip.
                const bool pause_done = loco_phase_elapsed_s_ >= loco_pause_dur_s_;
                loco_phase_elapsed_s_ += dt_s;
                ApplyNativeSceneView(loco_cur_x_);
                if (!AdvancePlayerScaled(dt_s)) return false;
                if (pause_done) {
                    ++loco_seg_idx_;
                    if (loco_seg_idx_ < segs.size()) {
                        const CarryLookSegment& next_seg = segs[loco_seg_idx_];
                        loco_cur_x_ = next_seg.from_x;
                        const float next_yaw = (next_seg.to_x >= next_seg.from_x) ? 90.0f : 270.0f;
                        EnterLocoTurnPhase(0.0f, next_yaw, 0.36f, true);
                    } else {
                        em_scene_player_clear_channel_overrides(scene_player_.get());
                        action_done = true;
                    }
                }
            } else {
                action_done = true;
            }
            if (em_scene_player_commit(scene_player_.get()) != ESP_OK) return false;
            DrawFloorShadow(render_fb_, kWidth, kHeight, stage_viewport_.ScreenX(loco_cur_x_), floor_y, zoom, loco_cur_yaw_,
                            CurrentElevationPx());
            if (!DrawScene()) return false;
            break;
        }
        case ActionKind::kDetachedProp: {
            if (!prop_scene_) return false;
            if (prop_settle_start_us_ == 0) {
                if (em_scene_player_advance(scene_player_.get(), dt_s) != ESP_OK) return false;
                if (!em_prop_scene_draw(prop_scene_.get(), scene_player_.get(),
                                         render_fb_, kWidth, kHeight, kWidth, nullptr)) return false;
                if (FinishedNativeAction(act, elapsed_s, 2.4f)) {
                    prop_settle_start_us_ = now_us;
                }
            } else {
                const uint32_t settle_ms =
                    static_cast<uint32_t>((now_us - prop_settle_start_us_) / 1000);
                if (!em_prop_scene_draw_settle(prop_scene_.get(), scene_player_.get(),
                                                render_fb_, kWidth, kHeight, kWidth, settle_ms)) return false;
                if (settle_ms >= em_prop_scene_settle_ms(prop_scene_.get())) {
                    action_done = true;
                }
            }
            break;
        }
    }

    CompositeUiToRenderFb();

    if (action_done) {
        if (AnyModalOpen()) {
            StartAction(current_action_);
        } else {
            AdvanceActionOrModel();
        }
    }
    return true;
}

void RosterApp::CompositeUiToRenderFb() {
    for (int y = 0; y < kHeight; ++y) {
        const int x0 = ui_row_x0_[y];
        const int x1 = ui_row_x1_[y];
        if (x0 > x1) continue;
        const uint32_t* ui_row = ui_fb_ + static_cast<size_t>(y) * kWidth;
        uint16_t* dst_row = render_fb_ + static_cast<size_t>(y) * kWidth;
        for (int x = x0; x <= x1; ++x) {
            const uint32_t argb = ui_row[x];
            if ((argb >> 24) != 0) {
                dst_row[x] = BlendArgb8888OverRgb565(argb, dst_row[x]);
            }
        }
    }
}

float RosterApp::CurrentActionProgress(int64_t now_us) const {
    if (parallax_) return 0;
    if (stage_turn_.Active()) {
        return std::clamp(stage_turn_.Yaw() / 360.0f, 0.0f, 1.0f);
    }
    if (actions_.empty() || current_action_ >= actions_.size()) return 0.0f;
    const ActionItem& act = actions_[current_action_];
    const float elapsed_s = std::max(0.0f, static_cast<float>(now_us - action_start_us_) * 1e-6f);
    switch (act.kind) {
        case ActionKind::kFront:
        case ActionKind::kDetachedProp: {
            float dur_s = 2.6f;
            if (scene_player_ && scene_player_->asset && scene_player_->asset->actions) {
                const int ci = em_scene_player_find_clip(scene_player_->asset, act.id.c_str());
                if (ci >= 0 && scene_player_->asset->actions->clips[ci].duration_ms > 0U) {
                    dur_s = ClipSeconds(act.id, scene_player_->asset->actions->clips[ci].duration_ms);
                } else if (const float synth_dur = SyntheticExpressionDuration(act.id); synth_dur > 0.0f) {
                    dur_s = synth_dur;
                }
            }
            if (act.kind == ActionKind::kDetachedProp && prop_scene_) {
                dur_s += static_cast<float>(em_prop_scene_settle_ms(prop_scene_.get())) * 0.001f;
            }
            return std::clamp(elapsed_s / std::max(dur_s, 0.1f), 0.0f, 1.0f);
        }
        case ActionKind::kTurn360:
            return std::clamp(elapsed_s / 3.0f, 0.0f, 1.0f);
        case ActionKind::kSideWalk:
        case ActionKind::kSideRun:
            return std::clamp(elapsed_s / (act.kind == ActionKind::kSideRun ? 3.2f : 5.0f), 0.0f, 1.0f);
        case ActionKind::kCarryLook: {
            const auto& segs = models_[current_model_].carry_look_segments;
            if (segs.empty()) return 0.0f;
            const float base = static_cast<float>(loco_seg_idx_) / static_cast<float>(segs.size());
            const float step = 1.0f / static_cast<float>(segs.size());
            float sub = 0.0f;
            if (loco_phase_ == LocoPhase::kMove && loco_plan_.duration_s > 0.01f) {
                sub = 0.15f + 0.55f * std::clamp(loco_phase_elapsed_s_ / loco_plan_.duration_s, 0.0f, 1.0f);
            } else if (loco_phase_ == LocoPhase::kTurnOut || loco_phase_ == LocoPhase::kSettle) {
                sub = 0.75f;
            } else if (loco_phase_ == LocoPhase::kPause && loco_pause_dur_s_ > 0.01f) {
                sub = 0.80f + 0.20f * std::clamp(loco_phase_elapsed_s_ / loco_pause_dur_s_, 0.0f, 1.0f);
            }
            return std::clamp(base + step * sub, 0.0f, 1.0f);
        }
    }
    return 0.0f;
}

void RosterApp::UpdateHudProgress(int64_t now_us, bool force) {
    if (!hud_progress_fill_ || pure_mode_) return;
    if (!force && (now_us - last_progress_update_us_) < 90000) return;
    last_progress_update_us_ = now_us;
    const int px = static_cast<int>(std::lround(CurrentActionProgress(now_us) * kHudProgressWidth));
    if (force || px != last_progress_px_) {
        last_progress_px_ = px;
        lv_obj_set_width(hud_progress_fill_, std::clamp(px, 0, kHudProgressWidth));
    }
}

void RosterApp::UpdateHudText(bool force) {
    if (parallax_) {
        if (force && hud_meta_label_) {
            const char* label = imu_active_ ? "视差 · 拖动或倾斜" : "视差 · 拖动";
            lv_label_set_text(hud_meta_label_, label);
        }
        return;
    }
    const int64_t now_us = esp_timer_get_time();
    if (stage_turn_.Active()) {
        const int deg = static_cast<int>(std::lround(stage_turn_.Yaw())) % 360;
        if (!force && deg == last_hud_turn_deg_) return;
        last_hud_turn_deg_ = deg;
        if (hud_meta_label_) {
            char line[64];
            std::snprintf(line, sizeof(line), stage_turn_.Dragging() ? "跟手转身 · %d°" : "回转 · %d°", deg);
            lv_label_set_text(hud_meta_label_, line);
        }
        UpdateHudProgress(now_us, true);
        return;
    }

    const bool was_dragging = (last_hud_turn_deg_ >= 0);
    last_hud_turn_deg_ = -1;
    if (!force && !was_dragging &&
        last_hud_model_ == current_model_ && last_hud_action_ == current_action_ &&
        (!show_fps_ || (now_us - last_hud_update_us_) < 400000)) {
        return;
    }
    last_hud_update_us_ = now_us;
    last_hud_model_ = current_model_;
    last_hud_action_ = current_action_;

    if (hud_meta_label_ && current_action_ < actions_.size()) {
        char line2[96];
        if (show_fps_) {
            std::snprintf(line2, sizeof(line2), "%s · %u/%u · %.1f FPS",
                          actions_[current_action_].label.c_str(),
                          static_cast<unsigned>(current_action_ + 1),
                          static_cast<unsigned>(actions_.size()), fps_);
        } else {
            std::snprintf(line2, sizeof(line2), "%s · %u/%u",
                          actions_[current_action_].label.c_str(),
                          static_cast<unsigned>(current_action_ + 1),
                          static_cast<unsigned>(actions_.size()));
        }
        lv_label_set_text(hud_meta_label_, line2);
    }
    UpdateHudProgress(now_us, force);
}

bool RosterApp::Init() {
    if (!InitBoardAndDisplay()) return false;
    (void)InitTouch();
    if (!assets_.Mount("assets")) return false;
    if (!BuildCatalog()) return false;
    if (!InitLvgl()) return false;
    if (!LoadModel(current_model_)) return false;

    ESP_ERROR_CHECK_WITHOUT_ABORT(esp_iris_mark_healthy());
    ESP_LOGI(kTag, "PSRAM free: %zu KB, Internal free: %zu KB",
             heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024,
             heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024);
    return true;
}

void RosterApp::Run() { RenderLoop(); }

void RosterApp::RenderLoop() {
    int64_t prev_us = esp_timer_get_time();
    fps_window_start_us_ = prev_us;
    int64_t last_stats_us = prev_us;
    uint32_t log_completed = display_frames_.completed;

    while (true) {
#ifdef K2D_SHOWCASE_FAULT_TEST
        CheckRecoveryTransitions();
#endif
        const int manual = pending_model_.exchange(-1, std::memory_order_acq_rel);
        const int next_req = playback_.take(manual);
        if (next_req >= 0 && size_t(next_req) != current_model_) {
            loading_model_.store(true);
            const bool loaded = LoadModel(size_t(next_req), manual >= 0);
            loading_model_.store(false);
            if (loaded) {
                playback_.loaded();
            } else {
                ++model_errors_;
                ESP_LOGW(kTag, "Load %d failed; keeping model %u", next_req, (unsigned)current_model_);
                playback_.load_failed(next_req, manual >= 0);
                StartAction(0);
            }
        }

        const int64_t now_us = esp_timer_get_time();
        const float dt_s = std::clamp(static_cast<float>(now_us - std::max(prev_us, action_start_us_)) * 1e-6f, 0.004f, 0.16f);
        prev_us = now_us;

        lv_timer_handler();
        UpdateHudText(false);
        UpdateHudProgress(now_us, false);

        bool ready = false;
        if (xSemaphoreTake(fb_mutex_, pdMS_TO_TICKS(50)) == pdTRUE) {
            render_fb_ = pingpong_fb_[draw_idx_];
            const int64_t render_start = esp_timer_get_time();
            const bool rendered = StepAndRenderFrame(now_us, dt_s);
            display_frames_.render_us += esp_timer_get_time() - render_start;
            if (rendered) {
                playback_.frame_ok();
                ++display_frames_.rendered;
                SwapRgb565(render_fb_, render_fb_, static_cast<size_t>(kWidth) * kHeight);
                ready = esp_cache_msync(render_fb_, fb_bytes_,
                                        ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED) == ESP_OK;
                if (!ready) ++display_frames_.sync_errors;
            } else {
                ++display_frames_.render_errors;
                if (playback_.frame_failed()) {
                    ++action_skips_;
                    ESP_LOGW(kTag, "Skipping failing action %u on model %u",
                             (unsigned)current_action_, (unsigned)current_model_);
                    AdvanceActionOrModel();
                }
            }
            xSemaphoreGive(fb_mutex_);
        } else {
            ++display_frames_.lock_timeouts;
        }

        if (display_frames_.in_flight) {
            const int64_t wait_start = esp_timer_get_time();
            lcd_frame_wait(&display_frames_, dma_done_sem_, pdMS_TO_TICKS(500));
            display_frames_.dma_wait_us += esp_timer_get_time() - wait_start;
        }
        if (lcd_frame_submit(&display_frames_, panel_, pingpong_fb_[draw_idx_], kWidth, kHeight, ready, true)) {
            iris_ready_idx_.store(draw_idx_);
            draw_idx_ ^= 1;
        }

        const int64_t sample_us = esp_timer_get_time();
        const int64_t win_us = sample_us - fps_window_start_us_;
        if (win_us >= 500000) {
            fps_ = static_cast<float>(display_frames_.completed - previous_completed_) * 1e6f / static_cast<float>(win_us);
            previous_completed_ = display_frames_.completed;
            fps_window_start_us_ = sample_us;
        }
        if (sample_us - last_stats_us >= 5000000) {
            const float interval_fps = (display_frames_.completed - log_completed) * 1e6f / (sample_us - last_stats_us);
            log_completed = display_frames_.completed;
            ESP_LOGI(kTag, "LCD DMA %.1f fps rendered=%u submitted=%u done=%u skipped=%u "
                     "lock_timeout=%u draw_err=%u sync_err=%u dma_timeout=%u submit_err=%u bytes=%llu render_us=%llu dma_wait_us=%llu iris_timeout=%u model_err=%u action_skip=%u view_err=%u iris_frames=%u iris_during_load=%u",
                     interval_fps, (unsigned)display_frames_.rendered, (unsigned)display_frames_.submitted,
                     (unsigned)display_frames_.completed, (unsigned)display_frames_.skipped,
                     (unsigned)display_frames_.lock_timeouts, (unsigned)display_frames_.render_errors,
                     (unsigned)display_frames_.sync_errors, (unsigned)display_frames_.dma_timeouts,
                     (unsigned)display_frames_.submit_errors, (unsigned long long)display_frames_.submitted_bytes,
                     (unsigned long long)display_frames_.render_us, (unsigned long long)display_frames_.dma_wait_us,
                     iris_lock_timeouts_.load(), model_errors_, action_skips_, view_errors_,
                     iris_frames_.load(), iris_frames_during_load_.load());
            last_stats_us = sample_us;
        }

        const int64_t elapsed_ms = (esp_timer_get_time() - now_us) / 1000;
        const int32_t sleep_ms = static_cast<int32_t>(kTargetFrameMs) - static_cast<int32_t>(elapsed_ms);
        vTaskDelay(pdMS_TO_TICKS(sleep_ms > 2 ? sleep_ms : 2));
    }
}

#ifdef K2D_SHOWCASE_FAULT_TEST
#include "../../common/tests/showcase_recovery_scenarios.inc"
#endif
