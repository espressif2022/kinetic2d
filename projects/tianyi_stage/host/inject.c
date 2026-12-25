#include "stage_dance.h"
#include "stage_cruise.h"
#include "stage_fx.h"
#include "stage_pulse.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Stereo 48 kHz, 10 ms blocks. Kick on each beat over a continuous tone. */
static void synth(int16_t *pcm, int bpm, int block, float gain) {
    for (int j = 0; j < 480; j++) {
        double t = (block * 480 + j) / 48000.0;
        double age = fmod(t * bpm / 60, 1.0) * 60 / bpm;
        double kick = 17500 * exp(-age * 32) * sin(377 * age);
        double bed = 900 * sin(1382.3 * t);
        pcm[2*j] = pcm[2*j+1] = (int16_t)((kick + bed) * gain);
    }
}

/* 100 BPM with syncopated accents, off-beat hats and a two-beat break. */
static void syncopation(void) {
    stage_rhythm_t r;
    stage_rhythm_init(&r);
    bt_pulse_t pulse = {0};
    int16_t pcm[960];
    float worst = 0, jump = 0;
    int ticks = 0;
    for (int i = 0; i < 4800; ++i) {
        synth(pcm, 100, i, i >= 2400 && i < 2520 ? 0 : .62f);
        if (i > 600) {
            for (int j = 0; j < 480; ++j) {
                double t = i * .01 + j / 48000.;
                double hat = fmod(t + .3, .6);
                double accent = fmod(t + .15, 1.2);
                double fill = fmod(t + .24, 1.6);
                double mix = 8500 * sin(18000*t) * exp(-hat*65)
                           + 6500 * sin(2490*t) * exp(-accent*27)
                           + 6000 * sin(650*t) * exp(-fill*19);
                pcm[2*j] = pcm[2*j+1] = (int16_t)(pcm[2*j] + mix);
            }
        }
        uint32_t before = r.beat_index;
        float prev = 6000.f / r.period_blocks;
        stage_rhythm_update(&r, pcm, 480, i);
        update_bt_pulse(&pulse, &r);
        if (i >= 600) {
            float bpm = 6000.f / r.period_blocks;
            worst = fmaxf(worst, fabsf(bpm - 100));
            jump = fmaxf(jump, fabsf(bpm - prev));
            ticks += r.beat_index - before;
        }
    }
    printf("syncopation ticks=%d/70 max_error=%.2f BPM max_jump=%.2f BPM\n", ticks, worst, jump);
    assert(ticks == 70 && worst < 2.f && jump < 1.f);
}

static void change_tempo(void) {
    stage_rhythm_t r;
    stage_rhythm_init(&r);
    bt_pulse_t pulse = {0};
    int16_t pcm[960];
    const int tempos[] = {100, 145, 90};
    int block = 0;
    for (int k = 0; k < 3; ++k) {
        int bpm = tempos[k];
        double period = 6000.0 / bpm;
        int ticks = 0;
        float error = 0;
        for (int i = 0; i < round(32 * period); ++i, ++block) {
            synth(pcm, bpm, i, 1);
            uint32_t before = r.beat_index;
            stage_rhythm_update(&r, pcm, 480, block);
            update_bt_pulse(&pulse, &r);
            assert(r.beat_index - before <= 1u);
            if (i >= 15.5 * period && i < 31.5 * period && r.beat_index != before) {
                ++ticks;
                error += fabs(i - round(i / period) * period) * 10;
            }
        }
        printf("tempo change %d BPM ticks=%d/16 offset=%.1fms\n", bpm, ticks, error / ticks);
        assert(ticks == 16 && error / ticks < 30);
    }
}

static void run(stage_ems1_t *rig, int bpm) {
    stage_rhythm_t r;
    stage_rhythm_init(&r);
    bt_pulse_t pulse = {0};
    stage_dance_t dance;
    stage_dance_init(&dance, 123);
    int16_t pcm[960];
    int ticks = 0, switches = 0, early = 0;
    float error = 0, max_switch_ms = 0;
    bool chorus = false;
    const double period = 6000.0 / bpm;
    const char *prev = NULL;
    for (int i = 0; i < 96 * period + 300; i++) {
        double beat = i / period;
        synth(pcm, bpm, i, beat >= 96 ? 0 : beat < 32 ? 0.12f : 1.0f);
        uint32_t before = r.beat_index;
        stage_rhythm_update(&r, pcm, 480, i);
        update_bt_pulse(&pulse, &r);
        assert(r.beat_index - before <= 1u);
        if (beat >= 15.5 && beat < 95.5 && r.beat_index != before) {
            ticks++;
            error += fabs(beat - round(beat)) * period * 10;
        }
        if (i % 4) continue;
        stage_dance_input_t in = {
            .active = true, .level = r.level / 255.f, .beat_index = r.beat_index,
            .beat_phase = r.beat_phase, .confidence = r.confidence,
            .period_blocks = r.period_blocks, .vocal_level = r.vocal_level / 255.f,
        };
        uint32_t count = dance.phrase_beats, target = dance.phrase_target_beats;
        stage_playback_t old, current;
        assert(stage_ems1_get_playback(rig, &old));
        float dt = stage_dance_step(&dance, rig, &in, .04f);
        if (dance.action && dance.action != prev) {
            if (prev && beat < 96) {
                switches++;
                assert(stage_ems1_get_playback(rig, &current));
                assert(current.clip_idx != old.clip_idx);
                float offset = fabs(beat - 4 * round(beat / 4)) * period * 10;
                max_switch_ms = fmaxf(max_switch_ms, offset);
                if (dance.energetic) {
                    assert(beat >= 32);
                    chorus = true;
                }
                assert(strcmp(dance.action, "idol_curtain_bow") != 0);
                if (count + 1 < target) early++;
            }
            if (getenv("TRACE")) printf("%.2f %s %u %.2f\n", beat, dance.action, dance.phrase_target_beats, in.level);
        }
        prev = dance.action;
        assert(stage_ems1_step(rig, dt));
    }
    printf("%d BPM ticks=%d/80 mean_offset=%.1fms switches=%d early=%d idle=%d max_switch=%.1fms\n",
           bpm, ticks, error / ticks, switches, early, dance.idle, max_switch_ms);
    assert(ticks == 80 && error / ticks < 25);
    assert(switches >= 6 && !early && chorus && dance.idle);
    assert(max_switch_ms < 100);
}
static void pause_and_resume(stage_ems1_t *rig) {
    stage_rhythm_t r;
    stage_rhythm_init(&r);
    bt_pulse_t pulse = {0};
    stage_dance_t dance;
    stage_dance_init(&dance, 42);
    int16_t pcm[960];
    for (int i = 0; i < 1600; ++i) {
        bool silent = (i >= 200 && i < 240) || (i >= 600 && i < 1000);
        synth(pcm, i < 1000 ? 120 : 100, i < 1000 ? i : i - 1000, silent ? 0 : 1);
        stage_rhythm_update(&r, pcm, 480, i);
        update_bt_pulse(&pulse, &r);
        if (i % 4) continue;
        stage_dance_input_t in = {
            .active = true, .level = r.level / 255.f, .beat_index = r.beat_index,
            .beat_phase = r.beat_phase, .confidence = r.confidence,
            .period_blocks = r.period_blocks,
        };
        assert(stage_ems1_step(rig, stage_dance_step(&dance, rig, &in, .04f)));
        if (i >= 40 && i < 600) assert(!dance.idle);
        if (i == 900) assert(dance.idle);
        if (i == 1040) assert(dance.action && !strcmp(dance.action, "idol_mic_sing"));
    }
    assert(fabsf(r.period_blocks - 60) < 2);
    stage_dance_trigger_special(&dance, rig);
    assert(dance.manual_special);
    stage_dance_input_t stopped = {0};
    for (int i = 0; i < 250; ++i) {
        assert(stage_ems1_step(rig, stage_dance_step(&dance, rig, &stopped, .04f)));
        if (i < 25) assert(!dance.idle);
    }
    assert(dance.idle);
    puts("short gap, silence, restart and manual special passed");
}

/* Drive the production player and inspect committed shoe meshes, not IK inputs. */
static void cruise(stage_ems1_t *rig, int bpm, unsigned beats, int frame_ms) {
    static uint16_t fb[480 * 480];
    stage_dance_t dance;
    stage_dance_init(&dance, 123);
    dance.idle = false;
    dance.action = STAGE_CRUISE_ID;
    dance.phrase_target_beats = beats;
    assert(stage_ems1_set_action(rig, dance.action, 0));
    const int steps = beats == 12 ? 3 : 4;
    float max_dx = 0, max_dy = 0, max_delay = 0;
    int observed = 0, last = -1;
    unsigned lifted = 0;
    float x0 = 0, x1 = 0, y0 = 0, y1 = 0;
    for (int ms = 0; ms < 7000; ms += frame_ms) {
        const double clock = ms * bpm / 60000.0;
        stage_dance_input_t in = {
            .active = true, .level = .8f, .confidence = 1, .beat_index = (uint32_t)clock,
            .beat_phase = clock - floor(clock), .period_blocks = 6000.f / bpm,
        };
        const float dt = stage_dance_step(&dance, rig, &in, frame_ms * .001f);
        assert(dt >= 0 && stage_ems1_step(rig, dt));
        stage_playback_t pb;
        assert(stage_ems1_get_playback(rig, &pb));
        if (pb.completed_loops || pb.finished) break;
        assert(stage_ems1_render(rig, fb, 480, 480, 240, 268));
        for (int pass = 0; pass < 2; ++pass) {
            const cruise_pass_t path = cruise_passes[pass];
            if (pb.position_ms < path.start || pb.position_ms >= path.end) continue;
            int k = (int)(steps * (pb.position_ms - path.start) / (path.end - path.start));
            float x, y;
            assert(stage_ems1_part_center(rig, k % 2 ? "leg_r_shoe" : "leg_l_shoe", &x, &y));
            if (last != pass * steps + k) {
                last = pass * steps + k;
                ++observed;
                x0 = x1 = x;
                y0 = y1 = y;
                float expected = (beats == 8 ? (pass ? 3.5f : .5f) : (pass ? 5.f : 1.f))
                    + k * (beats == 8 ? .5f : 1.f);
                max_delay = fmaxf(max_delay, fabsf(ms + frame_ms - expected * 60000.f / bpm));
            }
            float swing_x, swing_y;
            assert(stage_ems1_part_center(rig, k % 2 ? "leg_l_shoe" : "leg_r_shoe", &swing_x, &swing_y));
            if (swing_y < y - 8) {
                lifted |= 1u << last;
                memset(fb, 0xff, sizeof(fb));
                stage_fx_draw_shadow(fb, rig, 240, 408, true);
                if (fabsf(swing_x - x) > 15) {
                    int foot = lroundf(x), air = lroundf(swing_x);
                    assert(foot >= 0 && foot < 480 && air >= 0 && air < 480);
                    assert(fb[408 * 480 + foot] < fb[408 * 480 + air]);
                }
            }
            x0 = fminf(x0, x); x1 = fmaxf(x1, x);
            y0 = fminf(y0, y); y1 = fmaxf(y1, y);
            max_dx = fmaxf(max_dx, x1 - x0);
            max_dy = fmaxf(max_dy, y1 - y0);
        }
    }
    printf("cruise %d BPM frame=%dms contacts=%d x=%.2fpx y=%.2fpx boundary=%.1fms\n",
           bpm, frame_ms, observed, max_dx, max_dy, max_delay);
    assert(lifted == (1u << (2 * steps)) - 1u);
    assert(observed == 2 * steps && max_dx < 2.5f && max_dy < 2.0f && max_delay < 45);
    assert(stage_ems1_set_action(rig, "idle", 0));
}

/* Re-render one singing pose through both projection limits. The mic and
 * gripping hand must travel together without advancing the clip. */
static void test_singing_turn(stage_ems1_t *rig) {
    static uint16_t front[480 * 480], fb[480 * 480];
    assert(stage_ems1_set_action(rig, "idol_mic_sing", 0));
    for (int i = 0; i < 55; ++i) assert(stage_ems1_step(rig, .02f));
    stage_playback_t before, after;
    assert(stage_ems1_get_playback(rig, &before));
    float grip_x = 0, grip_y = 0;
    const float angles[] = {0, 11.25f, 22.5f, 24, -11.25f, -22.5f, -24, 0};
    for (unsigned i = 0; i < sizeof(angles) / sizeof(angles[0]); ++i) {
        memset(fb, 0, sizeof(fb));
        assert(stage_ems1_render_yaw(rig, fb, 480, 480, 240, 240, angles[i], true));
        float mx, my, hx, hy;
        assert(stage_ems1_part_center(rig, "held_l", &mx, &my));
        assert(stage_ems1_part_center(rig, "arm_l_hand", &hx, &hy));
        if (!i) {
            grip_x = mx - hx;
            grip_y = my - hy;
            memcpy(front, fb, sizeof(fb));
        } else {
            assert(fabsf(mx - hx - grip_x) < .1f && fabsf(my - hy - grip_y) < .1f);
            assert((memcmp(front, fb, sizeof(fb)) != 0) == (angles[i] != 0));
        }
    }
    for (unsigned style = 1; style <= 3; ++style) {
        assert(stage_ems1_mic_style(rig, style % 3));
        memset(fb, 0, sizeof(fb));
        assert(stage_ems1_render_yaw(rig, fb, 480, 480, 240, 240, 0, true));
        assert((memcmp(front, fb, sizeof(fb)) != 0) == (style != 3));
    }
    assert(stage_ems1_get_playback(rig, &after));
    assert(before.clip_idx == after.clip_idx && before.position_ms == after.position_ms);
}

int main(int argc, char **argv) {
    assert(argc == 2);
    FILE *f = fopen(argv[1], "rb");
    assert(f);
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    rewind(f);
    void *data = malloc(n);
    assert(data && fread(data, 1, n, f) == (size_t)n);
    fclose(f);
    stage_ems1_t *rig = stage_ems1_open(data, n);
    assert(rig);
    syncopation();
    change_tempo();
    run(rig, 80);
    run(rig, 90);
    run(rig, 100);
    run(rig, 120);
    run(rig, 145);
    run(rig, 160);
    pause_and_resume(rig);
    for (int frame_ms = 20; frame_ms <= 40; frame_ms += 20) {
        cruise(rig, 80, 8, frame_ms);
        cruise(rig, 120, 8, frame_ms);
        cruise(rig, 145, 12, frame_ms);
        cruise(rig, 160, 12, frame_ms);
    }
    test_singing_turn(rig);
    stage_ems1_close(rig);
    free(data);
    return 0;
}
