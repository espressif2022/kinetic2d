#include "stage_vmd.h"
#include "dance_clock.h"
#include "stage_bank_count.h"
#include "demo.h"

#ifdef ESP_PLATFORM
#include <esp_timer.h>
#include "sdkconfig.h"
static inline int64_t stage_vmd_now_us(void) { return esp_timer_get_time(); }
#else
#include <time.h>
static inline int64_t stage_vmd_now_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000LL + ts.tv_nsec / 1000LL;
}
#endif
#include <math.h>

namespace {
DanceClock g_clock(true, 1);
unsigned g_track = 0;
unsigned g_generation = 1;
float g_beat_accum = 0.0f;
bool g_was_running = false;
bool g_manual = false;
float g_pause_s = 0;
unsigned g_entry_generation = 0;
int64_t g_start_us = 0;
}  // namespace

extern "C" void stage_vmd_init(uint32_t seed) {
    g_clock = DanceClock(true, seed ? seed : 1u, demo_bank_count());
#if !defined(ESP_PLATFORM) || defined(CONFIG_TIANYI_STAGE_CORRECTIONS)
    g_clock.enable_stage_cuts();
#endif
    g_manual = false;
    g_track = seed % demo_bank_count();
    g_generation = 1u;
    g_beat_accum = 0.0f;
    g_was_running = false;
    g_pause_s = 0;
    g_entry_generation = 0;
    g_start_us = stage_vmd_now_us();
    demo_set_overlay_bg(true);
}

extern "C" void stage_vmd_next_bank(void) {
    g_manual = true;
    g_track = (g_track + 1u) % demo_bank_count();
    ++g_generation;
}

extern "C" unsigned stage_vmd_bank_index(void) {
    return g_track;
}

extern "C" void stage_vmd_reset_motion(void) {
    demo_reset_motion();
}

extern "C" float stage_vmd_step(bool running, float period_blocks, float beat_target,
                                float energy, float vocal, float vocal_round,
                                float vocal_wide, float yaw_deg, bool pat,
                                float dt_s, uint16_t *frame) {
    const int64_t now_us = stage_vmd_now_us();
    const float safe_period = period_blocks > 22.0f ? period_blocks : 50.0f;
    const float bpm = 6000.0f / safe_period;

    if (running) {
        if (!g_was_running) {
            ++g_generation;
            // A settled idle pose already fades into the dance in demo_step.
            // Avoid mixing a second, stale dance into the first beat.
            g_entry_generation = g_pause_s >= .8f ? g_generation : 0;
            g_beat_accum = beat_target >= 0.0f ? beat_target : 0.0f;
        } else {
            const float step_beats = dt_s * (100.0f / safe_period);
            if (beat_target >= 0.0f) {
                const float err = beat_target - g_beat_accum;
                if (err > 4.0f) {
                    g_beat_accum += fminf(err * 0.35f, step_beats * 2.5f + 0.25f);
                } else if (err >= 0.0f) {
                    g_beat_accum += step_beats + fminf(err * 0.22f, 0.12f);
                } else if (err > -2.0f) {
                    g_beat_accum += step_beats * 0.72f;
                } else {
                    g_beat_accum += step_beats;
                }
            } else {
                g_beat_accum += step_beats;
            }
        }
    }
    g_pause_s = running ? 0.f : fminf(1.f, g_pause_s + fminf(dt_s, .06f));
    g_was_running = running;

    const MusicTime mt{g_track, g_generation, g_beat_accum, energy, bpm, g_manual};
    if (running) g_manual = false;
    const uint32_t elapsed_ms = (uint32_t)((now_us - g_start_us) / 1000LL);
    const DanceFrame pose = g_clock.update(mt, elapsed_ms);

    if (running) g_track = pose.ms / 20000u;
    const float yaw_rad = yaw_deg * (3.14159265f / 180.0f);
    demo_controls(running, g_beat_accum, vocal, yaw_rad, pat);
    demo_vowels(vocal_round, vocal_wide);
#if !defined(ESP_PLATFORM) || defined(CONFIG_TIANYI_STAGE_CORRECTIONS)
    demo_stage_corrections(pose.bridge,pose.bridge_ms);
#endif
    if (pose.mix >= 1.f) g_entry_generation = 0;
    const float mix = g_entry_generation == g_generation ? 1.f : pose.mix;
    if (!demo_step(frame, pose.ms, pose.from, mix, dt_s)) return NAN;
    return demo_actor_x();
}
