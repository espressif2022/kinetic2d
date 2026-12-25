#ifndef TIANYI_STAGE_DANCE_H
#define TIANYI_STAGE_DANCE_H

#include <stdbool.h>
#include <stdint.h>

#include "stage_ems1.h"

typedef struct {
    bool active;
    uint32_t beat_index;
    float beat_phase;
    float period_blocks;
    float level;
    float vocal_level;
    float vocal_round;
    float vocal_wide;
    float confidence;
} stage_dance_input_t;

typedef struct {
    bool idle;
    bool manual_special;
    bool preview;
    const char *action;
    const char *requested;
    const char *response;
    unsigned scene;
    unsigned mic;
    unsigned requested_mic;
    unsigned last_cue;
    unsigned repeats;
    uint32_t last_beat_index;
    uint32_t phrase_beats;
    uint32_t phrase_target_beats;
    float silence_sec;
    float beat_pulse;
    float beat_env;
    float smooth_warp;
    float smooth_level;
    float phrase_level;
    bool energetic;
    uint8_t sequence_step;
    float smooth_vocal;
    float smooth_mouth_round;
    float smooth_mouth_wide;
    uint32_t rng;
    uint8_t phrases_since_special;
    uint8_t special_cooldown;
    int8_t last_special_idx;
} stage_dance_t;

typedef enum {
    STAGE_WAVE = 1, STAGE_HEART, STAGE_WALK, STAGE_TOSS, STAGE_JUMP,
    STAGE_TURN, STAGE_LISTEN, STAGE_BOW
} stage_cue_t;

void stage_dance_request(stage_dance_t *sync, stage_cue_t cue);
void stage_dance_init(stage_dance_t *sync, uint32_t seed);
void stage_dance_trigger_special(stage_dance_t *sync, stage_ems1_t *rig);
float stage_dance_step(stage_dance_t *sync, stage_ems1_t *rig,
                       const stage_dance_input_t *in, float dt);

#endif /* TIANYI_STAGE_DANCE_H */
