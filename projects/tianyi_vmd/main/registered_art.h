#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "portrait_profile.h"

// A registered surface owns no memory. Its premultiplied BGRA texels must
// remain alive for the lifetime of the player.
typedef struct {
    int x, y, w, h;
    uint32_t *pixels;
} Layer;

enum { UPPER, LOWER, HAND, THIGH, SHIN, SHOE, PARTS };
enum { HAIR_LOCK_L, HAIR_LOCK_C, HAIR_LOCK_R, HAIR_LOCKS };

typedef struct {
    Layer image;
    float x, y, dx, dy;
} Segment;

typedef struct {
    Layer image;
    float x0, y0, x1, y1, x2, y2;
    float d_min, d_max;
    float t_head, t_tail;
} RegLimbStrip;

typedef struct {
    bool covers_arms;
    Segment head, hair, body, skirt, collar;
    Segment locks_art[HAIR_LOCKS]; // explicit left/center/right hair locks
    Segment limb[2][PARTS];        // HAND & SHOE in RIG2 canonical; full PARTS in legacy RIG1
    RegLimbStrip arm_strip[2], leg_strip[2];
} RegisteredView;

// RIG2 0x40. Wire order must agree with FACE_LAYERS in registered_art.py.
enum { FF_WHITE, FF_IRIS, FF_LASH, FF_BROW, FF_BLINK, FF_HAPPY,
       FF_SMILE, FF_OPEN, FF_ROUND, FF_COUNT };

typedef struct {
    PortraitProfile profile;
    RegisteredView views[16];
    Layer front_blink, front_smile, front_talk; // optional front expression overlays
    bool prebaked;   // RIG2 0x80: offline-baked limb strips, waist-split skirt & view metadata
    bool hair_locks; // multi-lock spring sway & 3D shoulder occlusion
    bool neck_mesh;  // head.end and collar.end anchor the jaw and neckline
    bool fold_elbows; // separate forearm section on deep bends
    const int8_t *turn_offsets; // 16 boundaries, two 4x4 XY corrections each
    bool perspective_guard;
    const uint8_t *face_rig; // palette + 16 sets of eye and mouth regions
    uint16_t layered_views;
    Layer features[FF_COUNT];
    Layer face_poses[16][2]; // 0x100: aligned rest and smiling expressions
    bool head_2x; // 0x200: two head texels per model unit
    bool body_2x; // 0x400: garment, limb strips, hands and shoes use two texels per unit
    uint16_t front_hair_views; // 0x800: the auxiliary hair slot falls in front of the bodice
    Segment wing; // 0x1000: pivot in texels, dx/dy are the mount relative to the waist
    float head_nom[16], body_nom[16];
    float head_env[3]; // [rx, ry, cy] front head repulsion envelope
    uint8_t lock_coverage[16][HAIR_LOCKS + 1][6];
    void *rig2_storage; // owns the single inflated texture block for the player lifetime
} RegisteredArt;

// Single-character initialization, like demo_init. One instance per process.
bool demo_init_registered(const RegisteredArt *views, const uint8_t *motion, size_t bytes);
// Decode compact board-ready RIG2 (or legacy Host RIG1) from memory into RegisteredArt.
bool demo_load_registered_blob(const void *data, size_t size, RegisteredArt *out);
// Release heap/PSRAM buffers owned by a loaded RegisteredArt instance.
void demo_free_registered_blob(RegisteredArt *art_obj);
