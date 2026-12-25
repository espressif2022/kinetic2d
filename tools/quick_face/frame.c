/*
 * Minimal headless host renderer for EMS1 bundles used by tools/quick_face.
 *
 * Links exclusively against emote::motion + libm (no external zlib/stage deps).
 *
 * Modes:
 *   1. Single-frame RGB565 dump:
 *      rig_frame <file.ems1> <clip> <ms> <angle|skin:angle> <out.rgb565> [talk] [px py pressed]
 *
 *   2. Persistent streaming server ("live"):
 *      rig_frame <file.ems1> 0 0 0 live
 *      Reads lines from stdin:
 *        <px> <py> <pressed> <talk> <elapsed_ms> [clip] [angle] [cx] [skin|-]
 *      Writes 480x480 RGB565 frame (460800 bytes) to stdout per line.
 */
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "emote_motion.h"
#include "emote_motion/widget/em_scene_loader.h"
#include "emote_motion/widget/em_scene_player.h"

#define SIDE 480

static uint16_t fb[SIDE * SIDE];

static bool draw_frame(em_scene_player_t *p, em_canvas_t *canvas) {
    /* Soft neutral studio backdrop (RGB565 0xEF5C ≈ #ECEAE4). */
    for (size_t i = 0; i < (size_t)SIDE * SIDE; ++i) {
        fb[i] = 0xef5c;
    }
    if (em_canvas_begin_frame(canvas, fb, SIDE) != ESP_OK) return false;
    esp_err_t err = em_scene_player_draw(p, canvas);
    em_canvas_end_frame(canvas);
    return err == ESP_OK;
}

static uint8_t *read_file_all(const char *path, size_t *out_size) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long len = ftell(f);
    if (len <= 0 || fseek(f, 0, SEEK_SET) != 0) { fclose(f); return NULL; }
    uint8_t *buf = (uint8_t *)malloc((size_t)len);
    if (!buf) { fclose(f); return NULL; }
    if (fread(buf, 1, (size_t)len, f) != (size_t)len) {
        free(buf);
        fclose(f);
        return NULL;
    }
    fclose(f);
    *out_size = (size_t)len;
    return buf;
}

static esp_err_t activate_angle_spec(em_scene_bundle_t *bundle, const char *spec,
                                     const em_scene_asset_t **out_asset) {
    const char *colon = strchr(spec, ':');
    if (colon) {
        size_t slen = (size_t)(colon - spec);
        char skin[32];
        if (slen >= sizeof(skin)) slen = sizeof(skin) - 1;
        memcpy(skin, spec, slen);
        skin[slen] = '\0';
        return em_scene_bundle_activate_skin_angle(bundle, skin, strtof(colon + 1, NULL), out_asset);
    }
    return em_scene_bundle_activate_angle(bundle, strtof(spec, NULL), out_asset);
}

int main(int argc, char **argv) {
    if (argc < 6) {
        fprintf(stderr, "usage: rig_frame <ems1> <clip> <ms> <angle|skin:angle> <out|live> [talk] [px py pressed]\n");
        return 1;
    }
    const char *ems_path = argv[1];
    int clip = atoi(argv[2]);
    int ms = atoi(argv[3]);
    const char *angle_spec = argv[4];
    const char *out_spec = argv[5];
    const bool live = strcmp(out_spec, "live") == 0;

    /* Preserve binary output channel while routing emote_motion host logs to stderr. */
    FILE *bin_out = NULL;
    if (live || strcmp(out_spec, "-") == 0) {
        int out_fd = dup(STDOUT_FILENO);
        if (out_fd < 0 || dup2(STDERR_FILENO, STDOUT_FILENO) < 0) return 6;
        bin_out = fdopen(out_fd, "wb");
        if (!bin_out) { close(out_fd); return 6; }
    }

    size_t blob_size = 0;
    uint8_t *blob = read_file_all(ems_path, &blob_size);
    if (!blob) {
        fprintf(stderr, "rig_frame: failed to read %s\n", ems_path);
        return 2;
    }

    em_scene_bundle_t *bundle = NULL;
    if (em_scene_bundle_open(blob, blob_size, &bundle) != ESP_OK || !bundle) {
        fprintf(stderr, "rig_frame: failed to open EMS1 bundle\n");
        free(blob);
        return 2;
    }

    const em_scene_asset_t *asset = NULL;
    if (activate_angle_spec(bundle, angle_spec, &asset) != ESP_OK || !asset) {
        fprintf(stderr, "rig_frame: failed to activate view %s\n", angle_spec);
        em_scene_bundle_close(bundle);
        free(blob);
        return 3;
    }

    em_canvas_t *canvas = em_canvas_create(SIDE, SIDE);
    if (!canvas) {
        em_scene_bundle_close(bundle);
        free(blob);
        return 3;
    }

    em_scene_player_t player = {0};
    if (em_scene_player_init(&player, em_canvas_display(canvas), asset) != ESP_OK) {
        em_canvas_destroy(canvas);
        em_scene_bundle_close(bundle);
        free(blob);
        return 3;
    }

    int rc = 0;
    if (em_scene_player_set_view(&player, 240.0f, 240.0f, 1.0f) != ESP_OK) {
        rc = 4;
        goto cleanup;
    }
    if (clip >= 0 && asset->actions && (unsigned)clip < asset->actions->clip_count) {
        if (em_scene_player_set_layer_clip(&player, 0, (uint16_t)clip, 0) != ESP_OK) {
            rc = 4;
            goto cleanup;
        }
    }

    if (live) {
        char line[256];
        int cur_clip = clip;
        float cur_angle = 0.0f;
        char cur_skin[32] = "";
        if (em_action_advance_us(&player.action_rt, player.action_rt.last_now_us) != ESP_OK) {
            rc = 4;
            goto cleanup;
        }
        while (fgets(line, sizeof(line), stdin)) {
            float px = 240.0f, py = 240.0f, talk = 0.0f, req_angle = cur_angle, req_cx = 240.0f;
            int pressed = 0, elapsed = 0, req_clip = cur_clip;
            char req_skin_raw[32] = "-";
            int n = sscanf(line, "%f %f %d %f %d %d %f %f %31s",
                           &px, &py, &pressed, &talk, &elapsed, &req_clip, &req_angle, &req_cx, req_skin_raw);
            if (n < 5) break;

            const char *req_skin = (n >= 9 && strcmp(req_skin_raw, "-") != 0) ? req_skin_raw : "";
            bool need_view = (n >= 7 && fabsf(req_angle - cur_angle) > 0.01f) ||
                             (n >= 9 && strcmp(req_skin, cur_skin) != 0);
            if (need_view) {
                const em_scene_asset_t *next_asset = NULL;
                if (em_scene_bundle_prepare_skin_angle(bundle, req_skin, req_angle, &next_asset) == ESP_OK &&
                    next_asset) {
                    if (next_asset != player.asset) {
                        em_scene_player_t next_player = {0};
                        if (em_scene_player_prepare_view(&next_player, &player, next_asset) == ESP_OK) {
                            em_scene_player_deinit(&player);
                            player = next_player;
                            asset = next_asset;
                            em_scene_bundle_finish_view(bundle, true);
                        } else {
                            em_scene_bundle_finish_view(bundle, false);
                        }
                    } else {
                        em_scene_bundle_finish_view(bundle, true);
                    }
                    cur_angle = req_angle;
                    snprintf(cur_skin, sizeof(cur_skin), "%s", req_skin);
                }
            }
            if (n >= 8) {
                em_scene_player_set_view(&player, req_cx, 240.0f, 1.0f);
            }
            if (n >= 6 && req_clip >= 0 && req_clip != cur_clip &&
                asset->actions && (unsigned)req_clip < asset->actions->clip_count) {
                if (em_scene_player_set_layer_clip(&player, 0, (uint16_t)req_clip, 0) == ESP_OK) {
                    cur_clip = req_clip;
                }
            }
            em_scene_player_set_pointer(&player, px, py, pressed != 0);
            em_scene_player_set_talk_level(&player, talk);
            if (elapsed == 0) {
                if (em_scene_player_advance(&player, 0.001f) != ESP_OK) { rc = 4; goto cleanup; }
            }
            while (elapsed > 0) {
                int step = elapsed < 20 ? elapsed : 20;
                if (em_scene_player_advance(&player, step * 0.001f) != ESP_OK) { rc = 4; goto cleanup; }
                elapsed -= step;
            }
            if (em_scene_player_commit(&player) != ESP_OK || !draw_frame(&player, canvas)) {
                rc = 5;
                goto cleanup;
            }
            if (fwrite(fb, sizeof(fb), 1, bin_out) != 1 || fflush(bin_out) != 0) {
                rc = 6;
                goto cleanup;
            }
        }
        goto cleanup;
    }

    if (argc >= 7) {
        em_scene_player_set_talk_level(&player, strtof(argv[6], NULL));
    }
    if (argc >= 10) {
        em_scene_player_set_pointer(&player, strtof(argv[7], NULL), strtof(argv[8], NULL),
                                    atoi(argv[9]) != 0);
    }
    if (em_action_advance_us(&player.action_rt, player.action_rt.last_now_us) != ESP_OK) {
        rc = 4;
        goto cleanup;
    }
    if (ms <= 0) {
        if (em_scene_player_advance(&player, 0.001f) != ESP_OK) { rc = 4; goto cleanup; }
    }
    while (ms > 0) {
        int step = ms < 20 ? ms : 20;
        if (em_scene_player_advance(&player, step * 0.001f) != ESP_OK) { rc = 4; goto cleanup; }
        ms -= step;
    }
    if (em_scene_player_commit(&player) != ESP_OK || !draw_frame(&player, canvas)) {
        rc = 5;
        goto cleanup;
    }

    FILE *out = bin_out ? bin_out : fopen(out_spec, "wb");
    if (!out) { rc = 6; goto cleanup; }
    if (fwrite(fb, sizeof(fb), 1, out) != 1 || fflush(out) != 0) rc = 6;
    if (out != bin_out && fclose(out) != 0) rc = 6;

cleanup:
    if (bin_out && fclose(bin_out) != 0 && rc == 0) rc = 6;
    em_scene_player_deinit(&player);
    em_canvas_destroy(canvas);
    em_scene_bundle_close(bundle);
    free(blob);
    return rc;
}
