/* Offline replay of the packaged scene, without LVGL or Bluetooth transport. */
#include "stage_assets.h"
#include "stage_dance.h"
#include "stage_fx.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

static uint16_t original[480*480], backdrop[480*480], frame[480*480];

static void *load(const char *name, size_t *size) {
    FILE *f = fopen(name, "rb");
    if (!f) { perror(name); exit(1); }
    assert(fseek(f, 0, SEEK_END) == 0);
    long length = ftell(f);
    assert(length > 8);
    *size = (size_t)length;
    rewind(f);
    void *data = malloc(*size);
    assert(data && fread(data, 1, *size, f) == *size);
    fclose(f);
    return data;
}

int main(int argc, char **argv) {
    if (argc != 2) return 2;
    size_t size;
    uint8_t *bg = load("wardrobe/live_stage.bg", &size);
    assert(stage_asset_inflate(bg+8, size-8, (uint8_t *)original, sizeof(original)));
    free(bg);
    void *data = load("wardrobe/tianyi_live.ems1", &size);
    stage_ems1_t *rig = stage_ems1_open(data, size);
    assert(rig);
    assert(!stage_ems1_next_skin(rig, 0));
    FILE *out = fopen(argv[1], "wb");
    assert(out);
    stage_dance_t dance;
    stage_dance_init(&dance, 123);
    stage_fx_state_t fx = {0};
    for (int i = 0; i < 700; ++i) {
        if (i == 0 || i == 300 || i == 500)
            stage_fx_theme(backdrop, original, i == 0 ? 0 : i == 300 ? 1 : 2);
        float t = i / 25.f;
        const char *last = dance.action;
        const stage_dance_input_t in = {
            .active = true, .beat_index = (unsigned)i * 2 / 25,
            .beat_phase = ((i * 2) % 25) / 25.f, .period_blocks = 50,
            .level = i < 300 ? .32f : .72f, .confidence = 1.f,
        };
        float dt = stage_dance_step(&dance, rig, &in, .04f);
        if (last != dance.action) fprintf(stderr, "%.2f %s\n", t, dance.action);
        assert(stage_ems1_step(rig, dt));
        stage_ems1_camera(rig, t >= 5, .04f);
        fx.actor_x = STAGE_CENTER_X + stage_ems1_channel_value(rig, "stage_x");
        fx.beat = dance.beat_env;
        fx.bt_level = in.level;
        stage_fx_draw_backdrop(frame, backdrop, t, &fx);
        assert(stage_ems1_render(rig, frame, 480, 480, STAGE_CENTER_X, STAGE_CENTER_Y));
        stage_fx_draw_live_star(frame, rig);
        stage_fx_draw_foreground(frame, t, fx.actor_x, STAGE_CENTER_Y, &fx);
        assert(fwrite(frame, 1, sizeof(frame), out) == sizeof(frame));
    }
    assert(fclose(out) == 0);
    stage_ems1_close(rig);
    free(data);
    return 0;
}
