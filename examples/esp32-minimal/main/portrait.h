#pragma once
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

enum { SIDE = 480, PIXELS = SIDE * SIDE };

// One playback instance. Keep the EMS1 bytes alive until portrait_close().
esp_err_t portrait_open(const uint8_t *data, size_t size);
esp_err_t portrait_draw(uint16_t *pixels, float dt_seconds, float level);
void portrait_close(void);
