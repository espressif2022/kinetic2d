/* SPDX-License-Identifier: Apache-2.0 */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "emote_motion/widget/em_motion_scene.h"
#ifdef __cplusplus
extern "C" {
#endif
#define EMOTE_MOTION_VERSION "0.1.0"
typedef struct em_canvas em_canvas_t;
/* Synchronous RGB565 target. The caller owns framebuffer and clock. No tasks,
 * LCD/touch drivers or automatic animation timers are started by this API.
 * Use one render owner; the immediate vector API also has one active target. */
em_canvas_t *em_canvas_create(unsigned width,unsigned height);
void em_canvas_destroy(em_canvas_t *canvas);
em_disp_t *em_canvas_display(em_canvas_t *canvas);
esp_err_t em_canvas_begin_frame(em_canvas_t *,uint16_t *pixels,size_t stride);
esp_err_t em_canvas_begin_vector_frame(em_canvas_t *,uint16_t *pixels,size_t stride);
esp_err_t em_canvas_draw_object(em_canvas_t *,em_obj_t *object);
void em_canvas_end_frame(em_canvas_t *);
esp_err_t em_canvas_render(em_canvas_t *,uint16_t *pixels,size_t stride);
void em_rgb565_fill(uint16_t *dest,uint16_t color,size_t pixels);
uint16_t em_rgb565_mix(uint16_t foreground,uint16_t background,uint8_t alpha);
int64_t em_clock_us(void);
#ifdef __cplusplus
}
#endif
