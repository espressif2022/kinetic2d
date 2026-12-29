#pragma once

#include "stage_rhythm.h"

/* Steady-tempo autocorrelation pulse tracker for continuous digital BT music. */
#define BT_PULSE_LEN 512u
typedef struct {
    float env[BT_PULSE_LEN];
    uint32_t count;
    float prev_env;
    float fast_period;
    float conf;
    float candidate;
    unsigned confirmations;
} bt_pulse_t;

static inline void update_bt_pulse(bt_pulse_t *p, stage_rhythm_t *r) {
    const float cur = r->envelope;
    const float diff = cur > p->prev_env ? (cur - p->prev_env) : 0.0f;
    p->prev_env = cur;
    p->env[p->count & (BT_PULSE_LEN - 1u)] = diff;
    ++p->count;

    if (p->count >= 250u && (p->count % 25u) == 0u) {
        float best_score = 0.0f;
        float best_lag = 50.0f;
        float energy = 0.0f;
        const unsigned win = 240u;
        for (unsigned i = 0; i < win; ++i) {
            const float x = p->env[(p->count - 1u - i) & (BT_PULSE_LEN - 1u)];
            energy += x * x;
        }
        if (energy > 1e-4f) {
            for (unsigned lag = 37u; lag <= 75u; ++lag) {
                float dot = 0.0f;
                for (unsigned i = 0; i < win - lag; ++i) {
                    const float a = p->env[(p->count - 1u - i) & (BT_PULSE_LEN - 1u)];
                    const float b = p->env[(p->count - 1u - i - lag) & (BT_PULSE_LEN - 1u)];
                    dot += a * b;
                }
                float norm = dot / energy;
                /* A two-beat lag can win when the true period is fractional. */
                if (lag >= 74u && r->period_blocks < 40.0f && r->confidence > 0.2f) norm *= 0.5f;
                if (norm > best_score) {
                    best_score = norm;
                    best_lag = (float)lag;
                }
            }
        }
        /* Require consecutive windows before abandoning an established tempo.
         * Ignore isolated fills and half-time accents. */
        if (best_score > 0.14f) {
            if (fabsf(p->candidate - best_lag) > 2.0f) {
                p->candidate = best_lag;
                p->confirmations = 0;
            }
            p->candidate += .35f * (best_lag - p->candidate);
            if (p->confirmations < 6) ++p->confirmations;
            if (p->confirmations >= (p->fast_period ? 6u : 3u)) {
                if (!p->fast_period || fabsf(p->candidate - p->fast_period) > 4) {
                    if (p->fast_period) {
                        r->confidence = 0;
                        r->last_onset = 0;
                    }
                    p->fast_period = p->candidate;
                } else {
                    p->fast_period += .15f * (p->candidate - p->fast_period);
                }
                p->conf = stage_rhythm_clampf((best_score - .10f) * 3, .25f, 1);
            }
        } else {
            p->confirmations = 0;
            p->conf *= .75f;
        }
    }

    /* Only the onset PLL advances phase. A reliable periodic pulse bounds
     * corrections from syncopated onsets without creating extra ticks. */
    r->pulse_period = p->conf >= .22f ? stage_rhythm_clampf(p->fast_period, 37.5f, 75.f) : 0;
    if (r->pulse_period) {
        float target = r->pulse_period;
        if (fabsf(target - r->period_blocks) > 2.f) {
            r->period_blocks += .08f * (target - r->period_blocks);
        } else if (r->confidence < .4f) {
            r->period_blocks += .03f * (target - r->period_blocks);
        }
        r->period = (unsigned)(r->period_blocks + .5f);
    }
}
