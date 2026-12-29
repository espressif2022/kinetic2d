#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <esp_lcd_panel_ops.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

// Render-task state. The LCD completion ISR only gives the semaphore. With
// one transfer outstanding, the other ping-pong buffer is safe to render.
typedef struct {
    bool in_flight;
    uint32_t rendered, submitted, completed, skipped, screen_off_frames;
    uint32_t lock_timeouts, render_errors, sync_errors, dma_timeouts, submit_errors;
    uint64_t submitted_bytes, render_us, dma_wait_us;
} lcd_frame_present_t;

static inline bool lcd_frame_wait(lcd_frame_present_t *p, SemaphoreHandle_t done, TickType_t timeout) {
    if (!p->in_flight) return true;
    if (xSemaphoreTake(done, timeout) != pdTRUE) {
        ++p->dma_timeouts;
        return false;
    }
    p->in_flight = false;
    ++p->completed;
    return true;
}

static inline bool lcd_frame_submit(lcd_frame_present_t *p, esp_lcd_panel_handle_t panel,
                                    const uint16_t *pixels, int width, int height,
                                    bool frame_ready, bool screen_on) {
    if (!screen_on && frame_ready && !p->in_flight) {
        ++p->screen_off_frames;
        return false;
    }
    if (!frame_ready || p->in_flight || !screen_on) {
        ++p->skipped;
        return false;
    }
    if (esp_lcd_panel_draw_bitmap(panel, 0, 0, width, height, pixels) != ESP_OK) {
        ++p->submit_errors;
        ++p->skipped;
        return false;
    }
    p->in_flight = true;
    ++p->submitted;
    p->submitted_bytes += (uint64_t)width * height * sizeof(*pixels);
    return true;
}
