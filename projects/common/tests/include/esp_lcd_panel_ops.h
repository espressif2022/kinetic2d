#pragma once
typedef struct test_panel *esp_lcd_panel_handle_t;
#define ESP_OK 0
int esp_lcd_panel_draw_bitmap(esp_lcd_panel_handle_t panel, int x0, int y0,
                              int x1, int y1, const void *pixels);
