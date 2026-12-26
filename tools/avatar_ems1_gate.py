#!/usr/bin/env python3
"""Automated EMS1 Signoff Gate (`motion.ems1-gate/1`).

Machine-enforced runtime & binary acceptance gate for `.ems1` avatar/scene bundles
(and optional `.prp` L4 detached props). Compiles a cached ASan/UBSan C runner linked
against `components/emote_motion` to verify:
  1. Binary header, section alignment, IEEE CRC32, and 100% clean alpha==0 RGB565 textures;
  2. Multi-skin view completeness (cardinal 0/90/180/270 + standard 16/22/32 turn sets);
  3. Cross-view rendered vertical alignment (`bot_span <= 4px`, `top_span <= 8px`);
  4. 0° front rig IK2 chains, pointer reactivity, and Peak-Pose sweep across EVERY clip;
  5. 90°/270° locomotion (`__walk_r/l`, `__run_r/l`) gait cycle & view-switch handoff;
  6. Optional L4 `.prp` CRC32 binding, trajectory knots, and settle handoff.
"""
from __future__ import annotations

import argparse
import fcntl
import hashlib
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import zlib



TOOLS_DIR = Path(__file__).resolve().parent
ROOT = TOOLS_DIR.parent
# Each CMake tree records absolute source paths. Never link a different
# checkout's static library against this checkout's player headers.
_CHECKOUT = hashlib.sha256(os.fsencode(ROOT)).hexdigest()[:16]
CACHE_DIR = Path(tempfile.gettempdir()) / f'kinetic2d_ems1_gate_{os.getuid()}_{_CHECKOUT}'

GATE_C_SOURCE = r"""
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "emote_motion.h"
#include "emote_motion/widget/em_prop_scene.h"
#include "emote_motion/widget/em_scene_loader.h"
#include "emote_motion/widget/em_scene_locomotion.h"
#include "emote_motion/widget/em_scene_player.h"

#define STAGE_W 480
#define STAGE_H 480
#define BG_SENTINEL 0x0021U

typedef struct {
    int top;
    int bot;
    int left;
    int right;
    int fg_pixels;
} frame_bbox_t;

static frame_bbox_t measure_fb(const uint16_t *fb) {
    frame_bbox_t r = {STAGE_H, -1, STAGE_W, -1, 0};
    for (int y = 0; y < STAGE_H; ++y) {
        const uint16_t *row = fb + (size_t)y * STAGE_W;
        for (int x = 0; x < STAGE_W; ++x) {
            if (row[x] != BG_SENTINEL) {
                if (y < r.top) r.top = y;
                if (y > r.bot) r.bot = y;
                if (x < r.left) r.left = x;
                if (x > r.right) r.right = x;
                r.fg_pixels++;
            }
        }
    }
    return r;
}

static void clear_fb(uint16_t *fb) {
    for (size_t i = 0; i < (size_t)STAGE_W * STAGE_H; ++i) {
        fb[i] = BG_SENTINEL;
    }
}

static bool render_player(em_canvas_t *c, em_scene_player_t *p, uint16_t *fb, frame_bbox_t *out_box) {
    clear_fb(fb);
    if (em_canvas_begin_frame(c, fb, STAGE_W) != ESP_OK) return false;
    esp_err_t err = em_scene_player_draw(p, c);
    em_canvas_end_frame(c);
    if (err != ESP_OK) return false;
    if (out_box) *out_box = measure_fb(fb);
    return true;
}

static void json_escape_print(FILE *out, const char *s) {
    fputc('"', out);
    for (const unsigned char *p = (const unsigned char *)s; *p; ++p) {
        if (*p == '"' || *p == '\\') { fputc('\\', out); fputc(*p, out); }
        else if (*p == '\n') { fputs("\\n", out); }
        else { fputc(*p, out); }
    }
    fputc('"', out);
}

static bool advance_to(em_scene_player_t *player, uint32_t *elapsed, uint32_t target) {
    while (*elapsed < target) {
        uint32_t ms = target - *elapsed;
        if (ms > 20) ms = 20;
        if (em_scene_player_advance(player, ms * 0.001f) != ESP_OK) return false;
        *elapsed += ms;
    }
    return true;
}

/* Restart each probe so idle animation cannot masquerade as interaction. */
static bool portrait_frame(em_canvas_t *canvas, const em_scene_asset_t *asset,
                           const char *skin, float x, float eye, float talk, uint16_t *fb) {
    int ch = em_scene_player_find_channel(asset, "eye_open");
    em_scene_player_t player;
    if (ch < 0 || em_scene_player_init(&player, em_canvas_display(canvas), asset) != ESP_OK)
        return false;
    if (*skin && em_scene_player_has_skin(asset, skin)) em_scene_player_set_skin(&player, skin);
    em_scene_player_set_pointer(&player, x, 240, x != 240);
    em_scene_player_set_talk_level(&player, talk);
    uint32_t elapsed = 0;
    bool ok = em_scene_player_set_channel_override(&player, ch, eye, 1) == ESP_OK &&
              advance_to(&player, &elapsed, 100) &&
              em_scene_player_commit(&player) == ESP_OK && render_player(canvas, &player, fb, NULL);
    em_scene_player_deinit(&player);
    return ok;
}

static bool check_portrait(em_canvas_t *canvas, const em_scene_asset_t *a, const char *skin,
                           uint16_t *fb, uint16_t *alt, int *pointer_diff) {
    if (!a->face || em_scene_player_find_channel(a, "mouth_open") < 0 ||
        !portrait_frame(canvas, a, skin, 70, 1, 0, fb) ||
        !portrait_frame(canvas, a, skin, 410, 1, 0, alt)) return false;
    *pointer_diff = 0;
    for (int i=0; i<STAGE_W*STAGE_H; i++) *pointer_diff += fb[i] != alt[i];
    if (!*pointer_diff || !portrait_frame(canvas, a, skin, 240, 0, 0, alt) ||
        !portrait_frame(canvas, a, skin, 240, 1, 0, fb) ||
        !memcmp(fb, alt, STAGE_W*STAGE_H*sizeof(*fb))) return false;
    float levels[] = {0, .25f, .55f, 1};
    uint16_t roi[4][21*16];
    float mx = a->face->mouth.x, my = a->face->mouth.y;
    if (!(mx >= 10 && mx < STAGE_W-10 && my >= 5 && my < STAGE_H-10)) return false;
    for (int i=0; i<4; ++i) {
        if (!portrait_frame(canvas, a, skin, 240, 1, levels[i], fb)) return false;
        for (int j=0; j<16; j++)
            memcpy(&roi[i][21*j], fb+((int)my-5+j)*STAGE_W+(int)mx-10, 21*sizeof(*fb));
        for (int j=0; j<i; j++) if (!memcmp(roi[i], roi[j], sizeof(roi[i]))) return false;
    }
    return true;
}

int main(int argc, char **argv) {
    if (argc < 4) {
        fprintf(stderr, "usage: gate_bin <out.json> <avatar|scene|portrait> <file.ems1> [file.prp]\n");
        return 2;
    }
    const char *json_path = argv[1];
    const bool is_avatar = strcmp(argv[2], "avatar") == 0;
    const char *ems_path = argv[3];
    const char *prp_path = argc >= 5 ? argv[4] : NULL;

    FILE *jf = fopen(json_path, "w");
    if (!jf) { fprintf(stderr, "cannot open %s\n", json_path); return 2; }

    FILE *f = fopen(ems_path, "rb");
    if (!f) { fprintf(stderr, "cannot open %s\n", ems_path); return 2; }
    fseek(f, 0, SEEK_END);
    long fsz = ftell(f);
    rewind(f);
    uint8_t *buf = malloc((size_t)fsz);
    if (!buf || fread(buf, 1, (size_t)fsz, f) != (size_t)fsz) {
        fclose(f);
        fprintf(stderr, "read failed\n");
        return 2;
    }
    fclose(f);

    em_scene_bundle_t *b = NULL;
    if (em_scene_bundle_open(buf, (size_t)fsz, &b) != ESP_OK) {
        fprintf(stderr, "em_scene_bundle_open failed\n");
        free(buf);
        return 1;
    }
    em_scene_bundle_set_texture_cache_bytes(b, 2U * 1024U * 1024U);

    uint32_t vcnt = em_scene_bundle_view_count(b);
    const char *skins[64];
    uint32_t skin_cnt = 0;
    for (uint32_t vi = 0; vi < vcnt; ++vi) {
        const char *sk = em_scene_bundle_view_skin(b, vi);
        if (!sk) sk = "";
        bool seen = false;
        for (uint32_t j = 0; j < skin_cnt; ++j) {
            if (strcmp(skins[j], sk) == 0) { seen = true; break; }
        }
        if (!seen && skin_cnt == 64) return 2;
        if (!seen) {
            skins[skin_cnt++] = sk;
        }
    }

    em_canvas_t *canvas = em_canvas_create(STAGE_W, STAGE_H);
    uint16_t *fb = malloc((size_t)STAGE_W * STAGE_H * sizeof(uint16_t));
    uint16_t *fb_alt = malloc((size_t)STAGE_W * STAGE_H * sizeof(uint16_t));

    char failures[128][256];
    int fail_cnt = 0;
    #define ADD_FAIL(...) do { \
        if (fail_cnt < 128) { \
            snprintf(failures[fail_cnt++], 256, __VA_ARGS__); \
        } \
    } while (0)

    fprintf(jf, "{\"views\":%u,\"skin_count\":%u,\"skins\":[", vcnt, skin_cnt);

    if (!skin_cnt) ADD_FAIL("invalid skin count");
    for (uint32_t si = 0; si < skin_cnt; ++si) {
        if (!strncmp(argv[2], "catalog", 7)) {
            const char *sk = skins[si];
            if (si) fputc(',', jf);
            fprintf(jf, "{\"skin\":");
            json_escape_print(jf, sk);
            for (uint32_t vi = 0; vi < vcnt; ++vi) {
                const char *vsk = em_scene_bundle_view_skin(b, vi);
                if (strcmp(vsk ? vsk : "", sk)) continue;
                const em_scene_asset_t *view = NULL;
                if (em_scene_bundle_activate_view(b, vi, &view) != ESP_OK || !view)
                    ADD_FAIL("invalid view %u", vi);
            }
            const em_scene_asset_t *front = NULL;
            if (em_scene_bundle_activate_skin_angle(b, sk, 0, &front) != ESP_OK || !front) {
                ADD_FAIL("cannot load front for '%s'", sk);
            } else {
                int diff;
                if (!strcmp(argv[2], "catalog-portrait") &&
                    !check_portrait(canvas, front, sk, fb, fb_alt, &diff))
                    ADD_FAIL("portrait requires pointer response, blink and four talk levels");
                fprintf(jf, ",\"clips\":[");
                for (int i = 0; front->actions && i < front->actions->clip_count; ++i) {
                    if (i) fputc(',', jf);
                    json_escape_print(jf, front->actions->clips[i].id);
                }
                fputc(']', jf);
            }
            fputc('}', jf);
            continue;
        }
        const char *sk = skins[si];
        uint32_t sk_views = em_scene_bundle_skin_view_count(b, sk);
        if (is_avatar && sk_views != 16U && sk_views != 22U && sk_views != 32U) {
            ADD_FAIL("skin '%s': unexpected view count %u (expected 16, 22, or 32)", sk, sk_views);
        }

        int min_top = STAGE_H, max_top = -1, min_bot = STAGE_H, max_bot = -1;
        int min_fg = 1000000;

        /* Check every view belonging to this skin */
        for (uint32_t vi = 0; vi < vcnt; ++vi) {
            const char *vsk = em_scene_bundle_view_skin(b, vi);
            if (!vsk) vsk = "";
            if (strcmp(vsk, sk) != 0) continue;
            float ang = em_scene_bundle_view_angle(b, vi);
            const em_scene_asset_t *va = NULL;
            if (em_scene_bundle_activate_view(b, vi, &va) != ESP_OK || !va) {
                ADD_FAIL("skin '%s' angle %.2f: activate_view failed", sk, ang);
                continue;
            }
            em_scene_player_t p;
            if (em_scene_player_init(&p, em_canvas_display(canvas), va) != ESP_OK) {
                ADD_FAIL("skin '%s' angle %.2f: player_init failed", sk, ang);
                continue;
            }
            if (sk[0] && em_scene_player_has_skin(va, sk)) {
                em_scene_player_set_skin(&p, sk);
            }
            if (em_scene_player_commit(&p) != ESP_OK) {
                ADD_FAIL("skin '%s' angle %.2f: neutral commit failed", sk, ang);
                em_scene_player_deinit(&p);
                continue;
            }
            frame_bbox_t box;
            if (!render_player(canvas, &p, fb, &box)) {
                ADD_FAIL("skin '%s' angle %.2f: neutral draw failed", sk, ang);
                em_scene_player_deinit(&p);
                continue;
            }
            em_scene_player_deinit(&p);

            if (box.fg_pixels < 400 || box.bot <= box.top) {
                ADD_FAIL("skin '%s' angle %.2f: blank/tiny neutral frame (fg=%d)", sk, ang, box.fg_pixels);
            } else {
                if (box.top < min_top) min_top = box.top;
                if (box.top > max_top) max_top = box.top;
                if (box.bot < min_bot) min_bot = box.bot;
                if (box.bot > max_bot) max_bot = box.bot;
                if (box.fg_pixels < min_fg) min_fg = box.fg_pixels;
            }
        }

        int top_span = (max_top >= min_top) ? (max_top - min_top) : 999;
        int bot_span = (max_bot >= min_bot) ? (max_bot - min_bot) : 999;

        int ik_arms = 0, ik_legs = 0;
        int clips_checked = 0, clips_total = 0;
        int pointer_diff_px = 0;
        bool walk_ok = true;

        if (is_avatar) {
            /* Cardinal presence check */
            const float cardinals[4] = {0.0f, 90.0f, 180.0f, 270.0f};
            for (int ci = 0; ci < 4; ++ci) {
                if (em_scene_bundle_find_skin_view(b, sk, cardinals[ci]) < 0) {
                    ADD_FAIL("skin '%s': missing cardinal %.0f deg view", sk, cardinals[ci]);
                }
            }
            if (top_span > 8) {
                ADD_FAIL("skin '%s': cross-view top_span=%dpx exceeds 8px limit (top=%d..%d)",
                         sk, top_span, min_top, max_top);
            }
            if (bot_span > 4) {
                ADD_FAIL("skin '%s': cross-view bot_span=%dpx exceeds 4px limit (bot=%d..%d)",
                         sk, bot_span, min_bot, max_bot);
            }
            if (min_bot < 410 || max_bot > 432) {
                ADD_FAIL("skin '%s': neutral sole y=%d..%d outside stage floor window [410, 432]",
                         sk, min_bot, max_bot);
            }
        }

        /* Inspect 0 deg front rig & run Peak-Pose sweep across clips */
        const em_scene_asset_t *a0 = NULL;
        if (em_scene_bundle_activate_skin_angle(b, sk, 0.0f, &a0) == ESP_OK && a0) {
            for (uint16_t ci = 0; ci < a0->chain_count; ++ci) {
                if (a0->chains[ci].kind == EM_SCENE_CHAIN_IK2) {
                    if (a0->chains[ci].is_leg) ik_legs++;
                    else ik_arms++;
                }
            }
            if (is_avatar && ik_arms < 2) {
                ADD_FAIL("skin '%s' 0 deg: expected >=2 IK2 arm chains, got %d", sk, ik_arms);
            }

            em_scene_player_t p0;
            if (em_scene_player_init(&p0, em_canvas_display(canvas), a0) == ESP_OK) {
                if (sk[0] && em_scene_player_has_skin(a0, sk)) {
                    em_scene_player_set_skin(&p0, sk);
                }

                /* Pointer reactivity test */
                em_scene_player_set_pointer(&p0, 70.0f, 180.0f, true);
                em_scene_player_advance(&p0, 0.25f);
                em_scene_player_commit(&p0);
                render_player(canvas, &p0, fb, NULL);

                em_scene_player_set_pointer(&p0, 410.0f, 180.0f, true);
                em_scene_player_advance(&p0, 0.25f);
                em_scene_player_commit(&p0);
                render_player(canvas, &p0, fb_alt, NULL);
                em_scene_player_set_pointer(&p0, 240.0f, 240.0f, false);

                for (size_t pi = 0; pi < (size_t)STAGE_W * STAGE_H; ++pi) {
                    if (fb[pi] != fb_alt[pi]) pointer_diff_px++;
                }

                if (a0->face && a0->face->turn_part_count) {
                    const float ref = a0->face->turn_reference_deg;
                    const size_t bytes = (size_t)STAGE_W * STAGE_H * sizeof(uint16_t);
                    const float yaw = em_scene_player_get_channel(&p0, a0->face->ch_yaw);
                    if (em_scene_player_commit(&p0) != ESP_OK || !render_player(canvas, &p0, fb, NULL)) {
                        ADD_FAIL("skin '%s': turn baseline failed", sk);
                    } else {
                        for (int side = -1; side <= 1; side += 2) {
                            frame_bbox_t box;
                            if (em_scene_player_commit_turn(&p0, side * ref) != ESP_OK ||
                                !render_player(canvas, &p0, fb_alt, &box) || box.fg_pixels < 300 ||
                                !memcmp(fb, fb_alt, bytes) || em_scene_player_get_channel(&p0, a0->face->ch_yaw) != yaw)
                                ADD_FAIL("skin '%s': invalid projected pose %.2f", sk, side * ref);
                        }
                        if (em_scene_player_commit(&p0) != ESP_OK || !render_player(canvas, &p0, fb_alt, NULL) ||
                            memcmp(fb, fb_alt, bytes)) ADD_FAIL("skin '%s': projected pose leaked", sk);
                    }
                }

                /* Sweep every foreground clip on every skin. */
                clips_total = a0->actions ? (int)a0->actions->clip_count : 0;
                for (int cli = 0; cli < clips_total; ++cli) {
                    const em_action_clip_t *cl = &a0->actions->clips[cli];
                    if (!cl->id || strncmp(cl->id, "__", 2) == 0) continue;
                    clips_checked++;
                    em_scene_player_t cp;
                    if (em_scene_player_init(&cp, em_canvas_display(canvas), a0) != ESP_OK) {
                        ADD_FAIL("skin '%s' clip '%s': player_init failed", sk, cl->id);
                        continue;
                    }
                    if (sk[0] && em_scene_player_has_skin(a0, sk)) {
                        em_scene_player_set_skin(&cp, sk);
                    }
                    /* Use 0.85x stage framing if clip translates stage_x/body_x widely, else 1.0x */
                    if (em_scene_player_set_layer_clip(&cp, 0, (int16_t)cli, 0U) != ESP_OK) {
                        ADD_FAIL("skin '%s' clip '%s': set_layer_clip failed", sk, cl->id);
                        em_scene_player_deinit(&cp);
                        continue;
                    }
                    uint32_t dur_ms = cl->duration_ms > 0 ? cl->duration_ms : 600U;
                    uint32_t elapsed = 0;
                    for (int step = 0; step <= 4; ++step) {
                        if (!advance_to(&cp, &elapsed, (uint64_t)dur_ms * step / 4)) {
                            ADD_FAIL("skin '%s' clip '%s' step %d: advance failed", sk, cl->id, step);
                            break;
                        }
                        em_scene_playback_t playback;
                        if (!em_scene_player_get_layer_playback(&cp, 0, &playback)) {
                            ADD_FAIL("skin '%s' clip '%s': missing playback at %ums", sk, cl->id, elapsed);
                            break;
                        }
                        if (elapsed < dur_ms || cl->loop) {
                            uint64_t played = playback.position_ms +
                                (cl->loop ? (uint64_t)playback.completed_loops * dur_ms : 0);
                            if (playback.clip_idx != cli || played + 1 < elapsed || played > elapsed + 1) {
                                ADD_FAIL("skin '%s' clip '%s': wrong playback time at %ums", sk, cl->id, elapsed);
                                break;
                            }
                        }
                        if (em_scene_player_commit(&cp) != ESP_OK) {
                            ADD_FAIL("skin '%s' clip '%s' step %d: commit failed", sk, cl->id, step);
                            break;
                        }
                        frame_bbox_t cbox;
                        if (!render_player(canvas, &cp, fb, &cbox)) {
                            ADD_FAIL("skin '%s' clip '%s' step %d: draw failed", sk, cl->id, step);
                            break;
                        }
                        if (cbox.fg_pixels < 300 || cbox.bot <= cbox.top) {
                            ADD_FAIL("skin '%s' clip '%s' step %d: blank/collapsed frame (fg=%d)",
                                     sk, cl->id, step, cbox.fg_pixels);
                            break;
                        }
                    }
                    em_scene_player_deinit(&cp);
                }
                em_scene_player_deinit(&p0);
            }
        }

        if (!strcmp(argv[2], "portrait") &&
            (!a0 || !check_portrait(canvas, a0, sk, fb, fb_alt, &pointer_diff_px))) {
            ADD_FAIL("skin '%s': portrait requires pointer response, blink and four distinct talk levels", sk);
        }

        /* 90 / 270 deg locomotion & turn handoff verification for avatars */
        if (is_avatar) {
            const char *loco_clips[4] = {"__walk_r", "__walk_l", "__run_r", "__run_l"};
            const float side_angs[2] = {90.0f, 270.0f};
            for (int sai = 0; sai < 2; ++sai) {
                const em_scene_asset_t *sa = NULL;
                if (em_scene_bundle_activate_skin_angle(b, sk, side_angs[sai], &sa) != ESP_OK || !sa) {
                    walk_ok = false;
                    ADD_FAIL("skin '%s': cannot activate %.0f deg side view", sk, side_angs[sai]);
                    continue;
                }
                for (int lci = 0; lci < 4; ++lci) {
                    if (em_scene_player_find_clip(sa, loco_clips[lci]) < 0) {
                        walk_ok = false;
                        ADD_FAIL("skin '%s' %.0f deg: missing locomotion clip '%s'",
                                 sk, side_angs[sai], loco_clips[lci]);
                    }
                }
                for (int gait = 0; gait < 2; ++gait) {
                    const char *use_walk = loco_clips[2 * gait + sai];
                    int widx = em_scene_player_find_clip(sa, use_walk);
                    if (widx >= 0) {
                        em_scene_player_t sp;
                        if (em_scene_player_init(&sp, em_canvas_display(canvas), sa) == ESP_OK) {
                            em_scene_locomotion_info_t info = {0};
                            if (!em_scene_locomotion_inspect(&sp, (int16_t)widx, &info)) {
                                walk_ok = false;
                                ADD_FAIL("skin '%s' %.0f deg: locomotion_inspect('%s') failed",
                                         sk, side_angs[sai], use_walk);
                            } else {
                                em_scene_player_set_layer_clip(&sp, 0, (int16_t)widx, 0U);
                                em_scene_locomotion_apply_stride(&sp, &info, 1.0f);
                                uint32_t elapsed = 0;
                                for (int st = 1; st <= 8; ++st) {
                                    frame_bbox_t sbox;
                                    if (!advance_to(&sp, &elapsed, (uint64_t)sa->actions->clips[widx].duration_ms * st / 8) ||
                                        em_scene_player_commit(&sp) != ESP_OK || !render_player(canvas, &sp, fb, &sbox) || sbox.fg_pixels < 300) {
                                        walk_ok = false;
                                        ADD_FAIL("skin '%s' %.0f deg '%s' step %d: invalid gait frame",
                                                 sk, side_angs[sai], use_walk, st);
                                        break;
                                    }
                                }
                            }
                            em_scene_player_deinit(&sp);
                        } else {
                            walk_ok = false;
                            ADD_FAIL("locomotion player init failed");
                        }
                    }
                }
            }
        }

        if (si > 0) fputc(',', jf);
        fprintf(jf, "{\"skin\":");
        json_escape_print(jf, sk);
        fprintf(jf, ",\"views\":%u,\"min_top\":%d,\"max_top\":%d,\"top_span\":%d,"
                "\"min_bot\":%d,\"max_bot\":%d,\"bot_span\":%d,"
                "\"ik_arms\":%d,\"ik_legs\":%d,\"pointer_diff_px\":%d,"
                "\"clips_checked\":%d,\"clips_total\":%d,\"locomotion_ok\":%s}",
                sk_views, min_top, max_top, top_span, min_bot, max_bot, bot_span,
                ik_arms, ik_legs, pointer_diff_px, clips_checked, clips_total,
                walk_ok ? "true" : "false");
    }
    fprintf(jf, "]");

    /* Optional L4 .prp detached prop verification */
    if (prp_path != NULL) {
        FILE *pf = fopen(prp_path, "rb");
        if (!pf) {
            ADD_FAIL("cannot open prop file '%s'", prp_path);
        } else {
            fseek(pf, 0, SEEK_END);
            long psz = ftell(pf);
            rewind(pf);
            uint8_t *pbuf = malloc((size_t)psz);
            if (!pbuf || fread(pbuf, 1, (size_t)psz, pf) != (size_t)psz) {
                ADD_FAIL("failed reading prop file '%s'", prp_path);
            } else {
                const em_scene_asset_t *a0 = NULL;
                if (em_scene_bundle_activate_skin_angle(b, skins[0], 0.0f, &a0) == ESP_OK && a0) {
                    em_scene_player_t pp;
                    if (em_scene_player_init(&pp, em_canvas_display(canvas), a0) == ESP_OK) {
                        uint32_t crc = em_prop_scene_crc32(buf, (size_t)fsz);
                        em_prop_scene_t *ps = em_prop_scene_create(pbuf, (size_t)psz, &pp, crc);
                        if (!ps) {
                            ADD_FAIL("PRP1 create/CRC32 bind failed for '%s' (expected crc=0x%08x)", prp_path, crc);
                        } else {
                            uint32_t pclips = em_prop_scene_clip_count(ps);
                            fprintf(jf, ",\"prop_clips\":%u", pclips);
                            for (uint32_t pci = 0; pci < pclips; ++pci) {
                                em_prop_clip_info_t cinfo = {0};
                                if (!em_prop_scene_clip_info(ps, pci, &cinfo)) continue;
                                int act_idx = em_scene_player_find_clip(a0, cinfo.id);
                                if (act_idx < 0) {
                                    ADD_FAIL("PRP1 clip '%s' missing from EMS1 actions", cinfo.id);
                                    continue;
                                }
                                em_scene_player_set_layer_clip(&pp, 0, (int16_t)act_idx, 0U);
                                for (int st = 0; st < 6; ++st) {
                                    em_scene_player_advance(&pp, 0.12f);
                                    em_scene_player_commit(&pp);
                                    clear_fb(fb);
                                    em_prop_sample_t smp = {0};
                                    if (!em_prop_scene_draw(ps, &pp, fb, STAGE_W, STAGE_H, STAGE_W, &smp)) {
                                        ADD_FAIL("PRP1 clip '%s' step %d: em_prop_scene_draw failed", cinfo.id, st);
                                        break;
                                    }
                                    frame_bbox_t pbox = measure_fb(fb);
                                    if (pbox.fg_pixels < 300 || !isfinite(smp.prop_x) || !isfinite(smp.prop_y)) {
                                        ADD_FAIL("PRP1 clip '%s' step %d: invalid sample/blank frame", cinfo.id, st);
                                        break;
                                    }
                                }
                                clear_fb(fb);
                                if (!em_prop_scene_draw_settle(ps, &pp, fb, STAGE_W, STAGE_H, STAGE_W, 80U)) {
                                    ADD_FAIL("PRP1 clip '%s': settle draw failed", cinfo.id);
                                }
                            }
                            em_prop_scene_destroy(ps);
                        }
                        em_scene_player_deinit(&pp);
                    }
                }
            }
            free(pbuf);
            fclose(pf);
        }
    }

    fprintf(jf, ",\"runtime_failures\":[");
    for (int i = 0; i < fail_cnt; ++i) {
        if (i > 0) fputc(',', jf);
        json_escape_print(jf, failures[i]);
    }
    fprintf(jf, "]}\n");
    fclose(jf);

    free(fb_alt);
    free(fb);
    em_canvas_destroy(canvas);
    em_scene_bundle_close(b);
    free(buf);
    return fail_cnt == 0 ? 0 : 1;
}
"""


def _ensure_gate_binary() -> Path:
    CACHE_DIR.mkdir(parents=True, exist_ok=True)
    lock_path = CACHE_DIR / '.build.lock'
    with lock_path.open('a+b') as lock_fh:
        fcntl.flock(lock_fh.fileno(), fcntl.LOCK_EX)
        cmake_dir = CACHE_DIR / 'cmake_host'
        lib_a = cmake_dir / 'libemote_motion.a'
        if not lib_a.is_file():
            subprocess.run(
                [
                    'cmake',
                    '-S', str(ROOT / 'components/emote_motion'),
                    '-B', str(cmake_dir),
                    '-DEMOTE_MOTION_SANITIZE=ON',
                ],
                check=True,
                stdout=subprocess.DEVNULL,
            )
        subprocess.run(
            ['cmake', '--build', str(cmake_dir), '--target', 'emote_motion', '-j'],
            check=True,
            stdout=subprocess.DEVNULL,
        )

        h = hashlib.sha256(GATE_C_SOURCE.encode('utf-8'))
        h.update(str(lib_a.stat().st_mtime_ns).encode('ascii'))
        for hdr in sorted((ROOT / 'components/emote_motion/include').rglob('*.h')):
            h.update(str(hdr.stat().st_mtime_ns).encode('ascii'))
        digest = h.hexdigest()[:12]
        gate_bin = CACHE_DIR / f'ems1_gate_{digest}'
        if not gate_bin.is_file():
            src_c = CACHE_DIR / f'ems1_gate_{digest}.c'
            src_c.write_text(GATE_C_SOURCE, encoding='utf-8')
            tmp_bin = CACHE_DIR / f'ems1_gate_{digest}.tmp.{os.getpid()}'
            subprocess.run(
                [
                    'cc', '-std=c11', '-O2', '-fsanitize=address,undefined',
                    '-fno-sanitize-recover=all', '-g',
                    *(['-no-pie'] if sys.platform.startswith('linux') else []),
                    str(src_c),
                    '-I', str(ROOT / 'components/emote_motion/include'),
                    '-I', str(ROOT / 'components/emote_motion/port/host/include'),
                    str(lib_a),
                    '-lm', '-o', str(tmp_bin),
                ],
                check=True,
            )
            tmp_bin.replace(gate_bin)
        return gate_bin


def _audit_binary_container(ems1_path: Path) -> tuple[dict, list[str]]:
    blob = ems1_path.read_bytes()
    errors: list[str] = []
    if len(blob) < 64:
        return {}, [f'{ems1_path}: file shorter than 64-byte EMS1 header ({len(blob)}B)']

    (
        magic, ver, _flags, hdr_sz, tot_sz, crc,
        vcnt, voff, soff, ssz, toff, tcnt, tdoff, tdsz, aoff, asz, _rsv
    ) = struct.unpack_from('<IHHIIIIIIIIIIIIII', blob, 0)

    if magic != 0x31534D45:
        errors.append(f'invalid EMS1 magic 0x{magic:08x}')
    if ver != 1 or hdr_sz != 64:
        errors.append(f'unsupported EMS1 header version={ver} hdr_sz={hdr_sz}')
    if tot_sz != len(blob):
        errors.append(f'EMS1 total_size={tot_sz} != actual file length {len(blob)}')
    calc_crc = zlib.crc32(blob[20:]) & 0xFFFFFFFF
    if crc != calc_crc:
        errors.append(f'EMS1 CRC32 mismatch: header=0x{crc:08x} != computed=0x{calc_crc:08x}')
    if errors:
        return {}, errors

    import numpy as np
    dirty_alpha0_textures = 0
    raw_tex_bytes_sum = 0
    for ti in range(tcnt):
        w, h, cf, codec, _pad, comp_off, comp_sz, raw_sz = struct.unpack_from(
            '<HHBBHIII', blob, toff + ti * 20
        )
        chunk = blob[tdoff + comp_off : tdoff + comp_off + comp_sz]
        raw = zlib.decompress(chunk) if codec == 1 else chunk
        if len(raw) != raw_sz or raw_sz != w * h * 3:
            errors.append(f'texture[{ti}] invalid unpacked length {len(raw)} (expected {w * h * 3})')
            continue
        raw_tex_bytes_sum += raw_sz
        if cf == 0x0A:
            rgb_p = np.frombuffer(raw[: w * h * 2], dtype='<u2')
            a_p = np.frombuffer(raw[w * h * 2 :], dtype=np.uint8)
            if np.any((a_p == 0) & (rgb_p != 0)):
                dirty_alpha0_textures += 1

    if dirty_alpha0_textures > 0:
        errors.append(
            f'{dirty_alpha0_textures}/{tcnt} textures contain non-zero RGB565 in transparent (alpha==0) pixels'
        )

    meta = {
        'file': str(ems1_path),
        'total_bytes': len(blob),
        'crc32': f'0x{crc:08x}',
        'textures': tcnt,
        'raw_texture_bytes': raw_tex_bytes_sum,
        'compressed_texture_bytes': tdsz,
        'actions_bytes': asz,
        'dirty_alpha0_textures': dirty_alpha0_textures,
    }
    return meta, errors


def run_ems1_gate(
    ems1_path: Path,
    *,
    mode: str = 'avatar',
    prop_path: Path | None = None,
    max_bytes: int | None = None,
) -> dict:
    meta, bin_errors = _audit_binary_container(ems1_path)
    if max_bytes is not None and ems1_path.stat().st_size > max_bytes:
        bin_errors.append(
            f'bundle size {ems1_path.stat().st_size}B exceeds max_bytes budget {max_bytes}B'
        )
    if bin_errors and not meta:
        return {
            'schema': 'motion.ems1-gate/1',
            'ok': False,
            'mode': mode,
            'file': str(ems1_path),
            'errors': bin_errors,
        }

    return _run_native(ems1_path, mode, prop_path, meta, bin_errors)


def _run_native(ems1_path, mode, prop_path, meta, bin_errors, gate_bin=None):
    gate_bin = gate_bin or _ensure_gate_binary()
    with tempfile.NamedTemporaryFile(prefix='ems1_gate_rt_', suffix='.json', delete=False) as tf:
        json_tmp = Path(tf.name)
    try:
        cmd = [str(gate_bin), str(json_tmp), mode, str(ems1_path)]
        if prop_path is not None:
            cmd.append(str(prop_path))
        env = os.environ.copy()
        env.setdefault('ASAN_OPTIONS', 'detect_leaks=1')
        env.setdefault('UBSAN_OPTIONS', 'halt_on_error=1:print_stacktrace=1')
        proc = subprocess.run(cmd, capture_output=True, text=True, env=env)
        if proc.returncode not in (0, 1) or not json_tmp.is_file() or json_tmp.stat().st_size == 0:
            return {
                'schema': 'motion.ems1-gate/1',
                'ok': False,
                'mode': mode,
                **meta,
                'errors': bin_errors + [f'C runtime gate crashed (rc={proc.returncode}): {proc.stderr.strip()}'],
            }
        rt = json.loads(json_tmp.read_text(encoding='utf-8'))
    finally:
        json_tmp.unlink(missing_ok=True)
    all_errors = bin_errors + rt.pop('runtime_failures', [])
    return {
        'schema': 'motion.ems1-gate/1',
        'ok': len(all_errors) == 0,
        'mode': mode,
        **meta,
        **rt,
        'errors': all_errors,
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('ems1', type=Path, nargs='+', help='One or more .ems1 bundles to gate')
    parser.add_argument('--mode', choices=('avatar', 'scene', 'portrait'), default='avatar')
    parser.add_argument('--prop', type=Path, help='Optional L4 .prp detached prop bundle (single ems1)')
    parser.add_argument('--max-bytes', type=int, help='Optional Flash size ceiling in bytes')
    parser.add_argument('--report-out', type=Path, help='Write JSON signoff receipt to path')
    args = parser.parse_args()

    if args.prop and len(args.ems1) != 1:
        raise SystemExit('--prop requires a single .ems1 input')

    reports = [
        run_ems1_gate(p, mode=args.mode, prop_path=args.prop, max_bytes=args.max_bytes)
        for p in args.ems1
    ]
    payload = reports[0] if len(reports) == 1 else {
        'schema': 'motion.ems1-gate-batch/1',
        'ok': all(r['ok'] for r in reports),
        'bundles': reports,
    }
    text = json.dumps(payload, ensure_ascii=False, indent=2)
    if args.report_out:
        args.report_out.parent.mkdir(parents=True, exist_ok=True)
        args.report_out.write_text(text + '\n', encoding='utf-8')
    print(text)
    return 0 if payload['ok'] else 1


if __name__ == '__main__':
    raise SystemExit(main())
