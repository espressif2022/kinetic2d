#include "stage_dance.h"
#include "stage_cruise.h"

#include <math.h>
#include <stddef.h>
#include <string.h>

/* Four phrases: lead vocal, movement, audience response, release. */
static const char *const kVerse[] = {
    "idol_mic_sing", "idol_twintail_sway", "idol_earpiece_listen", "idol_wave_sweep",
};
static const char *const kChorus[] = {
    "idol_chorus_cheer", "idol_encore_jump", "idol_mic_sing", "idol_heart_beam",
};

/* Signature showstoppers (mic toss, 180°/360° spin, side cruise, star jump):
 * triggered sparingly once every 4..6 regular phrases or on tap. */
static const char *const kSpecialMoves[] = {
    STAGE_CRUISE_ID,
    "idol_mic_toss_catch",
    "idol_back_180_reveal",
    "idol_chorus_star_jump",
    "idol_toss_360_catch",
    "idol_drop_kick_save",
};

static inline float clampf_val(float v, float lo, float hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

static uint32_t next_rand(stage_dance_t *sync) {
    uint32_t x = sync->rng ? sync->rng : 0x9e3779b9u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    sync->rng = x;
    return x;
}

static bool is_special_move(const char *action) {
    if (!action) return false;
    for (size_t i = 0; i < sizeof(kSpecialMoves) / sizeof(kSpecialMoves[0]); ++i) {
        if (strcmp(action, kSpecialMoves[i]) == 0) return true;
    }
    return false;
}

/* Prefer two bars. Fit short or long clips to whole bars at extreme tempi. */
static uint32_t target_beats_for_rig(const stage_ems1_t *rig, float period) {
    stage_playback_t pb;
    if (!stage_ems1_get_playback(rig, &pb) || !pb.duration_ms) return 8u;
    const float beats = pb.duration_ms / (10.0f * period);
    if (beats < 5.6f) return 4u;
    if (beats <= 10.4f) return 8u;
    return beats < 14.0f ? 12u : 16u;
}

static const char *pick_special_move(stage_dance_t *sync) {
    const size_t scount = sizeof(kSpecialMoves) / sizeof(kSpecialMoves[0]);
    size_t sidx = (size_t)(next_rand(sync) % (uint32_t)scount);
    if (scount > 1u && (int)sidx == (int)sync->last_special_idx) {
        sidx = (sidx + 1u + (size_t)(next_rand(sync) % (uint32_t)(scount - 1u))) % scount;
    }
    sync->last_special_idx = (int8_t)sidx;
    sync->phrases_since_special = 0u;
    sync->special_cooldown = (uint8_t)(4u + (next_rand(sync) % 3u));
    return kSpecialMoves[sidx];
}

/* A repeat gets a variation. Keep at most one user cue and one quieter
 * follow-up. New requests supersede the follow-up, never an airborne prop. */
void stage_dance_request(stage_dance_t *sync, stage_cue_t cue) {
    static const char *const replies[][3] = {
        {NULL, NULL, NULL},
        {"idol_wave_sweep", "idol_chorus_cheer", "idol_twintail_sway"},
        {"idol_heart_beam", "idol_earpiece_listen", "idol_wave_sweep"},
        {STAGE_CRUISE_ID, "idol_back_180_reveal", STAGE_CRUISE_ID},
        {"idol_mic_toss_catch", "idol_toss_360_catch", "idol_drop_kick_save"},
        {"idol_encore_jump", "idol_chorus_star_jump", "idol_chorus_cheer"},
        {"idol_back_180_reveal", "idol_toss_360_catch", "idol_chorus_star_jump"},
        {"idol_earpiece_listen", "idol_mic_sing", "idol_twintail_sway"},
        {"idol_curtain_bow", "idol_wave_sweep", "idol_heart_beam"},
    };
    if (!sync || cue < STAGE_WAVE || cue > STAGE_BOW) return;
    sync->repeats = sync->last_cue == (unsigned)cue ? (sync->repeats + 1) % 3 : 0;
    sync->last_cue = cue;
    const char *choice = replies[cue][sync->repeats];
    if (sync->action && !strcmp(choice, sync->action)) {
        sync->repeats = (sync->repeats + 1) % 3;
        choice = replies[cue][sync->repeats];
    }
    sync->requested = choice;
    sync->response = NULL;
}

static const char *pick_next_action(stage_dance_t *sync, float confidence) {
    if (sync->requested) {
        const char *choice = sync->requested;
        sync->requested = NULL;
        if (is_special_move(choice)) {
            sync->phrases_since_special = 0;
            sync->response = sync->scene == 1 ? "idol_chorus_cheer" : "idol_mic_sing";
        } else if (!strcmp(choice, "idol_earpiece_listen")) {
            sync->response = "idol_wave_sweep";
        }
        return choice;
    }
    if (sync->response) {
        const char *choice = sync->response;
        sync->response = NULL;
        return choice;
    }
    /* Energy hysteresis keeps a single accent from changing the whole routine. */
    const bool high = sync->phrase_level >= (sync->energetic ? 0.37f : 0.50f);
    if (high != sync->energetic) sync->sequence_step = 0;
    sync->energetic = high;
    const char *const *sequence = high ? kChorus : kVerse;
    if (high && confidence >= 0.35f && sync->phrases_since_special >= sync->special_cooldown) {
        sync->sequence_step = 0;
        return pick_special_move(sync);
    }
    /* Vary the middle of a phrase, leaving the opening and release intact. */
    if (sync->sequence_step % 4 == 1 && (next_rand(sync) & 1u)) {
        ++sync->sequence_step;
        const char *accent = high ? "idol_wave_sweep" : "idol_heart_beam";
        if (!sync->action || strcmp(accent, sync->action)) return accent;
    }
    const char *next = sequence[sync->sequence_step++ % 4u];
    if (sync->action && strcmp(next, sync->action) == 0) {
        next = sequence[sync->sequence_step++ % 4u];
    }
    if (sync->phrases_since_special < 250u) ++sync->phrases_since_special;
    return next;
}

/* Keep turns and the finale intact, but give each traverse a whole
 * number of beats. Correct drift gradually without ever rewinding. */
static float cruise_step(stage_ems1_t *rig, const stage_playback_t *pb, unsigned beats,
                         float period, float phase, float confidence, float dt) {
    stage_ems1_set_cruise_beats(rig, beats);
    const float now = cruise_map(pb->position_ms, beats, 0);
    const float drift = remainderf(phase - now, 1.0f);
    const float rate = 1.0f + confidence * clampf_val(drift, -0.12f, 0.12f);
    const float next = now + dt * 100.0f / period * rate;
    /* Allow the player to cross the loop boundary despite millisecond rounding. */
    const float end = cruise_map(next, beats, 1) + (next >= beats ? 1.0f : 0);
    return (end - pb->position_ms) * 0.001f;
}

static float compute_phase_warp(uint32_t position_ms, uint32_t duration_ms,
                                float beats_per_clip, float target_beat_phase,
                                float strength) {
    if (duration_ms == 0u || beats_per_clip <= 0.5f) return 1.0f;
    const float beat_ms = (float)duration_ms / beats_per_clip;
    if (beat_ms <= 1.0f) return 1.0f;
    const float clip_beats = (float)position_ms / beat_ms;
    const float clip_phase = clip_beats - floorf(clip_beats);
    float err = target_beat_phase - clip_phase;
    if (err > 0.5f) err -= 1.0f;
    if (err < -0.5f) err += 1.0f;
    return clampf_val(1.0f + err * strength, 0.88f, 1.12f);
}

static void apply_rhythm_and_lipsync(stage_ems1_t *rig, float beat_env, float energy,
                                     float vocal, float vocal_round, float vocal_wide) {
    const float p = clampf_val(beat_env, 0.0f, 1.0f);
    const float e = clampf_val(energy, 0.0f, 1.0f);
    const float drive = p * (0.45f + 0.55f * e);

    /* Drive smooth upper-body nod, twintail spring inertia, brow & stage blush on beats
     * without yanking `body_y` / `squash` (which caused straight-leg IK knee twitching). */
    stage_ems1_override_channel(rig, "head_y", 2.2f, 0.30f * drive);
    stage_ems1_override_channel(rig, "brow_raise", 0.22f, 0.24f * drive);
    stage_ems1_override_channel(rig, "blush", 0.62f, 0.25f * e);

    /* Full real-time takeover of mouth channels during BT playback. */
    const float v = clampf_val(vocal, 0.0f, 1.0f);
    if (v < 0.06f) {
        stage_ems1_override_channel(rig, "mouth_open", 0.0f, 1.0f);
        stage_ems1_override_channel(rig, "mouth_round", 0.0f, 1.0f);
        stage_ems1_override_channel(rig, "mouth_smile", 0.58f, 0.72f);
    } else {
        const float open_val = clampf_val(0.06f + 0.88f * v, 0.06f, 0.94f);
        const float round_gate = clampf_val((v - 0.08f) * (1.0f / 0.24f), 0.0f, 1.0f);
        const float round_val = clampf_val(vocal_round * round_gate, 0.0f, 0.88f);
        const float smile_val = clampf_val(0.40f + 0.54f * vocal_wide - 0.36f * round_val,
                                           0.06f, 0.96f);
        stage_ems1_override_channel(rig, "mouth_open", open_val, 1.0f);
        stage_ems1_override_channel(rig, "mouth_round", round_val, 1.0f);
        stage_ems1_override_channel(rig, "mouth_smile", smile_val, 0.90f);
    }
}

void stage_dance_init(stage_dance_t *sync, uint32_t seed) {
    memset(sync, 0, sizeof(*sync));
    sync->idle = true;
    sync->phrase_target_beats = 8u;
    sync->smooth_warp = 1.0f;
    sync->smooth_mouth_wide = 0.5f;
    sync->rng = seed ? seed : 0x51a7c2d3u;
    sync->special_cooldown = 4u;
    sync->last_special_idx = -1;
}

void stage_dance_trigger_special(stage_dance_t *sync, stage_ems1_t *rig) {
    if (!sync || !rig || sync->preview) return;
    if (is_special_move(sync->action)) return;
    const char *next = pick_special_move(sync);
    if (!stage_ems1_set_action(rig, next, 220)) return;
    sync->action = next;
    sync->idle = false;
    sync->manual_special = true;
    sync->phrase_beats = 0u;
    sync->silence_sec = 0.0f;
    sync->phrase_target_beats = target_beats_for_rig(rig, 50.0f);
}

float stage_dance_step(stage_dance_t *sync, stage_ems1_t *rig,
                       const stage_dance_input_t *in, float dt) {
    if (!sync || !rig || !in || sync->preview) return dt;

    if (in->active) {
        const float lvl = clampf_val(in->level, 0.0f, 1.0f);
        const float voc = clampf_val(in->vocal_level, 0.0f, 1.0f);
        const float v_rnd = clampf_val(in->vocal_round, 0.0f, 1.0f);
        const float v_wid = clampf_val(in->vocal_wide, 0.0f, 1.0f);
        sync->smooth_level += (lvl - sync->smooth_level) * (lvl > sync->smooth_level ? 0.35f : 0.08f);
        sync->smooth_vocal += (voc - sync->smooth_vocal) * (voc > sync->smooth_vocal ? 0.68f : 0.38f);
        sync->smooth_mouth_round += (v_rnd - sync->smooth_mouth_round) * 0.48f;
        sync->smooth_mouth_wide += (v_wid - sync->smooth_mouth_wide) * 0.42f;

        sync->phrase_level += (lvl - sync->phrase_level) * (1.0f - expf(-dt / 1.2f));
        const uint32_t elapsed = in->beat_index - sync->last_beat_index;
        const bool beat_tick = elapsed != 0u;
        if (beat_tick) {
            sync->last_beat_index = in->beat_index;
        }

        const float conf = clampf_val(in->confidence, 0.0f, 1.0f);
        const bool beat_active = sync->idle
            ? (lvl >= 0.08f || (conf >= 0.25f && lvl >= 0.04f))
            : (lvl >= 0.04f);
        const float raw_period = in->period_blocks > 1.0f ? in->period_blocks : 50.0f;
        const float period = clampf_val(raw_period, 37.5f, 75.0f);
        const float idle_timeout = clampf_val(2.2f * (period * 0.01f), 0.9f, 1.6f);

        if (beat_active) {
            sync->silence_sec = 0.0f;
            if (sync->manual_special) {
                sync->phrase_target_beats = target_beats_for_rig(rig, period);
                sync->manual_special = false;
            }
            if (sync->idle) {
                sync->action = "idol_mic_sing";
                sync->phrases_since_special = 1u;
                sync->energetic = false;
                sync->sequence_step = 1u;
                sync->special_cooldown = (uint8_t)(4u + (next_rand(sync) % 3u));
                sync->phrase_beats = 0u;
                sync->idle = false;
                (void)stage_ems1_set_action(rig, sync->action, 200);
                sync->phrase_target_beats = target_beats_for_rig(rig, period);
                sync->beat_pulse = clampf_val(0.45f + 0.55f * sync->smooth_level, 0.40f, 1.0f);
            } else {
                if (beat_tick) {
                    sync->phrase_beats += elapsed <= 4u ? elapsed : 1u;
                    /* The opening vocal starts before the first measured interval. */
                    if (sync->phrase_beats == 3u && sync->phrases_since_special == 1u &&
                        strcmp(sync->action, "idol_mic_sing") == 0) {
                        sync->phrase_target_beats = target_beats_for_rig(rig, period);
                    }
                    sync->beat_pulse = clampf_val(0.45f + 0.55f * sync->smooth_level, 0.35f, 1.0f);
                }
                stage_playback_t pb;
                memset(&pb, 0, sizeof(pb));
                const bool have_pb = stage_ems1_get_playback(rig, &pb);
                const bool loop_finished = have_pb && (pb.completed_loops || pb.finished);

                /* Never interrupt any signature special move (airborne mic toss, 180/360 spin,
                 * side-stage cruise, star jump) mid-loop! Wait cleanly for loop_finished. */
                const bool must_finish_loop = is_special_move(sync->action) ||
                    (sync->action && !strcmp(sync->action, "idol_encore_jump"));
                const bool phrase_done = sync->phrase_beats >= sync->phrase_target_beats;
                const bool safe = !must_finish_loop || loop_finished;
                if (safe && beat_tick && sync->requested_mic != sync->mic &&
                    stage_ems1_mic_style(rig, sync->requested_mic)) {
                    sync->mic = sync->requested_mic;
                    if (!sync->requested)
                        stage_dance_request(sync, sync->mic == 1 ? STAGE_HEART :
                                            sync->mic == 2 ? STAGE_TOSS : STAGE_LISTEN);
                }
                const bool cue_due = sync->requested && beat_tick && sync->phrase_beats >= 1;
                if (safe && (cue_due || (phrase_done && (beat_tick || must_finish_loop)))) {
                    const char *next = pick_next_action(sync, conf);
                    /* Blend the outgoing pose for half a beat; never reset
                     * phrase state if the requested clip is unavailable. */
                    const uint32_t fade = (uint32_t)clampf_val(5.f * period, 180, 320);
                    if (!stage_ems1_set_action(rig, next, fade)) return dt;
                    sync->action = next;
                    sync->smooth_warp = 1.f;
                    sync->phrase_beats = 0u;
                    sync->phrase_target_beats = target_beats_for_rig(rig, period);
                }
            }

            if (!sync->idle) {
                stage_playback_t pb;
                memset(&pb, 0, sizeof(pb));
                (void)stage_ems1_get_playback(rig, &pb);
                const float clip_beats = (float)sync->phrase_target_beats;
                const float clip_beat_blocks =
                    (pb.duration_ms > 0u ? ((float)pb.duration_ms * 0.1f) / clip_beats : 50.0f);
                const float base_rate = clampf_val(clip_beat_blocks / period, 0.78f, 1.30f);
                const float lock_strength = 0.16f * conf;
                const float raw_warp = compute_phase_warp(pb.position_ms, pb.duration_ms, clip_beats,
                                                          in->beat_phase, lock_strength);
                sync->smooth_warp += (raw_warp - sync->smooth_warp) * clampf_val(dt * 8.0f, 0.0f, 1.0f);
                /* Hold the landing instead of starting a second toss before the downbeat. */
                const bool landed = (pb.completed_loops || pb.finished) && is_special_move(sync->action);
                float step = landed ? 0.0f : dt * clampf_val(base_rate * sync->smooth_warp, 0.76f, 1.32f);
                if (!landed && !strcmp(sync->action, STAGE_CRUISE_ID) && pb.duration_ms == CRUISE_DURATION_MS) {
                    step = cruise_step(rig, &pb, sync->phrase_target_beats, period, in->beat_phase, conf, dt);
                }

                const float env_tau = (sync->beat_pulse > sync->beat_env) ? 0.055f : 0.16f;
                sync->beat_env += (sync->beat_pulse - sync->beat_env) * (1.0f - expf(-dt / env_tau));
                apply_rhythm_and_lipsync(rig, sync->beat_env, sync->smooth_level,
                                         sync->smooth_vocal, sync->smooth_mouth_round,
                                         sync->smooth_mouth_wide);
                sync->beat_pulse *= expf(-dt / 0.14f);
                return step;
            }
        } else if (!sync->idle) {
            if (sync->manual_special) {
                stage_playback_t pb;
                memset(&pb, 0, sizeof(pb));
                if (stage_ems1_get_playback(rig, &pb) && !pb.finished && pb.completed_loops == 0u) {
                    return dt;
                }
                sync->manual_special = false;
            } else {
                /* A short musical rest should not shift the next bar. */
                if (beat_tick && elapsed <= 4u) sync->phrase_beats += elapsed;
                sync->silence_sec += dt;
                if (sync->silence_sec < idle_timeout) {
                    stage_playback_t pb;
                    memset(&pb, 0, sizeof(pb));
                    (void)stage_ems1_get_playback(rig, &pb);
                    const float clip_beats = (float)sync->phrase_target_beats;
                    const float clip_beat_blocks =
                        (pb.duration_ms > 0u ? ((float)pb.duration_ms * 0.1f) / clip_beats : 50.0f);
                    const float base_rate = clampf_val(clip_beat_blocks / period, 0.78f, 1.30f);
                    sync->beat_env += (sync->beat_pulse - sync->beat_env) * (1.0f - expf(-dt / 0.16f));
                    apply_rhythm_and_lipsync(rig, sync->beat_env, sync->smooth_level,
                                             sync->smooth_vocal, sync->smooth_mouth_round,
                                             sync->smooth_mouth_wide);
                    sync->beat_pulse *= expf(-dt / 0.14f);
                    if ((pb.completed_loops || pb.finished) && is_special_move(sync->action)) return 0;
                    return dt * base_rate;
                }
            }
        }
    }

    if (!sync->idle) {
        if (is_special_move(sync->action)) {
            stage_playback_t pb;
            memset(&pb, 0, sizeof(pb));
            if (stage_ems1_get_playback(rig, &pb) && !pb.finished && pb.completed_loops == 0u) {
                return dt;
            }
            sync->manual_special = false;
        }
        stage_ems1_clear_overrides(rig);
        (void)stage_ems1_set_action(rig, "idle", 420);
        sync->action = NULL;
        sync->phrase_beats = 0u;
        sync->silence_sec = 0.0f;
        sync->beat_pulse = 0.0f;
        sync->beat_env = 0.0f;
        sync->smooth_warp = 1.0f;
        sync->phrase_level = 0.0f;
        sync->idle = true;
    }
    return dt;
}
