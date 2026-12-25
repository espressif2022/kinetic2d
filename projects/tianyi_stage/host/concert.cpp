#include "demo.h"
#include "stage_fx.h"
#include "stage_assets.h"
#include <cstring>
#include <iterator>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

static std::vector<uint8_t> load(const std::string &path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        std::fprintf(stderr, "Cannot read %s\n", path.c_str());
        std::exit(1);
    }
    return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}

int main(int argc, char **argv) {
    if (argc != 3) {
        std::fprintf(stderr, "Usage: stage_concert ACTOR.rig2 SHOW_DIR < controls.txt > frames.rgb565\n");
        return 2;
    }
    std::string dir = std::string(argv[2]) + "/";
    auto rig = load(argv[1]), dance = load(dir + "motion.bin"), lips = load(dir + "voice.bin");
    auto backdrop = load(dir + "garden.bg"), palms = load(dir + "palms.bin");
    static uint16_t frame[480 * 480], bg[480 * 480];
    demo_stage_art_only();
    uint32_t bytes = 0;
    if (backdrop.size() < 8 || std::memcmp(backdrop.data(), "ZBG1", 4))
        return 1;
    std::memcpy(&bytes, backdrop.data() + 4, sizeof(bytes));
    if (bytes != sizeof(bg) || !stage_asset_inflate(backdrop.data() + 8, backdrop.size() - 8,
                                                    reinterpret_cast<uint8_t *>(bg), sizeof(bg)))
        return 1;
    if (!demo_init(rig.data(), rig.size(), dance.data(), dance.size()) ||
        !demo_hand_atlas(palms.data(), palms.size()))
        return 1;
    demo_set_overlay_bg(true);
    float zoom, focus, yaw, left, right;
    unsigned tick;
    // Each input row selects a motion/voice frame, camera, yaw and two grip strengths.
    int fields;
    while ((fields = std::scanf("%u%f%f%f%f%f", &tick, &zoom, &focus, &yaw, &left, &right)) == 6) {
        if (tick >= 600 || !std::isfinite(yaw))
            return 2;
        float t = tick / 30.f;
        auto ms = (tick * 1000 + 15) / 30;
        if (!demo_camera(zoom, focus))
            return 1;
        demo_controls(true, t * 2, 0, yaw * 0.0174532925f, false);
        if (!demo_singing_at(lips.data(), lips.size(), ms))
            return 1;
        for (int i = 0; i < 2; ++i) {
            float grip = i ? right : left;
            float curls[] = {.35f + .6f * grip, .85f * grip, grip, grip, grip};
            if (!demo_hand_input(i, curls))
                return 1;
        }
        stage_fx_state_t fx = {};
        fx.actor_x = 240;
        fx.beat = std::exp(-4.f * (2 * t - std::floor(2 * t)));
        fx.bt_level = .35f;
        stage_fx_draw_backdrop(frame, bg, t, &fx);
        if (!demo_step(frame, ms, ms, 1.f, 1.f / 30))
            return 1;
        stage_fx_draw_foreground(frame, t, demo_actor_x(), 240, &fx);
        if (std::fwrite(frame, 1, sizeof(frame), stdout) != sizeof(frame))
            return 1;
    }
    return fields == EOF && !std::ferror(stdin) && !std::fflush(stdout) ? 0 : 1;
}
