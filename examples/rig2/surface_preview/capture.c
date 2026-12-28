#include <errno.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool capture_turn_enabled;
static float capture_body_yaw, capture_head_yaw;
static unsigned capture_garment_start, capture_head_start, capture_head_end;
static int16_t *capture_depth;

#include "instrumented_demo.c"

enum { PIXELS = 480 * 480, FPS = 30 };

static uint16_t background[PIXELS], frame[PIXELS];
static int16_t frame_depth[PIXELS];

typedef struct {
    unsigned char *data;
    size_t size;
} CaptureAsset;

static void fail(const char *message) {
    fprintf(stderr, "%s\n", message);
    exit(EXIT_FAILURE);
}

static CaptureAsset load_asset(const char *path) {
    FILE *file = fopen(path, "rb");
    if (!file) {
        perror(path);
        exit(EXIT_FAILURE);
    }
    if (fseek(file, 0, SEEK_END)) fail("Cannot seek input asset");
    long size = ftell(file);
    if (size <= 0 || fseek(file, 0, SEEK_SET)) fail("Cannot size input asset");
    unsigned char *data = malloc((size_t)size);
    if (!data || fread(data, 1, (size_t)size, file) != (size_t)size || fclose(file))
        fail("Cannot read input asset");
    return (CaptureAsset){data, (size_t)size};
}

static FILE *open_output(const char *prefix, const char *suffix) {
    size_t length = strlen(prefix) + strlen(suffix) + 1;
    char *path = malloc(length);
    if (!path) fail("Cannot allocate output path");
    snprintf(path, length, "%s%s", prefix, suffix);
    FILE *file = fopen(path, "wb");
    if (!file) {
        perror(path);
        exit(EXIT_FAILURE);
    }
    free(path);
    return file;
}

static float parse_float(const char *argument) {
    char *end;
    errno = 0;
    float value = strtof(argument, &end);
    if (errno || end == argument || *end || !isfinite(value)) fail("Invalid camera argument");
    return value;
}

static float turn_curve(unsigned tick, unsigned delay) {
    const unsigned knots[] = {0, 55, 115, 175, 232};
    const float values[] = {0.f, 1.57079632679f, 0.f, -1.57079632679f, 0.f};
    if (tick <= delay || tick >= knots[4] + delay) return 0.f;
    tick -= delay;
    unsigned left = 0;
    while (tick > knots[left + 1]) ++left;
    float t = (float)(tick - knots[left]) / (float)(knots[left + 1] - knots[left]);
    float ease = .5f * (1.f - cosf(3.14159265359f * t));
    return values[left] + ease * (values[left + 1] - values[left]);
}

static void write_bindings(FILE *out, unsigned tick, uint32_t ms) {
    const CaptureBinding *b = &binding;
    fprintf(out, "{\"frame\":%u,\"time\":%.9g,\"ms\":%u,", tick, (double)tick / FPS, ms);
    fprintf(out, "\"head\":{\"pivot\":[%.9g,%.9g],\"jaw\":[%.9g,%.9g],"
            "\"skull\":{\"x\":%.9g,\"y\":%.9g,\"z\":%.9g},"
            "\"yaw\":%.9g,\"pitch\":%.9g,\"roll\":%.9g,\"scale\":%.9g,"
            "\"viewA\":%d,\"viewB\":%d,\"mix\":%.9g},",
            b->head_pivot[0], b->head_pivot[1], b->jaw[0], b->jaw[1], b->skull.x,
            b->skull.y, b->skull.z, b->head_yaw, b->head_pitch, b->roll, b->head_scale,
            b->head_a, b->head_b, b->head_mix);
    fprintf(out, "\"torso\":{\"waist\":[%.9g,%.9g],\"collar\":[%.9g,%.9g],"
            "\"collar_lx\":%.9g,\"shirt\":{\"x\":%.9g,\"y\":%.9g,\"z\":%.9g},"
            "\"hip\":{\"x\":%.9g,\"y\":%.9g,\"z\":%.9g},"
            "\"yaw\":%.9g,\"chestYaw\":%.9g,\"pelvisYaw\":%.9g,\"tilt\":%.9g,"
            "\"scale\":%.9g,\"viewA\":%d,\"viewB\":%d,\"mix\":%.9g,\"frontW\":%.9g},",
            b->waist[0], b->waist[1], b->collar[0], b->collar[1], b->collar_lx,
            b->shirt.x, b->shirt.y, b->shirt.z, b->hip.x, b->hip.y, b->hip.z,
            b->torso_yaw, b->chest_yaw, b->pelvis_yaw, b->tilt, b->torso_scale,
            b->torso_a, b->torso_b, b->torso_mix, b->front_w);
    if (ferror(out)) fail("Cannot write binding records");
    if (fprintf(out, "\"mimic\":{\"blink\":%.9g,\"mouth\":%.9g,\"gaze\":[%.9g,%.9g],"
                "\"round\":%.9g,\"wide\":%.9g},\"stage\":{\"skirt\":%.9g,\"idle\":%.9g,"
                "\"idleClip\":%u,\"idleTime\":%.9g,\"idleBlend\":%.9g,\"time\":%.9g},"
                "\"camera\":{\"zoom\":%.9g,\"centerY\":%.9g}}\n",
                mimic.lid, mimic.mouth, mimic.gaze_x, mimic.gaze_y, mimic.round, mimic.wide,
                stage.skirt, stage.idle, stage.idle_cur, stage.idle_t, stage.idle_blend,
                stage.time, camera_zoom, camera_y) < 0)
        fail("Cannot write binding records");
}

static void omit_draw_range(unsigned start, unsigned end) {
    if (start > end || end > order_used) fail("Invalid capture command span");
    if (start == end) return;
    unsigned length = end - start;
    unsigned kept = 0;
    for (unsigned i = 0; i < xfade_used; ++i) {
        XFadeSpan span = xfades[i];
        if (span.start_a >= end) {
            span.start_a -= length;
            span.end_a -= length;
            span.start_b -= length;
            span.end_b -= length;
        } else if (span.end_b > start) {
            if (span.start_a < start || span.end_b > end) fail("Crossfade straddles capture layers");
            continue;
        }
        xfades[kept++] = span;
    }
    xfade_used = kept;
    memmove(draw_order + start, draw_order + end, (order_used - end) * sizeof(*draw_order));
    order_used -= length;
}

static void write_frame(FILE *out) {
    if (fwrite(frame, sizeof(frame[0]), PIXELS, out) != PIXELS) fail("Cannot write color frame");
}

static void write_plate(FILE *color, FILE *depth) {
    memcpy(frame, background, sizeof(frame));
    for (unsigned i = 0; i < PIXELS; ++i) frame_depth[i] = INT16_MAX;
    capture_depth = frame_depth;
    screen = frame;
    prepare_bands();
    render_rows(0);
    render_rows(1);
    capture_depth = NULL;
    write_frame(color);
    if (fwrite(frame_depth, sizeof(frame_depth[0]), PIXELS, depth) != PIXELS)
        fail("Cannot write depth frame");
}

int main(int argc, char **argv) {
    if (argc != 12)
        fail("Usage: reference_capture TAKE OUT_PREFIX ZOOM FOCUS RIG BG HANDS DANCE EXTRA FINGERS IDLE");
    const uint16_t endian = 1;
    if (*(const unsigned char *)&endian != 1) fail("The player requires a little-endian host");
    bool dancing = strcmp(argv[1], "dance") == 0;
    bool idling = strcmp(argv[1], "idle") == 0;
    capture_turn_enabled = strcmp(argv[1], "turn") == 0;
    if (!dancing && !idling && !capture_turn_enabled) fail("Unknown sequence");
    unsigned frames = idling ? 180u : 240u;

    CaptureAsset rig = load_asset(argv[5]);
    CaptureAsset backdrop = load_asset(argv[6]);
    CaptureAsset hands = load_asset(argv[7]);
    CaptureAsset dance = load_asset(argv[8]);
    CaptureAsset extra = load_asset(argv[9]);
    CaptureAsset fingers = load_asset(argv[10]);
    CaptureAsset idle = load_asset(argv[11]);
    uint32_t background_size = 0;
    if (backdrop.size < 8 || memcmp(backdrop.data, "ZBG1", 4)) fail("Invalid ZBG1 header");
    memcpy(&background_size, backdrop.data + 4, sizeof(background_size));
    if (background_size != sizeof(background) ||
        !stage_asset_inflate(backdrop.data + 8, backdrop.size - 8,
                             (uint8_t *)background, sizeof(background))) fail("Invalid ZBG1 image");

    demo_stage_art_only();
    if (!demo_init(rig.data, rig.size, dance.data, dance.size) ||
        !demo_extra(extra.data, extra.size) || !demo_fingers(fingers.data, fingers.size) ||
        !demo_idle_clips(idle.data, idle.size) || !demo_hand_atlas(hands.data, hands.size))
        fail("Cannot initialize Kinetic2D player assets");
    if (!registered) fail("Capture requires a registered RIG1 or RIG2 asset");
    if (!demo_camera(parse_float(argv[3]), parse_float(argv[4]))) fail("Camera outside player bounds");
    demo_set_overlay_bg(true);
    if (!dancing) stage.idle = 1.f;
    if (idling) stage.idle_t = -1.f / FPS;

    const char *prefix = argv[2];
    FILE *color = open_output(prefix, ".raw");
    FILE *limbs = open_output(prefix, ".limbs.raw");
    FILE *limbs_depth = open_output(prefix, ".limbs.depth.raw");
    FILE *jsonl = open_output(prefix, ".jsonl");
    for (unsigned tick = 0; tick < frames; ++tick) {
        uint32_t ms = tick * 1000u / FPS;
        if (capture_turn_enabled) {
            capture_head_yaw = turn_curve(tick, 0);
            capture_body_yaw = turn_curve(tick, 7);
        }
        memcpy(frame, background, sizeof(frame));
        demo_controls(dancing, (float)ms / 500.f, 0.f, 0.f, false);
        if (!demo_step(frame, ms, ms, 1.f, 1.f / FPS)) {
            fprintf(stderr, "Kinetic2D renderer failed at %s frame %u\n", argv[1], tick);
            return EXIT_FAILURE;
        }
        write_frame(color);
        write_bindings(jsonl, tick, ms);
        omit_draw_range(capture_head_start, capture_head_end);
        omit_draw_range(capture_garment_start, capture_head_start);
        write_plate(limbs, limbs_depth);
    }
    FILE *outputs[] = {color, limbs, limbs_depth, jsonl};
    for (unsigned i = 0; i < sizeof(outputs) / sizeof(outputs[0]); ++i)
        if (fclose(outputs[i])) fail("Cannot close capture output");
    free(rig.data); free(backdrop.data); free(hands.data); free(dance.data);
    free(extra.data); free(fingers.data); free(idle.data);
    return EXIT_SUCCESS;
}
