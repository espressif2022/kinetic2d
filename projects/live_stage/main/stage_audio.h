#ifndef TIANYI_STAGE_AUDIO_H
#define TIANYI_STAGE_AUDIO_H

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

#define STAGE_AUDIO_SAMPLE_RATE  48000u
#define STAGE_AUDIO_BLOCK_FRAMES 480u /* 10 ms at 48 kHz */

typedef struct {
    _Atomic unsigned volume;
    _Atomic bool running;
    _Atomic bool ready;
    _Atomic uint32_t blocks;
    _Atomic uint32_t onsets;
    _Atomic uint32_t beat_index;
    _Atomic unsigned level;
    _Atomic unsigned vocal_level;
    _Atomic unsigned vocal_round;
    _Atomic unsigned vocal_wide;
    _Atomic unsigned beat_period;
    _Atomic unsigned beat_period_milli;
    _Atomic unsigned beat_phase_milli;
    _Atomic unsigned confidence_milli;
} stage_audio_t;

bool stage_audio_start(stage_audio_t *audio, unsigned initial_volume);

static inline bool stage_audio_ready(const stage_audio_t *audio) {
    return atomic_load(&audio->ready);
}
static inline uint32_t stage_audio_blocks(const stage_audio_t *audio) {
    return atomic_load(&audio->blocks);
}
static inline uint32_t stage_audio_beat_index(const stage_audio_t *audio) {
    return atomic_load(&audio->beat_index);
}
static inline unsigned stage_audio_level(const stage_audio_t *audio) {
    return atomic_load(&audio->level);
}
static inline unsigned stage_audio_vocal_level(const stage_audio_t *audio) {
    return atomic_load(&audio->vocal_level);
}
static inline unsigned stage_audio_vocal_round(const stage_audio_t *audio) {
    return atomic_load(&audio->vocal_round);
}
static inline unsigned stage_audio_vocal_wide(const stage_audio_t *audio) {
    return atomic_load(&audio->vocal_wide);
}
static inline float stage_audio_period_blocks(const stage_audio_t *audio) {
    const unsigned m = atomic_load(&audio->beat_period_milli);
    return m > 0u ? (float)m * 0.001f : 50.0f;
}
static inline float stage_audio_beat_phase(const stage_audio_t *audio) {
    return (float)atomic_load(&audio->beat_phase_milli) * 0.001f;
}
static inline float stage_audio_confidence(const stage_audio_t *audio) {
    return (float)atomic_load(&audio->confidence_milli) * 0.001f;
}

#endif /* TIANYI_STAGE_AUDIO_H */
