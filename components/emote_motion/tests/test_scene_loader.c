/* SPDX-License-Identifier: Apache-2.0 */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "emote_motion.h"
#include "emote_motion/widget/em_scene_loader.h"
#include "emote_motion/widget/em_scene_player.h"
#include "emote_motion/widget/motion/em_scene_ems1_priv.h"

static void wr_u16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
}

static void wr_i16(uint8_t *p, int16_t v)
{
    wr_u16(p, (uint16_t)v);
}

static uint32_t rd_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void wr_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
    p[2] = (uint8_t)((v >> 16) & 0xFFU);
    p[3] = (uint8_t)((v >> 24) & 0xFFU);
}

static void wr_u64(uint8_t *p, uint64_t v)
{
    wr_u32(p, (uint32_t)(v & 0xFFFFFFFFULL));
    wr_u32(p + 4, (uint32_t)(v >> 32));
}

static void wr_f32(uint8_t *p, float f)
{
    uint32_t u = 0;
    memcpy(&u, &f, sizeof(u));
    wr_u32(p, u);
}

static uint32_t host_crc32(const uint8_t *data, size_t len)
{
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (int b = 0; b < 8; ++b) {
            crc = (crc & 1u) ? ((crc >> 1) ^ 0xEDB88320u) : (crc >> 1);
        }
    }
    return ~crc;
}

static void finalize_crc(uint8_t *buf, size_t total_size)
{
    wr_u32(buf + 12, (uint32_t)total_size);
    wr_u32(buf + 16, host_crc32(buf + 20, total_size - 20U));
}

/* Build a valid 2-view EMS1 blob in heap (caller frees).
 * View 0 (0 deg): uses tex 0 (ZLIB) + tex 1 (ZLIB) + solid ellipse
 * View 1 (90 deg): uses tex 1 (ZLIB, shared!) + tex 2 (RAW)
 */
static uint8_t *build_synthetic_ems1(size_t *out_size)
{
    /* String table:
     * 0: ""
     * 1: "in0"
     * 5: "ch0"
     * 9: "clip0"
     * 15: "layer0"
     * 22: "ev0"
     * 26: "root"
     * 31: "p0"
     * 34: "p1"
     * 37: "p2"
     * 40: "default"
     * 48: "alt"
     */
    static const char strings[] =
        "\0in0\0ch0\0clip0\0layer0\0ev0\0root\0p0\0p1\0p2\0default\0alt";
    const uint32_t s_in0 = 1, s_ch0 = 5, s_clip0 = 9, s_layer0 = 15, s_ev0 = 22;
    const uint32_t s_root = 26, s_p0 = 31, s_p1 = 34, s_p2 = 37, s_def = 40, s_alt = 48;

    static const uint8_t z_tex0[17] = {
        0x78, 0xda, 0x63, 0xf8, 0xf1, 0x80, 0x9d, 0x01, 0x0f,
        0xfe, 0x8f, 0x06, 0x00, 0x6e, 0x4e, 0x1e, 0xe9,
    };
    static const uint8_t z_tex1[15] = {
        0x78, 0xda, 0x93, 0x67, 0x90, 0xc7, 0x0b, 0x4f, 0xa0,
        0x01, 0x00, 0xaa, 0x60, 0x0e, 0x71,
    };
    uint8_t raw_tex2[48];
    for (int i = 0; i < 16; ++i) {
        raw_tex2[i * 2 + 0] = 0xE0;
        raw_tex2[i * 2 + 1] = 0x07;
        raw_tex2[32 + i] = 255;
    }

    uint8_t *buf = calloc(1, 4096);
    assert(buf != NULL);

    uint32_t pos = EMS1_HEADER_SIZE;
    const uint32_t views_off = pos;
    pos += 2U * EMS1_VIEW_DESC_SIZE;
    pos = (pos + 3U) & ~3U;

    const uint32_t strings_off = pos;
    const uint32_t strings_size = sizeof(strings);
    memcpy(buf + strings_off, strings, strings_size);
    pos += strings_size;
    pos = (pos + 3U) & ~3U;

    const uint32_t textures_off = pos;
    const uint32_t texture_count = 3;
    pos += texture_count * EMS1_TEX_DESC_SIZE;
    pos = (pos + 3U) & ~3U;

    const uint32_t tex_data_off = pos;
    memcpy(buf + pos, z_tex0, sizeof(z_tex0));
    uint32_t po0 = pos - tex_data_off;
    pos += sizeof(z_tex0);
    memcpy(buf + pos, z_tex1, sizeof(z_tex1));
    uint32_t po1 = pos - tex_data_off;
    pos += sizeof(z_tex1);
    memcpy(buf + pos, raw_tex2, sizeof(raw_tex2));
    uint32_t po2 = pos - tex_data_off;
    pos += sizeof(raw_tex2);
    const uint32_t tex_data_size = pos - tex_data_off;
    pos = (pos + 3U) & ~3U;

    /* Texture descriptors */
    uint8_t *td = buf + textures_off;
    wr_u16(td + 0, 4); wr_u16(td + 2, 4); td[4] = EM_COLOR_FORMAT_RGB565A8; td[5] = EMS1_CODEC_ZLIB;
    wr_u32(td + 8, po0); wr_u32(td + 12, sizeof(z_tex0)); wr_u32(td + 16, 48);
    td += EMS1_TEX_DESC_SIZE;
    wr_u16(td + 0, 4); wr_u16(td + 2, 4); td[4] = EM_COLOR_FORMAT_RGB565A8; td[5] = EMS1_CODEC_ZLIB;
    wr_u32(td + 8, po1); wr_u32(td + 12, sizeof(z_tex1)); wr_u32(td + 16, 48);
    td += EMS1_TEX_DESC_SIZE;
    wr_u16(td + 0, 4); wr_u16(td + 2, 4); td[4] = EM_COLOR_FORMAT_RGB565A8; td[5] = EMS1_CODEC_RAW;
    wr_u32(td + 8, po2); wr_u32(td + 12, sizeof(raw_tex2)); wr_u32(td + 16, 48);

    /* Shared Actions section */
    const uint32_t actions_off = pos;
    uint32_t apos = EMS1_ACTION_HDR_SIZE;
    uint8_t *asec = buf + actions_off;

    const uint32_t inputs_off = apos;
    wr_u32(asec + apos + 0, s_in0);
    wr_f32(asec + apos + 4, -1.0f);
    wr_f32(asec + apos + 8, 1.0f);
    wr_f32(asec + apos + 12, 0.0f);
    apos += EMS1_ACTION_INPUT_SIZE;

    const uint32_t channels_off = apos;
    wr_u32(asec + apos + 0, s_ch0);
    wr_f32(asec + apos + 4, -20.0f);
    wr_f32(asec + apos + 8, 20.0f);
    wr_f32(asec + apos + 12, 0.0f);
    apos += EMS1_ACTION_CHANNEL_SIZE;

    const uint32_t clips_off = apos;
    wr_u32(asec + apos + 0, s_clip0);
    wr_u32(asec + apos + 4, 1000U);
    asec[apos + 8] = 1U;
    wr_u32(asec + apos + 12, 0U);
    wr_u16(asec + apos + 16, 1U);
    wr_u16(asec + apos + 18, 1U);
    wr_u32(asec + apos + 20, 0U);
    apos += EMS1_ACTION_CLIP_SIZE;

    const uint32_t tracks_off = apos;
    wr_u16(asec + apos + 0, 0U);
    asec[apos + 2] = EM_ACTION_INTERP_LINEAR;
    wr_u32(asec + apos + 4, 0U);
    wr_u32(asec + apos + 8, 2U);
    apos += EMS1_ACTION_TRACK_SIZE;

    const uint32_t markers_off = apos;
    wr_u32(asec + apos + 0, 500U);
    wr_u16(asec + apos + 4, 7U);
    apos += EMS1_ACTION_MARKER_SIZE;

    const uint32_t keys_off = apos;
    wr_u32(asec + apos + 0, 0U);
    wr_f32(asec + apos + 4, 0.0f);
    apos += EMS1_ACTION_KEY_SIZE;
    wr_u32(asec + apos + 0, 1000U);
    wr_f32(asec + apos + 4, 5.0f);
    apos += EMS1_ACTION_KEY_SIZE;

    const uint32_t layers_off = apos;
    wr_u32(asec + apos + 0, s_layer0);
    asec[apos + 4] = 0U;
    asec[apos + 5] = EM_ACTION_LAYER_OVERRIDE;
    asec[apos + 6] = EM_ACTION_DRIVER_CLIP;
    wr_i16(asec + apos + 8, 0);
    wr_f32(asec + apos + 12, 1.0f);
    wr_u64(asec + apos + 16, 1ULL);
    apos += EMS1_ACTION_LAYER_SIZE;

    const uint32_t bindings_off = apos;
    const uint32_t events_off = apos;
    wr_u32(asec + apos + 0, s_ev0);
    wr_u16(asec + apos + 4, 0U);
    wr_u16(asec + apos + 6, 0U);
    wr_u32(asec + apos + 8, 100U);
    asec[apos + 12] = EM_ACTION_RETRIGGER_RESTART;
    apos += EMS1_ACTION_EVENT_SIZE;

    const uint32_t actions_size = apos;
    wr_u32(asec + 0, EM_ACTION_SCHEMA_VERSION);
    wr_u16(asec + 4, 128U);
    wr_u16(asec + 6, 128U);
    wr_u16(asec + 8, 1U);
    wr_u16(asec + 10, 1U);
    wr_u16(asec + 12, 1U);
    wr_u16(asec + 14, 1U);
    wr_u16(asec + 16, 0U);
    wr_u16(asec + 18, 1U);
    wr_u32(asec + 20, 1U);
    wr_u32(asec + 24, 1U);
    wr_u32(asec + 28, 2U);
    wr_u32(asec + 32, inputs_off);
    wr_u32(asec + 36, channels_off);
    wr_u32(asec + 40, clips_off);
    wr_u32(asec + 44, tracks_off);
    wr_u32(asec + 48, markers_off);
    wr_u32(asec + 52, keys_off);
    wr_u32(asec + 56, layers_off);
    wr_u32(asec + 60, bindings_off);
    wr_u32(asec + 64, events_off);
    pos += actions_size;
    pos = (pos + 3U) & ~3U;

    /* Helper to emit View 0 (angle=0, tex={0,1}) or View 1 (angle=90, tex={1,2}) */
    for (int vi = 0; vi < 2; ++vi) {
        const uint32_t voff = pos;
        uint8_t *v = buf + voff;
        uint32_t vp = EMS1_VIEW_HDR_SIZE;

        const uint32_t pal_off = vp;
        wr_u32(v + vp, 0xFF3366CCu);
        vp += 4U;

        const uint32_t res_off = vp;
        wr_u32(v + vp + 0, vi == 0 ? 0U : 1U);
        vp += EMS1_RESOURCE_SIZE;
        wr_u32(v + vp + 0, vi == 0 ? 1U : 2U);
        vp += EMS1_RESOURCE_SIZE;

        const uint32_t pts_off = vp;
        /* Part 0 quad: (16, 16) .. (48, 48) */
        wr_f32(v + vp + 0, 16.0f); wr_f32(v + vp + 4, 16.0f); vp += 8U;
        wr_f32(v + vp + 0, 48.0f); wr_f32(v + vp + 4, 16.0f); vp += 8U;
        wr_f32(v + vp + 0, 16.0f); wr_f32(v + vp + 4, 48.0f); vp += 8U;
        wr_f32(v + vp + 0, 48.0f); wr_f32(v + vp + 4, 48.0f); vp += 8U;
        /* Part 1 quad: (64, 16) .. (96, 48) */
        wr_f32(v + vp + 0, 64.0f); wr_f32(v + vp + 4, 16.0f); vp += 8U;
        wr_f32(v + vp + 0, 96.0f); wr_f32(v + vp + 4, 16.0f); vp += 8U;
        wr_f32(v + vp + 0, 64.0f); wr_f32(v + vp + 4, 48.0f); vp += 8U;
        wr_f32(v + vp + 0, 96.0f); wr_f32(v + vp + 4, 48.0f); vp += 8U;
        /* Part 2 strip: 4 pts */
        wr_f32(v + vp + 0, 20.0f); wr_f32(v + vp + 4, 90.0f); vp += 8U;
        wr_f32(v + vp + 0, 45.0f); wr_f32(v + vp + 4, 80.0f); vp += 8U;
        wr_f32(v + vp + 0, 75.0f); wr_f32(v + vp + 4, 100.0f); vp += 8U;
        wr_f32(v + vp + 0, 105.0f); wr_f32(v + vp + 4, 90.0f); vp += 8U;

        const uint32_t parts_off = vp;
        wr_u32(v + vp + 0, s_p0); wr_u16(v + vp + 4, 0); wr_u16(v + vp + 6, 4);
        v[vp + 8] = EM_SCENE_PART_MESH_GRID; v[vp + 9] = EM_SCENE_FILL_NONZERO;
        v[vp + 10] = 0; v[vp + 11] = 1; v[vp + 12] = 1; v[vp + 13] = 255;
        vp += EMS1_PART_SIZE;

        wr_u32(v + vp + 0, s_p1); wr_u16(v + vp + 4, 4); wr_u16(v + vp + 6, 4);
        v[vp + 8] = EM_SCENE_PART_MESH_GRID; v[vp + 9] = EM_SCENE_FILL_NONZERO;
        v[vp + 10] = 0; v[vp + 11] = 2; v[vp + 12] = 1; v[vp + 13] = 255;
        vp += EMS1_PART_SIZE;

        wr_u32(v + vp + 0, s_p2); wr_u16(v + vp + 4, 8); wr_u16(v + vp + 6, 4);
        v[vp + 8] = EM_SCENE_PART_STRIP; v[vp + 9] = EM_SCENE_FILL_EVENODD;
        v[vp + 10] = 1; v[vp + 11] = 0; v[vp + 12] = 3; v[vp + 13] = 255;
        vp += EMS1_PART_SIZE;

        const uint32_t nodes_off = vp;
        /* node 0: root (partless) */
        wr_u32(v + vp + 0, s_root); wr_i16(v + vp + 4, -1); wr_i16(v + vp + 6, -1); wr_i16(v + vp + 8, -1);
        wr_f32(v + vp + 14, 64.0f); wr_f32(v + vp + 18, 64.0f);
        wr_f32(v + vp + 34, 1.0f); wr_f32(v + vp + 38, 1.0f);
        vp += EMS1_NODE_SIZE;
        /* node 1..3: p0..p2 */
        const uint32_t pstrs[3] = {s_p0, s_p1, s_p2};
        for (int pi = 0; pi < 3; ++pi) {
            wr_u32(v + vp + 0, pstrs[pi]); wr_i16(v + vp + 4, 0); wr_i16(v + vp + 6, (int16_t)pi); wr_i16(v + vp + 8, -1);
            wr_f32(v + vp + 14, 64.0f); wr_f32(v + vp + 18, 64.0f);
            wr_f32(v + vp + 34, 1.0f); wr_f32(v + vp + 38, 1.0f);
            vp += EMS1_NODE_SIZE;
        }

        const uint32_t nb_off = vp;
        wr_u16(v + vp + 0, 0U); wr_i16(v + vp + 2, 0); v[vp + 4] = EM_SCENE_ATTR_TX;
        wr_f32(v + vp + 8, 1.0f); wr_f32(v + vp + 12, 0.0f);
        vp += EMS1_NODE_BINDING_SIZE;

        /* Presentation with outfit slot 0: default -> p1 (idx 1), alt -> UINT16_MAX */
        const uint32_t pres_off = vp;
        vp += EMS1_PRES_HDR_SIZE;
        const uint32_t outfits_off = vp;
        wr_u16(v + vp + 0, 0U); wr_u16(v + vp + 2, 1U); wr_u32(v + vp + 4, s_def); vp += EMS1_OUTFIT_SIZE;
        wr_u16(v + vp + 0, 0U); wr_u16(v + vp + 2, UINT16_MAX); wr_u32(v + vp + 4, s_alt); vp += EMS1_OUTFIT_SIZE;
        wr_u32(v + pres_off + 8, 2U);
        wr_u32(v + pres_off + 24, outfits_off);

        /* View header */
        wr_u32(v + 0, EM_SCENE_ASSET_SCHEMA_VERSION);
        wr_f32(v + 4, 0.0f); wr_f32(v + 8, 0.0f); wr_f32(v + 12, 128.0f); wr_f32(v + 16, 128.0f);
        wr_f32(v + 20, 64.0f); wr_f32(v + 24, 64.0f); wr_f32(v + 28, 1.0f);
        wr_f32(v + 32, 64.0f); wr_f32(v + 36, 64.0f); wr_f32(v + 40, 64.0f); wr_f32(v + 44, 64.0f);
        v[48] = 2U; v[49] = 0U; v[50] = 0U; v[51] = 1U;
        wr_u16(v + 60, 1U); wr_u16(v + 62, 2U); wr_u16(v + 64, 12U); wr_u16(v + 66, 3U); wr_u16(v + 68, 4U);
        wr_u16(v + 76, 1U);
        wr_u32(v + 88, pal_off);
        wr_u32(v + 92, res_off);
        wr_u32(v + 96, pts_off);
        wr_u32(v + 100, parts_off);
        wr_u32(v + 104, nodes_off);
        wr_u32(v + 108, nb_off);
        wr_u32(v + 112, nb_off);
        wr_u32(v + 116, nb_off);
        wr_u32(v + 120, nb_off);
        wr_u32(v + 124, pres_off);
        wr_u32(v + 128, pres_off);
        wr_u32(v + 132, pres_off);
        wr_u32(v + 140, pres_off);
        wr_u32(v + 144, pres_off);

        wr_f32(buf + views_off + (size_t)vi * EMS1_VIEW_DESC_SIZE + 0, vi == 0 ? 0.0f : 90.0f);
        wr_u32(buf + views_off + (size_t)vi * EMS1_VIEW_DESC_SIZE + 4, voff);
        wr_u32(buf + views_off + (size_t)vi * EMS1_VIEW_DESC_SIZE + 8, vp);
        pos += vp;
        pos = (pos + 3U) & ~3U;
    }

    wr_u32(buf + 0, EMS1_MAGIC);
    wr_u16(buf + 4, EMS1_VERSION);
    wr_u16(buf + 6, 0U);
    wr_u32(buf + 8, EMS1_HEADER_SIZE);
    wr_u32(buf + 20, 2U);
    wr_u32(buf + 24, views_off);
    wr_u32(buf + 28, strings_off);
    wr_u32(buf + 32, strings_size);
    wr_u32(buf + 36, textures_off);
    wr_u32(buf + 40, texture_count);
    wr_u32(buf + 44, tex_data_off);
    wr_u32(buf + 48, tex_data_size);
    wr_u32(buf + 52, actions_off);
    wr_u32(buf + 56, actions_size);
    finalize_crc(buf, pos);
    *out_size = pos;
    return buf;
}

static uint32_t render_player_checksum(em_scene_player_t *player, em_canvas_t *canvas,
                                       uint16_t *fb, unsigned size)
{
    const size_t pixels = (size_t)size * size;
    memset(fb, 0, pixels * sizeof(*fb));
    assert(em_scene_player_commit(player) == ESP_OK);
    assert(em_canvas_begin_frame(canvas, fb, size) == ESP_OK);
    assert(em_scene_player_draw(player, canvas) == ESP_OK);
    em_canvas_end_frame(canvas);
    uint32_t nonzero = 0;
    for (size_t i = 0; i < pixels; i++) {
        nonzero += fb[i] != 0;
    }
    assert(nonzero > 0U);
    return host_crc32((const uint8_t *)fb, pixels * sizeof(*fb));
}

static uint32_t render_asset_checksum(const em_scene_asset_t *asset)
{
    em_canvas_t *canvas = em_canvas_create(128, 128);
    assert(canvas != NULL);
    em_disp_t *disp = em_canvas_display(canvas);
    em_scene_player_t player;
    assert(em_scene_player_init(&player, disp, asset) == ESP_OK);
    assert(em_scene_player_advance(&player, 0.25f) == ESP_OK);
    uint16_t *fb = calloc(128U * 128U, sizeof(uint16_t));
    assert(fb != NULL);
    uint32_t crc = render_player_checksum(&player, canvas, fb, 128U);
    free(fb);
    em_scene_player_deinit(&player);
    em_canvas_destroy(canvas);
    return crc;
}

static void test_valid_roundtrip_cache_and_xip(void)
{
    size_t sz = 0;
    uint8_t *blob = build_synthetic_ems1(&sz);

    em_scene_bundle_t *b = NULL;
    assert(em_scene_bundle_open(blob, sz, &b) == ESP_OK);
    assert(em_scene_bundle_view_count(b) == 2U);
    assert(fabsf(em_scene_bundle_view_angle(b, 0) - 0.0f) < 1e-4f);
    assert(fabsf(em_scene_bundle_view_angle(b, 1) - 90.0f) < 1e-4f);
    assert(em_scene_bundle_find_view(b, 355.0f) == 0);
    assert(em_scene_bundle_find_view(b, 85.0f) == 1);

    em_scene_loader_stats_t st = {0};
    em_scene_bundle_get_stats(b, &st);
    assert(st.zero_copy_xip == true);
    assert(st.decoded_texture_bytes == 0U);
    assert(st.total_raw_texture_bytes == 144U);
    /* Unique non-RAW textures across views 0 (tex 0+1) and 1 (tex 1+RAW tex 2) = 96B. */
    assert(em_scene_bundle_skin_texture_bytes(b, NULL) == 96U);
    assert(em_scene_bundle_skin_texture_bytes(b, "") == 96U);
    assert(em_scene_bundle_skin_texture_bytes(b, "default") == 96U);

    /* Activate view 0 -> inflates tex 0 (48B) + tex 1 (48B) = 96B */
    const em_scene_asset_t *a0 = NULL;
    assert(em_scene_bundle_activate_view(b, 0U, &a0) == ESP_OK);
    assert(a0 != NULL);
    assert(a0->rest_points >= (const em_scene_point_t *)(const void *)blob &&
           (const uint8_t *)a0->rest_points < blob + sz);
    assert(a0->actions->clips[0].tracks[0].keys >= (const em_action_key_t *)(const void *)blob &&
           (const uint8_t *)a0->actions->clips[0].tracks[0].keys < blob + sz);
    em_scene_bundle_get_stats(b, &st);
    assert(st.decoded_texture_count == 2U);
    assert(st.decoded_texture_bytes == 96U);

    uint32_t crc0 = render_asset_checksum(a0);

    /* Re-activating same view is a fast no-op */
    const em_scene_asset_t *a0_again = NULL;
    assert(em_scene_bundle_activate_view(b, 0U, &a0_again) == ESP_OK);
    assert(a0_again == a0);

    /* Switch to view 1 with budget=0 -> evicts tex 0, keeps shared tex 1, uses RAW tex 2 from XIP */
    const em_scene_asset_t *a1 = NULL;
    assert(em_scene_bundle_activate_angle(b, 90.0f, &a1) == ESP_OK);
    em_scene_bundle_get_stats(b, &st);
    assert(st.active_view_idx == 1U);
    assert(st.decoded_texture_count == 1U);
    assert(st.decoded_texture_bytes == 48U);
    assert(a1->resources[1].image->data >= blob && a1->resources[1].image->data < blob + sz);
    (void)render_asset_checksum(a1);

    /* Enable 256-byte cache budget -> switching back to view 0 keeps tex 1 and caches both tex 0 + tex 1 */
    em_scene_bundle_set_texture_cache_bytes(b, 256U);
    assert(em_scene_bundle_activate_view(b, 0U, &a0) == ESP_OK);
    assert(em_scene_bundle_activate_view(b, 1U, &a1) == ESP_OK);
    em_scene_bundle_get_stats(b, &st);
    assert(st.decoded_texture_count == 2U);
    assert(st.decoded_texture_bytes == 96U);
    em_scene_bundle_close(b);

    /* Unaligned buffer fallback (blob + 1): zero_copy_xip == false, pixel-exact parity! */
    uint8_t *unaligned_backing = malloc(sz + 3U);
    assert(unaligned_backing != NULL);
    uint8_t *unaligned = unaligned_backing + 1;
    memcpy(unaligned, blob, sz);
    assert(em_scene_bundle_open(unaligned, sz, &b) == ESP_OK);
    em_scene_bundle_get_stats(b, &st);
    assert(st.zero_copy_xip == false);
    assert(em_scene_bundle_activate_view(b, 0U, &a0) == ESP_OK);
    assert(render_asset_checksum(a0) == crc0);
    em_scene_bundle_close(b);
    free(unaligned_backing);

    /* Repeated open/activate/close leak check */
    for (int iter = 0; iter < 50; ++iter) {
        assert(em_scene_bundle_open(blob, sz, &b) == ESP_OK);
        assert(em_scene_bundle_activate_view(b, (uint32_t)(iter & 1), &a0) == ESP_OK);
        assert(em_scene_bundle_activate_view(b, (uint32_t)((iter + 1) & 1), &a1) == ESP_OK);
        em_scene_bundle_close(b);
    }

    free(blob);
}

static void test_malformed_and_truncated_inputs(void)
{
    size_t sz = 0;
    uint8_t *orig = build_synthetic_ems1(&sz);
    em_scene_bundle_t *b = NULL;

    assert(em_scene_bundle_open(NULL, 0, &b) == ESP_ERR_INVALID_ARG);
    assert(em_scene_bundle_open(orig, 16, &b) == ESP_ERR_INVALID_ARG);
    assert(em_scene_bundle_open(orig, sz, NULL) == ESP_ERR_INVALID_ARG);

    /* Truncated buffer */
    assert(em_scene_bundle_open(orig, sz - 1U, &b) == ESP_ERR_INVALID_SIZE);
    assert(b == NULL);

    uint8_t *mut = malloc(sz);
    assert(mut != NULL);

    /* 1. Bad magic */
    memcpy(mut, orig, sz);
    mut[0] = 'X';
    assert(em_scene_bundle_open(mut, sz, &b) == ESP_ERR_INVALID_ARG);

    /* 2. Bad version */
    memcpy(mut, orig, sz);
    wr_u16(mut + 4, 2U);
    assert(em_scene_bundle_open(mut, sz, &b) == ESP_ERR_INVALID_ARG);

    /* 3. Non-zero flags */
    memcpy(mut, orig, sz);
    wr_u16(mut + 6, 1U);
    assert(em_scene_bundle_open(mut, sz, &b) == ESP_ERR_INVALID_ARG);

    /* 4. Corrupted CRC */
    memcpy(mut, orig, sz);
    mut[sz - 1] ^= 0x01U;
    assert(em_scene_bundle_open(mut, sz, &b) == ESP_ERR_INVALID_CRC);

    /* 5. Out-of-bounds integer overflow offset (re-signed CRC) */
    memcpy(mut, orig, sz);
    wr_u32(mut + 24, 0xFFFFFFF0U);
    finalize_crc(mut, sz);
    assert(em_scene_bundle_open(mut, sz, &b) == ESP_ERR_INVALID_ARG);

    /* 6. Non-NUL terminated string pool (re-signed CRC) */
    memcpy(mut, orig, sz);
    uint32_t soff = rd_u32(mut + 28);
    uint32_t ssz = rd_u32(mut + 32);
    mut[soff + ssz - 1U] = 'Z';
    finalize_crc(mut, sz);
    assert(em_scene_bundle_open(mut, sz, &b) == ESP_ERR_INVALID_ARG);

    /* 7. Corrupted zlib texture stream -> open succeeds, activate_view fails atomically without leak */
    memcpy(mut, orig, sz);
    uint32_t tdoff = rd_u32(mut + 44);
    mut[tdoff + 10] ^= 0xFFU;
    finalize_crc(mut, sz);
    assert(em_scene_bundle_open(mut, sz, &b) == ESP_OK);
    const em_scene_asset_t *asset = NULL;
    assert(em_scene_bundle_activate_view(b, 0U, &asset) == ESP_ERR_INVALID_CRC);
    assert(asset == NULL);
    em_scene_loader_stats_t st = {0};
    em_scene_bundle_get_stats(b, &st);
    assert(st.decoded_texture_bytes == 0U);
    assert(st.decoded_texture_count == 0U);
    em_scene_bundle_close(b);

    /* 8. Out-of-bounds part string offset */
    memcpy(mut, orig, sz);
    uint32_t voff = rd_u32(mut + rd_u32(mut + 24) + 4);
    uint32_t parts_off = rd_u32(mut + voff + 100);
    wr_u32(mut + voff + parts_off + 0, 99999U);
    finalize_crc(mut, sz);
    assert(em_scene_bundle_open(mut, sz, &b) == ESP_OK);
    assert(em_scene_bundle_activate_view(b, 0U, &asset) == ESP_ERR_INVALID_ARG);
    em_scene_bundle_close(b);

    /* 9. Unaligned keys offset */
    memcpy(mut, orig, sz);
    uint32_t aoff = rd_u32(mut + 52);
    wr_u32(mut + aoff + 52, rd_u32(mut + aoff + 52) + 1U);
    finalize_crc(mut, sz);
    assert(em_scene_bundle_open(mut, sz, &b) == ESP_ERR_INVALID_ARG);

    /* 10. Out-of-bounds view skin string offset */
    memcpy(mut, orig, sz);
    wr_u32(mut + rd_u32(mut + 24) + 12U, 99999U);
    finalize_crc(mut, sz);
    assert(em_scene_bundle_open(mut, sz, &b) == ESP_ERR_INVALID_ARG);

    /* 11. Valid per-view skin selection and fallback */
    memcpy(mut, orig, sz);
    const uint32_t voff0_skin = 40U; /* "default" */
    const uint32_t voff1_skin = 48U; /* "alt" */
    wr_u32(mut + rd_u32(mut + 24) + 12U, voff0_skin);
    wr_u32(mut + rd_u32(mut + 24) + EMS1_VIEW_DESC_SIZE + 12U, voff1_skin);
    finalize_crc(mut, sz);
    assert(em_scene_bundle_open(mut, sz, &b) == ESP_OK);
    assert(strcmp(em_scene_bundle_view_skin(b, 0U), "default") == 0);
    assert(strcmp(em_scene_bundle_view_skin(b, 1U), "alt") == 0);
    assert(em_scene_bundle_skin_view_count(b, "default") == 1U);
    assert(em_scene_bundle_skin_view_count(b, "alt") == 1U);
    assert(em_scene_bundle_skin_view_count(b, "missing") == 0U);
    assert(em_scene_bundle_find_skin_view(b, "alt", 0.0f) == 1);
    assert(em_scene_bundle_find_skin_view(b, "default", 90.0f) == 0);
    assert(em_scene_bundle_find_skin_view(b, "missing", 0.0f) == -1);
    assert(em_scene_bundle_skin_texture_bytes(b, "default") == 96U);
    assert(em_scene_bundle_skin_texture_bytes(b, "alt") == 48U);
    assert(em_scene_bundle_skin_texture_bytes(b, "missing") == 0U);
    assert(em_scene_bundle_skin_texture_bytes(b, NULL) == 96U);
    assert(em_scene_bundle_activate_skin_angle(b, "alt", 0.0f, &asset) == ESP_OK);
    assert(asset != NULL);
    em_scene_bundle_get_stats(b, &st);
    assert(st.active_view_idx == 1U);
    em_scene_bundle_close(b);

    /* 12. Reject unknown profile_expressions bits */
    memcpy(mut, orig, sz);
    wr_u16(mut + voff + 86U, 0x0004U);
    finalize_crc(mut, sz);
    assert(em_scene_bundle_open(mut, sz, &b) == ESP_OK);
    assert(em_scene_bundle_activate_view(b, 0U, &asset) == ESP_ERR_INVALID_ARG);
    em_scene_bundle_close(b);

    free(mut);
    free(orig);
}

static void test_metadata_extensions_and_validation(void)
{
    /* Extend view 0 of the synthetic EMS1 with part marker, profile_expressions,
     * tapered_lids, and a 2-part turn_projection extension. */
    size_t orig_sz = 0;
    uint8_t *orig = build_synthetic_ems1(&orig_sz);
    const uint32_t views_off = rd_u32(orig + 24);
    const uint32_t v0_off = rd_u32(orig + views_off + 4);
    const uint32_t v0_sz = rd_u32(orig + views_off + 8);
    const uint32_t v1_off = rd_u32(orig + views_off + EMS1_VIEW_DESC_SIZE + 4);
    const uint32_t v1_sz = rd_u32(orig + views_off + EMS1_VIEW_DESC_SIZE + 8);

    const uint32_t face_off = (v0_sz + 3U) & ~3U;
    const uint32_t proj_size = 16U + 2U * 24U;
    const uint32_t new_v0_sz = (face_off + EMS1_FACE_SIZE + proj_size + 3U) & ~3U;
    const uint32_t new_v1_off = v0_off + new_v0_sz;
    const size_t new_sz = (size_t)new_v1_off + ((v1_sz + 3U) & ~3U);
    uint8_t *buf = calloc(1, new_sz);
    assert(buf != NULL);
    memcpy(buf, orig, v0_off + v0_sz);
    memcpy(buf + new_v1_off, orig + v1_off, v1_sz);
    wr_u32(buf + views_off + 8, new_v0_sz);
    wr_u32(buf + views_off + EMS1_VIEW_DESC_SIZE + 4, new_v1_off);

    uint8_t *v0 = buf + v0_off;
    /* Set marker on part 0 */
    const uint32_t parts_off = rd_u32(v0 + 100);
    v0[parts_off + 17] = 12U;
    v0[parts_off + 18] = 18U;
    v0[parts_off + 19] = 7U;
    /* Enable face + profile_expressions */
    v0[50] = 1U;
    wr_u16(v0 + 86, EM_SCENE_PROFILE_BLINK | EM_SCENE_PROFILE_SMILE);
    wr_u32(v0 + 136, face_off);

    uint8_t *fp = v0 + face_off;
    wr_i16(fp + 0, -1); /* torso */
    wr_i16(fp + 2, 0);  /* head */
    wr_i16(fp + 4, -1); /* bangs */
    wr_i16(fp + 6, -1); /* arm_l */
    wr_i16(fp + 8, -1); /* arm_r */
    wr_i16(fp + 10, -1); wr_i16(fp + 12, -1);
    wr_i16(fp + 26, -1); wr_i16(fp + 28, -1);
    fp[44] = 1U; /* tapered_lids */
    fp[45] = 2U; /* turn_part_count */
    uint8_t *tp = fp + EMS1_FACE_SIZE;
    wr_f32(tp + 0, 22.5f);
    wr_f32(tp + 4, 28.125f);
    wr_f32(tp + 8, 12.0f);
    wr_f32(tp + 12, 0.07612f);
    /* Part 0: shrink=0 (uniform) */
    wr_u16(tp + 16 + 0, 0U); wr_u16(tp + 16 + 2, 0U);
    wr_f32(tp + 16 + 4, 13.0f); wr_f32(tp + 16 + 8, 13.0f);
    wr_f32(tp + 16 + 12, 0.0f); wr_f32(tp + 16 + 16, 14.0f); wr_f32(tp + 16 + 20, 0.45f);
    /* Part 1: shrink=2 (rigid) */
    wr_u16(tp + 40 + 0, 1U); wr_u16(tp + 40 + 2, 2U);
    wr_f32(tp + 40 + 4, 12.0f); wr_f32(tp + 40 + 8, 12.0f);
    wr_f32(tp + 40 + 12, 0.0f); wr_f32(tp + 40 + 16, 0.0f); wr_f32(tp + 40 + 20, 1.0f);
    finalize_crc(buf, new_sz);

    em_scene_bundle_t *b = NULL;
    const em_scene_asset_t *asset = NULL;
    assert(em_scene_bundle_open(buf, new_sz, &b) == ESP_OK);
    assert(em_scene_bundle_activate_view(b, 0U, &asset) == ESP_OK);
    assert(asset->profile_expressions == (EM_SCENE_PROFILE_BLINK | EM_SCENE_PROFILE_SMILE));
    assert(asset->parts[0].marker_x == 12U && asset->parts[0].marker_y == 18U &&
           asset->parts[0].marker_radius == 7U);
    assert(asset->parts[1].marker_radius == 0U);
    assert(asset->face != NULL && asset->face->tapered_lids);
    assert(fabsf(asset->face->turn_reference_deg - 22.5f) < 1e-4f);
    assert(fabsf(asset->face->turn_limit_deg - 28.125f) < 1e-4f);
    assert(fabsf(asset->face->turn_face_dx - 12.0f) < 1e-4f);
    assert(fabsf(asset->face->turn_width_loss - 0.07612f) < 1e-5f);
    assert(asset->face->turn_part_count == 2U && asset->face->turn_parts != NULL);
    assert(asset->face->turn_parts[0].part == 0U && asset->face->turn_parts[0].shrink == 0U);
    assert(asset->face->turn_parts[1].part == 1U && asset->face->turn_parts[1].shrink == 2U);
    em_scene_bundle_close(b);

    uint8_t *mut = malloc(new_sz);
    assert(mut != NULL);

    /* Reject invalid turn range (ref >= limit) */
    memcpy(mut, buf, new_sz);
    wr_f32(mut + v0_off + face_off + EMS1_FACE_SIZE + 4, 22.5f);
    finalize_crc(mut, new_sz);
    assert(em_scene_bundle_open(mut, new_sz, &b) == ESP_OK);
    assert(em_scene_bundle_activate_view(b, 0U, &asset) == ESP_ERR_INVALID_ARG);
    em_scene_bundle_close(b);

    /* Reject duplicate turn_part index */
    memcpy(mut, buf, new_sz);
    wr_u16(mut + v0_off + face_off + EMS1_FACE_SIZE + 40, 0U);
    finalize_crc(mut, new_sz);
    assert(em_scene_bundle_open(mut, new_sz, &b) == ESP_OK);
    assert(em_scene_bundle_activate_view(b, 0U, &asset) == ESP_ERR_INVALID_ARG);
    em_scene_bundle_close(b);

    /* Reject out-of-range shrink mode (> 2) */
    memcpy(mut, buf, new_sz);
    wr_u16(mut + v0_off + face_off + EMS1_FACE_SIZE + 42, 3U);
    finalize_crc(mut, new_sz);
    assert(em_scene_bundle_open(mut, new_sz, &b) == ESP_OK);
    assert(em_scene_bundle_activate_view(b, 0U, &asset) == ESP_ERR_INVALID_ARG);
    em_scene_bundle_close(b);

    /* Reject truncated turn_parts payload */
    memcpy(mut, buf, new_sz);
    wr_u32(mut + views_off + 8, new_v0_sz - 4U);
    finalize_crc(mut, new_sz);
    assert(em_scene_bundle_open(mut, new_sz, &b) == ESP_OK);
    assert(em_scene_bundle_activate_view(b, 0U, &asset) == ESP_ERR_INVALID_ARG);
    em_scene_bundle_close(b);

    free(mut);
    free(buf);
    free(orig);
}

static int run_file_smoke(const char *path)
{
    FILE *f = fopen(path, "rb");
    assert(f != NULL);
    assert(fseek(f, 0, SEEK_END) == 0);
    long len = ftell(f);
    assert(len > 0);
    rewind(f);
    uint8_t *buf = malloc((size_t)len);
    assert(buf != NULL);
    assert(fread(buf, 1, (size_t)len, f) == (size_t)len);
    fclose(f);

    em_scene_bundle_t *b = NULL;
    assert(em_scene_bundle_open(buf, (size_t)len, &b) == ESP_OK);
    em_scene_bundle_set_texture_cache_bytes(b, 768U * 1024U);
    uint32_t vc = em_scene_bundle_view_count(b);
    assert(vc >= 1U);

    em_canvas_t *canvas = em_canvas_create(480, 480);
    assert(canvas != NULL);
    em_disp_t *disp = em_canvas_display(canvas);
    uint16_t *fb = calloc(480U * 480U, sizeof(uint16_t));
    assert(fb != NULL);

    const em_scene_asset_t *asset = NULL;
    assert(em_scene_bundle_activate_view(b, 0U, &asset) == ESP_OK);
    em_scene_player_t players[2] = {0};
    unsigned active = 0;
    assert(em_scene_player_init(&players[active], disp, asset) == ESP_OK);
    const char *first_skin = em_scene_bundle_view_skin(b, 0U);
    const bool lili = em_scene_player_has_skin(asset, "02");
    if (lili && first_skin[0] == '\0') {
        assert(em_scene_player_set_skin(&players[active], "02") == ESP_OK);
    }
    assert(em_scene_player_advance(&players[active], 0.05f) == ESP_OK);
    const float phase = players[active].time_s;
    const uint32_t front_crc = render_player_checksum(&players[active], canvas, fb, 480U);
    uint32_t last_crc = front_crc;
    for (uint32_t step = 1; vc > 1U && step <= vc; ++step) {
        const uint32_t next_idx = step % vc;
        const float angle = em_scene_bundle_view_angle(b, next_idx);
        const char *skin = em_scene_bundle_view_skin(b, next_idx);
        em_scene_player_t *current = &players[active];
        em_scene_player_t *next = &players[active ^ 1U];
        assert(em_scene_bundle_prepare_skin_angle(b, skin, angle, &asset) == ESP_OK);
        if (next_idx != 0U) {
            assert(asset != current->asset);
        }
        if (step == 1U) {
            /* Reject after player initialization has started, then draw the old view. */
            em_scene_asset_t bad = *asset;
            bad.default_scale = 3.0f;
            assert(em_scene_player_prepare_view(next, current, &bad) == ESP_FAIL);
            em_scene_bundle_finish_view(b, false);
            em_scene_loader_stats_t st = {0};
            em_scene_bundle_get_stats(b, &st);
            assert(st.active_view_idx == 0U);
            assert(render_player_checksum(current, canvas, fb, 480U) == front_crc);
            assert(em_scene_bundle_prepare_skin_angle(b, skin, angle, &asset) == ESP_OK);
        }
        assert(em_scene_player_prepare_view(next, current, asset) == ESP_OK);
        em_scene_player_deinit(current);
        em_scene_bundle_finish_view(b, true);
        active ^= 1U;
        assert(next->time_s == phase);
        if (lili && first_skin[0] == '\0') {
            assert(strcmp(next->presentation_skin, "02") == 0);
        }
        last_crc = render_player_checksum(next, canvas, fb, 480U);
        if (lili && first_skin[0] == '\0' && step < vc) {
            assert(last_crc != front_crc);
        }
    }
    assert(last_crc == front_crc);
    em_scene_player_deinit(&players[active]);

    em_scene_loader_stats_t st = {0};
    em_scene_bundle_get_stats(b, &st);
    printf("EMS1 smoke OK: views=%u textures=%u raw_tex=%u decoded_tex=%u metadata=%u zero_copy=%d\n",
           st.view_count, st.texture_count, st.total_raw_texture_bytes,
           st.decoded_texture_bytes, st.metadata_heap_bytes, (int)st.zero_copy_xip);

    free(fb);
    em_canvas_destroy(canvas);
    em_scene_bundle_close(b);
    free(buf);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc > 1) {
        return run_file_smoke(argv[1]);
    }
    test_valid_roundtrip_cache_and_xip();
    test_malformed_and_truncated_inputs();
    test_metadata_extensions_and_validation();
    printf("test_scene_loader: ALL PASSED\n");
    return 0;
}
