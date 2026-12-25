#include "portrait.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

extern const uint8_t start[] asm("_binary_avatar_start");
extern const uint8_t end[] asm("_binary_avatar_end");

// Replace this probe with a blocking LCD transfer. Wait for DMA before reusing pixels.
static void present_rgb565(const uint16_t *pixels, unsigned frame)
{
    if (frame % 30 != 0) return;
    uint32_t hash = 2166136261u;
    for (size_t i = 0; i < PIXELS; i += 13) hash = (hash ^ pixels[i]) * 16777619u;
    ESP_LOGI("portrait", "frame=%u sample=%08lx", frame, (unsigned long)hash);
}

void app_main(void)
{
    uint16_t *pixels = heap_caps_malloc(PIXELS * sizeof(*pixels), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!pixels) {
        ESP_LOGE("portrait", "Need 450 KiB of contiguous PSRAM for RGB565");
        return;
    }
    ESP_ERROR_CHECK(portrait_open(start, (uintptr_t)end - (uintptr_t)start));
    int64_t last = esp_timer_get_time();
    for (unsigned frame = 0; ; ++frame) {
        int64_t now = esp_timer_get_time();
        float dt = frame ? (now - last) * 1e-6f : 0.001f;
        last = now;
        float phase = (now % 400000) / 200000.0f;
        float level = phase < 1 ? phase : 2 - phase;
        ESP_ERROR_CHECK(portrait_draw(pixels, dt, level));
        present_rgb565(pixels, frame);
        vTaskDelay(1);
    }
}
