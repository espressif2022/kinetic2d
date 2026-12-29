#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void stage_vmd_init(uint32_t seed);
void stage_vmd_next_bank(void);
unsigned stage_vmd_bank_index(void);
void stage_vmd_reset_motion(void);
// Returns the actor position on success, NaN when the frame could not be drawn.
float stage_vmd_step(bool running, float period_blocks, float beat_target,
                     float energy, float vocal, float vocal_round,
                     float vocal_wide, float yaw_deg, bool pat,
                     float dt_s, uint16_t *frame);

#ifdef __cplusplus
}
#endif
