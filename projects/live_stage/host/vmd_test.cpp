#include "demo.h"
#include "dance_clock.h"
#include "stage_assets.h"
extern "C" size_t demo_face_cache_bytes(void);
#include "stage_fx.h"
#include "stage_rhythm.h"
#include "stage_vmd.h"

#include <algorithm>
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>

namespace {

std::vector<uint8_t> read_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "Failed to open %s\n", path);
        exit(1);
    }
    fseek(f, 0, SEEK_END);
    const long sz = ftell(f);
    rewind(f);
    assert(sz > 0);
    std::vector<uint8_t> buf((size_t)sz);
    assert(fread(buf.data(), 1, buf.size(), f) == buf.size());
    fclose(f);
    return buf;
}

std::vector<uint8_t> read_asset(const char *dir, const char *name) {
    char path[512];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    return read_file(path);
}

/* Stereo 48 kHz 10 ms block: center-panned formant vocal over 120 BPM kick. */
void synth_vocal_beat(int16_t *pcm, int block, float vowel_f1, float vowel_f2) {
    for (int j = 0; j < 480; ++j) {
        const double t = (block * 480 + j) / 48000.0;
        const double age = fmod(t * 2.0, 1.0) * 0.5;
        const double kick = 9500.0 * exp(-age * 32.0) * sin(377.0 * age);
        const double syl = 0.55 + 0.45 * sin(2.0 * 3.14159265 * 2.5 * t);
        const double vocal = syl * (7000.0 * sin(2.0 * 3.14159265 * vowel_f1 * t) +
                                    5500.0 * sin(2.0 * 3.14159265 * vowel_f2 * t));
        const int16_t s = (int16_t)(kick + vocal);
        pcm[2 * j] = s;
        pcm[2 * j + 1] = s;
    }
}

size_t diff_pixels(const uint16_t *a, const uint16_t *b, int y0, int y1) {
    size_t diff = 0;
    for (int y = y0; y <= y1; ++y) {
        for (int x = 140; x < 340; ++x) {
            if (a[y * 480 + x] != b[y * 480 + x]) ++diff;
        }
    }
    return diff;
}

// Freeze motion, background and blink/idle clocks before comparing mouths.
// Comparing two stage_vmd_step calls with different dt also counts arm motion.
size_t fixed_pose_diff(uint16_t *a, uint16_t *b, const uint16_t *bg, bool use_track, bool blink = false) {
    constexpr unsigned pose = 25000;
    constexpr size_t bytes = 480 * 480 * sizeof(uint16_t);
    demo_controls(true, .5f, 0, 0, false);
    for (int i = 0; i < 15; ++i) {
        memcpy(a, bg, bytes);
        assert(demo_step(a, pose, pose, 1.f, 1.f / 30));
    }
    auto draw = [&](uint16_t *fb, bool open) {
        demo_reset_motion();
        memcpy(fb, bg, bytes);
        demo_controls(true, .5f, !use_track && open ? .95f : 0.f, 0, false);
        if (use_track) {
            uint8_t cue[] = {'S','N','G','1', static_cast<uint8_t>(open && !blink ? 255 : 0),
                             0, 128, static_cast<uint8_t>(open && blink ? 255 : 0), 0};
            assert(demo_singing_at(cue, sizeof(cue), 0));
        }
        assert(demo_step(fb, pose, pose, 1.f, 0.f));
    };
    draw(a, false);
    draw(b, false);
    assert(memcmp(a, b, bytes) == 0);
    draw(b, true);
    // The taller concert rig places its eyes above the original 95px cutoff.
    // A frozen cue must change only a compact region of the upper body.
    int x0 = 480, x1 = -1, y0 = 480, y1 = -1;
    size_t count = 0;
    for (int i = 0; i < 480*480; ++i) {
        if (a[i] == b[i]) continue;
        x0 = std::min(x0, i % 480);
        x1 = std::max(x1, i % 480);
        y0 = std::min(y0, i / 480);
        y1 = std::max(y1, i / 480);
        ++count;
    }
    if (count) {
        printf("fixed %s changed (%d,%d)-(%d,%d)\n", blink ? "blink" : "mouth", x0, y0, x1, y1);
        assert(x0 >= 140 && x1 < 340 && y1 <= 215);
        assert(x1 - x0 < 110 && y1 - y0 < 65);
    }
    return count;
}

}  // namespace

int main(int argc, char **argv) {
    assert(argc >= 3);
    const char *hand_path = nullptr;
    const bool preview = argc == 7 && !strcmp(argv[3], "--preview");
    const bool check_pack = preview || (argc == 6 && !strcmp(argv[3], "--check-pack"));
    if (check_pack && strcmp(argv[5], "-")) hand_path = argv[5];
    bool expect_mouth = false;
    bool expect_blink = false;
    for (int i = 4; !check_pack && i < argc; ++i) {
        if (strcmp(argv[i], "--expect-mouth") == 0) expect_mouth = true;
        else if (strcmp(argv[i], "--expect-blink") == 0) expect_blink = true;
        else if (strcmp(argv[i], "--hand-atlas") == 0 && i + 1 < argc) hand_path = argv[++i];
        else return 2;
    }
    const char *primary_path = argv[1];
    const char *vmd_dir = argv[2];

    const auto scene = read_file(primary_path);
    const bool primary_rig = scene.size() >= 4 && memcmp(scene.data(), "RIG2", 4) == 0;
    const auto dance = read_asset(vmd_dir, "dance.bin");
    const auto extra = read_asset(vmd_dir, "extra.bin");
    const auto fingers = read_asset(vmd_dir, "fingers.bin");
    const auto idle_vrma = read_asset(vmd_dir, "idle_vrma.bin");

    if (check_pack) {
        demo_stage_art_only();
        if (!demo_init(scene.data(), scene.size(), dance.data(), dance.size()) ||
            !demo_extra(extra.data(), extra.size()) ||
            !demo_fingers(fingers.data(), fingers.size()) ||
            !demo_idle_clips(idle_vrma.data(), idle_vrma.size())) return 1;
        std::vector<uint8_t> hands;
        if (hand_path) {
            hands = read_file(hand_path);
            if (!demo_hand_atlas(hands.data(), hands.size())) return 1;
        }
        const size_t primary_cache = demo_face_cache_bytes();
        size_t second_cache = 0;
        std::vector<uint8_t> role;
        if (strcmp(argv[4], "-")) {
            role = read_file(argv[4]);
            if (!demo_attach_role(role.data(), role.size()) || !demo_select_role(true)) return 1;
            second_cache = demo_face_cache_bytes();
            if (!demo_select_role(false)) return 1;
        }
        if (preview) {
            const auto bg = read_asset(vmd_dir, "live_stage.bg");
            static uint16_t frame[480 * 480];
            if (bg.size() <= 8 || !stage_asset_inflate(bg.data() + 8, bg.size() - 8,
                    reinterpret_cast<uint8_t *>(frame), sizeof(frame))) return 1;
            demo_set_overlay_bg(true);
            const auto ms = static_cast<uint32_t>(strtoul(argv[6], nullptr, 10));
            demo_controls(true, ms / 500.f, 0.f, 0.f, false);
            if (!demo_step(frame, ms, ms, 1.f, 1.f / 30)) return 1;
            FILE *out = fopen("frame.rgb565", "wb");
            if (!out || fwrite(frame, sizeof(frame), 1, out) != 1 || fclose(out)) return 1;
        }
        printf("K2D_CACHE {\"primary\":%zu,\"secondary\":%zu}\n", primary_cache, second_cache);
        return 0;
    }

    assert(demo_init(scene.data(), scene.size(), dance.data(), dance.size()));
    assert(demo_extra(extra.data(), extra.size()));
    assert(demo_fingers(fingers.data(), fingers.size()));
    std::vector<uint8_t> hands;
    if (hand_path) {
        hands = read_file(hand_path);
        assert(demo_hand_atlas(hands.data(), hands.size()));
    }
    assert(demo_idle_clips(idle_vrma.data(), idle_vrma.size()));

    stage_vmd_init(0);
    assert(stage_vmd_bank_index() == 0);
    // Check the actual library selector across seeds and simulated render rates.
    for (unsigned seed = 1; seed <= 16; ++seed) {
        for (int samples : {8, 20}) {
            DanceClock clock(true, seed);
            unsigned previous = 4;
            for (int i = 0; i <= 48*samples; ++i) {
                float beat = float(i)/samples;
                bool fast = beat >= 18 && beat < 34;
                float level = i == 7*samples ? 1.f : .12f;
                auto pose = clock.update({0, 1, beat, level, fast ? 144.f : 96.f}, 0);
                unsigned selected = pose.ms/20000;
                if (i && i%(8*samples)) assert(selected == previous);
                if (beat < 24 || beat >= 40) assert(selected == 1 || selected == 3);
                if (beat >= 24 && beat < 34) assert(selected == 0 || selected == 2 || selected == 4 || selected == 5);
                previous = selected;
            }
            assert(clock.update({2, 2, 0, .1f, 90, true}, 0).ms/20000 == 2);
            auto resumed = clock.update({2, 2, 8, .1f, 90}, 0);
            assert(resumed.ms/20000 == 1 || resumed.ms/20000 == 3);
            DanceClock energy(true, seed);
            auto first = energy.update({1, 1, 0, .85f, 120}, 0).ms/20000;
            auto next = energy.update({1, 1, 8, .85f, 120}, 0).ms/20000;
            assert(first != next && first != 1 && first != 3 && next != 1 && next != 3);
        }
    }

    /* 1. Verify rhythm + vocal formant detection on stereo 48 kHz PCM. */
    stage_rhythm_t r;
    stage_rhythm_init(&r);
    int16_t pcm[960];
    unsigned max_vocal = 0;
    unsigned max_round = 0;
    unsigned max_wide = 0;
    for (int b = 0; b < 600; ++b) {
        /* First 3s: [u/o] low formant (450 Hz + 850 Hz); next 3s: [i/e] high formant (350 Hz + 2200 Hz). */
        const bool high_vowel = (b >= 300);
        synth_vocal_beat(pcm, b, high_vowel ? 350.0f : 450.0f, high_vowel ? 2200.0f : 850.0f);
        stage_rhythm_update(&r, pcm, 480, b);
        if (b >= 40 && r.vocal_level > max_vocal) max_vocal = r.vocal_level;
        if (b >= 40 && !high_vowel && r.vocal_round > max_round) max_round = r.vocal_round;
        if (b >= 340 && high_vowel && r.vocal_wide > max_wide) max_wide = r.vocal_wide;
    }
    printf("vmd_test rhythm: beat=%u period=%.2f vocal_max=%u round_max=%u wide_max=%u\n",
           r.beat_index, r.period_blocks, max_vocal, max_round, max_wide);
    assert(r.beat_index >= 10u);
    assert(max_vocal >= 80u);
    assert(max_round >= 60u);
    assert(max_wide >= 140u);

    /* 2. Prepare stage backdrop & verify overlay rendering across idle + dance + lip-sync. */
    static uint16_t bg[480 * 480];
    static uint16_t graded[480 * 480];
    static uint16_t fb_a[480 * 480];
    static uint16_t fb_b[480 * 480];
    for (int i = 0; i < 480 * 480; ++i) bg[i] = 0x1084u;
    stage_fx_theme(graded, bg, 1);

    stage_fx_state_t fx = {};
    fx.bt_level = 0.65f;
    fx.beat = 0.8f;

    /* Idle VRMA frame */
    stage_fx_draw_backdrop(fb_a, bg, 1.0f, &fx);
    const float ax0 = stage_vmd_step(false, 50.0f, -1.0f, 0.0f, 0.0f, 0.0f, 0.5f, 0.0f, false, 0.05f, fb_a);
    stage_fx_draw_foreground(fb_a, 1.0f, ax0, 240.0f, &fx);
    assert(ax0 > 180.0f && ax0 < 300.0f);
    assert(diff_pixels(fb_a, bg, 100, 400) > 5000);

    const size_t mouth_diff = fixed_pose_diff(fb_a, fb_b, bg, primary_rig);
    printf("vmd_test primary %s vocal diff pixels=%zu\n", primary_rig ? "RIG2" : "EMS1", mouth_diff);
    if (!primary_rig || expect_mouth) assert(mouth_diff > 15);

    // First selection is automatic. Request a known bank before testing manual cycling.
    stage_vmd_init(5);
    stage_vmd_next_bank();
    /* 3. Verify six-bank cycling & distinct dance frames. */
    uint16_t bank_hashes[6][480 * 480 / 480];
    for (unsigned bank = 0; bank < 6; ++bank) {
        assert(stage_vmd_bank_index() == bank);
        stage_fx_draw_backdrop(fb_a, bg, 3.0f, &fx);
        stage_vmd_step(true, 50.0f, 12.5f + bank * 2.0f, 0.8f, 0.4f, 0.2f, 0.7f, 0.0f, bank == 1, 0.05f, fb_a);
        for (int y = 0; y < 480; ++y) bank_hashes[bank][y] = fb_a[y * 480 + 240];
        stage_vmd_next_bank();
    }
    assert(stage_vmd_bank_index() == 0);
    assert(memcmp(bank_hashes[0], bank_hashes[1], sizeof(bank_hashes[0])) != 0);

    /* 4. Verify 360-degree yaw rotation slices render cleanly. */
    const float yaws[] = {0.0f, 22.5f, 90.0f, 180.0f, -90.0f, -22.5f};
    for (float yaw : yaws) {
        stage_fx_draw_backdrop(fb_a, bg, 4.0f, &fx);
        const float ax = stage_vmd_step(true, 50.0f, 16.0f, 0.6f, 0.3f, 0.0f, 0.5f, yaw, false, 0.04f, fb_a);
        assert(ax > 120.0f && ax < 360.0f);
        assert(diff_pixels(fb_a, bg, 100, 400) > 4000);
    }

    /* 5. Optional RIG2 canonical pipeline verification via identical stage_app demo_init entry. */
    if (argc >= 4) {
        const auto rig2 = read_file(argv[3]);
        // Invalid input must not displace the primary or consume the second slot.
        assert(!demo_select_role(true));
        assert(!demo_attach_role(rig2.data(), 8));
        assert(!demo_select_role(true));
        assert(demo_select_role(false));
        assert(demo_attach_role(rig2.data(), rig2.size()));
        assert(!demo_attach_role(rig2.data(), rig2.size()));
        // Same fixed pose must show two distinct portraits, then restore the first.
        if (primary_rig && scene != rig2) {
            auto draw_role = [&](bool alternate, uint16_t *fb) {
                assert(demo_select_role(alternate));
                demo_reset_motion();
                demo_controls(true, .5f, 0.f, 0.f, false);
                memcpy(fb, bg, sizeof(bg));
                assert(demo_step(fb, 25000, 25000, 1.f, 0.f));
            };
            draw_role(false, fb_a);
            draw_role(true, fb_b);
            assert(diff_pixels(fb_a, fb_b, 80, 420) > 500);
            draw_role(false, fb_b);
            assert(memcmp(fb_a, fb_b, sizeof(fb_a)) == 0);
            puts("RIG2 primary / alternate / primary fixed pose passed");
        }
        for (int i = 0; i < 120; ++i) {
            const unsigned current_bank = stage_vmd_bank_index();
            assert(demo_select_role((i & 1) == 0));
            assert(stage_vmd_bank_index() == current_bank);
            stage_fx_draw_backdrop(fb_a, bg, 4.5f, &fx);
            stage_vmd_step(true, 50.0f, 1.0f+i/15.f, .5f, .5f, .3f, .3f,
                           0.f, false, 1.f/30.f, fb_a);
            assert(diff_pixels(fb_a, bg, 80, 420) > 4000);
        }
        puts("120 live switches passed");
        assert(demo_select_role(true)); // Reinitialize with the companion active.
        assert(demo_init(rig2.data(), rig2.size(), dance.data(), dance.size()));
        assert(demo_extra(extra.data(), extra.size()));
        assert(demo_idle_clips(idle_vrma.data(), idle_vrma.size()));
        stage_vmd_init(0);
        stage_fx_draw_backdrop(fb_a, bg, 5.0f, &fx);
        const float rx0 = stage_vmd_step(false, 50.0f, -1.0f, 0.0f, 0.0f, 0.0f, 0.5f, 0.0f, false, 0.05f, fb_a);
        assert(rx0 > 180.0f && rx0 < 300.0f);
        assert(diff_pixels(fb_a, bg, 80, 420) > 4000);

        const size_t rig2_mouth_diff = fixed_pose_diff(fb_a, fb_b, bg, true);
        printf("vmd_test RIG2 SNG1 diff pixels=%zu\n", rig2_mouth_diff);
        if (expect_mouth) assert(rig2_mouth_diff > 15);
        if (expect_blink) {
            // The SNG1 accent closes the eyes independently of the mouth.
            const size_t blink_diff = fixed_pose_diff(fb_a, fb_b, bg, true, true);
            printf("vmd_test RIG2 blink diff pixels=%zu\n", blink_diff);
            assert(blink_diff > 15);
        }

        for (float yaw : {0.0f, 35.0f, 90.0f, 135.0f, 180.0f, -125.0f, -45.0f}) {
            stage_fx_draw_backdrop(fb_a, bg, 6.0f, &fx);
            const float rx = stage_vmd_step(true, 50.0f, 8.5f, 0.7f, 0.4f, 0.2f, 0.6f, yaw, false, 0.04f, fb_a);
            assert(rx > 120.0f && rx < 360.0f);
            assert(diff_pixels(fb_a, bg, 80, 420) > 4000);
        }
        printf("vmd_test RIG2 canonical pipeline check passed (%zu bytes)\n", rig2.size());
    }

    puts("stage_vmd_test: all checks passed");
    return 0;
}
