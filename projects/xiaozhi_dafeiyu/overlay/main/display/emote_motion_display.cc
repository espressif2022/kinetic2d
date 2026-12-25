#include "emote_motion_display.h"
#include "ems1_avatar.h"

#include "application.h"
#include "assets.h"
#include "audio_codec.h"
#include "avatar_background.h"
#include "avatar_frame.h"
#include "avatar_damage.h"
#include "backlight.h"
#include "board.h"
#include "lvgl_display/jpg/image_to_jpeg.h"
#include "settings.h"
#include "wifi_board.h"

#include <cJSON.h>
#include <esp_cache.h>
#include <esp_heap_caps.h>
#if MOTION_RIG_IRIS_TOUCH_TEST
#include "assets/lang_config.h"
#include <esp_iris_service_profiles.h>
#endif
#include <esp_log.h>
#include <esp_timer.h>
#include <esp_wifi.h>
#include <mbedtls/platform_util.h>
#include <misc/cache/instance/lv_image_cache.h>
#include <nvs.h>
#include <ssid_manager.h>
#include <wifi_manager.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string_view>

#if MOTION_RIG_S31_BENCH
#include "avatar_s31_benchmark.h"
namespace bench = avatar_bench;
#endif

#define TAG "EmoteMotionDisplay"

// Implemented by the pinned Wi-Fi station patch. nullptr restores automatic selection.
extern "C" void xiaozhi_wifi_set_manual_ssid(const char* ssid);
extern "C" void xiaozhi_wifi_set_ui_scan_active(bool active);

LV_FONT_DECLARE(BUILTIN_TEXT_FONT);

namespace {

constexpr size_t kFrameAlignment = 64;
constexpr uint16_t kDrawBufferLines = 16;
constexpr uint32_t kRenderStackBytes = 16 * 1024;
#if MOTION_RIG_IRIS_TOUCH_TEST
constexpr uint16_t kIrisPlaybackTestService = 0x5453U;
constexpr uint16_t kIrisPlaybackTestMethod = 1U;
constexpr int kIrisPlaybackTestRepeats = 8;
std::atomic<bool> iris_playback_test_running{false};

esp_err_t IrisPlaybackTestRpc(const esp_iris_rpc_request_t* request, uint8_t*, size_t,
                              size_t* response_size, void*) {
    if (request->payload_size != 0) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (Application::GetInstance().GetDeviceState() != kDeviceStateIdle ||
        iris_playback_test_running.exchange(true)) {
        return ESP_ERR_INVALID_STATE;
    }
    const BaseType_t created = xTaskCreate([](void*) {
        ESP_LOGI(TAG, "Iris playback stress started");
        auto& app = Application::GetInstance();
        for (int i = 0; i < kIrisPlaybackTestRepeats; ++i) {
            if (app.GetDeviceState() != kDeviceStateIdle) {
                break;
            }
            app.PlaySound(Lang::Sounds::OGG_ACTIVATION);
        }
        ESP_LOGI(TAG, "Iris playback stress clips queued");
        iris_playback_test_running.store(false);
        vTaskDelete(nullptr);
    }, "iris_test_audio", 4096, nullptr, 2, nullptr);
    if (created != pdPASS) {
        iris_playback_test_running.store(false);
        return ESP_ERR_NO_MEM;
    }
    *response_size = 0;
    return ESP_OK;
}
#endif
constexpr char kVoiceComboNamespace[] = "avatar_test";
constexpr char kWelcomeDanceKey[] = "welcome_v1";
constexpr std::string_view kWelcomeDanceName = "欢迎舞";
constexpr unsigned kMaxVoiceActions = 4;
// Leave the original welcome dance in its own key so existing saves survive updates.
constexpr unsigned kCustomVoiceComboSlots = 7;

struct NamedVoiceCombo {
    uint16_t packed;
    char name[48];
};

bool IsValidVoiceCombo(uint16_t packed) {
    unsigned count = 0;
    while (packed != 0) {
        if ((packed & 7) == 0 || ++count > kMaxVoiceActions) {
            return false;
        }
        packed >>= 3;
    }
    return count >= 2;
}

std::string_view CanonicalVoiceComboName(std::string_view name) {
    // The recognizer can substitute homophones for these names.
    if (name == "欢迎5" || name == "欢迎五") {
        return kWelcomeDanceName;
    }
    if (name == "晚安5" || name == "晚安五" || name == "晚安武" ||
        name == "婉安舞" || name == "婉安武") {
        return "晚安舞";
    }
    return name;
}

esp_err_t FindNamedVoiceCombo(nvs_handle_t handle, std::string_view name, uint16_t& packed,
                             char (&key)[16], bool for_save) {
    if (name == kWelcomeDanceName) {
        std::strcpy(key, kWelcomeDanceKey);
        return for_save ? ESP_OK : nvs_get_u16(handle, key, &packed);
    }

    unsigned free_slot = kCustomVoiceComboSlots;
    for (unsigned slot = 0; slot < kCustomVoiceComboSlots; ++slot) {
        std::snprintf(key, sizeof(key), "combo_v1_%u", slot);
        NamedVoiceCombo entry{};
        size_t size = sizeof(entry);
        const esp_err_t err = nvs_get_blob(handle, key, &entry, &size);
        if (err == ESP_ERR_NVS_NOT_FOUND) {
            free_slot = std::min(free_slot, slot);
            continue;
        }
        if (err != ESP_OK) {
            return err;
        }
        if (size == sizeof(entry) && entry.name[sizeof(entry.name) - 1] == '\0' &&
            name == CanonicalVoiceComboName(entry.name)) {
            packed = entry.packed;
            return ESP_OK;
        }
    }
    if (!for_save) {
        return ESP_ERR_NVS_NOT_FOUND;
    }
    if (free_slot == kCustomVoiceComboSlots) {
        return ESP_ERR_NVS_NOT_ENOUGH_SPACE;
    }
    std::snprintf(key, sizeof(key), "combo_v1_%u", free_slot);
    return ESP_OK;
}

constexpr uint32_t kGestureFramePeriodMs = 25;
constexpr uint8_t kTurnRunning = 0xff;
constexpr int64_t kTurnDurationUs = 1450000;
constexpr int64_t kTurnSettleUs = 80000;

#if MOTION_RIG_DAFEIYU_TURN_TEST
constexpr uint16_t kIrisTurnTestMethod = 2U;
constexpr uint8_t kIrisUseSolidBackground = 3;
constexpr uint8_t kIrisUseGradientBackground = 4;
constexpr uint8_t kIrisPlayGreeting = 5;
constexpr uint8_t kGestureBaselineFlag = 0x80;
constexpr uint8_t kMaxTurnRounds = 4;
constexpr uint32_t kTurnHeapCaps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
#endif

struct TurnRun {
    int64_t start_us = 0;
    uint8_t rounds = 0;
#if MOTION_RIG_DAFEIYU_TURN_TEST
    int64_t last_commit_us = 0;
    int64_t max_gap_us = 0;
    uint32_t committed = 0;
    uint32_t unique = 0;
    uint32_t speaking = 0;
    uint32_t audible = 0;
    uint32_t missed = 0;
    int previous_frame = -1;
    size_t initial_heap = 0;
    size_t min_heap = 0;
#endif
};

constexpr int kAvatarWalkMs = 3200;
constexpr uint32_t kFramePeriodMs = 33;  // ~30 FPS target
constexpr uint32_t kPowerSavePeriodMs = 150;
constexpr int64_t kLongPressUs = 650000;
constexpr int64_t kTapMaxUs = 280000;
constexpr int64_t kDoubleTapUs = 320000;
constexpr int kTapMoveThresholdPx = 18;
constexpr float kMotionTimeScale = 0.65f;  // Slow down rig animations for calmer pacing

int ClampWifiScrollY(int scroll_y, int saved_cnt, int scan_cnt) {
    const int content_h = 28 + saved_cnt * 62 + 28 + std::max(1, scan_cnt) * 62;
    const int max_scroll = std::max(0, content_h - (408 - 76));
    return std::clamp(scroll_y, 0, max_scroll);
}
// The final 100 ms of Lingya's 2350 ms yawn already matches the sleep loop.
constexpr float kLingyaSleepSettleSeconds = 2.25f;
struct LingyaClip {
    const char* name;
    int duration_ms;
};

// End during each clip's neutral tail at 0.65x. Keep the diagnostic clip IDs stable.
constexpr LingyaClip kLingyaClips[] = {
    {"gesture", 2700}, {"wave", 2600}, {"sway", 3260}, {"hop", 2140},
#if MOTION_RIG_DAFEIYU_TURN_TEST
    {"listen", 7850}, {"speak", 4780},
#endif
    {"side_turn", 3100},
};
constexpr size_t kLingyaSideTurnIndex = std::size(kLingyaClips) - 1;
constexpr size_t kLingyaTapClips[] = {0, 1, 2, 3, kLingyaSideTurnIndex};
constexpr float kDefaultViewScale = 0.85f;
constexpr float kMinViewScale = 0.55f;
constexpr float kMaxViewScale = 1.85f;
constexpr float kMinPinchDistPx = 24.0f;

size_t Utf8SeqLen(uint8_t lead) {
    if ((lead & 0x80U) == 0x00U) return 1;
    if ((lead & 0xE0U) == 0xC0U) return 2;
    if ((lead & 0xF0U) == 0xE0U) return 3;
    if ((lead & 0xF8U) == 0xF0U) return 4;
    return 1;
}

bool IsValidUtf8At(const uint8_t* p, size_t* out_len) {
    const uint8_t b0 = p[0];
    if ((b0 & 0x80U) == 0x00U) {
        *out_len = 1;
        return true;
    }
    const size_t len = Utf8SeqLen(b0);
    if (len < 2) {
        return false;
    }
    for (size_t i = 1; i < len; ++i) {
        if ((p[i] & 0xC0U) != 0x80U) {
            return false;
        }
    }
    *out_len = len;
    return true;
}

void CopyUtf8Trunc(char* dst, size_t dst_cap, const char* src) {
    if (dst == nullptr || dst_cap == 0) {
        return;
    }
    if (src == nullptr) {
        dst[0] = '\0';
        return;
    }
    const size_t max_len = dst_cap - 1;
    size_t i = 0;
    while (i < max_len && src[i] != '\0') {
        const size_t seq_len = Utf8SeqLen(static_cast<uint8_t>(src[i]));
        if (i + seq_len > max_len) {
            break;
        }
        bool ok = true;
        for (size_t k = 1; k < seq_len; ++k) {
            if (src[i + k] == '\0' || (static_cast<uint8_t>(src[i + k]) & 0xC0U) != 0x80U) {
                ok = false;
                break;
            }
        }
        if (!ok) {
            // Copy single byte fallback or skip malformed byte
            dst[i] = src[i];
            ++i;
            continue;
        }
        for (size_t k = 0; k < seq_len; ++k) {
            dst[i + k] = src[i + k];
        }
        i += seq_len;
    }
    dst[i] = '\0';
}

void SanitizeUtf8Text(const char* src, char* dst, size_t dst_cap) {
    if (dst == nullptr || dst_cap == 0) return;
    dst[0] = '\0';
    if (src == nullptr) return;

    const auto* p = reinterpret_cast<const uint8_t*>(src);
    size_t out = 0;
    bool prev_space = true;
    while (*p != '\0' && out + 1 < dst_cap) {
        const uint8_t c = *p;
        if (c == '\n' || c == '\r' || c == '\t') {
            if (!prev_space && out + 1 < dst_cap) {
                dst[out++] = ' ';
                prev_space = true;
            }
            ++p;
            continue;
        }
        if (c < 0x20U || c == 0x7FU) {
            ++p;
            continue;
        }
        if (c == ' ') {
            if (!prev_space && out + 1 < dst_cap) {
                dst[out++] = ' ';
                prev_space = true;
            }
            ++p;
            continue;
        }
        size_t seq_len = 1;
        if (!IsValidUtf8At(p, &seq_len)) {
            ++p;
            continue;
        }
        if (out + seq_len >= dst_cap) {
            break;
        }
        for (size_t k = 0; k < seq_len; ++k) {
            dst[out++] = static_cast<char>(p[k]);
        }
        prev_space = false;
        p += seq_len;
    }
    while (out > 0 && dst[out - 1] == ' ') {
        --out;
    }
    dst[out] = '\0';
}

// Trim a UTF-8 string so its LVGL rendered height stays within max_lines at max_width,
// appending "..." when shortened.
void FitUtf8ToLines(char* buf, size_t buf_cap, const lv_font_t* font, int max_width,
                    int line_space, int max_lines) {
    if (buf == nullptr || buf[0] == '\0' || font == nullptr) return;
    const int max_h = font->line_height * max_lines + line_space * (max_lines - 1) + 4;
    lv_point_t sz{};
    lv_text_get_size(&sz, buf, font, 0, line_space, max_width, LV_TEXT_FLAG_NONE);
    if (sz.y <= max_h) {
        return;
    }

    size_t len = std::strlen(buf);
    while (len > 4) {
        // Step back one full UTF-8 character
        do {
            --len;
        } while (len > 0 && (static_cast<uint8_t>(buf[len]) & 0xC0U) == 0x80U);
        if (len + 4 >= buf_cap) continue;
        buf[len] = '.';
        buf[len + 1] = '.';
        buf[len + 2] = '.';
        buf[len + 3] = '\0';
        lv_text_get_size(&sz, buf, font, 0, line_space, max_width, LV_TEXT_FLAG_NONE);
        if (sz.y <= max_h) {
            return;
        }
    }
}

int LabelInkCenterY(const char* text, const lv_font_t* font) {
    int top = font->line_height;
    int bottom = -1;
    const int baseline = font->line_height - font->base_line;
    const auto* p = reinterpret_cast<const uint8_t*>(text);
    while (*p) {
        size_t length = 1;
        if (!IsValidUtf8At(p, &length)) {
            ++p;
            continue;
        }
        uint32_t codepoint = length == 1 ? *p : *p & (0x7fu >> length);
        for (size_t i = 1; i < length; ++i) {
            codepoint = (codepoint << 6) | (p[i] & 0x3fu);
        }
        p += length;

        lv_font_glyph_dsc_t glyph{};
        if (lv_font_get_glyph_dsc(font, &glyph, codepoint, 0) && glyph.box_h > 0) {
            top = std::min(top, baseline - glyph.ofs_y - glyph.box_h);
            bottom = std::max(bottom, baseline - glyph.ofs_y - 1);
        }
    }
    return bottom >= top ? (top + bottom) / 2 : font->line_height / 2;
}

uint16_t MakeRgb565(uint8_t r, uint8_t g, uint8_t b) {
    return static_cast<uint16_t>(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
}

bool ParseHexRgb(const char* text, uint32_t& out_rgb) {
    if (!text || text[0] != '#' || std::strlen(text) != 7)
        return false;
    uint32_t value = 0;
    for (int i = 1; i < 7; ++i) {
        const char ch = text[i];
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

uint16_t PaletteMidpointRgb565(avatar_background::Palette palette) {
    const uint8_t r = static_cast<uint8_t>(((palette.top >> 16) + (palette.bottom >> 16)) / 2);
    const uint8_t g =
        static_cast<uint8_t>((((palette.top >> 8) & 0xFF) + ((palette.bottom >> 8) & 0xFF)) / 2);
    const uint8_t b = static_cast<uint8_t>(((palette.top & 0xFF) + (palette.bottom & 0xFF)) / 2);
    return MakeRgb565(r, g, b);
}

void BlendRgb565Pixel(uint16_t* dst, uint8_t r, uint8_t g, uint8_t b, float alpha) {
    if (alpha <= 0.01f) {
        return;
    }
    if (alpha >= 0.99f) {
        *dst = MakeRgb565(r, g, b);
        return;
    }
    const uint16_t bg = *dst;
    const int bg_r = ((bg >> 11) & 0x1F) * 255 / 31;
    const int bg_g = ((bg >> 5) & 0x3F) * 255 / 63;
    const int bg_b = (bg & 0x1F) * 255 / 31;
    const int out_r = static_cast<int>(bg_r + (static_cast<int>(r) - bg_r) * alpha);
    const int out_g = static_cast<int>(bg_g + (static_cast<int>(g) - bg_g) * alpha);
    const int out_b = static_cast<int>(bg_b + (static_cast<int>(b) - bg_b) * alpha);
    *dst = MakeRgb565(static_cast<uint8_t>(std::clamp(out_r, 0, 255)),
                      static_cast<uint8_t>(std::clamp(out_g, 0, 255)),
                      static_cast<uint8_t>(std::clamp(out_b, 0, 255)));
}

struct RoleOption {
    const char* id;
    const char* name;
    const char* subtitle;
    bool available;
    uint16_t background;
    avatar_background::Palette gradient;
    const char* scene_file;
    const char* outfit_setting = nullptr;
    const char* default_outfit = nullptr;
};

std::vector<RoleOption> kRoleOptions = {
    {"dafeiyu", "大肥鱼", "鲸尾女仆", true, 0xd6fd, {0xecf4ff, 0xaabfdf},
     "dafeiyu_native.ems1", "dfy_look", "鲸尾女仆"},
    {"lingya", "铃芽", "铃兰少女", true, 0xe77b, {0xf2f8ee, 0xb9cdb5},
     "lingya_native.ems1", "ly_look", "铃兰庭院"},
    {"lili", "莉莉", "晨光少女", true, 0xffdd, {0xfff9ed, 0xe8cba8},
     "lili_native.ems1", "xm_look", "白衫牛仔裙"},
};

constexpr int kWardrobeThumbWidth = 88;
constexpr int kWardrobeThumbHeight = 96;
constexpr size_t kWardrobeThumbBytes = kWardrobeThumbWidth * kWardrobeThumbHeight * 2;
constexpr lv_area_t kWardrobeEntry{316, 12, 456, 60};
constexpr lv_area_t kHomeWardrobeButton{30, 14, 129, 50};
constexpr lv_area_t kHomeWardrobeHit{24, 8, 135, 57};
constexpr int kWardrobeListTop = 68;
constexpr int kWardrobeListBottom = 418;
constexpr int kWardrobeListPadTop = 4;
constexpr int kWardrobeCardWidth = 208;
constexpr int kWardrobeCardHeight = 129;
constexpr int kWardrobeCardGapX = 12;
constexpr int kWardrobeCardGapY = 7;
constexpr int kWardrobeRowStride = kWardrobeCardHeight + kWardrobeCardGapY;
constexpr int kWardrobeColX[2] = {26, 26 + kWardrobeCardWidth + kWardrobeCardGapX};
constexpr lv_area_t kWardrobeApply{250, 431, 454, 475};

bool Contains(const lv_area_t& area, int x, int y) {
    return x >= area.x1 && x <= area.x2 && y >= area.y1 && y <= area.y2;
}

bool SaveOutfit(const RoleOption& role, const char* outfit, const char* previous_outfit, bool change_role) {
    nvs_handle_t handle;
    auto result = nvs_open("avatar", NVS_READWRITE, &handle);
    if (result != ESP_OK)
        return false;
    result = nvs_set_str(handle, role.outfit_setting, outfit);
    if (result == ESP_OK) {
        if (change_role)
            result = nvs_set_str(handle, "role_id", role.id);
        if (result == ESP_OK)
            result = nvs_commit(handle);
        if (result != ESP_OK)
            (void)nvs_set_str(handle, role.outfit_setting, previous_outfit);
    }
    nvs_close(handle);
    return result == ESP_OK;
}

const char* CanonicalRoleId(const char* id) {
    // Older firmware stored this role ID in NVS and exposed it to callers.
    return std::strcmp(id, "xiaoman") == 0 ? "lili" : id;
}

const RoleOption* FindRole(const char* id) {
    if (id == nullptr) return nullptr;
    id = CanonicalRoleId(id);
    for (const auto& role : kRoleOptions) {
        if (std::strcmp(role.id, id) == 0) return &role;
    }
    return nullptr;
}

struct KbdKeySpec {
    const char* code;
    const char* label;
    float weight;
};

constexpr KbdKeySpec kKbdLowerRow0[] = {
    {"q", "q", 1.0f}, {"w", "w", 1.0f}, {"e", "e", 1.0f}, {"r", "r", 1.0f}, {"t", "t", 1.0f},
    {"y", "y", 1.0f}, {"u", "u", 1.0f}, {"i", "i", 1.0f}, {"o", "o", 1.0f}, {"p", "p", 1.0f},
};
constexpr KbdKeySpec kKbdLowerRow1[] = {
    {"a", "a", 1.0f}, {"s", "s", 1.0f}, {"d", "d", 1.0f}, {"f", "f", 1.0f}, {"g", "g", 1.0f},
    {"h", "h", 1.0f}, {"j", "j", 1.0f}, {"k", "k", 1.0f}, {"l", "l", 1.0f},
};
constexpr KbdKeySpec kKbdLowerRow2[] = {
    {"SHIFT", "大写", 1.5f}, {"z", "z", 1.0f}, {"x", "x", 1.0f}, {"c", "c", 1.0f}, {"v", "v", 1.0f},
    {"b", "b", 1.0f},      {"n", "n", 1.0f}, {"m", "m", 1.0f}, {"DEL", "退格", 1.5f},
};

constexpr KbdKeySpec kKbdUpperRow0[] = {
    {"Q", "Q", 1.0f}, {"W", "W", 1.0f}, {"E", "E", 1.0f}, {"R", "R", 1.0f}, {"T", "T", 1.0f},
    {"Y", "Y", 1.0f}, {"U", "U", 1.0f}, {"I", "I", 1.0f}, {"O", "O", 1.0f}, {"P", "P", 1.0f},
};
constexpr KbdKeySpec kKbdUpperRow1[] = {
    {"A", "A", 1.0f}, {"S", "S", 1.0f}, {"D", "D", 1.0f}, {"F", "F", 1.0f}, {"G", "G", 1.0f},
    {"H", "H", 1.0f}, {"J", "J", 1.0f}, {"K", "K", 1.0f}, {"L", "L", 1.0f},
};
constexpr KbdKeySpec kKbdUpperRow2[] = {
    {"SHIFT", "小写", 1.5f}, {"Z", "Z", 1.0f}, {"X", "X", 1.0f}, {"C", "C", 1.0f}, {"V", "V", 1.0f},
    {"B", "B", 1.0f},      {"N", "N", 1.0f}, {"M", "M", 1.0f}, {"DEL", "退格", 1.5f},
};

constexpr KbdKeySpec kKbdSymRow0[] = {
    {"1", "1", 1.0f}, {"2", "2", 1.0f}, {"3", "3", 1.0f}, {"4", "4", 1.0f}, {"5", "5", 1.0f},
    {"6", "6", 1.0f}, {"7", "7", 1.0f}, {"8", "8", 1.0f}, {"9", "9", 1.0f}, {"0", "0", 1.0f},
};
constexpr KbdKeySpec kKbdSymRow1[] = {
    {"!", "!", 1.0f}, {"@", "@", 1.0f}, {"#", "#", 1.0f}, {"$", "$", 1.0f}, {"%", "%", 1.0f},
    {"^", "^", 1.0f}, {"&", "&", 1.0f}, {"*", "*", 1.0f}, {"-", "-", 1.0f}, {"_", "_", 1.0f},
};
constexpr KbdKeySpec kKbdSymRow2[] = {
    {"ABC", "abc", 1.5f}, {".", ".", 1.0f}, {",", ",", 1.0f}, {"?", "?", 1.0f}, {"/", "/", 1.0f},
    {":", ":", 1.0f},     {";", ";", 1.0f}, {"+", "+", 1.0f}, {"DEL", "退格", 1.5f},
};

constexpr KbdKeySpec kKbdRow3Alpha[] = {
    {"SYM", "123#", 1.5f}, {"SPACE", "空格", 3.2f}, {"CONNECT", "连接", 1.8f},
};
constexpr KbdKeySpec kKbdRow3Sym[] = {
    {"ABC", "abc", 1.5f}, {"SPACE", "空格", 3.2f}, {"CONNECT", "连接", 1.8f},
};

struct KbdRowView {
    const KbdKeySpec* keys;
    size_t count;
};

KbdRowView GetKbdRow(uint8_t mode, int row) {
    if (mode == 0) {
        if (row == 0) return {kKbdLowerRow0, sizeof(kKbdLowerRow0) / sizeof(kKbdLowerRow0[0])};
        if (row == 1) return {kKbdLowerRow1, sizeof(kKbdLowerRow1) / sizeof(kKbdLowerRow1[0])};
        if (row == 2) return {kKbdLowerRow2, sizeof(kKbdLowerRow2) / sizeof(kKbdLowerRow2[0])};
        return {kKbdRow3Alpha, sizeof(kKbdRow3Alpha) / sizeof(kKbdRow3Alpha[0])};
    }
    if (mode == 1) {
        if (row == 0) return {kKbdUpperRow0, sizeof(kKbdUpperRow0) / sizeof(kKbdUpperRow0[0])};
        if (row == 1) return {kKbdUpperRow1, sizeof(kKbdUpperRow1) / sizeof(kKbdUpperRow1[0])};
        if (row == 2) return {kKbdUpperRow2, sizeof(kKbdUpperRow2) / sizeof(kKbdUpperRow2[0])};
        return {kKbdRow3Alpha, sizeof(kKbdRow3Alpha) / sizeof(kKbdRow3Alpha[0])};
    }
    if (row == 0) return {kKbdSymRow0, sizeof(kKbdSymRow0) / sizeof(kKbdSymRow0[0])};
    if (row == 1) return {kKbdSymRow1, sizeof(kKbdSymRow1) / sizeof(kKbdSymRow1[0])};
    if (row == 2) return {kKbdSymRow2, sizeof(kKbdSymRow2) / sizeof(kKbdSymRow2[0])};
    return {kKbdRow3Sym, sizeof(kKbdRow3Sym) / sizeof(kKbdRow3Sym[0])};
}

constexpr int kSettingsX1 = 26;
constexpr int kSettingsX2 = 454;
constexpr int kGearHitMinX = 394;
constexpr int kGearHitMaxY = 72;
constexpr int kGearCenterX = 432;
constexpr int kTopHudCenterY = 32;
constexpr int kGearRadius = 18;
constexpr int kSliderTrackX1 = 46;
constexpr int kSliderTrackX2 = 434;
constexpr int kSliderTrackOffsetY = 49;

struct SettingsRow {
    int top;
    int bottom;

    bool Contains(int y) const { return y >= top && y <= bottom; }
};

constexpr SettingsRow kVolumeRow{76, 145};
constexpr SettingsRow kBrightnessRow{153, 222};
constexpr SettingsRow kRolesRow{232, 288};
constexpr SettingsRow kWifiRow{297, 353};
constexpr SettingsRow kGuideRow{362, 418};
constexpr SettingsRow kGuideSectionRows[] = {
    {76, 156}, {162, 242}, {248, 310}, {316, 378}, {384, 446},
};
constexpr SettingsRow kGuideRolesRow = kGuideSectionRows[3];
constexpr SettingsRow kGuideWifiRow = kGuideSectionRows[4];

constexpr int kKbdLeftX = 16;
constexpr int kKbdRightX = 464;
constexpr int kKbdStartY = 134;
constexpr int kKbdRowH = 66;
constexpr int kKbdRowGap = 8;
constexpr int kKbdKeyGap = 4;

size_t AlignUp(size_t value, size_t alignment) {
    return (value + alignment - 1) & ~(alignment - 1);
}

bool ContainsAny(const char* haystack, const char* const* tokens, size_t count) {
    if (haystack == nullptr) return false;
    for (size_t i = 0; i < count; ++i) {
        if (std::strstr(haystack, tokens[i]) != nullptr) {
            return true;
        }
    }
    return false;
}

const char* MapEmotionToAction(const char* emotion, bool is_listening, bool keep_current) {
    if (emotion == nullptr || emotion[0] == '\0') {
        return keep_current ? nullptr : (is_listening ? "listen" : "idle");
    }
    if (std::strcmp(emotion, "gear") == 0 || std::strcmp(emotion, "wifi") == 0 ||
        std::strcmp(emotion, "robot_2") == 0 || std::strcmp(emotion, "link") == 0 ||
        std::strcmp(emotion, "download") == 0) {
        return keep_current ? nullptr : "wave";
    }
    if (std::strcmp(emotion, "triangle_exclamation") == 0 ||
        std::strcmp(emotion, "circle_xmark") == 0 ||
        std::strcmp(emotion, "wifi_slash") == 0) {
        return "sad";
    }
    if (std::strcmp(emotion, "neutral") == 0) {
        return is_listening ? "listen" : "idle";
    }
    if (std::strcmp(emotion, "happy") == 0 || std::strcmp(emotion, "laughing") == 0 ||
        std::strcmp(emotion, "cool") == 0 || std::strcmp(emotion, "relaxed") == 0 ||
        std::strcmp(emotion, "delicious") == 0) {
        return "groove";
    }
    if (std::strcmp(emotion, "funny") == 0 || std::strcmp(emotion, "silly") == 0) {
        return "hop";
    }
    if (std::strcmp(emotion, "loving") == 0 || std::strcmp(emotion, "kissy") == 0 ||
        std::strcmp(emotion, "embarrassed") == 0) {
        return "shy";
    }
    if (std::strcmp(emotion, "surprised") == 0 || std::strcmp(emotion, "shocked") == 0) {
        return "surprise";
    }
    if (std::strcmp(emotion, "thinking") == 0) {
        return "think";
    }
    if (std::strcmp(emotion, "sad") == 0 || std::strcmp(emotion, "crying") == 0) {
        return "sad";
    }
    if (std::strcmp(emotion, "angry") == 0) {
        return "angry";
    }
    if (std::strcmp(emotion, "sleepy") == 0) {
        return "sleepy";
    }
    if (std::strcmp(emotion, "confused") == 0) {
        return "shake";
    }
    if (std::strcmp(emotion, "winking") == 0) {
        return "wave";
    }
    if (std::strcmp(emotion, "confident") == 0) {
        return "nod";
    }
    return keep_current ? nullptr : (is_listening ? "listen" : "idle");
}

constexpr const char* kSharedAvatarActions[] = {
    "wave", "walk", "groove", "idle", "nod", "shake", "shy", "surprise",
    "bow", "hop", "listen", "think", "sad", "angry", "sleepy",
    "dance_steps", "dance_wave", "cheer_jump", "turn", "greet_sequence",
};

constexpr char kSleeveSalute[] = "sleeve_salute";
constexpr int kSleeveSaluteDurationMs = 6200;  // 4s of clip time at kMotionTimeScale.

const char* ResolveAvatarAction(const char* raw_action) {
    if (raw_action == nullptr || raw_action[0] == '\0') {
        return nullptr;
    }
    char normalized[32] = {};
    size_t len = 0;
    for (size_t i = 0; raw_action[i] != '\0' && len + 1 < sizeof(normalized); ++i) {
        const unsigned char ch = static_cast<unsigned char>(raw_action[i]);
        if (std::isspace(ch) || ch == '-') {
            continue;
        }
        normalized[len++] = static_cast<char>(std::tolower(ch));
    }
    normalized[len] = '\0';

    for (const char* id : kSharedAvatarActions) {
        if (std::strcmp(normalized, id) == 0) {
            return id;
        }
    }
    static constexpr const char* kLegacyActions[] = {"speak", "gesture", "look", "step", "sway", "inspect", kSleeveSalute};
    for (const char* id : kLegacyActions) {
        if (std::strcmp(normalized, id) == 0) {
            return id;
        }
    }

    // Friendly aliases in case an LLM uses slightly different phrasing
    if (std::strcmp(normalized, "dance") == 0 || std::strcmp(normalized, "dancing") == 0 ||
        std::strcmp(normalized, "happy") == 0 || std::strcmp(normalized, "cheer") == 0) {
        return "groove";
    }
    if (std::strcmp(normalized, "jump") == 0 || std::strcmp(normalized, "skip") == 0 ||
        std::strcmp(normalized, "bounce") == 0) {
        return "hop";
    }
    if (std::strcmp(normalized, "greet") == 0 || std::strcmp(normalized, "hello") == 0 ||
        std::strcmp(normalized, "hi") == 0 || std::strcmp(normalized, "bye") == 0) {
        return "wave";
    }
    if (std::strcmp(normalized, "blush") == 0 || std::strcmp(normalized, "love") == 0) {
        return "shy";
    }
    if (std::strcmp(normalized, "yes") == 0 || std::strcmp(normalized, "agree") == 0) {
        return "nod";
    }
    if (std::strcmp(normalized, "no") == 0 || std::strcmp(normalized, "disagree") == 0 ||
        std::strcmp(normalized, "refuse") == 0) {
        return "shake";
    }
    if (std::strcmp(normalized, "shock") == 0 || std::strcmp(normalized, "wow") == 0) {
        return "surprise";
    }
    if (std::strcmp(normalized, "sleep") == 0 || std::strcmp(normalized, "tired") == 0 ||
        std::strcmp(normalized, "yawn") == 0) {
        return "sleepy";
    }
    if (std::strcmp(normalized, "cry") == 0 || std::strcmp(normalized, "upset") == 0) {
        return "sad";
    }
    if (std::strcmp(normalized, "mad") == 0) {
        return "angry";
    }
    if (std::strcmp(normalized, "standby") == 0 || std::strcmp(normalized, "rest") == 0 ||
        std::strcmp(normalized, "stop") == 0 || std::strcmp(normalized, "reset") == 0) {
        return "idle";
    }
    return nullptr;
}

struct PartControlMapping {
    size_t slot_idx;
    const char* channel_id;
    float neg_scale;  // value when input == -1 (or min)
    float pos_scale;  // value when input == +1 (or max)
    float min_in;
    float max_in;
    bool is_raw;      // true if value is already in native channel units
};

bool ResolvePartControl(const char* raw_key, double raw_val, PartControlMapping* out, float* out_val) {
    if (raw_key == nullptr || raw_key[0] == '\0' || out == nullptr || out_val == nullptr ||
        !std::isfinite(raw_val)) {
        return false;
    }

    char k[32] = {};
    size_t len = 0;
    for (size_t i = 0; raw_key[i] != '\0' && len + 1 < sizeof(k); ++i) {
        const unsigned char ch = static_cast<unsigned char>(raw_key[i]);
        if (std::isspace(ch) || ch == '-') {
            continue;
        }
        k[len++] = static_cast<char>(std::tolower(ch));
    }
    k[len] = '\0';

    struct Entry {
        const char* alias;
        PartControlMapping map;
    };

    // Normalized user/LLM-friendly keys (-1..1 or 0..1) + raw dafeiyu.embin channel IDs
    static constexpr Entry kEntries[] = {
        // Arms (raise + swing + 2-bone IK target)
        {"raise_left",      {0,  "raise_l",     0.0f,   1.0f,  0.0f,  1.0f, false}},
        {"left_arm",        {0,  "raise_l",     0.0f,   1.0f,  0.0f,  1.0f, false}},
        {"raise_l",         {0,  "raise_l",     0.0f,   1.0f,  0.0f,  1.0f, true}},
        {"raise_right",     {1,  "raise_r",     0.0f,   1.0f,  0.0f,  1.0f, false}},
        {"right_arm",       {1,  "raise_r",     0.0f,   1.0f,  0.0f,  1.0f, false}},
        {"raise_r",         {1,  "raise_r",     0.0f,   1.0f,  0.0f,  1.0f, true}},
        {"swing_left",      {2,  "swing_l",    -1.0f,   1.0f, -1.0f,  1.0f, false}},
        {"swing_l",         {2,  "swing_l",    -1.0f,   1.0f, -1.0f,  1.0f, true}},
        {"swing_right",     {3,  "swing_r",    -1.0f,   1.0f, -1.0f,  1.0f, false}},
        {"swing_r",         {3,  "swing_r",    -1.0f,   1.0f, -1.0f,  1.0f, true}},
        {"arm_left_x",      {4,  "arm_l_x",   -40.0f,  40.0f, -1.0f,  1.0f, false}},
        {"arm_l_x",         {4,  "arm_l_x",   -40.0f,  40.0f,-40.0f, 40.0f, true}},
        {"arm_left_y",      {5,  "arm_l_y",   -40.0f,  40.0f, -1.0f,  1.0f, false}},
        {"arm_l_y",         {5,  "arm_l_y",   -40.0f,  40.0f,-40.0f, 40.0f, true}},
        {"arm_right_x",     {6,  "arm_r_x",   -40.0f,  40.0f, -1.0f,  1.0f, false}},
        {"arm_r_x",         {6,  "arm_r_x",   -40.0f,  40.0f,-40.0f, 40.0f, true}},
        {"arm_right_y",     {7,  "arm_r_y",   -40.0f,  40.0f, -1.0f,  1.0f, false}},
        {"arm_r_y",         {7,  "arm_r_y",   -40.0f,  40.0f,-40.0f, 40.0f, true}},

        // Legs / feet
        {"foot_left_lift",  {8,  "foot_l_y",   20.0f, -45.0f, -1.0f,  1.0f, false}},
        {"left_foot",       {8,  "foot_l_y",   20.0f, -45.0f, -1.0f,  1.0f, false}},
        {"foot_l_y",        {8,  "foot_l_y",  -45.0f,  20.0f,-45.0f, 20.0f, true}},
        {"foot_right_lift", {9,  "foot_r_y",   20.0f, -45.0f, -1.0f,  1.0f, false}},
        {"right_foot",      {9,  "foot_r_y",   20.0f, -45.0f, -1.0f,  1.0f, false}},
        {"foot_r_y",        {9,  "foot_r_y",  -45.0f,  20.0f,-45.0f, 20.0f, true}},
        {"foot_left_x",     {10, "foot_l_x",  -30.0f,  30.0f, -1.0f,  1.0f, false}},
        {"foot_l_x",        {10, "foot_l_x",  -30.0f,  30.0f,-30.0f, 30.0f, true}},
        {"foot_right_x",    {11, "foot_r_x",  -30.0f,  30.0f, -1.0f,  1.0f, false}},
        {"foot_r_x",        {11, "foot_r_x",  -30.0f,  30.0f,-30.0f, 30.0f, true}},

        // Head & torso
        {"head_yaw",        {12, "yaw",        -0.6f,   0.6f, -1.0f,  1.0f, false}},
        {"yaw",             {12, "yaw",        -0.6f,   0.6f, -0.6f,  0.6f, true}},
        {"head_roll",       {13, "roll",      -0.25f,  0.25f, -1.0f,  1.0f, false}},
        {"head_tilt",       {13, "roll",      -0.25f,  0.25f, -1.0f,  1.0f, false}},
        {"roll",            {13, "roll",      -0.25f,  0.25f,-0.25f, 0.25f, true}},
        {"head_nod",        {14, "head_y",    -13.0f,  20.0f, -1.0f,  1.0f, false}},
        {"head_pitch",      {14, "head_y",    -13.0f,  20.0f, -1.0f,  1.0f, false}},
        {"head_y",          {14, "head_y",    -13.0f,  20.0f,-13.0f, 20.0f, true}},
        {"head_x",          {15, "head_x",     -8.0f,   8.0f, -1.0f,  1.0f, false}},
        {"body_lean",       {16, "body_lean",  -0.2f,   0.2f, -1.0f,  1.0f, false}},
        {"body_x",          {17, "body_x",    -12.0f,  12.0f, -1.0f,  1.0f, false}},
        {"body_y",          {18, "body_y",    -34.0f,  16.0f, -1.0f,  1.0f, false}},
        {"squash",          {19, "squash",    -0.05f,  0.12f, -1.0f,  1.0f, false}},

        // Eyes, gaze, mouth, blush
        {"gaze_x",          {20, "gaze_x",     -1.0f,   1.0f, -1.0f,  1.0f, true}},
        {"gaze_y",          {21, "gaze_y",     -1.0f,   1.0f, -1.0f,  1.0f, true}},
        {"eye_open",        {22, "eye_open",    0.0f,   1.1f,  0.0f,  1.1f, true}},
        {"eye_smile",       {23, "eye_smile",   0.0f,   1.0f,  0.0f,  1.0f, true}},
        {"wink_right",      {24, "wink_r",      0.0f,   1.0f,  0.0f,  1.0f, true}},
        {"wink",            {24, "wink_r",      0.0f,   1.0f,  0.0f,  1.0f, true}},
        {"wink_r",          {24, "wink_r",      0.0f,   1.0f,  0.0f,  1.0f, true}},
        {"mouth_smile",     {25, "mouth_smile",-0.4f,   1.0f, -1.0f,  1.0f, false}},
        {"mouth_open",      {26, "mouth_open",  0.0f,   1.0f,  0.0f,  1.0f, true}},
        {"blush",           {27, "blush",       0.0f,   1.0f,  0.0f,  1.0f, true}},
    };

    for (const auto& entry : kEntries) {
        if (std::strcmp(k, entry.alias) == 0) {
            *out = entry.map;
            const float v = std::clamp(static_cast<float>(raw_val), entry.map.min_in, entry.map.max_in);
            if (entry.map.is_raw) {
                *out_val = v;
            } else if (entry.map.min_in >= 0.0f) {
                const float t = (v - entry.map.min_in) / (entry.map.max_in - entry.map.min_in);
                *out_val = entry.map.neg_scale + (entry.map.pos_scale - entry.map.neg_scale) * t;
            } else {
                *out_val = (v >= 0.0f) ? (v * entry.map.pos_scale) : ((-v) * entry.map.neg_scale);
            }
            return true;
        }
    }
    return false;
}

uint32_t LvglTickMs() {
    return static_cast<uint32_t>(esp_timer_get_time() / 1000);
}

void DummyLvglFlushCb(lv_display_t* disp, const lv_area_t* area, uint8_t* px_map) {
    (void)area;
    (void)px_map;
    lv_display_flush_ready(disp);
}

}  // namespace

EmoteMotionDisplay::EmoteMotionDisplay(esp_lcd_panel_io_handle_t panel_io,
                                       esp_lcd_panel_handle_t panel,
                                       int width, int height)
    : panel_io_(panel_io), panel_(panel) {
    width_ = width;
    height_ = height;
    io_mutex_ = xSemaphoreCreateRecursiveMutex();
    fb_mutex_ = xSemaphoreCreateMutex();
    font_mutex_ = xSemaphoreCreateMutex();
    dynamic_glyph_cache_ = std::make_unique<DynamicGlyphCache>();
}

EmoteMotionDisplay::~EmoteMotionDisplay() {
#if MOTION_RIG_DAFEIYU_TURN_TEST
    esp_iris_rpc_unregister(kIrisPlaybackTestService, kIrisTurnTestMethod);
#endif
#if MOTION_RIG_IRIS_TOUCH_TEST
    if (iris_pointer_queue_ != nullptr) {
        esp_iris_rpc_unregister(ESP_IRIS_POINTER_SERVICE_ID, ESP_IRIS_POINTER_METHOD_ID);
        esp_iris_rpc_unregister(kIrisPlaybackTestService, kIrisPlaybackTestMethod);
    }
#endif
    stop_requested_.store(true);
    if (render_task_ != nullptr) {
        while (eTaskGetState(render_task_) != eSuspended) {
            vTaskDelay(std::max<TickType_t>(1, pdMS_TO_TICKS(10)));
        }
        vTaskDeleteWithCaps(render_task_);
        render_task_ = nullptr;
    }
#if CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM
    if (wardrobe_task_) {
        xTaskNotifyGive(wardrobe_task_);
        while (eTaskGetState(wardrobe_task_) != eSuspended) {
            vTaskDelay(std::max<TickType_t>(1, pdMS_TO_TICKS(10)));
        }
        vTaskDeleteWithCaps(wardrobe_task_);
        wardrobe_task_ = nullptr;
    }
#endif
#if MOTION_RIG_IRIS_TOUCH_TEST
    if (iris_pointer_queue_ != nullptr) {
        vQueueDelete(iris_pointer_queue_);
    }
#endif
    if (presenter_ != nullptr) {
        (void)esp_display_presenter_quiesce(presenter_, 1000);
        (void)esp_display_presenter_delete(presenter_);
        presenter_ = nullptr;
    }
    if (iris_screen_registered_) {
        esp_iris_screen_unregister(this);
        iris_screen_registered_ = false;
    }
    if (home_wardrobe_pixels_) {
        lv_image_cache_drop(&home_wardrobe_image_);
    }
    ReleaseWardrobeThumbnails();
    if (hud_canvas_ != nullptr) {
        lv_obj_delete(hud_canvas_);
        hud_canvas_ = nullptr;
    }
    if (lv_disp_ != nullptr) {
        lv_display_delete(lv_disp_);
        lv_disp_ = nullptr;
    }
    if (lv_dummy_buf_ != nullptr) {
        heap_caps_free(lv_dummy_buf_);
        lv_dummy_buf_ = nullptr;
    }
    text_font_.reset();
    dynamic_glyph_cache_.reset();
    ems1_avatar_.reset();
    if (capture_fb_ != nullptr) {
        heap_caps_free(capture_fb_);
        capture_fb_ = nullptr;
    }
    heap_caps_free(background_tiles_);
    heap_caps_free(presented_fb_);
    if (pingpong_ready_) {
        ESP_ERROR_CHECK(PingPongQuiesce(1000) ? ESP_OK : ESP_ERR_TIMEOUT);
        if (panel_io_ != nullptr) {
            const esp_lcd_panel_io_callbacks_t empty_cbs = {};
            ESP_ERROR_CHECK(esp_lcd_panel_io_register_event_callbacks(panel_io_, &empty_cbs, nullptr));
        }
        for (uint16_t*& fb : pingpong_fb_) {
            if (fb != nullptr) {
                heap_caps_free(fb);
                fb = nullptr;
            }
        }
        render_fb_ = nullptr;
        pingpong_ready_ = false;
    } else if (render_fb_ != nullptr) {
        heap_caps_free(render_fb_);
        render_fb_ = nullptr;
    }
    if (pingpong_dma_sem_ != nullptr) {
        vSemaphoreDelete(pingpong_dma_sem_);
        pingpong_dma_sem_ = nullptr;
    }
    if (font_mutex_ != nullptr) {
        vSemaphoreDelete(font_mutex_);
        font_mutex_ = nullptr;
    }
    if (fb_mutex_ != nullptr) {
        vSemaphoreDelete(fb_mutex_);
        fb_mutex_ = nullptr;
    }
    if (io_mutex_ != nullptr) {
        vSemaphoreDelete(io_mutex_);
        io_mutex_ = nullptr;
    }
}

bool IRAM_ATTR EmoteMotionDisplay::OnPingPongTransDone(esp_lcd_panel_io_handle_t panel_io,
                                                     esp_lcd_panel_io_event_data_t* edata,
                                                     void* user_ctx) {
    (void)panel_io;
    (void)edata;
    auto* self = static_cast<EmoteMotionDisplay*>(user_ctx);
    BaseType_t need_yield = pdFALSE;
    if (self != nullptr) {
        const uint64_t done_id = self->pingpong_inflight_id_.load(std::memory_order_acquire);
        if (done_id != 0) {
            self->pingpong_completed_id_.store(done_id, std::memory_order_release);
#if MOTION_RIG_S31_BENCH
            avatar_bench::completions[done_id % avatar_bench::slots] = {
                done_id, static_cast<uint32_t>(esp_timer_get_time())};
#endif
        }
        if (self->pingpong_dma_sem_ != nullptr) {
            xSemaphoreGiveFromISR(self->pingpong_dma_sem_, &need_yield);
        }
    }
    return need_yield == pdTRUE;
}

bool EmoteMotionDisplay::PingPongQuiesce(uint32_t timeout_ms) {
    if (!pingpong_ready_ || pingpong_dma_sem_ == nullptr) {
        return true;
    }
    while (pingpong_quiesced_id_ < pingpong_submitted_id_) {
        if (xSemaphoreTake(pingpong_dma_sem_, pdMS_TO_TICKS(timeout_ms)) != pdTRUE) {
            return false;
        }
        ++pingpong_quiesced_id_;
    }
    return true;
}

esp_err_t EmoteMotionDisplay::IrisScreenBegin(const esp_iris_media_desc_t* requested,
                                              esp_iris_media_desc_t* actual,
                                              uint32_t* total_size, void* user_ctx) {
    (void)requested;
    auto* self = static_cast<EmoteMotionDisplay*>(user_ctx);
    if (self == nullptr || actual == nullptr || total_size == nullptr ||
        self->render_fb_ == nullptr || self->fb_mutex_ == nullptr) {
        return ESP_ERR_INVALID_STATE;
    }
    if (self->capture_fb_ != nullptr) {
        return ESP_ERR_INVALID_STATE;
    }

    const size_t raw_bytes =
        static_cast<size_t>(self->width_) * static_cast<size_t>(self->height_) * sizeof(uint16_t);
    auto* buf = static_cast<uint16_t*>(heap_caps_malloc(raw_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (buf == nullptr) {
        return ESP_ERR_NO_MEM;
    }

    if (xSemaphoreTake(self->fb_mutex_, pdMS_TO_TICKS(100)) != pdTRUE) {
        heap_caps_free(buf);
        return ESP_ERR_TIMEOUT;
    }
    if (self->render_fb_swapped_) {
        avatar_frame::SwapRgb565(buf, self->render_fb_,
                                 static_cast<size_t>(self->width_) * static_cast<size_t>(self->height_));
    } else {
        std::memcpy(buf, self->render_fb_, raw_bytes);
    }
    xSemaphoreGive(self->fb_mutex_);

    self->capture_fb_ = buf;
    *actual = esp_iris_media_desc_t{
        .x = 0,
        .y = 0,
        .width = static_cast<uint16_t>(self->width_),
        .height = static_cast<uint16_t>(self->height_),
        .stride = static_cast<uint32_t>(self->width_) * sizeof(uint16_t),
        .format = ESP_IRIS_PIXEL_FORMAT_RGB565,
        .quality = 0,
    };
    *total_size = static_cast<uint32_t>(raw_bytes);
    return ESP_OK;
}

esp_err_t EmoteMotionDisplay::IrisScreenRead(uint32_t offset, uint8_t* out, size_t capacity,
                                             size_t* out_size, void* user_ctx) {
    auto* self = static_cast<EmoteMotionDisplay*>(user_ctx);
    if (self == nullptr || self->capture_fb_ == nullptr || out == nullptr || out_size == nullptr ||
        capacity == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    const size_t raw_bytes =
        static_cast<size_t>(self->width_) * static_cast<size_t>(self->height_) * sizeof(uint16_t);
    if (offset >= raw_bytes) {
        *out_size = 0;
        return ESP_OK;
    }
    const size_t remain = raw_bytes - static_cast<size_t>(offset);
    const size_t chunk = std::min(remain, capacity);
    std::memcpy(out, reinterpret_cast<const uint8_t*>(self->capture_fb_) + offset, chunk);
    *out_size = chunk;
    return ESP_OK;
}

void EmoteMotionDisplay::IrisScreenEnd(void* user_ctx) {
    auto* self = static_cast<EmoteMotionDisplay*>(user_ctx);
    if (self != nullptr && self->capture_fb_ != nullptr) {
        heap_caps_free(self->capture_fb_);
        self->capture_fb_ = nullptr;
    }
}

bool EmoteMotionDisplay::Lock(int timeout_ms) {
    if (io_mutex_ == nullptr) {
        return true;
    }
    const TickType_t ticks = (timeout_ms <= 0) ? portMAX_DELAY : pdMS_TO_TICKS(timeout_ms);
    return xSemaphoreTakeRecursive(io_mutex_, ticks) == pdTRUE;
}

void EmoteMotionDisplay::Unlock() {
    if (io_mutex_ != nullptr) {
        xSemaphoreGiveRecursive(io_mutex_);
    }
}

void EmoteMotionDisplay::LoadRoleAppearance(const char* role_id) {
    const auto* role = FindRole(role_id);
    if (!role) return;
    const auto& wardrobe = WardrobeFor(role_id);
    const unsigned idx = wardrobe.selected.load();
    const avatar_background::Palette pal =
        idx < wardrobe.outfits.size() ? wardrobe.outfits[idx].gradient : role->gradient;
    background_color_ = idx < wardrobe.outfits.size() ? wardrobe.outfits[idx].background : role->background;
    if (background_tiles_ != nullptr) {
        avatar_background::Generate(background_tiles_, avatar_background::kTileWidth, height_, pal);
    }
    turn_yaw_ = 0.0f;
    walk_start_us_ = 0;
    walk_has_overrides_ = false;
    ResetWalkFollowState(esp_timer_get_time());
    side_walk_ready_atomic_.store(ems1_avatar_ && ems1_avatar_->has_side_walk());
    SyncReportedRole(role_id);
}

void EmoteMotionDisplay::DrawAvatarBackground() {
    const size_t pixels = static_cast<size_t>(width_) * height_;
    bool use_gradient = background_tiles_ != nullptr;
#if MOTION_RIG_DAFEIYU_TURN_TEST
    use_gradient = use_gradient && !solid_background_for_test_;
#endif
    if (use_gradient) {
        avatar_frame::DrawTiledBackground(render_fb_, background_tiles_, width_, height_);
    } else {
        std::fill_n(render_fb_, pixels, background_color_);
    }
}

void EmoteMotionDisplay::SetupUI() {
    constexpr uint32_t kInternalDmaCaps = MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA;
    const size_t internal_before = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    const size_t dma_before = heap_caps_get_free_size(kInternalDmaCaps);
    const size_t psram_before = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    if (setup_ui_called_) {
        return;
    }
    Display::SetupUI();

    LoadWardrobeCatalog();

    {
        Settings avatar_settings("avatar", false);
        const std::string saved_role = avatar_settings.GetString("role_id", "dafeiyu");
        for (const auto& role : kRoleOptions) {
            if (role.outfit_setting)
                WardrobeFor(role.id).selected.store(FindOutfit(
                    role.id, avatar_settings.GetString(role.outfit_setting, "00")));
        }
        active_role_id_ = "dafeiyu";
        for (const auto& role : kRoleOptions) {
            if (role.available && std::strcmp(CanonicalRoleId(saved_role.c_str()), role.id) == 0) {
                active_role_id_ = role.id;
                break;
            }
        }
    }

    default_view_cx_ = static_cast<float>(width_) * 0.5f;
    default_view_cy_ = static_cast<float>(height_) * 0.525f;
    view_scale_ = target_view_scale_ = kDefaultViewScale;
    view_cx_ = default_view_cx_;
    walk_target_cx_ = default_view_cx_;
    walk_last_activity_us_ = esp_timer_get_time();
    view_cy_ = ViewCenterYForScale(view_scale_);

    ems1_avatar_ = std::make_unique<Ems1Avatar>();
    auto& selected = WardrobeFor(active_role_id_).selected;
    if (!ApplyOutfit(active_role_id_.c_str(), selected.load(), false)) {
        selected.store(0);
        if (!ApplyOutfit(active_role_id_.c_str(), 0, false)) {
            ESP_LOGE(TAG, "Failed to open EMS1 avatar '%s'", active_role_id_.c_str());
            return;
        }
    }

    fb_bytes_ = AlignUp(static_cast<size_t>(width_) * static_cast<size_t>(height_) * sizeof(uint16_t),
                        kFrameAlignment);
#if MOTION_RIG_PINGPONG_FB
    constexpr uint32_t kPingPongCaps =
        MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA | MALLOC_CAP_8BIT | MALLOC_CAP_CACHE_ALIGNED;
    pingpong_fb_[0] = static_cast<uint16_t*>(heap_caps_aligned_alloc(64, fb_bytes_, kPingPongCaps));
    pingpong_fb_[1] = static_cast<uint16_t*>(heap_caps_aligned_alloc(64, fb_bytes_, kPingPongCaps));
    render_fb_ = pingpong_fb_[0];
    if (pingpong_fb_[0] == nullptr || pingpong_fb_[1] == nullptr) {
        ESP_LOGE(TAG, "Failed to allocate 2x %u-byte ping-pong PSRAM framebuffers",
                 static_cast<unsigned>(fb_bytes_));
        return;
    }
#else
    render_fb_ = static_cast<uint16_t*>(
        heap_caps_aligned_alloc(kFrameAlignment, fb_bytes_, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (render_fb_ == nullptr) {
        ESP_LOGE(TAG, "Failed to allocate %u-byte PSRAM framebuffers",
                 static_cast<unsigned>(fb_bytes_));
        return;
    }
#endif
#if MOTION_RIG_DIRTY_ROWS && !MOTION_RIG_PINGPONG_FB
    presented_fb_ =
        static_cast<uint16_t*>(heap_caps_malloc(fb_bytes_, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!presented_fb_)
        ESP_LOGW(TAG, "No framebuffer history; using full submissions");
#endif
    // One 64-byte stamp per row reproduces the blue-noise gradient across the panel.
    const size_t background_bytes = static_cast<size_t>(height_) * avatar_background::kTileWidth *
                                    sizeof(uint16_t);
    background_tiles_ = static_cast<uint16_t*>(heap_caps_aligned_alloc(
        kFrameAlignment, background_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (background_tiles_ == nullptr) {
        ESP_LOGW(TAG, "Gradient cache allocation failed, using role's solid color");
    }
    LoadRoleAppearance(active_role_id_.c_str());
    DrawAvatarBackground();

    // Initialize LVGL & bind a canvas directly onto render_fb_ so Chinese/UTF-8 text
    // uses Noto Sans CJK (LvglCBinFont from assets + DynamicGlyphCache fallback).
    if (!lv_is_initialized()) {
        lv_init();
    }
    lv_tick_set_cb(LvglTickMs);

    const size_t dummy_bytes = static_cast<size_t>(width_) * sizeof(uint16_t);
    lv_dummy_buf_ = static_cast<uint16_t*>(
        heap_caps_malloc(dummy_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    lv_disp_ = lv_display_create(width_, height_);
    if (lv_disp_ != nullptr && lv_dummy_buf_ != nullptr) {
        lv_display_set_color_format(lv_disp_, LV_COLOR_FORMAT_RGB565);
        lv_display_set_buffers(lv_disp_, lv_dummy_buf_, nullptr,
                               static_cast<uint32_t>(dummy_bytes), LV_DISPLAY_RENDER_MODE_PARTIAL);
        lv_display_set_flush_cb(lv_disp_, DummyLvglFlushCb);
        lv_display_enable_invalidation(lv_disp_, false);

        hud_canvas_ = lv_canvas_create(lv_screen_active());
        if (hud_canvas_ != nullptr) {
            lv_canvas_set_buffer(hud_canvas_, render_fb_, width_, height_, LV_COLOR_FORMAT_RGB565);
        }
    }
    text_font_ = std::make_shared<LvglBuiltInFont>(&BUILTIN_TEXT_FONT);

    RefreshSettingsFromSystem();
    UpdateStatusBar(true);

    const esp_iris_screen_backend_t screen_backend = {
        .begin = IrisScreenBegin,
        .read = IrisScreenRead,
        .end = IrisScreenEnd,
        .user_ctx = this,
    };
    if (esp_iris_screen_register(&screen_backend) == ESP_OK) {
        iris_screen_registered_ = true;
        ESP_LOGI(TAG, "Registered 480x480 RGB565 ESP-Iris screen capture backend");
    }

    if (panel_io_ != nullptr && panel_ != nullptr) {
#if MOTION_RIG_PINGPONG_FB
        pingpong_dma_sem_ = xSemaphoreCreateBinary();
        const esp_lcd_panel_io_callbacks_t cbs = {
            .on_color_trans_done = OnPingPongTransDone,
        };
        const esp_err_t cb_err = esp_lcd_panel_io_register_event_callbacks(panel_io_, &cbs, this);
        if (pingpong_dma_sem_ == nullptr || cb_err != ESP_OK) {
            ESP_LOGE(TAG, "Failed to initialize ping-pong DMA callbacks: %s",
                     esp_err_to_name(cb_err));
            return;
        }
        pingpong_ready_ = true;
        ESP_LOGI(TAG, "Ping-pong 2x whole-screen PSRAM FB ready (%u B x 2, te_sync=0)",
                 static_cast<unsigned>(fb_bytes_));
#else
        esp_display_presenter_config_t present_config = {};
        present_config.width = static_cast<uint16_t>(width_);
        present_config.height = static_cast<uint16_t>(height_);
        present_config.pixel_format = ESP_DISPLAY_PRESENT_PIXEL_FORMAT_RGB565;
        present_config.max_damage_areas = 1;
        present_config.transfer_timeout_ms = 1000;
        present_config.pipeline_acquire_timeout_ms = 1000;
        present_config.target.hw.panel = panel_;
        present_config.target.hw.io = panel_io_;
        present_config.target.hw.panel_type = ESP_DISPLAY_PRESENT_PANEL_IO;
        present_config.target.hw.input_pixel_format = ESP_DISPLAY_PRESENT_PIXEL_FORMAT_RGB565;
        present_config.target.hw.rotation = ESP_DISPLAY_PRESENT_ROTATE_0;
        present_config.target.hw.swap_bytes = true;
#if defined(MOTION_RIG_TE_SYNC) && !MOTION_RIG_TE_SYNC
        const bool use_te_sync = false;
#else
        const bool use_te_sync = (te_gpio_ >= 0);
#endif
        present_config.target.hw.te_enabled = use_te_sync;
        if (use_te_sync) {
            present_config.target.hw.te_sync.gpio_num = te_gpio_;
            present_config.target.hw.te_sync.bus_freq_hz = te_bus_freq_hz_;
            present_config.target.hw.te_sync.data_lines = te_data_lines_;
        } else {
            present_config.target.hw.te_sync.gpio_num = -1;
        }
        present_config.target.fb.mode = ESP_DISPLAY_PRESENT_MODE_AUTO;
        present_config.target.drawbuf.lines = kDrawBufferLines;
        present_config.target.drawbuf.buffers = 2;
        present_config.target.drawbuf.in_psram = true;
        present_config.target.drawbuf.te_compose_buffers = 2;

        const esp_err_t err = esp_display_presenter_create(&present_config, &presenter_);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Failed to create esp_display_present presenter: %s",
                     esp_err_to_name(err));
            return;
        }
        ESP_LOGI(TAG,
                 "esp_display_present ready (te_enabled=%u, te_gpio=%d, pclk=%lu Hz, compose_buffers=%u)",
                 static_cast<unsigned>(use_te_sync),
                 use_te_sync ? te_gpio_ : -1,
                 static_cast<unsigned long>(te_bus_freq_hz_),
                 static_cast<unsigned>(present_config.target.drawbuf.te_compose_buffers));
#endif
    }

#if MOTION_RIG_IRIS_TOUCH_TEST
    iris_pointer_queue_ = xQueueCreate(8, sizeof(IrisPointerSample));
    if (iris_pointer_queue_ != nullptr &&
        esp_iris_rpc_register(ESP_IRIS_POINTER_SERVICE_ID, ESP_IRIS_POINTER_METHOD_ID,
                             IrisPointerRpc, this) != ESP_OK) {
        vQueueDelete(iris_pointer_queue_);
        iris_pointer_queue_ = nullptr;
    }
    if (iris_pointer_queue_ != nullptr) {
        ESP_ERROR_CHECK_WITHOUT_ABORT(
            esp_iris_rpc_register(kIrisPlaybackTestService, kIrisPlaybackTestMethod,
                                 IrisPlaybackTestRpc, nullptr));
    }
#endif
    const BaseType_t core_id = (CONFIG_FREERTOS_NUMBER_OF_CORES > 1) ? 1 : 0;
    BaseType_t created = pdFAIL;
#if CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM
    if (xTaskCreateWithCaps(WardrobeTaskEntry, "avatar_wardrobe", 6144, this, 2, &wardrobe_task_,
                            MALLOC_CAP_SPIRAM) != pdPASS) {
        ESP_LOGW(TAG, "Could not start Lili wardrobe loader");
    }
    created = xTaskCreatePinnedToCoreWithCaps(RenderTaskEntry, "avatar_render", kRenderStackBytes,
                                             this, 3, &render_task_, core_id, MALLOC_CAP_SPIRAM);
#endif
    if (created == pdPASS) {
        ESP_LOGI(TAG, "avatar_render stack: %u B in PSRAM", static_cast<unsigned>(kRenderStackBytes));
    } else {
        ESP_LOGW(TAG, "Using internal RAM for avatar_render stack");
        created = xTaskCreatePinnedToCoreWithCaps(RenderTaskEntry, "avatar_render", kRenderStackBytes,
                                                 this, 3, &render_task_, core_id,
                                                 MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }
    if (created != pdPASS) {
        ESP_LOGE(TAG, "Failed to create avatar_render task");
    } else {
#if MOTION_RIG_DAFEIYU_TURN_TEST
        ESP_ERROR_CHECK_WITHOUT_ABORT(
            esp_iris_rpc_register(kIrisPlaybackTestService, kIrisTurnTestMethod,
                                 IrisTurnTestRpc, this));
#endif
#if MOTION_RIG_IRIS_TOUCH_TEST
        ESP_LOGI(TAG, "Iris test pointer: %s", iris_pointer_queue_ ? "ready" : "unavailable");
#endif
        ESP_LOGI(TAG, "Avatar emote_motion display ready (%dx%d, role=%s, lvgl=%d)",
                 width_, height_, active_role_id_.c_str(),
                 lv_is_initialized() ? 1 : 0);
        ESP_LOGI(TAG,
                 "Display setup heap free (B): internal %zu -> %zu, DMA %zu -> %zu (largest %zu), PSRAM %zu -> %zu",
                 internal_before, heap_caps_get_free_size(MALLOC_CAP_INTERNAL), dma_before,
                 heap_caps_get_free_size(kInternalDmaCaps),
                 heap_caps_get_largest_free_block(kInternalDmaCaps), psram_before,
                 heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    }
}

bool EmoteMotionDisplay::SetTextFont(std::shared_ptr<LvglFont> text_font) {
    if (text_font == nullptr || text_font->font() == nullptr || font_mutex_ == nullptr) {
        return false;
    }
    if (xSemaphoreTake(font_mutex_, pdMS_TO_TICKS(500)) != pdTRUE) {
        return false;
    }
    auto prev = text_font_;
    text_font_ = std::move(text_font);
    home_wardrobe_dirty_ = true;
    if (dynamic_glyph_cache_ != nullptr) {
        auto* fallback = dynamic_glyph_cache_->EnsureFont(text_font_->font(),
                                                          TEXT_FONT_BPP);
        if (fallback != nullptr) {
            text_font_->SetFallback(fallback);
        }
    }
    xSemaphoreGive(font_mutex_);
    prev.reset();
    ESP_LOGI(TAG, "Applied LVGL text font (line_height=%d)",
             static_cast<int>(text_font_->font()->line_height));
    return true;
}

bool EmoteMotionDisplay::AddTextGlyphs(const std::vector<TextGlyph>& glyphs, uint8_t bpp) {
    if (dynamic_glyph_cache_ == nullptr || font_mutex_ == nullptr) {
        return false;
    }
    if (glyphs.empty()) {
        if (!TextGlyphStorageUsesPsram()) {
            ClearTextGlyphs();
        }
        return false;
    }
    if (bpp != 1 && bpp != 4) {
        return false;
    }
    if (xSemaphoreTake(font_mutex_, pdMS_TO_TICKS(500)) != pdTRUE) {
        return false;
    }
    bool ok = false;
    if (text_font_ != nullptr && text_font_->font() != nullptr) {
        auto* fallback = dynamic_glyph_cache_->EnsureFont(text_font_->font(), bpp);
        if (fallback != nullptr) {
            text_font_->SetFallback(fallback);
            ok = dynamic_glyph_cache_->AddGlyphs(glyphs);
            home_wardrobe_dirty_ |= ok;
        }
    }
    xSemaphoreGive(font_mutex_);
    return ok;
}

void EmoteMotionDisplay::ClearTextGlyphs() {
    if (dynamic_glyph_cache_ == nullptr || font_mutex_ == nullptr) {
        return;
    }
    if (xSemaphoreTake(font_mutex_, pdMS_TO_TICKS(500)) == pdTRUE) {
        dynamic_glyph_cache_->Clear();
        home_wardrobe_dirty_ = true;
        xSemaphoreGive(font_mutex_);
    }
}

bool EmoteMotionDisplay::SnapshotToJpeg(std::string& jpeg_data, int quality) {
    if (render_fb_ == nullptr || width_ <= 0 || height_ <= 0) {
        return false;
    }
    const size_t raw_bytes =
        static_cast<size_t>(width_) * static_cast<size_t>(height_) * sizeof(uint16_t);
    auto* tmp = static_cast<uint16_t*>(
        heap_caps_malloc(raw_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (tmp == nullptr) {
        return false;
    }
    if (fb_mutex_ == nullptr || xSemaphoreTake(fb_mutex_, pdMS_TO_TICKS(100)) != pdTRUE) {
        heap_caps_free(tmp);
        return false;
    }
    if (render_fb_swapped_) {
        std::memcpy(tmp, render_fb_, raw_bytes);
    } else {
        avatar_frame::SwapRgb565(tmp, render_fb_, static_cast<size_t>(width_) * static_cast<size_t>(height_));
    }
    xSemaphoreGive(fb_mutex_);

    jpeg_data.clear();
    const bool ret = image_to_jpeg_cb(
        reinterpret_cast<uint8_t*>(tmp), raw_bytes, width_, height_,
        V4L2_PIX_FMT_RGB565, quality,
        [](void* arg, size_t index, const void* data, size_t len) -> size_t {
            (void)index;
            auto* out = static_cast<std::string*>(arg);
            if (data != nullptr && len > 0) {
                out->append(static_cast<const char*>(data), len);
            }
            return len;
        },
        &jpeg_data);
    heap_caps_free(tmp);
    return ret;
}

void EmoteMotionDisplay::RequestAction(const char* action_id, uint32_t fade_ms) {
    if (action_id == nullptr || action_id[0] == '\0') {
        return;
    }
    portENTER_CRITICAL(&state_mux_);
    CopyUtf8Trunc(target_action_, sizeof(target_action_), action_id);
    target_fade_ms_ = fade_ms;
    ++action_seq_;
    portEXIT_CRITICAL(&state_mux_);
}

bool EmoteMotionDisplay::PerformAction(const char* action_id, int duration_ms, uint32_t fade_ms,
                                       const char** accepted_action) {
    const bool greeting_alias = action_id != nullptr &&
        (std::strcmp(action_id, "combo") == 0 || std::strcmp(action_id, "招呼组合") == 0);
    const char* resolved = greeting_alias ? "greet_sequence" : ResolveAvatarAction(action_id);
    if (resolved == nullptr) {
        return false;
    }
    if (std::strcmp(resolved, kSleeveSalute) == 0) {
        if (!sleeve_salute_ready_.load() || role_switching_.load()) return false;
        if (duration_ms <= 0) duration_ms = kSleeveSaluteDurationMs;
    }
    if (accepted_action != nullptr) {
        *accepted_action = resolved;
    }
    if (std::strcmp(resolved, "greet_sequence") == 0) {
        return QueueAvatarGreeting();
    }
    if (std::strcmp(resolved, "turn") == 0) {
        return QueueAvatarSequence(static_cast<uint16_t>(AvatarSequenceAction::Turn) + 1);
    }
    if (!QueueTimedAvatarAction(resolved, duration_ms, fade_ms, AvatarActionSource::Mcp)) {
        // The explicit voice command is already playing locally.
        return true;
    }
    ESP_LOGI(TAG, "MCP PerformAction: %s (resolved=%s, duration_ms=%d)",
             action_id ? action_id : "(null)", resolved, duration_ms);
    return true;
}

std::string EmoteMotionDisplay::GetSupportedActionsJson() {
    std::string actions = "[";
    for (const char* action : kSharedAvatarActions) {
        if (actions.size() > 1) actions += ',';
        actions += '"';
        actions += action;
        actions += '"';
    }
    actions += ']';
    return actions;
}

bool EmoteMotionDisplay::QueueTimedAvatarAction(const char* action_id, int duration_ms,
                                                uint32_t fade_ms, AvatarActionSource source) {
    const int64_t now_us = esp_timer_get_time();
    portENTER_CRITICAL(&state_mux_);
    if (source == AvatarActionSource::Mcp &&
        (voice_combo_active_.load() || now_us < voice_action_lock_until_us_)) {
        portEXIT_CRITICAL(&state_mux_);
        return false;
    }
    voice_action_lock_until_us_ =
        source == AvatarActionSource::Voice ? now_us + static_cast<int64_t>(duration_ms) * 1000 : 0;
    CopyUtf8Trunc(target_action_, sizeof(target_action_), action_id);
    target_fade_ms_ = fade_ms;
    front_action_seq_ = ++action_seq_;
    part_clear_all_pending_ = true;
    part_clear_fade_ms_ = fade_ms;
    part_override_persistent_ = false;
    part_override_expire_us_ = 0;
    if (std::strcmp(action_id, "idle") == 0) {
        mcp_action_persistent_ = false;
        mcp_action_lock_until_us_ = 0;
    } else if (duration_ms <= 0) {
        mcp_action_persistent_ = true;
        mcp_action_lock_until_us_ = 0;
    } else {
        mcp_action_persistent_ = false;
        mcp_action_lock_until_us_ = now_us + static_cast<int64_t>(duration_ms) * 1000;
    }
    portEXIT_CRITICAL(&state_mux_);
    return true;
}

void EmoteMotionDisplay::PlayLingyaClip(size_t index, AvatarActionSource source,
                                       [[maybe_unused]] bool baseline) {
    const auto& clip = kLingyaClips[index];
    if (QueueTimedAvatarAction(clip.name, clip.duration_ms, 220, source)) {
#if MOTION_RIG_DAFEIYU_TURN_TEST
        BeginGestureFrameRun(clip.name, clip.duration_ms, baseline);
#endif
    }
}

void EmoteMotionDisplay::PlayAvatarWalk(int64_t now_us) {
    turn_yaw_ = 0.0f;
    if (active_role_id_ == "lingya") {
        QueueTimedAvatarAction("idle", 0, 180, AvatarActionSource::Touch);
        walk_start_us_ = now_us;
    } else {
        QueueTimedAvatarAction("walk", kAvatarWalkMs, 180, AvatarActionSource::Touch);
    }
#if MOTION_RIG_DAFEIYU_TURN_TEST
    BeginGestureFrameRun("walk", kAvatarWalkMs, false);
#endif
}

void EmoteMotionDisplay::UpdateWalk(int64_t now_us) {
    if (walk_start_us_ == 0 && !walk_has_overrides_) return;
    const float elapsed = (now_us - walk_start_us_) * 1e-6f;
    constexpr float duration = kAvatarWalkMs * .001f;
    const float weight = std::clamp(std::min(elapsed, duration - elapsed) / .22f, 0.0f, 1.0f);
    const float phase = elapsed * (6.2831853f / .84f);
    const float stride = std::sin(phase);
    const bool walking = elapsed < duration;
    const struct { const char* channel; float value; } channels[] = {
        {"foot_l_x", 6.0f * std::cos(phase)}, {"foot_r_x", -6.0f * std::cos(phase)},
        {"foot_l_y", -15.0f * std::max(0.0f, stride)},
        {"foot_r_y", -15.0f * std::max(0.0f, -stride)},
        {"body_x", 2.5f * stride}, {"body_y", -2.5f * std::fabs(stride)},
        {"swing_l", -.48f * stride}, {"swing_r", .48f * stride},
    };
    if (ems1_avatar_ && ems1_avatar_->ready()) {
        for (const auto& channel : channels) {
            ems1_avatar_->SetChannelOverride(channel.channel, channel.value, walking ? weight : 0.0f);
        }
    }
    walk_has_overrides_ = walking;
    if (!walking) walk_start_us_ = 0;
}

float EmoteMotionDisplay::ClampWalkCenterX(float x) const {
    const float scale_ratio = view_scale_ / kDefaultViewScale;
    const float margin = std::clamp(88.0f * scale_ratio, 68.0f,
                                    static_cast<float>(width_) * 0.40f);
    return std::clamp(x, margin, static_cast<float>(width_) - margin);
}

void EmoteMotionDisplay::ResetWalkFollowState(int64_t now_us) {
    walk_dragging_ = false;
    view_cx_ = default_view_cx_;
    walk_target_cx_ = default_view_cx_;
    walk_stride_phase_ = 0.0f;
    walk_move_blend_ = 0.0f;
    walk_run_blend_ = 0.0f;
    walk_drag_speed_px_s_ = 0.0f;
    walk_bob_y_ = 0.0f;
    walk_sway_yaw_ = 0.0f;
    walk_last_touch_us_ = 0;
    walk_last_touch_x_ = static_cast<int16_t>(default_view_cx_);
    walk_last_activity_us_ = now_us;
    walk_gait_mode_ = WalkGait::kAuto;
    walk_hold_extended_ = false;
    tickle_flee_active_ = false;
    mcp_walk_arrive_action_[0] = '\0';
    reported_x_percent_.store(static_cast<int>(std::lround((view_cx_ / std::max(1, width_)) * 100.0f)));
    reported_facing_.store(0);
}

void EmoteMotionDisplay::UpdateWalkFollow(float dt, int64_t now_us, bool allow_walk) {
    if (!ems1_avatar_ || !ems1_avatar_->ready()) {
        return;
    }
    if (walk_last_activity_us_ == 0) {
        walk_last_activity_us_ = now_us;
    }

    constexpr float kWalkSideYawDeg = 90.0f;
    constexpr float kWalkTurnSpeedDegPerSec = 960.0f;
    constexpr float kWalkMaxSpeedPxPerSec = 205.0f;
    constexpr float kRunMaxSpeedPxPerSec = 390.0f;
    constexpr float kWalkMinSpeedPxPerSec = 65.0f;
    constexpr float kWalkArriveThresholdPx = 2.5f;
    constexpr float kWalkBobAmplitudePx = 0.0f;
    constexpr float kWalkSwayAmplitudeDeg = 0.0f;
    constexpr int64_t kWalkAutoReturnIdleUs = 5000000;
    constexpr int64_t kWalkExtendedReturnIdleUs = 12000000;

    if (!walk_dragging_ || now_us - walk_last_touch_us_ > 80000) {
        walk_drag_speed_px_s_ *= std::exp(-dt * 6.0f);
    }

    // Always turn through 0 deg (front) so left<->right reversals never show the back.
    auto front_angle_delta = [](float from_deg, float to_deg) -> float {
        auto to_signed = [](float a) -> float {
            a = std::fmod(a, 360.0f);
            if (a < 0.0f) a += 360.0f;
            return (a > 180.0f) ? (a - 360.0f) : a;
        };
        return to_signed(to_deg) - to_signed(from_deg);
    };
    auto wrap_deg = [](float deg) -> float {
        deg = std::fmod(deg, 360.0f);
        if (deg < 0.0f) {
            deg += 360.0f;
        }
        return deg;
    };

    if (!allow_walk) {
        walk_last_activity_us_ = now_us;
        walk_target_cx_ = ClampWalkCenterX(view_cx_);
        walk_gait_mode_ = WalkGait::kAuto;
        tickle_flee_active_ = false;
        mcp_walk_active_ = false;
        mcp_walk_in_flight_.store(false);
        mcp_walk_arrive_action_[0] = '\0';
        const float decay = std::exp(-dt * 16.0f);
        walk_move_blend_ *= decay;
        walk_run_blend_ *= decay;
        walk_bob_y_ *= decay;
        walk_sway_yaw_ *= decay;
        if (walk_move_blend_ < 0.02f) {
            walk_move_blend_ = 0.0f;
            walk_run_blend_ = 0.0f;
            walk_bob_y_ = 0.0f;
            walk_sway_yaw_ = 0.0f;
        }
        if (avatar_turn_request_.load() == 0 && ui_page_ == UiPage::kNone &&
            !role_switching_.load() && turn_yaw_ != 0.0f) {
            const float diff_front = front_angle_delta(turn_yaw_, 0.0f);
            const float max_turn = kWalkTurnSpeedDegPerSec * dt;
            if (std::fabs(diff_front) <= max_turn) {
                turn_yaw_ = 0.0f;
            } else {
                turn_yaw_ = wrap_deg(turn_yaw_ + std::copysign(max_turn, diff_front));
            }
        }
        ems1_avatar_->SetView(view_cx_, view_cy_ + walk_bob_y_, view_scale_);
        reported_x_percent_.store(static_cast<int>(std::lround((view_cx_ / std::max(1, width_)) * 100.0f)));
        reported_facing_.store(avatar_turn_request_.load() != 0 ? 3
                               : (turn_yaw_ <= 6.0f || turn_yaw_ >= 354.0f ? 0
                               : (turn_yaw_ < 180.0f ? 2 : 1)));
        return;
    }

    const int64_t idle_return_us = walk_hold_extended_ ? kWalkExtendedReturnIdleUs : kWalkAutoReturnIdleUs;
    const bool off_center = std::fabs(view_cx_ - default_view_cx_) > 3.0f;
    if (!walk_dragging_ && off_center &&
        (now_us - walk_last_activity_us_) >= idle_return_us) {
        walk_target_cx_ = default_view_cx_;
        walk_gait_mode_ = WalkGait::kWalk;
        walk_hold_extended_ = false;
    }

    walk_target_cx_ = ClampWalkCenterX(walk_target_cx_);
    const float dx = walk_target_cx_ - view_cx_;
    if (std::fabs(dx) > kWalkArriveThresholdPx) {
        const float desired_yaw = (dx > 0.0f) ? kWalkSideYawDeg : (360.0f - kWalkSideYawDeg);
        walk_facing_right_ = (dx > 0.0f);
        const float diff = front_angle_delta(turn_yaw_, desired_yaw);
        const float max_turn = kWalkTurnSpeedDegPerSec * dt;
        if (std::fabs(diff) <= max_turn) {
            turn_yaw_ = desired_yaw;
        } else {
            turn_yaw_ = wrap_deg(turn_yaw_ + std::copysign(max_turn, diff));
        }

        const float facing_err = std::fabs(front_angle_delta(turn_yaw_, desired_yaw));
        // Plant the feet while the angular atlas is visible. Start translation
        // and the side rig's stride together, easing from the planted pose.
        const bool entering_side = facing_err <= 6.0f && std::fabs(diff) > 6.0f &&
                                   ems1_avatar_->has_turn() && ems1_avatar_->has_side_walk();
        if (entering_side) {
            // Show the actual side key once before the first stride; the last
            // angular sample can still be a three-quarter view at panel cadence.
            turn_yaw_ = desired_yaw;
            walk_move_blend_ = 0.f;
            walk_stride_phase_ = 0.f;
        }
        const float align = facing_err <= 6.0f && !entering_side ? 1.0f : 0.0f;
        const float blend_alpha = 1.0f - std::exp(-dt * 14.0f);
        walk_move_blend_ += (align - walk_move_blend_) * blend_alpha;
        float target_run = 0.0f;
        if (walk_dragging_) {
            const float chase_demand = walk_drag_speed_px_s_;
            target_run = std::clamp((chase_demand - 205.0f) / 145.0f, 0.0f, 1.0f);
        } else if (walk_gait_mode_ == WalkGait::kRun) {
            target_run = 1.0f;
        } else if (walk_gait_mode_ == WalkGait::kWalk) {
            target_run = 0.0f;
        } else {
            target_run = std::fabs(dx) > 155.0f ? 0.75f : 0.0f;
        }
        const float run_alpha = 1.0f - std::exp(-dt * 10.0f);
        walk_run_blend_ += (target_run - walk_run_blend_) * run_alpha;
        const float max_speed =
            kWalkMaxSpeedPxPerSec + (kRunMaxSpeedPxPerSec - kWalkMaxSpeedPxPerSec) * walk_run_blend_;
        const float speed = std::clamp(std::fabs(dx) * (2.9f + 1.1f * walk_run_blend_),
                                       kWalkMinSpeedPxPerSec, max_speed) * align * walk_move_blend_;
        const float step = std::copysign(std::min(std::fabs(dx), speed * dt), dx);
        view_cx_ += step;

        const float cycle_travel = std::max(24.0f, (88.0f + 54.0f * walk_run_blend_) * view_scale_);
        const float cycle_fraction = std::fabs(step) / cycle_travel;
        walk_stride_phase_ = std::fmod(
            walk_stride_phase_ + cycle_fraction * 6.2831853f, 6.2831853f);
        walk_bob_y_ =
            -std::fabs(std::sin(walk_stride_phase_)) * kWalkBobAmplitudePx * walk_move_blend_;
        walk_sway_yaw_ =
            std::sin(walk_stride_phase_) * kWalkSwayAmplitudeDeg * walk_move_blend_;
        walk_last_activity_us_ = now_us;
    } else {
        view_cx_ = walk_target_cx_;
        const float decay = std::exp(-dt * 18.0f);
        walk_move_blend_ *= decay;
        walk_run_blend_ *= decay;
        walk_bob_y_ *= decay;
        walk_sway_yaw_ *= decay;
        if (walk_move_blend_ < 0.02f) {
            walk_move_blend_ = 0.0f;
            walk_run_blend_ = 0.0f;
            walk_bob_y_ = 0.0f;
            walk_sway_yaw_ = 0.0f;
        }
        // Keep side stance while finger is still dragging; turn front once released and settled.
        if (!walk_dragging_ && walk_move_blend_ <= 0.02f && turn_yaw_ != 0.0f) {
            const float diff_front = front_angle_delta(turn_yaw_, 0.0f);
            const float max_turn = kWalkTurnSpeedDegPerSec * dt;
            if (std::fabs(diff_front) <= max_turn) {
                turn_yaw_ = 0.0f;
            } else {
                turn_yaw_ = wrap_deg(turn_yaw_ + std::copysign(max_turn, diff_front));
            }
        }
        if (!walk_dragging_ && walk_move_blend_ <= 0.02f && turn_yaw_ == 0.0f) {
            walk_gait_mode_ = WalkGait::kAuto;
            mcp_walk_active_ = false;
            mcp_walk_in_flight_.store(false);
            if (tickle_flee_active_) {
                tickle_flee_active_ = false;
                const float look_dir = (static_cast<float>(tickle_flee_from_x_) >= view_cx_) ? 0.85f : -0.85f;
                const TouchPartOp ops[] = {
                    {20, "gaze_x", look_dir},
                    {13, "roll", (look_dir > 0.0f) ? -0.14f : 0.14f},
                    {23, "eye_smile", 0.70f},
                    {25, "mouth_smile", 0.45f},
                    {27, "blush", 0.85f},
                };
                QueueTimedAvatarAction("idle", 0, 180, AvatarActionSource::Touch);
                ApplyTouchPartBurst(ops, std::size(ops), 2400, 220);
            } else if (mcp_walk_arrive_action_[0] != '\0') {
                char arrive_buf[24] = {};
                CopyUtf8Trunc(arrive_buf, sizeof(arrive_buf), mcp_walk_arrive_action_);
                mcp_walk_arrive_action_[0] = '\0';
                if (std::strcmp(arrive_buf, "turn") == 0) {
                    (void)RequestAvatarTurn(1);
                } else {
                    (void)QueueTimedAvatarAction(arrive_buf, 3200, 240, AvatarActionSource::Mcp);
                }
            }
        }
    }

    ems1_avatar_->SetView(view_cx_, view_cy_ + walk_bob_y_, view_scale_);
    reported_x_percent_.store(static_cast<int>(std::lround((view_cx_ / std::max(1, width_)) * 100.0f)));
    reported_facing_.store(avatar_turn_request_.load() != 0 ? 3
                           : (turn_yaw_ <= 6.0f || turn_yaw_ >= 354.0f ? 0
                           : (turn_yaw_ < 180.0f ? 2 : 1)));
}

bool EmoteMotionDisplay::SetPartsFromJson(const char* parts_json, int duration_ms, bool reset_others,
                                          uint32_t fade_ms, std::string* out_applied,
                                          std::string* out_error) {
    if (parts_json == nullptr || parts_json[0] == '\0') {
        if (reset_others) {
            ClearPartControls(fade_ms);
            if (out_applied != nullptr) {
                *out_applied = "{}";
            }
            return true;
        }
        if (out_error != nullptr) {
            *out_error = "parts_json must be a non-empty JSON object string";
        }
        return false;
    }

    cJSON* root = cJSON_Parse(parts_json);
    if (root == nullptr || !cJSON_IsObject(root)) {
        if (root != nullptr) cJSON_Delete(root);
        if (out_error != nullptr) {
            *out_error = "parts_json must be a valid JSON object, e.g. {\"raise_right\":1.0,\"head_roll\":-0.7}";
        }
        return false;
    }

    struct ParsedOp {
        size_t slot_idx;
        const char* channel_id;
        float value;
    };
    std::vector<ParsedOp> ops;
    std::string applied_json = "{";
    bool first = true;

    for (cJSON* item = root->child; item != nullptr; item = item->next) {
        if (item->string == nullptr || !cJSON_IsNumber(item)) {
            if (out_error != nullptr) {
                *out_error = std::string("Part '") + (item->string ? item->string : "") +
                             "' must have a numeric value";
            }
            cJSON_Delete(root);
            return false;
        }
        PartControlMapping mapping{};
        float val = 0.0f;
        if (!ResolvePartControl(item->string, item->valuedouble, &mapping, &val) ||
            mapping.slot_idx >= kMaxPartSlots) {
            if (out_error != nullptr) {
                *out_error = std::string("Unknown part '") + item->string +
                             "'. Valid keys: raise_left, raise_right, swing_left, swing_right, "
                             "arm_left_x, arm_left_y, arm_right_x, arm_right_y, foot_left_lift, "
                             "foot_right_lift, foot_left_x, foot_right_x, head_yaw, head_roll, "
                             "head_nod, head_x, body_lean, body_x, body_y, squash, gaze_x, gaze_y, "
                             "eye_open, eye_smile, wink_right, mouth_smile, mouth_open, blush.";
            }
            cJSON_Delete(root);
            return false;
        }
        ops.push_back({mapping.slot_idx, mapping.channel_id, val});
        if (!first) applied_json += ",";
        first = false;
        applied_json += "\"";
        applied_json += mapping.channel_id;
        applied_json += "\":";
        char num_buf[24] = {};
        std::snprintf(num_buf, sizeof(num_buf), "%.3f", static_cast<double>(val));
        applied_json += num_buf;
    }
    applied_json += "}";
    cJSON_Delete(root);

    if (ops.empty() && !reset_others) {
        if (out_error != nullptr) {
            *out_error = "parts_json contains no parts (set reset_others=true to clear all parts)";
        }
        return false;
    }

    const int64_t now_us = esp_timer_get_time();
    portENTER_CRITICAL(&state_mux_);
    if (reset_others) {
        part_clear_all_pending_ = true;
        part_clear_fade_ms_ = fade_ms;
        for (size_t i = 0; i < kMaxPartSlots; ++i) {
            part_slots_[i].has_pending = false;
        }
    }
    for (const auto& op : ops) {
        part_slots_[op.slot_idx].channel_id = op.channel_id;
        part_slots_[op.slot_idx].has_pending = true;
        part_slots_[op.slot_idx].pending_val = op.value;
        part_slots_[op.slot_idx].pending_fade_ms = fade_ms;
    }
    if (ops.empty()) {
        part_override_persistent_ = false;
        part_override_expire_us_ = 0;
    } else {
        if (duration_ms <= 0) {
            part_override_persistent_ = true;
            part_override_expire_us_ = 0;
        } else {
            part_override_persistent_ = false;
            part_override_expire_us_ = now_us + static_cast<int64_t>(duration_ms) * 1000;
        }
    }
    portEXIT_CRITICAL(&state_mux_);

    if (out_applied != nullptr) {
        *out_applied = std::move(applied_json);
    }
    ESP_LOGI(TAG, "MCP SetParts: %s (duration_ms=%d, reset=%d)",
             out_applied ? out_applied->c_str() : parts_json, duration_ms, reset_others ? 1 : 0);
    return true;
}

void EmoteMotionDisplay::ClearPartControls(uint32_t fade_ms) {
    portENTER_CRITICAL(&state_mux_);
    part_clear_all_pending_ = true;
    part_clear_fade_ms_ = fade_ms;
    part_override_persistent_ = false;
    part_override_expire_us_ = 0;
    for (size_t i = 0; i < kMaxPartSlots; ++i) {
        part_slots_[i].has_pending = false;
    }
    portEXIT_CRITICAL(&state_mux_);
    ESP_LOGI(TAG, "MCP ClearPartControls (fade_ms=%u)", static_cast<unsigned>(fade_ms));
}

void EmoteMotionDisplay::SetZoomPercent(int zoom_percent) {
    const int clamped = std::clamp(zoom_percent,
                                   static_cast<int>(std::lround(kMinViewScale * 100.0f)),
                                   static_cast<int>(std::lround(kMaxViewScale * 100.0f)));
    portENTER_CRITICAL(&state_mux_);
    pending_zoom_scale_ = static_cast<float>(clamped) * 0.01f;
    ++zoom_seq_;
    portEXIT_CRITICAL(&state_mux_);
    ESP_LOGI(TAG, "MCP SetZoomPercent: %d%%", clamped);
}

int EmoteMotionDisplay::GetZoomPercent() const {
    return reported_zoom_percent_.load();
}

std::string EmoteMotionDisplay::GetCurrentAction() const {
    if (avatar_turn_request_.load() == kTurnRunning) {
        return "turn";
    }
    char buf[24] = {};
    portENTER_CRITICAL(&const_cast<portMUX_TYPE&>(state_mux_));
    CopyUtf8Trunc(buf, sizeof(buf), target_action_);
    portEXIT_CRITICAL(&const_cast<portMUX_TYPE&>(state_mux_));
    return std::string(buf);
}

void EmoteMotionDisplay::SyncReportedRole(const char* role_id) {
    if (role_id == nullptr) return;
    for (size_t i = 0; i < std::size(kRoleOptions); ++i) {
        if (std::strcmp(kRoleOptions[i].id, role_id) == 0) {
            reported_role_index_.store(static_cast<uint8_t>(i));
            return;
        }
    }
}

namespace {

const char* MoodToString(uint8_t mood_idx) {
    static constexpr const char* kMoodNames[] = {
        "neutral", "happy", "shy", "think", "sad", "angry", "sleepy", "curious", "proud",
    };
    return mood_idx < std::size(kMoodNames) ? kMoodNames[mood_idx] : "neutral";
}

constexpr const char* kMoodChannelIds[] = {
    "roll", "head_y", "body_lean", "gaze_x", "eye_open", "eye_smile", "mouth_smile", "blush",
};

}  // namespace

EmoteMotionDisplay::TouchZone EmoteMotionDisplay::ClassifyTouchZone(int16_t x, int16_t y) const {
    const float s = std::max(0.40f, view_scale_);
    const float ux = (static_cast<float>(x) - view_cx_) / s;
    const float uy = (static_cast<float>(y) - view_cy_) / s;

    // Derive head/face/torso zones from the active EMS1 face descriptor when available so
    // both full-body avatars and cropped half-body bust portraits map touches accurately.
    const em_scene_asset_t* asset = (ems1_avatar_ && ems1_avatar_->ready()) ? ems1_avatar_->asset() : nullptr;
    if (asset != nullptr && asset->face != nullptr) {
        const em_scene_face_t* fc = asset->face;
        const float ex0 = fc->eyes[0].center.x;
        const float ey0 = fc->eyes[0].center.y;
        const float ex1 = fc->eyes[1].center.x;
        const float ey1 = fc->eyes[1].center.y;
        const float eye_span = std::hypot(ex1 - ex0, ey1 - ey0);
        const float eye_cx = 0.5f * (ex0 + ex1);
        const float eye_cy = 0.5f * (ey0 + ey1);
        if (eye_span >= 12.0f && fc->mouth.y > eye_cy) {
            const float sx = ux + asset->viewbox_w * 0.5f;
            const float sy = uy + asset->viewbox_h * 0.5f;
            const float dx = sx - eye_cx;
            const float face_h = std::max(14.0f, fc->mouth.y - eye_cy);
            const float head_half_w = std::clamp(eye_span * 1.45f, 64.0f, 150.0f);
            const float cheek_dead = std::clamp(eye_span * 0.28f, 16.0f, 36.0f);
            const float crown_y = eye_cy - std::max(eye_span * 1.25f, face_h * 2.1f);
            const float brow_y = eye_cy - std::max(eye_span * 0.38f, face_h * 0.55f);
            const float chin_y = fc->mouth.y + std::max(eye_span * 0.48f, face_h * 0.85f);
            const float torso_bot_y = chin_y + std::max(eye_span * 1.8f, 104.0f);

            if (sy >= crown_y && sy < brow_y && std::fabs(dx) <= head_half_w) {
                return TouchZone::kHead;
            }
            if (sy >= brow_y && sy < chin_y && std::fabs(dx) <= head_half_w) {
                if (dx < -cheek_dead) return TouchZone::kFaceLeft;
                if (dx > cheek_dead) return TouchZone::kFaceRight;
                return TouchZone::kFaceCenter;
            }
            if (sy >= chin_y && sy < torso_bot_y && std::fabs(dx) <= head_half_w * 1.25f) {
                return TouchZone::kTorso;
            }
            if (sy >= torso_bot_y && sy < asset->viewbox_h + 20.0f && std::fabs(dx) <= head_half_w * 1.3f) {
                return TouchZone::kLower;
            }
            return TouchZone::kOutside;
        }
    }

    if (uy >= -230.0f && uy < -120.0f && std::fabs(ux) <= 98.0f) {
        return TouchZone::kHead;
    }
    if (uy >= -120.0f && uy < -46.0f && std::fabs(ux) <= 92.0f) {
        if (ux < -22.0f) return TouchZone::kFaceLeft;
        if (ux > 22.0f) return TouchZone::kFaceRight;
        return TouchZone::kFaceCenter;
    }
    if (uy >= -46.0f && uy < 58.0f && std::fabs(ux) <= 108.0f) {
        return TouchZone::kTorso;
    }
    if (uy >= 58.0f && uy < 220.0f && std::fabs(ux) <= 112.0f) {
        return TouchZone::kLower;
    }
    return TouchZone::kOutside;
}

void EmoteMotionDisplay::ApplyTouchPartBurst(const TouchPartOp* ops, size_t count, int duration_ms,
                                             uint32_t fade_ms) {
    if (ops == nullptr || count == 0) {
        return;
    }
    const int64_t now_us = esp_timer_get_time();
    portENTER_CRITICAL(&state_mux_);
    part_clear_all_pending_ = true;
    part_clear_fade_ms_ = fade_ms;
    for (size_t i = 0; i < kMaxPartSlots; ++i) {
        part_slots_[i].has_pending = false;
    }
    for (size_t i = 0; i < count; ++i) {
        if (ops[i].slot_idx < kMaxPartSlots && ops[i].channel_id != nullptr) {
            part_slots_[ops[i].slot_idx].channel_id = ops[i].channel_id;
            part_slots_[ops[i].slot_idx].has_pending = true;
            part_slots_[ops[i].slot_idx].pending_val = ops[i].value;
            part_slots_[ops[i].slot_idx].pending_fade_ms = fade_ms;
        }
    }
    part_override_persistent_ = false;
    part_override_expire_us_ = now_us + static_cast<int64_t>(std::max(200, duration_ms)) * 1000LL;
    portEXIT_CRITICAL(&state_mux_);
}

void EmoteMotionDisplay::ApplyMoodOverrides(AvatarMood mood, float intensity, uint32_t fade_ms) {
    (void)fade_ms;
    if (!ems1_avatar_ || !ems1_avatar_->ready()) {
        return;
    }
    ClearMoodOverrides(fade_ms);
    if (mood == AvatarMood::kNeutral || intensity <= 0.01f) {
        mood_applied_ = false;
        return;
    }
    const float k = std::clamp(intensity, 0.0f, 1.0f);
    switch (mood) {
        case AvatarMood::kHappy:
            ems1_avatar_->SetChannelOverride("eye_smile", 0.78f * k);
            ems1_avatar_->SetChannelOverride("mouth_smile", 0.85f * k);
            ems1_avatar_->SetChannelOverride("blush", 0.28f * k);
            ems1_avatar_->SetChannelOverride("roll", -0.07f * k);
            break;
        case AvatarMood::kShy:
            ems1_avatar_->SetChannelOverride("blush", 0.95f * k);
            ems1_avatar_->SetChannelOverride("eye_smile", 0.80f * k);
            ems1_avatar_->SetChannelOverride("mouth_smile", 0.48f * k);
            ems1_avatar_->SetChannelOverride("head_y", 10.0f * k);
            ems1_avatar_->SetChannelOverride("roll", 0.22f * k);
            ems1_avatar_->SetChannelOverride("gaze_x", 0.55f * k);
            break;
        case AvatarMood::kThink:
            ems1_avatar_->SetChannelOverride("roll", -0.18f * k);
            ems1_avatar_->SetChannelOverride("head_y", -6.0f * k);
            ems1_avatar_->SetChannelOverride("eye_open", 1.0f - 0.18f * k);
            ems1_avatar_->SetChannelOverride("mouth_smile", 0.05f);
            break;
        case AvatarMood::kCurious:
            ems1_avatar_->SetChannelOverride("roll", 0.20f * k);
            ems1_avatar_->SetChannelOverride("head_y", -7.0f * k);
            ems1_avatar_->SetChannelOverride("eye_open", 1.08f);
            ems1_avatar_->SetChannelOverride("mouth_smile", 0.28f * k);
            break;
        case AvatarMood::kProud:
            ems1_avatar_->SetChannelOverride("head_y", -9.0f * k);
            ems1_avatar_->SetChannelOverride("eye_smile", 0.65f * k);
            ems1_avatar_->SetChannelOverride("mouth_smile", 0.80f * k);
            ems1_avatar_->SetChannelOverride("blush", 0.22f * k);
            ems1_avatar_->SetChannelOverride("body_lean", -0.05f * k);
            break;
        case AvatarMood::kSad:
            ems1_avatar_->SetChannelOverride("head_y", 12.0f * k);
            ems1_avatar_->SetChannelOverride("roll", 0.10f * k);
            ems1_avatar_->SetChannelOverride("eye_open", 1.0f - 0.35f * k);
            ems1_avatar_->SetChannelOverride("mouth_smile", -0.35f * k);
            break;
        case AvatarMood::kAngry:
            ems1_avatar_->SetChannelOverride("head_y", 5.0f * k);
            ems1_avatar_->SetChannelOverride("eye_open", 1.0f - 0.26f * k);
            ems1_avatar_->SetChannelOverride("mouth_smile", -0.40f * k);
            ems1_avatar_->SetChannelOverride("blush", 0.35f * k);
            ems1_avatar_->SetChannelOverride("body_lean", -0.08f * k);
            break;
        case AvatarMood::kSleepy:
            ems1_avatar_->SetChannelOverride("head_y", 11.0f * k);
            ems1_avatar_->SetChannelOverride("roll", -0.10f * k);
            ems1_avatar_->SetChannelOverride("eye_open", std::max(0.22f, 0.56f - 0.30f * k));
            ems1_avatar_->SetChannelOverride("mouth_smile", 0.0f);
            break;
        case AvatarMood::kNeutral:
            break;
    }
    mood_applied_ = true;
}

void EmoteMotionDisplay::ClearMoodOverrides(uint32_t fade_ms) {
    (void)fade_ms;
    if (!ems1_avatar_ || !ems1_avatar_->ready() || !mood_applied_) {
        mood_applied_ = false;
        return;
    }
    for (const char* ch : kMoodChannelIds) {
        ems1_avatar_->ClearChannelOverride(ch);
    }
    mood_applied_ = false;
}

void EmoteMotionDisplay::UpdateDizzy(int64_t now_us) {
    if (!ems1_avatar_ || !ems1_avatar_->ready() || dizzy_until_us_ == 0) {
        return;
    }
    if (now_us >= dizzy_until_us_) {
        dizzy_until_us_ = 0;
        dizzy_start_us_ = 0;
        ems1_avatar_->ClearChannelOverride("roll");
        ems1_avatar_->ClearChannelOverride("body_lean");
        ems1_avatar_->ClearChannelOverride("eye_open");
        ems1_avatar_->ClearChannelOverride("mouth_open");
        ems1_avatar_->ClearChannelOverride("blush");
        portENTER_CRITICAL(&state_mux_);
        if (active_mood_ != AvatarMood::kNeutral) {
            mood_dirty_ = true;
        }
        portEXIT_CRITICAL(&state_mux_);
        return;
    }
    const float t = static_cast<float>(now_us - dizzy_start_us_) * 1e-6f;
    const float remain = static_cast<float>(dizzy_until_us_ - now_us) * 1e-6f;
    const float env = std::clamp(std::min(t / 0.18f, remain / 0.45f), 0.0f, 1.0f);
    ems1_avatar_->SetChannelOverride("roll", 0.22f * std::sin(t * 13.0f) * env, env);
    ems1_avatar_->SetChannelOverride("body_lean", 0.11f * std::cos(t * 10.5f) * env, env);
    ems1_avatar_->SetChannelOverride("eye_open", 0.35f, env);
    ems1_avatar_->SetChannelOverride("mouth_open", 0.32f, env);
    ems1_avatar_->SetChannelOverride("blush", 0.55f, env);
}

bool EmoteMotionDisplay::SwitchAvatarMcp(const char* role_or_alias, const char* outfit_or_name,
                                         std::string* out_message, std::string* out_error) {
    if (reported_ui_open_.load()) {
        if (out_error) *out_error = "Settings or wardrobe UI is currently open on screen.";
        return false;
    }
    if (role_switching_.load()) {
        if (out_error) *out_error = "Avatar switch is already in progress.";
        return false;
    }

    auto normalize_ascii = [](const char* s) -> std::string {
        std::string out;
        if (!s) return out;
        for (size_t i = 0; s[i] != '\0'; ++i) {
            const unsigned char c = static_cast<unsigned char>(s[i]);
            if (!std::isspace(c) && c != '-' && c != '_') {
                out.push_back(static_cast<char>(std::tolower(c)));
            }
        }
        return out;
    };

    const std::string role_raw = role_or_alias ? role_or_alias : "";
    const std::string outfit_raw = outfit_or_name ? outfit_or_name : "";
    if (role_raw.empty() && outfit_raw.empty()) {
        if (out_error) *out_error = "Provide role ('dafeiyu', 'lingya', 'lili') or a catalog outfit ID or name.";
        return false;
    }

    const RoleOption* resolved_role = nullptr;
    if (role_raw.empty()) {
        resolved_role = FindRole("lili");
    } else {
        const std::string rn = normalize_ascii(role_raw.c_str());
        if (rn == "dafeiyu" || rn == "whale" || role_raw.find("大肥鱼") != std::string::npos ||
            role_raw.find("肥鱼") != std::string::npos || role_raw.find("鲸") != std::string::npos) {
            resolved_role = FindRole("dafeiyu");
        } else if (rn == "lingya" || role_raw.find("铃芽") != std::string::npos) {
            resolved_role = FindRole("lingya");
        } else if (std::strcmp(CanonicalRoleId(rn.c_str()), "lili") == 0 ||
                   role_raw.find("莉莉") != std::string::npos) {
            resolved_role = FindRole("lili");
        }
    }
    for(const auto& entry:kRoleOptions) if(role_raw==entry.name || role_raw==entry.id) resolved_role=&entry;
    if (resolved_role == nullptr || !resolved_role->available) {
        if (out_error) *out_error = "Unknown role. Check the installed catalog.";
        return false;
    }

    const auto& wardrobe = WardrobeFor(resolved_role->id);
    int outfit_idx = -1;
    if (!outfit_raw.empty()) {
        if (!resolved_role->outfit_setting) {
            if (out_error) *out_error = "This role has no wardrobe.";
            return false;
        }
        const std::string on = normalize_ascii(outfit_raw.c_str());
        if (on == "default" || on == "0" || on == "00") {
            outfit_idx = 0;
        } else {
            for (unsigned i = 0; i < wardrobe.outfits.size(); ++i) {
                if (on == normalize_ascii(wardrobe.outfits[i].id.c_str()) ||
                    outfit_raw == wardrobe.outfits[i].name) {
                    outfit_idx = static_cast<int>(i);
                    break;
                }
            }
            if (outfit_idx < 0) {
                for (unsigned i = 0; i < wardrobe.outfits.size(); ++i) {
                    if (wardrobe.outfits[i].name.find(outfit_raw) != std::string::npos) {
                        outfit_idx = static_cast<int>(i);
                        break;
                    }
                }
            }
        }
        if (outfit_idx < 0) {
            if (out_error) *out_error = "Unknown outfit. See the selected role in get_state.";
            return false;
        }
    }

    const uint8_t cur_role_idx = reported_role_index_.load();
    const bool same_role = (cur_role_idx < std::size(kRoleOptions)) &&
                           (std::strcmp(kRoleOptions[cur_role_idx].id, resolved_role->id) == 0);
    const bool same_outfit = (outfit_idx < 0) || (static_cast<unsigned>(outfit_idx) == wardrobe.selected.load());
    if (same_role && same_outfit) {
        if (out_message) {
            *out_message = std::string("{\"ok\":true,\"changed\":false,\"role\":\"") +
                           resolved_role->id + "\"}";
        }
        return true;
    }

    const int64_t now_us = esp_timer_get_time();
    constexpr int64_t kSwitchCooldownUs = 3000000;
    portENTER_CRITICAL(&state_mux_);
    if (mcp_switch_pending_) {
        portEXIT_CRITICAL(&state_mux_);
        if (out_error) *out_error = "Another switch request is already queued.";
        return false;
    }
    if (last_mcp_switch_us_ > 0 && (now_us - last_mcp_switch_us_) < kSwitchCooldownUs) {
        portEXIT_CRITICAL(&state_mux_);
        if (out_error) *out_error = "Avatar switch is cooling down; wait a few seconds before switching again.";
        return false;
    }
    last_mcp_switch_us_ = now_us;
    mcp_switch_pending_ = true;
    CopyUtf8Trunc(mcp_switch_role_id_, sizeof(mcp_switch_role_id_), resolved_role->id);
    CopyUtf8Trunc(mcp_switch_role_name_, sizeof(mcp_switch_role_name_), resolved_role->name);
    mcp_switch_outfit_ = outfit_idx;
    portEXIT_CRITICAL(&state_mux_);

    if (out_message) {
        std::string msg = std::string("{\"ok\":true,\"changed\":true,\"role\":\"") +
                          resolved_role->id + "\",\"role_name\":\"" + resolved_role->name + "\"";
        if (outfit_idx >= 0 && static_cast<size_t>(outfit_idx) < wardrobe.outfits.size()) {
            msg += ",\"outfit\":\"" + wardrobe.outfits[outfit_idx].id + "\",\"outfit_name\":\"" +
                   wardrobe.outfits[outfit_idx].name + "\"";
        }
        msg += "}";
        *out_message = std::move(msg);
    }
    ESP_LOGI(TAG, "MCP SwitchAvatar: role=%s outfit=%d", resolved_role->id, outfit_idx);
    return true;
}

bool EmoteMotionDisplay::LocomoteToPercent(int target_x_percent, const char* gait,
                                           const char* arrive_action, std::string* out_error) {
    if (!side_walk_ready_atomic_.load()) {
        if (out_error) *out_error = "Current avatar does not have side-walk locomotion ready.";
        return false;
    }
    if (reported_ui_open_.load() || role_switching_.load()) {
        if (out_error) *out_error = "Avatar is busy or settings UI is open.";
        return false;
    }

    WalkGait parsed_gait = WalkGait::kAuto;
    if (gait != nullptr && gait[0] != '\0') {
        if (std::strcmp(gait, "walk") == 0) {
            parsed_gait = WalkGait::kWalk;
        } else if (std::strcmp(gait, "run") == 0) {
            parsed_gait = WalkGait::kRun;
        } else if (std::strcmp(gait, "auto") == 0) {
            parsed_gait = WalkGait::kAuto;
        } else {
            if (out_error) *out_error = "Invalid gait. Use 'auto', 'walk', or 'run'.";
            return false;
        }
    }

    const char* resolved_arrive = "";
    if (arrive_action != nullptr && arrive_action[0] != '\0') {
        resolved_arrive = ResolveAvatarAction(arrive_action);
        if (resolved_arrive == nullptr || std::strcmp(resolved_arrive, "greet_sequence") == 0) {
            if (out_error) *out_error = "Invalid arrive_action.";
            return false;
        }
    }

    const int clamped_pct = std::clamp(target_x_percent, 15, 85);
    portENTER_CRITICAL(&state_mux_);
    if (voice_combo_active_.load() || esp_timer_get_time() < voice_action_lock_until_us_) {
        portEXIT_CRITICAL(&state_mux_);
        if (out_error) *out_error = "Avatar is busy playing a voice sequence.";
        return false;
    }
    mcp_walk_pending_ = true;
    mcp_walk_target_pct_ = clamped_pct;
    mcp_walk_gait_ = parsed_gait;
    CopyUtf8Trunc(mcp_walk_pending_arrive_, sizeof(mcp_walk_pending_arrive_), resolved_arrive);
    mcp_walk_in_flight_.store(true);
    // Cancel persistent non-idle action lock so side-walk can move freely.
    mcp_action_persistent_ = false;
    mcp_action_lock_until_us_ = 0;
    CopyUtf8Trunc(target_action_, sizeof(target_action_), "idle");
    target_fade_ms_ = 140;
    ++action_seq_;
    portEXIT_CRITICAL(&state_mux_);

    ESP_LOGI(TAG, "MCP Locomote: x=%d%% gait=%s arrive=%s", clamped_pct,
             gait ? gait : "auto", resolved_arrive);
    return true;
}

bool EmoteMotionDisplay::SetMood(const char* mood, int intensity_percent, int duration_ms,
                                 std::string* out_error) {
    if (mood == nullptr || mood[0] == '\0') {
        if (out_error) *out_error = "mood is required";
        return false;
    }
    char m[24] = {};
    size_t len = 0;
    for (size_t i = 0; mood[i] != '\0' && len + 1 < sizeof(m); ++i) {
        const unsigned char c = static_cast<unsigned char>(mood[i]);
        if (!std::isspace(c) && c != '-') {
            m[len++] = static_cast<char>(std::tolower(c));
        }
    }
    m[len] = '\0';

    AvatarMood parsed = AvatarMood::kNeutral;
    if (std::strcmp(m, "neutral") == 0 || std::strcmp(m, "calm") == 0 || std::strcmp(m, "reset") == 0) {
        parsed = AvatarMood::kNeutral;
    } else if (std::strcmp(m, "happy") == 0 || std::strcmp(m, "joy") == 0 || std::strcmp(m, "cheerful") == 0) {
        parsed = AvatarMood::kHappy;
    } else if (std::strcmp(m, "shy") == 0 || std::strcmp(m, "blush") == 0 || std::strcmp(m, "embarrassed") == 0) {
        parsed = AvatarMood::kShy;
    } else if (std::strcmp(m, "think") == 0 || std::strcmp(m, "thinking") == 0 || std::strcmp(m, "ponder") == 0) {
        parsed = AvatarMood::kThink;
    } else if (std::strcmp(m, "sad") == 0 || std::strcmp(m, "upset") == 0) {
        parsed = AvatarMood::kSad;
    } else if (std::strcmp(m, "angry") == 0 || std::strcmp(m, "mad") == 0 || std::strcmp(m, "pout") == 0) {
        parsed = AvatarMood::kAngry;
    } else if (std::strcmp(m, "sleepy") == 0 || std::strcmp(m, "tired") == 0 || std::strcmp(m, "drowsy") == 0) {
        parsed = AvatarMood::kSleepy;
    } else if (std::strcmp(m, "curious") == 0 || std::strcmp(m, "interested") == 0) {
        parsed = AvatarMood::kCurious;
    } else if (std::strcmp(m, "proud") == 0 || std::strcmp(m, "smug") == 0 || std::strcmp(m, "confident") == 0) {
        parsed = AvatarMood::kProud;
    } else {
        if (out_error) {
            *out_error = "Unknown mood. Valid moods: neutral, happy, shy, think, curious, proud, sad, angry, sleepy.";
        }
        return false;
    }

    const float clamped_intensity = std::clamp(intensity_percent, 0, 100) * 0.01f;
    const int64_t now_us = esp_timer_get_time();
    portENTER_CRITICAL(&state_mux_);
    active_mood_ = (clamped_intensity <= 0.01f) ? AvatarMood::kNeutral : parsed;
    mood_intensity_ = clamped_intensity;
    mood_expire_us_ = (active_mood_ == AvatarMood::kNeutral || duration_ms <= 0)
                          ? 0
                          : (now_us + static_cast<int64_t>(duration_ms) * 1000LL);
    mood_dirty_ = true;
    reported_mood_.store(static_cast<uint8_t>(active_mood_));
    portEXIT_CRITICAL(&state_mux_);

    ESP_LOGI(TAG, "MCP SetMood: %s (intensity=%d%%, duration_ms=%d)",
             MoodToString(static_cast<uint8_t>(active_mood_)), intensity_percent, duration_ms);
    return true;
}

std::string EmoteMotionDisplay::GetAvatarStateJson() const {
    const uint8_t role_idx = reported_role_index_.load();
    const RoleOption& role =
        role_idx < std::size(kRoleOptions) ? kRoleOptions[role_idx] : kRoleOptions[0];

    const auto& wardrobe = WardrobeFor(role.id);
    const unsigned outfit_idx = wardrobe.selected.load();
    const char* outfit_id = "";
    const char* outfit_name = "";
    if (outfit_idx < wardrobe.outfits.size()) {
        outfit_id = wardrobe.outfits[outfit_idx].id.c_str();
        outfit_name = wardrobe.outfits[outfit_idx].name.c_str();
    }
    const uint8_t facing_code = reported_facing_.load();
    const char* facing_str = facing_code == 1 ? "left"
                             : (facing_code == 2 ? "right"
                             : (facing_code == 3 ? "turning" : "front"));
    const bool busy = role_switching_.load() || avatar_turn_request_.load() != 0 ||
                      voice_combo_active_.load() || reported_ui_open_.load();

    std::string out = "{\"role\":\"";
    out += role.id;
    out += "\",\"role_name\":\"";
    out += role.name;
    out += "\",\"outfit\":\"";
    out += outfit_id;
    out += "\",\"outfit_name\":\"";
    out += outfit_name;
    out += "\",\"action\":\"";
    out += GetCurrentAction();
    out += "\",\"mood\":\"";
    out += MoodToString(reported_mood_.load());
    out += "\",\"zoom_percent\":";
    out += std::to_string(GetZoomPercent());
    out += ",\"x_percent\":";
    out += std::to_string(reported_x_percent_.load());
    out += ",\"facing\":\"";
    out += facing_str;
    out += "\",\"busy\":";
    out += (busy ? "true" : "false");
    out += ",\"side_walk_ready\":";
    out += (side_walk_ready_atomic_.load() ? "true" : "false");
    out += ",\"supported_actions\":";
    out += GetSupportedActionsJson();
    if (sleeve_salute_ready_.load()) {
        out.pop_back();
        out += R"(,"sleeve_salute"])";
    }
    out += ",\"roles\":[";
    for (size_t i = 0; i < std::size(kRoleOptions); ++i) {
        if (i > 0) out += ",";
        out += "{\"id\":\"";
        out += kRoleOptions[i].id;
        out += "\",\"name\":\"";
        out += kRoleOptions[i].name;
        out += "\"}";
    }
    for (const auto& option : kRoleOptions) {
        if (!option.outfit_setting) continue;
        out += "],\"" + std::string(option.id) + "_outfits\":[";
        for (size_t i = 0; i < WardrobeFor(option.id).outfits.size(); ++i) {
            if (i > 0) out += ",";
            out += "{\"id\":\"";
            out += WardrobeFor(option.id).outfits[i].id;
            out += "\",\"name\":\"";
            out += WardrobeFor(option.id).outfits[i].name;
            out += "\"}";
        }
    }
    out += "]}";
    return out;
}

void EmoteMotionDisplay::SetBannerText(const char* text, int duration_ms, bool is_alert) {
    char sanitized[sizeof(banner_text_)] = {};
    SanitizeUtf8Text(text, sanitized, sizeof(sanitized));
    const int64_t now_us = esp_timer_get_time();
    portENTER_CRITICAL(&state_mux_);
    if (std::strcmp(banner_text_, sanitized) != 0) {
        CopyUtf8Trunc(banner_text_, sizeof(banner_text_), sanitized);
        banner_set_us_ = now_us;
    }
    banner_is_alert_ = is_alert;
    banner_expire_us_ = (duration_ms > 0) ? (now_us + static_cast<int64_t>(duration_ms) * 1000) : 0;
    portEXIT_CRITICAL(&state_mux_);
}

void EmoteMotionDisplay::ClearBannerText() {
    portENTER_CRITICAL(&state_mux_);
    banner_text_[0] = '\0';
    banner_set_us_ = 0;
    banner_is_alert_ = false;
    banner_expire_us_ = 0;
    portEXIT_CRITICAL(&state_mux_);
}

void EmoteMotionDisplay::SetStatus(const char* status) {
    if (status == nullptr) {
        return;
    }
    ESP_LOGI(TAG, "Status: %s", status);

    static constexpr const char* kListeningTokens[] = {"聆听", "Listening", "listening"};
    static constexpr const char* kSpeakingTokens[] = {"说话", "Speaking", "speaking"};
    static constexpr const char* kConnectingTokens[] = {
        "连接", "Connecting", "connecting", "激活", "Activating", "activating", "初始化", "Starting",
        "Checking", "Loading", "检查", "加载"
    };
    static constexpr const char* kWifiTokens[] = {
        "配网", "Wi-Fi", "WiFi", "热点", "AP", "Provision"
    };
    static constexpr const char* kUpdatingTokens[] = {
        "升级", "Upgrading", "Updating", "OTA"
    };
    static constexpr const char* kErrorTokens[] = {
        "错误", "失败", "断开", "超时", "异常", "Error", "error", "Fail", "fail", "Timeout", "Disconnect"
    };
    static constexpr const char* kStandbyTokens[] = {
        "待命", "Standby", "standby", "Idle", "idle"
    };

    char clean_status[48] = {};
    SanitizeUtf8Text(status, clean_status, sizeof(clean_status));
    const char* label = clean_status[0] != '\0' ? clean_status : "READY";

    const int64_t now_us = esp_timer_get_time();
    const char* status_action = nullptr;
    uint32_t status_fade_ms = 280;
    bool force_action = false;

    if (ContainsAny(status, kWifiTokens, sizeof(kWifiTokens) / sizeof(kWifiTokens[0]))) {
        badge_state_.store(static_cast<uint8_t>(BadgeState::kWifiConfig));
        if (std::strstr(status, "Configuration") != nullptr) {
            label = "Wi-Fi Setup";
        }
        target_talk_level_.store(0.0f);
        status_action = "wave";
        status_fade_ms = 320;
        force_action = true;
    } else if (ContainsAny(status, kErrorTokens, sizeof(kErrorTokens) / sizeof(kErrorTokens[0]))) {
        badge_state_.store(static_cast<uint8_t>(BadgeState::kAlert));
        target_talk_level_.store(0.0f);
        status_action = "sad";
        status_fade_ms = 280;
        force_action = true;
    } else if (ContainsAny(status, kListeningTokens, sizeof(kListeningTokens) / sizeof(kListeningTokens[0]))) {
        badge_state_.store(static_cast<uint8_t>(BadgeState::kListening));
        target_talk_level_.store(0.0f);
        ClearBannerText();
        status_action = "listen";
        status_fade_ms = 280;
    } else if (ContainsAny(status, kSpeakingTokens, sizeof(kSpeakingTokens) / sizeof(kSpeakingTokens[0]))) {
        badge_state_.store(static_cast<uint8_t>(BadgeState::kSpeaking));
        ClearBannerText();
        if (rig_has_speak_.load()) {
            status_action = "speak";
            status_fade_ms = 240;
        }
    } else if (ContainsAny(status, kUpdatingTokens, sizeof(kUpdatingTokens) / sizeof(kUpdatingTokens[0]))) {
        badge_state_.store(static_cast<uint8_t>(BadgeState::kUpdating));
        target_talk_level_.store(0.0f);
        status_action = "think";
        status_fade_ms = 320;
        force_action = true;
    } else if (ContainsAny(status, kConnectingTokens, sizeof(kConnectingTokens) / sizeof(kConnectingTokens[0]))) {
        badge_state_.store(static_cast<uint8_t>(BadgeState::kConnecting));
        if (std::strstr(status, "Checking new version") != nullptr) {
            label = "Checking...";
        } else if (std::strstr(status, "Loading protocol") != nullptr) {
            label = "Connecting";
        }
        target_talk_level_.store(0.0f);
        status_action = "think";
        status_fade_ms = 300;
    } else if (ContainsAny(status, kStandbyTokens, sizeof(kStandbyTokens) / sizeof(kStandbyTokens[0]))) {
        badge_state_.store(static_cast<uint8_t>(BadgeState::kIdle));
        target_talk_level_.store(0.0f);
        ClearBannerText();
        status_action = "idle";
        status_fade_ms = 380;
    }

    portENTER_CRITICAL(&state_mux_);
    CopyUtf8Trunc(status_label_, sizeof(status_label_), label);
    if (status_action != nullptr) {
        CopyUtf8Trunc(fallback_action_, sizeof(fallback_action_), status_action);
        const bool mcp_locked =
            !force_action && (mcp_action_persistent_ ||
                              (mcp_action_lock_until_us_ > 0 && now_us < mcp_action_lock_until_us_) ||
                              part_override_persistent_ ||
                              (part_override_expire_us_ > 0 && now_us < part_override_expire_us_));
        if (force_action) {
            mcp_action_persistent_ = false;
            mcp_action_lock_until_us_ = 0;
            part_clear_all_pending_ = true;
            part_clear_fade_ms_ = 260;
            part_override_persistent_ = false;
            part_override_expire_us_ = 0;
        }
        if (!mcp_locked) {
            CopyUtf8Trunc(target_action_, sizeof(target_action_), status_action);
            target_fade_ms_ = status_fade_ms;
            ++action_seq_;
        }
    }
    portEXIT_CRITICAL(&state_mux_);
}

bool EmoteMotionDisplay::SetEmotion(const char* emotion) {
    const auto badge = static_cast<BadgeState>(badge_state_.load());
    const bool is_listening = (badge == BadgeState::kListening);
    const bool keep_current = (badge == BadgeState::kWifiConfig || badge == BadgeState::kUpdating);
    const char* action = MapEmotionToAction(emotion, is_listening, keep_current);
    if (action != nullptr) {
        const int64_t now_us = esp_timer_get_time();
        bool mcp_locked = false;
        portENTER_CRITICAL(&state_mux_);
        CopyUtf8Trunc(fallback_action_, sizeof(fallback_action_), action);
        mcp_locked = mcp_action_persistent_ ||
                     mcp_walk_in_flight_.load() ||
                     (mcp_action_lock_until_us_ > 0 && now_us < mcp_action_lock_until_us_) ||
                     part_override_persistent_ ||
                     (part_override_expire_us_ > 0 && now_us < part_override_expire_us_);
        if (!mcp_locked) {
            CopyUtf8Trunc(target_action_, sizeof(target_action_), action);
            target_fade_ms_ = 260;
            ++action_seq_;
        }
        portEXIT_CRITICAL(&state_mux_);
        ESP_LOGI(TAG, "Emotion: %s -> action: %s%s", emotion ? emotion : "(null)", action,
                 mcp_locked ? " (deferred for MCP action)" : "");
    } else {
        ESP_LOGI(TAG, "Emotion: %s (preserved active state action)", emotion ? emotion : "(null)");
    }
    return true;
}

void EmoteMotionDisplay::SetTalkLevel(float level) {
    target_talk_level_.store(std::clamp(level, 0.0f, 1.0f));
}

void EmoteMotionDisplay::SetChatMessage(const char* role, const char* content) {
    if (content == nullptr) {
        return;
    }
    ESP_LOGI(TAG, "[%s] %s", role ? role : "msg", content);

    const bool is_system = (role != nullptr && std::strcmp(role, "system") == 0);
    const auto state = static_cast<BadgeState>(badge_state_.load());

    if (is_system) {
        if (content[0] == '\0') {
            ClearBannerText();
            return;
        }
        const bool is_alert = (state == BadgeState::kAlert);
        SetBannerText(content, 0, is_alert);
        return;
    }

    // Show user / assistant Chinese & English dialogue subtitles when not in system alert/setup
    if (state != BadgeState::kWifiConfig && state != BadgeState::kAlert &&
        state != BadgeState::kUpdating) {
        if (content[0] == '\0') {
            return;
        }
        SetBannerText(content, 8000, false);
        if (role != nullptr && std::strcmp(role, "user") == 0) {
            QueueAvatarVoiceCommand(content);
        }
    }
}

void EmoteMotionDisplay::ShowNotification(const char* notification, int duration_ms) {
    if (notification == nullptr) {
        return;
    }
    ESP_LOGI(TAG, "Notification: %s", notification);
    if (notification[0] == '\0') {
        ClearBannerText();
        return;
    }
    const bool is_alert = (static_cast<BadgeState>(badge_state_.load()) == BadgeState::kAlert);
    SetBannerText(notification, duration_ms > 0 ? duration_ms : 4000, is_alert);
}

void EmoteMotionDisplay::SetPowerSaveMode(bool on) {
    power_save_.store(on);
    if (on) {
        RequestAction("sleepy", 400);
    } else {
        RequestAction("idle", 300);
    }
}

void EmoteMotionDisplay::UpdateStatusBar(bool update_all) {
    const int64_t now_us = esp_timer_get_time();
    if (!update_all && last_battery_poll_us_ > 0 && (now_us - last_battery_poll_us_) < 5000000LL) {
        return;
    }
    last_battery_poll_us_ = now_us;

    auto& board = Board::GetInstance();
    int level = 100;
    bool charging = false;
    bool discharging = false;
    if (board.GetBatteryLevel(level, charging, discharging)) {
        battery_level_.store(std::clamp(level, 0, 100));
        battery_charging_.store(charging);
        battery_available_.store(true);
    } else {
        battery_available_.store(false);
    }

    if (update_all) {
        RefreshSettingsFromSystem();
    }
}

void EmoteMotionDisplay::RefreshSettingsFromSystem() {
    auto& board = Board::GetInstance();
    if (auto* codec = board.GetAudioCodec()) {
        volume_percent_.store(std::clamp(codec->output_volume(), 0, 100));
    }
    if (auto* backlight = board.GetBacklight()) {
        brightness_percent_.store(std::clamp(static_cast<int>(backlight->brightness()), 10, 100));
    }
}

void EmoteMotionDisplay::RefreshWifiSnapshot() {
    auto& wifi = WifiManager::GetInstance();
    const std::string connected = wifi.IsConnected() ? wifi.GetSsid() : std::string();
    const auto& ssid_items = SsidManager::GetInstance().GetSsidList();

    std::lock_guard<std::mutex> lock(wifi_ui_mutex_);
    wifi_connected_ssid_ = connected;
    wifi_saved_ssids_.clear();
    wifi_saved_ssids_.reserve(ssid_items.size());
    for (const auto& item : ssid_items) {
        wifi_saved_ssids_.push_back(item.ssid);
    }
}

void EmoteMotionDisplay::SetSettingsMsg(const char* msg, int duration_ms) {
    if (msg == nullptr) {
        settings_msg_.clear();
        settings_msg_expire_us_ = 0;
        return;
    }
    settings_msg_ = msg;
    settings_msg_expire_us_ =
        duration_ms > 0 ? (esp_timer_get_time() + static_cast<int64_t>(duration_ms) * 1000) : 0;
}

void EmoteMotionDisplay::ApplyRigActionSafe(const char* action_id, uint32_t fade_ms) {
    if (!ems1_avatar_ || !ems1_avatar_->ready() || action_id == nullptr || action_id[0] == '\0') {
        return;
    }
    if (std::strcmp(action_id, kSleeveSalute) == 0 && !sleeve_salute_ready_.load()) return;
    if (ems1_avatar_->SetAction(action_id, fade_ms)) {
#if MOTION_RIG_DAFEIYU_TURN_TEST
        ESP_LOGI(TAG, "Avatar test clip applied: %s", action_id);
#endif
        return;
    }
    if (std::strcmp(action_id, "speak") == 0) {
        return;
    }
    const bool is_speaking =
        (static_cast<BadgeState>(badge_state_.load()) == BadgeState::kSpeaking);
    if (std::strcmp(action_id, "walk") == 0 || std::strcmp(action_id, "hop") == 0) {
        if (ems1_avatar_->SetAction("dance_steps", fade_ms) ||
            ems1_avatar_->SetAction("sway", fade_ms)) {
            return;
        }
    } else if (std::strcmp(action_id, "groove") == 0) {
        if (ems1_avatar_->SetAction("dance_wave", fade_ms) ||
            ems1_avatar_->SetAction("sway", fade_ms) ||
            ems1_avatar_->SetAction("hop", fade_ms)) {
            return;
        }
    } else if (std::strcmp(action_id, "think") == 0 || std::strcmp(action_id, "sad") == 0 ||
               std::strcmp(action_id, "angry") == 0 || std::strcmp(action_id, "sleepy") == 0 ||
               std::strcmp(action_id, "surprise") == 0 || std::strcmp(action_id, "shake") == 0) {
        if (ems1_avatar_->SetAction("shy", fade_ms) ||
            ems1_avatar_->SetAction("nod", fade_ms) ||
            ems1_avatar_->SetAction("sway", fade_ms)) {
            return;
        }
    }
    const bool want_idle = (std::strcmp(action_id, "idle") == 0 ||
                            std::strcmp(action_id, "listen") == 0 ||
                            std::strcmp(action_id, "sleepy") == 0);
    const char* primary = want_idle ? (is_speaking ? "speak" : "listen") : "wave";
    if (!ems1_avatar_->SetAction(primary, fade_ms)) {
        if (!ems1_avatar_->SetAction("listen", fade_ms)) {
            (void)ems1_avatar_->SetAction("idle", fade_ms);
        }
    }
}

void EmoteMotionDisplay::ResetNewRolePose() {
    portENTER_CRITICAL(&state_mux_);
    mcp_action_persistent_ = false;
    mcp_action_lock_until_us_ = 0;
    voice_action_lock_until_us_ = 0;
    part_clear_all_pending_ = false;
    part_override_persistent_ = false;
    part_override_expire_us_ = 0;
    for (auto& slot : part_slots_) {
        slot.has_pending = false;
    }
    active_mood_ = AvatarMood::kNeutral;
    mood_expire_us_ = 0;
    mood_dirty_ = false;
    reported_mood_.store(0);
    CopyUtf8Trunc(fallback_action_, sizeof(fallback_action_), "idle");
    CopyUtf8Trunc(target_action_, sizeof(target_action_), "idle");
    applied_action_seq_ = action_seq_;
    portEXIT_CRITICAL(&state_mux_);
    mood_applied_ = false;
    dizzy_until_us_ = 0;
    dizzy_pending_after_turn_ = false;
    recent_spin_count_ = 0;

    ApplyRigActionSafe("idle", 0);
    if (ems1_avatar_ && ems1_avatar_->ready()) {
        ems1_avatar_->Step(0.016f);
    }
}

bool EmoteMotionDisplay::SwitchAvatarRig(const char* role_id) {
    if (role_id == nullptr || role_id[0] == '\0') {
        return false;
    }
    role_id = CanonicalRoleId(role_id);
    if (active_role_id_ == role_id && ems1_avatar_ && ems1_avatar_->ready()) {
        return true;
    }
    const unsigned outfit = WardrobeFor(role_id).selected.load();
    if (!ApplyOutfit(role_id, outfit, false)) {
        return false;
    }
    active_role_id_ = role_id;
    Application::GetInstance().Schedule([role = active_role_id_]() {
        Settings avatar_settings("avatar", true);
        avatar_settings.SetString("role_id", role);
    });
    ESP_LOGI(TAG, "Switched avatar role to '%s'", active_role_id_.c_str());
    return true;
}

const EmoteMotionDisplay::Wardrobe& EmoteMotionDisplay::WardrobeFor(std::string_view role) const {

    for (size_t i = 0; i < std::size(kRoleOptions) && i < std::size(wardrobes_); ++i)
        if (role == kRoleOptions[i].id) return wardrobes_[i];
    return wardrobes_[0];
}

EmoteMotionDisplay::Wardrobe& EmoteMotionDisplay::WardrobeFor(std::string_view role) {
    return const_cast<Wardrobe&>(static_cast<const EmoteMotionDisplay*>(this)->WardrobeFor(role));
}

void EmoteMotionDisplay::LoadWardrobeCatalog() {
    for (const auto& role : kRoleOptions) {
        if (!role.outfit_setting) continue;
        auto& wardrobe = WardrobeFor(role.id);
        wardrobe.outfits = {{"00", role.default_outfit, role.scene_file, "00",
                             role.background, role.gradient}};
    }

    void* data = nullptr;
    size_t size = 0;
    if (!Assets::GetInstance().CopyAssetData("catalog.json", 64 * 1024, data, size)) {
        ESP_LOGW(TAG, "Wardrobe catalog.json not found; using default look only");
        return;
    }
    AssetCopy json_buf{data, &std::free};
    cJSON* root = cJSON_ParseWithLength(static_cast<const char*>(data), size);
    if (!root) {
        ESP_LOGW(TAG, "Invalid wardrobe catalog.json");
        return;
    }
    cJSON* avatars = cJSON_GetObjectItem(root, "avatars");
    if (cJSON_IsArray(avatars)) {
        cJSON* avatar = nullptr;
        cJSON_ArrayForEach(avatar, avatars) {
            const char* avatar_id = cJSON_GetStringValue(cJSON_GetObjectItem(avatar, "avatar_id"));
            if (!avatar_id) continue;
            const auto* role = FindRole(avatar_id);
            if (!role || !role->outfit_setting) continue;
            auto& wardrobe = WardrobeFor(role->id);
            if (const char* def_name =
                    cJSON_GetStringValue(cJSON_GetObjectItem(avatar, "default_name"))) {
                wardrobe.outfits[0].name = def_name;
            }
            if (const char* base_scene =
                    cJSON_GetStringValue(cJSON_GetObjectItem(avatar, "scene_file"))) {
                wardrobe.outfits[0].scene_file = base_scene;
            }
            if (const char* base_skin =
                    cJSON_GetStringValue(cJSON_GetObjectItem(avatar, "scene_skin"))) {
                wardrobe.outfits[0].scene_skin = base_skin;
            }
            cJSON* outfits = cJSON_GetObjectItem(avatar, "outfits");
            if (cJSON_IsArray(outfits)) {
                cJSON* item = nullptr;
                cJSON_ArrayForEach(item, outfits) {
                    const char* id = cJSON_GetStringValue(cJSON_GetObjectItem(item, "id"));
                    const char* name = cJSON_GetStringValue(cJSON_GetObjectItem(item, "name"));
                    const char* scene_file =
                        cJSON_GetStringValue(cJSON_GetObjectItem(item, "scene_file"));
                    const char* scene_skin =
                        cJSON_GetStringValue(cJSON_GetObjectItem(item, "scene_skin"));
                    if (id && id[0] && name && name[0]) {
                        uint16_t bg_color = role->background;
                        avatar_background::Palette grad = role->gradient;
                        if (cJSON* bg = cJSON_GetObjectItem(item, "background")) {
                            const char* top_str =
                                cJSON_GetStringValue(cJSON_GetObjectItem(bg, "top"));
                            const char* bottom_str =
                                cJSON_GetStringValue(cJSON_GetObjectItem(bg, "bottom"));
                            uint32_t top_rgb = 0;
                            uint32_t bottom_rgb = 0;
                            if (ParseHexRgb(top_str, top_rgb) &&
                                ParseHexRgb(bottom_str, bottom_rgb)) {
                                grad = {top_rgb, bottom_rgb};
                                bg_color = PaletteMidpointRgb565(grad);
                            }
                        }
                        wardrobe.outfits.push_back({
                            id,
                            name,
                            (scene_file && scene_file[0]) ? scene_file : wardrobe.outfits[0].scene_file,
                            (scene_skin && scene_skin[0]) ? scene_skin : id,
                            bg_color,
                            grad,
                        });
                    }
                }
            }
        }
    }
    cJSON_Delete(root);
}

int EmoteMotionDisplay::WardrobeMaxScrollY() const {
    const int outfit_count = static_cast<int>(WardrobeFor(active_role_id_).outfits.size());
    const int rows = (outfit_count + 1) / 2;
    const int grid_h = rows > 0 ? (rows * kWardrobeCardHeight + (rows - 1) * kWardrobeCardGapY) : 0;
    const int content_h = kWardrobeListPadTop + grid_h + 8;
    return std::max(0, content_h - (kWardrobeListBottom - kWardrobeListTop));
}

void EmoteMotionDisplay::ScrollWardrobeToOutfit(unsigned outfit) {
    const int max_scroll = WardrobeMaxScrollY();
    if (max_scroll <= 0) {
        wardrobe_scroll_y_ = 0;
        return;
    }
    const int row = static_cast<int>(outfit / 2);
    const int item_top = kWardrobeListPadTop + row * kWardrobeRowStride;
    const int item_bottom = item_top + kWardrobeCardHeight;
    const int viewport_h = kWardrobeListBottom - kWardrobeListTop;
    if (item_top - 6 < wardrobe_scroll_y_) {
        wardrobe_scroll_y_ = item_top - 6;
    } else if (item_bottom + 6 > wardrobe_scroll_y_ + viewport_h) {
        wardrobe_scroll_y_ = item_bottom + 6 - viewport_h;
    }
    wardrobe_scroll_y_ = std::clamp(wardrobe_scroll_y_, 0, max_scroll);
}

void EmoteMotionDisplay::ReleaseWardrobeThumbnails() {
    for (auto& thumb : wardrobe_thumbs_) {
        if (thumb.pixels) {
            lv_image_cache_drop(&thumb.image);
            thumb.pixels.reset();
        }
    }
    wardrobe_thumbs_.clear();
}

unsigned EmoteMotionDisplay::FindOutfit(std::string_view role, std::string_view id) const {
    for (unsigned i = 0; i < WardrobeFor(role).outfits.size(); ++i) {
        if (id == WardrobeFor(role).outfits[i].id)
            return i;
    }
    return 0;
}

bool EmoteMotionDisplay::ApplyOutfit(const char* role_id, unsigned outfit, bool persist) {
    const auto* role = FindRole(role_id);
    auto& wardrobe = WardrobeFor(role_id);
    if (!role || outfit >= wardrobe.outfits.size()) return false;
    const auto& look = wardrobe.outfits[outfit];

    const std::string& scene_file = !look.scene_file.empty() ? look.scene_file : std::string(role->scene_file);
    void* ptr = nullptr;
    size_t size = 0;
    if (!Assets::GetInstance().GetAssetData(scene_file, ptr, size) || ptr == nullptr || size < 16) {
        ESP_LOGE(TAG, "Missing EMS1 asset %s for %s/%s", scene_file.c_str(), role_id, look.id.c_str());
        return false;
    }

    if (persist) {
        // The wardrobe task uses a PSRAM stack. Keep flash writes on app_main.
        StaticSemaphore_t completion_storage;
        const auto completion = xSemaphoreCreateBinaryStatic(&completion_storage);
        const char* prev_id = wardrobe.outfits[wardrobe.selected.load()].id.c_str();
        const char* next_id = look.id.c_str();
        const bool change_role = active_role_id_ != role_id;
        bool saved = false;
        Application::GetInstance().Schedule([role, next_id, prev_id, change_role, completion, &saved] {
            saved = SaveOutfit(*role, next_id, prev_id, change_role);
            xSemaphoreGive(completion);
        });
        xSemaphoreTake(completion, portMAX_DELAY);
        if (!saved) return false;
    }

    if (!ems1_avatar_) ems1_avatar_ = std::make_unique<Ems1Avatar>();
    const char* skin = !look.scene_skin.empty() ? look.scene_skin.c_str() : look.id.c_str();
    if (!ems1_avatar_->Open(ptr, size, skin)) {
        ESP_LOGE(TAG, "Failed to open EMS1 %s skin=%s", scene_file.c_str(), skin);
        return false;
    }

    sleeve_salute_ready_.store(ems1_avatar_->SupportsClip(kSleeveSalute));
    rig_has_speak_.store(ems1_avatar_->has_speak());
    ems1_avatar_->SetView(view_cx_, view_cy_, view_scale_);
    ResetNewRolePose();
    background_color_ = look.background;
    if (background_tiles_) {
        avatar_background::Generate(background_tiles_, avatar_background::kTileWidth, height_,
                                    look.gradient);
    }
    turn_yaw_ = 0.0f;
    walk_start_us_ = 0;
    walk_has_overrides_ = false;
    ResetWalkFollowState(esp_timer_get_time());
    side_walk_ready_atomic_.store(ems1_avatar_->has_side_walk());
    wardrobe.selected.store(outfit);
    SyncReportedRole(role_id);
    mood_applied_ = false;
    portENTER_CRITICAL(&state_mux_);
    if (active_mood_ != AvatarMood::kNeutral) {
        mood_dirty_ = true;
    }
    portEXIT_CRITICAL(&state_mux_);
    return true;
}

void EmoteMotionDisplay::RoleSwitchTaskEntry(void* arg) {
    static_cast<EmoteMotionDisplay*>(arg)->RoleSwitchTaskRun();
    vTaskDelete(nullptr);
}

void EmoteMotionDisplay::WardrobeTaskEntry(void* arg) {
    auto* self = static_cast<EmoteMotionDisplay*>(arg);
    while (!self->stop_requested_.load()) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        if (!self->stop_requested_.load())
            self->RoleSwitchTaskRun();
    }
    vTaskSuspend(nullptr);
}

void EmoteMotionDisplay::RoleSwitchTaskRun() {
    const std::string target_id = role_switch_target_id_;
    const auto& wardrobe = WardrobeFor(target_id);
    const unsigned outfit = role_switch_outfit_ < 0
                                ? wardrobe.selected.load()
                                : static_cast<unsigned>(role_switch_outfit_);
    role_switch_stage_.store(2);
    const int64_t start_us = esp_timer_get_time();
    const bool success = ApplyOutfit(target_id.c_str(), outfit, true);
    const char* outfit_id =
        outfit < wardrobe.outfits.size() ? wardrobe.outfits[outfit].id.c_str() : "00";
    ESP_LOGI(TAG, "Wardrobe role=%s id=%s ok=%d load_us=%lld", target_id.c_str(), outfit_id,
             success, esp_timer_get_time() - start_us);
    role_switch_failed_.store(!success);
    role_switch_target_pct_.store(100);
    role_switch_stage_.store(4);
}

bool EmoteMotionDisplay::StartRoleSwitchAsync(const char* role_id, const char* role_name,
                                              int outfit) {
    if (role_id == nullptr || role_id[0] == '\0' || role_switching_.load()) {
        return false;
    }
    if (active_role_id_ == role_id && ems1_avatar_ && ems1_avatar_->ready() &&
        (outfit < 0 || static_cast<unsigned>(outfit) == WardrobeFor(role_id).selected.load())) {
        return true;
    }
    role_switch_target_id_ = role_id;
    role_switch_target_name_ = (role_name != nullptr) ? role_name : role_id;
    role_switch_outfit_ = outfit;
    role_switch_requested_us_ = esp_timer_get_time();
    role_switch_failed_.store(false);
    role_switch_stage_.store(1);
    role_switch_target_pct_.store(12);
    role_switch_visual_pct_ = 6.0f;
    role_switch_done_us_ = 0;
    role_switching_.store(true);

    if (wardrobe_task_ != nullptr) {
        xTaskNotifyGive(wardrobe_task_);
        return true;
    }
    if (xTaskCreate(RoleSwitchTaskEntry, "ui_role_sw", 8192, this, 3, nullptr) != pdPASS) {
        role_switching_.store(false);
        role_switch_stage_.store(0);
        return SwitchAvatarRig(role_id);
    }
    return true;
}

void EmoteMotionDisplay::OpenSettings() {
    RefreshSettingsFromSystem();
    RefreshWifiSnapshot();
    SetSettingsMsg(nullptr, 0);
    wifi_scroll_y_ = 0;
    roles_scroll_y_ = 0;
    active_slider_vol_ = false;
    active_slider_bri_ = false;
    ui_page_ = UiPage::kSettingsHome;
}

void EmoteMotionDisplay::OpenSettingsMenu(UiPage page) {
    settings_menu_parent_ = ui_page_;
    SetSettingsMsg(nullptr, 0);
    if (page == UiPage::kSettingsWifi) {
        wifi_scroll_y_ = 0;
        RefreshWifiSnapshot();
        StartAsyncWifiScan();
    } else {
        roles_scroll_y_ = 0;
    }
    ui_page_ = page;
}

void EmoteMotionDisplay::OpenWardrobe() {
    const auto& wardrobe = WardrobeFor(active_role_id_);
    if (wardrobe.outfits.size() < 2) {
        return;
    }
    wardrobe_parent_ = ui_page_;
    wardrobe_selection_ = wardrobe.selected.load();
    if (wardrobe_selection_ >= wardrobe.outfits.size())
        wardrobe_selection_ = 0;
    wardrobe_scroll_y_ = 0;
    wardrobe_scroll_vel_ = 0.0f;
    wardrobe_last_drag_us_ = 0;
    ScrollWardrobeToOutfit(wardrobe_selection_);
    SetSettingsMsg(nullptr, 0);
    LoadWardrobeThumbnails();
    ui_page_ = UiPage::kSettingsWardrobe;
}

void EmoteMotionDisplay::CloseSettings() {
    active_slider_vol_ = false;
    active_slider_bri_ = false;
    wardrobe_scroll_vel_ = 0.0f;
    ReleaseWardrobeThumbnails();
    if (!wifi_pw_buf_.empty()) {
        mbedtls_platform_zeroize(wifi_pw_buf_.data(), wifi_pw_buf_.size());
        wifi_pw_buf_.clear();
    }
    wifi_target_ssid_.clear();
    SetSettingsMsg(nullptr, 0);
    ui_page_ = UiPage::kNone;
    was_pressed_ = false;
    suppress_single_touch_ = false;
    pinch_active_ = false;
}

void EmoteMotionDisplay::ApplyVolumeValue(int vol, bool persist) {
    const int clamped = std::clamp(vol, 0, 100);
    volume_percent_.store(clamped);
    if (!persist) {
        const int64_t now_us = esp_timer_get_time();
        if (now_us - last_hw_apply_us_ < 80000) {
            return;
        }
        last_hw_apply_us_ = now_us;
    }
    Application::GetInstance().Schedule([clamped]() {
        if (auto* codec = Board::GetInstance().GetAudioCodec()) {
            codec->SetOutputVolume(clamped);
        }
    });
}

void EmoteMotionDisplay::ApplyBrightnessValue(int bri, bool persist) {
    const int clamped = std::clamp(bri, 10, 100);
    brightness_percent_.store(clamped);
    if (!persist) {
        const int64_t now_us = esp_timer_get_time();
        if (now_us - last_hw_apply_us_ < 60000) {
            return;
        }
        last_hw_apply_us_ = now_us;
    }
    Application::GetInstance().Schedule([clamped, persist]() {
        if (auto* backlight = Board::GetInstance().GetBacklight()) {
            backlight->SetBrightness(static_cast<uint8_t>(clamped), persist);
        }
    });
}

void EmoteMotionDisplay::WifiScanTaskEntry(void* arg) {
    auto* self = static_cast<EmoteMotionDisplay*>(arg);
    struct UiScanGuard {
        UiScanGuard() { xiaozhi_wifi_set_ui_scan_active(true); }
        ~UiScanGuard() { xiaozhi_wifi_set_ui_scan_active(false); }
    } scan_guard;

    esp_err_t err = esp_wifi_scan_start(nullptr, true);
    if (err == ESP_ERR_WIFI_STATE) {
        esp_wifi_scan_stop();
        for (int attempt = 0; attempt < 5 && err == ESP_ERR_WIFI_STATE; ++attempt) {
            vTaskDelay(pdMS_TO_TICKS(400));
            err = esp_wifi_scan_start(nullptr, true);
        }
    }

    std::vector<ScannedAp> results;
    bool scan_ok = false;
    if (err == ESP_OK) {
        uint16_t ap_num = 0;
        const esp_err_t num_err = esp_wifi_scan_get_ap_num(&ap_num);
        if (num_err == ESP_OK) {
            if (ap_num == 0) {
                scan_ok = true;
                ESP_LOGI(TAG, "Wi-Fi scan done: raw=0");
            } else {
                constexpr uint16_t kMaxFetchAps = 128;
                constexpr size_t kMaxUiAps = 48;
                const uint16_t cap = std::min<uint16_t>(ap_num, kMaxFetchAps);
                std::vector<wifi_ap_record_t> records(cap);
                uint16_t fetched = cap;
                const esp_err_t rec_err = esp_wifi_scan_get_ap_records(&fetched, records.data());
                if (rec_err == ESP_OK) {
                    scan_ok = true;
                    std::sort(records.begin(), records.begin() + fetched,
                              [](const wifi_ap_record_t& a, const wifi_ap_record_t& b) {
                                  return a.rssi > b.rssi;
                              });
                    for (uint16_t i = 0; i < fetched; ++i) {
                        const char* raw_ptr = reinterpret_cast<const char*>(records[i].ssid);
                        const size_t ssid_len =
                            strnlen(raw_ptr, sizeof(records[i].ssid));
                        if (ssid_len == 0) {
                            continue;
                        }
                        std::string ssid(raw_ptr, ssid_len);
                        bool dup = false;
                        for (const auto& existing : results) {
                            if (existing.ssid == ssid) {
                                dup = true;
                                break;
                            }
                        }
                        if (!dup) {
                            results.push_back({std::move(ssid), records[i].rssi,
                                               records[i].authmode != WIFI_AUTH_OPEN});
                            if (results.size() >= kMaxUiAps) {
                                break;
                            }
                        }
                    }
                    ESP_LOGI(TAG, "Wi-Fi scan done: raw=%u fetched=%u unique=%u",
                             static_cast<unsigned>(ap_num),
                             static_cast<unsigned>(fetched),
                             static_cast<unsigned>(results.size()));
                } else {
                    ESP_LOGW(TAG, "esp_wifi_scan_get_ap_records failed: %s",
                             esp_err_to_name(rec_err));
                }
            }
        } else {
            ESP_LOGW(TAG, "esp_wifi_scan_get_ap_num failed: %s", esp_err_to_name(num_err));
        }
    } else {
        ESP_LOGW(TAG, "Wi-Fi scan failed: %s", esp_err_to_name(err));
    }

    int scan_count = 0;
    {
        std::lock_guard<std::mutex> lock(self->wifi_ui_mutex_);
        if (scan_ok) {
            self->wifi_scanned_aps_ = std::move(results);
            scan_count = static_cast<int>(self->wifi_scanned_aps_.size());
        }
        self->wifi_connected_ssid_ =
            WifiManager::GetInstance().IsConnected() ? WifiManager::GetInstance().GetSsid()
                                                     : std::string();
    }
    if (scan_ok) {
        self->wifi_scan_count_.store(scan_count);
        self->wifi_scan_result_.store(WifiScanResult::Success);
    } else {
        self->wifi_scan_result_.store(
            err == ESP_ERR_WIFI_STATE ? WifiScanResult::Busy : WifiScanResult::Failed);
    }
    self->wifi_scanning_.store(false);
    vTaskDelete(nullptr);
}

void EmoteMotionDisplay::StartAsyncWifiScan() {
    if (wifi_connecting_.load()) {
        SetSettingsMsg("正在连接 Wi-Fi，请稍候");
        return;
    }
    if (wifi_scanning_.exchange(true)) {
        return;
    }
    wifi_scan_result_.store(WifiScanResult::None);
    if (xTaskCreate(WifiScanTaskEntry, "ui_wifi_scan", 4096, this, 3, nullptr) != pdPASS) {
        wifi_scanning_.store(false);
        SetSettingsMsg("启动扫描失败");
    } else {
        SetSettingsMsg("正在扫描附近网络...");
    }
}

void EmoteMotionDisplay::ConnectWifiAsync(const std::string& ssid, const std::string& password) {
    StartWifiSelection(ssid, &password);
}

void EmoteMotionDisplay::SwitchSavedWifiAsync(const std::string& ssid) {
    StartWifiSelection(ssid, nullptr);
}

void EmoteMotionDisplay::StartWifiSelection(const std::string& ssid, const std::string* password) {
    if (wifi_scanning_.load()) {
        SetSettingsMsg("请等待 Wi-Fi 扫描结束");
        return;
    }
    if (ssid.empty() || wifi_connecting_.exchange(true)) {
        return;
    }

    struct Selection {
        EmoteMotionDisplay* self;
        std::string ssid;
        std::string password;
        bool save;
        ~Selection() {
            if (!password.empty()) {
                mbedtls_platform_zeroize(password.data(), password.size());
            }
        }
    };
    auto* job = new Selection{this, ssid, password ? *password : std::string(), password != nullptr};
    auto task_fn = [](void* arg) {
        {
            constexpr int64_t kConnectTimeoutUs = 15 * 1000 * 1000;
            std::unique_ptr<Selection> req(static_cast<Selection*>(arg));
            auto& wifi = WifiManager::GetInstance();
            auto& saved = SsidManager::GetInstance();
            ESP_LOGI(TAG, "Manual Wi-Fi selection: %s", req->ssid.c_str());
            wifi.StopStation();

            if (req->save) {
                saved.AddSsid(req->ssid, req->password);
            }
            const auto& list = saved.GetSsidList();
            const auto it = std::find_if(list.begin(), list.end(),
                                         [&](const auto& item) { return item.ssid == req->ssid; });
            const bool has_credentials = it != list.end();
            if (has_credentials && it != list.begin()) {
                saved.SetDefaultSsid(static_cast<int>(it - list.begin()));
            }

            bool connected = false;
            if (has_credentials) {
                xiaozhi_wifi_set_manual_ssid(req->ssid.c_str());
                wifi.StartStation();
                const int64_t deadline = esp_timer_get_time() + kConnectTimeoutUs;
                do {
                    connected = wifi.IsConnected() && wifi.GetSsid() == req->ssid;
                    if (connected) {
                        break;
                    }
                    vTaskDelay(pdMS_TO_TICKS(100));
                } while (esp_timer_get_time() < deadline);
            }

            if (connected) {
                xiaozhi_wifi_set_manual_ssid(nullptr);
                ESP_LOGI(TAG, "Manual Wi-Fi connected: %s", req->ssid.c_str());
            } else {
                wifi.StopStation();
                xiaozhi_wifi_set_manual_ssid(nullptr);
                ESP_LOGW(TAG, "Manual Wi-Fi failed: %s; restoring automatic connection",
                         req->ssid.c_str());
                wifi.StartStation();
            }
            req->self->RefreshWifiSnapshot();
            req->self->wifi_selection_result_.store(
                connected ? WifiSelectionResult::Connected : WifiSelectionResult::Failed);
            req->self->wifi_connecting_.store(false);
        }
        vTaskDelete(nullptr);
    };

    if (xTaskCreate(task_fn, "ui_wifi_select", 4096, job, 3, nullptr) != pdPASS) {
        delete job;
        wifi_connecting_.store(false);
        SetSettingsMsg("发起连接失败");
        return;
    }
    SetSettingsMsg("正在连接所选 Wi-Fi...");
}

void EmoteMotionDisplay::DeleteSavedWifi(const std::string& ssid) {
    if (ssid.empty() || wifi_connecting_.exchange(true)) {
        return;
    }
    Application::GetInstance().Schedule([this, ssid]() {
        auto& ssid_mgr = SsidManager::GetInstance();
        const auto& list = ssid_mgr.GetSsidList();
        const auto it = std::find_if(list.begin(), list.end(),
                                     [&](const auto& item) { return item.ssid == ssid; });
        if (it != list.end()) {
            ssid_mgr.RemoveSsid(static_cast<int>(it - list.begin()));
        }
        RefreshWifiSnapshot();
        wifi_connecting_.store(false);
    });
    SetSettingsMsg("正在删除 Wi-Fi...");
}

void EmoteMotionDisplay::HandleSettingsTouchPress(int16_t x, int16_t y) {
    if (role_switching_.load()) {
        return;
    }
    active_slider_vol_ = false;
    active_slider_bri_ = false;
    list_drag_prev_y_ = y;
    wardrobe_scroll_vel_ = 0.0f;
    wardrobe_last_drag_us_ = 0;

    if (ui_page_ == UiPage::kSettingsHome) {
        if (x < kSettingsX1 || x > kSettingsX2) {
            return;
        }
        if (y >= kVolumeRow.top + kSliderTrackOffsetY - 14 && y <= kVolumeRow.bottom) {
            active_slider_vol_ = true;
            const int pct =
                ((std::clamp<int>(x, kSliderTrackX1, kSliderTrackX2) - kSliderTrackX1) * 100) /
                (kSliderTrackX2 - kSliderTrackX1);
            ApplyVolumeValue(pct, false);
        } else if (y >= kBrightnessRow.top + kSliderTrackOffsetY - 14 &&
                   y <= kBrightnessRow.bottom) {
            active_slider_bri_ = true;
            const int pct =
                10 + ((std::clamp<int>(x, kSliderTrackX1, kSliderTrackX2) - kSliderTrackX1) * 90) /
                         (kSliderTrackX2 - kSliderTrackX1);
            ApplyBrightnessValue(pct, false);
        }
    }
}

void EmoteMotionDisplay::HandleSettingsTouchMove(int16_t x, int16_t y, int64_t now_us) {
    if (role_switching_.load()) {
        return;
    }
    if (active_slider_vol_) {
        const int pct =
            ((std::clamp<int>(x, kSliderTrackX1, kSliderTrackX2) - kSliderTrackX1) * 100) /
            (kSliderTrackX2 - kSliderTrackX1);
        ApplyVolumeValue(pct, false);
        return;
    }
    if (active_slider_bri_) {
        const int pct =
            10 + ((std::clamp<int>(x, kSliderTrackX1, kSliderTrackX2) - kSliderTrackX1) * 90) /
                     (kSliderTrackX2 - kSliderTrackX1);
        ApplyBrightnessValue(pct, false);
        return;
    }

    const int dy = y - list_drag_prev_y_;
    list_drag_prev_y_ = y;
    if (ui_page_ == UiPage::kSettingsWifi && y >= 72 && y <= 410) {
        int saved_cnt = 0;
        int scan_cnt = 0;
        {
            std::lock_guard<std::mutex> lock(wifi_ui_mutex_);
            saved_cnt = static_cast<int>(wifi_saved_ssids_.size());
            scan_cnt = static_cast<int>(wifi_scanned_aps_.size());
        }
        wifi_scroll_y_ = ClampWifiScrollY(wifi_scroll_y_ - dy, saved_cnt, scan_cnt);
    } else if (ui_page_ == UiPage::kSettingsRoles && y >= 74 && y <= 440) {
        const int count = static_cast<int>(kRoleOptions.size());
        const int max_scroll = std::max(0, count * 74 - (430 - 78));
        roles_scroll_y_ = std::clamp(roles_scroll_y_ - dy, 0, max_scroll);
    } else if (ui_page_ == UiPage::kSettingsWardrobe && y >= kWardrobeListTop &&
               y <= kWardrobeListBottom) {
        const int max_scroll = WardrobeMaxScrollY();
        wardrobe_scroll_y_ = std::clamp(wardrobe_scroll_y_ - dy, 0, max_scroll);
        if (wardrobe_last_drag_us_ > 0 && now_us > wardrobe_last_drag_us_) {
            const float dt_s = std::clamp(
                static_cast<float>(now_us - wardrobe_last_drag_us_) * 1e-6f, 0.004f, 0.12f);
            const float inst_vel = static_cast<float>(-dy) / dt_s;
            wardrobe_scroll_vel_ = wardrobe_scroll_vel_ * 0.45f + inst_vel * 0.55f;
        }
        wardrobe_last_drag_us_ = now_us;
    }
}

void EmoteMotionDisplay::HandleSettingsTouchRelease(int16_t x, int16_t y, bool moved_far,
                                                      int64_t now_us) {
    if (role_switching_.load()) {
        active_slider_vol_ = false;
        active_slider_bri_ = false;
        wardrobe_scroll_vel_ = 0.0f;
        return;
    }
    if (active_slider_vol_) {
        active_slider_vol_ = false;
        ApplyVolumeValue(volume_percent_.load(), true);
        return;
    }
    if (active_slider_bri_) {
        active_slider_bri_ = false;
        ApplyBrightnessValue(brightness_percent_.load(), true);
        return;
    }
    if (ui_page_ == UiPage::kSettingsWardrobe) {
        if (!moved_far ||
            (wardrobe_last_drag_us_ > 0 && now_us - wardrobe_last_drag_us_ > 90000) ||
            std::fabs(wardrobe_scroll_vel_) < 45.0f) {
            wardrobe_scroll_vel_ = 0.0f;
        } else {
            wardrobe_scroll_vel_ = std::clamp(wardrobe_scroll_vel_, -1400.0f, 1400.0f);
        }
    }
    if (!moved_far && (now_us - press_start_us_) <= 450000) {
        HandleSettingsTap(x, y);
    }
}

void EmoteMotionDisplay::HandleSettingsTap(int16_t x, int16_t y) {
    const auto& wardrobe = WardrobeFor(active_role_id_);
    if (role_switching_.load()) {
        return;
    }
    if (ui_page_ == UiPage::kSettingsHome) {
        if (x >= 16 && x <= 120 && y <= 64) {
            CloseSettings();
            return;
        }
        if (x < kSettingsX1 || x > kSettingsX2) {
            return;
        }
        if (kVolumeRow.Contains(y)) {
            const int pct =
                ((std::clamp<int>(x, kSliderTrackX1, kSliderTrackX2) - kSliderTrackX1) * 100) /
                (kSliderTrackX2 - kSliderTrackX1);
            ApplyVolumeValue(pct, true);
            return;
        }
        if (kBrightnessRow.Contains(y)) {
            const int pct =
                10 + ((std::clamp<int>(x, kSliderTrackX1, kSliderTrackX2) - kSliderTrackX1) * 90) /
                         (kSliderTrackX2 - kSliderTrackX1);
            ApplyBrightnessValue(pct, true);
            return;
        }
        if (kRolesRow.Contains(y)) {
            OpenSettingsMenu(UiPage::kSettingsRoles);
        } else if (kWifiRow.Contains(y)) {
            OpenSettingsMenu(UiPage::kSettingsWifi);
        } else if (kGuideRow.Contains(y)) {
            ui_page_ = UiPage::kSettingsGuide;
        }
        return;
    }

    if (ui_page_ == UiPage::kSettingsGuide) {
        if (x >= 16 && x <= 120 && y <= 64) {
            ui_page_ = UiPage::kSettingsHome;
        } else if (x >= kSettingsX1 && x <= kSettingsX2) {
            if (kGuideRolesRow.Contains(y)) {
                OpenSettingsMenu(UiPage::kSettingsRoles);
            } else if (kGuideWifiRow.Contains(y)) {
                OpenSettingsMenu(UiPage::kSettingsWifi);
            }
        }
        return;
    }

    if (ui_page_ == UiPage::kSettingsRoles) {
        if (x >= 16 && x <= 120 && y <= 64) {
            SetSettingsMsg(nullptr, 0);
            ui_page_ = settings_menu_parent_;
            return;
        }
        if (wardrobe.outfits.size() > 1 && Contains(kWardrobeEntry, x, y)) {
            OpenWardrobe();
            return;
        }
        if (x >= kSettingsX1 && x <= kSettingsX2 && y >= 76 && y <= 434) {
            const int count = static_cast<int>(kRoleOptions.size());
            for (int i = 0; i < count; ++i) {
                const int ry1 = 78 + i * 74 - roles_scroll_y_;
                const int ry2 = ry1 + 64;
                if (y >= ry1 && y <= ry2) {
                    if (kRoleOptions[i].available) {
                        if (active_role_id_ == kRoleOptions[i].id) {
                            SetSettingsMsg("当前已使用该角色");
                        } else if (!StartRoleSwitchAsync(kRoleOptions[i].id, kRoleOptions[i].name)) {
                            SetSettingsMsg("角色加载失败");
                        }
                    } else {
                        SetSettingsMsg("该角色资源待添加");
                    }
                    return;
                }
            }
        }
        return;
    }

    if (ui_page_ == UiPage::kSettingsWardrobe) {
        if (x >= 16 && x <= 120 && y <= 64) {
            wardrobe_scroll_vel_ = 0.0f;
            ReleaseWardrobeThumbnails();
            if (wardrobe_parent_ == UiPage::kNone) {
                CloseSettings();
            } else {
                ui_page_ = wardrobe_parent_;
                SetSettingsMsg(nullptr, 0);
            }
        } else if (Contains(kWardrobeApply, x, y)) {
            if (wardrobe_selection_ >= wardrobe.outfits.size() || wardrobe_selection_ == wardrobe.selected.load())
                return;
            const auto& selected = wardrobe.outfits[wardrobe_selection_];
            if (!StartRoleSwitchAsync(active_role_id_.c_str(), selected.name.c_str(),
                                      static_cast<int>(wardrobe_selection_)))
                SetSettingsMsg("换装失败，保留原套装");
        } else if (y >= kWardrobeListTop && y <= kWardrobeListBottom) {
            const int base_y = kWardrobeListTop + kWardrobeListPadTop - wardrobe_scroll_y_;
            int tapped = -1;
            for (unsigned outfit = 0; outfit < wardrobe.outfits.size(); ++outfit) {
                const int row = static_cast<int>(outfit / 2);
                const int col = static_cast<int>(outfit % 2);
                const int x1 = kWardrobeColX[col];
                const int x2 = x1 + kWardrobeCardWidth - 1;
                const int y1 = base_y + row * kWardrobeRowStride;
                const int y2 = y1 + kWardrobeCardHeight - 1;
                if (x >= x1 && x <= x2 && y >= y1 && y <= y2) {
                    tapped = static_cast<int>(outfit);
                    break;
                }
            }
            if (tapped >= 0) {
                const unsigned tapped_u = static_cast<unsigned>(tapped);
                if (wardrobe_selection_ == tapped_u) {
                    if (wardrobe_selection_ != wardrobe.selected.load()) {
                        const auto& selected = wardrobe.outfits[wardrobe_selection_];
                        if (!StartRoleSwitchAsync(active_role_id_.c_str(), selected.name.c_str(),
                                                  static_cast<int>(wardrobe_selection_))) {
                            SetSettingsMsg("换装失败，保留原套装");
                        }
                    }
                } else {
                    wardrobe_selection_ = tapped_u;
                    ScrollWardrobeToOutfit(wardrobe_selection_);
                    SetSettingsMsg(nullptr, 0);
                }
            }
        }
        return;
    }

    if (ui_page_ == UiPage::kSettingsWifi) {
        if (x >= 16 && x <= 120 && y <= 64) {
            SetSettingsMsg(nullptr, 0);
            ui_page_ = settings_menu_parent_;
            return;
        }
        if (x >= 352 && x <= 460 && y <= 64) {
            StartAsyncWifiScan();
            return;
        }
        if (x >= 336 && x <= 454 && y >= 412 && y <= 462) {
            CloseSettings();
            Application::GetInstance().Schedule([]() {
                auto& board = Board::GetInstance();
                if (board.GetBoardType() == "wifi") {
                    static_cast<WifiBoard&>(board).EnterWifiConfigMode();
                }
            });
            return;
        }
        if (x >= kSettingsX1 && x <= kSettingsX2 && y >= 74 && y <= 408) {
            std::vector<std::string> saved;
            std::vector<ScannedAp> scanned;
            {
                std::lock_guard<std::mutex> lock(wifi_ui_mutex_);
                saved = wifi_saved_ssids_;
                scanned = wifi_scanned_aps_;
            }
            wifi_scroll_y_ = ClampWifiScrollY(wifi_scroll_y_, static_cast<int>(saved.size()),
                                              static_cast<int>(scanned.size()));
            int cur_y = 76 - wifi_scroll_y_;
            cur_y += 28;  // "已保存网络" header
            for (int i = 0; i < static_cast<int>(saved.size()); ++i) {
                if (y >= cur_y && y <= cur_y + 54) {
                    if (x >= 354) {
                        DeleteSavedWifi(saved[i]);
                    } else {
                        SwitchSavedWifiAsync(saved[i]);
                    }
                    return;
                }
                cur_y += 62;
            }
            cur_y += 28;  // "附近网络" header
            for (const auto& ap : scanned) {
                if (y >= cur_y && y <= cur_y + 54) {
                    if (!ap.secured) {
                        ConnectWifiAsync(ap.ssid, "");
                    } else {
                        wifi_target_ssid_ = ap.ssid;
                        if (!wifi_pw_buf_.empty()) {
                            mbedtls_platform_zeroize(wifi_pw_buf_.data(), wifi_pw_buf_.size());
                            wifi_pw_buf_.clear();
                        }
                        pw_visible_ = false;
                        kbd_mode_ = KbdMode::kLower;
                        SetSettingsMsg(nullptr, 0);
                        ui_page_ = UiPage::kSettingsWifiKbd;
                    }
                    return;
                }
                cur_y += 62;
            }
        }
        return;
    }

    if (ui_page_ == UiPage::kSettingsWifiKbd) {
        if (x >= 16 && x <= 120 && y <= 64) {
            if (!wifi_pw_buf_.empty()) {
                mbedtls_platform_zeroize(wifi_pw_buf_.data(), wifi_pw_buf_.size());
                wifi_pw_buf_.clear();
            }
            SetSettingsMsg(nullptr, 0);
            ui_page_ = UiPage::kSettingsWifi;
            return;
        }
        if (x >= 352 && x <= 460 && y <= 64) {
            pw_visible_ = !pw_visible_;
            return;
        }
        if (x >= kKbdLeftX && x <= kKbdRightX && y >= kKbdStartY) {
            const int stride = kKbdRowH + kKbdRowGap;
            const int row = (y - kKbdStartY) / stride;
            const int rel_y = (y - kKbdStartY) % stride;
            if (row >= 0 && row < 4 && rel_y <= kKbdRowH) {
                const KbdRowView rv = GetKbdRow(static_cast<uint8_t>(kbd_mode_), row);
                float total_w = 0.0f;
                for (size_t i = 0; i < rv.count; ++i) {
                    total_w += rv.keys[i].weight;
                }
                const int avail_w = (kKbdRightX - kKbdLeftX) -
                                    static_cast<int>(rv.count - 1) * kKbdKeyGap;
                float cur_x = static_cast<float>(kKbdLeftX);
                for (size_t i = 0; i < rv.count; ++i) {
                    const float kw = (rv.keys[i].weight / total_w) * static_cast<float>(avail_w);
                    const int kx1 = static_cast<int>(cur_x);
                    const int kx2 = static_cast<int>(cur_x + kw);
                    if (x >= kx1 && x <= kx2) {
                        const char* code = rv.keys[i].code;
                        if (std::strcmp(code, "SHIFT") == 0) {
                            kbd_mode_ = (kbd_mode_ == KbdMode::kUpper) ? KbdMode::kLower
                                                                       : KbdMode::kUpper;
                        } else if (std::strcmp(code, "SYM") == 0) {
                            kbd_mode_ = KbdMode::kSymbol;
                        } else if (std::strcmp(code, "ABC") == 0) {
                            kbd_mode_ = KbdMode::kLower;
                        } else if (std::strcmp(code, "DEL") == 0) {
                            if (!wifi_pw_buf_.empty()) {
                                wifi_pw_buf_.pop_back();
                            }
                            SetSettingsMsg(nullptr, 0);
                        } else if (std::strcmp(code, "SPACE") == 0) {
                            if (wifi_pw_buf_.size() < 64) {
                                wifi_pw_buf_.push_back(' ');
                            }
                            SetSettingsMsg(nullptr, 0);
                        } else if (std::strcmp(code, "CONNECT") == 0) {
                            const size_t len = wifi_pw_buf_.size();
                            if (len > 0 && len < 8) {
                                SetSettingsMsg("密码至少需要 8 位");
                            } else {
                                ConnectWifiAsync(wifi_target_ssid_, wifi_pw_buf_);
                                if (!wifi_pw_buf_.empty()) {
                                    mbedtls_platform_zeroize(wifi_pw_buf_.data(),
                                                             wifi_pw_buf_.size());
                                    wifi_pw_buf_.clear();
                                }
                                ui_page_ = UiPage::kSettingsWifi;
                            }
                        } else {
                            if (wifi_pw_buf_.size() < 64) {
                                wifi_pw_buf_.push_back(code[0]);
                            }
                            SetSettingsMsg(nullptr, 0);
                        }
                        return;
                    }
                    cur_x += kw + static_cast<float>(kKbdKeyGap);
                }
            }
        }
    }
}

#if MOTION_RIG_IRIS_TOUCH_TEST
esp_err_t EmoteMotionDisplay::IrisPointerRpc(const esp_iris_rpc_request_t* request,
                                           uint8_t* response, size_t capacity,
                                           size_t* response_size, void* user_ctx) {
    auto* self = static_cast<EmoteMotionDisplay*>(user_ctx);
    if (request->payload_size != ESP_IRIS_POINTER_MESSAGE_SIZE ||
        capacity < ESP_IRIS_POINTER_MESSAGE_SIZE) {
        return ESP_ERR_INVALID_SIZE;
    }
    const auto* bytes = request->payload;
    const uint16_t x = bytes[2] | (bytes[3] << 8);
    const uint16_t y = bytes[4] | (bytes[5] << 8);
    if (bytes[0] > 2 || bytes[1] != 0 || bytes[6] != 0 || bytes[7] != 0 ||
        x >= self->width_ || y >= self->height_) {
        return ESP_ERR_INVALID_ARG;
    }
    const IrisPointerSample sample{x, y, bytes[0]};
    if (xQueueSend(self->iris_pointer_queue_, &sample, 0) != pdPASS) {
        return ESP_ERR_TIMEOUT;
    }
    std::memcpy(response, bytes, ESP_IRIS_POINTER_MESSAGE_SIZE);
    *response_size = ESP_IRIS_POINTER_MESSAGE_SIZE;
    return ESP_OK;
}

bool EmoteMotionDisplay::ReadIrisPointer(esp_lcd_touch_point_data_t* point, uint8_t* count,
                                        int64_t now_us) {
    if (iris_pointer_queue_ == nullptr) {
        return false;
    }
    if (xQueueReceive(iris_pointer_queue_, &iris_pointer_, 0) == pdPASS) {
        iris_pointer_expires_us_ = iris_pointer_.phase == 2 ? 0 : now_us + 2000000;
    } else if (iris_pointer_expires_us_ == 0) {
        return false;
    }
    if (now_us < iris_pointer_expires_us_) {
        point->x = iris_pointer_.x;
        point->y = iris_pointer_.y;
        *count = 1;
    } else {
        iris_pointer_expires_us_ = 0;
    }
    return true;
}
#endif

void EmoteMotionDisplay::ApplyTouchInput(int64_t now_us) {
    esp_lcd_touch_point_data_t pts[2]{};
    uint8_t count = 0;
#if MOTION_RIG_IRIS_TOUCH_TEST
    if (!ReadIrisPointer(pts, &count, now_us))
#endif
    {
        if (touch_ == nullptr || !Lock(5)) {
            return;
        }
        if (esp_lcd_touch_read_data(touch_) == ESP_OK) {
            (void)esp_lcd_touch_get_data(touch_, pts, &count, 2);
        }
        Unlock();
    }

    if (ui_page_ != UiPage::kNone) {
        if (count >= 1) {
            const int16_t tx = static_cast<int16_t>(std::clamp<uint16_t>(pts[0].x, 0, width_ - 1));
            const int16_t ty = static_cast<int16_t>(std::clamp<uint16_t>(pts[0].y, 0, height_ - 1));
            last_touch_x_ = tx;
            last_touch_y_ = ty;
            if (!was_pressed_) {
                press_start_us_ = now_us;
                press_start_x_ = tx;
                press_start_y_ = ty;
                moved_far_ = false;
                HandleSettingsTouchPress(tx, ty);
            } else {
                const int dx = tx - press_start_x_;
                const int dy = ty - press_start_y_;
                if (dx * dx + dy * dy > kTapMoveThresholdPx * kTapMoveThresholdPx) {
                    moved_far_ = true;
                }
                HandleSettingsTouchMove(tx, ty, now_us);
            }
            was_pressed_ = true;
        } else if (was_pressed_) {
            HandleSettingsTouchRelease(last_touch_x_, last_touch_y_, moved_far_, now_us);
            was_pressed_ = false;
        }
        return;
    }

    if (count >= 2) {
        walk_dragging_ = false;
        walk_last_activity_us_ = now_us;
        const float x0 = static_cast<float>(std::clamp<uint16_t>(pts[0].x, 0, width_ - 1));
        const float y0 = static_cast<float>(std::clamp<uint16_t>(pts[0].y, 0, height_ - 1));
        const float x1 = static_cast<float>(std::clamp<uint16_t>(pts[1].x, 0, width_ - 1));
        const float y1 = static_cast<float>(std::clamp<uint16_t>(pts[1].y, 0, height_ - 1));
        const float dist = std::hypotf(x1 - x0, y1 - y0);

        if (!suppress_single_touch_ && ems1_avatar_) {
            ems1_avatar_->SetPointer(static_cast<float>(last_touch_x_),
                                     static_cast<float>(last_touch_y_), false);
        }
        suppress_single_touch_ = true;
        moved_far_ = true;
        view_reset_animating_ = false;

        if (!pinch_active_) {
            if (dist >= kMinPinchDistPx) {
                pinch_active_ = true;
                pinch_start_dist_ = dist;
                pinch_start_scale_ = target_view_scale_;
            }
        } else if (dist >= kMinPinchDistPx && pinch_start_dist_ >= kMinPinchDistPx) {
            target_view_scale_ = std::clamp(pinch_start_scale_ * (dist / pinch_start_dist_),
                                            kMinViewScale, kMaxViewScale);
        }
        was_pressed_ = true;
        return;
    }

    if (count == 1) {
        if (pinch_active_) {
            pinch_active_ = false;
        }
        if (suppress_single_touch_) {
            was_pressed_ = true;
            return;
        }

        const int16_t tx = static_cast<int16_t>(std::clamp<uint16_t>(pts[0].x, 0, width_ - 1));
        const int16_t ty = static_cast<int16_t>(std::clamp<uint16_t>(pts[0].y, 0, height_ - 1));
        last_touch_x_ = tx;
        last_touch_y_ = ty;
        walk_last_activity_us_ = now_us;

        if (!was_pressed_) {
            walk_dragging_ = false;
            press_start_us_ = now_us;
            press_start_x_ = tx;
            press_start_y_ = ty;
            moved_far_ = false;
            long_press_fired_ = false;
            touch_zone_ = ClassifyTouchZone(tx, ty);
            touch_head_rub_fired_ = false;
            tickle_flee_active_ = false;
            walk_hold_extended_ = false;
            mcp_walk_arrive_action_[0] = '\0';
        } else {
            const int dx = tx - press_start_x_;
            const int dy = ty - press_start_y_;
            if (dx * dx + dy * dy > kTapMoveThresholdPx * kTapMoveThresholdPx) {
                moved_far_ = true;
            }
            if (press_start_y_ <= 52 && dy >= 52 && std::abs(dx) < 64) {
                if (ems1_avatar_) {
                    ems1_avatar_->SetPointer(static_cast<float>(tx), static_cast<float>(ty), false);
                }
                OpenSettings();
                was_pressed_ = true;
                suppress_single_touch_ = true;
                return;
            }
            if (touch_zone_ == TouchZone::kHead && !touch_head_rub_fired_ &&
                std::abs(dx) >= 14 && std::abs(dx) <= 44 && std::abs(dy) < 36) {
                touch_head_rub_fired_ = true;
                const TouchPartOp ops[] = {
                    {14, "head_y", 9.0f},
                    {13, "roll", dx >= 0 ? 0.14f : -0.14f},
                    {23, "eye_smile", 0.95f},
                    {25, "mouth_smile", 0.72f},
                    {27, "blush", 0.75f},
                };
                QueueTimedAvatarAction("idle", 0, 160, AvatarActionSource::Touch);
                ApplyTouchPartBurst(ops, std::size(ops), 1600, 180);
            }
            const bool allow_drag_walk =
                ems1_avatar_ && ems1_avatar_->has_side_walk() &&
                (walk_dragging_ ||
                 (!long_press_fired_ && !role_switching_.load() && ems1_avatar_->has_turn() &&
                  press_start_y_ > 68 && std::abs(dx) * 1.2f >= std::abs(dy) &&
                  ((touch_zone_ == TouchZone::kHead && std::abs(dx) > 44) ||
                   (touch_zone_ == TouchZone::kOutside && std::abs(dx) > kTapMoveThresholdPx) ||
                   (touch_zone_ != TouchZone::kHead && touch_zone_ != TouchZone::kOutside &&
                    (std::abs(dx) > 110 ||
                     (std::abs(dx) > kTapMoveThresholdPx && (now_us - press_start_us_) > 240000))))));
            if (allow_drag_walk) {
                walk_target_cx_ = ClampWalkCenterX(static_cast<float>(tx));
                walk_gait_mode_ = WalkGait::kAuto;
                if (!walk_dragging_) {
                    walk_dragging_ = true;
                    walk_last_touch_us_ = now_us;
                    walk_last_touch_x_ = tx;
                    walk_drag_speed_px_s_ = 0.0f;
                    dizzy_until_us_ = 0;
                    ems1_avatar_->SetPointer(static_cast<float>(tx), static_cast<float>(ty), false);
                    avatar_turn_request_.store(0);
                    QueueTimedAvatarAction("idle", 0, 120, AvatarActionSource::Touch);
                } else if (now_us > walk_last_touch_us_) {
                    const float dt_t = static_cast<float>(now_us - walk_last_touch_us_) * 1e-6f;
                    const float inst_v =
                        std::fabs(static_cast<float>(tx - walk_last_touch_x_)) / std::max(dt_t, 0.004f);
                    const float v_alpha = std::min(1.0f, dt_t * 14.0f);
                    walk_drag_speed_px_s_ += (inst_v - walk_drag_speed_px_s_) * v_alpha;
                    walk_last_touch_us_ = now_us;
                    walk_last_touch_x_ = tx;
                }
                return;
            }
            const bool hit_wardrobe =
                (WardrobeFor(active_role_id_).outfits.size() > 1 &&
                 Contains(kHomeWardrobeHit, press_start_x_, press_start_y_));
            if (!hit_wardrobe && !long_press_fired_ &&
                !moved_far_ && (now_us - press_start_us_) >= kLongPressUs) {
                long_press_fired_ = true;
                if (on_long_press_) {
                    on_long_press_();
                }
            }
        }

        if (ems1_avatar_ &&
            !(WardrobeFor(active_role_id_).outfits.size() > 1 &&
              Contains(kHomeWardrobeHit, press_start_x_, press_start_y_))) {
            ems1_avatar_->SetPointer(static_cast<float>(tx), static_cast<float>(ty), true);
        }
        was_pressed_ = true;
        return;
    }

    if (was_pressed_) {
        walk_last_activity_us_ = now_us;
        const int rel_dx = last_touch_x_ - press_start_x_;
        const int rel_dy = last_touch_y_ - press_start_y_;
        const bool is_quick_flick_spin =
            !suppress_single_touch_ && !walk_dragging_ && !long_press_fired_ &&
            touch_zone_ != TouchZone::kOutside && touch_zone_ != TouchZone::kHead &&
            (now_us - press_start_us_) <= 240000 &&
            std::abs(rel_dx) >= 44 && std::abs(rel_dy) * 1.2f < std::abs(rel_dx) &&
            ems1_avatar_ && ems1_avatar_->has_turn() && !voice_combo_active_.load() && !role_switching_.load();

        if (is_quick_flick_spin) {
            turn_yaw_ = 0.0f;
            walk_target_cx_ = view_cx_;
            dizzy_until_us_ = 0;
            if (last_spin_us_ > 0 && (now_us - last_spin_us_) <= 7000000) {
                ++recent_spin_count_;
            } else {
                recent_spin_count_ = 1;
            }
            last_spin_us_ = now_us;
            if (recent_spin_count_ >= 3) {
                dizzy_pending_after_turn_ = true;
                recent_spin_count_ = 0;
            }
            (void)RequestAvatarTurn(1);
        } else if (!suppress_single_touch_ && !long_press_fired_ && !moved_far_ && !walk_dragging_ &&
                   (now_us - press_start_us_) <= kTapMaxUs) {
            if (WardrobeFor(active_role_id_).outfits.size() > 1 &&
                Contains(kHomeWardrobeHit, press_start_x_, press_start_y_)) {
                if (Contains(kHomeWardrobeHit, last_touch_x_, last_touch_y_)) {
                    OpenWardrobe();
                }
                was_pressed_ = false;
                return;
            }
            const bool hit_gear = (press_start_x_ >= kGearHitMinX && press_start_y_ <= kGearHitMaxY);
            const bool hit_pill =
                (press_start_y_ <= 68 && press_start_x_ >= last_pill_x_ - 14 &&
                 press_start_x_ <= last_pill_x_ + last_pill_w_ + 14);
            if (hit_gear || hit_pill) {
                if (ems1_avatar_) {
                    ems1_avatar_->SetPointer(static_cast<float>(last_touch_x_),
                                             static_cast<float>(last_touch_y_), false);
                }
                OpenSettings();
                pinch_active_ = false;
                suppress_single_touch_ = false;
                was_pressed_ = false;
                return;
            }

            const bool is_zoomed = std::fabs(target_view_scale_ - kDefaultViewScale) > 0.04f;
            const bool is_closeup = view_scale_ >= 1.35f;
            const bool tap_side_walk =
                ems1_avatar_ && ems1_avatar_->has_side_walk() && touch_zone_ == TouchZone::kOutside &&
                press_start_y_ > 68 && ems1_avatar_->has_turn() && !voice_combo_active_.load() &&
                std::fabs(static_cast<float>(press_start_x_) - view_cx_) > 64.0f;

            if (is_zoomed && last_tap_us_ > 0 && (now_us - last_tap_us_) <= kDoubleTapUs) {
                target_view_scale_ = kDefaultViewScale;
                walk_target_cx_ = default_view_cx_;
                view_reset_animating_ = true;
                last_tap_us_ = 0;
            } else if (tap_side_walk) {
                last_tap_us_ = now_us;
                walk_target_cx_ = ClampWalkCenterX(static_cast<float>(press_start_x_));
                walk_gait_mode_ = WalkGait::kWalk;
                walk_hold_extended_ = false;
                QueueTimedAvatarAction("idle", 0, 120, AvatarActionSource::Touch);
            } else if (voice_combo_active_.load()) {
                turn_yaw_ = 0.0f;
                last_tap_us_ = now_us;
            } else {
                turn_yaw_ = 0.0f;
                last_tap_us_ = now_us;
                dizzy_until_us_ = 0;
                const bool is_tickle_zone =
                    (touch_zone_ == TouchZone::kTorso || touch_zone_ == TouchZone::kFaceLeft ||
                     touch_zone_ == TouchZone::kFaceCenter || touch_zone_ == TouchZone::kFaceRight);
                if (is_tickle_zone && !is_closeup) {
                    if (rapid_tap_last_us_ > 0 && (now_us - rapid_tap_last_us_) <= 650000) {
                        ++rapid_tap_count_;
                    } else {
                        rapid_tap_count_ = 1;
                    }
                    rapid_tap_last_us_ = now_us;
                } else {
                    rapid_tap_count_ = 0;
                }

                if (rapid_tap_count_ >= 5 && ems1_avatar_ && ems1_avatar_->has_side_walk() &&
                    ems1_avatar_->has_turn()) {
                    rapid_tap_count_ = 0;
                    const float target =
                        (press_start_x_ < width_ / 2) ? static_cast<float>(width_ - 92) : 92.0f;
                    walk_target_cx_ = ClampWalkCenterX(target);
                    walk_gait_mode_ = WalkGait::kRun;
                    walk_hold_extended_ = true;
                    tickle_flee_active_ = true;
                    tickle_flee_from_x_ = press_start_x_;
                    QueueTimedAvatarAction("idle", 0, 100, AvatarActionSource::Touch);
                } else if (rapid_tap_count_ >= 3) {
                    const TouchPartOp ops[] = {
                        {23, "eye_smile", 1.0f},
                        {26, "mouth_open", 0.55f},
                        {27, "blush", 0.78f},
                        {13, "roll", (rapid_tap_count_ & 1) ? 0.17f : -0.17f},
                    };
                    QueueTimedAvatarAction("groove", 1800, 160, AvatarActionSource::Touch);
                    ApplyTouchPartBurst(ops, std::size(ops), 1600, 180);
                } else if (is_closeup &&
                           (touch_zone_ == TouchZone::kHead || touch_zone_ == TouchZone::kFaceLeft ||
                            touch_zone_ == TouchZone::kFaceCenter ||
                            touch_zone_ == TouchZone::kFaceRight)) {
                    const uint8_t step = closeup_react_idx_++ % 4;
                    if (step == 0) {
                        const TouchPartOp ops[] = {
                            {24, "wink_r", 1.0f},
                            {25, "mouth_smile", 0.75f},
                            {27, "blush", 0.65f},
                            {13, "roll", -0.16f},
                        };
                        QueueTimedAvatarAction("idle", 0, 160, AvatarActionSource::Touch);
                        ApplyTouchPartBurst(ops, std::size(ops), 1600, 200);
                    } else if (step == 1) {
                        const TouchPartOp ops[] = {
                            {23, "eye_smile", 1.0f},
                            {25, "mouth_smile", 0.85f},
                            {14, "head_y", 8.5f},
                            {27, "blush", 0.50f},
                        };
                        QueueTimedAvatarAction("idle", 0, 160, AvatarActionSource::Touch);
                        ApplyTouchPartBurst(ops, std::size(ops), 1600, 200);
                    } else if (step == 2) {
                        QueueTimedAvatarAction("shy", 2200, 200, AvatarActionSource::Touch);
                    } else {
                        QueueTimedAvatarAction("surprise", 1600, 180, AvatarActionSource::Touch);
                    }
                } else if (touch_zone_ == TouchZone::kHead) {
                    if (last_head_pat_us_ > 0 && (now_us - last_head_pat_us_) <= 2600000) {
                        ++head_pat_count_;
                    } else {
                        head_pat_count_ = 1;
                    }
                    last_head_pat_us_ = now_us;
                    if (head_pat_count_ >= 2) {
                        head_pat_count_ = 0;
                        QueueTimedAvatarAction("shy", 2400, 200, AvatarActionSource::Touch);
                    } else {
                        const TouchPartOp ops[] = {
                            {14, "head_y", 9.0f},
                            {13, "roll", (tap_reaction_idx_++ & 1) ? 0.13f : -0.13f},
                            {23, "eye_smile", 0.90f},
                            {25, "mouth_smile", 0.72f},
                            {27, "blush", 0.42f},
                        };
                        QueueTimedAvatarAction("idle", 0, 160, AvatarActionSource::Touch);
                        ApplyTouchPartBurst(ops, std::size(ops), 1400, 180);
                    }
                } else if (touch_zone_ == TouchZone::kFaceLeft || touch_zone_ == TouchZone::kFaceRight) {
                    const bool left = (touch_zone_ == TouchZone::kFaceLeft);
                    const TouchPartOp ops[] = {
                        {13, "roll", left ? 0.18f : -0.18f},
                        {12, "yaw", left ? 0.28f : -0.28f},
                        {19, "squash", 0.08f},
                        {24, "wink_r", 1.0f},
                        {23, "eye_smile", 0.15f},
                        {25, "mouth_smile", 0.45f},
                        {27, "blush", 0.78f},
                    };
                    QueueTimedAvatarAction("idle", 0, 160, AvatarActionSource::Touch);
                    ApplyTouchPartBurst(ops, std::size(ops), 1350, 180);
                } else if (touch_zone_ == TouchZone::kFaceCenter) {
                    QueueTimedAvatarAction("surprise", 1800, 180, AvatarActionSource::Touch);
                } else if (touch_zone_ == TouchZone::kLower) {
                    const char* lower_action = (tap_reaction_idx_++ & 1) ? "dance_steps" : "hop";
                    QueueTimedAvatarAction(lower_action, 2600, 220, AvatarActionSource::Touch);
                } else {
#if MOTION_RIG_DAFEIYU_TURN_TEST
                    if (active_role_id_ == "dafeiyu") {
                        PlayDafeiyuTestTap();
                    } else
#endif
                    if (active_role_id_ == "lingya") {
                        const size_t tap = tap_reaction_idx_++ % (std::size(kLingyaTapClips) + 1);
                        if (tap == std::size(kLingyaTapClips)) {
                            PlayAvatarWalk(now_us);
                        } else {
                            PlayLingyaClip(kLingyaTapClips[tap], AvatarActionSource::Touch);
                        }
                    } else {
                        static constexpr const char* taps[] = {"wave", "walk", "bow", "hop"};
                        const char* tap_action = taps[tap_reaction_idx_++ % std::size(taps)];
                        if (std::strcmp(tap_action, "walk") == 0) {
                            PlayAvatarWalk(now_us);
                        } else {
                            QueueTimedAvatarAction(tap_action, 2800, 260, AvatarActionSource::Touch);
                        }
                    }
                }
            }
        }
        if (ems1_avatar_) {
            ems1_avatar_->SetPointer(static_cast<float>(last_touch_x_),
                                     static_cast<float>(last_touch_y_), false);
        }
    }

    pinch_active_ = false;
    walk_dragging_ = false;
    suppress_single_touch_ = false;
    was_pressed_ = false;
}

float EmoteMotionDisplay::ViewCenterYForScale(float scale) const {
    const float zoom_in = std::max(0.0f, scale - kDefaultViewScale);
    return default_view_cy_ + 52.0f * zoom_in;
}

void EmoteMotionDisplay::UpdateViewSmooth(float dt) {
    if (!ems1_avatar_ || !ems1_avatar_->ready()) {
        return;
    }
    const float ds = target_view_scale_ - view_scale_;
    if (std::fabs(ds) <= 0.0008f) {
        if (view_reset_animating_) {
            view_scale_ = target_view_scale_;
            view_cx_ = ClampWalkCenterX(view_cx_);
            walk_target_cx_ = ClampWalkCenterX(walk_target_cx_);
            view_cy_ = ViewCenterYForScale(view_scale_);
            view_reset_animating_ = false;
            reported_zoom_percent_.store(static_cast<int>(std::lround(view_scale_ * 100.0f)));
            ems1_avatar_->SetView(view_cx_, view_cy_ + walk_bob_y_, view_scale_);
        }
        return;
    }

    const float rate = view_reset_animating_ ? 14.0f : 24.0f;
    const float alpha = 1.0f - std::exp(-dt * rate);
    view_scale_ += ds * alpha;

    if (std::fabs(target_view_scale_ - view_scale_) < 0.001f) {
        view_scale_ = target_view_scale_;
        view_reset_animating_ = false;
    }
    view_cx_ = ClampWalkCenterX(view_cx_);
    walk_target_cx_ = ClampWalkCenterX(walk_target_cx_);
    view_cy_ = ViewCenterYForScale(view_scale_);
    reported_zoom_percent_.store(static_cast<int>(std::lround(view_scale_ * 100.0f)));
    ems1_avatar_->SetView(view_cx_, view_cy_ + walk_bob_y_, view_scale_);
}

void EmoteMotionDisplay::DrawPillBatteryRing(int pill_x, int pill_y, int pill_w, int pill_h,
                                               int pct, bool available, bool charging, float time_s,
                                               uint8_t sr, uint8_t sg, uint8_t sb) {
    if (render_fb_ == nullptr || pill_w <= 4 || pill_h <= 4) {
        return;
    }
    const float cx = static_cast<float>(pill_x) + static_cast<float>(pill_w - 1) * 0.5f;
    const float cy = static_cast<float>(pill_y) + static_cast<float>(pill_h - 1) * 0.5f;
    const float radius = static_cast<float>(pill_h - 1) * 0.5f;
    const float inner_r = radius - 3.2f;
    const float hs = std::max(0.0f, static_cast<float>(pill_w - pill_h) * 0.5f);
    constexpr float kPi = 3.14159265f;
    const float perim = 4.0f * hs + 2.0f * kPi * radius;
    const float frac = available ? (static_cast<float>(std::clamp(pct, 0, 100)) / 100.0f) : 1.0f;

    uint8_t act_r = 47, act_g = 214, act_b = 138;  // Green: >50%
    if (!available) {
        act_r = sr;
        act_g = sg;
        act_b = sb;
    } else if (pct <= 20) {  // Red: <=20%
        act_r = 255;
        act_g = 82;
        act_b = 104;
    } else if (pct <= 50) {  // Orange: 21%..50%
        act_r = 255;
        act_g = 166;
        act_b = 62;
    }
    if (available && charging) {
        const float boost = 0.80f + 0.20f * std::sin(time_s * 3.5f);
        act_r = static_cast<uint8_t>(std::clamp(static_cast<float>(act_r) * boost, 0.0f, 255.0f));
        act_g = static_cast<uint8_t>(std::clamp(static_cast<float>(act_g) * boost, 0.0f, 255.0f));
        act_b = static_cast<uint8_t>(std::clamp(static_cast<float>(act_b) * boost, 0.0f, 255.0f));
    }

    const uint8_t bg_r = 74, bg_g = 85, bg_b = 104;
    const int x_min = std::max(0, pill_x - 1);
    const int x_max = std::min(width_ - 1, pill_x + pill_w);
    const int y_min = std::max(0, pill_y - 1);
    const int y_max = std::min(height_ - 1, pill_y + pill_h);

    for (int py = y_min; py <= y_max; ++py) {
        const float dy = static_cast<float>(py) - cy;
        uint16_t* row = render_fb_ + py * width_;
        for (int px = x_min; px <= x_max; ++px) {
            const float dx = static_cast<float>(px) - cx;
            const float qx = std::clamp(dx, -hs, hs);
            const float dist = std::hypotf(dx - qx, dy);
            const float cov_out = std::clamp((radius + 0.65f) - dist, 0.0f, 1.0f);
            const float cov_in = std::clamp(dist - (inner_r - 0.65f), 0.0f, 1.0f);
            const float cov = std::min(cov_out, cov_in);
            if (cov <= 0.02f) {
                continue;
            }

            float s = 0.0f;
            if (dy < 0.0f && dx >= 0.0f && dx <= hs) {
                s = dx;
            } else if (dx > hs) {
                const float theta = std::atan2(dy, dx - hs);
                s = hs + (theta + kPi * 0.5f) * radius;
            } else if (dy >= 0.0f && dx >= -hs && dx <= hs) {
                s = hs + kPi * radius + (hs - dx);
            } else if (dx < -hs) {
                const float theta = std::atan2(dy, dx + hs);
                const float ang = (theta >= 0.0f) ? (theta - kPi * 0.5f) : (theta + kPi * 1.5f);
                s = 3.0f * hs + kPi * radius + ang * radius;
            } else {
                s = 3.0f * hs + 2.0f * kPi * radius + (hs + dx);
            }
            const float t = s / perim;
            const bool is_active = (!available) || (pct > 0 && t <= frac);
            BlendRgb565Pixel(&row[px], is_active ? act_r : bg_r, is_active ? act_g : bg_g,
                             is_active ? act_b : bg_b, cov);
        }
    }
}

void EmoteMotionDisplay::DrawGearButton(int cx, int cy, int r) {
    lv_draw_rect_dsc_init(&rect_dsc_);
    rect_dsc_.radius = LV_RADIUS_CIRCLE;
    rect_dsc_.bg_color = lv_color_make(12, 22, 40);
    rect_dsc_.bg_opa = 205;
    rect_dsc_.border_color = lv_color_make(62, 88, 130);
    rect_dsc_.border_width = 2;
    rect_dsc_.border_opa = 205;
    const lv_area_t btn_area = {cx - r, cy - r, cx + r, cy + r};
    lv_draw_rect(&hud_layer_, &rect_dsc_, &btn_area);

    lv_draw_arc_dsc_t arc_dsc;
    lv_draw_arc_dsc_init(&arc_dsc);
    arc_dsc.color = lv_color_make(220, 235, 255);
    arc_dsc.width = 2;
    arc_dsc.start_angle = 0;
    arc_dsc.end_angle = 360;
    arc_dsc.center = {cx, cy};
    arc_dsc.radius = 6;
    arc_dsc.opa = 255;
    lv_draw_arc(&hud_layer_, &arc_dsc);

    lv_draw_line_dsc_t line_dsc;
    lv_draw_line_dsc_init(&line_dsc);
    line_dsc.color = lv_color_make(220, 235, 255);
    line_dsc.width = 2;
    line_dsc.opa = 255;
    line_dsc.round_start = 1;
    line_dsc.round_end = 1;
    for (int i = 0; i < 8; ++i) {
        const float ang = static_cast<float>(i) * 0.78539816f;
        const float cs = std::cos(ang);
        const float sn = std::sin(ang);
        line_dsc.p1 = {static_cast<lv_value_precise_t>(cx + cs * 6.5f),
                       static_cast<lv_value_precise_t>(cy + sn * 6.5f)};
        line_dsc.p2 = {static_cast<lv_value_precise_t>(cx + cs * 9.5f),
                       static_cast<lv_value_precise_t>(cy + sn * 9.5f)};
        lv_draw_line(&hud_layer_, &line_dsc);
    }
}

void EmoteMotionDisplay::DrawWardrobeIcon(int x, int y, lv_color_t color) {
    constexpr lv_point_t hanger[] = {
        {-3, -5}, {-2, -7}, {1, -8}, {4, -6}, {3, -4}, {0, -2},
        {-10, 4}, {-10, 7}, {10, 7}, {10, 4}, {0, -2},
    };
    lv_draw_line_dsc_t line;
    lv_draw_line_dsc_init(&line);
    line.color = color;
    line.width = 2;
    line.round_start = 1;
    line.round_end = 1;
    const auto segment = [&](lv_point_t a, lv_point_t b) {
        line.p1 = {static_cast<lv_value_precise_t>(x + a.x),
                   static_cast<lv_value_precise_t>(y + a.y)};
        line.p2 = {static_cast<lv_value_precise_t>(x + b.x),
                   static_cast<lv_value_precise_t>(y + b.y)};
        lv_draw_line(&hud_layer_, &line);
    };
    for (size_t i = 1; i < std::size(hanger); ++i) {
        segment(hanger[i - 1], hanger[i]);
    }
    segment({6, -8}, {12, -8});
    segment({9, -11}, {9, -5});
}

void EmoteMotionDisplay::DrawWardrobeButton(const lv_font_t* font, const lv_area_t& area,
                                            const char* text) {
    const lv_color_t ink = lv_color_make(255, 231, 208);
    lv_draw_rect_dsc_init(&rect_dsc_);
    rect_dsc_.radius = LV_RADIUS_CIRCLE;
    rect_dsc_.bg_color = lv_color_make(56, 34, 50);
    rect_dsc_.bg_opa = LV_OPA_COVER;
    rect_dsc_.border_color = lv_color_make(230, 170, 120);
    rect_dsc_.border_opa = LV_OPA_COVER;
    rect_dsc_.border_width = 1;
    lv_draw_rect(&hud_layer_, &rect_dsc_, &area);

    const int cy = (area.y1 + area.y2) / 2;
    DrawWardrobeIcon(area.x1 + 19, cy, lv_color_make(248, 197, 138));
    lv_draw_label_dsc_init(&label_dsc_);
    label_dsc_.font = font;
    label_dsc_.color = ink;
    label_dsc_.opa = LV_OPA_COVER;
    label_dsc_.align = LV_TEXT_ALIGN_CENTER;
    label_dsc_.text = text;
    const int y = cy - LabelInkCenterY(text, font);
    const lv_area_t bounds{area.x1 + 34, y, area.x2 - 6, y + font->line_height - 1};
    lv_draw_label(&hud_layer_, &label_dsc_, &bounds);
}

void EmoteMotionDisplay::PrepareHomeWardrobeButton(const lv_font_t* font) {
    if (!home_wardrobe_dirty_) {
        return;
    }
    constexpr int width = kHomeWardrobeButton.x2 - kHomeWardrobeButton.x1 + 1;
    constexpr int height = kHomeWardrobeButton.y2 - kHomeWardrobeButton.y1 + 1;
    const size_t stride = lv_draw_buf_width_to_stride(width, LV_COLOR_FORMAT_ARGB8888);
    if (!home_wardrobe_pixels_) {
        home_wardrobe_pixels_.reset(
            heap_caps_aligned_alloc(16, stride * height, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (!home_wardrobe_pixels_) {
            return;
        }
    }
    auto* canvas = lv_canvas_create(lv_display_get_screen_active(lv_disp_));
    if (!canvas) {
        return;
    }
    // Rendering the same curved border and line art once keeps it off the avatar hot path.
    lv_image_cache_drop(&home_wardrobe_image_);
    lv_canvas_set_buffer(canvas, home_wardrobe_pixels_.get(), width, height,
                         LV_COLOR_FORMAT_ARGB8888);
    lv_canvas_fill_bg(canvas, lv_color_black(), LV_OPA_TRANSP);
    lv_canvas_init_layer(canvas, &hud_layer_);
    const lv_area_t local{0, 0, width - 1, height - 1};
    DrawWardrobeButton(font, local, "换装");
    lv_canvas_finish_layer(canvas, &hud_layer_);
    home_wardrobe_image_ = *lv_canvas_get_image(canvas);
    home_wardrobe_image_.header.flags &= LV_IMAGE_FLAGS_PREMULTIPLIED;
    lv_obj_delete(canvas);
    home_wardrobe_dirty_ = false;
}

void EmoteMotionDisplay::DrawOverlayHud(float time_s, int64_t now_us) {
    if (hud_canvas_ == nullptr || font_mutex_ == nullptr) {
        return;
    }

    auto state = static_cast<BadgeState>(badge_state_.load());
    bool is_alert = false;
    int64_t set_us = 0;
    int64_t expire_us = 0;

    portENTER_CRITICAL(&state_mux_);
    CopyUtf8Trunc(hud_label_buf_, sizeof(hud_label_buf_), status_label_);
    CopyUtf8Trunc(hud_banner_buf_, sizeof(hud_banner_buf_), banner_text_);
    is_alert = banner_is_alert_;
    set_us = banner_set_us_;
    expire_us = banner_expire_us_;
    portEXIT_CRITICAL(&state_mux_);

    if (hud_banner_buf_[0] != '\0' && expire_us > 0 && now_us >= expire_us) {
        ClearBannerText();
        hud_banner_buf_[0] = '\0';
    }
    if (hud_banner_buf_[0] == '\0' && (state == BadgeState::kWifiConfig || state == BadgeState::kAlert)) {
        CopyUtf8Trunc(hud_banner_buf_, sizeof(hud_banner_buf_),
                      state == BadgeState::kWifiConfig ? "Wi-Fi Setup AP" : "Check device status");
    }

#if MOTION_RIG_S31_BENCH
    if (bench::verify) {
        time_s = bench::frame * .025f;
        state = BadgeState::kIdle;
        CopyUtf8Trunc(hud_label_buf_, sizeof(hud_label_buf_), "Ready");
        hud_banner_buf_[0] = 0;
    }
#endif
    uint8_t r = 86, g = 210, b = 195;
    float pulse = 0.72f + 0.18f * std::sin(time_s * 2.0f);
    switch (state) {
        case BadgeState::kIdle:
            r = 86; g = 210; b = 195;
            pulse = 0.65f + 0.20f * std::sin(time_s * 1.8f);
            break;
        case BadgeState::kConnecting:
            r = 90; g = 180; b = 255;
            pulse = 0.70f + 0.28f * std::sin(time_s * 5.0f);
            break;
        case BadgeState::kListening:
            r = 52; g = 240; b = 178;
            pulse = 0.78f + 0.22f * std::sin(time_s * 6.0f);
            break;
        case BadgeState::kSpeaking:
            r = 255; g = 138; b = 92;
            pulse = 0.80f + 0.20f * std::sin(time_s * 8.0f);
            break;
        case BadgeState::kWifiConfig:
            r = 255; g = 192; b = 56;
            pulse = 0.75f + 0.25f * std::sin(time_s * 4.5f);
            break;
        case BadgeState::kUpdating:
            r = 178; g = 132; b = 255;
            pulse = 0.75f + 0.25f * std::sin(time_s * 4.0f);
            break;
        case BadgeState::kAlert:
            r = 255; g = 82; b = 104;
            pulse = 0.78f + 0.22f * std::sin(time_s * 6.0f);
            break;
    }

    if (xSemaphoreTake(font_mutex_, pdMS_TO_TICKS(20)) != pdTRUE) {
        return;
    }

    const lv_font_t* font = (text_font_ != nullptr && text_font_->font() != nullptr)
                                ? text_font_->font()
                                : &BUILTIN_TEXT_FONT;

    const bool show_wardrobe = (WardrobeFor(active_role_id_).outfits.size() > 1);
    if (show_wardrobe) {
        PrepareHomeWardrobeButton(font);
    }
    lv_canvas_init_layer(hud_canvas_, &hud_layer_);

    // The pill and the settings button share an exact pixel centerline.
    constexpr int kLabelMaxWidth = 148;
    constexpr int kLabelInset = 26;
    FitUtf8ToLines(hud_label_buf_, sizeof(hud_label_buf_), font, kLabelMaxWidth, 0, 1);
    lv_point_t label_sz{};
    lv_text_get_size(&label_sz, hud_label_buf_, font, 0, 0, kLabelMaxWidth, LV_TEXT_FLAG_EXPAND);
    const int label_w = std::clamp<int>(label_sz.x, 0, kLabelMaxWidth);
    const int pill_h = std::clamp<int>(font->line_height + 10, 33, 37) | 1;
    const int pill_w = std::max(112, label_w + 2 * kLabelInset);
    const int pill_x = (width_ - pill_w) / 2;
    const int pill_y = kTopHudCenterY - pill_h / 2;
    last_pill_x_ = pill_x;
    last_pill_w_ = pill_w;

    lv_draw_rect_dsc_init(&rect_dsc_);
    rect_dsc_.radius = LV_RADIUS_CIRCLE;
    rect_dsc_.bg_color = lv_color_make(12, 22, 40);
    rect_dsc_.bg_opa = 215;
    rect_dsc_.border_width = 0;
    const lv_area_t pill_area = {pill_x + 2, pill_y + 2, pill_x + pill_w - 3,
                                 pill_y + pill_h - 3};
    lv_draw_rect(&hud_layer_, &rect_dsc_, &pill_area);

    const int dot_cx = pill_x + 16;
    const int dot_cy = kTopHudCenterY;
    const int dot_r = 4;
    lv_draw_rect_dsc_init(&rect_dsc_);
    rect_dsc_.radius = LV_RADIUS_CIRCLE;
    rect_dsc_.bg_color = lv_color_make(r, g, b);
    rect_dsc_.bg_opa = static_cast<lv_opa_t>(std::clamp(pulse * 255.0f, 0.0f, 255.0f));
    const lv_area_t dot_area = {dot_cx - dot_r, dot_cy - dot_r, dot_cx + dot_r, dot_cy + dot_r};
    lv_draw_rect(&hud_layer_, &rect_dsc_, &dot_area);

    lv_draw_label_dsc_init(&label_dsc_);
    label_dsc_.font = font;
    label_dsc_.color = lv_color_make(240, 248, 255);
    label_dsc_.opa = 255;
    label_dsc_.align = LV_TEXT_ALIGN_CENTER;
    label_dsc_.text = hud_label_buf_;
    const int label_y = kTopHudCenterY - LabelInkCenterY(hud_label_buf_, font);
    const lv_area_t label_area = {pill_x + kLabelInset, label_y, pill_x + pill_w - kLabelInset - 1,
                                  label_y + font->line_height - 1};
    lv_draw_label(&hud_layer_, &label_dsc_, &label_area);

    // Top-right Settings entry inside 60px rounded corner
    DrawGearButton(kGearCenterX, kTopHudCenterY, kGearRadius);
    if (show_wardrobe) {
        if (home_wardrobe_image_.data) {
            lv_draw_image_dsc_t image;
            lv_draw_image_dsc_init(&image);
            image.src = &home_wardrobe_image_;
            lv_draw_image(&hud_layer_, &image, &kHomeWardrobeButton);
        } else {
            DrawWardrobeButton(font, kHomeWardrobeButton, "换装");
        }
    }

    // 2. Bottom safe-area single-line scrolling pill
    if (hud_banner_buf_[0] != '\0') {
        constexpr int kMaxBannerTextW = 264;
        constexpr int kMarqueeGapPx = 56;
        constexpr int64_t kDwellUs = 1000000;
        constexpr float kScrollPxPerSec = 52.0f;

        lv_point_t banner_sz{};
        lv_text_get_size(&banner_sz, hud_banner_buf_, font, 0, 0,
                         LV_COORD_MAX, LV_TEXT_FLAG_EXPAND);

        const bool need_scroll = (banner_sz.x > kMaxBannerTextW);
        const int box_w = need_scroll ? (kMaxBannerTextW + 28)
                                      : std::clamp<int>(banner_sz.x + 28, 120, kMaxBannerTextW + 28);
        const int box_h = std::clamp<int>(font->line_height + 8, 28, 34);
        const int box_x = (width_ - box_w) / 2;
        const int box_y = 412;

        lv_draw_rect_dsc_init(&rect_dsc_);
        rect_dsc_.radius = LV_RADIUS_CIRCLE;
        rect_dsc_.bg_color = is_alert ? lv_color_make(58, 16, 28) : lv_color_make(12, 22, 42);
        rect_dsc_.bg_opa = 205;
        rect_dsc_.border_color = is_alert ? lv_color_make(255, 96, 112) : lv_color_make(115, 200, 255);
        rect_dsc_.border_width = 1;
        rect_dsc_.border_opa = 155;
        const lv_area_t box_area = {box_x, box_y, box_x + box_w - 1, box_y + box_h - 1};
        lv_draw_rect(&hud_layer_, &rect_dsc_, &box_area);

        lv_draw_label_dsc_init(&label_dsc_);
        label_dsc_.font = font;
        label_dsc_.color = is_alert ? lv_color_make(255, 224, 228) : lv_color_make(240, 248, 255);
        label_dsc_.opa = 255;
        label_dsc_.flag = LV_TEXT_FLAG_EXPAND;
        label_dsc_.text = hud_banner_buf_;

        const int text_y = box_y + (box_h - font->line_height) / 2;
        const int clip_x1 = box_x + 14;
        const int clip_x2 = box_x + box_w - 15;
        const lv_area_t prev_clip = hud_layer_._clip_area;
        const lv_area_t text_clip = {clip_x1, box_y + 2, clip_x2, box_y + box_h - 3};
        hud_layer_._clip_area = text_clip;

        if (!need_scroll) {
            label_dsc_.align = LV_TEXT_ALIGN_CENTER;
            const lv_area_t text_area = {clip_x1, text_y, clip_x2, text_y + font->line_height};
            lv_draw_label(&hud_layer_, &label_dsc_, &text_area);
        } else {
            label_dsc_.align = LV_TEXT_ALIGN_LEFT;
            const int period = banner_sz.x + kMarqueeGapPx;
            int offset_px = 0;
            if (set_us > 0 && now_us > set_us + kDwellUs) {
                const float scroll_s = static_cast<float>(now_us - set_us - kDwellUs) * 1e-6f;
                offset_px = static_cast<int>(scroll_s * kScrollPxPerSec) % period;
            }
            const int x1 = clip_x1 - offset_px;
            const lv_area_t first_area = {x1, text_y, x1 + banner_sz.x + 8, text_y + font->line_height};
            lv_draw_label(&hud_layer_, &label_dsc_, &first_area);

            const int x2 = x1 + period;
            if (x2 <= clip_x2) {
                const lv_area_t second_area = {x2, text_y, x2 + banner_sz.x + 8, text_y + font->line_height};
                lv_draw_label(&hud_layer_, &label_dsc_, &second_area);
            }
        }
        hud_layer_._clip_area = prev_clip;
    }

    lv_canvas_finish_layer(hud_canvas_, &hud_layer_);
    xSemaphoreGive(font_mutex_);

    // Draw smooth perimeter battery ring around the status pill
#if MOTION_RIG_S31_BENCH
    if (bench::verify) {
        DrawPillBatteryRing(pill_x, pill_y, pill_w, pill_h, 75, true, false, time_s, r, g, b);
        return;
    }
#endif
    DrawPillBatteryRing(pill_x, pill_y, pill_w, pill_h, battery_level_.load(),
                        battery_available_.load(), battery_charging_.load(), time_s, r, g, b);
}

void EmoteMotionDisplay::DrawSettingsOverlay(int64_t now_us) {
    if (hud_canvas_ == nullptr || font_mutex_ == nullptr || render_fb_ == nullptr) {
        return;
    }
    if (settings_msg_expire_us_ > 0 && now_us >= settings_msg_expire_us_) {
        settings_msg_.clear();
        settings_msg_expire_us_ = 0;
    }

    const uint16_t bg_565 =
        ui_page_ == UiPage::kSettingsWardrobe ? MakeRgb565(24, 18, 28) : MakeRgb565(13, 21, 39);
    std::fill_n(render_fb_, static_cast<size_t>(width_) * static_cast<size_t>(height_), bg_565);

    if (xSemaphoreTake(font_mutex_, pdMS_TO_TICKS(20)) != pdTRUE) {
        return;
    }
    const lv_font_t* font = (text_font_ != nullptr && text_font_->font() != nullptr)
                                ? text_font_->font()
                                : &BUILTIN_TEXT_FONT;
    lv_canvas_init_layer(hud_canvas_, &hud_layer_);

    switch (ui_page_) {
        case UiPage::kSettingsHome:
            DrawSettingsHome(font);
            break;
        case UiPage::kSettingsGuide:
            DrawSettingsGuide(font);
            break;
        case UiPage::kSettingsRoles:
            DrawSettingsRoles(font);
            break;
        case UiPage::kSettingsWardrobe:
            DrawSettingsWardrobe(font);
            break;
        case UiPage::kSettingsWifi:
            DrawSettingsWifi(font);
            break;
        case UiPage::kSettingsWifiKbd:
            DrawSettingsWifiKbd(font);
            break;
        default:
            break;
    }
    if (role_switching_.load()) {
        DrawRoleSwitchModal(font);
    }

    lv_canvas_finish_layer(hud_canvas_, &hud_layer_);
    xSemaphoreGive(font_mutex_);
}

void EmoteMotionDisplay::DrawRoleSwitchModal(const lv_font_t* font) {
    // Dim settings background
    lv_draw_rect_dsc_init(&rect_dsc_);
    rect_dsc_.radius = 0;
    rect_dsc_.bg_color = lv_color_make(6, 10, 20);
    rect_dsc_.bg_opa = 185;
    rect_dsc_.border_width = 0;
    const lv_area_t scrim = {0, 0, width_ - 1, height_ - 1};
    lv_draw_rect(&hud_layer_, &rect_dsc_, &scrim);

    // Target role accent color
    uint8_t ar = 72, ag = 228, ab = 198;
    if (role_switch_target_id_ == "lingya") {
        ar = 136; ag = 230; ab = 184;
    } else if (role_switch_target_id_ == "lili") {
        ar = 255; ag = 178; ab = 96;
    }

    // Centered modal card
    lv_draw_rect_dsc_init(&rect_dsc_);
    rect_dsc_.radius = 20;
    rect_dsc_.bg_color = lv_color_make(18, 30, 54);
    rect_dsc_.bg_opa = 250;
    rect_dsc_.border_color = lv_color_make(68, 104, 160);
    rect_dsc_.border_width = 1;
    rect_dsc_.border_opa = 255;
    const lv_area_t card = {56, 158, 424, 322};
    lv_draw_rect(&hud_layer_, &rect_dsc_, &card);

    char title_buf[64] = {};
    std::snprintf(title_buf, sizeof(title_buf), "正在切换 · %s",
                  role_switch_target_name_.empty() ? "新角色" : role_switch_target_name_.c_str());
    lv_draw_label_dsc_init(&label_dsc_);
    label_dsc_.font = font;
    label_dsc_.color = lv_color_make(242, 247, 255);
    label_dsc_.opa = 255;
    label_dsc_.align = LV_TEXT_ALIGN_CENTER;
    label_dsc_.text_local = 1;
    label_dsc_.text = title_buf;
    const lv_area_t title_a = {74, 182, 406, 182 + font->line_height};
    lv_draw_label(&hud_layer_, &label_dsc_, &title_a);

    const uint8_t stage = role_switch_stage_.load();
    const char* stage_text = "准备切换资源...";
    if (stage == 2) {
        stage_text = "正在加载角色模型...";
    } else if (stage == 3) {
        stage_text = "正在加载转身材质...";
    } else if (stage >= 4) {
        stage_text = role_switch_failed_.load() ? "加载失败，正在恢复..." : "切换完成";
    }

    label_dsc_.color = lv_color_make(166, 192, 232);
    label_dsc_.align = LV_TEXT_ALIGN_LEFT;
    label_dsc_.text = stage_text;
    const lv_area_t stage_a = {84, 224, 326, 224 + font->line_height};
    lv_draw_label(&hud_layer_, &label_dsc_, &stage_a);

    const int disp_pct = std::clamp<int>(static_cast<int>(role_switch_visual_pct_ + 0.5f), 0, 100);
    char pct_buf[16] = {};
    std::snprintf(pct_buf, sizeof(pct_buf), "%d%%", disp_pct);
    label_dsc_.color = lv_color_make(ar, ag, ab);
    label_dsc_.align = LV_TEXT_ALIGN_RIGHT;
    label_dsc_.text = pct_buf;
    const lv_area_t pct_a = {326, 224, 396, 224 + font->line_height};
    lv_draw_label(&hud_layer_, &label_dsc_, &pct_a);

    // Progress bar track
    const int bx1 = 84;
    const int bx2 = 396;
    const int by1 = 262;
    const int by2 = 278;
    lv_draw_rect_dsc_init(&rect_dsc_);
    rect_dsc_.radius = LV_RADIUS_CIRCLE;
    rect_dsc_.bg_color = lv_color_make(30, 48, 82);
    rect_dsc_.bg_opa = 255;
    rect_dsc_.border_width = 0;
    const lv_area_t track = {bx1, by1, bx2, by2};
    lv_draw_rect(&hud_layer_, &rect_dsc_, &track);

    const int fill_w = std::max(14, ((bx2 - bx1) * disp_pct) / 100);
    if (disp_pct > 0) {
        lv_draw_rect_dsc_init(&rect_dsc_);
        rect_dsc_.radius = LV_RADIUS_CIRCLE;
        rect_dsc_.bg_color = lv_color_make(ar, ag, ab);
        rect_dsc_.bg_opa = 255;
        rect_dsc_.border_width = 0;
        const lv_area_t fill = {bx1, by1, std::min(bx2, bx1 + fill_w), by2};
        lv_draw_rect(&hud_layer_, &rect_dsc_, &fill);
    }

    label_dsc_.color = lv_color_make(136, 160, 198);
    label_dsc_.align = LV_TEXT_ALIGN_CENTER;
    label_dsc_.text = "切换期间请稍候";
    const lv_area_t foot_a = {74, 290, 406, 290 + font->line_height};
    lv_draw_label(&hud_layer_, &label_dsc_, &foot_a);
}

void EmoteMotionDisplay::DrawBackArrowButton() {
    lv_draw_rect_dsc_init(&rect_dsc_);
    rect_dsc_.radius = LV_RADIUS_CIRCLE;
    rect_dsc_.bg_color = lv_color_make(23, 36, 63);
    rect_dsc_.bg_opa = 255;
    rect_dsc_.border_color = lv_color_make(53, 76, 115);
    rect_dsc_.border_width = 1;
    rect_dsc_.border_opa = 255;
    const lv_area_t back_area = {28, 20, 86, 54};
    lv_draw_rect(&hud_layer_, &rect_dsc_, &back_area);

    lv_draw_line_dsc_t arrow_dsc;
    lv_draw_line_dsc_init(&arrow_dsc);
    arrow_dsc.color = lv_color_make(228, 238, 255);
    arrow_dsc.width = 2;
    arrow_dsc.opa = 255;
    arrow_dsc.round_start = 1;
    arrow_dsc.round_end = 1;
    arrow_dsc.p1 = {48, 37};
    arrow_dsc.p2 = {66, 37};
    lv_draw_line(&hud_layer_, &arrow_dsc);
    arrow_dsc.p1 = {55, 30};
    arrow_dsc.p2 = {48, 37};
    lv_draw_line(&hud_layer_, &arrow_dsc);
    arrow_dsc.p1 = {55, 44};
    arrow_dsc.p2 = {48, 37};
    lv_draw_line(&hud_layer_, &arrow_dsc);
}

void EmoteMotionDisplay::DrawSettingsHeader(const lv_font_t* font, const char* title) {
    DrawBackArrowButton();

    lv_draw_label_dsc_init(&label_dsc_);
    label_dsc_.font = font;
    label_dsc_.color = lv_color_make(242, 247, 255);
    label_dsc_.opa = 255;
    label_dsc_.align = LV_TEXT_ALIGN_CENTER;
    label_dsc_.text = title;
    const lv_area_t title_area = {140, 24, 340, 24 + font->line_height};
    lv_draw_label(&hud_layer_, &label_dsc_, &title_area);

    lv_draw_rect_dsc_init(&rect_dsc_);
    rect_dsc_.radius = 0;
    rect_dsc_.bg_color = lv_color_make(35, 51, 84);
    rect_dsc_.bg_opa = 255;
    rect_dsc_.border_width = 0;
    const lv_area_t div_area = {28, 64, 452, 65};
    lv_draw_rect(&hud_layer_, &rect_dsc_, &div_area);
}

void EmoteMotionDisplay::DrawSettingsCard(int y1, int y2) {
    lv_draw_rect_dsc_init(&rect_dsc_);
    rect_dsc_.radius = 16;
    rect_dsc_.bg_color = lv_color_make(21, 34, 59);
    rect_dsc_.bg_opa = 255;
    rect_dsc_.border_color = lv_color_make(38, 58, 96);
    rect_dsc_.border_width = 1;
    rect_dsc_.border_opa = 255;
    const lv_area_t card_area = {kSettingsX1, y1, kSettingsX2, y2};
    lv_draw_rect(&hud_layer_, &rect_dsc_, &card_area);
}

void EmoteMotionDisplay::DrawSettingsHome(const lv_font_t* font) {
    DrawSettingsHeader(font, "设置");

    auto draw_slider_card = [&](int y1, int y2, const char* title, int pct, int min_v, int max_v) {
        DrawSettingsCard(y1, y2);

        lv_draw_label_dsc_init(&label_dsc_);
        label_dsc_.font = font;
        label_dsc_.color = lv_color_make(230, 240, 255);
        label_dsc_.opa = 255;
        label_dsc_.align = LV_TEXT_ALIGN_LEFT;
        label_dsc_.text_local = 1;
        label_dsc_.text = title;
        const lv_area_t lbl_a = {42, y1 + 10, 220, y1 + 10 + font->line_height};
        lv_draw_label(&hud_layer_, &label_dsc_, &lbl_a);

        char val_buf[16] = {};
        std::snprintf(val_buf, sizeof(val_buf), "%d%%", pct);
        label_dsc_.color = lv_color_make(142, 229, 220);
        label_dsc_.align = LV_TEXT_ALIGN_RIGHT;
        label_dsc_.text_local = 1;
        label_dsc_.text = val_buf;
        const lv_area_t val_a = {320, y1 + 10, 436, y1 + 10 + font->line_height};
        lv_draw_label(&hud_layer_, &label_dsc_, &val_a);

        const int ty1 = y1 + kSliderTrackOffsetY;
        const int ty2 = ty1 + 8;
        lv_draw_rect_dsc_init(&rect_dsc_);
        rect_dsc_.radius = LV_RADIUS_CIRCLE;
        rect_dsc_.bg_color = lv_color_make(42, 58, 90);
        rect_dsc_.bg_opa = 255;
        rect_dsc_.border_width = 0;
        const lv_area_t track_a = {kSliderTrackX1, ty1, kSliderTrackX2, ty2};
        lv_draw_rect(&hud_layer_, &rect_dsc_, &track_a);

        const int span = std::max(1, max_v - min_v);
        const int fill_w = ((std::clamp(pct, min_v, max_v) - min_v) *
                            (kSliderTrackX2 - kSliderTrackX1)) /
                           span;
        const int fill_x2 = std::max(kSliderTrackX1 + 6, kSliderTrackX1 + fill_w);
        rect_dsc_.bg_color = lv_color_make(47, 214, 138);
        const lv_area_t fill_a = {kSliderTrackX1, ty1, fill_x2, ty2};
        lv_draw_rect(&hud_layer_, &rect_dsc_, &fill_a);

        const int knob_x = kSliderTrackX1 + fill_w;
        const int knob_y = (ty1 + ty2) / 2;
        rect_dsc_.bg_color = lv_color_make(240, 248, 255);
        rect_dsc_.border_color = lv_color_make(47, 214, 138);
        rect_dsc_.border_width = 2;
        rect_dsc_.border_opa = 255;
        const lv_area_t knob_a = {knob_x - 9, knob_y - 9, knob_x + 9, knob_y + 9};
        lv_draw_rect(&hud_layer_, &rect_dsc_, &knob_a);
    };

    draw_slider_card(kVolumeRow.top, kVolumeRow.bottom, "音量", volume_percent_.load(), 0, 100);
    draw_slider_card(kBrightnessRow.top, kBrightnessRow.bottom, "亮度", brightness_percent_.load(), 10, 100);

    auto draw_nav_card = [&](int y1, int y2, const char* title, const char* right_text) {
        DrawSettingsCard(y1, y2);

        const int ty = y1 + ((y2 - y1) - font->line_height) / 2;
        lv_draw_label_dsc_init(&label_dsc_);
        label_dsc_.font = font;
        label_dsc_.color = lv_color_make(230, 240, 255);
        label_dsc_.opa = 255;
        label_dsc_.align = LV_TEXT_ALIGN_LEFT;
        label_dsc_.text_local = 1;
        label_dsc_.text = title;
        const lv_area_t left_a = {42, ty, 200, ty + font->line_height};
        lv_draw_label(&hud_layer_, &label_dsc_, &left_a);

        char right_buf[48] = {};
        std::snprintf(right_buf, sizeof(right_buf), "%s  >", right_text);
        label_dsc_.color = lv_color_make(155, 180, 220);
        label_dsc_.align = LV_TEXT_ALIGN_RIGHT;
        label_dsc_.text_local = 1;
        label_dsc_.text = right_buf;
        const lv_area_t right_a = {200, ty, 436, ty + font->line_height};
        lv_draw_label(&hud_layer_, &label_dsc_, &right_a);
    };

    const char* role_name = "大肥鱼";
    for (const auto& role : kRoleOptions) {
        if (active_role_id_ == role.id) {
            role_name = role.name;
            break;
        }
    }
    draw_nav_card(kRolesRow.top, kRolesRow.bottom, "切换角色", role_name);

    char wifi_label[40] = {};
    {
        std::lock_guard<std::mutex> lock(wifi_ui_mutex_);
        if (!wifi_connected_ssid_.empty()) {
            CopyUtf8Trunc(wifi_label, sizeof(wifi_label), wifi_connected_ssid_.c_str());
        } else {
            CopyUtf8Trunc(wifi_label, sizeof(wifi_label), "未连接");
        }
    }
    draw_nav_card(kWifiRow.top, kWifiRow.bottom, "Wi-Fi 网络", wifi_label);
    draw_nav_card(kGuideRow.top, kGuideRow.bottom, "操作指南", "");

    char footer_buf[64] = {};
    if (!settings_msg_.empty()) {
        CopyUtf8Trunc(footer_buf, sizeof(footer_buf), settings_msg_.c_str());
    } else if (battery_available_.load()) {
        std::snprintf(footer_buf, sizeof(footer_buf), "当前电量 %d%%%s",
                      battery_level_.load(), battery_charging_.load() ? "（充电中）" : "");
    }
    lv_draw_label_dsc_init(&label_dsc_);
    label_dsc_.font = font;
    label_dsc_.color = lv_color_make(143, 167, 206);
    label_dsc_.opa = 255;
    label_dsc_.align = LV_TEXT_ALIGN_CENTER;
    label_dsc_.text_local = 1;
    label_dsc_.text = footer_buf;
    const lv_area_t foot_a = {40, 426, 440, 426 + font->line_height};
    lv_draw_label(&hud_layer_, &label_dsc_, &foot_a);
}

void EmoteMotionDisplay::DrawSettingsGuide(const lv_font_t* font) {
    DrawSettingsHeader(font, "操作指南");
    struct GuideSection {
        SettingsRow row;
        const char* title;
        const char* detail;
        bool link;
    };
    static constexpr GuideSection sections[] = {
        {kGuideSectionRows[0], "语音对话",
         "点按顶部 AI 键，或说「你好小智」。\n也可长按主屏幕开始对话。", false},
        {kGuideSectionRows[1], "触摸角色",
         "轻点角色切动作，左右滑或点地面跟手走动（慢拖走、快拖跑）。\n松手回正，静置 5 秒自动走回原位。", false},
        {kGuideSectionRows[2], "缩放画面", "双指捏合缩放，双击恢复默认大小。", false},
        {kGuideRolesRow, "更换角色", "选择角色，加载完成后即可互动。", true},
        {kGuideWifiRow, "切换 Wi-Fi", "点选目标热点，等待连接成功。", true},
    };

    for (const auto& section : sections) {
        const int y = section.row.top;
        DrawSettingsCard(y, section.row.bottom);

        lv_draw_label_dsc_init(&label_dsc_);
        label_dsc_.font = font;
        label_dsc_.color = lv_color_make(230, 240, 255);
        label_dsc_.opa = 255;
        label_dsc_.text = section.title;
        const lv_area_t title_area = {42, y + 6, 402, y + 6 + font->line_height};
        lv_draw_label(&hud_layer_, &label_dsc_, &title_area);

        label_dsc_.color = lv_color_make(155, 180, 220);
        label_dsc_.text = section.detail;
        const lv_area_t detail_area = {42, y + 30, 417, section.row.bottom - 6};
        lv_draw_label(&hud_layer_, &label_dsc_, &detail_area);
        if (section.link) {
            const int arrow_y = y + (section.row.bottom - y - font->line_height) / 2;
            label_dsc_.align = LV_TEXT_ALIGN_RIGHT;
            label_dsc_.text = ">";
            const lv_area_t arrow_area = {418, arrow_y, 436, arrow_y + font->line_height};
            lv_draw_label(&hud_layer_, &label_dsc_, &arrow_area);
        }
    }
}

void EmoteMotionDisplay::DrawSettingsRoles(const lv_font_t* font) {
    // Header
    DrawBackArrowButton();

    lv_draw_label_dsc_init(&label_dsc_);
    label_dsc_.font = font;
    label_dsc_.color = lv_color_make(242, 247, 255);
    label_dsc_.opa = 255;
    label_dsc_.align = LV_TEXT_ALIGN_CENTER;
    label_dsc_.text = "角色选择";
    const lv_area_t title_a = {145, 24, 302, 24 + font->line_height};
    lv_draw_label(&hud_layer_, &label_dsc_, &title_a);

    if (WardrobeFor(active_role_id_).outfits.size() > 1) {
        DrawWardrobeButton(font, kWardrobeEntry, "角色换装");
    }

    lv_draw_rect_dsc_init(&rect_dsc_);
    rect_dsc_.radius = 0;
    rect_dsc_.bg_color = lv_color_make(35, 51, 84);
    rect_dsc_.bg_opa = 255;
    rect_dsc_.border_width = 0;
    const lv_area_t div_area = {28, 64, 452, 65};
    lv_draw_rect(&hud_layer_, &rect_dsc_, &div_area);

    const lv_area_t prev_clip = hud_layer_._clip_area;
    const lv_area_t list_clip = {20, 72, 460, 424};
    hud_layer_._clip_area = list_clip;

    const int count = static_cast<int>(kRoleOptions.size());
    for (int i = 0; i < count; ++i) {
        const auto& role = kRoleOptions[i];
        const int y1 = 78 + i * 74 - roles_scroll_y_;
        const int y2 = y1 + 64;
        if (y2 < 72 || y1 > 424) {
            continue;
        }
        const bool selected = (active_role_id_ == role.id);

        lv_draw_rect_dsc_init(&rect_dsc_);
        rect_dsc_.radius = 16;
        rect_dsc_.bg_color = selected ? lv_color_make(20, 51, 58) : lv_color_make(21, 34, 59);
        rect_dsc_.bg_opa = 255;
        rect_dsc_.border_color = selected ? lv_color_make(47, 214, 138) : lv_color_make(38, 58, 96);
        rect_dsc_.border_width = selected ? 2 : 1;
        rect_dsc_.border_opa = 255;
        const lv_area_t card_a = {kSettingsX1, y1, kSettingsX2, y2};
        lv_draw_rect(&hud_layer_, &rect_dsc_, &card_a);

        lv_draw_label_dsc_init(&label_dsc_);
        label_dsc_.font = font;
        label_dsc_.color = lv_color_make(232, 241, 255);
        label_dsc_.opa = 255;
        label_dsc_.align = LV_TEXT_ALIGN_LEFT;
        label_dsc_.text = role.name;
        const lv_area_t n_a = {42, y1 + 8, 320, y1 + 8 + font->line_height};
        lv_draw_label(&hud_layer_, &label_dsc_, &n_a);

        label_dsc_.color = lv_color_make(156, 180, 218);
        label_dsc_.text = role.subtitle;
        const lv_area_t s_a = {42, y1 + 36, 338, y1 + 36 + font->line_height};
        lv_draw_label(&hud_layer_, &label_dsc_, &s_a);

        lv_draw_rect_dsc_init(&rect_dsc_);
        rect_dsc_.radius = LV_RADIUS_CIRCLE;
        rect_dsc_.bg_color = selected ? lv_color_make(26, 99, 75) : lv_color_make(29, 47, 82);
        rect_dsc_.bg_opa = 255;
        rect_dsc_.border_width = 0;
        const lv_area_t badge_a = {354, y1 + 17, 438, y1 + 47};
        lv_draw_rect(&hud_layer_, &rect_dsc_, &badge_a);

        label_dsc_.color = selected ? lv_color_make(216, 255, 239) : lv_color_make(183, 203, 239);
        label_dsc_.align = LV_TEXT_ALIGN_CENTER;
        label_dsc_.text = selected ? "使用中" : (role.available ? "可选" : "预留");
        const int bly = y1 + 17 + (30 - font->line_height) / 2;
        const lv_area_t bt_a = {354, bly, 438, bly + font->line_height};
        lv_draw_label(&hud_layer_, &label_dsc_, &bt_a);
    }

    hud_layer_._clip_area = prev_clip;

    const char* hint = !settings_msg_.empty() ? settings_msg_.c_str()
                                              : "点击即可实时切换形象并保存到本地";
    lv_draw_label_dsc_init(&label_dsc_);
    label_dsc_.font = font;
    label_dsc_.color = lv_color_make(143, 167, 206);
    label_dsc_.opa = 255;
    label_dsc_.align = LV_TEXT_ALIGN_CENTER;
    label_dsc_.text_local = 1;
    label_dsc_.text = hint;
    const lv_area_t hint_a = {36, 428, 444, 428 + font->line_height};
    lv_draw_label(&hud_layer_, &label_dsc_, &hint_a);
}

void EmoteMotionDisplay::LoadWardrobeThumbnails() {
    ReleaseWardrobeThumbnails();
    const auto* role = FindRole(active_role_id_.c_str());
    const auto& wardrobe = WardrobeFor(active_role_id_);
    if (!role || wardrobe.outfits.empty()) {
        return;
    }
    const std::string default_scene_file = !wardrobe.outfits[0].scene_file.empty()
                                               ? wardrobe.outfits[0].scene_file
                                               : std::string(role->scene_file);

    const size_t thumb_count = wardrobe.outfits.size();
    wardrobe_thumbs_.resize(thumb_count);

    // Group outfit indices by their resolved EMS1 scene_file so custom portraits
    // registered with their own .ems1 render their own thumbnail instead of outfits[0].
    std::vector<std::string> group_files;
    std::vector<std::vector<Ems1Avatar::ThumbnailSpec>> group_specs;

    for (size_t i = 0; i < thumb_count; ++i) {
        auto* pixels = heap_caps_malloc(kWardrobeThumbBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!pixels) {
            continue;
        }
        AssetCopy thumb_buf{pixels, &std::free};
        auto& thumb = wardrobe_thumbs_[i];
        thumb.image.header.magic = LV_IMAGE_HEADER_MAGIC;
        thumb.image.header.cf = LV_COLOR_FORMAT_RGB565;
        thumb.image.header.w = kWardrobeThumbWidth;
        thumb.image.header.h = kWardrobeThumbHeight;
        thumb.image.header.stride = static_cast<uint16_t>(kWardrobeThumbWidth * sizeof(uint16_t));
        thumb.image.data_size = kWardrobeThumbBytes;
        thumb.image.data = static_cast<const uint8_t*>(thumb_buf.get());
        thumb.pixels = std::move(thumb_buf);

        const std::string& sf = !wardrobe.outfits[i].scene_file.empty()
                                    ? wardrobe.outfits[i].scene_file
                                    : default_scene_file;
        const char* skin = !wardrobe.outfits[i].scene_skin.empty()
                               ? wardrobe.outfits[i].scene_skin.c_str()
                               : wardrobe.outfits[i].id.c_str();
        size_t grp = 0;
        for (; grp < group_files.size(); ++grp) {
            if (group_files[grp] == sf) break;
        }
        if (grp == group_files.size()) {
            group_files.push_back(sf);
            group_specs.emplace_back();
        }
        group_specs[grp].push_back(
            {skin, wardrobe.outfits[i].gradient, static_cast<uint16_t*>(pixels)});
    }

    size_t total_rendered = 0;
    for (size_t g = 0; g < group_files.size(); ++g) {
        void* raw = nullptr;
        size_t raw_size = 0;
        if (!Assets::GetInstance().GetAssetData(group_files[g], raw, raw_size) || !raw ||
            raw_size < 16) {
            ESP_LOGW(TAG, "Wardrobe EMS1 missing: %s", group_files[g].c_str());
            continue;
        }
        total_rendered += Ems1Avatar::RenderThumbnails(
            raw, raw_size, group_specs[g].data(), group_specs[g].size(),
            kWardrobeThumbWidth, kWardrobeThumbHeight);
    }
    ESP_LOGI(TAG, "Rendered %u/%u wardrobe thumbnails across %u EMS1 file(s)",
             static_cast<unsigned>(total_rendered), static_cast<unsigned>(thumb_count),
             static_cast<unsigned>(group_files.size()));
}

void EmoteMotionDisplay::DrawSettingsWardrobe(const lv_font_t* font) {
    const lv_color_t ink = lv_color_make(255, 238, 225);
    const lv_color_t accent = lv_color_make(249, 196, 140);
    const lv_color_t muted = lv_color_make(157, 132, 152);
    const auto label = [&](const char* text, lv_area_t area, lv_color_t color) {
        lv_draw_label_dsc_t dsc;
        lv_draw_label_dsc_init(&dsc);
        dsc.font = font;
        dsc.align = LV_TEXT_ALIGN_CENTER;
        dsc.color = color;
        dsc.text_local = 1;
        dsc.text = text;
        lv_draw_label(&hud_layer_, &dsc, &area);
    };
    const auto tile = [&](const lv_area_t& area, bool selected, bool apply = false) {
        lv_draw_rect_dsc_t dsc;
        lv_draw_rect_dsc_init(&dsc);
        dsc.radius = 13;
        dsc.bg_opa = LV_OPA_COVER;
        dsc.bg_color = apply      ? accent
                       : selected ? lv_color_make(66, 40, 56)
                                  : lv_color_make(39, 28, 43);
        dsc.border_width = selected ? 2 : 1;
        dsc.border_opa = LV_OPA_COVER;
        dsc.border_color = selected ? accent : lv_color_make(87, 62, 83);
        lv_draw_rect(&hud_layer_, &dsc, &area);
    };
    const auto& wardrobe = WardrobeFor(active_role_id_);
    DrawBackArrowButton();
    DrawWardrobeIcon(179, 34, accent);
    label("角色衣橱", {197, 21, 326, 21 + font->line_height}, ink);
    char count_buf[32];
    std::snprintf(count_buf, sizeof(count_buf), "%u/%u套",
                  std::min<unsigned>(wardrobe_selection_ + 1,
                                     static_cast<unsigned>(wardrobe.outfits.size())),
                  static_cast<unsigned>(wardrobe.outfits.size()));
    label(count_buf, {360, 24, 436, 24 + font->line_height}, muted);

    lv_draw_rect_dsc_init(&rect_dsc_);
    rect_dsc_.radius = 0;
    rect_dsc_.bg_color = lv_color_make(71, 50, 70);
    rect_dsc_.bg_opa = 255;
    rect_dsc_.border_width = 0;
    const lv_area_t top_div = {28, 64, 452, 65};
    lv_draw_rect(&hud_layer_, &rect_dsc_, &top_div);

    const unsigned active = wardrobe.selected.load();
    const bool current_role = !wardrobe.outfits.empty();
    const char* default_name = wardrobe.outfits.empty() ? "默认装束"
                                                         : wardrobe.outfits[0].name.c_str();

    const int max_scroll = WardrobeMaxScrollY();
    wardrobe_scroll_y_ = std::clamp(wardrobe_scroll_y_, 0, max_scroll);
    const int base_y = kWardrobeListTop + kWardrobeListPadTop - wardrobe_scroll_y_;

    const lv_area_t prev_clip = hud_layer_._clip_area;
    const lv_area_t list_clip = {18, kWardrobeListTop, 464, kWardrobeListBottom};
    hud_layer_._clip_area = list_clip;

    // Items 0..N: 2-column scrollable grid (default outfit + wardrobe outfits)
    for (unsigned outfit = 0; outfit < wardrobe.outfits.size(); ++outfit) {
        const int row = static_cast<int>(outfit / 2);
        const int col = static_cast<int>(outfit % 2);
        const int x1 = kWardrobeColX[col];
        const int x2 = x1 + kWardrobeCardWidth - 1;
        const int y1 = base_y + row * kWardrobeRowStride;
        const int y2 = y1 + kWardrobeCardHeight - 1;
        if (y2 < kWardrobeListTop || y1 > kWardrobeListBottom) {
            continue;
        }
        const lv_area_t area{x1, y1, x2, y2};
        tile(area, wardrobe_selection_ == outfit);
        if (outfit < wardrobe_thumbs_.size() && wardrobe_thumbs_[outfit].pixels) {
            const auto& img = wardrobe_thumbs_[outfit].image;
            const int tw = img.header.w;
            const int th = img.header.h;
            lv_draw_image_dsc_t image;
            lv_draw_image_dsc_init(&image);
            image.src = &img;
            const int ix = (area.x1 + area.x2 - tw + 1) / 2;
            const int iy = area.y1 + 4;
            const lv_area_t bounds{ix, iy, ix + tw - 1, iy + th - 1};
            lv_draw_image(&hud_layer_, &image, &bounds);
        }
        const int ly = area.y1 + 4 + kWardrobeThumbHeight;
        label(wardrobe.outfits[outfit].name.c_str(), {area.x1, ly, area.x2, ly + font->line_height},
              ink);
        if (current_role && active == outfit) {
            const lv_area_t badge{area.x2 - 56, area.y1 + 7, area.x2 - 7,
                                  area.y1 + 11 + font->line_height};
            tile(badge, false);
            label("在穿", {badge.x1, badge.y1 + 2, badge.x2, badge.y2}, accent);
        }
    }

    // Thin vertical scrollbar indicator
    if (max_scroll > 0) {
        const int track_top = kWardrobeListTop + 4;
        const int track_bottom = kWardrobeListBottom - 4;
        const int track_h = track_bottom - track_top + 1;
        const int viewport_h = kWardrobeListBottom - kWardrobeListTop;
        const int total_h = viewport_h + max_scroll;
        const int thumb_h = std::max(28, (track_h * viewport_h) / total_h);
        const int thumb_y =
            track_top + ((track_h - thumb_h) * wardrobe_scroll_y_) / max_scroll;
        lv_draw_rect_dsc_init(&rect_dsc_);
        rect_dsc_.radius = LV_RADIUS_CIRCLE;
        rect_dsc_.bg_color = lv_color_make(62, 44, 62);
        rect_dsc_.bg_opa = 180;
        rect_dsc_.border_width = 0;
        const lv_area_t track_a{459, track_top, 462, track_bottom};
        lv_draw_rect(&hud_layer_, &rect_dsc_, &track_a);

        rect_dsc_.bg_color = accent;
        rect_dsc_.bg_opa = 215;
        const lv_area_t thumb_a{459, thumb_y, 462, thumb_y + thumb_h - 1};
        lv_draw_rect(&hud_layer_, &rect_dsc_, &thumb_a);
    }

    hud_layer_._clip_area = prev_clip;

    lv_draw_rect_dsc_init(&rect_dsc_);
    rect_dsc_.radius = 0;
    rect_dsc_.bg_color = lv_color_make(71, 50, 70);
    rect_dsc_.bg_opa = 255;
    rect_dsc_.border_width = 0;
    const lv_area_t bot_div = {28, 423, 452, 424};
    lv_draw_rect(&hud_layer_, &rect_dsc_, &bot_div);

    const bool changed = !current_role || wardrobe_selection_ != active;
    tile(kWardrobeApply, changed, changed);
    label(changed ? "使用所选套装" : "使用中", {252, 438, 452, 438 + font->line_height},
          changed ? lv_color_make(53, 30, 43) : muted);
    const char* status = !settings_msg_.empty()
                             ? settings_msg_.c_str()
                             : (wardrobe_selection_ < wardrobe.outfits.size()
                                    ? wardrobe.outfits[wardrobe_selection_].name.c_str()
                                    : default_name);
    label(status, {26, 438, 244, 475}, ink);
}

void EmoteMotionDisplay::DrawSettingsWifi(const lv_font_t* font) {
    auto draw_pill_btn = [&](int x1, int y1, int x2, int y2, const char* text, bool primary) {
        lv_draw_rect_dsc_init(&rect_dsc_);
        rect_dsc_.radius = LV_RADIUS_CIRCLE;
        rect_dsc_.bg_color = primary ? lv_color_make(23, 92, 74) : lv_color_make(23, 36, 63);
        rect_dsc_.bg_opa = 255;
        rect_dsc_.border_color = primary ? lv_color_make(47, 214, 138) : lv_color_make(53, 76, 115);
        rect_dsc_.border_width = 1;
        rect_dsc_.border_opa = 255;
        const lv_area_t area = {x1, y1, x2, y2};
        lv_draw_rect(&hud_layer_, &rect_dsc_, &area);

        lv_draw_label_dsc_init(&label_dsc_);
        label_dsc_.font = font;
        label_dsc_.color = lv_color_make(236, 244, 255);
        label_dsc_.opa = 255;
        label_dsc_.align = LV_TEXT_ALIGN_CENTER;
        label_dsc_.text = text;
        const int ty = y1 + ((y2 - y1) - font->line_height) / 2;
        const lv_area_t tarea = {x1 + 2, ty, x2 - 2, ty + font->line_height};
        lv_draw_label(&hud_layer_, &label_dsc_, &tarea);
    };

    DrawBackArrowButton();
    draw_pill_btn(368, 20, 450, 54, wifi_scanning_.load() ? "扫描中" : "扫描", true);

    lv_draw_label_dsc_init(&label_dsc_);
    label_dsc_.font = font;
    label_dsc_.color = lv_color_make(242, 247, 255);
    label_dsc_.opa = 255;
    label_dsc_.align = LV_TEXT_ALIGN_CENTER;
    label_dsc_.text = "Wi-Fi";
    const lv_area_t title_a = {140, 24, 340, 24 + font->line_height};
    lv_draw_label(&hud_layer_, &label_dsc_, &title_a);

    lv_draw_rect_dsc_init(&rect_dsc_);
    rect_dsc_.radius = 0;
    rect_dsc_.bg_color = lv_color_make(35, 51, 84);
    rect_dsc_.bg_opa = 255;
    rect_dsc_.border_width = 0;
    const lv_area_t div_area = {28, 64, 452, 65};
    lv_draw_rect(&hud_layer_, &rect_dsc_, &div_area);

    std::vector<std::string> saved;
    std::vector<ScannedAp> scanned;
    std::string conn_ssid;
    {
        std::lock_guard<std::mutex> lock(wifi_ui_mutex_);
        saved = wifi_saved_ssids_;
        scanned = wifi_scanned_aps_;
        conn_ssid = wifi_connected_ssid_;
    }

    const lv_area_t prev_clip = hud_layer_._clip_area;
    const lv_area_t list_clip = {20, 72, 460, 408};
    hud_layer_._clip_area = list_clip;

    wifi_scroll_y_ = ClampWifiScrollY(wifi_scroll_y_, static_cast<int>(saved.size()),
                                      static_cast<int>(scanned.size()));
    int cur_y = 76 - wifi_scroll_y_;
    char hdr_buf[32] = {};
    std::snprintf(hdr_buf, sizeof(hdr_buf), "已保存网络 (%d)", static_cast<int>(saved.size()));
    lv_draw_label_dsc_init(&label_dsc_);
    label_dsc_.font = font;
    label_dsc_.color = lv_color_make(142, 167, 207);
    label_dsc_.opa = 255;
    label_dsc_.align = LV_TEXT_ALIGN_LEFT;
    label_dsc_.text_local = 1;
    label_dsc_.text = hdr_buf;
    if (cur_y + 24 >= 72 && cur_y <= 408) {
        const lv_area_t ha = {30, cur_y, 300, cur_y + font->line_height};
        lv_draw_label(&hud_layer_, &label_dsc_, &ha);
    }
    cur_y += 28;

    for (size_t i = 0; i < saved.size(); ++i) {
        if (cur_y + 54 >= 72 && cur_y <= 408) {
            const bool is_conn = (!conn_ssid.empty() && saved[i] == conn_ssid);
            lv_draw_rect_dsc_init(&rect_dsc_);
            rect_dsc_.radius = 14;
            rect_dsc_.bg_color = lv_color_make(21, 34, 59);
            rect_dsc_.bg_opa = 255;
            rect_dsc_.border_color =
                is_conn ? lv_color_make(47, 214, 138) : lv_color_make(38, 58, 96);
            rect_dsc_.border_width = is_conn ? 2 : 1;
            rect_dsc_.border_opa = 255;
            const lv_area_t row_a = {kSettingsX1, cur_y, kSettingsX2, cur_y + 54};
            lv_draw_rect(&hud_layer_, &rect_dsc_, &row_a);

            char ssid_buf[36] = {};
            CopyUtf8Trunc(ssid_buf, sizeof(ssid_buf), saved[i].c_str());
            lv_draw_label_dsc_init(&label_dsc_);
            label_dsc_.font = font;
            label_dsc_.color = lv_color_make(238, 245, 255);
            label_dsc_.opa = 255;
            label_dsc_.align = LV_TEXT_ALIGN_LEFT;
            label_dsc_.text_local = 1;
            label_dsc_.text = ssid_buf;
            const lv_area_t sa = {38, cur_y + 4, 344, cur_y + 4 + font->line_height};
            lv_draw_label(&hud_layer_, &label_dsc_, &sa);

            label_dsc_.color = is_conn ? lv_color_make(143, 216, 184) : lv_color_make(146, 169, 207);
            label_dsc_.text_local = 0;
            label_dsc_.text = is_conn ? "当前已连接" : "点击切换优先连接";
            const lv_area_t sub_a = {38, cur_y + 30, 344, cur_y + 30 + font->line_height};
            lv_draw_label(&hud_layer_, &label_dsc_, &sub_a);

            lv_draw_rect_dsc_init(&rect_dsc_);
            rect_dsc_.radius = LV_RADIUS_CIRCLE;
            rect_dsc_.bg_color = lv_color_make(47, 24, 34);
            rect_dsc_.bg_opa = 255;
            rect_dsc_.border_color = lv_color_make(111, 51, 68);
            rect_dsc_.border_width = 1;
            rect_dsc_.border_opa = 255;
            const lv_area_t del_a = {362, cur_y + 12, 442, cur_y + 42};
            lv_draw_rect(&hud_layer_, &rect_dsc_, &del_a);

            label_dsc_.color = lv_color_make(255, 179, 192);
            label_dsc_.align = LV_TEXT_ALIGN_CENTER;
            label_dsc_.text_local = 0;
            label_dsc_.text = "删除";
            const int dty = cur_y + 12 + (30 - font->line_height) / 2;
            const lv_area_t dt_a = {362, dty, 442, dty + font->line_height};
            lv_draw_label(&hud_layer_, &label_dsc_, &dt_a);
        }
        cur_y += 62;
    }

    char scan_hdr_buf[40] = {};
    std::snprintf(scan_hdr_buf, sizeof(scan_hdr_buf), "附近可连接网络 (%d)",
                  static_cast<int>(scanned.size()));
    lv_draw_label_dsc_init(&label_dsc_);
    label_dsc_.font = font;
    label_dsc_.color = lv_color_make(142, 167, 207);
    label_dsc_.opa = 255;
    label_dsc_.align = LV_TEXT_ALIGN_LEFT;
    label_dsc_.text_local = 1;
    label_dsc_.text = scan_hdr_buf;
    if (cur_y + 24 >= 72 && cur_y <= 408) {
        const lv_area_t ha2 = {30, cur_y, 380, cur_y + font->line_height};
        lv_draw_label(&hud_layer_, &label_dsc_, &ha2);
    }
    cur_y += 28;

    if (scanned.empty()) {
        if (cur_y + 40 >= 72 && cur_y <= 408) {
            label_dsc_.text_local = 0;
            label_dsc_.text = wifi_scanning_.load() ? "正在扫描附近 Wi-Fi..." : "暂无结果，点右上扫描";
            const lv_area_t empty_a = {38, cur_y + 6, 420, cur_y + 6 + font->line_height};
            lv_draw_label(&hud_layer_, &label_dsc_, &empty_a);
        }
    } else {
        for (const auto& ap : scanned) {
            if (cur_y + 54 >= 72 && cur_y <= 408) {
                lv_draw_rect_dsc_init(&rect_dsc_);
                rect_dsc_.radius = 14;
                rect_dsc_.bg_color = lv_color_make(21, 34, 59);
                rect_dsc_.bg_opa = 255;
                rect_dsc_.border_color = lv_color_make(38, 58, 96);
                rect_dsc_.border_width = 1;
                rect_dsc_.border_opa = 255;
                const lv_area_t row_a = {kSettingsX1, cur_y, kSettingsX2, cur_y + 54};
                lv_draw_rect(&hud_layer_, &rect_dsc_, &row_a);

                char ssid_buf[36] = {};
                CopyUtf8Trunc(ssid_buf, sizeof(ssid_buf), ap.ssid.c_str());
                lv_draw_label_dsc_init(&label_dsc_);
                label_dsc_.font = font;
                label_dsc_.color = lv_color_make(238, 245, 255);
                label_dsc_.opa = 255;
                label_dsc_.align = LV_TEXT_ALIGN_LEFT;
                label_dsc_.text_local = 1;
                label_dsc_.text = ssid_buf;
                const lv_area_t sa = {38, cur_y + 4, 344, cur_y + 4 + font->line_height};
                lv_draw_label(&hud_layer_, &label_dsc_, &sa);

                char info_buf[48] = {};
                std::snprintf(info_buf, sizeof(info_buf), "信号 %d dBm · %s",
                              static_cast<int>(ap.rssi), ap.secured ? "需密码" : "开放");
                label_dsc_.color = lv_color_make(146, 169, 207);
                label_dsc_.text_local = 1;
                label_dsc_.text = info_buf;
                const lv_area_t ia = {38, cur_y + 30, 344, cur_y + 30 + font->line_height};
                lv_draw_label(&hud_layer_, &label_dsc_, &ia);

                lv_draw_rect_dsc_init(&rect_dsc_);
                rect_dsc_.radius = LV_RADIUS_CIRCLE;
                rect_dsc_.bg_color = lv_color_make(27, 43, 73);
                rect_dsc_.bg_opa = 255;
                rect_dsc_.border_color = lv_color_make(53, 76, 115);
                rect_dsc_.border_width = 1;
                rect_dsc_.border_opa = 255;
                const lv_area_t btn_a = {362, cur_y + 12, 442, cur_y + 42};
                lv_draw_rect(&hud_layer_, &rect_dsc_, &btn_a);

                label_dsc_.color = lv_color_make(220, 232, 255);
                label_dsc_.align = LV_TEXT_ALIGN_CENTER;
                label_dsc_.text_local = 0;
                label_dsc_.text = ap.secured ? "输密码" : "直连";
                const int bty = cur_y + 12 + (30 - font->line_height) / 2;
                const lv_area_t bt_a = {362, bty, 442, bty + font->line_height};
                lv_draw_label(&hud_layer_, &label_dsc_, &bt_a);
            }
            cur_y += 62;
        }
    }

    hud_layer_._clip_area = prev_clip;

    const char* msg = !settings_msg_.empty()
                          ? settings_msg_.c_str()
                          : (wifi_connecting_.load() ? "正在连接 Wi-Fi..." : "可上下滑动列表");
    lv_draw_label_dsc_init(&label_dsc_);
    label_dsc_.font = font;
    label_dsc_.color = lv_color_make(143, 167, 206);
    label_dsc_.opa = 255;
    label_dsc_.align = LV_TEXT_ALIGN_LEFT;
    label_dsc_.text_local = 1;
    label_dsc_.text = msg;
    const lv_area_t msg_a = {30, 422, 330, 422 + font->line_height};
    lv_draw_label(&hud_layer_, &label_dsc_, &msg_a);

    draw_pill_btn(340, 416, 448, 450, "热点配网", false);
}

void EmoteMotionDisplay::DrawSettingsWifiKbd(const lv_font_t* font) {
    auto draw_pill_btn = [&](int x1, int y1, int x2, int y2, const char* text) {
        lv_draw_rect_dsc_init(&rect_dsc_);
        rect_dsc_.radius = LV_RADIUS_CIRCLE;
        rect_dsc_.bg_color = lv_color_make(23, 36, 63);
        rect_dsc_.bg_opa = 255;
        rect_dsc_.border_color = lv_color_make(53, 76, 115);
        rect_dsc_.border_width = 1;
        rect_dsc_.border_opa = 255;
        const lv_area_t area = {x1, y1, x2, y2};
        lv_draw_rect(&hud_layer_, &rect_dsc_, &area);

        lv_draw_label_dsc_init(&label_dsc_);
        label_dsc_.font = font;
        label_dsc_.color = lv_color_make(236, 244, 255);
        label_dsc_.opa = 255;
        label_dsc_.align = LV_TEXT_ALIGN_CENTER;
        label_dsc_.text = text;
        const int ty = y1 + ((y2 - y1) - font->line_height) / 2;
        const lv_area_t tarea = {x1 + 2, ty, x2 - 2, ty + font->line_height};
        lv_draw_label(&hud_layer_, &label_dsc_, &tarea);
    };

    DrawBackArrowButton();
    draw_pill_btn(368, 20, 450, 54, pw_visible_ ? "隐藏" : "显示");

    char ssid_title[36] = {};
    CopyUtf8Trunc(ssid_title, sizeof(ssid_title), wifi_target_ssid_.c_str());
    lv_draw_label_dsc_init(&label_dsc_);
    label_dsc_.font = font;
    label_dsc_.color = lv_color_make(242, 247, 255);
    label_dsc_.opa = 255;
    label_dsc_.align = LV_TEXT_ALIGN_CENTER;
    label_dsc_.text_local = 1;
    label_dsc_.text = ssid_title;
    const lv_area_t title_a = {124, 24, 356, 24 + font->line_height};
    lv_draw_label(&hud_layer_, &label_dsc_, &title_a);

    // Password box
    lv_draw_rect_dsc_init(&rect_dsc_);
    rect_dsc_.radius = 12;
    rect_dsc_.bg_color = lv_color_make(21, 34, 59);
    rect_dsc_.bg_opa = 255;
    rect_dsc_.border_color =
        !settings_msg_.empty() ? lv_color_make(255, 82, 104) : lv_color_make(53, 80, 125);
    rect_dsc_.border_width = 1;
    rect_dsc_.border_opa = 255;
    const lv_area_t box_a = {28, 72, 452, 120};
    lv_draw_rect(&hud_layer_, &rect_dsc_, &box_a);

    char pw_disp[72] = {};
    bool is_placeholder = false;
    if (!settings_msg_.empty()) {
        CopyUtf8Trunc(pw_disp, sizeof(pw_disp), settings_msg_.c_str());
        is_placeholder = true;
    } else if (wifi_pw_buf_.empty()) {
        CopyUtf8Trunc(pw_disp, sizeof(pw_disp), "请输入 Wi-Fi 密码 (8~64位)");
        is_placeholder = true;
    } else if (pw_visible_) {
        CopyUtf8Trunc(pw_disp, sizeof(pw_disp), wifi_pw_buf_.c_str());
    } else {
        const size_t n = std::min<size_t>(wifi_pw_buf_.size(), 36);
        std::memset(pw_disp, '*', n);
        pw_disp[n] = '\0';
    }

    lv_draw_label_dsc_init(&label_dsc_);
    label_dsc_.font = font;
    label_dsc_.color = !settings_msg_.empty()
                           ? lv_color_make(255, 130, 145)
                           : (is_placeholder ? lv_color_make(134, 158, 196)
                                             : lv_color_make(240, 246, 255));
    label_dsc_.opa = 255;
    label_dsc_.align = LV_TEXT_ALIGN_LEFT;
    label_dsc_.text_local = 1;
    label_dsc_.text = pw_disp;
    const int pty = 72 + (48 - font->line_height) / 2;
    const lv_area_t pwa = {40, pty, 440, pty + font->line_height};
    lv_draw_label(&hud_layer_, &label_dsc_, &pwa);

    // 4-row touch keyboard
    for (int row = 0; row < 4; ++row) {
        const KbdRowView rv = GetKbdRow(static_cast<uint8_t>(kbd_mode_), row);
        float total_w = 0.0f;
        for (size_t i = 0; i < rv.count; ++i) {
            total_w += rv.keys[i].weight;
        }
        const int avail_w = (kKbdRightX - kKbdLeftX) - static_cast<int>(rv.count - 1) * kKbdKeyGap;
        const int y1 = kKbdStartY + row * (kKbdRowH + kKbdRowGap);
        const int y2 = y1 + kKbdRowH;
        float cur_x = static_cast<float>(kKbdLeftX);

        for (size_t i = 0; i < rv.count; ++i) {
            const float kw = (rv.keys[i].weight / total_w) * static_cast<float>(avail_w);
            const int kx1 = static_cast<int>(cur_x);
            const int kx2 = static_cast<int>(cur_x + kw);
            const char* code = rv.keys[i].code;
            const bool is_connect = (std::strcmp(code, "CONNECT") == 0);
            const bool is_fn = (rv.keys[i].weight > 1.1f) && !is_connect;

            lv_draw_rect_dsc_init(&rect_dsc_);
            rect_dsc_.radius = 9;
            rect_dsc_.bg_color = is_connect ? lv_color_make(23, 92, 74)
                                            : (is_fn ? lv_color_make(30, 49, 84)
                                                     : lv_color_make(24, 39, 68));
            rect_dsc_.bg_opa = 255;
            rect_dsc_.border_color =
                is_connect ? lv_color_make(47, 214, 138) : lv_color_make(46, 66, 105);
            rect_dsc_.border_width = 1;
            rect_dsc_.border_opa = 255;
            const lv_area_t ka = {kx1, y1, kx2, y2};
            lv_draw_rect(&hud_layer_, &rect_dsc_, &ka);

            lv_draw_label_dsc_init(&label_dsc_);
            label_dsc_.font = font;
            label_dsc_.color =
                is_connect ? lv_color_make(255, 255, 255)
                           : (is_fn ? lv_color_make(183, 210, 255) : lv_color_make(238, 245, 255));
            label_dsc_.opa = 255;
            label_dsc_.align = LV_TEXT_ALIGN_CENTER;
            label_dsc_.text = rv.keys[i].label;
            const int kty = y1 + (kKbdRowH - font->line_height) / 2;
            const lv_area_t kta = {kx1 + 1, kty, kx2 - 1, kty + font->line_height};
            lv_draw_label(&hud_layer_, &label_dsc_, &kta);

            cur_x += kw + static_cast<float>(kKbdKeyGap);
        }
    }
}

void EmoteMotionDisplay::RenderTaskEntry(void* arg) {
    static_cast<EmoteMotionDisplay*>(arg)->RenderTaskLoop();
    // The display owner releases the task and its stack after rendering stops.
    vTaskSuspend(nullptr);
}

bool EmoteMotionDisplay::RequestAvatarTurn(uint8_t rounds) {
    uint8_t expected = 0;
    return avatar_turn_request_.compare_exchange_strong(expected, rounds);
}

#if MOTION_RIG_DAFEIYU_TURN_TEST
void EmoteMotionDisplay::PlayDafeiyuTestTap() {
    if (!voice_combo_active_.load() &&
        PlayAvatarSequenceAction(static_cast<AvatarSequenceAction>(dafeiyu_test_tap_index_), false)) {
        dafeiyu_test_tap_index_ =
            (dafeiyu_test_tap_index_ + 1) % static_cast<size_t>(AvatarSequenceAction::None);
    }
}
#endif

EmoteMotionDisplay::AvatarSequenceClip EmoteMotionDisplay::GetAvatarSequenceClip(AvatarSequenceAction action) const {
    // End the gestures in their neutral tail, before the authored clip loops.
    static constexpr AvatarSequenceClip actions[] = {
        {nullptr, 0}, {"dance_steps", 4200}, {"wave", 3150}, {"hop", 3200},
        {"cheer_jump", 2830}, {"bow", 2850}, {"nod", 1830},
    };
    static_assert(std::size(actions) == static_cast<size_t>(AvatarSequenceAction::None));
    if (active_role_id_ == "lingya") {
        if (action == AvatarSequenceAction::Wave) return {"wave", 2600};
        if (action == AvatarSequenceAction::Bow) return {"bow", 2480};
    }
    return actions[static_cast<size_t>(action)];
}

#if MOTION_RIG_DAFEIYU_TURN_TEST
void EmoteMotionDisplay::BeginGestureFrameRun(const char* name, int duration_ms, bool baseline) {
    const int64_t now_us = esp_timer_get_time();
    FinishGestureFrameRun(now_us);
    gesture_frame_run_ = {
        .name = name != nullptr ? name : "turn",
        .start_us = now_us,
        .deadline_us = name != nullptr ? now_us + duration_ms * 1000LL : 0,
        .baseline = baseline,
    };
}

void EmoteMotionDisplay::FinishGestureFrameRun(int64_t now_us) {
    auto& run = gesture_frame_run_;
    if (run.name == nullptr) {
        return;
    }
    const unsigned frames = std::max(run.frames, 1U);
    ESP_LOGI(TAG,
             "Gesture frames clip=%s cadence=%s ms=%lld commits=%u missed=%u gap_ms=%lld "
             "prepare_us=%lld present_us=%lld speech=%u audio=%u producer_bytes=%llu "
             "over_budget=%u skipped=%u",
             run.name, run.baseline ? "baseline" : "tuned", (now_us - run.start_us) / 1000,
             run.frames, run.missed, run.max_gap_us / 1000, run.render_us / frames,
             run.present_us / frames, run.speaking, run.audible,
             static_cast<unsigned long long>(run.submitted_bytes), run.over_budget, run.skipped);
    run = {};
}
#endif

bool EmoteMotionDisplay::PlayAvatarSequenceAction(AvatarSequenceAction action, bool from_voice,
                                                  [[maybe_unused]] bool baseline) {
    if (avatar_turn_request_.load() != 0) {
        return false;
    }
    const auto clip = GetAvatarSequenceClip(action);
    if (clip.name != nullptr) {
        QueueTimedAvatarAction(clip.name, clip.duration_ms, 200,
                               from_voice ? AvatarActionSource::Voice : AvatarActionSource::Touch);
    } else {
        if (!RequestAvatarTurn(1)) {
            return false;
        }
        if (from_voice) {
            const int64_t until_us = esp_timer_get_time() + kTurnDurationUs + kTurnSettleUs +
                                     kFramePeriodMs * 1000;
            portENTER_CRITICAL(&state_mux_);
            voice_action_lock_until_us_ = until_us;
            portEXIT_CRITICAL(&state_mux_);
        }
    }
#if MOTION_RIG_DAFEIYU_TURN_TEST
    BeginGestureFrameRun(clip.name, clip.duration_ms, baseline);
#endif
    if (from_voice) {
        ESP_LOGI(TAG, "Voice avatar action: %s", clip.name != nullptr ? clip.name : "turn");
    }
    return true;
}

bool EmoteMotionDisplay::QueueAvatarSequence(uint16_t packed) {
    uint16_t empty = 0;
    return !voice_combo_active_.load() && avatar_turn_request_.load() == 0 &&
           pending_voice_sequence_.compare_exchange_strong(empty, packed);
}

bool EmoteMotionDisplay::PlayActionSequence(std::string_view actions) {
    using Action = AvatarSequenceAction;
    static constexpr std::string_view sequence_actions[] = {
        "turn", "dance_steps", "wave", "hop", "cheer_jump", "bow", "nod",
    };
    static_assert(std::size(sequence_actions) == static_cast<size_t>(Action::None));
    uint16_t packed = 0;
    for (unsigned index = 0; index < kMaxVoiceActions; ++index) {
        const auto split = actions.find(',');
        auto action = actions.substr(0, split);
        const auto first = action.find_first_not_of(" \t");
        if (first == std::string_view::npos) return false;
        action = action.substr(first, action.find_last_not_of(" \t") - first + 1);
        const auto match = std::find(std::begin(sequence_actions), std::end(sequence_actions), action);
        if (match == std::end(sequence_actions)) return false;
        packed |= static_cast<uint16_t>(match - std::begin(sequence_actions) + 1) << (3 * index);
        if (split == std::string_view::npos) {
            return index > 0 && QueueAvatarSequence(packed);
        }
        actions.remove_prefix(split + 1);
    }
    return false;
}

bool EmoteMotionDisplay::QueueAvatarGreeting() {
    using Action = AvatarSequenceAction;
    constexpr uint16_t greeting = (static_cast<uint16_t>(Action::Wave) + 1) |
                                   ((static_cast<uint16_t>(Action::Turn) + 1) << 3) |
                                   ((static_cast<uint16_t>(Action::Bow) + 1) << 6);
    return QueueAvatarSequence(greeting);
}

void EmoteMotionDisplay::QueueAvatarVoiceCommand(const char* transcript) {
    std::string_view text(transcript);
    // Accept ASR punctuation and common polite forms without matching longer requests.
    constexpr std::string_view separators[] = {" ", "\t", "\n", "\r", "。", "！", "？", "，",
                                               ".", "!", "?", ",", "　", "「", "」", "“", "”"};
    const auto trim = [&](std::string_view& part) {
        bool changed;
        do {
            changed = false;
            for (auto separator : separators) {
                if (part.starts_with(separator)) {
                    part.remove_prefix(separator.size());
                    changed = true;
                }
                if (part.ends_with(separator)) {
                    part.remove_suffix(separator.size());
                    changed = true;
                }
            }
        } while (changed);
    };
    using Action = AvatarSequenceAction;
    static constexpr struct {
        std::string_view text;
        Action action;
    } commands[] = {
        {"转一圈", Action::Turn}, {"转1圈", Action::Turn}, {"转个圈", Action::Turn},
        {"转圈", Action::Turn}, {"转身", Action::Turn}, {"转个身", Action::Turn},
        {"跳个舞", Action::Dance}, {"跳舞", Action::Dance}, {"跳一段舞", Action::Dance},
        {"招手", Action::Wave}, {"挥手", Action::Wave}, {"挥挥手", Action::Wave},
        {"跳一下", Action::Hop}, {"小跳", Action::Hop},
        {"欢呼", Action::Cheer}, {"举手欢呼", Action::Cheer},
        {"鞠躬", Action::Bow}, {"鞠个躬", Action::Bow},
        {"点头", Action::Nod}, {"点点头", Action::Nod},
    };
    const auto normalize = [&](std::string_view part) {
        trim(part);
        for (std::string_view prefix : {"你好小智", "请", "给我", "帮我", "先"}) {
            if (part.starts_with(prefix)) {
                part.remove_prefix(prefix.size());
                trim(part);
            }
        }
        if (part.ends_with("吧")) {
            part.remove_suffix(std::string_view("吧").size());
            trim(part);
        }
        return part;
    };
    const auto normalized = normalize(text);
    if (normalized == "招呼组合" || normalized == "播放招呼组合") {
        QueueAvatarGreeting();
        return;
    }
#if MOTION_RIG_DAFEIYU_TURN_TEST
    if (normalized == "侧身" || normalized == "侧个身") {
        lingya_side_turn_pending_.store(true);
        return;
    }
#endif
    // Try the longer prefixes first so "保存成" is consumed as a whole.
    for (std::string_view prefix : {"把刚才这套组合保存成", "把刚才的组合保存成", "保存为", "保存成", "保存"}) {
        if (normalized.starts_with(prefix)) {
            auto name = normalized.substr(prefix.size());
            trim(name);
            if (!name.empty()) {
                SaveNamedVoiceCombo(CanonicalVoiceComboName(name));
            }
            return;
        }
    }

    const auto parse_action = [&](std::string_view part) {
        part = normalize(part);
        for (const auto& command : commands) {
            if (part == command.text) {
                return command.action;
            }
        }
        return Action::None;
    };

    // Three bits per action. Zero ends the sequence; reject partial or oversized requests.
    static_assert(static_cast<unsigned>(Action::None) <= 7);
    uint16_t packed = 0;
    for (unsigned index = 0; index < kMaxVoiceActions; ++index) {
        size_t split = text.size();
        size_t separator_size = 0;
        for (std::string_view separator : {"再", "然后", "最后", "接着"}) {
            const size_t pos = text.find(separator);
            if (pos < split) {
                split = pos;
                separator_size = separator.size();
            }
        }
        const auto action = parse_action(text.substr(0, split));
        if (action == Action::None) {
            break;
        }
        packed |= (static_cast<uint16_t>(action) + 1) << (3 * index);
        if (separator_size == 0) {
            QueueAvatarSequence(packed);
            return;
        }
        text.remove_prefix(split + separator_size);
    }

    std::string_view direct(transcript);
    trim(direct);
    if (QueueNamedVoiceCombo(CanonicalVoiceComboName(direct))) {
        return;
    }
    // The shorter, bare welcome command can be transcribed as this exact phrase.
    if (direct == "欢迎我") {
        QueueNamedVoiceCombo(kWelcomeDanceName);
        return;
    }
    for (std::string_view prefix : {"播放", "跳"}) {
        if (normalized.starts_with(prefix)) {
            auto name = normalized.substr(prefix.size());
            trim(name);
            QueueNamedVoiceCombo(CanonicalVoiceComboName(name));
            return;
        }
    }
}

void EmoteMotionDisplay::SaveNamedVoiceCombo(std::string_view name) {
    NamedVoiceCombo entry{};
    if (name.size() >= sizeof(entry.name)) {
        SetBannerText("组合名称太长", 3000, false);
        return;
    }
    const uint16_t combo = last_completed_voice_combo_.load();
    if (!IsValidVoiceCombo(combo)) {
        SetBannerText("请先播完一套组合动作", 3000, false);
        return;
    }

    nvs_handle_t handle;
    esp_err_t err = nvs_open(kVoiceComboNamespace, NVS_READWRITE, &handle);
    if (err == ESP_OK) {
        char key[16];
        err = FindNamedVoiceCombo(handle, name, entry.packed, key, true);
        if (err == ESP_OK) {
            if (name == kWelcomeDanceName) {
                err = nvs_set_u16(handle, key, combo);
            } else {
                entry.packed = combo;
                std::memcpy(entry.name, name.data(), name.size());
                err = nvs_set_blob(handle, key, &entry, sizeof(entry));
            }
        }
        if (err == ESP_OK) {
            err = nvs_commit(handle);
        }
        nvs_close(handle);
    }
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "Named voice combo saved to NVS: %.*s packed=%u",
                 static_cast<int>(name.size()), name.data(), static_cast<unsigned>(combo));
        const std::string confirmation = "已保存 " + std::string(name);
        SetBannerText(confirmation.c_str(), 3000, false);
    } else if (err == ESP_ERR_NVS_NOT_ENOUGH_SPACE) {
        SetBannerText("组合存储已满，可用同名覆盖", 3000, false);
    } else {
        ESP_LOGW(TAG, "Named voice combo save failed: %s", esp_err_to_name(err));
        SetBannerText("组合保存失败", 3000, false);
    }
}

bool EmoteMotionDisplay::QueueNamedVoiceCombo(std::string_view name) {
    if (name.empty() || name.size() >= sizeof(NamedVoiceCombo::name)) {
        return false;
    }
    nvs_handle_t handle;
    uint16_t combo = 0;
    esp_err_t err = nvs_open(kVoiceComboNamespace, NVS_READONLY, &handle);
    if (err == ESP_OK) {
        char key[16];
        err = FindNamedVoiceCombo(handle, name, combo, key, false);
        nvs_close(handle);
    }
    if (err != ESP_OK || !IsValidVoiceCombo(combo)) {
        return false;
    }

    if (QueueAvatarSequence(combo)) {
        ESP_LOGI(TAG, "Named voice combo loaded from NVS: %.*s packed=%u",
                 static_cast<int>(name.size()), name.data(), static_cast<unsigned>(combo));
    }
    return true;
}

void EmoteMotionDisplay::StepAvatarVoiceActions(float dt, bool can_play) {
    using Action = AvatarSequenceAction;
    const uint16_t incoming = pending_voice_sequence_.exchange(0);
    if (!voice_combo_active_.load()) {
        if (!can_play || incoming == 0 || avatar_turn_request_.load() != 0) {
            return;
        }
        if ((incoming >> 3) == 0) {
            PlayAvatarSequenceAction(static_cast<Action>((incoming & 7) - 1), true);
            return;
        }
        voice_combo_active_.store(true);
        voice_combo_original_ = incoming;
        voice_combo_remaining_ = incoming;
        voice_combo_step_ = Action::None;
        voice_combo_step_number_ = 0;
        turn_yaw_ = 0.0f;
        ESP_LOGI(TAG, "Avatar combo started role=%s", active_role_id_.c_str());
    }
    if (can_play && voice_combo_step_ != Action::None) {
        voice_combo_clip_time_left_ -= dt;
        if (voice_combo_step_ == Action::Turn ? avatar_turn_request_.load() != 0 :
                                              voice_combo_clip_time_left_ > 0.0f) {
            return;
        }
        ESP_LOGI(TAG, "Voice combo step %u done", voice_combo_step_number_);
    }
    if (can_play && voice_combo_remaining_ != 0) {
        voice_combo_step_ = static_cast<Action>((voice_combo_remaining_ & 7) - 1);
        voice_combo_remaining_ >>= 3;
        const auto clip = GetAvatarSequenceClip(voice_combo_step_);
        voice_combo_clip_time_left_ = clip.duration_ms * 0.001f;
        if (clip.name != nullptr) {
            // Keep the current clip until the render task has stepped through it.
            QueueTimedAvatarAction(clip.name, 0, 200, AvatarActionSource::Voice);
        } else {
            RequestAvatarTurn(1);
        }
#if MOTION_RIG_DAFEIYU_TURN_TEST
        BeginGestureFrameRun(clip.name, clip.duration_ms, false);
#endif
        ESP_LOGI(TAG, "Voice combo step %u: %s", ++voice_combo_step_number_,
                 clip.name != nullptr ? clip.name : "turn");
        return;
    }
    if (can_play) {
        last_completed_voice_combo_.store(voice_combo_original_);
    }
    portENTER_CRITICAL(&state_mux_);
    voice_combo_active_.store(false);
    voice_action_lock_until_us_ = 0;
    mcp_action_persistent_ = false;
    mcp_action_lock_until_us_ = 0;
    CopyUtf8Trunc(target_action_, sizeof(target_action_), fallback_action_);
    target_fade_ms_ = 260;
    ++action_seq_;
    portEXIT_CRITICAL(&state_mux_);
    ESP_LOGI(TAG, "Voice combo %s steps=%u", can_play ? "done" : "cancelled",
             voice_combo_step_number_);
}

#if MOTION_RIG_DAFEIYU_TURN_TEST
esp_err_t EmoteMotionDisplay::IrisTurnTestRpc(const esp_iris_rpc_request_t* request, uint8_t*,
                                            size_t, size_t* response_size, void* user_ctx) {
    auto* self = static_cast<EmoteMotionDisplay*>(user_ctx);
#if MOTION_RIG_S31_BENCH
    if (request->payload_size == 4 && request->payload[0] == 'B' && request->payload[1] <= 1 &&
        request->payload[2] <= 1 && request->payload[3] <= 1) {
        uint8_t empty = 0;
        if (!bench::request.compare_exchange_strong(
                empty, 1 + 4 * request->payload[3] + 2 * request->payload[1] + request->payload[2]))
            return ESP_ERR_INVALID_STATE;
        *response_size = 0;
        return ESP_OK;
    }
#endif
    if (request->payload_size == 3) {
        const uint8_t motion = request->payload[2];
        if (request->payload[0] != 0 || request->payload[1] != 0 ||
            motion < 1 || motion > kIrisPlayGreeting) {
            return ESP_ERR_INVALID_ARG;
        }
        uint8_t empty = 0;
        if (!self->iris_motion_request_.compare_exchange_strong(empty, motion)) {
            return ESP_ERR_INVALID_STATE;
        }
        *response_size = 0;
        return ESP_OK;
    }
    if (request->payload_size == 2) {
        // IDs 1–7 are Dafeiyu's actions, followed by Lingya's clips in table order.
        // The second byte selects the 33 ms (1) or 25 ms (0) render period.
        const uint8_t action = request->payload[0];
        const uint8_t baseline = request->payload[1];
        if (action == 0 || action > static_cast<unsigned>(AvatarSequenceAction::None) + std::size(kLingyaClips) ||
            baseline > 1) {
            return ESP_ERR_INVALID_ARG;
        }
        const uint8_t command = action | (baseline ? kGestureBaselineFlag : 0);
        uint8_t empty = 0;
        if (self->voice_combo_active_.load() ||
            !self->iris_gesture_request_.compare_exchange_strong(empty, command)) {
            return ESP_ERR_INVALID_STATE;
        }
        *response_size = 0;
        return ESP_OK;
    }
    if (request->payload_size != 1) {
        return ESP_ERR_INVALID_SIZE;
    }
    const uint8_t rounds = request->payload[0];
    if (rounds == 0 || rounds > kMaxTurnRounds) {
        return ESP_ERR_INVALID_ARG;
    }
    if (self->voice_combo_active_.load() || !self->RequestAvatarTurn(rounds)) {
        return ESP_ERR_INVALID_STATE;
    }
    *response_size = 0;
    return ESP_OK;
}

#endif

void EmoteMotionDisplay::RenderTaskLoop() {
    int64_t prev_us = esp_timer_get_time();
    const int64_t start_us = prev_us;
    float smoothed_talk = 0.0f;
    float lingya_sleep_elapsed = 0.0f;
    TurnRun turn;
    bool history_valid = false;

    while (!stop_requested_.load()) {
        const int64_t now_us = esp_timer_get_time();
        // Include the normal 150 ms power-save interval. Bound catch-up after stalls.
        float dt = std::clamp(static_cast<float>(now_us - prev_us) * 1e-6f, 0.0f, 0.2f);
        prev_us = now_us;

        switch (wifi_selection_result_.exchange(WifiSelectionResult::None)) {
            case WifiSelectionResult::Connected:
                SetSettingsMsg("已连接所选 Wi-Fi");
                break;
            case WifiSelectionResult::Failed:
                SetSettingsMsg("未连上所选 Wi-Fi，正在恢复连接");
                break;
            case WifiSelectionResult::None:
                break;
        }
        switch (wifi_scan_result_.exchange(WifiScanResult::None)) {
            case WifiScanResult::Success: {
                const int n = wifi_scan_count_.load();
                if (ui_page_ == UiPage::kSettingsWifi) {
                    char scan_msg[48] = {};
                    if (n > 0) {
                        std::snprintf(scan_msg, sizeof(scan_msg), "扫描完成，发现 %d 个网络", n);
                    } else {
                        std::snprintf(scan_msg, sizeof(scan_msg), "未发现可用 Wi-Fi");
                    }
                    SetSettingsMsg(scan_msg);
                }
                break;
            }
            case WifiScanResult::Busy:
                if (ui_page_ == UiPage::kSettingsWifi) {
                    SetSettingsMsg("Wi-Fi 连接中，请稍后再试");
                }
                break;
            case WifiScanResult::Failed:
                if (ui_page_ == UiPage::kSettingsWifi) {
                    SetSettingsMsg("Wi-Fi 扫描失败，请重试");
                }
                break;
            case WifiScanResult::None:
                break;
        }
        ApplyTouchInput(now_us);
        reported_ui_open_.store(ui_page_ != UiPage::kNone);
        const bool avatar_ready = ems1_avatar_ && ems1_avatar_->ready();
        const bool can_play_gesture = ui_page_ == UiPage::kNone && !role_switching_.load() &&
                                      avatar_ready && width_ == 480 && height_ == 480 &&
                                      (presenter_ != nullptr || pingpong_ready_);
#if MOTION_RIG_DAFEIYU_TURN_TEST
#if MOTION_RIG_S31_BENCH
        uint8_t command = bench::request.exchange(0);
        if (command && command < 16 && bench::frame < 0 && can_play_gesture && avatar_turn_request_.load() == 0 &&
            !voice_combo_active_.load()) {
            const bool test_turn = (command - 1) & 4;
            const bool lili = !((command - 1) & 2);
            const auto* role = FindRole(lili ? "lili" : "dafeiyu");
            if (role && ApplyOutfit(role->id, 0, false)) {
                active_role_id_ = role->id;
                view_scale_ = target_view_scale_ = 1.0f;
                ResetWalkFollowState(now_us);
                view_cy_ = ViewCenterYForScale(view_scale_);
                ems1_avatar_->SetView(view_cx_, view_cy_, view_scale_);
                if (test_turn) {
                    RequestAction("idle", 0);
                } else {
                    QueueTimedAvatarAction(lili ? "wave" : "walk", 0, lili ? 200 : 180,
                                           AvatarActionSource::Touch);
                }
                smoothed_talk = 0;
                bench::Begin(command % 2 == 0, test_turn, size_t(width_) * height_);
                history_valid = false;
            } else {
                ESP_LOGE(TAG, "S31 benchmark EMS1 open failed");
            }
        }
        if (bench::verify)
            dt = .025f;
        if (bench::frame == int(bench::warmup)) {
            if (pingpong_ready_) {
                if (!PingPongQuiesce(1000))
                    ++bench::misses;
                bench::previous_id = pingpong_completed_id_.load(std::memory_order_acquire);
            } else {
                esp_display_presenter_frame_status_t status{};
                if (esp_display_presenter_quiesce(presenter_, 1000) != ESP_OK ||
                    esp_display_presenter_get_frame_status(presenter_, &status) != ESP_OK)
                    ++bench::misses;
                bench::previous_id = status.completed_transfer_frame;
            }
            if (bench::turning && !RequestAvatarTurn(bench::turn_rounds))
                ++bench::misses;
        }
#endif
        const bool can_play_dafeiyu = can_play_gesture && active_role_id_ == "dafeiyu";
        const bool can_play_lingya = can_play_gesture && active_role_id_ == "lingya";
        auto& gesture = gesture_frame_run_;
        if (gesture.name != nullptr &&
            (!can_play_gesture ||
             (gesture.deadline_us != 0 ? now_us >= gesture.deadline_us : avatar_turn_request_.load() == 0))) {
            FinishGestureFrameRun(now_us);
        }
        const uint8_t motion = iris_motion_request_.exchange(0);
        if (motion == kIrisUseSolidBackground || motion == kIrisUseGradientBackground) {
            solid_background_for_test_ = motion == kIrisUseSolidBackground;
            ESP_LOGI(TAG, "Iris background=%s", solid_background_for_test_ ? "solid" : "gradient");
        } else if (can_play_gesture && !voice_combo_active_.load() && avatar_turn_request_.load() == 0) {
            if (motion == 1) {
                PlayAvatarWalk(now_us);
            } else if (motion == 2 && RequestAvatarTurn(3)) {
                turn_yaw_ = 0.0f;
                BeginGestureFrameRun(nullptr, 0, false);
            } else if (motion == kIrisPlayGreeting) {
                QueueAvatarGreeting();
            }
        }
        const uint8_t test_gesture = iris_gesture_request_.exchange(0);
        if (test_gesture != 0 && !voice_combo_active_.load()) {
            const unsigned index = (test_gesture & ~kGestureBaselineFlag) - 1;
            const bool baseline = (test_gesture & kGestureBaselineFlag) != 0;
            const unsigned dafeiyu_count = static_cast<unsigned>(AvatarSequenceAction::None);
            if (can_play_dafeiyu && index < dafeiyu_count) {
                PlayAvatarSequenceAction(static_cast<AvatarSequenceAction>(index), false, baseline);
            } else if (can_play_lingya && index >= dafeiyu_count) {
                PlayLingyaClip(index - dafeiyu_count, AvatarActionSource::Touch, baseline);
            }
        }
        if (lingya_side_turn_pending_.exchange(false) && can_play_lingya) {
            PlayLingyaClip(kLingyaSideTurnIndex, AvatarActionSource::Voice);
        }
#endif
        StepAvatarVoiceActions(dt, can_play_gesture && ems1_avatar_->has_turn());

        char next_action[24] = {};
        uint32_t next_fade_ms = 260;
        bool has_new_action = false;
        bool face_front_for_action = false;
        bool has_new_zoom = false;
        float next_zoom_scale = kDefaultViewScale;
        bool clear_all_parts = false;
        uint32_t clear_parts_fade_ms = 260;
        bool expired_clear_parts = false;
        struct PendingPartCmd {
            const char* channel_id;
            float value;
            uint32_t fade_ms;
        };
        PendingPartCmd part_cmds[kMaxPartSlots]{};
        size_t part_cmd_count = 0;
        bool has_req_switch = false;
        char req_switch_role_id[16] = {};
        char req_switch_role_name[24] = {};
        int req_switch_outfit = -1;
        bool has_req_walk = false;
        int req_walk_pct = 50;
        WalkGait req_walk_gait = WalkGait::kAuto;
        char req_walk_arrive[24] = {};
        bool apply_mood_now = false;
        bool clear_mood_now = false;
        AvatarMood snap_mood = AvatarMood::kNeutral;
        float snap_mood_intensity = 0.75f;

        portENTER_CRITICAL(&state_mux_);
        if (mcp_switch_pending_ && !role_switching_.load() && ui_page_ == UiPage::kNone) {
            has_req_switch = true;
            CopyUtf8Trunc(req_switch_role_id, sizeof(req_switch_role_id), mcp_switch_role_id_);
            CopyUtf8Trunc(req_switch_role_name, sizeof(req_switch_role_name), mcp_switch_role_name_);
            req_switch_outfit = mcp_switch_outfit_;
            mcp_switch_pending_ = false;
        }
        if (mcp_walk_pending_) {
            has_req_walk = true;
            req_walk_pct = mcp_walk_target_pct_;
            req_walk_gait = mcp_walk_gait_;
            CopyUtf8Trunc(req_walk_arrive, sizeof(req_walk_arrive), mcp_walk_pending_arrive_);
            mcp_walk_pending_ = false;
        }
        if (zoom_seq_ != applied_zoom_seq_) {
            next_zoom_scale = pending_zoom_scale_;
            applied_zoom_seq_ = zoom_seq_;
            has_new_zoom = true;
        }
        if (part_clear_all_pending_) {
            clear_all_parts = true;
            clear_parts_fade_ms = part_clear_fade_ms_;
            part_clear_all_pending_ = false;
        }
        for (size_t i = 0; i < kMaxPartSlots; ++i) {
            if (part_slots_[i].has_pending && part_slots_[i].channel_id != nullptr) {
                part_cmds[part_cmd_count++] = {
                    part_slots_[i].channel_id,
                    part_slots_[i].pending_val,
                    part_slots_[i].pending_fade_ms,
                };
                part_slots_[i].has_pending = false;
            }
        }
        if (!part_override_persistent_ && part_override_expire_us_ > 0 &&
            now_us >= part_override_expire_us_) {
            part_override_expire_us_ = 0;
            expired_clear_parts = true;
            if (!mcp_action_persistent_ &&
                (mcp_action_lock_until_us_ == 0 || now_us >= mcp_action_lock_until_us_)) {
                CopyUtf8Trunc(target_action_, sizeof(target_action_), fallback_action_);
                target_fade_ms_ = 360;
                ++action_seq_;
            }
            if (active_mood_ != AvatarMood::kNeutral) {
                mood_dirty_ = true;
            }
        }
        if (!mcp_action_persistent_ && mcp_action_lock_until_us_ > 0 &&
            now_us >= mcp_action_lock_until_us_) {
            mcp_action_lock_until_us_ = 0;
            CopyUtf8Trunc(target_action_, sizeof(target_action_), fallback_action_);
            target_fade_ms_ = 360;
            ++action_seq_;
            if (active_mood_ != AvatarMood::kNeutral) {
                mood_dirty_ = true;
            }
        }
        if (active_mood_ != AvatarMood::kNeutral && mood_expire_us_ > 0 &&
            now_us >= mood_expire_us_) {
            active_mood_ = AvatarMood::kNeutral;
            mood_expire_us_ = 0;
            mood_dirty_ = true;
            reported_mood_.store(0);
        }
        const bool part_override_busy =
            part_override_persistent_ ||
            (part_override_expire_us_ > 0 && now_us < part_override_expire_us_) ||
            part_cmd_count > 0;
        const bool timed_action_busy =
            mcp_action_persistent_ ||
            (mcp_action_lock_until_us_ > 0 && now_us < mcp_action_lock_until_us_);
        if (mood_dirty_) {
            snap_mood = active_mood_;
            snap_mood_intensity = mood_intensity_;
            if (snap_mood == AvatarMood::kNeutral) {
                mood_dirty_ = false;
                if (!part_override_busy) {
                    clear_mood_now = true;
                }
            } else if (!part_override_busy && !timed_action_busy && dizzy_until_us_ == 0) {
                mood_dirty_ = false;
                apply_mood_now = true;
            }
        }
        if (action_seq_ != applied_action_seq_) {
            std::memcpy(next_action, target_action_, sizeof(next_action));
            next_fade_ms = target_fade_ms_;
            applied_action_seq_ = action_seq_;
            has_new_action = true;
            face_front_for_action = action_seq_ == front_action_seq_;
        }
        portEXIT_CRITICAL(&state_mux_);

        if (has_req_switch) {
            (void)StartRoleSwitchAsync(req_switch_role_id, req_switch_role_name, req_switch_outfit);
        }
        if (has_req_walk && !role_switching_.load() && ui_page_ == UiPage::kNone &&
            ems1_avatar_ && ems1_avatar_->has_side_walk()) {
            walk_start_us_ = 0;
            walk_target_cx_ = ClampWalkCenterX(static_cast<float>(width_) *
                                               (static_cast<float>(req_walk_pct) * 0.01f));
            walk_gait_mode_ = req_walk_gait;
            walk_hold_extended_ = true;
            mcp_walk_active_ = true;
            mcp_walk_in_flight_.store(true);
            tickle_flee_active_ = false;
            CopyUtf8Trunc(mcp_walk_arrive_action_, sizeof(mcp_walk_arrive_action_), req_walk_arrive);
            walk_last_activity_us_ = now_us;
        } else if (has_req_walk) {
            mcp_walk_in_flight_.store(false);
        }

        if (role_switching_.load()) {
            lingya_sleep_elapsed = 0.0f;
            const uint8_t stage = role_switch_stage_.load();
            float target_pct = static_cast<float>(role_switch_target_pct_.load());
            if (stage == 2 && target_pct < 64.0f) {
                target_pct = 64.0f;
            }
            if (role_switch_visual_pct_ < target_pct) {
                const float diff = target_pct - role_switch_visual_pct_;
                const float rate = (stage == 2) ? 0.045f : 0.30f;
                const float min_step = (stage == 2) ? 0.45f : 1.5f;
                role_switch_visual_pct_ =
                    std::min(target_pct, role_switch_visual_pct_ + std::max(min_step, diff * rate));
            }
            if (stage >= 4 && role_switch_visual_pct_ >= 99.5f) {
                role_switch_visual_pct_ = 100.0f;
                if (role_switch_done_us_ == 0) {
                    role_switch_done_us_ = now_us;
                } else if (now_us - role_switch_done_us_ >= 220000) {
                    const bool failed = role_switch_failed_.load();
                    if (!failed) {
                        active_role_id_ = role_switch_target_id_;
                        SyncReportedRole(active_role_id_.c_str());
                        if (active_role_id_ == "lingya") {
                            tap_reaction_idx_ = 0;
                        }
#if MOTION_RIG_DAFEIYU_TURN_TEST
                        dafeiyu_test_tap_index_ = 0;
#endif
                        char msg_buf[48] = {};
                        std::snprintf(msg_buf, sizeof(msg_buf), "已切换为 %s",
                                      role_switch_target_name_.c_str());
                        SetSettingsMsg(role_switch_outfit_ < 0 ? msg_buf : "已应用套装");
                    } else {
                        SetSettingsMsg(role_switch_outfit_ < 0 ? "角色加载失败"
                                                               : "加载失败，保留原套装");
                    }
                    if (role_switch_outfit_ >= 0 &&
                        static_cast<size_t>(role_switch_outfit_) < WardrobeFor(active_role_id_).outfits.size()) {
                        ESP_LOGI(TAG, "Wardrobe UI id=%s ok=%d elapsed_us=%lld",
                                 WardrobeFor(active_role_id_).outfits[role_switch_outfit_].id.c_str(), !failed,
                                 now_us - role_switch_requested_us_);
                    }
                    const bool wardrobe_done = (role_switch_outfit_ >= 0);
                    role_switch_done_us_ = 0;
                    role_switch_stage_.store(0);
                    role_switching_.store(false);
                    if (!failed && wardrobe_done &&
                        ui_page_ == UiPage::kSettingsWardrobe &&
                        wardrobe_parent_ == UiPage::kNone) {
                        CloseSettings();
                    }
                }
            }
        } else if (ems1_avatar_ && ems1_avatar_->ready()) {
            if (has_new_zoom) {
                target_view_scale_ = std::clamp(next_zoom_scale, kMinViewScale, kMaxViewScale);
                view_reset_animating_ = true;
            }
            UpdateViewSmooth(dt);

            if (has_new_action) {
                if (face_front_for_action && std::strcmp(next_action, "idle") != 0 &&
                    std::strcmp(next_action, "listen") != 0) {
                    turn_yaw_ = 0.0f;
                    walk_target_cx_ = view_cx_;
                    walk_last_activity_us_ = now_us;
                }
                ApplyRigActionSafe(next_action, next_fade_ms);
                lingya_sleep_elapsed = 0.0f;
            }
            if (clear_all_parts) {
                (void)clear_parts_fade_ms;
                ems1_avatar_->ClearAllOverrides();
            }
            for (size_t i = 0; i < part_cmd_count; ++i) {
                ems1_avatar_->SetChannelOverride(part_cmds[i].channel_id, part_cmds[i].value, 1.0f);
            }
            if (expired_clear_parts && !clear_all_parts && part_cmd_count == 0) {
                ems1_avatar_->ClearAllOverrides();
            }
            if (apply_mood_now) {
                ApplyMoodOverrides(snap_mood, snap_mood_intensity, 380);
            } else if (clear_mood_now) {
                ClearMoodOverrides(420);
            }

            UpdateWalk(now_us);
            UpdateDizzy(now_us);
            const float desired_talk = target_talk_level_.load();
            const float residual = desired_talk > smoothed_talk ? 0.55f : 0.78f;
            const float coeff = 1.0f - std::pow(residual, dt * 30.0f);
            smoothed_talk += (desired_talk - smoothed_talk) * coeff;
            if (smoothed_talk < 0.01f && desired_talk < 0.01f) {
                smoothed_talk = 0.0f;
            }
            ems1_avatar_->SetTalkLevel(smoothed_talk);

            const char* cur_rig_action = ems1_avatar_->CurrentAction();
            const bool front_action_active =
                cur_rig_action != nullptr && std::strcmp(cur_rig_action, "idle") != 0 &&
                std::strcmp(cur_rig_action, "listen") != 0;
            const bool speaking_active =
                smoothed_talk > 0.03f || desired_talk > 0.03f ||
                static_cast<BadgeState>(badge_state_.load()) == BadgeState::kSpeaking;
            const bool allow_walk_follow =
                ui_page_ == UiPage::kNone && !role_switching_.load() &&
                avatar_turn_request_.load() == 0 && ems1_avatar_->has_turn() &&
                ems1_avatar_->has_side_walk() &&
                (mcp_walk_active_ || tickle_flee_active_ ||
                 (!speaking_active && !front_action_active && walk_start_us_ == 0));
            UpdateWalkFollow(dt, now_us, allow_walk_follow);

            if (avatar_turn_request_.load() == 0) {
                const char* action = ems1_avatar_->CurrentAction();
                if (active_role_id_ == "lingya" && action != nullptr && std::strcmp(action, "sleepy") == 0) {
                    lingya_sleep_elapsed += dt * kMotionTimeScale;
                    if (lingya_sleep_elapsed >= kLingyaSleepSettleSeconds) {
                        ApplyRigActionSafe("sleep", 180);
                        lingya_sleep_elapsed = 0.0f;
                    }
                } else {
                    lingya_sleep_elapsed = 0.0f;
                }
            }
        }

        float visible_yaw = turn_yaw_;
        if (visible_yaw > 0.05f) {
            visible_yaw = std::fmod(visible_yaw + walk_sway_yaw_ + 360.0f, 360.0f);
            if (visible_yaw <= 0.05f || visible_yaw >= 359.95f) {
                visible_yaw = turn_yaw_;
            }
        }
        bool automatic_turn = false;
#if MOTION_RIG_S31_BENCH
        bool benchmark_turn_finished = false;
#endif
#if MOTION_RIG_DAFEIYU_TURN_TEST
        bool frame_committed = false;
#endif
        const bool can_turn = can_play_gesture && ems1_avatar_->has_turn();
        const uint8_t turn_request = avatar_turn_request_.load();
        if (turn_request != 0 && turn_request != kTurnRunning) {
            if (can_turn) {
                turn = {};
                turn.rounds = turn_request;
                turn.start_us = now_us;
                turn_yaw_ = 0.0f;
                avatar_turn_request_.store(kTurnRunning);
#if MOTION_RIG_DAFEIYU_TURN_TEST
                turn.last_commit_us = now_us;
                turn.min_heap = turn.initial_heap = heap_caps_get_free_size(kTurnHeapCaps);
                ESP_LOGI(TAG, "Iris turn start rounds=%u heap=%zu",
                         static_cast<unsigned>(turn.rounds), turn.initial_heap);
#endif
            } else {
                avatar_turn_request_.store(0);
            }
        }
        if (turn.start_us != 0) {
            int64_t elapsed = now_us - turn.start_us;
#if MOTION_RIG_S31_BENCH
            if (bench::verify && bench::turning && bench::frame >= int(bench::warmup)) {
                elapsed = (bench::frame - bench::warmup) * kGestureFramePeriodMs * 1000LL;
            }
#endif
            const int64_t motion_us = kTurnDurationUs * turn.rounds;
            if (!can_turn || avatar_turn_request_.load() != kTurnRunning || elapsed >= motion_us + kTurnSettleUs) {
#if MOTION_RIG_DAFEIYU_TURN_TEST
                const size_t heap = heap_caps_get_free_size(kTurnHeapCaps);
                ESP_LOGI(TAG,
                         "Iris turn done rounds=%u completed=%u ms=%lld commits=%lu views=%lu "
                         "speech=%lu audio=%lu missed=%lu gap_ms=%lld heap=%zu/%zu/%zu",
                         static_cast<unsigned>(turn.rounds), elapsed >= motion_us ? 1U : 0U, elapsed / 1000,
                         static_cast<unsigned long>(turn.committed),
                         static_cast<unsigned long>(turn.unique),
                         static_cast<unsigned long>(turn.speaking),
                         static_cast<unsigned long>(turn.audible),
                         static_cast<unsigned long>(turn.missed), turn.max_gap_us / 1000,
                         turn.initial_heap, std::min(turn.min_heap, heap), heap);
#endif
                turn.start_us = 0;
                avatar_turn_request_.store(0);
                if (dizzy_pending_after_turn_) {
                    dizzy_pending_after_turn_ = false;
                    if (can_turn && elapsed >= motion_us) {
                        dizzy_start_us_ = now_us;
                        dizzy_until_us_ = now_us + 2200000;
                        QueueTimedAvatarAction("shake", 2200, 180, AvatarActionSource::Touch);
                    }
                }
#if MOTION_RIG_S31_BENCH
                benchmark_turn_finished = can_turn && elapsed >= motion_us + kTurnSettleUs;
#endif
            } else if (elapsed >= motion_us) {
                automatic_turn = true;
                visible_yaw = 0.0f;
            } else {
                const float progress = static_cast<float>(elapsed) / motion_us;
                // Ease into and out of the whole turn without pausing between revolutions.
                constexpr float kFullTurnRadians = 6.2831853f;
                const float eased = progress - 0.28f * std::sin(kFullTurnRadians * progress) /
                                                   kFullTurnRadians;
                visible_yaw = std::fmod(eased * 360.0f * turn.rounds, 360.0f);
                automatic_turn = true;
            }
        }
        bool rendered = false;
#if MOTION_RIG_S31_BENCH
        bool bench_checked = false;
#endif
        if (fb_mutex_ != nullptr && xSemaphoreTake(fb_mutex_, pdMS_TO_TICKS(50)) == pdTRUE) {
            if (pingpong_ready_) {
                uint16_t* target_fb = pingpong_fb_[pingpong_draw_idx_];
                if (render_fb_ != target_fb) {
                    render_fb_ = target_fb;
                    if (hud_canvas_ != nullptr) {
                        lv_canvas_set_buffer(hud_canvas_, render_fb_, width_, height_,
                                             LV_COLOR_FORMAT_RGB565);
                    }
                }
                render_fb_swapped_ = false;
            }
            if (ui_page_ != UiPage::kNone) {
                if (ui_page_ == UiPage::kSettingsWardrobe && !was_pressed_ &&
                    std::fabs(wardrobe_scroll_vel_) > 1.0f) {
                    const int max_scroll = WardrobeMaxScrollY();
                    const int step = static_cast<int>(std::lround(wardrobe_scroll_vel_ * dt));
                    const int next_scroll = std::clamp(wardrobe_scroll_y_ + step, 0, max_scroll);
                    if (next_scroll == 0 || next_scroll == max_scroll) {
                        wardrobe_scroll_vel_ = 0.0f;
                    } else {
                        wardrobe_scroll_vel_ *= std::exp(-dt * 8.0f);
                    }
                    wardrobe_scroll_y_ = next_scroll;
                    if (std::fabs(wardrobe_scroll_vel_) < 12.0f) {
                        wardrobe_scroll_vel_ = 0.0f;
                    }
                }
                DrawSettingsOverlay(now_us);
                rendered = true;
            } else if (!role_switching_.load() && ems1_avatar_ && ems1_avatar_->ready()) {
                DrawAvatarBackground();
                const bool use_side_walk =
                    ems1_avatar_->has_side_walk() && !automatic_turn && avatar_turn_request_.load() == 0 &&
                    std::fabs(visible_yaw - (walk_facing_right_ ? 90.0f : 270.0f)) <= 6.0f &&
                    walk_move_blend_ > 0.02f;
                const float draw_y = view_cy_ + (use_side_walk ? 0.0f : walk_bob_y_);
                if (!use_side_walk) {
                    const float scale_ratio = view_scale_ / kDefaultViewScale;
                    const float flight_amt =
                        std::clamp(-walk_bob_y_ / (8.0f * scale_ratio), 0.0f, 0.5f);
                    avatar_frame::DrawAvatarGroundShadow(
                        render_fb_, width_, height_, view_cx_, view_cy_, scale_ratio, visible_yaw,
                        active_role_id_.c_str(), visible_yaw > 0.05f && ems1_avatar_->has_turn(),
                        flight_amt);
                }
                const float anim_dt = use_side_walk ? dt : (dt * kMotionTimeScale);
                const bool avatar_drawn = ems1_avatar_->Draw(
                    render_fb_, width_, height_, view_cx_, draw_y, view_scale_, visible_yaw,
                    use_side_walk, walk_run_blend_ > 0.5f, walk_facing_right_, anim_dt, smoothed_talk);
                if (avatar_drawn) {
                    const float elapsed_s = static_cast<float>(now_us - start_us) * 1e-6f;
                    DrawOverlayHud(elapsed_s, now_us);
                    rendered = true;
                }
            }
            if (rendered && pingpong_ready_) {
#if MOTION_RIG_S31_BENCH
                if (bench::frame >= 0 && bench::verify) {
                    if (bench::shadow != nullptr) {
                        std::memcpy(bench::shadow, render_fb_, fb_bytes_);
                    }
                    bench::CheckFrame(render_fb_, size_t(width_) * height_ * sizeof(uint16_t));
                    bench_checked = true;
                }
#endif
                avatar_frame::SwapRgb565InPlace(render_fb_, width_, height_);
                render_fb_swapped_ = true;
                esp_cache_msync(render_fb_, fb_bytes_,
                                ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
            }
            xSemaphoreGive(fb_mutex_);
        }

#if MOTION_RIG_DAFEIYU_TURN_TEST
        size_t submitted_bytes = 0;
        const int64_t ready_to_present_us = gesture.name != nullptr ? esp_timer_get_time() : 0;
#endif
        avatar_damage::Band damage{0, height_};
        if (rendered && history_valid) {
            damage = avatar_damage::ChangedRows(presented_fb_, render_fb_, width_, height_);
        }
        const bool unchanged = rendered && damage.first == damage.end;
        if (rendered && !unchanged && pingpong_ready_) {
            uint16_t* submit_fb = pingpong_fb_[pingpong_draw_idx_];
            esp_err_t err = PingPongQuiesce(1000) ? ESP_OK : ESP_ERR_TIMEOUT;
            if (err == ESP_OK) {
                if (Lock(100)) {
                    const uint64_t next_id = ++pingpong_submitted_id_;
                    pingpong_inflight_id_.store(next_id, std::memory_order_release);
                    err = esp_lcd_panel_draw_bitmap(panel_, 0, 0, width_, height_, submit_fb);
                    if (err != ESP_OK) {
                        --pingpong_submitted_id_;
                        pingpong_inflight_id_.store(0, std::memory_order_release);
                    }
                    Unlock();
                } else {
                    err = ESP_ERR_TIMEOUT;
                }
            }
            if (err == ESP_OK) {
                pingpong_draw_idx_ ^= 1;
#if MOTION_RIG_DAFEIYU_TURN_TEST
                submitted_bytes += fb_bytes_;
                frame_committed = true;
#endif
            } else {
                ESP_LOGW(TAG, "Ping-pong frame failed: %s", esp_err_to_name(err));
            }
        } else if (rendered && !unchanged && presenter_ != nullptr) {
            const esp_display_present_area_t dirty = {
                .x1 = 0,
                .y1 = damage.first,
                .x2 = width_ - 1,
                .y2 = damage.end - 1,
            };
            const esp_display_present_surface_request_t req = {
                .dirty_areas = &dirty,
                .dirty_area_count = 1,
                .render_alignment = {},
                .has_scroll = false,
                .scroll_viewport = {},
                .scroll_dx = 0,
                .scroll_dy = 0,
            };
            esp_display_present_area_t render_areas[1] = {};
            size_t render_area_count = 0;
            bool full_coverage = false;
            esp_err_t err = esp_display_presenter_begin_next_frame(
                presenter_, &req, render_areas, 1, &render_area_count, &full_coverage);
            if (err == ESP_OK) {
                const size_t src_stride_px = static_cast<size_t>(width_);
                const size_t row_bytes = src_stride_px * sizeof(uint16_t);
                // This producer requests a single full-width band with no alignment.
                const auto area = full_coverage
                                      ? esp_display_present_area_t{0, 0, width_ - 1, height_ - 1}
                                      : render_areas[0];
                if (!full_coverage &&
                    (render_area_count != 1 || area.x1 != 0 || area.x2 != width_ - 1 ||
                     area.y1 < 0 || area.y1 > damage.first || area.y2 < damage.end - 1 ||
                     area.y2 >= height_)) {
                    err = ESP_ERR_INVALID_STATE;
                }
                int y = area.y1;
                while (err == ESP_OK && y <= area.y2) {
                    esp_display_presenter_buffer_t lease = {};
                    err = esp_display_presenter_acquire_buffer(presenter_, &lease);
                    if (err != ESP_OK) {
                        break;
                    }
                    const size_t remain_rows = static_cast<size_t>(area.y2 + 1 - y);
                    size_t strip_rows = std::min<size_t>(lease.surface.height, remain_rows);
                    if (lease.resolve_rows != nullptr) {
                        err = lease.resolve_rows(lease.resolve_rows_ctx, lease.lease_id,
                                                 row_bytes, strip_rows, &strip_rows);
                        if (err != ESP_OK) {
                            break;
                        }
                    }
                    strip_rows = std::min(strip_rows, remain_rows);
                    std::memcpy(lease.surface.pixels,
                                render_fb_ + static_cast<size_t>(y) * src_stride_px,
                                strip_rows * row_bytes);
                    const esp_display_present_area_t strip_area = {
                        .x1 = 0,
                        .y1 = y,
                        .x2 = width_ - 1,
                        .y2 = y + static_cast<int>(strip_rows) - 1,
                    };
#if MOTION_RIG_S31_BENCH
                    if (bench::shadow)
                        std::memcpy(bench::shadow + size_t(y) * width_, lease.surface.pixels,
                                    strip_rows * row_bytes);
#endif
                    err = esp_display_presenter_submit_buffer(
                        presenter_, &lease, &strip_area, row_bytes);
#if MOTION_RIG_DAFEIYU_TURN_TEST
                    if (err == ESP_OK)
                        submitted_bytes += strip_rows * row_bytes;
#endif
                    y += static_cast<int>(strip_rows);
                }
                if (err == ESP_OK) {
                    const esp_display_presenter_submit_t submit = {
                        .coverage = full_coverage ? ESP_DISPLAY_PRESENT_COVERAGE_FULL
                                                  : ESP_DISPLAY_PRESENT_COVERAGE_AREAS,
                        .areas = full_coverage ? nullptr : &area,
                        .area_count = full_coverage ? 0U : 1U,
                    };
                    if (Lock(100)) {
                        err = esp_display_presenter_commit_frame(presenter_, &submit);
                        Unlock();
                    } else {
                        esp_display_presenter_cancel_frame(presenter_);
                        err = ESP_ERR_TIMEOUT;
                    }
                } else {
                    esp_display_presenter_cancel_frame(presenter_);
                }
            }
            history_valid = err == ESP_OK && presented_fb_ != nullptr;
            if (history_valid) {
                const size_t start = static_cast<size_t>(damage.first) * width_;
                const size_t bytes =
                    static_cast<size_t>(damage.end - damage.first) * width_ * sizeof(uint16_t);
                std::memcpy(presented_fb_ + start, render_fb_ + start, bytes);
            }
            if (err != ESP_OK) {
                ESP_LOGW(TAG, "Presenter frame failed: %s", esp_err_to_name(err));
            }
#if MOTION_RIG_DAFEIYU_TURN_TEST
            frame_committed = err == ESP_OK;
#endif
        }

        bool slow_refresh = power_save_.load() && ui_page_ == UiPage::kNone;
        uint32_t active_period_ms = kFramePeriodMs;
        if (voice_combo_active_.load() || automatic_turn) {
            slow_refresh = false;
            active_period_ms = kGestureFramePeriodMs;
        }
#if MOTION_RIG_DAFEIYU_TURN_TEST
        if (gesture.name != nullptr) {
            slow_refresh = false;
            active_period_ms = gesture.baseline ? kFramePeriodMs : kGestureFramePeriodMs;
            if (gesture.deadline_us != 0 || automatic_turn) {
                if (frame_committed) {
                    const int64_t commit_us = esp_timer_get_time();
                    gesture.submitted_bytes += submitted_bytes;
                    gesture.over_budget +=
                        commit_us - now_us > static_cast<int64_t>(active_period_ms) * 1000;
                    gesture.render_us += ready_to_present_us - now_us;
                    gesture.present_us += commit_us - ready_to_present_us;
                    if (gesture.last_commit_us != 0) {
                        gesture.max_gap_us = std::max(gesture.max_gap_us, commit_us - gesture.last_commit_us);
                    }
                    gesture.last_commit_us = commit_us;
                    ++gesture.frames;
                    gesture.speaking += Application::GetInstance().GetDeviceState() == kDeviceStateSpeaking;
                    gesture.audible += target_talk_level_.load() > 0.01f;
                } else {
                    if (unchanged)
                        ++gesture.skipped;
                    else
                        ++gesture.missed;
                }
            }
        }
        if (automatic_turn) {
            turn.min_heap = std::min(turn.min_heap, heap_caps_get_free_size(kTurnHeapCaps));
            if (frame_committed) {
                const int64_t commit_us = esp_timer_get_time();
                turn.max_gap_us = std::max(turn.max_gap_us, commit_us - turn.last_commit_us);
                turn.last_commit_us = commit_us;
                ++turn.committed;
                const int angle = static_cast<int>(visible_yaw * 8.0f);
                turn.unique += turn.previous_frame != angle;
                turn.previous_frame = angle;
                turn.speaking += Application::GetInstance().GetDeviceState() == kDeviceStateSpeaking;
                turn.audible += target_talk_level_.load() > 0.01f;
            } else if (!unchanged) {
                ++turn.missed;
            }
        }
#endif
#if MOTION_RIG_S31_BENCH
        if (bench::frame >= 0) {
            const uint32_t work_us = esp_timer_get_time() - now_us;
            const char* gesture_action = active_role_id_ == "lili" ? "wave" : "walk";
            const char* expected_action = bench::turning ? "idle" : gesture_action;
            const char* action = ems1_avatar_ ? ems1_avatar_->CurrentAction() : nullptr;
            if (!rendered || (!frame_committed && !unchanged) || view_scale_ != 1.0f ||
                !ems1_avatar_ || !ems1_avatar_->has_turn() || (BENCH_DIRTY_ROWS && !presented_fb_) ||
                !action || std::strcmp(action, expected_action) != 0)
                ++bench::misses;
            if (bench::verify && !bench_checked) {
                bench::CheckFrame(render_fb_, size_t(width_) * height_ * sizeof(uint16_t));
            }
            bool turn_ended = false;
            if (bench::frame >= int(bench::warmup)) {
                bench::work[bench::frame - bench::warmup] = work_us;
                bench::committed += frame_committed;
                if (automatic_turn && visible_yaw > 0.05f) {
                    ++bench::atlas_frames;
                    bench::sectors |= 1U << static_cast<unsigned>(visible_yaw / 22.5f);
                }
                turn_ended = bench::turning && !automatic_turn;
                bench::internal_free =
                    std::min(bench::internal_free, heap_caps_get_free_size(bench::internal));
                bench::psram_free =
                    std::min(bench::psram_free, heap_caps_get_free_size(bench::psram));
            }
            slow_refresh = false;
            active_period_ms = kGestureFramePeriodMs;
            const unsigned limit = bench::turning ? bench::turn_samples : bench::samples;
            if (++bench::frame == int(bench::warmup + limit) || turn_ended) {
                if (bench::turning && !benchmark_turn_finished)
                    ++bench::misses;
                const avatar_bench::CacheStats empty_stats{};
                if (pingpong_ready_) {
                    const bool quiesce_ok = PingPongQuiesce(1000);
                    bench::Finish(nullptr, active_role_id_.c_str(), BENCH_DIRTY_ROWS,
                                  BENCH_CACHE_VIEWS, empty_stats,
                                  pingpong_completed_id_.load(std::memory_order_acquire),
                                  quiesce_ok);
                } else {
                    bench::Finish(presenter_, active_role_id_.c_str(), BENCH_DIRTY_ROWS,
                                  BENCH_CACHE_VIEWS, empty_stats);
                }
                RequestAction("idle", 180);
            }
        }
#endif
        const uint32_t period_ms = slow_refresh ? kPowerSavePeriodMs : active_period_ms;
        const int64_t frame_elapsed_ms = (esp_timer_get_time() - now_us) / 1000;
        const int32_t sleep_ms = static_cast<int32_t>(period_ms) - static_cast<int32_t>(frame_elapsed_ms);
        vTaskDelay(pdMS_TO_TICKS(sleep_ms > 2 ? sleep_ms : 2));
    }

    if (presenter_ != nullptr) {
        (void)esp_display_presenter_quiesce(presenter_, 1000);
        (void)esp_display_presenter_delete(presenter_);
        presenter_ = nullptr;
    }
}
