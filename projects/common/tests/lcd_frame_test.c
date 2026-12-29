#include "../lcd_frame_present.h"
#include <assert.h>

struct test_panel {
    unsigned calls;
    int status;
    const void *last_buffer;
};

int xSemaphoreTake(SemaphoreHandle_t done, TickType_t ticks) {
    (void)ticks;
    if (!*done) return 0;
    --*done;
    return pdTRUE;
}

int esp_lcd_panel_draw_bitmap(esp_lcd_panel_handle_t panel, int x0, int y0,
                              int x1, int y1, const void *pixels) {
    assert(x0 == 0 && y0 == 0 && x1 == 4 && y1 == 3);
    ++panel->calls;
    panel->last_buffer = pixels;
    return panel->status;
}

int main(void) {
    lcd_frame_present_t state = {0};
    struct test_panel panel = {0};
    uint16_t a[12] = {0}, b[12] = {0};
    unsigned completions = 0;

    assert(lcd_frame_wait(&state, &completions, 1));
    assert(!lcd_frame_submit(&state, &panel, a, 4, 3, false, true));
    assert(!lcd_frame_submit(&state, &panel, a, 4, 3, true, false));
    assert(panel.calls == 0);

    assert(lcd_frame_submit(&state, &panel, a, 4, 3, true, true));
    assert(state.in_flight && state.submitted == 1 && state.completed == 0);
    assert(!lcd_frame_wait(&state, &completions, 1));
    assert(!lcd_frame_submit(&state, &panel, b, 4, 3, true, true));
    assert(panel.calls == 1 && panel.last_buffer == a && state.dma_timeouts == 1);

    // Late completion releases exactly one buffer. A driver error acquires none.
    completions = 1;
    assert(lcd_frame_wait(&state, &completions, 1));
    assert(state.completed == 1 && !state.in_flight && completions == 0);
    panel.status = -1;
    assert(!lcd_frame_submit(&state, &panel, b, 4, 3, true, true));
    assert(state.submit_errors == 1 && state.submitted == 1 && !state.in_flight);

    panel.status = ESP_OK;
    assert(lcd_frame_submit(&state, &panel, b, 4, 3, true, true));
    completions = 1;
    assert(lcd_frame_wait(&state, &completions, 1));
    assert(lcd_frame_wait(&state, &completions, 1));
    assert(state.completed == 2 && state.submitted_bytes == 2 * sizeof(a));
    assert(state.skipped == 3 && state.screen_off_frames == 1);
}
