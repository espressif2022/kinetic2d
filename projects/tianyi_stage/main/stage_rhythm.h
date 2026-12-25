#ifndef TIANYI_STAGE_RHYTHM_H
#define TIANYI_STAGE_RHYTHM_H

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/*
 * Real-time beat, tempo (PLL), and calibrated dB loudness estimator for
 * 48 kHz stereo int16 PCM in 480-frame (10 ms / 100 Hz) blocks.
 */
typedef struct {
    unsigned level;         /* Calibrated loudness 0..255 (-54..-12 dBFS) */
    unsigned vocal_level;   /* Real-time syllable-modulated mouth_open 0..255 */
    unsigned vocal_round;   /* Real-time low-formant (O/U) mouth_round 0..255 */
    unsigned vocal_wide;    /* Real-time high-formant (I/E) mouth width/smile 0..255 */
    unsigned period;        /* Rounded beat period in 10 ms blocks (for logging/compat) */
    uint32_t onsets;        /* Confirmed onset count */
    uint32_t beat_index;    /* PLL beat counter (increments once per beat) */
    float beat_phase;       /* PLL phase in [0, 1) */
    float pulse_period;      /* Confirmed autocorrelation period, zero when unlocked */
    float period_blocks;    /* Floating-point beat period in 10 ms blocks (80..160 BPM) */
    float confidence;       /* Beat lock confidence [0, 1] */
    float env_db;           /* Smoothed RMS in dBFS */
    float envelope;         /* Normalized loudness [0, 1] */
    float vocal_env_db;     /* Fast syllable envelope in dBFS */
    float vocal_base_db;    /* Slow phrase floor/baseline in dBFS (prevents chorus lockup) */
    float vocal_peak_db;    /* Slow phrase ceiling in dBFS (auto-gain across songs) */
    float vocal_envelope;   /* Normalized syllable mouth_open [0, 1] */
    float vocal_round_env;  /* Smoothed O/U vowel roundness [0, 1] */
    float vocal_wide_env;   /* Smoothed I/E vowel width [0, 1] */

    /* Active stereo slot selection with hysteresis */
    uint8_t active_ch;
    uint8_t switch_streak;
    float ch_power[2];

    /* 3-band rhythm filter state on active_ch */
    float dc;
    float bass1;
    float bass2;
    float mid_hp;
    float mid_bp;
    float hi_lp;

    /* Vocal formant 3-band + stereo side suppression filter state */
    float v_hp;
    float v_lp1;            /* ~750 Hz  (V1: 280..750 Hz  -> O/U) */
    float v_lp2;            /* ~1750 Hz (V2: 750..1750 Hz -> A)   */
    float v_lp3;            /* ~3600 Hz (V3: 1750..3600 Hz -> I/E) */
    float side_hp;
    float side_lp;
    float prev_e0;
    float prev_e2;

    /* Log-compressed band followers & 3-point flux peak picker */
    float prev_log[3];
    float flux_mean;
    float flux_dev;
    float flux_prev1;
    float flux_prev2;
    float thresh_prev;

    /* Adaptive room noise floor for SNR gating */
    float noise_floor_db;
    float snr_db;

    uint32_t last_onset;
    uint32_t blocks_seen;
} stage_rhythm_t;

static inline float stage_rhythm_clampf(float v, float lo, float hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

static inline void stage_rhythm_init(stage_rhythm_t *r) {
    memset(r, 0, sizeof(*r));
    r->period = 50;
    r->period_blocks = 50.0f; /* 120 BPM initial prior */
    r->env_db = -72.0f;
    r->vocal_env_db = -72.0f;
    r->vocal_base_db = -52.0f;
    r->vocal_peak_db = -26.0f;
    r->noise_floor_db = -54.0f;
}

static inline float stage_rhythm_fold_interval(float delta, float ref_period) {
    if (ref_period < 20.0f) ref_period = 50.0f;
    float folded = delta;
    while (folded > 1.45f * ref_period && folded > 75.0f) {
        folded *= 0.5f;
    }
    while (folded < 0.65f * ref_period && folded >= 18.0f) {
        folded *= 2.0f;
    }
    return folded;
}

/* The peak picker confirms the previous block. Keep the PLL as the only
 * counter and do not count a recent predicted wrap a second time. */
static inline void stage_rhythm_rephase(stage_rhythm_t *r) {
    if (r->beat_phase > 0.65f) ++r->beat_index;
    r->beat_phase = 1.0f / r->period_blocks;
}

static inline void stage_rhythm_update(stage_rhythm_t *r, const int16_t *stereo,
                                           unsigned frames, uint32_t block) {
    if (!r || !stereo || frames == 0) return;

    /* 1. Choose active microphone slot with hysteresis (avoids per-block channel flipping). */
    float raw_pow[2] = {0.0f, 0.0f};
    for (unsigned frame = 0; frame < frames; ++frame) {
        const float s0 = (float)stereo[2 * frame];
        const float s1 = (float)stereo[2 * frame + 1];
        raw_pow[0] += s0 * s0;
        raw_pow[1] += s1 * s1;
    }
    const float inv_n = 1.0f / (float)frames;
    raw_pow[0] *= inv_n;
    raw_pow[1] *= inv_n;

    if (r->blocks_seen < 3u) {
        r->ch_power[0] = raw_pow[0];
        r->ch_power[1] = raw_pow[1];
        r->active_ch = (raw_pow[1] > raw_pow[0]) ? 1u : 0u;
    } else {
        r->ch_power[0] += 0.04f * (raw_pow[0] - r->ch_power[0]);
        r->ch_power[1] += 0.04f * (raw_pow[1] - r->ch_power[1]);
        const uint8_t other = (uint8_t)(1u - r->active_ch);
        if (r->ch_power[other] > r->ch_power[r->active_ch] * 4.0f + 100.0f) {
            if (++r->switch_streak >= 30u) {
                r->active_ch = other;
                r->switch_streak = 0;
            }
        } else {
            r->switch_streak = 0;
        }
    }
    ++r->blocks_seen;

    /* 2. 3-band split on the active channel at 48 kHz:
     *    - Band 0 (Bass/Kick):  ~25..180 Hz
     *    - Band 1 (Mid/Snare):  ~250..1900 Hz
     *    - Band 2 (Hi/Perc):    >2500 Hz
     */
    const unsigned ch = r->active_ch;
    const float max_p = fmaxf(r->ch_power[0], r->ch_power[1]);
    const float min_p = fminf(r->ch_power[0], r->ch_power[1]);
    const bool stereo_music = (max_p > 400.0f && min_p > 0.25f * max_p);
    float p0 = 0.0f, p1 = 0.0f, p2 = 0.0f;
    float pv1 = 0.0f, pv2 = 0.0f, pv3 = 0.0f, pside = 0.0f;
    for (unsigned frame = 0; frame < frames; ++frame) {
        const float sl = (float)stereo[2 * frame];
        const float sr = (float)stereo[2 * frame + 1];
        const float x = stereo_music ? (0.5f * (sl + sr)) : (ch == 0u ? sl : sr);
        r->dc += 0.0033f * (x - r->dc);
        const float xb = x - r->dc;

        r->bass1 += 0.028f * (xb - r->bass1);
        r->bass2 += 0.028f * (r->bass1 - r->bass2);
        p0 += r->bass2 * r->bass2;

        r->mid_hp += 0.035f * (xb - r->mid_hp);
        const float mid_in = xb - r->mid_hp;
        r->mid_bp += 0.22f * (mid_in - r->mid_bp);
        p1 += r->mid_bp * r->mid_bp;

        r->hi_lp += 0.28f * (xb - r->hi_lp);
        const float hi = xb - r->hi_lp;
        p2 += hi * hi;

        /* Vocal formant 3-band split (280..750 / 750..1750 / 1750..3600 Hz) */
        r->v_hp += 0.036f * (xb - r->v_hp);
        const float v_in = xb - r->v_hp;
        r->v_lp1 += 0.094f * (v_in - r->v_lp1);
        r->v_lp2 += 0.205f * (v_in - r->v_lp2);
        r->v_lp3 += 0.376f * (v_in - r->v_lp3);
        const float v1 = r->v_lp1;
        const float v2 = r->v_lp2 - r->v_lp1;
        const float v3 = r->v_lp3 - r->v_lp2;
        pv1 += v1 * v1;
        pv2 += v2 * v2;
        pv3 += v3 * v3;

        if (stereo_music) {
            const float sd = 0.5f * (sl - sr);
            r->side_hp += 0.036f * (sd - r->side_hp);
            const float sd_in = sd - r->side_hp;
            r->side_lp += 0.376f * (sd_in - r->side_lp);
            pside += r->side_lp * r->side_lp;
        }
    }

    const float e0 = sqrtf(p0 * inv_n);
    const float e1 = sqrtf(p1 * inv_n);
    const float e2 = sqrtf(p2 * inv_n);
    /* Unity passband gain compensation for cascaded 1-pole difference bands. */
    const float ev1 = 1.15f * sqrtf(pv1 * inv_n);
    const float ev2 = 2.25f * sqrtf(pv2 * inv_n);
    const float ev3 = 2.65f * sqrtf(pv3 * inv_n);
    const float eside = 1.35f * sqrtf(pside * inv_n);
    const float rms = sqrtf((stereo_music ? (0.5f * (raw_pow[0] + raw_pow[1])) : raw_pow[ch]));

    /* 3. Calibrated dB loudness (-54 dBFS .. -12 dBFS -> 0..255) & adaptive noise floor. */
    const float raw_db = 20.0f * log10f((rms > 1.0f ? rms : 1.0f) * (1.0f / 32768.0f));
    const float db_alpha = (raw_db > r->env_db) ? 0.30f : 0.035f;
    r->env_db += db_alpha * (raw_db - r->env_db);
    if (r->blocks_seen <= 15u) {
        if (r->blocks_seen == 1u || raw_db < r->noise_floor_db) {
            r->noise_floor_db = raw_db;
        }
    } else {
        const float nf_alpha = (raw_db < r->noise_floor_db) ? 0.08f : 0.0015f;
        r->noise_floor_db += nf_alpha * (raw_db - r->noise_floor_db);
    }
    r->noise_floor_db = stage_rhythm_clampf(r->noise_floor_db, -66.0f, -22.0f);
    r->snr_db = raw_db - r->noise_floor_db;
    r->envelope = stage_rhythm_clampf((r->env_db - (-54.0f)) * (1.0f / 42.0f), 0.0f, 1.0f);
    r->level = (unsigned)(r->envelope * 255.0f + 0.5f);

    /* 3b. Syllable-adaptive + 3-band formant lip-sync with stereo center focus.
     *     - Dual-timescale envelope tracks word-by-word syllables even in loud choruses
     *     - Stereo mid/(mid+side) ratio attenuates wide instrumental pads
     *     - Formant balance (V1=O/U, V2=A, V3=I/E) drives mouth_open / mouth_round / mouth_smile
     */
    const float v_mag = 0.80f * ev1 + 1.05f * ev2 + 0.85f * ev3;
    const float v_db = 20.0f * log10f((v_mag > 1.0f ? v_mag : 1.0f) * (1.0f / 32768.0f));
    const float fast_alpha = (v_db > r->vocal_env_db) ? 0.58f : 0.28f;
    r->vocal_env_db += fast_alpha * (v_db - r->vocal_env_db);

    /* Digital stereo BT audio has no room noise floor; keep SNR gate for mic capture only. */
    const float abs_floor = stereo_music ? -48.0f : fmaxf(r->noise_floor_db + 4.0f, -52.0f);
    if (v_db > abs_floor - 2.0f) {
        /* Slow baseline follows the song's accompaniment floor; peak follows vocal crests. */
        const float base_alpha = (v_db < r->vocal_base_db) ? 0.045f : 0.014f;
        r->vocal_base_db += base_alpha * (v_db - r->vocal_base_db);
        r->vocal_base_db = stage_rhythm_clampf(r->vocal_base_db, abs_floor, -10.0f);

        const float peak_alpha = (v_db > r->vocal_peak_db) ? 0.12f : 0.008f;
        r->vocal_peak_db += peak_alpha * (v_db - r->vocal_peak_db);
        if (r->vocal_peak_db < r->vocal_base_db + 6.0f) {
            r->vocal_peak_db = r->vocal_base_db + 6.0f;
        }
    } else {
        r->vocal_base_db += 0.06f * (abs_floor - r->vocal_base_db);
        r->vocal_peak_db += 0.03f * ((abs_floor + 12.0f) - r->vocal_peak_db);
    }

    /* Absolute silence gate (closes cleanly on pauses/breaths). */
    const float abs_gate = stage_rhythm_clampf((r->vocal_env_db - abs_floor) * (1.0f / 9.0f), 0.0f, 1.0f);
    /* Syllable modulation above running baseline so loud choruses still articulate words. */
    const float dyn_span = fmaxf(r->vocal_peak_db - (r->vocal_base_db - 2.5f), 6.0f);
    const float syl_rel = stage_rhythm_clampf(
        (r->vocal_env_db - (r->vocal_base_db - 2.5f)) / dyn_span, 0.0f, 1.0f);
    /* Stereo center focus: suppress wide side-only instrumental pads while preserving mono tracks. */
    float center_gate = 1.0f;
    if (stereo_music) {
        const float center_ratio = v_mag / (v_mag + 1.15f * eside + 1.0f);
        center_gate = stage_rhythm_clampf((center_ratio - 0.32f) * (1.0f / 0.36f), 0.0f, 1.0f);
        center_gate = center_gate * center_gate * (3.0f - 2.0f * center_gate);
    }
    /* Percussive kick/hihat transient damper so isolated drum hits don't bark the mouth open. */
    const float bass_dom = (e0 > v_mag * 1.65f) ? 0.15f : 1.0f;
    const float drum_surge = ((e0 > r->prev_e0 * 1.85f && e0 > v_mag * 1.25f) ||
                              (e2 > r->prev_e2 * 2.10f && e2 > v_mag * 1.15f)) ? 0.40f : 1.0f;
    r->prev_e0 += 0.35f * (e0 - r->prev_e0);
    r->prev_e2 += 0.35f * (e2 - r->prev_e2);

    const float v_sum = ev1 + ev2 + ev3 + 1.0f;
    const float r_low = ev1 / v_sum;   /* O / U */
    const float r_mid = ev2 / v_sum;   /* A     */
    const float r_hi  = ev3 / v_sum;   /* I / E */

    const bool snr_ok = stereo_music || (r->snr_db > 2.2f);
    float open_raw = snr_ok
        ? (abs_gate * (0.20f + 0.80f * syl_rel) * center_gate * bass_dom * drum_surge * (0.78f + 0.42f * r_mid))
        : 0.0f;
    if (open_raw < 0.07f) open_raw = 0.0f;
    open_raw = stage_rhythm_clampf(open_raw, 0.0f, 1.0f);
    r->vocal_envelope = open_raw;
    r->vocal_level = (unsigned)(r->vocal_envelope * 255.0f + 0.5f);

    /* Formant shape targets (active only when mouth is actually singing). */
    const float target_round = (open_raw > 0.08f)
        ? stage_rhythm_clampf((r_low - 0.32f) * 2.1f - (r_hi - 0.22f) * 1.1f, 0.0f, 0.90f)
        : 0.0f;
    const float target_wide = (open_raw > 0.08f)
        ? stage_rhythm_clampf(0.32f + (r_hi - 0.18f) * 1.8f + (r_mid - 0.25f) * 0.45f - 0.55f * target_round, 0.0f, 1.0f)
        : 0.50f;
    r->vocal_round_env += 0.38f * (target_round - r->vocal_round_env);
    r->vocal_wide_env += 0.34f * (target_wide - r->vocal_wide_env);
    r->vocal_round = (unsigned)(stage_rhythm_clampf(r->vocal_round_env, 0.0f, 1.0f) * 255.0f + 0.5f);
    r->vocal_wide = (unsigned)(stage_rhythm_clampf(r->vocal_wide_env, 0.0f, 1.0f) * 255.0f + 0.5f);

    /* 4. Log-compressed percussive positive flux (kick + snare/clap dominant). */
    const float l0 = logf(1.0f + 0.02f * e0);
    const float l1 = logf(1.0f + 0.02f * e1);
    const float l2 = logf(1.0f + 0.02f * e2);

    const float d0 = l0 > r->prev_log[0] ? (l0 - r->prev_log[0]) : 0.0f;
    const float d1 = l1 > r->prev_log[1] ? (l1 - r->prev_log[1]) : 0.0f;
    const float d2 = l2 > r->prev_log[2] ? (l2 - r->prev_log[2]) : 0.0f;
    const float flux = 1.35f * d0 + 0.55f * d1 + 1.15f * d2;

    r->prev_log[0] += 0.48f * (l0 - r->prev_log[0]);
    r->prev_log[1] += 0.48f * (l1 - r->prev_log[1]);
    r->prev_log[2] += 0.48f * (l2 - r->prev_log[2]);

    r->flux_mean += 0.04f * (flux - r->flux_mean);
    r->flux_dev += 0.04f * (fabsf(flux - r->flux_mean) - r->flux_dev);
    const float thresh = r->flux_mean + 2.35f * r->flux_dev + 0.22f;

    /* 5. Advance PLL beat clock at 100 Hz (one block = 10 ms). */
    r->beat_phase += 1.0f / r->period_blocks;
    if (r->beat_phase >= 1.0f) {
        r->beat_phase -= 1.0f;
        ++r->beat_index;
    }
    const uint32_t since_onset = (r->onsets > 0u && block >= r->last_onset) ? (block - r->last_onset) : 9999u;
    const float conf_decay = (since_onset > (uint32_t)(r->period_blocks * 1.85f)) ? 0.975f : 0.996f;
    r->confidence *= conf_decay;

    /* 6. 3-point local peak picking on percussive flux above adaptive noise floor. */
    const uint32_t peak_block = block > 0u ? (block - 1u) : 0u;
    const bool above_floor = (r->snr_db >= 6.0f) ||
                             ((d0 >= 0.22f || d2 >= 0.16f) && r->snr_db >= 3.5f);
    const bool is_peak = (block > 28u) &&
                         (r->flux_prev1 > r->flux_prev2) &&
                         (r->flux_prev1 >= flux) &&
                         (r->flux_prev1 > r->thresh_prev) &&
                         (rms > 56.0f) &&
                         above_floor &&
                         (r->onsets == 0u || (peak_block - r->last_onset) >= 24u);

    /* Ignore subdivisions while locked. After a gap, accept a new reference
     * even if the old interval was unrelated to the incoming tempo. */
    const float gap = (float)(peak_block - r->last_onset);
    const bool aligned = !r->pulse_period || !r->onsets || gap > 165 ||
        fabsf(stage_rhythm_fold_interval(gap, r->pulse_period) - r->pulse_period) <= 3.f;
    if (is_peak && aligned) {
        const float delta = r->onsets > 0u ? (float)(peak_block - r->last_onset) : 9999.0f;
        const bool rhythmic_gap = (r->onsets > 0u) && (delta >= 28.0f) && (delta <= 165.0f);
        if (rhythmic_gap) {
            if (r->onsets == 1u || r->confidence < 0.20f) {
                /* First measured interval (or post-gap re-lock): snap tempo & phase to the gap. */
                const float folded = stage_rhythm_fold_interval(delta, 50.0f);
                if (folded >= 34.0f && folded <= 82.0f) {
                    r->period_blocks = stage_rhythm_clampf(folded, 37.5f, 75.0f);
                    r->period = (unsigned)(r->period_blocks + 0.5f);
                }
                stage_rhythm_rephase(r);
                r->confidence = 0.34f;
            } else {
                const float folded = stage_rhythm_fold_interval(delta, r->period_blocks);
                if (folded >= 34.0f && folded <= 82.0f) {
                    r->period_blocks = stage_rhythm_clampf(
                        r->period_blocks + 0.22f * (folded - r->period_blocks), 37.5f, 75.0f);
                }

                /* Signed phase error relative to beat wrap (0.0). */
                float err = 1.0f / r->period_blocks - r->beat_phase;
                if (err < -0.5f) err += 1.0f;
                if (err > 0.5f) err -= 1.0f;

                const float abs_err = fabsf(err);
                if (abs_err <= 0.14f) {
                    const float kp = 0.28f;
                    const float ki = 0.05f;
                    float next_phase = r->beat_phase + kp * err;
                    if (next_phase >= 1.0f) {
                        next_phase -= 1.0f;
                        ++r->beat_index;
                    } else if (next_phase < 0.0f) {
                        next_phase = 0.0f;
                    }
                    r->beat_phase = next_phase;
                    r->period_blocks = stage_rhythm_clampf(
                        r->period_blocks * (1.0f - ki * err), 37.5f, 75.0f);
                    r->period = (unsigned)(r->period_blocks + 0.5f);

                    const float lock = stage_rhythm_clampf(1.0f - abs_err * (1.0f / 0.14f), 0.0f, 1.0f);
                    r->confidence = stage_rhythm_clampf(r->confidence + 0.22f + 0.24f * lock, 0.0f, 1.0f);
                } else {
                    /* Off-beat / irregular hit: resist false lock & keep current tempo prior. */
                    r->confidence *= 0.72f;
                }
            }
        } else {
            /* First hit or post-silence re-arm: wait for rhythmic confirmation before locking. */
            stage_rhythm_rephase(r);
            r->confidence = 0.24f;
        }
        r->last_onset = peak_block;
        ++r->onsets;
    }

    r->flux_prev2 = r->flux_prev1;
    r->flux_prev1 = flux;
    r->thresh_prev = thresh;
}

#endif /* TIANYI_STAGE_RHYTHM_H */
