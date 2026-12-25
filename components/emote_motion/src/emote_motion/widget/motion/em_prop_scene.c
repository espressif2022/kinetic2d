/* SPDX-License-Identifier: Apache-2.0 */
#include "emote_motion/widget/em_prop_scene.h"

#include "puff/em_puff.h"

#include <esp_heap_caps.h>
#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include <esp_rom_crc.h>
#endif

enum {
    MAX_VIEWS = 16,
    MAX_HEAD_VIEWS = 16,
    MAX_TEXTURES = 96,
    MAX_CLIPS = 32,
    MAX_KNOTS = 24,
    MAX_DEPTHS = 8,
    MAX_DECODED_BYTES = 3 * 1024 * 1024,
    MAX_HEAD_AREA = 320 * 320,
};

enum {
    SLOT_PROP = 0,
    SLOT_NECK = 1,
    SLOT_FAR_LIMB = 2,
    SLOT_NEAR_LIMB = 8,
    SLOT_MIN_TEXTURES = 18,
};

enum {
    LIMB_UPPER = 0,
    LIMB_FOREARM = 1,
    LIMB_LEFT_HAND = 2,
    LIMB_RIGHT_HAND = 3,
    LIMB_THIGH = 4,
    LIMB_SHIN = 5,
};

enum {
    CH_BODY_FACING = 0,
    CH_BODY_LEAN,
    CH_ROLL,
    CH_SHOULDER_LIFT,
    CH_BODY_X,
    CH_BODY_Y,
    CH_DANCE_LEFT_X,
    CH_DANCE_RIGHT_X,
    CH_DANCE_LEFT_LIFT,
    CH_DANCE_RIGHT_LIFT,
    CH_DANCE_ARM_L_X,
    CH_DANCE_ARM_L_Y,
    CH_DANCE_ARM_R_X,
    CH_DANCE_ARM_R_Y,
    CH_PROP_COUNT,
};

static const char *const kPropChannelNames[CH_PROP_COUNT] = {
    "body_facing",
    "body_lean",
    "roll",
    "shoulder_lift",
    "body_x",
    "body_y",
    "dance_left_x",
    "dance_right_x",
    "dance_left_lift",
    "dance_right_lift",
    "dance_arm_l_x",
    "dance_arm_l_y",
    "dance_arm_r_x",
    "dance_arm_r_y",
};

static const float kRad = 0.017453292519943295f;
static const float kPi = 3.14159265358979323846f;
static const float kTwoPi = 6.28318530717958647692f;

typedef struct {
    const uint16_t *pixels;
    const uint8_t *alpha;
    uint16_t width;
    uint16_t height;
    uint16_t stride;
    uint16_t alpha_stride;
} PropTexture;

typedef struct {
    PropTexture image;
    float x, y;
} Sprite;

typedef struct {
    float yaw;
    uint16_t head;
    uint16_t blouse;
    uint16_t shoe[2];
    float shoe_pivot_x[2];
    float sole_support[2];
} Facing;

typedef struct {
    const Sprite *sprite;
    float x, y;
    float a, b, c, d;
} Part;

typedef struct {
    Part arm[2][3];
    Part leg[2][3];
    Part head;
    Part blouse;
    Part neck;
    em_scene_point_t nape;
    em_scene_point_t hip;
    float hip_x;
    float yaw;
    float head_roll;
    float body_lean;
    em_scene_point_t shoulder[2];
    em_scene_point_t hand[2];
    float wrist_roll[2];
    em_scene_point_t thigh[2], ankle[2];
    float sole[2];
    int screen[2];
    unsigned near_idx;
} Pose;

typedef struct {
    em_scene_point_t center;
    float sx, sy;
    uint32_t impact;
    uint8_t contact;
    int8_t side;
} PropState;

typedef struct {
    uint16_t ms;
    uint8_t contact;
    uint8_t curve;
    uint8_t direction;
    uint8_t flags;
    int8_t side;
    em_scene_point_t center;
    float arc_dx;
    float arc_dy;
} Knot;

typedef struct {
    uint16_t start_ms;
    uint16_t end_ms;
    uint8_t depth;
} DepthSpan;

typedef struct {
    char id[EM_PROP_SCENE_ID_MAX];
    char label[EM_PROP_SCENE_LABEL_MAX];
    float actor_center_x;
    uint32_t duration_ms;
    uint16_t knot_count;
    uint16_t depth_count;
    uint16_t flags;
    Knot knots[MAX_KNOTS];
    DepthSpan depths[MAX_DEPTHS];
} PropClip;

typedef struct {
    uint16_t stage_width;
    uint16_t stage_height;
    uint16_t settle_ms;
    uint16_t flags;
    uint16_t head_left;
    uint16_t head_top;
    uint16_t head_step;
    uint16_t head_cols;
    uint16_t head_rows;
    float stage_floor_y;
    float default_actor_x;
    float settle_actor_x;
    float rest_hip_x;
    float rest_hip_y;
    float rest_nape_x;
    float rest_nape_y;
    float hip_spread_x;
    float shoulder_x;
    float shoulder_y;
    float shoulder_depth;
    float shoe_pivot_y;
    float limb_root_x;
    float limb_root_y;
    float arm_lengths[2];
    float leg_lengths[2];
    float prop_radius;
    float prop_compression;
    float prop_spin_kx;
    float prop_spin_ky;
} StageConfig;

struct em_prop_scene {
    uint8_t *data;
    size_t decoded_bytes;
    StageConfig cfg;
    float view_scale;
    float view_offset_x;
    float view_offset_y;
    uint16_t view_count;
    uint16_t texture_count;
    uint16_t clip_count;
    uint16_t head_count;
    uint16_t ch_idx[CH_PROP_COUNT];
    Facing views[MAX_VIEWS];
    Sprite sprites[MAX_TEXTURES];
    PropClip clips[MAX_CLIPS];
    uint16_t head_yaws[MAX_HEAD_VIEWS];
    uint16_t head_sprites[MAX_HEAD_VIEWS];
    const int8_t *head_flow;
    uint16_t head_width;
    uint16_t head_height;
    size_t head_field_bytes;
    uint16_t *head_colors;
    uint8_t *head_alpha;
};

static uint32_t prop_crc32(const uint8_t *data, size_t len)
{
#if defined(ESP_PLATFORM) && SIZE_MAX <= UINT32_MAX
    return esp_rom_crc32_le(0, data, (uint32_t)len);
#else
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (int b = 0; b < 8; ++b) {
            crc = (crc & 1u) ? ((crc >> 1) ^ 0xEDB88320u) : (crc >> 1);
        }
    }
    return ~crc;
#endif
}

static bool prop_inflate_zlib(const uint8_t *src, size_t src_size, uint8_t *dst, size_t dst_size)
{
    if (src_size < 6 || src_size > ULONG_MAX || dst_size > ULONG_MAX || (src[0] & 15U) != 8 ||
        (src[0] >> 4) > 7 || (src[1] & 32U) || ((src[0] << 8) + src[1]) % 31U) {
        return false;
    }
    unsigned long in = (unsigned long)src_size - 6;
    unsigned long out = (unsigned long)dst_size;
    if (em_puff(dst, &out, src + 2, &in) || out != dst_size || in != src_size - 6) {
        return false;
    }
    enum { ADLER_MOD = 65521, ADLER_CHUNK = 5552 };
    uint32_t a = 1, b = 0;
    size_t rem = dst_size;
    while (rem) {
        const size_t chunk = rem < ADLER_CHUNK ? rem : ADLER_CHUNK;
        for (size_t i = 0; i < chunk; ++i) {
            a += dst[i];
            b += a;
        }
        a %= ADLER_MOD;
        b %= ADLER_MOD;
        dst += chunk;
        rem -= chunk;
    }
    const uint8_t *sum = src + src_size - 4;
    return (b >> 8) == sum[0] && (b & 255) == sum[1] && (a >> 8) == sum[2] && (a & 255) == sum[3];
}

typedef struct {
    const uint8_t *p;
    const uint8_t *end;
    bool valid;
} Reader;

static const uint8_t *read_bytes(Reader *r, size_t n)
{
    if (!r->valid || n > (size_t)(r->end - r->p)) {
        r->valid = false;
        return NULL;
    }
    const uint8_t *out = r->p;
    r->p += n;
    return out;
}

static uint8_t read_u8(Reader *r)
{
    const uint8_t *p = read_bytes(r, 1);
    return p ? *p : 0;
}

static uint16_t read_u16(Reader *r)
{
    const uint8_t *p = read_bytes(r, 2);
    return p ? (uint16_t)(p[0] | ((uint16_t)p[1] << 8)) : 0;
}

static uint32_t read_u32_raw(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static float read_f32(Reader *r)
{
    const uint8_t *p = read_bytes(r, 4);
    uint32_t bits = p ? read_u32_raw(p) : 0;
    float value = 0.0f;
    memcpy(&value, &bits, sizeof(value));
    if (!isfinite(value)) {
        r->valid = false;
    }
    return value;
}

static bool load_prp1(em_prop_scene_t *scene, const uint8_t *bank, size_t size,
                      uint32_t expected_crc)
{
    if (!bank || size <= EM_PROP_SCENE_HEADER_SIZE) {
        return false;
    }
    if (bank[0] != EM_PROP_SCENE_MAGIC_0 || bank[1] != EM_PROP_SCENE_MAGIC_1 ||
        bank[2] != EM_PROP_SCENE_MAGIC_2 || bank[3] != EM_PROP_SCENE_MAGIC_3) {
        return false;
    }

    const uint32_t version = read_u32_raw(bank + 4);
    const uint32_t embin_crc = read_u32_raw(bank + 8);
    const uint32_t decoded_size = read_u32_raw(bank + 12);
    const uint32_t payload_crc = read_u32_raw(bank + 16);

    if (version != EM_PROP_SCENE_VERSION) {
        return false;
    }
    if (expected_crc != 0 && embin_crc != expected_crc) {
        return false;
    }
    if (decoded_size < 116U || decoded_size > MAX_DECODED_BYTES) {
        return false;
    }

    scene->data = (uint8_t *)heap_caps_malloc(decoded_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!scene->data) {
        return false;
    }
    scene->decoded_bytes = decoded_size;

    if (!prop_inflate_zlib(bank + EM_PROP_SCENE_HEADER_SIZE,
                           size - EM_PROP_SCENE_HEADER_SIZE,
                           scene->data, decoded_size)) {
        return false;
    }
    if (prop_crc32(scene->data, decoded_size) != payload_crc) {
        return false;
    }

    Reader r = {scene->data, scene->data + decoded_size, true};
    scene->view_count = read_u16(&r);
    scene->texture_count = read_u16(&r);
    scene->clip_count = read_u16(&r);
    scene->head_count = read_u16(&r);

    StageConfig *c = &scene->cfg;
    c->stage_width = read_u16(&r);
    c->stage_height = read_u16(&r);
    c->settle_ms = read_u16(&r);
    c->flags = read_u16(&r);
    c->head_left = read_u16(&r);
    c->head_top = read_u16(&r);
    c->head_step = read_u16(&r);
    c->head_cols = read_u16(&r);
    c->head_rows = read_u16(&r);
    (void)read_u16(&r);

    c->stage_floor_y = read_f32(&r);
    c->default_actor_x = read_f32(&r);
    c->settle_actor_x = read_f32(&r);
    c->rest_hip_x = read_f32(&r);
    c->rest_hip_y = read_f32(&r);
    c->rest_nape_x = read_f32(&r);
    c->rest_nape_y = read_f32(&r);
    c->hip_spread_x = read_f32(&r);
    c->shoulder_x = read_f32(&r);
    c->shoulder_y = read_f32(&r);
    c->shoulder_depth = read_f32(&r);
    c->shoe_pivot_y = read_f32(&r);
    c->limb_root_x = read_f32(&r);
    c->limb_root_y = read_f32(&r);
    c->arm_lengths[0] = read_f32(&r);
    c->arm_lengths[1] = read_f32(&r);
    c->leg_lengths[0] = read_f32(&r);
    c->leg_lengths[1] = read_f32(&r);
    c->prop_radius = read_f32(&r);
    c->prop_compression = read_f32(&r);
    c->prop_spin_kx = read_f32(&r);
    c->prop_spin_ky = read_f32(&r);

    if (!r.valid) {
        return false;
    }
    if (scene->view_count == 0 || scene->view_count > MAX_VIEWS) {
        return false;
    }
    if (scene->texture_count < SLOT_MIN_TEXTURES || scene->texture_count > MAX_TEXTURES) {
        return false;
    }
    if (scene->clip_count == 0 || scene->clip_count > MAX_CLIPS) {
        return false;
    }
    if (scene->head_count != 0 &&
        (scene->head_count < 2 || scene->head_count > MAX_HEAD_VIEWS)) {
        return false;
    }
    if (c->stage_width < 16 || c->stage_width > 1024 ||
        c->stage_height < 16 || c->stage_height > 1024) {
        return false;
    }
    if (c->arm_lengths[0] <= 1.0f || c->arm_lengths[1] <= 1.0f ||
        c->leg_lengths[0] <= 1.0f || c->leg_lengths[1] <= 1.0f ||
        c->prop_radius <= 0.5f || c->prop_compression < 0.0f ||
        c->prop_compression > 0.6f) {
        return false;
    }

    for (unsigned i = 0; i < scene->view_count; ++i) {
        Facing *v = &scene->views[i];
        v->yaw = read_f32(&r);
        v->head = read_u16(&r);
        v->blouse = read_u16(&r);
        v->shoe[0] = read_u16(&r);
        v->shoe[1] = read_u16(&r);
        v->shoe_pivot_x[0] = read_f32(&r);
        v->shoe_pivot_x[1] = read_f32(&r);
        v->sole_support[0] = read_f32(&r);
        v->sole_support[1] = read_f32(&r);
        if (!r.valid || v->yaw < 0.0f || v->yaw > 180.0f ||
            v->head >= scene->texture_count || v->blouse >= scene->texture_count ||
            v->shoe[0] >= scene->texture_count || v->shoe[1] >= scene->texture_count) {
            return false;
        }
    }

    for (unsigned i = 0; i < scene->texture_count; ++i) {
        Sprite *sp = &scene->sprites[i];
        sp->x = (float)(int16_t)read_u16(&r);
        sp->y = (float)(int16_t)read_u16(&r);
        const uint16_t w = read_u16(&r);
        const uint16_t h = read_u16(&r);
        if (!r.valid || w == 0 || h == 0 || w > c->stage_width || h > c->stage_height) {
            return false;
        }
        const size_t area = (size_t)w * (size_t)h;
        const uint8_t *pixels = read_bytes(&r, 2U * area);
        const uint8_t *alpha = read_bytes(&r, area);
        if (area & 1U) {
            (void)read_bytes(&r, 1);
        }
        if (!r.valid) {
            return false;
        }
        sp->image = (PropTexture){
            (const uint16_t *)pixels, alpha, w, h, w, w,
        };
    }

    for (unsigned k = 0; k < scene->clip_count; ++k) {
        PropClip *clip = &scene->clips[k];
        const uint8_t *id_bytes = read_bytes(&r, sizeof(clip->id));
        const uint8_t *label_bytes = read_bytes(&r, sizeof(clip->label));
        if (!id_bytes || !label_bytes ||
            !memchr(id_bytes, 0, sizeof(clip->id)) || id_bytes[0] == 0 ||
            !memchr(label_bytes, 0, sizeof(clip->label))) {
            return false;
        }
        memcpy(clip->id, id_bytes, sizeof(clip->id));
        memcpy(clip->label, label_bytes, sizeof(clip->label));
        clip->actor_center_x = read_f32(&r);
        clip->knot_count = read_u16(&r);
        clip->depth_count = read_u16(&r);
        clip->flags = read_u16(&r);
        (void)read_u16(&r);

        if (!r.valid || clip->knot_count < 2 || clip->knot_count > MAX_KNOTS ||
            clip->depth_count > MAX_DEPTHS) {
            return false;
        }

        for (unsigned i = 0; i < clip->knot_count; ++i) {
            Knot *kn = &clip->knots[i];
            kn->ms = read_u16(&r);
            kn->contact = read_u8(&r);
            kn->curve = read_u8(&r);
            kn->direction = read_u8(&r);
            kn->flags = read_u8(&r);
            kn->side = (int8_t)read_u8(&r);
            (void)read_u8(&r);
            kn->center.x = (float)(int16_t)read_u16(&r);
            kn->center.y = (float)(int16_t)read_u16(&r);
            kn->arc_dx = (float)(int16_t)read_u16(&r);
            kn->arc_dy = (float)(int16_t)read_u16(&r);
            if (!r.valid || kn->contact > EM_PROP_CONTACT_HAND ||
                kn->curve > EM_PROP_CURVE_RETURN ||
                kn->direction > EM_PROP_DIR_RIGHT ||
                (i > 0 && kn->ms <= clip->knots[i - 1].ms)) {
                return false;
            }
        }
        for (unsigned i = 0; i < clip->depth_count; ++i) {
            DepthSpan *d = &clip->depths[i];
            d->start_ms = read_u16(&r);
            d->end_ms = read_u16(&r);
            d->depth = read_u8(&r);
            (void)read_u8(&r);
            if (!r.valid || d->start_ms >= d->end_ms || d->depth > EM_PROP_DEPTH_WAIST) {
                return false;
            }
        }
    }

    if (scene->head_count > 0) {
        if (c->head_step < 2 || c->head_step > 64 ||
            c->head_cols < 2 || c->head_cols > 48 ||
            c->head_rows < 2 || c->head_rows > 48) {
            return false;
        }
        const size_t hw = (size_t)(c->head_cols - 1U) * c->head_step;
        const size_t hh = (size_t)(c->head_rows - 1U) * c->head_step;
        if (hw == 0 || hh == 0 || hw * hh > MAX_HEAD_AREA) {
            return false;
        }
        scene->head_width = (uint16_t)hw;
        scene->head_height = (uint16_t)hh;
        scene->head_field_bytes = (size_t)c->head_rows * c->head_cols * 2U;

        for (unsigned i = 0; i < scene->head_count; ++i) {
            const uint16_t yaw = read_u16(&r);
            const uint16_t sprite = read_u16(&r);
            if (!r.valid || sprite >= scene->texture_count || yaw > 180U ||
                (i > 0 && yaw <= scene->head_yaws[i - 1])) {
                return false;
            }
            scene->head_yaws[i] = yaw;
            scene->head_sprites[i] = sprite;
        }
        if (scene->head_yaws[0] != 0 ||
            scene->head_yaws[scene->head_count - 1] != 180U) {
            return false;
        }

        const size_t total_flow =
            4U * scene->head_field_bytes * (size_t)(scene->head_count - 1U);
        scene->head_flow = (const int8_t *)read_bytes(&r, total_flow);
        if (!r.valid) {
            return false;
        }

        const size_t head_area = hw * hh;
        scene->head_colors =
            (uint16_t *)heap_caps_malloc(head_area * 3U, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!scene->head_colors) {
            return false;
        }
        scene->head_alpha = (uint8_t *)(scene->head_colors + head_area);
    }

    return r.valid && r.p == r.end;
}

static void solve_ik2(em_scene_point_t root, em_scene_point_t goal, float l1, float l2,
                      int bend_sign, em_scene_point_t *out_mid, em_scene_point_t *out_end)
{
    const float dx = goal.x - root.x;
    const float dy = goal.y - root.y;
    const float max_r = fmaxf(0.001f, (l1 + l2) * 0.999f);
    const float min_r = fabsf(l1 - l2) + 0.001f;
    float d = hypotf(dx, dy);
    float ux = 0.0f;
    float uy = 1.0f;
    if (d > 1e-5f) {
        ux = dx / d;
        uy = dy / d;
    }
    if (d > max_r) d = max_r;
    if (d < min_r) d = min_r;
    const float cos_a = fmaxf(-1.0f, fminf(1.0f, (l1 * l1 + d * d - l2 * l2) / (2.0f * l1 * d)));
    const float sin_a = sqrtf(fmaxf(0.0f, 1.0f - cos_a * cos_a));
    const float bs = bend_sign >= 0 ? 1.0f : -1.0f;
    const float px = -uy * bs;
    const float py = ux * bs;
    out_mid->x = root.x + l1 * (cos_a * ux + sin_a * px);
    out_mid->y = root.y + l1 * (cos_a * uy + sin_a * py);
    out_end->x = root.x + d * ux;
    out_end->y = root.y + d * uy;
}

static float lerp_f(float a, float b, float t)
{
    return a + (b - a) * t;
}

static float smoothstep(float low, float high, float value)
{
    if (high <= low) {
        return value >= high ? 1.0f : 0.0f;
    }
    float t = fmaxf(0.0f, fminf(1.0f, (value - low) / (high - low)));
    return t * t * (3.0f - 2.0f * t);
}

static float control_val(const em_prop_scene_t *scene, const em_action_runtime_t *rt, int ch_slot)
{
    const uint16_t idx = scene->ch_idx[ch_slot];
    if (!rt || idx == UINT16_MAX || !rt->asset || idx >= rt->asset->channel_count) {
        return 0.0f;
    }
    return rt->channels[idx];
}

static const PropClip *find_clip(const em_prop_scene_t *scene, const char *name)
{
    if (!scene || !name) {
        return NULL;
    }
    for (unsigned i = 0; i < scene->clip_count; ++i) {
        if (strcmp(scene->clips[i].id, name) == 0) {
            return &scene->clips[i];
        }
    }
    return NULL;
}

static const Facing *nearest_view(const em_prop_scene_t *scene, float yaw)
{
    const Facing *view = &scene->views[0];
    for (unsigned i = 1; i < scene->view_count; ++i) {
        if (fabsf(scene->views[i].yaw - yaw) < fabsf(view->yaw - yaw)) {
            view = &scene->views[i];
        }
    }
    return view;
}

static em_scene_point_t rotate_at(em_scene_point_t point, em_scene_point_t pivot, float angle)
{
    const float c = cosf(angle);
    const float s = sinf(angle);
    const float x = point.x - pivot.x;
    const float y = point.y - pivot.y;
    return (em_scene_point_t){pivot.x + x * c - y * s, pivot.y + x * s + y * c};
}

static Part place_part(const Sprite *sprite, em_scene_point_t pivot, em_scene_point_t at,
                       float angle, float sx, float sy)
{
    const float c = cosf(angle);
    const float s = sinf(angle);
    Part part = {sprite, at.x, at.y, c * sx, -s * sy, s * sx, c * sy};
    const float x = sprite->x - pivot.x;
    const float y = sprite->y - pivot.y;
    part.x += part.a * x + part.b * y;
    part.y += part.c * x + part.d * y;
    return part;
}

static float down_angle(em_scene_point_t a, em_scene_point_t b)
{
    return atan2f(a.x - b.x, b.y - a.y);
}

static Part place_segment(const Sprite *sprite, em_scene_point_t pivot,
                          em_scene_point_t a, em_scene_point_t b, float length)
{
    const float scale = hypotf(b.x - a.x, b.y - a.y) / length;
    return place_part(sprite, pivot, a, down_angle(a, b), 1.0f, scale);
}

static em_scene_point_t project_joint(float center_x, float x, float y, float depth,
                                      int side, bool near_limb, float sy, float cy)
{
    return (em_scene_point_t){
        center_x + side * x * cy + (depth + (near_limb ? 2.0f : -7.0f) * fabsf(sy)) * sy,
        y,
    };
}

static int hand_guide(const PropClip *clip, float ms, int side)
{
    if (!clip) {
        return -1;
    }
    for (unsigned i = 0; i < clip->knot_count; ++i) {
        const Knot *key = &clip->knots[i];
        if (key->contact != EM_PROP_CONTACT_HAND || key->side != side) {
            continue;
        }
        if (fabsf(ms - (float)key->ms) <= 80.0f) {
            return key->direction;
        }
        if (i + 1 < clip->knot_count && ms >= (float)key->ms &&
            ms <= (float)clip->knots[i + 1].ms &&
            clip->knots[i + 1].contact == EM_PROP_CONTACT_HAND &&
            clip->knots[i + 1].side == side &&
            clip->knots[i + 1].direction == key->direction) {
            return key->direction;
        }
    }
    return -1;
}

static void solve_actor_pose(const em_prop_scene_t *scene, const em_action_runtime_t *rt,
                             const PropClip *clip, float ms, float settle, Pose *pose)
{
    const StageConfig *c = &scene->cfg;
    const bool cross_feet = clip && (clip->flags & EM_PROP_CLIP_FLAG_CROSS_FEET);
    const float yaw = remainderf(control_val(scene, rt, CH_BODY_FACING), 360.0f) * (1.0f - settle);
    const float mirror = yaw < 0.0f ? -1.0f : 1.0f;
    const float torso = control_val(scene, rt, CH_BODY_LEAN) * (1.0f - settle);
    const float head_roll = control_val(scene, rt, CH_ROLL) * (1.0f - settle);
    const float lift = control_val(scene, rt, CH_SHOULDER_LIFT) * (1.0f - settle);
    const float base_center = clip ? clip->actor_center_x : c->default_actor_x;
    const float actor_center =
        cross_feet ? base_center : lerp_f(base_center, c->settle_actor_x, settle);
    const float hip_x = actor_center + control_val(scene, rt, CH_BODY_X) * (1.0f - settle);
    const float drop = control_val(scene, rt, CH_BODY_Y) * (1.0f - settle);
    const float sy = sinf(yaw * kRad);
    const float cy = cosf(yaw * kRad);

    const Facing *view = nearest_view(scene, fabsf(yaw));
    const Sprite *sprites = scene->sprites;

    const em_scene_point_t rest_hip = {c->rest_hip_x, c->rest_hip_y};
    const em_scene_point_t hip = {hip_x, c->rest_hip_y + drop};
    const em_scene_point_t rest_nape = {c->rest_nape_x, c->rest_nape_y};
    em_scene_point_t nape = rotate_at(rest_nape, rest_hip, torso);
    nape.x += hip.x - rest_hip.x - fabsf(torso / kRad) * 0.42f;
    nape.y += drop + fmaxf(torso / kRad, 0.0f) * 0.40f;

    pose->nape = nape;
    pose->hip = hip;
    pose->hip_x = hip_x;
    pose->yaw = yaw;
    pose->head_roll = head_roll;
    pose->body_lean = torso;
    pose->head = place_part(&sprites[view->head], rest_nape, nape, head_roll, mirror, 1.0f);
    pose->blouse = place_part(&sprites[view->blouse], rest_hip, hip, torso, mirror, 1.0f);
    pose->neck = place_part(&sprites[SLOT_NECK], rest_hip, hip, torso, 1.0f, 1.0f);

    const float foot_x[2] = {
        control_val(scene, rt, CH_DANCE_LEFT_X),
        control_val(scene, rt, CH_DANCE_RIGHT_X),
    };
    const float foot_lift[2] = {
        control_val(scene, rt, CH_DANCE_LEFT_LIFT),
        control_val(scene, rt, CH_DANCE_RIGHT_LIFT),
    };
    const float wrist_x[2] = {
        control_val(scene, rt, CH_DANCE_ARM_L_X),
        control_val(scene, rt, CH_DANCE_ARM_R_X),
    };
    const float wrist_y[2] = {
        control_val(scene, rt, CH_DANCE_ARM_L_Y),
        control_val(scene, rt, CH_DANCE_ARM_R_Y),
    };

    const float crossing = smoothstep(52.0f, 135.0f, fabsf(yaw));
    pose->near_idx = yaw < 0.0f ? 1U : 0U;
    const em_scene_point_t local_root = {c->limb_root_x, c->limb_root_y};

    for (unsigned i = 0; i < 2; ++i) {
        const int side = i ? 1 : -1;
        const int screen_side = fabsf(yaw) >= 90.0f ? -side : side;
        pose->screen[i] = screen_side;
        const unsigned projected = screen_side < 0 ? 0U : 1U;
        const bool near_limb = (i == pose->near_idx);
        const Sprite *limb = sprites + (near_limb ? SLOT_NEAR_LIMB : SLOT_FAR_LIMB);

        float foot_raise = cross_feet ? lerp_f(foot_lift[i], foot_lift[1 - i], crossing)
                                      : foot_lift[projected];
        float foot_offset = cross_feet ? lerp_f(foot_x[i], foot_x[1 - i], crossing)
                                       : foot_x[projected] * (0.63f + 0.37f * fabsf(cy));
        foot_offset = lerp_f(foot_offset, screen_side * 33.0f, settle);
        foot_raise *= (1.0f - settle);
        if (settle > 0.0f) {
            const float step = smoothstep(i * 0.40f, 0.40f + i * 0.46f, settle);
            foot_raise += 10.0f * sinf(kPi * step);
        }

        const float ankle_x = actor_center + foot_offset;
        pose->sole[i] = c->stage_floor_y - foot_raise;
        const unsigned shoe = mirror < 0.0f ? (1U - i) : i;
        const em_scene_point_t ankle = {ankle_x, pose->sole[i] - view->sole_support[shoe]};
        const em_scene_point_t thigh = {
            hip_x + side * c->hip_spread_x * cy + (near_limb ? 3.0f : -8.0f) * fabsf(sy) * sy,
            c->rest_hip_y + drop + screen_side * (torso / kRad) * 0.12f,
        };
        pose->thigh[i] = thigh;
        pose->ankle[i] = ankle;
        em_scene_point_t knee, end;
        solve_ik2(thigh, ankle, c->leg_lengths[0], c->leg_lengths[1], -screen_side, &knee, &end);
        pose->leg[i][0] = place_segment(&limb[LIMB_THIGH], local_root, thigh, knee, c->leg_lengths[0]);
        const em_scene_point_t shin_pivot = {local_root.x, local_root.y + c->leg_lengths[0]};
        pose->leg[i][1] = place_segment(&limb[LIMB_SHIN], shin_pivot, knee, ankle, c->leg_lengths[1]);
        const float kick_blend = smoothstep(14.0f, 36.0f, foot_raise);
        const float shoe_angle =
            kick_blend * fmaxf(-0.65f, fminf(0.65f, down_angle(knee, ankle) * 0.65f));
        pose->leg[i][2] = place_part(&sprites[view->shoe[shoe]],
                                     (em_scene_point_t){view->shoe_pivot_x[shoe], c->shoe_pivot_y},
                                     ankle, shoe_angle, mirror, 1.0f);

        em_scene_point_t shoulder =
            project_joint(c->rest_hip_x, c->shoulder_x, c->shoulder_y, c->shoulder_depth,
                          side, near_limb, sy, cy);
        shoulder = rotate_at(shoulder, rest_hip, torso);
        shoulder.x += hip.x - rest_hip.x;
        shoulder.y += drop + (cross_feet ? (near_limb ? lift : -0.54f * lift) : screen_side * lift);
        if (!cross_feet) {
            shoulder.x += screen_side * 6.0f * fabsf(sy);
        }

        const unsigned offset = cross_feet ? i : projected;
        const float dx = wrist_x[offset];
        const em_scene_point_t wrist_goal = {
            shoulder.x + lerp_f(dx, screen_side * 12.0f, settle),
            shoulder.y + lerp_f(wrist_y[offset], 46.0f, settle),
        };
        em_scene_point_t elbow, wrist;
        solve_ik2(shoulder, wrist_goal, c->arm_lengths[0], c->arm_lengths[1],
                  -screen_side, &elbow, &wrist);
        pose->arm[i][0] = place_segment(&limb[LIMB_UPPER], local_root, shoulder, elbow, c->arm_lengths[0]);
        const em_scene_point_t elbow_pivot = {local_root.x, local_root.y + c->arm_lengths[0]};
        pose->arm[i][1] = place_segment(&limb[LIMB_FOREARM], elbow_pivot, elbow, wrist, c->arm_lengths[1]);
        const em_scene_point_t wrist_pivot = {elbow_pivot.x, elbow_pivot.y + c->arm_lengths[1]};

        const int guide = hand_guide(clip, ms, screen_side);
        static const float hand_angle[4] = {0.0f, 3.14159265f, 1.57079633f, -1.57079633f};
        const float natural = down_angle(elbow, wrist);
        const float rotation =
            guide < 0 ? natural
                      : hand_angle[guide] +
                            remainderf(natural - hand_angle[guide], kTwoPi) * settle;
        pose->arm[i][2] =
            place_part(&limb[i ? LIMB_RIGHT_HAND : LIMB_LEFT_HAND], wrist_pivot, wrist,
                       rotation, 1.0f, 1.0f);
        pose->shoulder[i] = shoulder;
        pose->hand[i] = wrist;
        pose->wrist_roll[i] = rotation;
    }
}

static unsigned arm_for_screen_side(const Pose *pose, int screen_side)
{
    return pose->screen[0] == screen_side ? 0U : 1U;
}

static em_scene_point_t solve_shoulder_contact(const StageConfig *c, const Pose *pose,
                                               unsigned arm_idx, int side)
{
    const Part *arm = &pose->arm[arm_idx][0];
    const PropTexture *tex = &arm->sprite->image;
    const em_scene_point_t shoulder = pose->shoulder[arm_idx];
    float cx = side * shoulder.x;
    const float cy = shoulder.y + 7.0f;
    const float rx = c->prop_radius * (1.0f - 0.70f * c->prop_compression);
    const float ry = c->prop_radius * (1.0f + 0.55f * c->prop_compression);
    for (unsigned y = 0; y < tex->height; ++y) {
        for (unsigned x = 0; x < tex->width; ++x) {
            if (tex->alpha[y * tex->alpha_stride + x] < 145) {
                continue;
            }
            const float u = x + 0.5f;
            const float v = y + 0.5f;
            const float py = arm->y + arm->c * u + arm->d * v;
            const float dist = (py - cy) / ry;
            if (fabsf(dist) >= 1.0f || py < shoulder.y - 7.0f || py > shoulder.y + 16.0f) {
                continue;
            }
            const float px = arm->x + arm->a * u + arm->b * v;
            cx = fmaxf(cx, side * px + rx * sqrtf(1.0f - dist * dist));
        }
    }
    return (em_scene_point_t){side * cx, cy};
}

static em_scene_point_t solve_hand_contact(const StageConfig *c, const Pose *pose,
                                           unsigned arm_idx, unsigned direction)
{
    const Part *hand = &pose->arm[arm_idx][2];
    const PropTexture *tex = &hand->sprite->image;
    const bool vertical = (direction == EM_PROP_DIR_UP || direction == EM_PROP_DIR_DOWN);
    const float sign = (direction == EM_PROP_DIR_LEFT || direction == EM_PROP_DIR_UP) ? -1.0f : 1.0f;
    float lateral = vertical ? pose->hand[arm_idx].x : pose->hand[arm_idx].y;
    float peak = -1000.0f;
    float tips = 0.0f;
    unsigned count = 0;

    for (unsigned row = 0; row < tex->height; ++row) {
        for (unsigned col = 0; col < tex->width; ++col) {
            if (tex->alpha[row * tex->alpha_stride + col] < 145) {
                continue;
            }
            const float u = col + 0.5f;
            const float v = row + 0.5f;
            const float x = hand->x + hand->a * u + hand->b * v;
            const float y = hand->y + hand->c * u + hand->d * v;
            const float out = (vertical ? y : x) * sign;
            const float across = vertical ? x : y;
            if (out > peak + 4.0f) {
                tips = 0.0f;
                count = 0;
            }
            peak = fmaxf(peak, out);
            if (out >= peak - 4.0f) {
                tips += across;
                ++count;
            }
        }
    }
    if (count) {
        lateral = tips / (float)count;
    }

    float edge = peak;
    for (unsigned row = 0; row < tex->height; ++row) {
        for (unsigned col = 0; col < tex->width; ++col) {
            if (tex->alpha[row * tex->alpha_stride + col] < 145) {
                continue;
            }
            const float u = col + 0.5f;
            const float v = row + 0.5f;
            const float x = hand->x + hand->a * u + hand->b * v;
            const float y = hand->y + hand->c * u + hand->d * v;
            const float off = ((vertical ? x : y) - lateral) / c->prop_radius;
            if (fabsf(off) < 1.0f) {
                edge = fmaxf(edge, sign * (vertical ? y : x) +
                                       c->prop_radius * sqrtf(1.0f - off * off));
            }
        }
    }
    return vertical ? (em_scene_point_t){lateral, sign * edge}
                    : (em_scene_point_t){sign * edge, lateral};
}

static em_scene_point_t resolve_contact(const StageConfig *c, const Pose *pose, const Knot *key)
{
    if (key->contact == EM_PROP_CONTACT_SHOULDER) {
        return solve_shoulder_contact(c, pose, arm_for_screen_side(pose, key->side), key->side);
    }
    if (key->contact == EM_PROP_CONTACT_HAND) {
        return solve_hand_contact(c, pose, arm_for_screen_side(pose, key->side), key->direction);
    }
    if (key->contact == EM_PROP_CONTACT_GROUND) {
        return (em_scene_point_t){key->center.x, c->stage_floor_y - c->prop_radius * 0.865f};
    }
    return key->center;
}

static PropState sample_prop_track(const StageConfig *c, const PropClip *clip,
                                   const Pose *pose, uint32_t ms, uint32_t duration_ms)
{
    const unsigned n = clip->knot_count;
    const Knot *first_knot = &clip->knots[0];
    const Knot *last_knot = &clip->knots[n - 1];
    const float floor_y = c->stage_floor_y - c->prop_radius;

    const bool wrapped = (ms < first_knot->ms || ms > last_knot->ms) && duration_ms > last_knot->ms;
    const Knot *prev = first_knot;
    const Knot *next = first_knot;
    float t0 = (float)first_knot->ms;
    float t1 = (float)first_knot->ms;
    float eval_ms = (float)ms;
    uint32_t hit = 0;

    if (wrapped) {
        prev = last_knot;
        next = first_knot;
        t0 = (float)last_knot->ms;
        t1 = (float)(duration_ms + first_knot->ms);
        eval_ms = ms < first_knot->ms ? (float)(ms + duration_ms) : (float)ms;
    } else {
        for (unsigned i = 0; i < n; ++i) {
            next = &clip->knots[i];
            if (next->contact == EM_PROP_CONTACT_SHOULDER) {
                ++hit;
            }
            if (ms <= next->ms) {
                break;
            }
            prev = next;
        }
        t0 = (float)prev->ms;
        t1 = (float)next->ms;
    }

    PropState st = {next->center, 1.0f, 1.0f, 0, EM_PROP_CONTACT_AIR, 0};
    if (!wrapped && (ms == next->ms || prev == next)) {
        st.contact = next->contact;
        st.side = next->side;
        st.center = pose ? resolve_contact(c, pose, next) : next->center;
        if (st.contact == EM_PROP_CONTACT_SHOULDER) {
            st.impact = hit;
            st.sx = 1.0f - 0.70f * c->prop_compression;
            st.sy = 1.0f + 0.55f * c->prop_compression;
        } else if (st.contact == EM_PROP_CONTACT_GROUND) {
            st.sx = 1.0675f;
            st.sy = 0.865f;
            st.center.y = c->stage_floor_y - c->prop_radius * st.sy;
        }
    } else if (!wrapped && prev->contact == EM_PROP_CONTACT_HAND &&
               next->contact == EM_PROP_CONTACT_HAND &&
               prev->side == next->side && prev->direction == next->direction) {
        st.center = pose ? resolve_contact(c, pose, prev) : prev->center;
        st.contact = EM_PROP_CONTACT_HAND;
        st.side = prev->side;
    } else {
        const float span = t1 - t0;
        const float t = span > 0.0f ? fmaxf(0.0f, fminf(1.0f, (eval_ms - t0) / span)) : 0.0f;
        const float y0 = prev->contact == EM_PROP_CONTACT_GROUND ? floor_y : prev->center.y;
        const float y1 = next->contact == EM_PROP_CONTACT_GROUND ? floor_y : next->center.y;
        float x = 0.0f;
        float y = 0.0f;

        switch (next->curve) {
        case EM_PROP_CURVE_GLIDE:
            x = lerp_f(prev->center.x, next->center.x, t);
            y = lerp_f(y0, y1, t);
            break;
        case EM_PROP_CURVE_FALL:
            x = lerp_f(prev->center.x, next->center.x, t);
            y = lerp_f(y0, y1, powf(t, 1.65f));
            break;
        case EM_PROP_CURVE_RISE:
            x = lerp_f(prev->center.x, next->center.x, t);
            y = lerp_f(y0, y1, 1.0f - powf(1.0f - t, 1.7f));
            break;
        case EM_PROP_CURVE_DRIVE: {
            const float u = t * t * (3.0f - 2.0f * t);
            x = lerp_f(prev->center.x, next->center.x, u);
            y = lerp_f(y0, y1, powf(t, 1.45f));
            break;
        }
        case EM_PROP_CURVE_ARC: {
            const float arc = 4.0f * t * (1.0f - t);
            x = lerp_f(prev->center.x, next->center.x, t) + next->arc_dx * arc;
            y = lerp_f(y0, y1, t) + next->arc_dy * arc;
            break;
        }
        case EM_PROP_CURVE_LAUNCH:
            x = lerp_f(prev->center.x, next->center.x, 0.28f * t + 0.72f * t * t);
            y = lerp_f(y0, y1, 1.0f - (1.0f - t) * (1.0f - t));
            break;
        case EM_PROP_CURVE_RETURN: {
            const float u = (1.0f - t) * (1.0f - t);
            x = lerp_f(prev->center.x, next->center.x, 1.0f - u * u);
            y = lerp_f(y0, y1, 0.23f * t + 0.77f * t * t);
            break;
        }
        case EM_PROP_CURVE_EASE:
        default: {
            const float u = t * t * (3.0f - 2.0f * t);
            x = lerp_f(prev->center.x, next->center.x, u);
            y = lerp_f(y0, y1, u);
            break;
        }
        }
        st.center = (em_scene_point_t){x, y};
    }

    if (!st.impact && c->prop_compression > 0.0f) {
        for (unsigned i = 0; i < n; ++i) {
            if (clip->knots[i].contact != EM_PROP_CONTACT_SHOULDER) {
                continue;
            }
            const float dist = fabsf((float)ms - (float)clip->knots[i].ms);
            if (dist < 32.0f) {
                const float squish = c->prop_compression * (1.0f - smoothstep(0.0f, 32.0f, dist));
                st.sx = 1.0f - 0.70f * squish;
                st.sy = 1.0f + 0.55f * squish;
                break;
            }
        }
    }

    return st;
}

static uint16_t blend565(uint16_t over, uint16_t under, uint8_t alpha)
{
    const uint32_t mask = 0x07e0f81fU;
    const unsigned weight = ((unsigned)alpha + 4U - (alpha > 128U)) >> 3U;
    const uint32_t fg = (over | ((uint32_t)over << 16)) & mask;
    const uint32_t bg = (under | ((uint32_t)under << 16)) & mask;
    const uint32_t res = (bg + (((fg - bg) * weight) >> 5U)) & mask;
    return (uint16_t)(res | (res >> 16U));
}

static bool clip_texel_span(int32_t start, int32_t step, int32_t limit, int *first, int *last)
{
    if (step < 0) {
        start = limit - 1 - start;
        step = -step;
    }
    const int32_t low = start + (*first) * step;
    const int32_t high = start + (*last) * step;
    if (high < 0 || low >= limit) {
        return false;
    }
    if (low < 0) {
        *first += 1 + (-1 - low) / step;
    }
    if (high >= limit) {
        *last -= 1 + (high - limit) / step;
    }
    return *first <= *last;
}

static void draw_part(const em_prop_scene_t *scene, uint16_t *pixels,
                      uint16_t surf_w, uint16_t surf_h, size_t stride,
                      const Part *part)
{
    Part scaled;
    if (scene->view_scale != 1.0f || scene->view_offset_x != 0.0f || scene->view_offset_y != 0.0f) {
        scaled = *part;
        scaled.x = part->x * scene->view_scale + scene->view_offset_x;
        scaled.y = part->y * scene->view_scale + scene->view_offset_y;
        scaled.a *= scene->view_scale;
        scaled.b *= scene->view_scale;
        scaled.c *= scene->view_scale;
        scaled.d *= scene->view_scale;
        part = &scaled;
    }
    const PropTexture *image = &part->sprite->image;
    const int width = image->width;
    const int height = image->height;
    const float a = part->a * width;
    const float b = part->b * height;
    const float c = part->c * width;
    const float d = part->d * height;
    const float left = part->x + fminf(0.0f, a) + fminf(0.0f, b);
    const float top = part->y + fminf(0.0f, c) + fminf(0.0f, d);
    const float right = part->x + fmaxf(0.0f, a) + fmaxf(0.0f, b);
    const float bottom = part->y + fmaxf(0.0f, c) + fmaxf(0.0f, d);
    const int x0 = (int)fmaxf(floorf(left), 0.0f);
    const int x1 = (int)fminf(ceilf(right), (float)surf_w);
    const int y0 = (int)fmaxf(floorf(top), 0.0f);
    const int y1 = (int)fminf(ceilf(bottom), (float)surf_h);
    const float det = part->a * part->d - part->b * part->c;
    if (x1 <= x0 || y1 <= y0 || fabsf(det) < 0.0001f) {
        return;
    }

    enum { SHIFT = 14, UNIT = 1 << SHIFT };
    const float scale = (float)UNIT / det;
    const float du = part->d * scale;
    const float dv = -part->c * scale;
    const float row_du = -part->b * scale;
    const float row_dv = part->a * scale;
    const float fx = x0 + 0.5f - part->x;
    const float fy = y0 + 0.5f - part->y;
    int32_t u_start = lroundf(du * fx + row_du * fy);
    int32_t v_start = lroundf(dv * fx + row_dv * fy);
    const int32_t u_step = lroundf(du);
    const int32_t v_step = lroundf(dv);
    const int32_t row_u = lroundf(row_du);
    const int32_t row_v = lroundf(row_dv);

    for (int row = y0; row < y1; ++row, u_start += row_u, v_start += row_v) {
        int first = 0;
        int last = x1 - x0 - 1;
        if (!clip_texel_span(u_start, u_step, width * UNIT, &first, &last) ||
            !clip_texel_span(v_start, v_step, height * UNIT, &first, &last)) {
            continue;
        }
        uint16_t *dst = pixels + (size_t)row * stride + (size_t)(x0 + first);
        int32_t u = u_start + first * u_step;
        int32_t v = v_start + first * v_step;
        for (int col = first; col <= last; ++col, u += u_step, v += v_step, ++dst) {
            const unsigned idx = (unsigned)(v >> SHIFT) * (unsigned)width + (unsigned)(u >> SHIFT);
            const uint8_t alpha = image->alpha[idx];
            if (alpha >= 253) {
                *dst = image->pixels[idx];
            } else if (alpha > 3) {
                *dst = blend565(image->pixels[idx], *dst, alpha);
            }
        }
    }
}

typedef struct {
    const Sprite *sprite;
    int left, top;
    bool mirrored;
} HeadView;

typedef struct {
    int x, y, dx, dy;
} WarpRow;

static HeadView ring_head(const em_prop_scene_t *scene, unsigned index)
{
    const unsigned ring_size = 2U * (scene->head_count - 1U);
    const unsigned view = index < scene->head_count ? index : ring_size - index;
    const Sprite *sprite = &scene->sprites[scene->head_sprites[view]];
    return (HeadView){
        sprite,
        (int)sprite->x - (int)scene->cfg.head_left,
        (int)sprite->y - (int)scene->cfg.head_top,
        view != index,
    };
}

static float ring_yaw(const em_prop_scene_t *scene, unsigned index)
{
    const unsigned ring_size = 2U * (scene->head_count - 1U);
    return index < scene->head_count ? (float)scene->head_yaws[index]
                                     : 360.0f - (float)scene->head_yaws[ring_size - index];
}

static unsigned head_sample(const em_prop_scene_t *scene, HeadView view, int x, int y,
                            uint16_t *rgb)
{
    const PropTexture *img = &view.sprite->image;
    if (view.mirrored) {
        x = (int)scene->head_width - 1 - x;
    }
    x -= view.left;
    y -= view.top;
    if ((unsigned)x >= img->width || (unsigned)y >= img->height) {
        return 0;
    }
    const unsigned off = (unsigned)y * img->width + (unsigned)x;
    *rgb = img->pixels[off];
    return img->alpha[off];
}

static WarpRow warp_row(const em_prop_scene_t *scene, const int8_t *field,
                        int index, int sub, int weight)
{
    const int step = scene->cfg.head_step;
    const int cols = scene->cfg.head_cols;
    const int8_t *upper = field + index;
    const int8_t *lower = upper + cols * 2;
    const int x = upper[0] * (step - sub) + lower[0] * sub;
    const int y = upper[1] * (step - sub) + lower[1] * sub;
    const int right_x = upper[2] * (step - sub) + lower[2] * sub;
    const int right_y = upper[3] * (step - sub) + lower[3] * sub;
    return (WarpRow){x * step * weight, y * step * weight,
                     (right_x - x) * weight, (right_y - y) * weight};
}

static uint16_t head_color(uint16_t a, uint16_t b, unsigned weight)
{
    const int dr = (a >> 11) - (b >> 11);
    const int dg = ((a >> 5) & 63) - ((b >> 5) & 63);
    const int db = (a & 31) - (b & 31);
    const unsigned contrast = (unsigned)(4 * dr * dr + dg * dg + 4 * db * db);
    if (contrast > 380) {
        return weight >= 128 ? b : a;
    }
    return blend565(b, a, (uint8_t)((weight * 255U + 128U) >> 8));
}

static void morph_head(const em_prop_scene_t *scene, unsigned span, unsigned amount)
{
    const unsigned ring_size = 2U * (scene->head_count - 1U);
    const HeadView a = ring_head(scene, span);
    const HeadView b = ring_head(scene, (span + 1U) % ring_size);
    const int8_t *forward = scene->head_flow + 2U * scene->head_field_bytes * span;
    const int8_t *backward = forward + scene->head_field_bytes;
    const int step = scene->cfg.head_step;
    const int cols = scene->cfg.head_cols;
    const int hw = scene->head_width;
    const int hh = scene->head_height;
    const int norm_shift_half = (step * step * 256) >> 1;
    const int norm_div = step * step * 256;

    for (int y = 0; y < hh; ++y) {
        const int row = (y / step) * cols * 2;
        const int sub = y % step;
        unsigned at = (unsigned)y * (unsigned)hw;
        for (int cell = 0; cell < cols - 1; ++cell) {
            const int idx = row + cell * 2;
            WarpRow from = warp_row(scene, forward, idx, sub, (int)amount);
            WarpRow to = warp_row(scene, backward, idx, sub, (int)(256U - amount));
            for (int col = 0; col < step; ++col, ++at) {
                const int x = cell * step + col;
                uint16_t ac = 0, bc = 0;
                const int ox_a = (step == 16) ? ((from.x + 32768) >> 16)
                                              : ((from.x >= 0 ? from.x + norm_shift_half
                                                              : from.x - norm_shift_half) /
                                                 norm_div);
                const int oy_a = (step == 16) ? ((from.y + 32768) >> 16)
                                              : ((from.y >= 0 ? from.y + norm_shift_half
                                                              : from.y - norm_shift_half) /
                                                 norm_div);
                const int ox_b = (step == 16) ? ((to.x + 32768) >> 16)
                                              : ((to.x >= 0 ? to.x + norm_shift_half
                                                            : to.x - norm_shift_half) /
                                                 norm_div);
                const int oy_b = (step == 16) ? ((to.y + 32768) >> 16)
                                              : ((to.y >= 0 ? to.y + norm_shift_half
                                                            : to.y - norm_shift_half) /
                                                 norm_div);
                const unsigned aa = head_sample(scene, a, x - ox_a, y - oy_a, &ac);
                const unsigned ba = head_sample(scene, b, x - ox_b, y - oy_b, &bc);
                from.x += from.dx;
                from.y += from.dy;
                to.x += to.dx;
                to.y += to.dy;
                const unsigned ap = aa * (256U - amount);
                const unsigned bp = ba * amount;
                const unsigned alpha = ap + bp;
                scene->head_alpha[at] = (uint8_t)((alpha + 128U) >> 8);
                if (!alpha) {
                    continue;
                }
                const unsigned weight =
                    (aa == ba) ? amount : (((bp << 8) + alpha / 2U) / alpha);
                scene->head_colors[at] = head_color(ac, bc, weight);
            }
        }
    }
}

static Sprite head_at_angle(const em_prop_scene_t *scene, float yaw, bool *mirror)
{
    *mirror = yaw < 0.0f;
    if (!scene->head_flow || !scene->head_colors) {
        return scene->sprites[nearest_view(scene, fabsf(yaw))->head];
    }
    const unsigned ring_size = 2U * (scene->head_count - 1U);
    unsigned span = 0;
    if (yaw < 0.0f) yaw += 360.0f;
    while (span + 1U < ring_size && yaw >= ring_yaw(scene, span + 1U)) {
        ++span;
    }
    const float start = ring_yaw(scene, span);
    const float end = ring_yaw(scene, span + 1U);
    const unsigned amount =
        (unsigned)lroundf((yaw - start) * 256.0f / fmaxf(0.001f, end - start));
    if (amount == 0 || amount == 256U) {
        const HeadView view = ring_head(scene, (span + (amount == 256U ? 1U : 0U)) % ring_size);
        *mirror = view.mirrored;
        return *view.sprite;
    }
    morph_head(scene, span, amount);
    *mirror = false;
    return (Sprite){
        {scene->head_colors, scene->head_alpha, scene->head_width, scene->head_height,
         scene->head_width, scene->head_width},
        (float)scene->cfg.head_left,
        (float)scene->cfg.head_top,
    };
}

bool em_prop_scene_sample_head(const em_prop_scene_t *scene, float yaw, em_prop_head_frame_t *frame)
{
    if (!scene || !frame || !isfinite(yaw)) return false;
    bool mirror;
    const Sprite sprite = head_at_angle(scene, remainderf(yaw, 360.0f), &mirror);
    *frame = (em_prop_head_frame_t){
        .pixels = sprite.image.pixels, .alpha = sprite.image.alpha, .width = sprite.image.width,
        .height = sprite.image.height, .stride = sprite.image.stride,
        .alpha_stride = sprite.image.alpha_stride, .x = sprite.x, .y = sprite.y, .mirrored = mirror,
    };
    return true;
}

static void draw_head(const em_prop_scene_t *scene, uint16_t *pixels,
                      uint16_t surf_w, uint16_t surf_h, size_t stride,
                      const Pose *pose)
{
    if (!scene->head_flow || !scene->head_colors) {
        draw_part(scene, pixels, surf_w, surf_h, stride, &pose->head);
        return;
    }
    const em_scene_point_t pivot = {scene->cfg.rest_nape_x, scene->cfg.rest_nape_y};
    bool mirror;
    const Sprite sprite = head_at_angle(scene, pose->yaw, &mirror);
    const Part head = place_part(&sprite, pivot, pose->nape, pose->head_roll, mirror ? -1.0f : 1.0f, 1.0f);
    draw_part(scene, pixels, surf_w, surf_h, stride, &head);
}

static void draw_shadow(const em_prop_scene_t *scene, uint16_t *pixels,
                        uint16_t surf_w, uint16_t surf_h, size_t stride,
                        float x, float rx, float dark)
{
    if (rx <= 0.5f || dark <= 0.0f) {
        return;
    }
    x = x * scene->view_scale + scene->view_offset_x;
    rx *= scene->view_scale;
    const float floor_y = scene->cfg.stage_floor_y * scene->view_scale + scene->view_offset_y;
    const float ry = 7.5f * scene->view_scale;
    const int left = (int)fmaxf(0.0f, floorf(x - rx));
    const int right = (int)fminf((float)surf_w, ceilf(x + rx));
    const int top = (int)fmaxf(0.0f, floor_y - 7.0f * scene->view_scale);
    const int bottom = (int)fminf((float)surf_h, floor_y + 8.0f * scene->view_scale);
    for (int y = top; y < bottom; ++y) {
        uint16_t *row = pixels + (size_t)y * stride;
        const float dy = ((float)y - floor_y) / ry;
        for (int i = left; i < right; ++i) {
            const float dx = ((float)i - x) / rx;
            const float factor = fmaxf(0.0f, 1.0f - dx * dx - dy * dy);
            const float weight = 1.0f - dark * factor * factor;
            const uint16_t color = row[i];
            const unsigned r = (unsigned)lroundf((float)(color >> 11) * weight);
            const unsigned g = (unsigned)lroundf((float)((color >> 5) & 63U) * weight);
            const unsigned b = (unsigned)lroundf((float)(color & 31U) * weight);
            row[i] = (uint16_t)((r << 11) | (g << 5) | b);
        }
    }
}

static void draw_prop_sprite(const em_prop_scene_t *scene, uint16_t *pixels,
                             uint16_t surf_w, uint16_t surf_h, size_t stride,
                             PropState prop)
{
    const StageConfig *c = &scene->cfg;
    const Sprite *art = &scene->sprites[SLOT_PROP];
    const float spin = -(c->prop_spin_kx * (prop.center.x - 300.0f) / 220.0f +
                         c->prop_spin_ky * (prop.center.y - 250.0f) / 250.0f) *
                       kTwoPi;
    const em_scene_point_t center = {art->image.width * 0.5f, art->image.height * 0.5f};
    const float cs = cosf(spin);
    const float sn = sinf(spin);
    const float sx = 2.0f * c->prop_radius * prop.sx / (float)art->image.width;
    const float sy = 2.0f * c->prop_radius * prop.sy / (float)art->image.height;
    Part part = {art, prop.center.x, prop.center.y, cs * sx, -sn * sx, sn * sy, cs * sy};
    part.x -= part.a * center.x + part.b * center.y;
    part.y -= part.c * center.x + part.d * center.y;
    draw_part(scene, pixels, surf_w, surf_h, stride, &part);
}

static uint8_t clip_depth_at(const PropClip *clip, uint32_t ms)
{
    if (clip) {
        for (unsigned i = 0; i < clip->depth_count; ++i) {
            if (ms >= clip->depths[i].start_ms && ms < clip->depths[i].end_ms) {
                return clip->depths[i].depth;
            }
        }
    }
    return EM_PROP_DEPTH_FRONT;
}

static void draw_composed_pose(const em_prop_scene_t *scene, uint16_t *pixels,
                               uint16_t surf_w, uint16_t surf_h, size_t stride,
                               const Pose *pose, PropState prop, uint8_t depth,
                               bool show_prop)
{
    const StageConfig *c = &scene->cfg;
    const float flight = c->stage_floor_y - fmaxf(pose->sole[0], pose->sole[1]);
    draw_shadow(scene, pixels, surf_w, surf_h, stride,
                pose->hip_x, 57.0f - flight * 0.35f, 0.33f - flight * 0.004f);
    if (show_prop && prop.center.x > -c->prop_radius &&
        prop.center.x < (float)c->stage_width + c->prop_radius) {
        draw_shadow(scene, pixels, surf_w, surf_h, stride, prop.center.x, 13.0f, 0.24f);
    }

    const unsigned near_idx = pose->near_idx;
    const unsigned far_idx = 1U - near_idx;
    for (unsigned i = 0; i < 3; ++i) {
        draw_part(scene, pixels, surf_w, surf_h, stride, &pose->arm[far_idx][i]);
    }
    for (unsigned i = 0; i < 3; ++i) {
        draw_part(scene, pixels, surf_w, surf_h, stride, &pose->leg[far_idx][i]);
    }
    if (show_prop && depth == EM_PROP_DEPTH_NEAR_LEG) {
        draw_prop_sprite(scene, pixels, surf_w, surf_h, stride, prop);
    }
    for (unsigned i = 0; i < 3; ++i) {
        draw_part(scene, pixels, surf_w, surf_h, stride, &pose->leg[near_idx][i]);
    }
    if (show_prop && depth == EM_PROP_DEPTH_WAIST) {
        draw_prop_sprite(scene, pixels, surf_w, surf_h, stride, prop);
    }
    draw_part(scene, pixels, surf_w, surf_h, stride, &pose->neck);
    draw_part(scene, pixels, surf_w, surf_h, stride, &pose->blouse);
    for (unsigned i = 0; i < 3; ++i) {
        draw_part(scene, pixels, surf_w, surf_h, stride, &pose->arm[near_idx][i]);
    }
    draw_head(scene, pixels, surf_w, surf_h, stride, pose);
    if (show_prop && depth == EM_PROP_DEPTH_FRONT) {
        draw_prop_sprite(scene, pixels, surf_w, surf_h, stride, prop);
    }
}

static bool prepare_clips(em_prop_scene_t *scene, const em_action_asset_t *actions)
{
    if (!actions || !actions->clips) {
        return false;
    }
    em_action_runtime_t tmp_rt;
    if (em_action_runtime_init(&tmp_rt, actions, NULL, NULL) != ESP_OK) {
        return false;
    }
    for (unsigned i = 0; i < scene->clip_count; ++i) {
        PropClip *clip = &scene->clips[i];
        int16_t action_clip_idx = -1;
        for (uint16_t ci = 0; ci < actions->clip_count; ++ci) {
            if (actions->clips[ci].id && strcmp(actions->clips[ci].id, clip->id) == 0) {
                action_clip_idx = (int16_t)ci;
                break;
            }
        }
        if (action_clip_idx < 0) {
            return false;
        }
        const uint32_t dur_ms = actions->clips[action_clip_idx].duration_ms;
        if (dur_ms == 0 || clip->knots[clip->knot_count - 1].ms >= dur_ms) {
            return false;
        }
        clip->duration_ms = dur_ms;
        if (em_action_runtime_init(&tmp_rt, actions, NULL, NULL) != ESP_OK ||
            em_action_advance_us(&tmp_rt, 0) != ESP_OK ||
            em_action_set_layer_clip(&tmp_rt, 0, action_clip_idx, 0) != ESP_OK) {
            return false;
        }
        for (unsigned k = 0; k < clip->knot_count; ++k) {
            Knot *kn = &clip->knots[k];
            if (kn->contact == EM_PROP_CONTACT_AIR) {
                continue;
            }
            if (em_action_advance_us(&tmp_rt, (int64_t)kn->ms * 1000LL) != ESP_OK) {
                return false;
            }
            Pose pose;
            solve_actor_pose(scene, &tmp_rt, clip, (float)kn->ms, 0.0f, &pose);
            kn->center = resolve_contact(&scene->cfg, &pose, kn);
        }
    }
    return true;
}

uint32_t em_prop_scene_crc32(const uint8_t *data, size_t size)
{
    if (!data) {
        return 0U;
    }
    return prop_crc32(data, size);
}

em_prop_scene_t *em_prop_scene_create(const uint8_t *data, size_t size,
                                      const em_scene_player_t *player,
                                      uint32_t expected_crc)
{
    if (!data || !player || !player->asset || !player->asset->actions) {
        return NULL;
    }
    em_prop_scene_t *scene =
        (em_prop_scene_t *)heap_caps_calloc(1, sizeof(*scene), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!scene) {
        return NULL;
    }
    scene->view_scale = 1.0f;
    for (int i = 0; i < CH_PROP_COUNT; ++i) {
        int idx = em_scene_player_find_channel(player->asset, kPropChannelNames[i]);
        scene->ch_idx[i] = idx >= 0 ? (uint16_t)idx : UINT16_MAX;
    }
    if (!load_prp1(scene, data, size, expected_crc) ||
        !prepare_clips(scene, player->asset->actions)) {
        em_prop_scene_destroy(scene);
        return NULL;
    }
    return scene;
}

void em_prop_scene_destroy(em_prop_scene_t *scene)
{
    if (!scene) {
        return;
    }
    free(scene->head_colors);
    free(scene->data);
    free(scene);
}

uint32_t em_prop_scene_clip_count(const em_prop_scene_t *scene)
{
    return scene ? scene->clip_count : 0U;
}

bool em_prop_scene_clip_info(const em_prop_scene_t *scene, uint32_t index,
                             em_prop_clip_info_t *out)
{
    if (!scene || !out || index >= scene->clip_count) {
        return false;
    }
    const PropClip *clip = &scene->clips[index];
    out->id = clip->id;
    out->label = clip->label[0] ? clip->label : clip->id;
    out->flags = clip->flags;
    out->knot_count = clip->knot_count;
    out->depth_count = clip->depth_count;
    return true;
}

bool em_prop_scene_handles(const em_prop_scene_t *scene, const char *action_id)
{
    return find_clip(scene, action_id) != NULL;
}

uint16_t em_prop_scene_settle_ms(const em_prop_scene_t *scene)
{
    return scene ? scene->cfg.settle_ms : 0U;
}

void em_prop_scene_set_view_scale(em_prop_scene_t *scene, float scale)
{
    if (scene) {
        em_prop_scene_set_view_transform(scene, scale, (1.0f - scale) * scene->cfg.stage_width * 0.5f,
                                         (1.0f - scale) * scene->cfg.stage_floor_y);
    }
}

void em_prop_scene_set_view_transform(em_prop_scene_t *scene, float scale,
                                      float offset_x, float offset_y)
{
    if (scene && isfinite(scale) && scale > 0.0f && isfinite(offset_x) && isfinite(offset_y)) {
        scene->view_scale = scale;
        scene->view_offset_x = offset_x;
        scene->view_offset_y = offset_y;
    }
}

static bool active_clip_playback(const em_scene_player_t *player, const char **out_id,
                                 uint32_t *out_pos_ms, uint32_t *out_dur_ms)
{
    if (!player || !player->asset || !player->asset->actions) {
        return false;
    }
    const em_action_asset_t *act = player->asset->actions;
    const em_action_layer_state_t *ls = &player->action_rt.layers[0];
    if (!ls->active || ls->clip_idx < 0 || (uint16_t)ls->clip_idx >= act->clip_count) {
        return false;
    }
    const em_action_clip_t *clip = &act->clips[ls->clip_idx];
    uint32_t pos_ms = (uint32_t)(ls->elapsed_us / 1000ULL);
    if (clip->duration_ms > 0U && pos_ms >= clip->duration_ms) {
        pos_ms = clip->loop ? (pos_ms % clip->duration_ms) : clip->duration_ms;
    }
    *out_id = clip->id;
    *out_pos_ms = pos_ms;
    *out_dur_ms = clip->duration_ms;
    return true;
}

static void record_pose(em_prop_sample_t *out, const Pose *pose, PropState prop, uint8_t depth,
                        bool visible)
{
    *out = (em_prop_sample_t){
        .prop_x = prop.center.x, .prop_y = prop.center.y,
        .sole_l = pose->sole[0], .sole_r = pose->sole[1],
        .impact_index = prop.impact, .contact_kind = prop.contact, .depth_layer = depth,
        .hip = pose->hip, .nape = pose->nape,
        .shoulder = {pose->shoulder[0], pose->shoulder[1]},
        .wrist = {pose->hand[0], pose->hand[1]},
        .thigh = {pose->thigh[0], pose->thigh[1]}, .ankle = {pose->ankle[0], pose->ankle[1]},
        .body_lean = pose->body_lean, .head_roll = pose->head_roll, .yaw = pose->yaw,
        .wrist_roll = {pose->wrist_roll[0], pose->wrist_roll[1]},
        .ball_sx = prop.sx, .ball_sy = prop.sy,
        .contact_limb = prop.contact == EM_PROP_CONTACT_HAND || prop.contact == EM_PROP_CONTACT_SHOULDER
            ? (int8_t)arm_for_screen_side(pose, prop.side) : -1,
        .prop_visible = visible,
    };
}

bool em_prop_scene_draw(const em_prop_scene_t *scene, const em_scene_player_t *player,
                        uint16_t *pixels, uint16_t width, uint16_t height, size_t stride,
                        em_prop_sample_t *out_sample)
{
    const char *clip_id = NULL;
    uint32_t pos_ms = 0;
    uint32_t dur_ms = 0;
    if (!scene || (!pixels && !out_sample) ||
        !active_clip_playback(player, &clip_id, &pos_ms, &dur_ms)) {
        return false;
    }
    const PropClip *clip = find_clip(scene, clip_id);
    if (!clip) {
        return false;
    }

    Pose pose;
    solve_actor_pose(scene, &player->action_rt, clip, (float)pos_ms, 0.0f, &pose);
    PropState prop = sample_prop_track(&scene->cfg, clip, &pose, pos_ms,
                                       dur_ms ? dur_ms : clip->duration_ms);
    float gap = 0.0f;
    if (prop.impact) {
        const Knot *hit_knot = NULL;
        uint32_t idx = 0;
        for (unsigned i = 0; i < clip->knot_count; ++i) {
            if (clip->knots[i].contact == EM_PROP_CONTACT_SHOULDER) {
                ++idx;
                if (idx == prop.impact) {
                    hit_knot = &clip->knots[i];
                    break;
                }
            }
        }
        if (hit_knot) {
            const em_scene_point_t expected = resolve_contact(&scene->cfg, &pose, hit_knot);
            gap = hit_knot->center.x - expected.x;
            prop.center = expected;
        }
    }

    const uint8_t depth = clip_depth_at(clip, pos_ms);
    const bool show_prop = (clip->flags & EM_PROP_CLIP_FLAG_HIDE_PROP) == 0U;
    if (pixels) draw_composed_pose(scene, pixels, width, height, stride, &pose, prop, depth, show_prop);
    if (out_sample) {
        record_pose(out_sample, &pose, prop, depth, show_prop);
        out_sample->impact_gap = gap;
    }
    return true;
}

static bool settle_scene(const em_prop_scene_t *scene, const em_scene_player_t *player,
                               uint16_t *pixels, uint16_t width, uint16_t height, size_t stride,
                               uint32_t settle_elapsed_ms, em_prop_sample_t *sample)
{
    const char *clip_id = NULL;
    uint32_t pos_ms = 0;
    uint32_t dur_ms = 0;
    if (!scene || (!pixels && !sample) ||
        !active_clip_playback(player, &clip_id, &pos_ms, &dur_ms)) {
        return false;
    }
    const PropClip *clip = find_clip(scene, clip_id);
    if (!clip) {
        return false;
    }

    const StageConfig *c = &scene->cfg;
    const float settle_dur = c->settle_ms > 0 ? (float)c->settle_ms : 480.0f;
    Pose start_pose, cur_pose;
    solve_actor_pose(scene, &player->action_rt, clip, (float)pos_ms, 0.0f, &start_pose);
    const float settle = smoothstep(0.0f, settle_dur, (float)settle_elapsed_ms);
    solve_actor_pose(scene, &player->action_rt, clip, (float)pos_ms, settle, &cur_pose);

    PropState prop = sample_prop_track(c, clip, &start_pose, pos_ms,
                                       dur_ms ? dur_ms : clip->duration_ms);
    const float mid_x = (float)c->stage_width * 0.5f;
    const float sign = prop.center.x < mid_x ? -1.0f : 1.0f;
    const float edge = sign < 0.0f ? (-c->prop_radius - 14.0f)
                                   : ((float)c->stage_width + c->prop_radius + 14.0f);
    const float travel = fminf(1.0f, (float)settle_elapsed_ms / settle_dur);
    const float floor_y = c->stage_floor_y - c->prop_radius;
    prop.center.x = lerp_f(prop.center.x, edge, travel * (0.57f + 0.43f * travel));
    prop.center.y = lerp_f(prop.center.y, floor_y, fminf(1.0f, travel * travel * 5.0f));
    const uint8_t depth =
        travel < 0.28f ? clip_depth_at(clip, pos_ms) : EM_PROP_DEPTH_FRONT;
    const bool show_prop = (clip->flags & EM_PROP_CLIP_FLAG_HIDE_PROP) == 0U;
    if (pixels) draw_composed_pose(scene, pixels, width, height, stride, &cur_pose, prop, depth, show_prop);
    if (sample) {
        prop.contact = EM_PROP_CONTACT_AIR;
        record_pose(sample, &cur_pose, prop, depth, show_prop);
    }
    return true;
}

bool em_prop_scene_draw_settle(const em_prop_scene_t *scene, const em_scene_player_t *player,
                               uint16_t *pixels, uint16_t width, uint16_t height, size_t stride,
                               uint32_t settle_elapsed_ms)
{
    return settle_scene(scene, player, pixels, width, height, stride, settle_elapsed_ms, NULL);
}

bool em_prop_scene_sample_settle(const em_prop_scene_t *scene, const em_scene_player_t *player,
                                uint32_t settle_elapsed_ms, em_prop_sample_t *sample)
{
    return settle_scene(scene, player, NULL, 0, 0, 0, settle_elapsed_ms, sample);
}
