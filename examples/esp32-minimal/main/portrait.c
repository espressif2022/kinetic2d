#include "portrait.h"
#include "emote_motion.h"
#include "emote_motion/widget/em_scene_loader.h"
#include "emote_motion/widget/em_scene_player.h"

// Keep the player off the task stack.
static em_scene_player_t player;
static em_scene_bundle_t *bundle;
static em_canvas_t *canvas;
static bool initialized;

void portrait_close(void)
{
    if (initialized) em_scene_player_deinit(&player);
    if (canvas) em_canvas_destroy(canvas);
    if (bundle) em_scene_bundle_close(bundle);
    initialized = false;
    canvas = NULL;
    bundle = NULL;
}

esp_err_t portrait_open(const uint8_t *data, size_t size)
{
    if (initialized) return ESP_ERR_INVALID_STATE;
    const em_scene_asset_t *asset = NULL;
    esp_err_t err = em_scene_bundle_open(data, size, &bundle);
    if (err != ESP_OK) return err;
    err = em_scene_bundle_activate_angle(bundle, 0, &asset);
    if (err != ESP_OK) goto fail;
    canvas = em_canvas_create(SIDE, SIDE);
    if (!canvas) { err = ESP_ERR_NO_MEM; goto fail; }
    err = em_scene_player_init(&player, em_canvas_display(canvas), asset);
    if (err != ESP_OK) goto fail;
    initialized = true;
    err = em_scene_player_set_view(&player, SIDE / 2, SIDE / 2, 1.0f);
    if (err != ESP_OK) goto fail;
    int clip = em_scene_player_find_clip(asset, "speak");
    if (clip < 0) { err = ESP_ERR_NOT_FOUND; goto fail; }
    err = em_scene_player_set_layer_clip(&player, 0, clip, 0);
    if (err == ESP_OK) return ESP_OK;
fail:
    portrait_close();
    return err;
}

esp_err_t portrait_draw(uint16_t *pixels, float dt_seconds, float level)
{
    if (!initialized) return ESP_ERR_INVALID_STATE;
    if (!pixels) return ESP_ERR_INVALID_ARG;
    em_scene_player_set_talk_level(&player, level);
    esp_err_t err = em_scene_player_advance(&player, dt_seconds);
    if (err != ESP_OK) return err;
    err = em_scene_player_commit(&player);
    if (err != ESP_OK) return err;
    for (size_t i = 0; i < PIXELS; ++i) pixels[i] = 0xef5c;
    err = em_canvas_begin_frame(canvas, pixels, SIDE); // stride in pixels
    if (err != ESP_OK) return err;
    err = em_scene_player_draw(&player, canvas);
    em_canvas_end_frame(canvas);
    return err;
}
