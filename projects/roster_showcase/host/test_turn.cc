#include <cstring>
#include "emote_motion/widget/em_scene_player.h"
#include <algorithm>
#include <cassert>
#include <fstream>
#include <iterator>
#include <vector>
#include <cstdio>
#include "emote_motion.h"
#include "emote_motion/widget/em_scene_loader.h"
#include "../main/stage_turn.h"

static void TestReturn() {
    StageTurn turn;
    turn.BeginDrag(1000, 350);
    turn.SetDragOffset(20);
    turn.Release(2000);
    assert(!turn.AdvanceReturn(67000));
    assert(turn.Yaw() == 0);
    turn.BeginDrag(68000, turn.Yaw());
    turn.SetDragOffset(-100);
    turn.Release(70000);
    assert(!turn.AdvanceReturn(205000));
    assert(turn.Yaw() == 305);
    assert(turn.AdvanceReturn(340000));
    assert(turn.Yaw() == 350 && turn.PausedUs(340000) == 339000);
    turn.Reset();
    turn.BeginDrag(400000, 90);
    turn.Release(400001);
    assert(turn.AdvanceReturn(400001) && turn.Yaw() == 90);
}

// Reproduce a paused drag through every authored view and back to the same pose.
static void TestOrbit(em_scene_bundle_t* bundle, em_canvas_t* canvas, const char* skin) {
    const size_t demand = em_scene_bundle_skin_texture_bytes(bundle, skin);
    em_scene_loader_stats_t stats{};
    em_scene_bundle_get_stats(bundle, &stats);
    assert(demand > 0 && demand <= stats.total_raw_texture_bytes);
    em_scene_bundle_set_texture_cache_bytes(bundle, demand);
    std::vector<float> angles;
    for (uint32_t i = 0; i < em_scene_bundle_view_count(bundle); ++i) {
        if (!std::strcmp(skin, em_scene_bundle_view_skin(bundle, i)))
            angles.push_back(em_scene_bundle_view_angle(bundle, i));
    }
    std::sort(angles.begin(), angles.end());
    for (int i = 0; i < 16; ++i)
        assert(std::binary_search(angles.begin(), angles.end(), 22.5f * i));
    assert(angles.size() == 22);
    for (float angle : {11.25f, 78.75f, 101.25f, 258.75f, 281.25f, 348.75f})
        assert(std::binary_search(angles.begin(), angles.end(), angle));
    angles.push_back(0);
    em_scene_player_t players[2]{};
    auto* current = &players[0];
    auto* next = &players[1];
    const em_scene_asset_t* asset = nullptr;
    assert(em_scene_bundle_activate_skin_angle(bundle, skin, 0, &asset) == ESP_OK);
    assert(em_scene_player_init(current, em_canvas_display(canvas), asset) == ESP_OK);
    const int clip = em_scene_player_find_clip(asset, "face_smile");
    assert(clip >= 0);
    assert(em_scene_player_set_layer_clip(current, 0, clip, 0) == ESP_OK);
    for (int i = 0; i < 12; ++i) assert(em_scene_player_advance(current, .02f) == ESP_OK);
    const auto phase = current->action_rt.layers[0].elapsed_us;
    assert(phase > 0);
    std::vector<uint16_t> first, frame(480 * 480);
    for (float angle : angles) {
        if (!first.empty()) {
            assert(em_scene_bundle_prepare_skin_angle(bundle, skin, angle, &asset) == ESP_OK);
            assert(em_scene_player_prepare_view(next, current, asset) == ESP_OK);
            em_scene_player_deinit(current);
            em_scene_bundle_finish_view(bundle, true);
            std::swap(current, next);
        }
        assert(current->action_rt.layers[0].clip_idx == clip);
        assert(current->action_rt.layers[0].elapsed_us == phase);
        std::fill(frame.begin(), frame.end(), 0);
        assert(em_scene_player_commit(current) == ESP_OK);
        assert(em_canvas_begin_frame(canvas, frame.data(), 480) == ESP_OK);
        assert(em_scene_player_draw(current, canvas) == ESP_OK);
        em_canvas_end_frame(canvas);
        if (first.empty()) first = frame;
    }
    assert(first == frame);
    em_scene_bundle_get_stats(bundle, &stats);
    assert(stats.decoded_texture_bytes == demand);
    std::printf("skin %s: %zu decoded bytes\n", skin, demand);
    em_scene_player_deinit(current);
}

static void TestBundle(const char* path, em_canvas_t* canvas) {
    std::ifstream input(path, std::ios::binary);
    std::vector<unsigned char> data(std::istreambuf_iterator<char>(input), {});
    em_scene_bundle_t* bundle = nullptr;
    assert(em_scene_bundle_open(data.data(), data.size(), &bundle) == ESP_OK);
    int profiles = 0, smiles = 0;
    for (uint32_t i = 0; i < em_scene_bundle_view_count(bundle); ++i) {
        const float angle = em_scene_bundle_view_angle(bundle, i);
        if (angle == 0) TestOrbit(bundle, canvas, em_scene_bundle_view_skin(bundle, i));
        if (angle != 90 && angle != 270) continue;
        ++profiles;
        const em_scene_asset_t* asset = nullptr;
        assert(em_scene_bundle_activate_view(bundle, i, &asset) == ESP_OK);
        for (bool run : {false, true}) {
            const char* gait = run ? (angle == 90 ? "__run_r" : "__run_l")
                                   : (angle == 90 ? "__walk_r" : "__walk_l");
            const int clip = em_scene_player_find_clip(asset, gait);
            assert(clip >= 0);
            std::vector<uint16_t> frames[3];
            bool enabled = false;
            for (int pass = 0; pass < 3; ++pass) {
                em_scene_player_t player{};
                assert(em_scene_player_init(&player, em_canvas_display(canvas), asset) == ESP_OK);
                assert(em_scene_player_set_layer_clip(&player, 0, clip, 0) == ESP_OK);
                if (pass == 1) enabled = em_scene_player_set_profile_expression(&player, EM_SCENE_PROFILE_SMILE, true);
                if (pass == 2) {
                    assert(em_scene_player_set_profile_expression(&player, EM_SCENE_PROFILE_BLINK, true));
                    assert(!em_scene_player_set_profile_expression(&player, EM_SCENE_PROFILE_SMILE, false));
                }
                for (int tick = 0; tick < 10; ++tick)
                    assert(em_scene_player_advance(&player, 0.02f) == ESP_OK);
                assert(em_scene_player_commit(&player) == ESP_OK);
                frames[pass].resize(480 * 480);
                assert(em_canvas_begin_frame(canvas, frames[pass].data(), 480) == ESP_OK);
                assert(em_scene_player_draw(&player, canvas) == ESP_OK);
                em_canvas_end_frame(canvas);
                if (pass == 1 && enabled) assert(em_scene_player_set_profile_expression(&player, EM_SCENE_PROFILE_SMILE, false));
                assert(player.action_rt.layers[0].clip_idx == clip);
                em_scene_player_deinit(&player);
            }
            assert((frames[0] != frames[1]) == enabled);
            assert(frames[0] != frames[2]);
            if (enabled && !run) ++smiles;
        }
    }
    assert(profiles >= 2);
    assert(smiles == profiles);
    std::printf("%s: %d/%d profiles with animated smile\n", path, smiles, profiles);
    em_scene_bundle_close(bundle);
}

int main(int argc, char** argv) {
    TestReturn();
    assert(argc > 1);
    auto* canvas = em_canvas_create(480, 480);
    assert(canvas);
    for (int i = 1; i < argc; ++i) TestBundle(argv[i], canvas);
    em_canvas_destroy(canvas);
}
