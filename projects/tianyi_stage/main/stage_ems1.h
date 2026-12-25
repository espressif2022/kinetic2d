#ifndef TIANYI_STAGE_EMS1_H
#define TIANYI_STAGE_EMS1_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct stage_ems1 stage_ems1_t;

typedef struct {
    int16_t clip_idx;
    uint32_t position_ms;
    uint32_t duration_ms;
    uint32_t completed_loops;
    bool loop;
    bool finished;
} stage_playback_t;

stage_ems1_t *stage_ems1_open(const void *data, size_t size);
bool stage_ems1_next_skin(stage_ems1_t *stage, float angle);
void stage_ems1_close(stage_ems1_t *stage);

bool stage_ems1_set_action(stage_ems1_t *stage, const char *action_id, uint32_t fade_ms);
bool stage_ems1_mic_style(stage_ems1_t *stage, unsigned style);
void stage_ems1_set_mic(stage_ems1_t *stage, bool visible);
void stage_ems1_override_channel(stage_ems1_t *stage, const char *channel, float value, float weight);
void stage_ems1_clear_overrides(stage_ems1_t *stage);
float stage_ems1_channel_value(const stage_ems1_t *stage, const char *channel);
bool stage_ems1_get_playback(const stage_ems1_t *stage, stage_playback_t *out);
bool stage_ems1_part_center(const stage_ems1_t *stage, const char *part, float *x, float *y);
float stage_ems1_scale(const stage_ems1_t *stage);
void stage_ems1_camera(stage_ems1_t *stage, bool automatic, float dt);

void stage_ems1_set_cruise_beats(stage_ems1_t *stage, unsigned beats);
bool stage_ems1_step(stage_ems1_t *stage, float dt_s);
bool stage_ems1_render(stage_ems1_t *stage, uint16_t *fb, int width, int height,
                       float x, float y);

bool stage_ems1_render_yaw(stage_ems1_t *stage, uint16_t *fb, int width, int height,
                           float x, float y, float stage_yaw, bool manual);

#endif /* TIANYI_STAGE_EMS1_H */
