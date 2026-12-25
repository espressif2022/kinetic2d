#ifndef TIANYI_STAGE_FX_H
#define TIANYI_STAGE_FX_H

#include <stdbool.h>
#include <stdint.h>

#include "stage_ems1.h"

#ifdef __cplusplus
extern "C" {
#endif

#define STAGE_CENTER_X     240.0f
#define STAGE_CENTER_Y     268.0f
#define STAGE_SOLE_OFFSET  140.0f

typedef struct {
    float spotlight_s;
    float bt_level;
    float actor_x;
    float beat;
} stage_fx_state_t;

void stage_fx_theme(uint16_t *dst, const uint16_t *src, unsigned theme);
void stage_fx_draw_backdrop(uint16_t *frame, const uint16_t *bg, float time,
                            const stage_fx_state_t *fx);
void stage_fx_draw_shadow(uint16_t *frame, const stage_ems1_t *rig,
                          float x, float sole_y, bool planted);
void stage_fx_draw_live_star(uint16_t *frame, const stage_ems1_t *rig);
void stage_fx_draw_pat_sparkles(uint16_t *frame, int cx, int cy, float elapsed);
void stage_fx_draw_foreground(uint16_t *frame, float time, float actor_x, float actor_y,
                              const stage_fx_state_t *fx);

#ifdef __cplusplus
}
#endif

#endif /* TIANYI_STAGE_FX_H */
