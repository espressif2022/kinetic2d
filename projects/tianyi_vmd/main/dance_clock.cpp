#include "dance_clock.h"
#include "stage_bank_count.h"
#include <algorithm>
#include <cmath>
#ifdef ESP_PLATFORM
#include "esp_log.h"
#else
#define ESP_LOGI(...) ((void)0)
#endif

namespace {
// Clip boundaries are outside both spins. Use 4, 6 or 8 beats per phrase.
struct Clip {
    unsigned start, end;
    int beats;
    unsigned accent_ms;
    int accent_beat;
};
// Align a raised foot or the back-facing pose of a spin with a beat.
// The quieter arm phrase uses uniform timing.
constexpr Clip clips[] = {
    {0, 3850, 8, 3200, 7}, {3850, 8000, 8, 0, 0},
    {8000, 10200, 4, 9567, 3}, {10200, 13200, 6, 11700, 3},
    {13200, 16800, 8, 15033, 4}, {16800, 19999, 6, 18700, 4},
};

uint32_t sample_time(const Clip& clip, float phase) {
    if (phase < clip.accent_beat)
        return clip.start + (clip.accent_ms-clip.start)*phase/clip.accent_beat;
    unsigned start = clip.accent_beat ? clip.accent_ms : clip.start;
    float t = (phase-clip.accent_beat)/(clip.beats-clip.accent_beat);
    return start + (clip.end-start)*std::min(1.f,t);
}
}

namespace {
#include "phrase_table.inc"
constexpr const char *names[] = {"groove","sway","spark","starlight","salsa","shuffle"};
}

unsigned DanceClock::next_random() {
    random ^= random << 13;
    random ^= random >> 17;
    random ^= random << 5;
    return random;
}

DanceFrame DanceClock::sequence(MusicTime audio) {
    const bool reset = generation != audio.generation || audio.beat < begin;
    if (reset) {
        generation = audio.generation;
        begin = audio.beat;
        level = average = audio.energy;
        tempo = audio.bpm;
        last_beat = audio.beat;
        recent = 0;
    }
    // Beat-domain filters give the same response at different display frame rates.
    const bool halfway = last_beat < begin + 8 && audio.beat >= begin + 8;
    float step = std::max(0.f, audio.beat - last_beat);
    last_beat = audio.beat;
    float follow = 1.f - expf(-step);
    level += follow * (audio.energy - level);
    average += (1.f - expf(-step / 12.f)) * (audio.energy - average);
    tempo += follow * (audio.bpm - tempo);
    float pace = std::clamp((tempo - 90.f) / 60.f, 0.f, 1.f);
    float strength = std::clamp(.66f*pace + .48f*level + .9f*(level-average), 0.f, 1.f);

    // Reconsider a long phrase halfway through only on a sustained change.
    if (!reset && blocks == 2 && halfway && audio.beat < begin + 16 &&
        fabsf(strength - entry_strength) > .22f) blocks = 1;
    if (reset || audio.beat >= begin + blocks * 8) {
        const unsigned boundary = bank*5 + start_block + blocks;
        outgoing = frame.ms;
        if (!reset) {
            begin += blocks*8;
            if (audio.beat >= begin + 8) begin = audio.beat;
            outgoing = bank*20000 + std::min(19999u, (start_block+blocks)*4000u);
        }
        entry_strength = strength;
        blocks = reset || strength >= .60f ? 1 : 2;
        // Soft passages alternate sway and starlight. Brisk passages favor
        // spark and groove. Keep the pose-distance penalty within each pool.
        float total = 0;
        const unsigned last = bank;
        for (unsigned b=0; b<bank_count; ++b) {
            if (reset && audio.manual) {
                if (b != audio.track%bank_count) continue;
            } else {
                if (!reset && b == last) continue;
                if (strength < .26f && (b != 1 && b != 3)) continue;
                if (strength >= .26f && strength < .60f && (b == 2 || b == 5)) continue;
                if (strength >= .60f && b != 0 && b != 2 && b != 4 && b != 5) continue;
            }
            for (unsigned s=0; s+blocks<=5; ++s) {
                float motion = 0;
                for (unsigned j=0; j<blocks; ++j) motion += activity[b][s+j];
                motion /= blocks*255.f;
                float gap = reset ? 0 : transition[boundary-1][5*b+s]/255.f;
                float weight = expf(-5.f*fabsf(motion-strength)-7.f*gap);
                if (recent & (1u<<b)) weight *= .4f;
                total += weight;
                if ((next_random() >> 8)*(1.f/16777216.f)*total < weight) {
                    bank = b;
                    start_block = s;
                }
            }
        }
        // Only these two source/end/destination/start/duration combinations
        // passed the native frame comparisons. Manual switches stay unmodified.
        frame.bridge = 0;
        if (stage_cuts && !reset && blocks == 2 && start_block == 2) {
            if (last == 2 && boundary == 15 && bank == 3) {
                frame.bridge = 1;  // spark 40 -> starlight 16
            } else if (last == 3 && boundary == 19 && bank == 0) {
                frame.bridge = 2;  // starlight 32 -> groove 8
                start_block = 1;
            }
        }
        if (frame.bridge) ESP_LOGI("library", "inertial bridge=%u", frame.bridge);
        recent = reset ? 0 : 1u << last;
        ESP_LOGI("library","bank=%s start=%u beats=%u beat=%.2f strength=%.2f bpm=%.1f",
                 names[bank],start_block*8,blocks*8,audio.beat,strength,audio.bpm);
    }
    const float phase = std::max(0.f,audio.beat-begin);
    const unsigned ms = unsigned(phase*500.f);
    frame.bridge_ms = ms;
    frame.ms = bank*20000 + std::min(19999u,start_block*4000+ms);
    frame.from = outgoing/20000*20000 + std::min(19999u,outgoing%20000+ms);
    const float fade = std::min(1.f,phase/1.5f);
    frame.mix = fade*fade*(3-2*fade);
    return frame;
}

DanceFrame DanceClock::update(MusicTime audio, uint32_t elapsed_ms) {
    if (!audio.generation) {
        // Retain the original free-running preview until the first song starts.
        frame = {elapsed_ms % 20000, 0, 1};
        return frame;
    }
    if (library) return sequence(audio);
    if (generation != audio.generation) {
        generation = audio.generation;
        random = 0x912ac37u + audio.track + generation;
        clip = -1;
        cooldown = 0;
        begin = 0;
    }
    if (clip < 0 || audio.beat >= begin + clips[clip].beats) {
        int old = clip;
        if (old >= 0) begin += clips[old].beats;
        next_random();
        if (old < 0) {
            clip = audio.track % 2;
        } else if (cooldown == 0 && (audio.energy > .53f || (audio.energy > .20f && random%3 == 0))) {
            clip = (random & 1) ? 3 : 5;
            cooldown = 2;
        } else {
            constexpr int quiet[] = {0, 1, 2};
            constexpr int energetic[] = {1, 2, 4};
            const int* pool = audio.energy > .45f ? energetic : quiet;
            int index = random % 3;
            clip = pool[index] == old ? pool[(index+1)%3] : pool[index];
            if (cooldown) --cooldown;
        }
        frame.from = frame.ms;
        ESP_LOGI("dance", "track=%u bpm=%.1f beat=%.2f clip=%d beats=%d energy=%.2f",
                 audio.track+1, audio.bpm, audio.beat, clip, clips[clip].beats, audio.energy);
    }
    const float phase = std::max(0.f, audio.beat-begin);
    const auto& motion = clips[clip];
    frame.ms = sample_time(motion,phase);
    const float fade = std::min(1.f, phase / 0.5f);
    frame.mix = fade*fade*(3-2*fade);
    return frame;
}
