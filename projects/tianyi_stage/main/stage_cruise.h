#pragma once

#include <math.h>
#include <stdint.h>

/* Authored turn and walking boundaries in build_side_stage_cruise(). */
#define STAGE_CRUISE_ID "idol_side_stage_cruise"
#define CRUISE_DURATION_MS 5200u

typedef struct {
    float start, end;
    float origin, distance;
} cruise_pass_t;

static const cruise_pass_t cruise_passes[] = {
    {440, 1740, 0, 52}, {2360, 3400, 52, -52},
};

/* Convert between clip time and musical time. At eight beats each step
 * takes half a beat. Longer phrases have one step per beat. */
static inline float cruise_map(float value, unsigned beats, int to_clip) {
    const float pass_beats = beats * 0.25f;
    const float first = beats == 8 ? 0.5f : 1.0f;
    const float second = beats == 8 ? 3.5f : 2 * pass_beats - 1;
    const float grid[] = {0, first, first + pass_beats, second, second + pass_beats, beats};
    const float clip[] = {0, cruise_passes[0].start, cruise_passes[0].end,
                          cruise_passes[1].start, cruise_passes[1].end, CRUISE_DURATION_MS};
    const float *from = to_clip ? grid : clip;
    const float *to = to_clip ? clip : grid;
    for (int i = 1; i < 6; ++i) {
        if (value <= from[i]) {
            float u = (value - from[i-1]) / (from[i] - from[i-1]);
            return to[i-1] + u * (to[i] - to[i-1]);
        }
    }
    return to[5];
}
