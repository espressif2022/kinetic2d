#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
bool demo_init(const void *data, size_t size, const uint8_t *motion, size_t bytes);
// Attach once after EMS1 or canonical RIG2 init. Select on the render thread between frames.
bool demo_attach_role(const void *data, size_t size);
bool demo_select_role(bool alternate);
bool demo_draw(uint16_t *frame, uint32_t ms);
bool demo_blend(uint16_t *frame, uint32_t ms, uint32_t from, float mix);
bool demo_step(uint16_t *frame,uint32_t ms,uint32_t from,float mix,float dt);
// Before demo_init: skip experimental cylindrical atlases on the fixed 2.5D stage.
void demo_stage_art_only(void);
void demo_stage_corrections(unsigned bridge, unsigned elapsed_ms);
void demo_controls(bool running, float beat, float vocal, float yaw, bool pat);
// Call after demo_controls for each frame, with the current song playhead.
bool demo_singing_at(const void *track, size_t bytes, uint32_t audio_ms);
// Frame a point on the vertical axis of the 480px stage. (1, 240) restores the full shot.
bool demo_camera(float zoom, float focus_y);
void demo_background(const uint16_t *pixels);
unsigned demo_bank_count(void);
bool demo_extra(const uint8_t *data, size_t bytes);
// The aligned atlas remains caller-owned. NULL restores the original hands.
bool demo_hand_atlas(const void *data, size_t bytes);
// Anatomical right=0, left=1. Thumb to little finger, 0=open, 1=curled. NULL releases.
bool demo_hand_input(unsigned side, const float *curls);
bool demo_fingers(const uint8_t *data,size_t bytes);
bool demo_idle_clips(const uint8_t *data, size_t bytes);
void demo_reset_motion(void);
void demo_look(float x, float y);
void demo_vowels(float round, float wide);
void demo_set_param3d(bool enable);
bool demo_get_param3d(void);
void demo_set_overlay_bg(bool enable);
float demo_actor_x(void);
#ifdef __cplusplus
}
#endif
