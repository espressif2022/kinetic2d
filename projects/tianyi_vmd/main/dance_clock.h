#pragma once
#include <stdint.h>
#include "stage_bank_count.h"

struct MusicTime {
    unsigned track;
    unsigned generation;
    float beat;
    float energy;
    float bpm;
    bool manual = false;
};

struct DanceFrame {
    uint32_t ms;
    uint32_t from;
    float mix;
    unsigned bridge = 0;
    unsigned bridge_ms = 0;
};

class DanceClock {
public:
    explicit DanceClock(bool library=false, unsigned seed=1, unsigned banks=STAGE_BANK_COUNT) : library(library),bank_count(banks),random(seed?seed:1) {}
    void enable_stage_cuts() { stage_cuts = true; }
    DanceFrame update(MusicTime audio, uint32_t elapsed_ms);
private:
    unsigned generation = 0;
    bool library;
    unsigned bank_count;
    unsigned random;
    bool stage_cuts = false;
    unsigned next_random();
    DanceFrame sequence(MusicTime audio);
    unsigned bank=0, start_block=0, blocks=0, outgoing=0, recent=0;
    float level=0, average=0, tempo=120, last_beat=0, entry_strength=0;
    int clip = -1;
    int cooldown = 0;
    float begin = 0;
    DanceFrame frame{};
};
