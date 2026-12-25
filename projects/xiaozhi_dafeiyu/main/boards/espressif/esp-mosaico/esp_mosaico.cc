#include "application.h"
#include "backlight.h"
#include "bq27220.h"
#include "button.h"
#include "codecs/es8311_audio_codec.h"
#include "config.h"
#include "display/emote_motion_display.h"
#include "esp_lcd_co5300.h"
#include "esp_lcd_touch_cst9220.h"
#include "esp_video.h"
#include "i2c_bus.h"
#include "led/gpio_led.h"
#include "mcp_server.h"
#include "mosaico_shared.h"
#include "settings.h"
#include "wifi_board.h"

#include <cJSON.h>
#include <driver/gpio.h>
#include <driver/i2c_master.h>
#include <driver/spi_master.h>
#include <esp_check.h>
#include <esp_efuse.h>
#include <esp_efuse_table.h>
#include <esp_heap_caps.h>
#include <esp_iris.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#if defined(MOTION_RIG_IRIS_VOICE_TEST) && MOTION_RIG_IRIS_VOICE_TEST
#include <freertos/semphr.h>
#include <mutex>
#endif
#include <hal/usb_serial_jtag_ll.h>
#include <mbedtls/platform_util.h>
#include <ssid_manager.h>

#include <cstring>
#include <string>

#define TAG "EspMosaico"
#define LCD_OPCODE_WRITE_CMD (0x02ULL)

namespace {

enum class BoardVariant {
    kV1_0,
    kV1_2,
};

constexpr uint16_t HardwareVersion(uint8_t major, uint8_t minor) {
    return (static_cast<uint16_t>(major) << 8) | minor;
}

constexpr size_t kModuleEepromSize = 0x86;
constexpr int kModuleEepromTimeoutMs = 100;
constexpr size_t kModuleEepromDescCrcOffset = 0x34;
constexpr size_t kModuleEepromMfgCrcOffset = 0x3E;
constexpr size_t kModuleEepromParamCrcOffset = 0x84;
constexpr uint8_t kModuleTypeCamera = 0x07;

// Mosaico BSP's interim fixed-EDV profile, characterized for its 80 mAh cell.
static const parameter_cedv_t kBatteryCedv = {
    .full_charge_cap = 80,
    .design_cap = 80,
    .reserve_cap = 0,
    .near_full = 5,
    .self_discharge_rate = 20,
    .EDV0 = 3000,
    .EDV1 = 3410,
    .EDV2 = 3530,
    .EMF = 3670,
    .C0 = 115,
    .R0 = 968,
    .T0 = 4547,
    .R1 = 4764,
    .TC = 11,
    .C1 = 0,
    .DOD0 = 4147,
    .DOD10 = 4002,
    .DOD20 = 3969,
    .DOD30 = 3938,
    .DOD40 = 3880,
    .DOD50 = 3824,
    .DOD60 = 3794,
    .DOD70 = 3753,
    .DOD80 = 3677,
    .DOD90 = 3574,
    .DOD100 = 3490,
};

static const gauging_config_t kBatteryGauging = {
    .CCT = true,
    .SC = true,
    .FCC_LIM = true,
    .FC_FOR_VDQ = true,
    .IGNORE_SD = true,
};

uint16_t Crc16(const uint8_t* data, size_t length) {
    uint16_t crc = 0xFFFF;
    for (size_t i = 0; i < length; ++i) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc & 1U) ? static_cast<uint16_t>((crc >> 1) ^ 0xA001U)
                             : static_cast<uint16_t>(crc >> 1);
        }
    }
    return crc;
}

uint16_t ReadLe16(const uint8_t* data) {
    return static_cast<uint16_t>(data[0]) | (static_cast<uint16_t>(data[1]) << 8);
}

bool IsCameraModuleDescriptor(const uint8_t* descriptor) {
    return std::memcmp(descriptor, "ESP", 3) == 0 && descriptor[3] == kModuleTypeCamera &&
           ReadLe16(descriptor + kModuleEepromDescCrcOffset) ==
               Crc16(descriptor, kModuleEepromDescCrcOffset) &&
           ReadLe16(descriptor + kModuleEepromMfgCrcOffset) ==
               Crc16(descriptor + 0x36, kModuleEepromMfgCrcOffset - 0x36) &&
           ReadLe16(descriptor + kModuleEepromParamCrcOffset) ==
               Crc16(descriptor + 0x40, kModuleEepromParamCrcOffset - 0x40);
}

static const co5300_lcd_init_cmd_t kCo5300InitCommands[] = {
    {0x11, nullptr, 0, 600},
    {0xFE, (uint8_t[]){0x20}, 1, 0},
    {0x19, (uint8_t[]){0x10}, 1, 0},
    {0x1C, (uint8_t[]){0xA0}, 1, 0},
    {0xFE, (uint8_t[]){0x00}, 1, 0},
    {0xC4, (uint8_t[]){0x80}, 1, 0},
    {0x3A, (uint8_t[]){0x55}, 1, 0},
    {0x35, (uint8_t[]){0x00}, 1, 0},
    {0x53, (uint8_t[]){0x20}, 1, 0},
    {0x51, (uint8_t[]){0xFF}, 1, 0},
    {0x63, (uint8_t[]){0xFF}, 1, 0},
    {0x2A, (uint8_t[]){0x00, 0x00, 0x01, 0xDF}, 4, 0},
    {0x2B, (uint8_t[]){0x00, 0x00, 0x01, 0xDF}, 4, 0},
    {0x29, nullptr, 0, 600},
};

}  // namespace

class MosaicoBacklight : public Backlight {
public:
    MosaicoBacklight(esp_lcd_panel_io_handle_t panel_io, Display* display)
        : panel_io_(panel_io), display_(display) {}

protected:
    void SetBrightnessImpl(uint8_t brightness) override {
        DisplayLockGuard lock(display_);
        const uint8_t data[] = {static_cast<uint8_t>((255 * brightness) / 100)};
        const int command = (0x51 << 8) | (LCD_OPCODE_WRITE_CMD << 24);
        ESP_ERROR_CHECK_WITHOUT_ABORT(
            esp_lcd_panel_io_tx_param(panel_io_, command, data, sizeof(data)));
    }

private:
    esp_lcd_panel_io_handle_t panel_io_;
    Display* display_;
};

class MosaicoDisplay : public EmoteMotionDisplay {
public:
    using EmoteMotionDisplay::EmoteMotionDisplay;
};

class EspMosaicoBoard : public WifiBoard {
private:
    BoardVariant variant_ = BoardVariant::kV1_0;
    i2c_bus_handle_t shared_i2c_bus_ = nullptr;
    i2c_master_bus_handle_t i2c_bus_ = nullptr;
    i2c_master_bus_handle_t camera_i2c_bus_ = nullptr;
    Button ai_button_;
    MosaicoDisplay* display_ = nullptr;
    MosaicoBacklight* backlight_ = nullptr;
    esp_lcd_touch_handle_t touch_ = nullptr;
    esp_lcd_panel_io_handle_t touch_io_ = nullptr;
    EspVideo* camera_ = nullptr;
    bq27220_handle_t battery_ = nullptr;

    bool IsV1_0() const { return variant_ == BoardVariant::kV1_0; }

    esp_err_t DetectBoardVariant() {
        uint16_t version = 0;
        ESP_RETURN_ON_ERROR(
            esp_efuse_read_field_blob(ESP_EFUSE_USER_DATA, &version, sizeof(version) * 8), TAG,
            "read hardware version from eFuse failed");
        switch (version) {
            case HardwareVersion(1, 0):
                variant_ = BoardVariant::kV1_0;
                break;
            case HardwareVersion(1, 1):
            case HardwareVersion(1, 2):
                variant_ = BoardVariant::kV1_2;
                break;
            default:
                ESP_LOGE(TAG, "unsupported ESP-Mosaico hardware version 0x%04X", version);
                return ESP_ERR_NOT_SUPPORTED;
        }
        ESP_LOGI(TAG, "ESP-Mosaico v%u.%u detected", version >> 8, version & 0xFF);
        return ESP_OK;
    }

    void ConfigureOutput(gpio_num_t pin, int level, gpio_mode_t mode = GPIO_MODE_OUTPUT) {
        ESP_ERROR_CHECK(gpio_set_level(pin, level));
        const gpio_config_t config = {
            .pin_bit_mask = BIT64(pin),
            .mode = mode,
            .pull_up_en = GPIO_PULLUP_DISABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type = GPIO_INTR_DISABLE,
        };
        ESP_ERROR_CHECK(gpio_config(&config));
    }

    void InitializeCameraFlash() {
        const gpio_config_t config = {
            .pin_bit_mask = BIT64(CAMERA_FLASH_GPIO),
            .mode = GPIO_MODE_OUTPUT,
            .pull_up_en = GPIO_PULLUP_ENABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type = GPIO_INTR_DISABLE,
        };
        ESP_ERROR_CHECK(gpio_set_level(CAMERA_FLASH_GPIO, 1));
        ESP_ERROR_CHECK(gpio_config(&config));
    }

    void InitializePower() {
        ESP_ERROR_CHECK(DetectBoardVariant());
        ConfigureOutput(POWER_VCC_3V3_GPIO, 0);  // VCC_PW is active low.
        if (IsV1_0()) {
            ConfigureOutput(POWER_CODEC_3V3_V1_0_GPIO, 1);
        }
        ConfigureOutput(POWER_SHUTDOWN_GPIO, 1, GPIO_MODE_OUTPUT_OD);
        vTaskDelay(pdMS_TO_TICKS(10));
    }

    void InitializeI2c() {
        const i2c_config_t config = {
            .mode = I2C_MODE_MASTER,
            .sda_io_num = IsV1_0() ? I2C_SDA_V1_0 : I2C_SDA_V1_2,
            .scl_io_num = IsV1_0() ? I2C_SCL_V1_0 : I2C_SCL_V1_2,
            .sda_pullup_en = true,
            .scl_pullup_en = true,
            .master = {.clk_speed = BATTERY_I2C_SPEED_HZ},
            .clk_flags = 0,
        };
        shared_i2c_bus_ = i2c_bus_create(I2C_NUM_0, &config);
        if (shared_i2c_bus_ == nullptr) {
            ESP_LOGE(TAG, "create shared I2C bus failed");
            ESP_ERROR_CHECK(ESP_FAIL);
        }
        i2c_bus_ = i2c_bus_get_internal_bus_handle(shared_i2c_bus_);

        if (i2c_bus_ == nullptr) {
            ESP_LOGE(TAG, "get shared I2C master handle failed");
            ESP_ERROR_CHECK(ESP_FAIL);
        }
    }

    void InitializeBattery() {
        const bq27220_config_t config = {
            .i2c_bus = shared_i2c_bus_,
            .cfg = &kBatteryGauging,
            .cedv = &kBatteryCedv,
        };
        battery_ = bq27220_create(&config);
        if (battery_ == nullptr) {
            ESP_LOGW(TAG, "BQ27220 at 0x%02X not detected; battery reporting disabled",
                     BATTERY_BQ27220_I2C_ADDR);
            return;
        }
        const esp_err_t err = bq27220_seal(battery_);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "seal BQ27220 failed: %s; battery reporting disabled",
                     esp_err_to_name(err));
            ESP_ERROR_CHECK_WITHOUT_ABORT(bq27220_delete(battery_));
            battery_ = nullptr;
            return;
        }
        ESP_LOGI(TAG, "BQ27220 ready: %u mV", bq27220_get_voltage(battery_));
    }

    void InitializeButtons() {
        ai_button_.OnClick([this]() {
            auto& app = Application::GetInstance();
            if (app.GetDeviceState() == kDeviceStateStarting) {
                EnterWifiConfigMode();
                return;
            }
            app.ToggleChatState();
        });
    }

    void InitializeDisplay() {
        constexpr uint32_t kInternalDmaCaps = MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA;
        const size_t dma_before = heap_caps_get_free_size(kInternalDmaCaps);
        const gpio_num_t sclk = IsV1_0() ? DISPLAY_QSPI_SCLK_V1_0 : DISPLAY_QSPI_SCLK_V1_2;
        const gpio_num_t reset = IsV1_0() ? DISPLAY_QSPI_RST_V1_0 : DISPLAY_QSPI_RST_V1_2;
        const spi_bus_config_t bus_config = {
            .data0_io_num = DISPLAY_QSPI_D0,
            .data1_io_num = DISPLAY_QSPI_D1,
            .sclk_io_num = sclk,
            .data2_io_num = DISPLAY_QSPI_D2,
            .data3_io_num = DISPLAY_QSPI_D3,
            .data4_io_num = GPIO_NUM_NC,
            .data5_io_num = GPIO_NUM_NC,
            .data6_io_num = GPIO_NUM_NC,
            .data7_io_num = GPIO_NUM_NC,
            .max_transfer_sz = DISPLAY_WIDTH * DISPLAY_HEIGHT * sizeof(uint16_t),
            .flags = SPICOMMON_BUSFLAG_QUAD,
        };
        ESP_ERROR_CHECK(spi_bus_initialize(DISPLAY_QSPI_HOST, &bus_config, SPI_DMA_CH_AUTO));

        esp_lcd_panel_io_handle_t panel_io = nullptr;
        const esp_lcd_panel_io_spi_config_t io_config = {
            .cs_gpio_num = DISPLAY_QSPI_CS,
            .dc_gpio_num = GPIO_NUM_NC,
            .spi_mode = 0,
            .pclk_hz = DISPLAY_QSPI_PCLK_HZ,
            // 480x480 RGB565 (460,800 B) splits into 15 chunks at S31's 32,767 B SPI DMA cap.
            .trans_queue_depth = 16,
            .lcd_cmd_bits = 32,
            .lcd_param_bits = 8,
            .flags = {.quad_mode = true, .psram_dma_direct = true},
        };
        ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(DISPLAY_QSPI_HOST, &io_config, &panel_io));

        co5300_vendor_config_t vendor_config = {
            .init_cmds = kCo5300InitCommands,
            .init_cmds_size = sizeof(kCo5300InitCommands) / sizeof(kCo5300InitCommands[0]),
            .flags = {.use_qspi_interface = true},
        };
        esp_lcd_panel_handle_t panel = nullptr;
        const esp_lcd_panel_dev_config_t panel_config = {
            .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
            .bits_per_pixel = 16,
            .reset_gpio_num = reset,
            .vendor_config = &vendor_config,
        };
        ESP_ERROR_CHECK(esp_lcd_new_panel_co5300(panel_io, &panel_config, &panel));
        ESP_ERROR_CHECK(esp_lcd_panel_reset(panel));
        ESP_ERROR_CHECK(esp_lcd_panel_init(panel));
        ESP_ERROR_CHECK(esp_lcd_panel_mirror(panel, DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y));
        ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel, true));
        ESP_LOGI(TAG, "LCD panel: internal DMA free %zu -> %zu B, largest block %zu B", dma_before,
                 heap_caps_get_free_size(kInternalDmaCaps),
                 heap_caps_get_largest_free_block(kInternalDmaCaps));

        display_ = new MosaicoDisplay(panel_io, panel, DISPLAY_WIDTH, DISPLAY_HEIGHT);
        display_->SetTeSyncConfig(DISPLAY_TE_GPIO, DISPLAY_QSPI_PCLK_HZ, DISPLAY_QSPI_DATA_LINES);
        display_->SetLongPressCallback([]() {
            auto& app = Application::GetInstance();
            app.Schedule([&app]() {
                if (app.GetDeviceState() == kDeviceStateStarting) {
                    return;
                }
                app.ToggleChatState();
            });
        });
        backlight_ = new MosaicoBacklight(panel_io, display_);
        backlight_->RestoreBrightness();
    }

    void InitializeTouch() {
        const esp_lcd_touch_config_t touch_config = {
            .x_max = DISPLAY_WIDTH - 1,
            .y_max = DISPLAY_HEIGHT - 1,
            .rst_gpio_num = GPIO_NUM_NC,
            .int_gpio_num = TOUCH_INT_PIN,
            .levels = {.reset = 0, .interrupt = 0},
            .flags = {.swap_xy = false, .mirror_x = false, .mirror_y = false},
        };
        const esp_lcd_panel_io_i2c_config_t io_config = {
            .dev_addr = ESP_LCD_TOUCH_IO_I2C_CST9220_ADDRESS,
            .scl_speed_hz = 400 * 1000,
            .control_phase_bytes = 1,
            .dc_bit_offset = 0,
            .lcd_cmd_bits = 8,
            .lcd_param_bits = 8,
            .flags = {.disable_control_phase = true},
            .transaction_timeout_ms = 100,
        };
        esp_err_t err = esp_lcd_new_panel_io_i2c(i2c_bus_, &io_config, &touch_io_);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "create CST9220 panel IO failed: %s; continuing without touch",
                     esp_err_to_name(err));
            return;
        }
        err = esp_lcd_touch_new_i2c_cst9220(touch_io_, &touch_config, &touch_);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "initialize CST9220 failed: %s; continuing without touch",
                     esp_err_to_name(err));
            ESP_ERROR_CHECK(esp_lcd_panel_io_del(touch_io_));
            touch_io_ = nullptr;
            return;
        }
        if (display_ != nullptr) {
            display_->SetTouchHandle(touch_);
        }
    }

    void InitializeCameraI2c() {
        if (IsV1_0()) {
            camera_i2c_bus_ = i2c_bus_;
            return;
        }
        const i2c_master_bus_config_t config = {
            .i2c_port = CAMERA_I2C_PORT_V1_2,
            .sda_io_num = CAMERA_I2C_SDA,
            .scl_io_num = CAMERA_I2C_SCL,
            .clk_source = I2C_CLK_SRC_DEFAULT,
            .glitch_ignore_cnt = 7,
            .intr_priority = 0,
            .trans_queue_depth = 0,
            .flags = {.enable_internal_pullup = 1},
        };
        ESP_ERROR_CHECK(i2c_new_master_bus(&config, &camera_i2c_bus_));
    }

    bool DetectCameraModule() {
        ConfigureOutput(CAMERA_EEPROM_ADDR_SELECT_LEFT_GPIO, 0);
        ConfigureOutput(CAMERA_EEPROM_ADDR_SELECT_RIGHT_GPIO, 1);

        const i2c_device_config_t device_config = {
            .dev_addr_length = I2C_ADDR_BIT_LEN_7,
            .device_address = CAMERA_EEPROM_I2C_ADDR,
            .scl_speed_hz = CAMERA_SCCB_FREQ_HZ,
        };
        i2c_master_dev_handle_t eeprom = nullptr;
        esp_err_t err = i2c_master_bus_add_device(camera_i2c_bus_, &device_config, &eeprom);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "attach left expansion EEPROM failed: %s", esp_err_to_name(err));
            return false;
        }

        uint8_t descriptor[kModuleEepromSize] = {};
        const uint8_t offset = 0;
        // The I2C master API takes milliseconds and converts to ticks internally.
        err = i2c_master_transmit_receive(eeprom, &offset, sizeof(offset), descriptor,
                                          sizeof(descriptor), kModuleEepromTimeoutMs);
        const esp_err_t remove_err = i2c_master_bus_rm_device(eeprom);
        if (remove_err != ESP_OK) {
            ESP_LOGW(TAG, "detach left expansion EEPROM failed: %s", esp_err_to_name(remove_err));
        }
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "read left expansion EEPROM at 0x%02X failed: %s; camera disabled",
                     CAMERA_EEPROM_I2C_ADDR, esp_err_to_name(err));
            return false;
        }
        if (!IsCameraModuleDescriptor(descriptor)) {
            ESP_LOGW(TAG, "left expansion descriptor is not a valid CameraBoard");
            return false;
        }
        ESP_LOGI(TAG, "CameraBoard detected in left expansion slot");
        return true;
    }

    void InitializeCamera() {
        InitializeCameraI2c();
        if (!DetectCameraModule()) {
            return;
        }

        // CameraBoard flash is active low; keep it off while streaming.
        // Use dedicated initialization to keep the internal pull-up enabled.
        InitializeCameraFlash();

        // Camera D2 is GPIO33, shared with USB Serial/JTAG. This build uses
        // the UART console, and JTAG must release the pad before DVP starts.
        usb_serial_jtag_ll_disable_intr_mask(USB_SERIAL_JTAG_LL_INTR_MASK);
        usb_serial_jtag_ll_phy_enable_pad(false);
        usb_serial_jtag_ll_enable_bus_clock(false);

        const esp_cam_ctlr_dvp_pin_config_t dvp_pins = {
            .data_width = CAM_CTLR_DATA_WIDTH_8,
            .data_io = {CAMERA_PIN_D0, CAMERA_PIN_D1, CAMERA_PIN_D2, CAMERA_PIN_D3, CAMERA_PIN_D4,
                        CAMERA_PIN_D5, CAMERA_PIN_D6, CAMERA_PIN_D7},
            .vsync_io = CAMERA_PIN_VSYNC,
            .de_io = CAMERA_PIN_HREF,
            .pclk_io = CAMERA_PIN_PCLK,
            .xclk_io = CAMERA_PIN_XCLK,
        };
        const esp_video_init_sccb_config_t sccb_config = {
            .init_sccb = false,
            .i2c_handle = camera_i2c_bus_,
            .freq = CAMERA_SCCB_FREQ_HZ,
        };
        const esp_video_init_dvp_config_t dvp_config = {
            .sccb_config = sccb_config,
            .reset_pin = CAMERA_PIN_RESET,
            .pwdn_pin = CAMERA_PIN_PWDN,
            .dvp_pin = dvp_pins,
            .xclk_freq = 0,
        };
        const esp_video_init_config_t video_config = {
            .dvp = &dvp_config,
        };
        camera_ = new EspVideo(video_config);
    }

    void InitializeTools() {
        auto& mcp_server = McpServer::GetInstance();

        if (display_ != nullptr) {
            mcp_server.AddTool(
                "self.avatar.perform_action",
                "Make the on-screen 2D digital human avatar perform a body or facial action. "
                "Supported actions: wave (greet/wave), bow (polite bow), nod (agree/nod), "
                "shake (disagree/shake head), hop (happy jump), groove (dance/sway happily), "
                "walk (walk in place), shy (blush shyly), surprise (surprised), think (thinking), "
                "listen (attentive listening), sad (sad), angry (angry), sleepy (drowsy), "
                "idle (return to calm standby), dance_steps (dance footwork), dance_wave "
                "(dance with arm sweeps), cheer_jump (jump and cheer), turn (one full 360-degree "
                "body turn), and greet_sequence (wave, turn, bow). Turn and greeting use their "
                "authored timing. All three selectable avatars support these actions.",
                PropertyList({
                    Property("action", kPropertyTypeString),
                    Property("duration_ms", kPropertyTypeInteger, 4500, 0, 30000),
                }),
                [this](const PropertyList& properties) -> ToolResult {
                    const std::string action = properties["action"].value<std::string>();
                    const int duration_ms = properties["duration_ms"].value<int>();
                    const char* accepted = nullptr;
                    if (!display_->PerformAction(action.c_str(), duration_ms, 280, &accepted)) {
                        return std::unexpected(accepted != nullptr
                            ? "The avatar is already playing a turn or sequence."
                            : "Unknown avatar action. See self.avatar.get_state for supported actions.");
                    }
                    return std::string("{\"ok\":true,\"action\":\"") +
                           accepted +
                           "\",\"duration_ms\":" + std::to_string(duration_ms) + "}";
                });

            mcp_server.AddTool(
                "self.avatar.play_sequence",
                "Play two to four actions in order on the current avatar. "
                "Use comma-separated identifiers from turn, dance_steps, wave, hop, "
                "cheer_jump, bow, and nod, for example wave,turn,bow. All avatars support them. "
                "Explicit voice commands are handled by the device and should not be repeated.",
                PropertyList({
                    Property("actions", kPropertyTypeString).SetMaxLength(64),
                }),
                [this](const PropertyList& properties) -> ToolResult {
                    const auto actions = properties["actions"].value<std::string>();
                    if (!display_->PlayActionSequence(actions)) {
                        return std::unexpected("Invalid sequence or avatar busy. Supply two to four supported actions.");
                    }
                    return true;
                });

            mcp_server.AddTool(
                "self.avatar.set_zoom",
                "Zoom the on-screen digital human view smoothly (zoom_percent 55..185; "
                "95 is default full-body view, 140..185 is a close-up of the face, "
                "55..75 zooms out).",
                PropertyList({
                    Property("zoom_percent", kPropertyTypeInteger, 95, 55, 185),
                }),
                [this](const PropertyList& properties) -> ToolResult {
                    const int zoom_percent = properties["zoom_percent"].value<int>();
                    display_->SetZoomPercent(zoom_percent);
                    return std::string("{\"ok\":true,\"zoom_percent\":") +
                           std::to_string(zoom_percent) + "}";
                });

            mcp_server.AddTool(
                "self.avatar.set_parts",
                "Control individual body parts and facial expressions of the 2D digital human "
                "avatar independently or in combination (with smooth physics follow-through on "
                "hair, ahoge, and tail). Pass parts_json as a JSON object string of part controls. "
                "Normalized keys: raise_left (0..1, screen-left arm up), raise_right (0..1, "
                "screen-right arm up), swing_left (-1..1), swing_right (-1..1), "
                "arm_left_x/y (-1..1), arm_right_x/y (-1..1), "
                "foot_left_lift (0..1, lift screen-left foot), foot_right_lift (0..1), "
                "foot_left_x/foot_right_x (-1..1), "
                "head_yaw (-1..1, head only), head_roll (-1..1, tilt left/right), "
                "head_nod (-1..1, -1 up / +1 down), head_x (-1..1), "
                "body_lean (-1..1), body_x (-1..1), body_y (-1..1, -1 jump / +1 crouch), "
                "squash (-1..1), gaze_x (-1..1), gaze_y (-1..1), "
                "eye_open (0..1), eye_smile (0..1), wink_right (0..1), "
                "mouth_smile (-1..1, -1 pout / +1 big smile), mouth_open (0..1, optional), "
                "blush (0..1). Example: {\"raise_right\":1.0,\"head_roll\":-0.7,\"wink_right\":1.0,\"blush\":0.8}. "
                "Set reset_others=true with parts_json=\"{}\" to clear all part overrides.",
                PropertyList({
                    Property("parts_json", kPropertyTypeString).SetMaxLength(512),
                    Property("duration_ms", kPropertyTypeInteger, 5000, 0, 30000),
                    Property("reset_others", kPropertyTypeBoolean, false),
                }),
                [this](const PropertyList& properties) -> ToolResult {
                    const std::string parts_json = properties["parts_json"].value<std::string>();
                    const int duration_ms = properties["duration_ms"].value<int>();
                    const bool reset_others = properties["reset_others"].value<bool>();
                    std::string applied;
                    std::string err;
                    if (!display_->SetPartsFromJson(parts_json.c_str(), duration_ms, reset_others,
                                                    220, &applied, &err)) {
                        return std::unexpected(err.empty() ? "Failed to set avatar parts" : err);
                    }
                    return std::string("{\"ok\":true,\"applied\":") + applied +
                           ",\"duration_ms\":" + std::to_string(duration_ms) + "}";
                });

            mcp_server.AddTool(
                "self.avatar.get_state",
                "Get the avatar's current role, outfit, action, mood, zoom_percent, x_percent, "
                "facing, busy state, supported_actions, available roles, and each role's outfits.",
                PropertyList(),
                [this](const PropertyList& /*properties*/) -> ToolResult {
                    return display_->GetAvatarStateJson();
                });

            mcp_server.AddTool(
                "self.avatar.switch",
                "Switch the on-screen 2D avatar role or wardrobe outfit. "
                "Roles: 'dafeiyu' (大肥鱼), 'lingya' (铃芽), 'lili' (莉莉). "
                "Use an outfit ID or name from self.avatar.get_state. Omitting role selects lili. Only switch when asked or fitting the scene.",
                PropertyList({
                    Property("role", kPropertyTypeString, std::string("")).SetMaxLength(32),
                    Property("outfit", kPropertyTypeString, std::string("")).SetMaxLength(48),
                }),
                [this](const PropertyList& properties) -> ToolResult {
                    const auto role = properties["role"].value<std::string>();
                    const auto outfit = properties["outfit"].value<std::string>();
                    std::string message;
                    std::string err;
                    if (!display_->SwitchAvatarMcp(role.c_str(), outfit.c_str(), &message, &err)) {
                        return std::unexpected(err.empty() ? "Failed to switch avatar" : err);
                    }
                    return message;
                });

            mcp_server.AddTool(
                "self.avatar.locomote",
                "Walk or run the avatar smoothly across the screen using side-walk animation. "
                "target_x_percent is 15..85 (50=center, 20=left, 80=right). "
                "gait is 'auto', 'walk', or 'run'. Optional arrive_action plays on arrival "
                "(e.g. wave, nod, bow, hop, shy, turn).",
                PropertyList({
                    Property("target_x_percent", kPropertyTypeInteger, 50, 15, 85),
                    Property("gait", kPropertyTypeString, std::string("auto")).SetMaxLength(16),
                    Property("arrive_action", kPropertyTypeString, std::string("")).SetMaxLength(32),
                }),
                [this](const PropertyList& properties) -> ToolResult {
                    const int target_x = properties["target_x_percent"].value<int>();
                    const auto gait = properties["gait"].value<std::string>();
                    const auto arrive_action = properties["arrive_action"].value<std::string>();
                    std::string err;
                    if (!display_->LocomoteToPercent(target_x, gait.c_str(),
                                                     arrive_action.c_str(), &err)) {
                        return std::unexpected(err.empty() ? "Failed to locomote avatar" : err);
                    }
                    return std::string("{\"ok\":true,\"target_x_percent\":") +
                           std::to_string(target_x) + ",\"gait\":\"" + gait + "\"}";
                });

            mcp_server.AddTool(
                "self.avatar.set_mood",
                "Set a persistent background facial mood on the avatar during conversation without "
                "freezing body motion. mood: neutral, happy, shy, think, curious, proud, sad, angry, sleepy. "
                "intensity is 0..100; duration_ms is 0..60000 (0 keeps mood until changed).",
                PropertyList({
                    Property("mood", kPropertyTypeString).SetMaxLength(24),
                    Property("intensity", kPropertyTypeInteger, 75, 0, 100),
                    Property("duration_ms", kPropertyTypeInteger, 12000, 0, 60000),
                }),
                [this](const PropertyList& properties) -> ToolResult {
                    const auto mood = properties["mood"].value<std::string>();
                    const int intensity = properties["intensity"].value<int>();
                    const int duration_ms = properties["duration_ms"].value<int>();
                    std::string err;
                    if (!display_->SetMood(mood.c_str(), intensity, duration_ms, &err)) {
                        return std::unexpected(err.empty() ? "Failed to set mood" : err);
                    }
                    return std::string("{\"ok\":true,\"mood\":\"") + mood +
                           "\",\"intensity\":" + std::to_string(intensity) +
                           ",\"duration_ms\":" + std::to_string(duration_ms) + "}";
                });
        }

        if (camera_ == nullptr) {
            return;
        }

        mcp_server.AddTool(
            "self.camera.set_flash", "Turn the CameraBoard flash on or off.",
            PropertyList({Property("enabled", kPropertyTypeBoolean)}),
            [this](const PropertyList& properties) -> ToolResult {
                const bool enabled = properties["enabled"].value<bool>();
                const esp_err_t err = gpio_set_level(CAMERA_FLASH_GPIO, enabled ? 0 : 1);
                if (err != ESP_OK) {
                    return std::unexpected("Failed to set CameraBoard flash: " +
                                           std::string(esp_err_to_name(err)));
                }
                return true;
            });
    }

    static esp_err_t IrisWifiSetRpc(const esp_iris_rpc_request_t* request, uint8_t* response,
                                    size_t response_capacity, size_t* response_size,
                                    void* /*user_ctx*/) {
        if (request == nullptr || request->payload == nullptr || request->payload_size == 0) {
            return ESP_ERR_INVALID_ARG;
        }
        cJSON* root = cJSON_ParseWithLength(reinterpret_cast<const char*>(request->payload),
                                            request->payload_size);
        if (root == nullptr) {
            return ESP_ERR_INVALID_ARG;
        }

        cJSON* ssid_item = cJSON_GetObjectItemCaseSensitive(root, "ssid");
        cJSON* password_item = cJSON_GetObjectItemCaseSensitive(root, "password");
        cJSON* restart_item = cJSON_GetObjectItemCaseSensitive(root, "restart");

        if (!cJSON_IsString(ssid_item) || ssid_item->valuestring == nullptr ||
            ssid_item->valuestring[0] == '\0' || std::strlen(ssid_item->valuestring) >= 33) {
            cJSON_Delete(root);
            return ESP_ERR_INVALID_ARG;
        }
        std::string ssid = ssid_item->valuestring;
        std::string password;
        if (password_item != nullptr) {
            if (!cJSON_IsString(password_item) || password_item->valuestring == nullptr ||
                std::strlen(password_item->valuestring) >= 65) {
                cJSON_Delete(root);
                return ESP_ERR_INVALID_ARG;
            }
            password = password_item->valuestring;
        }
        const bool should_restart = !cJSON_IsBool(restart_item) || cJSON_IsTrue(restart_item);
        cJSON_Delete(root);

        SsidManager::GetInstance().AddSsid(ssid, password);
        ESP_LOGI(TAG, "Iris Wi-Fi RPC saved SSID: %s", ssid.c_str());

        static constexpr char kOkResp[] = "{\"ok\":true}";
        if (response != nullptr && response_size != nullptr &&
            response_capacity >= sizeof(kOkResp) - 1) {
            std::memcpy(response, kOkResp, sizeof(kOkResp) - 1);
            *response_size = sizeof(kOkResp) - 1;
        }
        if (should_restart && esp_iris_is_started()) {
            esp_iris_schedule_restart(500);
        }
        return ESP_OK;
    }

    static esp_err_t IrisWifiClearRpc(const esp_iris_rpc_request_t* /*request*/, uint8_t* response,
                                      size_t response_capacity, size_t* response_size,
                                      void* /*user_ctx*/) {
        SsidManager::GetInstance().Clear();
        ESP_LOGI(TAG, "Iris Wi-Fi RPC cleared saved SSIDs");

        static constexpr char kOkResp[] = "{\"ok\":true}";
        if (response != nullptr && response_size != nullptr &&
            response_capacity >= sizeof(kOkResp) - 1) {
            std::memcpy(response, kOkResp, sizeof(kOkResp) - 1);
            *response_size = sizeof(kOkResp) - 1;
        }
        if (esp_iris_is_started()) {
            esp_iris_schedule_restart(500);
        }
        return ESP_OK;
    }

    static uint32_t HashSharedWifi(const char* ssid, const char* password) {
        uint32_t hash = 2166136261u;
        const auto mix = [&hash](const unsigned char ch) {
            hash ^= ch;
            hash *= 16777619u;
        };
        for (const char* p = ssid; *p != '\0'; ++p) {
            mix(static_cast<unsigned char>(*p));
        }
        mix(0u);
        for (const char* p = password; *p != '\0'; ++p) {
            mix(static_cast<unsigned char>(*p));
        }
        return hash == 0u ? 1u : hash;
    }

    void SyncSharedWifiFromMosaico() {
        char shared_ssid[33] = {};
        char shared_pw[65] = {};
        const esp_err_t ssid_err = mosaico_shared_get("wifi_ssid", shared_ssid, sizeof(shared_ssid));
        if (ssid_err == ESP_OK && shared_ssid[0] != '\0') {
            esp_err_t pw_err = mosaico_shared_get("wifi_password", shared_pw, sizeof(shared_pw));
            if (pw_err == ESP_ERR_NVS_NOT_FOUND) {
                shared_pw[0] = '\0';
                pw_err = ESP_OK;
            }
            const size_t ssid_len = std::strlen(shared_ssid);
            const size_t pw_len = std::strlen(shared_pw);
            const bool valid = (pw_err == ESP_OK) && (ssid_len > 0 && ssid_len <= 32) &&
                               (pw_len == 0 || (pw_len >= 8 && pw_len <= 64));
            if (valid) {
                const int32_t sig = static_cast<int32_t>(HashSharedWifi(shared_ssid, shared_pw));
                Settings settings("mosaico", true);
                const int32_t prev_sig = settings.GetInt("shared_wifi_sig", 0);
                auto& ssid_manager = SsidManager::GetInstance();
                const auto ssid_list = ssid_manager.GetSsidList();
                const bool empty_list = ssid_list.empty();
                const bool changed = (prev_sig != sig);
                const bool already_primary = !empty_list && ssid_list.front().ssid == shared_ssid &&
                                             ssid_list.front().password == shared_pw;
                if ((empty_list || changed) && !already_primary) {
                    ssid_manager.AddSsid(shared_ssid, shared_pw);
                    ESP_LOGI(TAG, "Imported shared Mosaico Wi-Fi SSID: %s", shared_ssid);
                }
                if (changed) {
                    settings.SetInt("shared_wifi_sig", sig);
                }
            } else if (pw_err != ESP_OK) {
                ESP_LOGW(TAG, "Failed to read shared Mosaico wifi_password: %s",
                         esp_err_to_name(pw_err));
            } else {
                ESP_LOGW(TAG, "Ignored invalid shared Mosaico Wi-Fi credentials");
            }
        } else if (ssid_err != ESP_OK && ssid_err != ESP_ERR_NVS_NOT_FOUND) {
            ESP_LOGW(TAG, "Failed to read shared Mosaico wifi_ssid: %s",
                     esp_err_to_name(ssid_err));
        }

        mbedtls_platform_zeroize(shared_pw, sizeof(shared_pw));
        mbedtls_platform_zeroize(shared_ssid, sizeof(shared_ssid));
    }

    void InitializeIrisWifiRpc() {
        static constexpr uint16_t kIrisWifiServiceId = 0x5749U;
        static constexpr uint16_t kIrisWifiSetMethodId = 1U;
        static constexpr uint16_t kIrisWifiClearMethodId = 2U;
        ESP_ERROR_CHECK_WITHOUT_ABORT(
            esp_iris_rpc_register(kIrisWifiServiceId, kIrisWifiSetMethodId, IrisWifiSetRpc, this));
        ESP_ERROR_CHECK_WITHOUT_ABORT(esp_iris_rpc_register(
            kIrisWifiServiceId, kIrisWifiClearMethodId, IrisWifiClearRpc, this));
    }

#if defined(MOTION_RIG_IRIS_VOICE_TEST) && MOTION_RIG_IRIS_VOICE_TEST
    static const char* DeviceStateToName(DeviceState st) {
        switch (st) {
            case kDeviceStateUnknown: return "unknown";
            case kDeviceStateStarting: return "starting";
            case kDeviceStateWifiConfiguring: return "wifi_configuring";
            case kDeviceStateIdle: return "idle";
            case kDeviceStateConnecting: return "connecting";
            case kDeviceStateListening: return "listening";
            case kDeviceStateSpeaking: return "speaking";
            case kDeviceStateNotifying: return "notifying";
            case kDeviceStateUpgrading: return "upgrading";
            case kDeviceStateActivating: return "activating";
            case kDeviceStateAudioTesting: return "audio_testing";
            case kDeviceStateFatalError: return "fatal_error";
            default: return "other";
        }
    }

    static esp_err_t IrisVoiceTestRpc(const esp_iris_rpc_request_t* request, uint8_t* response,
                                      size_t response_capacity, size_t* response_size,
                                      void* /*user_ctx*/) {
        if (request == nullptr || request->payload == nullptr || request->payload_size == 0) {
            return ESP_ERR_INVALID_ARG;
        }
        static std::mutex s_mcp_resp_mutex;
        static std::string s_last_mcp_resp;

        const uint8_t op = request->payload[0];
        auto write_text_resp = [&](const std::string& text) {
            if (response == nullptr || response_size == nullptr) {
                return;
            }
            const size_t n = std::min(text.size(), response_capacity);
            if (n > 0) {
                std::memcpy(response, text.data(), n);
            }
            *response_size = n;
        };
        auto write_framed_mcp = [&](uint32_t offset) {
            if (response == nullptr || response_size == nullptr || response_capacity < 4) {
                return;
            }
            std::lock_guard<std::mutex> lock(s_mcp_resp_mutex);
            const uint32_t total = static_cast<uint32_t>(s_last_mcp_resp.size());
            std::memcpy(response, &total, 4);
            size_t copy_len = 0;
            if (offset < total) {
                copy_len = std::min<size_t>(total - offset, response_capacity - 4);
                std::memcpy(response + 4, s_last_mcp_resp.data() + offset, copy_len);
            }
            *response_size = 4 + copy_len;
        };

        auto& app = Application::GetInstance();
        auto& audio = app.GetAudioService();

        if (op == 0x01) {  // AUDIO_PCM: [0x01][flags:u8][s16le...]
            if (request->payload_size < 2 || ((request->payload_size - 2) & 1U) != 0) {
                return ESP_ERR_INVALID_ARG;
            }
            const bool clear_first = (request->payload[1] & 0x01U) != 0;
            const size_t sample_count = (request->payload_size - 2) / sizeof(int16_t);
            const auto* pcm = reinterpret_cast<const int16_t*>(request->payload + 2);
            audio.InjectVirtualMicPcm(pcm, sample_count, clear_first);
            write_text_resp("{\"ok\":true,\"buffered\":" +
                            std::to_string(audio.GetVirtualMicBufferedSamples()) + "}");
            return ESP_OK;
        }
        if (op == 0x02) {  // AUDIO_CLEAR
            audio.ClearVirtualMicPcm();
            write_text_resp("{\"ok\":true}");
            return ESP_OK;
        }
        if (op == 0x03) {  // WAKE_INVOKE: [0x03][utf8 wake_word]
            std::string wake_word = "你好小智";
            if (request->payload_size > 1) {
                wake_word.assign(reinterpret_cast<const char*>(request->payload + 1),
                                 request->payload_size - 1);
            }
            app.WakeWordInvoke(wake_word);
            write_text_resp("{\"ok\":true}");
            return ESP_OK;
        }
        if (op == 0x04) {  // STATUS
            const auto& stats = audio.GetDebugStatistics();
            const std::string json =
                std::string("{\"state\":\"") + DeviceStateToName(app.GetDeviceState()) +
                "\",\"buffered\":" + std::to_string(audio.GetVirtualMicBufferedSamples()) +
                ",\"voice_detected\":" + (audio.IsVoiceDetected() ? "true" : "false") +
                ",\"input\":" + std::to_string(stats.input_count) +
                ",\"encode\":" + std::to_string(stats.encode_count) +
                ",\"decode\":" + std::to_string(stats.decode_count) +
                ",\"playback\":" + std::to_string(stats.playback_count) +
                ",\"free_sram\":" +
                std::to_string(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)) +
                ",\"free_psram\":" +
                std::to_string(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)) + "}";
            write_text_resp(json);
            return ESP_OK;
        }
        if (op == 0x05) {  // MCP_CALL: [0x05][json-rpc]
            if (request->payload_size < 2) {
                return ESP_ERR_INVALID_ARG;
            }
            std::string msg(reinterpret_cast<const char*>(request->payload + 1),
                            request->payload_size - 1);
            SemaphoreHandle_t sem = xSemaphoreCreateBinary();
            if (sem == nullptr) {
                return ESP_ERR_NO_MEM;
            }
            std::string reply;
            std::mutex reply_mutex;
            bool got_reply = false;
            McpServer::GetInstance().ParseMessage(msg, [&](const std::string& resp) {
                std::lock_guard<std::mutex> lock(reply_mutex);
                reply = resp;
                got_reply = true;
                xSemaphoreGive(sem);
            });
            xSemaphoreTake(sem, pdMS_TO_TICKS(3000));
            vSemaphoreDelete(sem);
            {
                std::lock_guard<std::mutex> lock(s_mcp_resp_mutex);
                std::lock_guard<std::mutex> rlock(reply_mutex);
                s_last_mcp_resp = got_reply ? reply : "{\"error\":\"mcp_timeout\"}";
            }
            write_framed_mcp(0);
            return ESP_OK;
        }
        if (op == 0x06) {  // MCP_READ: [0x06][offset:u32_le]
            if (request->payload_size < 5) {
                return ESP_ERR_INVALID_ARG;
            }
            uint32_t offset = 0;
            std::memcpy(&offset, request->payload + 1, 4);
            write_framed_mcp(offset);
            return ESP_OK;
        }
        return ESP_ERR_INVALID_ARG;
    }

    void InitializeIrisVoiceTestRpc() {
        static constexpr uint16_t kIrisVoiceTestServiceId = 0x5750U;
        static constexpr uint16_t kIrisVoiceTestMethodId = 1U;
        ESP_ERROR_CHECK_WITHOUT_ABORT(esp_iris_rpc_register(
            kIrisVoiceTestServiceId, kIrisVoiceTestMethodId, IrisVoiceTestRpc, this));
    }
#endif

public:
    EspMosaicoBoard() : ai_button_(AI_BUTTON_GPIO) {
        InitializePower();
        InitializeI2c();
        InitializeBattery();
        InitializeButtons();
        InitializeDisplay();
        InitializeTouch();
        InitializeCamera();
        InitializeTools();
        InitializeIrisWifiRpc();
#if defined(MOTION_RIG_IRIS_VOICE_TEST) && MOTION_RIG_IRIS_VOICE_TEST
        InitializeIrisVoiceTestRpc();
#endif
    }

    void StartNetwork() override {
        SyncSharedWifiFromMosaico();
        WifiBoard::StartNetwork();
    }

    AudioCodec* GetAudioCodec() override {
        static Es8311AudioCodec audio_codec(
            i2c_bus_, I2C_NUM_0, AUDIO_INPUT_SAMPLE_RATE, AUDIO_OUTPUT_SAMPLE_RATE,
            AUDIO_I2S_GPIO_MCLK, AUDIO_I2S_GPIO_BCLK, AUDIO_I2S_GPIO_WS, AUDIO_I2S_GPIO_DOUT,
            AUDIO_I2S_GPIO_DIN, AUDIO_CODEC_PA_PIN, AUDIO_CODEC_ES8311_ADDR);
        return &audio_codec;
    }

    Display* GetDisplay() override { return display_; }
    Backlight* GetBacklight() override { return backlight_; }
    Camera* GetCamera() override { return camera_; }

    bool GetBatteryLevel(int& level, bool& charging, bool& discharging) override {
        if (battery_ == nullptr) {
            level = 0;
            charging = false;
            discharging = false;
            return false;
        }
        const int16_t current_ma = bq27220_get_current(battery_);
        charging = current_ma > 0;
        discharging = current_ma < 0;
        level = bq27220_get_state_of_charge(battery_);
        return true;
    }

    Led* GetLed() override {
        if (!IsV1_0()) {
            return Board::GetLed();
        }
        static GpioLed led(STATUS_LED_V1_0_GPIO, true);
        return &led;
    }
};

DECLARE_BOARD(EspMosaicoBoard);
