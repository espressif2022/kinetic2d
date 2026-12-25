#include "dance_clock.h"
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
constexpr const char *names[] = {"circulation","snow_magic","shake_it","fuwari"};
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
        recent = 0;
    }
    level += .12f * (audio.energy - level);
    average += .012f * (audio.energy - average);
    if (reset || audio.beat >= begin + blocks * 8) {
        const unsigned boundary = bank*5 + start_block + blocks;
        outgoing = frame.ms;
        if (!reset) {
            begin += blocks*8;
            if (audio.beat >= begin + 8) begin = audio.beat;
            outgoing = bank*20000 + std::min(19999u, (start_block+blocks)*4000u);
        }
        const float strength = std::max(0.f,std::min(1.f,.42f + 2.5f*(level-average) + .35f*level));
        const unsigned roll = next_random()%100;
        blocks = roll < 24+30*strength ? 1 : roll < 69+19*strength ? 2 : 4;
        // Weighted reservoir sampling over valid starts. Keep the previous bank
        // out of the pool and encourage variety without forcing a fixed order.
        float total = 0;
        const unsigned last = bank;
        for (unsigned b=0; b<4; ++b) {
            if (reset ? b != audio.track%4 : b == last) continue;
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
                frame.bridge = 1;  // Shake It 40 -> Fuwari 16
            } else if (last == 3 && boundary == 19 && bank == 0) {
                frame.bridge = 2;  // Fuwari 32 -> Circulation 8
                start_block = 1;
            }
        }
        if (frame.bridge) ESP_LOGI("library", "inertial bridge=%u", frame.bridge);
        recent = 1u << last;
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
