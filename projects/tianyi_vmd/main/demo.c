#include "demo.h"
#include "stage_bank_count.h"
#include "registered_art.h"
#include "stage_assets.h"
#include <math.h>
#include <string.h>

enum { ROOT, CHEST, NECK, HEAD, PELVIS, RIGHT = 5, LEFT = 11, FOOT_R = 17, FOOT_L, BONES };
typedef struct { float x, y, z; } Vec;
typedef struct { Vec v; float w; } Quat;
typedef struct { Vec pos; Quat rot; } Pose;
typedef struct { int32_t parent; Vec offset; } Bone;
typedef struct { int16_t pos[3], rot[4]; } Key;
static Bone bones[BONES];
enum { FRAMES = 601, BANK_MS = 20000, MAX_IDLE_CLIPS = 16 };
static const uint8_t *keys[STAGE_BANK_COUNT];
static unsigned loaded_banks = 1;
unsigned demo_bank_count(void) { return loaded_banks; }

typedef struct {
    Bone bones[BONES];
    const uint8_t *keys;
    uint32_t num_frames;
} IdleClip;
static IdleClip idle_clips[MAX_IDLE_CLIPS];
static unsigned idle_clip_count;

// Each bank shares the same bind pose. Keep its final interpolation sample.
bool demo_extra(const uint8_t *data, size_t bytes) {
    const size_t stride=FRAMES*BONES*sizeof(Key);
    if (!data || (bytes != 3*stride && bytes != (STAGE_BANK_COUNT-1)*stride)) return false;
    loaded_banks = 1 + bytes / stride;
    for (unsigned i=1;i<loaded_banks;++i) keys[i]=data+(i-1)*stride;
    return true;
}

bool demo_idle_clips(const uint8_t *data, size_t bytes) {
    if (!data || bytes < 8) return false;
    uint32_t magic=0, count=0;
    memcpy(&magic, data, 4);
    memcpy(&count, data+4, 4);
    if (magic != 0x414D5256u || count == 0 || count > MAX_IDLE_CLIPS) return false;
    if (bytes < 8u + (size_t)count * 8u) return false;
    for (uint32_t c=0; c<count; ++c) {
        uint32_t off=0, sz=0;
        memcpy(&off, data + 8u + c*4u, 4);
        memcpy(&sz,  data + 8u + count*4u + c*4u, 4);
        if (off > bytes || sz > bytes - off || sz < 4u + sizeof(Bone)*BONES) return false;
        uint32_t nf=0;
        memcpy(&nf, data + off, 4);
        size_t need = 4u + sizeof(Bone)*BONES + (size_t)nf * BONES * sizeof(Key);
        if (nf < 2u || sz != need) return false;
        IdleClip *cl = &idle_clips[c];
        memcpy(cl->bones, data + off + 4u, sizeof(Bone)*BONES);
        for (int i=0; i<BONES; ++i)
            if (cl->bones[i].parent < -1 || cl->bones[i].parent >= i) return false;
        cl->keys = data + off + 4u + sizeof(Bone)*BONES;
        cl->num_frames = nf;
    }
    idle_clip_count = count;
    return true;
}

static Vec add(Vec a, Vec b) { return (Vec){a.x+b.x, a.y+b.y, a.z+b.z}; }
static Vec mul(Vec a, float s) { return (Vec){a.x*s, a.y*s, a.z*s}; }
static float dot(Vec a, Vec b) { return a.x*b.x + a.y*b.y + a.z*b.z; }
static Vec cross(Vec a, Vec b) {
    return (Vec){a.y*b.z-a.z*b.y, a.z*b.x-a.x*b.z, a.x*b.y-a.y*b.x};
}
static Vec rotate(Quat q, Vec v) {
    Vec t = mul(cross(q.v, v), 2);
    return add(v, add(mul(t, q.w), cross(q.v, t)));
}
static Quat compose(Quat a, Quat b) {
    return (Quat){add(cross(a.v,b.v), add(mul(a.v,b.w),mul(b.v,a.w))), a.w*b.w-dot(a.v,b.v)};
}

#include "stage_corrections.inc"
enum { BRIDGE_STEP = BONES * sizeof(Key) + 10 };
static bool correct_head;
static bool prepare_cylinders = true;
static const uint8_t *bridge_frame;
static float bridge_fraction;

void demo_stage_corrections(unsigned bridge, unsigned elapsed_ms) {
    correct_head = true;
    bridge_frame = NULL;
    if (bridge >= 1 && bridge <= 2 && elapsed_ms < 750) {
        unsigned scaled = elapsed_ms * 30;
        bridge_frame = pose_bridge[bridge - 1] + BRIDGE_STEP * (scaled / 1000);
        bridge_fraction = (scaled % 1000) * .001f;
    }
}

static Pose sample(unsigned bank, unsigned frame, unsigned index) {
    Key k;
    const uint8_t *data = bridge_frame
        ? bridge_frame + frame * BRIDGE_STEP + index * sizeof(k)
        : keys[bank] + (frame * BONES + index) * sizeof(k);
    memcpy(&k, data, sizeof(k));
    return (Pose){
        .pos = mul((Vec){k.pos[0], k.pos[1], k.pos[2]}, 1.f/512),
        .rot = {{k.rot[0], k.rot[1], k.rot[2]}, k.rot[3]}
    };
}

static struct {
    bool running, turn_valid, hair_reset, yaw_valid, bend_valid[2], overlay_bg;
    float beat, vocal, yaw, pat, time, idle, light, skirt, velocity, last_turn;
    float f_body_yaw, f_pelvis_yaw, f_head_yaw, f_head_pitch;
    Vec prev_bend[2];
    unsigned idle_cur, idle_prev, idle_seq;
    float idle_t, idle_prev_t, idle_blend;
    float pat_hold, wing_spread;
    bool singing;
    float aperture, round_lips, spread, accent, release;
    bool pending_blush;
    int shadow_x, shadow_y, shadow_width;
    const uint16_t *background;
} stage = {.running=true, .idle_blend=1.f, .shadow_x=240};

void demo_background(const uint16_t *pixels) { stage.background=pixels; }
void demo_set_overlay_bg(bool enable) { stage.overlay_bg=enable; }
float demo_actor_x(void) { return (float)stage.shadow_x; }

// Sample the optional vocal track by audio time, independently of dance
// offsets and loops. A missed cue falls back to the real-time controls.
bool demo_singing_at(const void *track, size_t bytes, uint32_t audio_ms) {
    stage.singing=false;
    if (!stage.running || !track || bytes<9 || (bytes-4)%5 || memcmp(track,"SNG1",4))
        return false;
    const uint64_t tick=(uint64_t)audio_ms*30;
    const size_t frame=(size_t)(tick/1000);
    const size_t count=(bytes-4)/5;
    if (frame>=count) return false;
    const uint8_t *a=(const uint8_t *)track+4+frame*5;
    const uint8_t *b=frame+1<count ? a+5 : a;
    float t=(tick%1000)*.001f;
    float value[5];
    for (int i=0;i<5;++i) value[i]=(a[i]+t*(b[i]-a[i]))/255.f;
    stage.aperture=value[0];
    stage.round_lips=value[1];
    stage.spread=value[2];
    stage.accent=value[3];
    stage.release=value[4];
    stage.singing=true;
    return true;
}

void demo_reset_motion(void) {
    stage.turn_valid=false;
    stage.yaw_valid=false;
    stage.bend_valid[0]=stage.bend_valid[1]=false;
    stage.hair_reset=true;
    stage.skirt=0;
    stage.velocity=0;
}

static void start_idle_clip(unsigned next) {
    if (next >= idle_clip_count || next == stage.idle_cur) return;
    stage.idle_prev = stage.idle_cur;
    stage.idle_prev_t = stage.idle_t;
    stage.idle_cur = next;
    stage.idle_t = 0;
    stage.idle_blend = 0;
}

void demo_controls(bool running,float beat,float vocal,float yaw,bool pat) {
    // Return to breathing on a new pause instead of resuming a stale gesture.
    if (running) stage.pending_blush=false;
    if (stage.running && !running && stage.idle <= .001f) {
        stage.idle_cur=0;
        stage.idle_t=0;
        stage.idle_blend=1;
    }
    stage.singing=false;
    stage.running=running;
    stage.beat=beat;
    stage.vocal=vocal;
    stage.yaw=yaw;
    if (pat) {
        stage.pat_hold=.38f;
        stage.pending_blush=!running && idle_clip_count > 5;
    }
}

static void solve_idle_clip(Pose *world, unsigned ci, float t_sec) {
    const IdleClip *cl = &idle_clips[ci];
    uint32_t span = cl->num_frames > 1 ? (cl->num_frames - 1u) : 1u;
    // The outgoing gesture must not wrap to its first pose during a fade.
    float ft = fminf(fmaxf(0.f, t_sec) * 30.f, (float)span);
    unsigned f0 = (unsigned)ft;
    unsigned f1 = f0 + 1u < cl->num_frames ? f0 + 1u : (cl->num_frames - 1u);
    float frac = ft - (float)f0;
    for (unsigned i=0; i<BONES; ++i) {
        Key ka, kb;
        memcpy(&ka, cl->keys + (f0 * BONES + i) * sizeof(Key), sizeof(Key));
        memcpy(&kb, cl->keys + (f1 * BONES + i) * sizeof(Key), sizeof(Key));
        Vec pa = mul((Vec){ka.pos[0], ka.pos[1], ka.pos[2]}, 1.f/512);
        Vec pb = mul((Vec){kb.pos[0], kb.pos[1], kb.pos[2]}, 1.f/512);
        Vec pos = add(cl->bones[i].offset, add(mul(pa, 1-frac), mul(pb, frac)));
        Quat ra = {{ka.rot[0], ka.rot[1], ka.rot[2]}, ka.rot[3]};
        Quat rb = {{kb.rot[0], kb.rot[1], kb.rot[2]}, kb.rot[3]};
        float w_b = dot(ra.v, rb.v) + ra.w*rb.w < 0 ? -frac : frac;
        Vec v = add(mul(ra.v, 1-frac), mul(rb.v, w_b));
        float w = ra.w*(1-frac) + rb.w*w_b;
        float inv = 1.f / sqrtf(dot(v,v) + w*w + 1e-12f);
        Quat rot = {mul(v, inv), w*inv};
        if (i == HEAD && stage.pat > 0) {
            float roll = .16f * stage.pat;
            rot = compose(rot, (Quat){{0, 0, sinf(roll)}, cosf(roll)});
        }
        if (cl->bones[i].parent < 0 && stage.yaw != 0) {
            Quat turn = {{0, sinf(stage.yaw*.5f), 0}, cosf(stage.yaw*.5f)};
            rot = compose(turn, rot);
            pos = rotate(turn, pos);
        }
        if (cl->bones[i].parent >= 0) {
            Pose parent = world[cl->bones[i].parent];
            pos = add(parent.pos, rotate(parent.rot, pos));
            rot = compose(parent.rot, rot);
        }
        world[i] = (Pose){pos, rot};
    }
}

static void blend_world(Pose *dst, const Pose *a, const Pose *b, float t) {
    float s = t * t * (3.f - 2.f * t);
    for (unsigned i=0; i<BONES; ++i) {
        dst[i].pos = add(mul(a[i].pos, 1.f-s), mul(b[i].pos, s));
        float sb = dot(a[i].rot.v, b[i].rot.v) + a[i].rot.w*b[i].rot.w < 0 ? -s : s;
        Vec v = add(mul(a[i].rot.v, 1.f-s), mul(b[i].rot.v, sb));
        float w = a[i].rot.w*(1.f-s) + b[i].rot.w*sb;
        float inv = 1.f / sqrtf(dot(v,v) + w*w + 1e-12f);
        dst[i].rot = (Quat){mul(v, inv), w*inv};
    }
}

static void step_idle_scheduler(float dt) {
    if (!idle_clip_count || stage.idle <= 0.01f) return;
    stage.idle_t += dt;
    if (stage.idle_blend < 1.f) {
        stage.idle_prev_t += dt;
        stage.idle_blend = fminf(1.f, stage.idle_blend + dt * 2.2f);
    }
    const IdleClip *cl = &idle_clips[stage.idle_cur];
    float dur = (cl->num_frames > 1 ? (float)(cl->num_frames - 1u) : 1.f) / 30.f;
    if (stage.pending_blush && stage.idle_blend >= 1.f) {
        start_idle_clip(5);
        stage.pending_blush=false;
        return;
    }
    float lead = idle_clip_count > 1 ? fminf(.45f, dur*.25f) : 0.f;
    if (!stage.running && stage.idle_t >= dur-lead && stage.idle_blend >= 1.f) {
        if (idle_clip_count == 1) {
            stage.idle_t = fmodf(stage.idle_t, dur);
        } else if (stage.idle_cur == 0) {
            // Alternate breathing Idle Loop with interactive VRMA accents (Relax, LookAround, Thinking, Goodbye)
            static const unsigned accents[] = {1, 2, 3, 4};
            unsigned next = accents[stage.idle_seq % 4u];
            stage.idle_seq++;
            if (next >= idle_clip_count) next = 1;
            start_idle_clip(next);
        } else {
            start_idle_clip(0);
        }
    }
}

static void solve(Pose *world, uint32_t ms, uint32_t from, float mix) {
    unsigned bank=ms/BANK_MS, prior_bank=from/BANK_MS;
    if (bank>=loaded_banks || !keys[bank]) bank=0;
    if (prior_bank>=loaded_banks || !keys[prior_bank]) prior_bank=0;
    float time = (ms % BANK_MS) * .03f;
    unsigned frame = (unsigned)time;
    float t = time - frame;
    if (bridge_frame) {
        frame = 0;
        t = bridge_fraction;
        mix = 1;
    }
    const bool use_vrma_idle = (idle_clip_count > 0);
    for (unsigned i = 0; i < BONES; ++i) {
        Pose a = sample(bank, frame, i), b = sample(bank, frame + 1, i);
        Vec pos = add(bones[i].offset, add(mul(a.pos,1-t), mul(b.pos,t)));
        // Shortest-arc normalized interpolation between adjacent 30 Hz samples.
        float weight = dot(a.rot.v,b.rot.v) + a.rot.w*b.rot.w < 0 ? -t : t;
        Vec v = add(mul(a.rot.v,1-t),mul(b.rot.v,weight));
        float w = a.rot.w*(1-t) + b.rot.w*weight;
        float inv = 1/sqrtf(dot(v,v)+w*w);
        Quat rot = {mul(v,inv),w*inv};
        if (mix < 1) {
            Pose old = sample(prior_bank,(from%BANK_MS)*30/1000,i);
            Vec prior = add(bones[i].offset,old.pos);
            pos = add(mul(prior,1-mix),mul(pos,mix));
            float sign = dot(old.rot.v,rot.v)+old.rot.w*rot.w < 0 ? -1.f : 1.f;
            float weight_old = sign*(1-mix)/32767.f;
            Vec xyz = add(mul(old.rot.v,weight_old),mul(rot.v,mix));
            float scalar = old.rot.w*weight_old + rot.w*mix;
            float norm = 1/sqrtf(dot(xyz,xyz)+scalar*scalar);
            rot = (Quat){mul(xyz,norm),scalar*norm};
        }
        if (!use_vrma_idle) {
            // Legacy procedural fallback when no VRMA idle pack is loaded.
            float idle=stage.idle;
            pos=add(mul(pos,1-idle),mul(bones[i].offset,idle));
            Vec resting=mul(rot.v,1-idle);
            float real=rot.w*(1-idle)+copysignf(idle,rot.w);
            float norm=1/sqrtf(dot(resting,resting)+real*real);
            rot=(Quat){mul(resting,norm),real*norm};
            if (i==RIGHT+1 || i==LEFT+1) {
                float angle=(i==RIGHT+1?1:-1)*idle*.31f;
                rot=compose(rot,(Quat){{0,0,sinf(angle)},cosf(angle)});
            }
            if (i==ROOT) pos.y+=idle*1.9f*sinf(stage.time*2.6f);
        }
        if (i==HEAD) {
            float roll=(use_vrma_idle?0.f:.04f*stage.idle*sinf(stage.time*1.7f))+.16f*stage.pat;
            if (roll!=0.f) rot=compose(rot,(Quat){{0,0,sinf(roll)},cosf(roll)});
        }
        if (bones[i].parent < 0 && stage.yaw!=0) {
            Quat turn={{0,sinf(stage.yaw*.5f),0},cosf(stage.yaw*.5f)};
            rot=compose(turn,rot);
            pos=rotate(turn,pos);
        }
        if (bones[i].parent >= 0) {
            Pose parent = world[bones[i].parent];
            pos = add(parent.pos,rotate(parent.rot,pos));
            rot = compose(parent.rot,rot);
        }
        world[i] = (Pose){pos,rot};
    }
    if (use_vrma_idle && stage.idle > 0.001f) {
        Pose idle_w[BONES];
        solve_idle_clip(idle_w, stage.idle_cur, stage.idle_t);
        if (stage.idle_blend < 0.999f) {
            Pose prev_w[BONES];
            solve_idle_clip(prev_w, stage.idle_prev, stage.idle_prev_t);
            blend_world(idle_w, prev_w, idle_w, stage.idle_blend);
        }
        if (stage.idle >= 0.999f) memcpy(world, idle_w, sizeof(idle_w));
        else blend_world(world, world, idle_w, stage.idle);
    }
}

#include <stdlib.h>
#include "emote_motion.h"
#include "emote_motion/widget/em_scene_loader.h"
#include "emote_motion/widget/em_scene_player.h"

static const RegisteredArt *registered;
static const PortraitProfile *art = &stage_default_profile;

static Layer blink[16], smile;
static Layer neck_art, neutral, half_lid, gaze[4], vowels[5], face_buffer;
static float look_x, look_y, touch_x, touch_y, touch_time, roundness, width_hint;

void demo_look(float x,float y) {
    touch_x=x;
    touch_y=y;
    touch_time=1.2f;
}

void demo_vowels(float round,float wide) {
    roundness=round;
    width_hint=wide;
}

static Layer heads[16], shirts[4], skirts[4];
static Segment limbs[4][2][PARTS];
typedef struct {
    Layer image;
    float x0, y0, x1, y1, x2, y2; // root, joint (elbow/knee), end (wrist/ankle) in 480-art space
    float d_min, d_max;           // lateral painted extent perpendicular to rest bone axis
    float t_head, t_tail;         // longitudinal cap range along upper/lower rest bones
} LimbChain;
static LimbChain arm_chains[4][2], leg_chains[4][2];
static RegisteredArt owned_reg_art;
static bool native_ready, alternate_ready;
static const RegisteredArt *primary_rig;
static LimbChain reg_arm_chains[16][2], reg_leg_chains[16][2];
static float reg_head_nom[16], reg_body_nom[16];
static float reg_head_rx = 42.f, reg_head_ry = 36.f, reg_head_cy = 36.f;

enum { BODY_CYL_W = 256 };
typedef struct {
    Layer image;
    int y0, h;
    float *rx, *rz; // per-row elliptical radii in 480-art space
} BodyCyl;
static BodyCyl shirt_cyl, skirt_cyl;
static bool use_param3d = false;
void demo_stage_art_only(void) { prepare_cylinders = false; }
void demo_set_param3d(bool enable) { use_param3d = enable && prepare_cylinders; }
bool demo_get_param3d(void) { return use_param3d; }
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
static SemaphoreHandle_t ready, finished;
static void helper(void *arg);
static void *art_malloc(size_t bytes) {
    void *p = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p ? p : malloc(bytes);
}
#else
static void *art_malloc(size_t bytes) { return malloc(bytes); }
#endif
static uint16_t *screen;
static uint16_t *white;
static Layer tails[2], profiles[2];
static float sway[2];

// Adapted from EM-Art25D. RGB over black is already premultiplied.
// White minus black estimates uncovered area, averaged across RGB565 channels.
static uint32_t recover(uint16_t black, uint16_t light) {
    int r=(black>>11)*255/31, g=((black>>5)&63)*255/63, b=(black&31)*255/31;
    int delta=(light>>11)*255/31+((light>>5)&63)*255/63+(light&31)*255/31-r-g-b;
    int alpha=255-(delta+1)/3;
    if (alpha<6) return 0;
    if (alpha>249) alpha=255;
    return ((uint32_t)alpha<<24) | (r<<16) | (g<<8) | b;
}

static inline uint16_t composite(uint32_t pixel,uint16_t background) {
    int r=(pixel>>16)&255, g=(pixel>>8)&255, b=pixel&255;
    unsigned rem=255-(pixel>>24);
    if (rem) {
        r+=((background>>11)*rem+15)/31;
        g+=(((background>>5)&63)*rem+31)/63;
        b+=((background&31)*rem+15)/31;
        if (r>255) r=255;
        if (g>255) g=255;
        if (b>255) b=255;
    }
    return ((r>>3)<<11)|((g>>2)<<5)|(b>>3);
}

static bool capture(em_canvas_t *canvas, em_scene_player_t *player, Layer *layer,
                    const char *name, int view) {
    const em_scene_asset_t *asset = player->asset;
    bool head = !strcmp(name,"head");
    bool skirt = !strcmp(name,"skirt");
    bool body = skirt || !strcmp(name,"shirt");
    for (int j=0; j<asset->part_count; ++j) {
        const char *id = asset->parts[j].id;
        bool show = !strcmp(id,name);
        if (head) {
            show = !strncmp(id,"head",4) || !strncmp(id,"eye",3) ||
                   !strncmp(id,"iris",4) || !strncmp(id,"brow",4) ||
                   !strcmp(id,"bangs");
        } else if (body) {
            show = !strcmp(id,"back_1") || (skirt ? !strcmp(id,"bottom") :
                   (!strcmp(id,"blouse") || (view!=0 && !strcmp(id,"neck"))));
        }
        em_scene_player_set_part_hidden(player,j,!show);
    }
    if (em_scene_player_commit_pose(player,NULL,0)!=ESP_OK) return false;
    for (int pass=0;pass<2;++pass) {
        uint16_t *target=pass?white:screen;
        memset(target,pass?255:0,480*480*2);
        if (em_canvas_begin_frame(canvas,target,480)!=ESP_OK) return false;
        esp_err_t result=em_scene_player_draw(player,canvas);
        em_canvas_end_frame(canvas);
        if (result!=ESP_OK) return false;
    }
    int x0=480,y0=480,x1=-1,y1=-1;
    for (int y=0;y<480;++y) for (int x=0;x<480;++x) {
        if (!screen[y*480+x] && white[y*480+x]==65535) continue;
        // EMS1 also paints the procedural mouth when extracting individual parts.
        if (!head && view==0 && y<171 && abs(x-239)<12) {
            screen[y*480+x]=0; white[y*480+x]=65535;
            continue;
        }
        // Near-profile heads contain a disconnected sliver of the far tail.
        if (head && y>185 && ((view==3 && x>256) || (view==13 && x<222))) {
            screen[y*480+x]=0; white[y*480+x]=65535;
            continue;
        }
        // The rear drawing includes resting arms. Keep only the sailor suit.
        if (body && view==8 && ((skirt ? y<229 : y>236) ||
            abs(x-240)>29+fmaxf(0,y-228)*.415f)) {
            screen[y*480+x]=0; white[y*480+x]=65535;
            continue;
        }
        if (x<x0) x0=x;
        if (x>x1) x1=x;
        if (y<y0) y0=y;
        if (y>y1) y1=y;
    }
    if (x1<x0) return false;
    *layer=(Layer){x0,y0,x1-x0+1,y1-y0+1,NULL};
    layer->pixels=art_malloc(layer->w*layer->h*sizeof(uint32_t));
    if (!layer->pixels) return false;
    for (int y=0;y<layer->h;++y)
        for (int x=0;x<layer->w;++x) {
            int k=(y0+y)*480+x0+x;
            layer->pixels[y*layer->w+x]=recover(screen[k],white[k]);
        }
    return true;
}

// Registration in the original 480-pixel art space. Adjacent cuts overlap
// at bent joints. The rear view contains both arms and the uniform in one layer.
static bool extract(Segment *part, Layer src, int top, int bottom,
                    float x, float y, float dx, float dy, int rear_side, bool arm) {
    int x0 = src.x, x1 = src.x + src.w;
    if (rear_side) {
        if (rear_side < 0) x1 = 240;
        else x0 = 240;
    }
    int y0 = top > src.y ? top : src.y;
    int y1 = bottom < src.y+src.h ? bottom : src.y+src.h;
    if (x1<=x0 || y1<=y0) return false;
    Layer dst = {x0,y0,x1-x0,y1-y0,NULL};
    dst.pixels = art_malloc(dst.w*dst.h*sizeof(uint32_t));
    if (!dst.pixels) return false;
    for (int row=y0; row<y1; ++row) {
        for (int col=x0; col<x1; ++col) {
            uint32_t pixel = src.pixels[(row-src.y)*src.w+col-src.x];
            if (arm && rear_side) {
                float distance = abs(col-240);
                float inner = row<224 ? 24 : 26 + .60f*(row-224);
                float outer = row<224 ? 43 : 42 + .57f*(row-224);
                if (distance<inner || distance>outer) pixel=0;
            }
            dst.pixels[(row-y0)*dst.w+col-x0]=pixel;
        }
    }
    *part=(Segment){dst,x,y,dx,dy};
    return true;
}

static void measure_chain_width(LimbChain *ch) {
    Layer im = ch->image;
    if (!im.pixels || im.w <= 0 || im.h <= 0) { ch->d_min = -14; ch->d_max = 14; return; }
    float dx = ch->x2 - ch->x0, dy = ch->y2 - ch->y0;
    float len = hypotf(dx, dy);
    if (len < 1.f) { ch->d_min = -14; ch->d_max = 14; return; }
    float nx = -dy / len, ny = dx / len;
    float dmin = 0.f, dmax = 0.f;
    for (int y = 0; y < im.h; ++y) {
        const uint32_t *row = im.pixels + y * im.w;
        float ay = (float)(im.y + y) - ch->y0;
        for (int x = 0; x < im.w; ++x) {
            if ((row[x] >> 24) < 16) continue;
            float ax = (float)(im.x + x) - ch->x0;
            float d = ax * nx + ay * ny;
            if (d < dmin) dmin = d;
            if (d > dmax) dmax = d;
        }
    }
    ch->d_min = dmin - 2.0f;
    ch->d_max = dmax + 2.0f;
}

static uint32_t premul_over(uint32_t top, uint32_t bot) {
    unsigned a = top >> 24;
    if (a == 255) return top;
    if (a == 0) return bot;
    unsigned rem = 255 - a;
    unsigned ba = bot >> 24;
    unsigned oa = a + ((ba * rem + 127) / 255);
    unsigned r = ((top >> 16) & 255) + ((((bot >> 16) & 255) * rem + 127) / 255);
    unsigned g = ((top >> 8)  & 255) + ((((bot >> 8)  & 255) * rem + 127) / 255);
    unsigned b = (top & 255)         + (((bot & 255)         * rem + 127) / 255);
    if (oa > 255) oa = 255;
    if (r > 255) r = 255;
    if (g > 255) g = 255;
    if (b > 255) b = 255;
    return (oa << 24) | (r << 16) | (g << 8) | b;
}

static bool build_joined_chain(LimbChain *dst, const Segment *upper, const Segment *lower, bool upper_on_top) {
    Layer a = upper->image, b = lower->image;
    if (!a.pixels || !b.pixels) return false;
    int x0 = a.x < b.x ? a.x : b.x;
    int y0 = a.y < b.y ? a.y : b.y;
    int x1 = (a.x + a.w) > (b.x + b.w) ? (a.x + a.w) : (b.x + b.w);
    int y1 = (a.y + a.h) > (b.y + b.h) ? (a.y + a.h) : (b.y + b.h);
    Layer im = {x0, y0, x1 - x0, y1 - y0, NULL};
    im.pixels = art_malloc((size_t)im.w * im.h * sizeof(uint32_t));
    if (!im.pixels) return false;
    memset(im.pixels, 0, (size_t)im.w * im.h * sizeof(uint32_t));
    for (int y = y0; y < y1; ++y) {
        for (int x = x0; x < x1; ++x) {
            uint32_t pa = 0, pb = 0;
            if (x >= a.x && x < a.x + a.w && y >= a.y && y < a.y + a.h)
                pa = a.pixels[(y - a.y) * a.w + (x - a.x)];
            if (x >= b.x && x < b.x + b.w && y >= b.y && y < b.y + b.h)
                pb = b.pixels[(y - b.y) * b.w + (x - b.x)];
            uint32_t out = upper_on_top ? premul_over(pa, pb) : premul_over(pb, pa);
            im.pixels[(y - y0) * im.w + (x - x0)] = out;
        }
    }
    *dst = (LimbChain){
        .image = im,
        .x0 = upper->x, .y0 = upper->y,
        .x1 = 0.5f * (upper->x + upper->dx + lower->x),
        .y1 = 0.5f * (upper->y + upper->dy + lower->y),
        .x2 = lower->x + lower->dx, .y2 = lower->y + lower->dy
    };
    measure_chain_width(dst);
    return true;
}

static bool clone_chain(LimbChain *dst, const LimbChain *src) {
    *dst = *src;
    if (!src->image.pixels) return true;
    size_t nb = (size_t)src->image.w * src->image.h * sizeof(uint32_t);
    dst->image.pixels = art_malloc(nb);
    if (!dst->image.pixels) return false;
    memcpy(dst->image.pixels, src->image.pixels, nb);
    return true;
}

static bool profile(em_canvas_t *canvas, em_scene_player_t *player, int view) {
    int dir=view/4;
    bool right=view==4;
    // The near limb has full contrast. Reuse it on the far side under depth testing.
    float x=right ? 226 : 254;
    Segment *set=limbs[dir][0];
    Layer arm,leg;
    if (!capture(canvas,player,&arm,right?"arm_l_upper_limb":"arm_r_upper_limb",view) ||
        !capture(canvas,player,&leg,right?"leg_l_thigh_limb":"leg_r_thigh_limb",view))
        return false;
    bool ok=extract(&set[UPPER],arm,175,233,x,194,0,34,0,true) &&
            extract(&set[LOWER],arm,223,270,x,228,0,34,0,true) &&
            extract(&set[THIGH],leg,300,341,x,296,0,39,0,false) &&
            extract(&set[SHIN],leg,328,390,x,335,0,49,0,false);
    // Keep uncut continuous arm & leg artwork directly for 2-bone skinned mesh!
    Segment full_arm={0}, full_leg={0};
    ok = ok && extract(&full_arm,arm,175,270,x,194,0,68,0,true)
            && extract(&full_leg,leg,298,390,x,296,0,88,0,false);
    free(arm.pixels);
    free(leg.pixels);
    if (ok) {
        arm_chains[dir][0]=(LimbChain){full_arm.image, x, 194, x, 228, x, 262, 0, 0, 0, 0};
        leg_chains[dir][0]=(LimbChain){full_leg.image, x, 296, x, 335, x, 384, 0, 0, 0, 0};
        measure_chain_width(&arm_chains[dir][0]);
        measure_chain_width(&leg_chains[dir][0]);
        ok = clone_chain(&arm_chains[dir][1], &arm_chains[dir][0]) &&
             clone_chain(&leg_chains[dir][1], &leg_chains[dir][0]);
    }
    set[HAND]=(Segment){.x=x,.y=262,.dy=18};
    set[SHOE]=(Segment){.x=x,.y=384};
    if (!ok || !capture(canvas,player,&set[HAND].image,right?"arm_l_hand":"arm_r_hand",view) ||
        !capture(canvas,player,&set[SHOE].image,right?"leg_l_shoe":"leg_r_shoe",view))
        return false;
    for (int pt=0; pt<PARTS; ++pt) {
        limbs[dir][1][pt] = set[pt];
        if (set[pt].image.pixels) {
            size_t nb = (size_t)set[pt].image.w * set[pt].image.h * sizeof(uint32_t);
            limbs[dir][1][pt].image.pixels = art_malloc(nb);
            if (!limbs[dir][1][pt].image.pixels) return false;
            memcpy(limbs[dir][1][pt].image.pixels, set[pt].image.pixels, nb);
        }
    }
    return true;
}

static bool rear(em_canvas_t *canvas, em_scene_player_t *player) {
    Layer arms,legs;
    if (!capture(canvas,player,&arms,"back_1",8) ||
        !capture(canvas,player,&legs,"back",8)) return false;
    bool ok=true;
    for (int side=0; side<2; ++side) {
        int sign=side ? -1 : 1;
        Segment *set=limbs[2][side];
        Segment full_arm={0}, full_leg={0};
        ok=ok && extract(&set[UPPER],arms,181,234,240+sign*30,194,sign*7,35,sign,true)
              && extract(&set[LOWER],arms,223,266,240+sign*37,229,sign*17,32,sign,true)
              && extract(&set[HAND],arms,257,284,240+sign*54,261,sign*12,13,sign,true)
              && extract(&set[THIGH],legs,298,342,240+sign*16,296,0,38,sign,false)
              && extract(&set[SHIN],legs,328,386,240+sign*16,334,0,47,sign,false)
              && extract(&set[SHOE],legs,376,423,240+sign*16,381,0,0,sign,false)
              && extract(&full_arm,arms,181,266,240+sign*30,194,sign*24,67,sign,true)
              && extract(&full_leg,legs,298,386,240+sign*16,296,0,85,sign,false);
        if (ok) {
            arm_chains[2][side]=(LimbChain){full_arm.image,
                240+sign*30, 194, 240+sign*37, 229, 240+sign*54, 261, 0, 0, 0, 0};
            leg_chains[2][side]=(LimbChain){full_leg.image,
                240+sign*16, 296, 240+sign*16, 334, 240+sign*16, 381, 0, 0, 0, 0};
            measure_chain_width(&arm_chains[2][side]);
            measure_chain_width(&leg_chains[2][side]);
        }
    }
    free(arms.pixels);
    free(legs.pixels);
    return ok;
}

static bool expression_pose(em_canvas_t *canvas, const em_scene_asset_t *asset,
                       int view, Layer *dest, float eyes, float happy, float mouth, float round, float gx, float gy, float brow) {
    em_scene_player_t *p=calloc(1,sizeof(*p));
    if (!p) return false;
    if (em_scene_player_init_with_view_limit(p,em_canvas_display(canvas),asset,2)!=ESP_OK) {
        free(p);
        return false;
    }
    em_scene_player_set_view(p,240,240,1);
    const char *names[]={"eye_open","eye_smile","mouth_smile","mouth_open","mouth_round","gaze_x","gaze_y","brow_raise"};
    float values[]={eyes,happy,happy,mouth,round,gx,gy,brow};
    for (unsigned i=0;i<sizeof(values)/sizeof(values[0]);++i) {
        int ch=em_scene_player_find_channel(asset,names[i]);
        if (ch>=0) em_scene_player_set_channel_override(p,ch,values[i],1);
    }
    em_scene_player_set_talk_level(p,mouth);
    em_scene_player_advance(p,.04f);
    Layer full={0};
    bool ok=capture(canvas,p,&full,"head",view);
    em_scene_player_deinit(p);
    free(p);
    if (!ok) return false;
    // Only cache the face rectangle for each expression.
    int x0=full.x>180?full.x:180, x1=full.x+full.w<300?full.x+full.w:300;
    int y0=full.y>114?full.y:114, y1=full.y+full.h<182?full.y+full.h:182;
    if (x1<=x0 || y1<=y0) { free(full.pixels); return false; }
    *dest=(Layer){x0,y0,x1-x0,y1-y0,NULL};
    dest->pixels=art_malloc(dest->w*dest->h*sizeof(uint32_t));
    if (dest->pixels) for (int y=0;y<dest->h;++y)
        memcpy(dest->pixels+y*dest->w,full.pixels+(y+y0-full.y)*full.w+x0-full.x,
               dest->w*sizeof(uint32_t));
    free(full.pixels);
    return dest->pixels!=NULL;
}

static bool expression(em_canvas_t *cv,const em_scene_asset_t *asset,int view,
                       Layer *dst,float eyes,float happy,float mouth) {
    return expression_pose(cv,asset,view,dst,eyes,happy,mouth,0,0,0,0);
}

static bool portrait_init(em_canvas_t *cv,const em_scene_asset_t *asset) {
    const float offsets[4][2]={{-1,0},{1,0},{0,-1},{0,1}};
    // AA, IH, OU, EE, OH approximated by native opening and rounding.
    const float shapes[5][2]={{.95f,0},{.22f,0},{.18f,1},{.48f,.1f},{.74f,.9f}};
    if (!expression(cv,asset,0,&neutral,1,0,0)) return false;
    if (!expression(cv,asset,0,&half_lid,.52f,0,0)) return false;
    face_buffer=neutral;
    face_buffer.pixels=art_malloc(neutral.w*neutral.h*4);
    if (!face_buffer.pixels) return false;
    for (int i=0;i<4;i++)
        if (!expression_pose(cv,asset,0,&gaze[i],1,0,0,0,offsets[i][0],offsets[i][1],-offsets[i][1])) return false;
    for (int i=0;i<5;i++)
        if (!expression_pose(cv,asset,0,&vowels[i],1,0,shapes[i][0],shapes[i][1],0,0,0)) return false;
    // All patches used by update_face must share the neutral UV rectangle.
    Layer *poses[]={&blink[0],&half_lid,&smile,&gaze[0],&gaze[1],&gaze[2],&gaze[3],
                    &vowels[0],&vowels[1],&vowels[2],&vowels[3],&vowels[4]};
    for (unsigned i=0;i<sizeof(poses)/sizeof(poses[0]);++i) {
        Layer *a=poses[i];
        if (a->x!=neutral.x || a->y!=neutral.y || a->w!=neutral.w || a->h!=neutral.h)
            return false;
    }
    return true;
}

// A captured pose may already include IK and clothing offsets. Register
// each endpoint to the painted centerline, retaining overlap at the cut.
static float center_at(Layer im, int y, float fallback) {
    int left=im.w, right=-1;
    for (int x=0;x<im.w;x++) {
        if ((im.pixels[y*im.w+x]>>24)<170) continue;
        if (x<left) left=x;
        right=x;
    }
    return right>=left ? im.x+(left+right)*.5f : fallback;
}

static void register_arm(Segment *part) {
    Layer im=part->image;
    if (im.h<12) return;
    int start=(int)fmaxf(4,fminf(im.h-7,part->y-im.y));
    int end=(int)fmaxf(start+2,fminf(im.h-4,part->y+part->dy-im.y));
    float x=center_at(im,start,part->x);
    float tip=center_at(im,end,part->x+part->dx);
    part->x=x;
    part->y=im.y+start;
    part->dx=tip-x;
    part->dy=end-start;
}

// Interpolate pairs of premultiplied channels without a floating-point divide.
static inline uint32_t lerp8(uint32_t a,uint32_t b,unsigned t) {
    const uint32_t mask=0xff00ff;
    uint32_t rb=(a&mask)*(256-t)+(b&mask)*t;
    uint32_t ag=((a>>8)&mask)*(256-t)+((b>>8)&mask)*t;
    return ((rb>>8)&mask)|(ag&0xff00ff00);
}

static inline uint32_t tri_bilinear(const uint32_t *p, const uint32_t *q,
                                    unsigned tx, unsigned ty) {
#if UINTPTR_MAX > UINT32_MAX
    // Four independent 16-bit lanes, preserving truncation after each axis.
    const uint64_t mask = UINT64_C(0x00ff00ff00ff00ff);
    uint64_t a = (p[0] | ((uint64_t)p[0]<<24)) & mask;
    uint64_t b = (p[1] | ((uint64_t)p[1]<<24)) & mask;
    uint64_t c = (q[0] | ((uint64_t)q[0]<<24)) & mask;
    uint64_t d = (q[1] | ((uint64_t)q[1]<<24)) & mask;
    uint64_t top = ((a*(256-tx)+b*tx)>>8) & mask;
    uint64_t bottom = ((c*(256-tx)+d*tx)>>8) & mask;
    uint64_t r = ((top*(256-ty)+bottom*ty)>>8) & mask;
    return (uint32_t)(r | (r>>24));
#else
    return lerp8(lerp8(p[0],p[1],tx),lerp8(q[0],q[1],tx),ty);
#endif
}

static bool alloc_tri_buffers(void);

static uint32_t sample_layer_bilinear(Layer im, float u, float v) {
    if (!im.pixels || u < 0.f || v < 0.f || u > (float)(im.w - 1) || v > (float)(im.h - 1))
        return 0;
    int ix = (int)u, iy = (int)v;
    if (ix >= im.w - 1) ix = im.w - 2;
    if (iy >= im.h - 1) iy = im.h - 2;
    if (ix < 0) ix = 0;
    if (iy < 0) iy = 0;
    const uint32_t *t = im.pixels + iy * im.w + ix;
    const uint32_t *n = t + im.w;
    unsigned tx = (unsigned)((u - (float)ix) * 256.f);
    unsigned ty = (unsigned)((v - (float)iy) * 256.f);
    return lerp8(lerp8(t[0], t[1], tx), lerp8(n[0], n[1], tx), ty);
}

static uint32_t blend_weighted_argb(const uint32_t *c, const float *w, int n, bool preserve_dom) {
    float sw = 0.f, sw_op = 0.f, sa = 0.f, sr = 0.f, sg = 0.f, sb = 0.f;
    float best_w = -1.f;
    unsigned a_dom = 0;
    for (int i = 0; i < n; ++i) {
        if (w[i] <= 1e-5f) continue;
        float wi = w[i];
        unsigned ai = c[i] >> 24;
        if (wi > best_w) { best_w = wi; a_dom = ai; }
        sw += wi;
        sw_op += wi * ((float)ai / 255.f);
        sa += wi * (float)ai;
        sr += wi * (float)((c[i] >> 16) & 255u);
        sg += wi * (float)((c[i] >> 8) & 255u);
        sb += wi * (float)(c[i] & 255u);
    }
    if (sw <= 1e-5f) return 0;
    float avg_a = sa / sw;
    if (preserve_dom && a_dom >= 200u) avg_a = 255.f;
    else if (preserve_dom && a_dom >= 32u && avg_a < (float)a_dom) avg_a = 0.5f * (avg_a + (float)a_dom);
    unsigned oa = (unsigned)fminf(255.f, fmaxf(0.f, avg_a + 0.5f));
    if (oa < 6u || sw_op <= 1e-4f) return 0;
    float scale_rgb = ((float)oa / 255.f) / sw_op;
    unsigned or_ = (unsigned)fminf((float)oa, fmaxf(0.f, sr * scale_rgb + 0.5f));
    unsigned og  = (unsigned)fminf((float)oa, fmaxf(0.f, sg * scale_rgb + 0.5f));
    unsigned ob  = (unsigned)fminf((float)oa, fmaxf(0.f, sb * scale_rgb + 0.5f));
    return (oa << 24) | (or_ << 16) | (og << 8) | ob;
}

static bool build_cyl_body_atlas(BodyCyl *dst, const Layer views[4], int min_y_clamp, const BodyCyl *skirt_ref) {
    static const float waist_x[4] = {239.f, 235.f, 240.f, 245.f};
    bool is_skirt = (skirt_ref == NULL);
    int y0 = 480, y1 = 0;
    for (int v = 0; v < 4; ++v) {
        if (!views[v].pixels) return false;
        if (views[v].y < y0) y0 = views[v].y;
        if (views[v].y + views[v].h > y1) y1 = views[v].y + views[v].h;
    }
    if (y0 < min_y_clamp) y0 = min_y_clamp;
    int H = y1 - y0;
    if (H <= 4) return false;
    dst->y0 = y0;
    dst->h = H;
    dst->rx = art_malloc((size_t)H * sizeof(float));
    dst->rz = art_malloc((size_t)H * sizeof(float));
    uint32_t *pix = art_malloc((size_t)BODY_CYL_W * (size_t)H * sizeof(uint32_t));
    if (!dst->rx || !dst->rz || !pix) return false;
    memset(pix, 0, (size_t)BODY_CYL_W * (size_t)H * sizeof(uint32_t));

    float *lw[4], *rw[4];
    for (int v = 0; v < 4; ++v) {
        lw[v] = calloc((size_t)H, sizeof(float));
        rw[v] = calloc((size_t)H, sizeof(float));
        if (!lw[v] || !rw[v]) return false;
        const Layer im = views[v];
        for (int r = 0; r < H; ++r) {
            int ay = y0 + r;
            int iy = ay - im.y;
            if (iy < 0 || iy >= im.h) continue;
            const uint32_t *row = im.pixels + iy * im.w;
            int min_x = im.w, max_x = -1;
            for (int x = 0; x < im.w; ++x) {
                if ((row[x] >> 24) >= 24u) {
                    if (x < min_x) min_x = x;
                    if (x > max_x) max_x = x;
                }
            }
            if (max_x >= min_x) {
                float lx = waist_x[v] - (float)(im.x + min_x) + 1.2f;
                float rx = (float)(im.x + max_x) - waist_x[v] + 1.2f;
                lw[v][r] = fmaxf(4.f, lx);
                rw[v][r] = fmaxf(4.f, rx);
            }
        }
        // Fill sparse rows from nearest valid neighbor
        for (int r = 1; r < H; ++r) if (lw[v][r] < 1.f && lw[v][r-1] >= 1.f) { lw[v][r] = lw[v][r-1]; rw[v][r] = rw[v][r-1]; }
        for (int r = H - 2; r >= 0; --r) if (lw[v][r] < 1.f && lw[v][r+1] >= 1.f) { lw[v][r] = lw[v][r+1]; rw[v][r] = rw[v][r+1]; }
        // Skirt: prevent inward pumpkin-pinch below the widest A-line flare!
        if (is_skirt) {
            float max_l = 0.f, max_r = 0.f;
            for (int r = 0; r < H; ++r) {
                if (lw[v][r] >= max_l) max_l = lw[v][r];
                else lw[v][r] = max_l + 0.25f;
                if (rw[v][r] >= max_r) max_r = rw[v][r];
                else rw[v][r] = max_r + 0.25f;
            }
        }
    }

    for (int r = 0; r < H; ++r) {
        int ay = y0 + r;
        float w0 = 0.5f * (lw[0][r] + rw[0][r]);
        float w2 = 0.5f * (lw[2][r] + rw[2][r]);
        float rx_r = (w0 > 4.f) ? w0 : w2;
        float rz_r = 0.25f * (lw[1][r] + rw[1][r] + lw[3][r] + rw[3][r]);
        if (!is_skirt && skirt_ref) {
            if (ay <= 234) {
                // Keep upper torso realistic depth so chest bow doesn't fling on minor turns
                rz_r = fminf(rz_r, rx_r * 0.64f);
            }
            if (ay >= 229) {
                int sr = ay - skirt_ref->y0;
                if (sr < 0) sr = 0;
                if (sr >= skirt_ref->h) sr = skirt_ref->h - 1;
                rx_r = fmaxf(rx_r, skirt_ref->rx[sr] + 1.8f);
                rz_r = fmaxf(rz_r, skirt_ref->rz[sr] + 1.8f);
            }
        }
        dst->rx[r] = fmaxf(6.f, rx_r);
        dst->rz[r] = fmaxf(6.f, rz_r);
        for (int c = 0; c < BODY_CYL_W; ++c) {
            float phi = -3.14159265f + 6.2831853f * ((float)c + 0.5f) / (float)BODY_CYL_W;
            uint32_t col_v[4] = {0};
            float wt_v[4] = {0};
            for (int v = 0; v < 4; ++v) {
                // Below waist (ay >= 232), only retain front view's hanging waist bow/ribbon!
                if (!is_skirt && ay >= 232 && v != 0) continue;
                float a = phi + (float)v * 1.57079633f;
                float vis = cosf(a);
                if (vis <= 0.02f) continue;
                float s = sinf(a) * 1.015f;
                float dx = (s >= 0.f) ? (s * rw[v][r]) : (s * lw[v][r]);
                if (!is_skirt && ay >= 232 && v == 0) {
                    // Map front hanging waist bow onto the wider skirt-shell radius
                    dx = sinf(a) * dst->rx[r];
                    if (fabsf(phi) > 0.80f) continue;
                }
                float u = waist_x[v] + dx - (float)views[v].x;
                float vv = (float)(ay - views[v].y);
                col_v[v] = sample_layer_bilinear(views[v], u, vv);
                float vis2 = vis * vis;
                float w = vis2 * vis2 * vis; // vis^5: razor-sharp front/back views, narrow cross-blend
                // Keep transparent V-collar open on front view
                if (v == 0 && ay < 194 && fabsf(phi) < 0.55f && (col_v[v] >> 24) < 32u)
                    w *= 2.5f;
                wt_v[v] = w;
            }
            pix[r * BODY_CYL_W + c] = blend_weighted_argb(col_v, wt_v, 4, true);
        }
    }
    for (int v = 0; v < 4; ++v) { free(lw[v]); free(rw[v]); }
    dst->image = (Layer){0, y0, BODY_CYL_W, H, pix};
    return true;
}

static bool prepare(em_scene_bundle_t *bundle, em_canvas_t *canvas) {
    static const char *names[2][PARTS]={
        {"arm_l_upper","arm_l_forearm","arm_l_hand","leg_l_thigh","leg_l_shin","leg_l_shoe"},
        {"arm_r_upper","arm_r_forearm","arm_r_hand","leg_r_thigh","leg_r_shin","leg_r_shoe"}};
    for (int i=0;i<16;++i) {
        const em_scene_asset_t *asset;
        if (em_scene_bundle_activate_angle(bundle,i*22.5f,&asset)!=ESP_OK) return false;
        em_scene_player_t *player=calloc(1,sizeof(*player));
        if (!player || em_scene_player_init_with_view_limit(player,em_canvas_display(canvas),asset,2)!=ESP_OK)
            return false;
        em_scene_player_set_view(player,240,240,1);
        em_scene_player_advance(player,.01f);
        bool ok=capture(canvas,player,&heads[i],"head",i);
        if (i<=3 || i>=13) ok=ok && expression(canvas,asset,i,&blink[i],0,0,0);
        if (i==0) ok=ok && expression(canvas,asset,0,&smile,1,1,0)
                         && portrait_init(canvas,asset)
                         && capture(canvas,player,&neck_art,"neck",0);
        if (i==0) ok=ok && capture(canvas,player,&tails[0],"hair_l",i)
                         && capture(canvas,player,&tails[1],"hair_r",i);
        if (i==4 || i==12)
            ok=ok && capture(canvas,player,&profiles[i==12],"torso_back_acc",i);
        if (i%4==0) {
            ok=ok && capture(canvas,player,&shirts[i/4],"shirt",i)
                  && capture(canvas,player,&skirts[i/4],"skirt",i);
        }
        if (i==4 || i==12) ok=ok && profile(canvas,player,i);
        if (i==8) ok=ok && rear(canvas,player);
        if (i==0) {
            for (int side=0;side<2;++side) {
                int sign=side?1:-1;
                Segment *set=limbs[0][side];
                set[UPPER]=(Segment){.x=art->axis+sign*art->shoulder,.y=art->shoulder_y,.dx=sign*(art->elbow_x-art->shoulder),.dy=art->elbow_y-art->shoulder_y};
                set[LOWER]=(Segment){.x=art->axis+sign*art->elbow_x,.y=art->elbow_y,.dx=sign*(art->wrist_x-art->elbow_x),.dy=art->wrist_y-art->elbow_y};
                set[HAND]=(Segment){.x=art->axis+sign*art->wrist_x,.y=art->wrist_y,.dx=sign*7,.dy=12};
                set[THIGH]=(Segment){.x=239+sign*16,.y=294,.dy=36};
                set[SHIN]=(Segment){.x=239+sign*16,.y=330,.dy=56};
                set[SHOE]=(Segment){.x=239+sign*16,.y=386};
                for (int part=0;part<PARTS;++part)
                    ok=ok && capture(canvas,player,&set[part].image,
                        part==HAND ? (side?art->open_hand:art->closed_hand) : names[side][part],i);
            }
        }
        em_scene_player_deinit(player);
        free(player);
        if (!ok) return false;
    }
    for (int dir=0;dir<4;dir++) for (int side=0;side<2;side++) {
        register_arm(&limbs[dir][side][UPPER]);
        register_arm(&limbs[dir][side][LOWER]);
    }
    // Synthesize continuous front-view arm & leg chains (profile/rear are already uncut)
    for (int side=0; side<2; ++side) {
        if (!build_joined_chain(&arm_chains[0][side], &limbs[0][side][UPPER], &limbs[0][side][LOWER], true))
            return false;
        if (!build_joined_chain(&leg_chains[0][side], &limbs[0][side][THIGH], &limbs[0][side][SHIN], false))
            return false;
    }
    // Also register profile/rear arm chain joint endpoints to their painted centerlines
    for (int dir=1; dir<4; ++dir) for (int side=0; side<2; ++side) {
        arm_chains[dir][side].x0 = limbs[dir][side][UPPER].x;
        arm_chains[dir][side].y0 = limbs[dir][side][UPPER].y;
        arm_chains[dir][side].x1 = 0.5f * (limbs[dir][side][UPPER].x + limbs[dir][side][UPPER].dx + limbs[dir][side][LOWER].x);
        arm_chains[dir][side].y1 = 0.5f * (limbs[dir][side][UPPER].y + limbs[dir][side][UPPER].dy + limbs[dir][side][LOWER].y);
        arm_chains[dir][side].x2 = limbs[dir][side][LOWER].x + limbs[dir][side][LOWER].dx;
        arm_chains[dir][side].y2 = limbs[dir][side][LOWER].y + limbs[dir][side][LOWER].dy;
        measure_chain_width(&arm_chains[dir][side]);
    }
    if (!prepare_cylinders && !use_param3d) return true;
    if (!build_cyl_body_atlas(&skirt_cyl, skirts, 224, NULL)) return false;
    if (!build_cyl_body_atlas(&shirt_cyl, shirts, 178, &skirt_cyl)) return false;
    return true;
}

static bool init_motion(const uint8_t *motion,size_t bytes) {
    if (bytes!=sizeof(bones)+FRAMES*BONES*sizeof(Key)) return false;
    memcpy(bones,motion,sizeof(bones));
    for (int i=0;i<BONES;++i)
        if (bones[i].parent < -1 || bones[i].parent>=i) return false;
    keys[0]=motion+sizeof(bones);

    return alloc_tri_buffers();
}

static bool start_renderer(bool ok) {
    if (!ok) return false;
#ifdef ESP_PLATFORM
    static bool worker_started = false;
    if (!worker_started) {
        if (!ready) ready = xSemaphoreCreateBinary();
        if (!finished) finished = xSemaphoreCreateBinary();
        if (!ready || !finished ||
            xTaskCreatePinnedToCore(helper,"art_rows",8192,NULL,3,NULL,0)!=pdPASS) return false;
        worker_started = true;
    }
#endif
    return true;
}

typedef struct {
    const uint8_t *cur;
    const uint8_t *end;
} MemReader;

static bool mr_read(MemReader *r, void *dst, size_t n) {
    if ((size_t)(r->end - r->cur) < n) return false;
    if (n) memcpy(dst, r->cur, n);
    r->cur += n;
    return true;
}

static bool validate_reg_profile(const PortraitProfile *p) {
    const float vals[] = {
        p->axis, p->waist, p->neck_pivot, p->shoulder_y, p->shoulder,
        p->elbow_x, p->elbow_y, p->wrist_x, p->wrist_y, p->front_limit, p->profile_limit,
        p->leg_spacing, p->leg_start, p->thigh_length, p->shin_length, p->ankle_height,
        p->head_seat, p->collar_depth, p->minimum_projection
    };
    for (size_t i = 0; i < sizeof(vals) / sizeof(vals[0]); ++i)
        if (!isfinite(vals[i]) || vals[i] < 0.f || vals[i] > 480.f) return false;
    return p->thigh_length >= 1.f && p->shin_length >= 1.f &&
           p->elbow_y > p->shoulder_y && p->wrist_y > p->elbow_y &&
           p->minimum_projection <= 1.f;
}

static void fill_reg_profile_fields(PortraitProfile *p, const float v[19]) {
    *p = stage_default_profile;
    p->axis = v[0]; p->waist = v[1]; p->neck_pivot = v[2];
    p->shoulder_y = v[3]; p->shoulder = v[4];
    p->elbow_x = v[5]; p->elbow_y = v[6];
    p->wrist_x = v[7]; p->wrist_y = v[8];
    p->front_limit = v[9]; p->profile_limit = v[10];
    p->leg_spacing = v[11]; p->leg_start = v[12];
    p->thigh_length = v[13]; p->shin_length = v[14];
    p->ankle_height = v[15]; p->head_seat = v[16];
    p->collar_depth = v[17]; p->minimum_projection = v[18];
}

static bool read_rig1_part(MemReader *r, Segment *part, bool optional, bool bone) {
    int32_t rect[4];
    float axis[4];
    if (!mr_read(r, rect, sizeof(rect)) || !mr_read(r, axis, sizeof(axis))) return false;
    for (int i = 0; i < 4; ++i)
        if (!isfinite(axis[i]) || fabsf(axis[i]) > 960.f) return false;
    if (rect[0] < -480 || rect[0] > 480 || rect[1] < -480 || rect[1] > 480) return false;
    if (optional && !rect[2] && !rect[3]) return true;
    if (rect[2] < 1 || rect[2] > 480 || rect[3] < 1 || rect[3] > 480 ||
        (bone && hypotf(axis[2], axis[3]) < 1.f)) return false;
    size_t bytes = (size_t)rect[2] * (size_t)rect[3] * sizeof(uint32_t);
    if ((size_t)(r->end - r->cur) < bytes) return false;
    uint32_t *pixels = art_malloc(bytes);
    if (!pixels) return false;
    memcpy(pixels, r->cur, bytes);
    r->cur += bytes;
    *part = (Segment){{rect[0], rect[1], rect[2], rect[3], pixels}, axis[0], axis[1], axis[2], axis[3]};
    return true;
}

static bool read_rig2_strip(MemReader *r, const Layer *pool, uint16_t num_sprites, RegLimbStrip *dst) {
    uint16_t idx = 0;
    float m[8];
    if (!mr_read(r, &idx, 2) || idx >= num_sprites || !mr_read(r, m, sizeof(m)))
        return false;
    for (int k = 0; k < 8; ++k)
        if (!isfinite(m[k]) || fabsf(m[k]) > 960.f) return false;
    if (m[2] < 1.f || m[3] < 1.f) return false;
    *dst = (RegLimbStrip){
        .image = pool[idx],
        .x0 = m[0], .y0 = m[1],
        .x1 = m[0], .y1 = m[1] + m[2],
        .x2 = m[0], .y2 = m[1] + m[2] + m[3],
        .d_min = m[4], .d_max = m[5],
        .t_head = m[6], .t_tail = m[7],
    };
    return true;
}

static bool unpack_rig2_payload(uint8_t *buf, size_t len, RegisteredArt *out) {
    MemReader r = {buf, buf + len};
    float vals[19];
    uint32_t flags = 0;
    uint16_t expr_idx[3] = {0xFFFFu, 0xFFFFu, 0xFFFFu};
    uint16_t num_sprites = 0;
    if (!mr_read(&r, vals, sizeof(vals)) || !mr_read(&r, &flags, sizeof(flags)) ||
        !mr_read(&r, expr_idx, sizeof(expr_idx)) || !mr_read(&r, &num_sprites, sizeof(num_sprites)))
        return false;
    fill_reg_profile_fields(&out->profile, vals);
    if (!validate_reg_profile(&out->profile) || num_sprites == 0 || num_sprites > 1024)
        return false;
    // Keep in sync with rig_info() in the stage packer.
    if (flags & ~0x1fffu) return false;
    out->prebaked = (flags & 0x80u) != 0;
    out->hair_locks = (flags & 1u) != 0;
    out->neck_mesh = (flags & 2u) != 0;
    out->fold_elbows = (flags & 4u) != 0;

    Layer *pool = calloc(num_sprites, sizeof(Layer));
    if (!pool) return false;
    bool ok = true;
    for (uint16_t i = 0; i < num_sprites && ok; ++i) {
        int16_t ox = 0, oy = 0;
        uint16_t w = 0, h = 0;
        if (!mr_read(&r, &ox, 2) || !mr_read(&r, &oy, 2) ||
            !mr_read(&r, &w, 2) || !mr_read(&r, &h, 2) ||
            ox < -480 || ox > 480 || oy < -480 || oy > 480 ||
            w < 1 || w > 480 || h < 1 || h > 480) {
            ok = false;
            break;
        }
        size_t bytes = (size_t)w * (size_t)h * sizeof(uint32_t);
        if ((size_t)(r.end - r.cur) < bytes) { ok = false; break; }
        // RIG2 starts its sprite pool at byte 88; each header is 8 bytes
        // and BGRA texels are four bytes. Keep the single inflated block.
        if ((uintptr_t)r.cur % sizeof(uint32_t)) { ok = false; break; }
        uint32_t *pix = (uint32_t *)(buf + (r.cur - buf));
        r.cur += bytes;
        pool[i] = (Layer){ox, oy, w, h, pix};
    }

    if (ok) {
        Layer *expr_dst[3] = {&out->front_blink, &out->front_smile, &out->front_talk};
        for (int e = 0; e < 3; ++e) {
            if (expr_idx[e] == 0xFFFFu) continue;
            if (expr_idx[e] >= num_sprites) { ok = false; break; }
            *expr_dst[e] = pool[expr_idx[e]];
        }
    }

    for (int v = 0; v < 16 && ok; ++v) {
        RegisteredView *rv = &out->views[v];
        uint8_t covers = 0;
        if (!mr_read(&r, &covers, 1) || covers > 1) { ok = false; break; }
        rv->covers_arms = covers != 0;
        if (out->prebaked) {
            Segment *slots[12] = {
                &rv->head, &rv->hair, &rv->body, &rv->skirt, &rv->collar,
                &rv->locks_art[0], &rv->locks_art[1], &rv->locks_art[2],
                &rv->limb[0][HAND], &rv->limb[0][SHOE],
                &rv->limb[1][HAND], &rv->limb[1][SHOE]
            };
            for (int s = 0; s < 12; ++s) {
                bool optional = (s == 1 || (s >= 3 && s <= 7));
                uint16_t idx = 0;
                if (!mr_read(&r, &idx, 2)) { ok = false; break; }
                if (idx == 0xFFFFu) {
                    if (!optional) { ok = false; break; }
                    continue;
                }
                float axis[4];
                if (idx >= num_sprites || !mr_read(&r, axis, sizeof(axis))) { ok = false; break; }
                for (int k = 0; k < 4; ++k)
                    if (!isfinite(axis[k]) || fabsf(axis[k]) > 960.f) { ok = false; break; }
                if (!ok) break;
                *slots[s] = (Segment){pool[idx], axis[0], axis[1], axis[2], axis[3]};
            }
            if (!ok ||
                !read_rig2_strip(&r, pool, num_sprites, &rv->arm_strip[0]) ||
                !read_rig2_strip(&r, pool, num_sprites, &rv->arm_strip[1]) ||
                !read_rig2_strip(&r, pool, num_sprites, &rv->leg_strip[0]) ||
                !read_rig2_strip(&r, pool, num_sprites, &rv->leg_strip[1])) {
                ok = false;
                break;
            }
        } else {
            Segment *slots[19] = {
                &rv->head, &rv->hair, &rv->body, &rv->collar,
                &rv->locks_art[0], &rv->locks_art[1], &rv->locks_art[2],
                &rv->limb[0][UPPER], &rv->limb[0][LOWER], &rv->limb[0][HAND],
                &rv->limb[0][THIGH], &rv->limb[0][SHIN],  &rv->limb[0][SHOE],
                &rv->limb[1][UPPER], &rv->limb[1][LOWER], &rv->limb[1][HAND],
                &rv->limb[1][THIGH], &rv->limb[1][SHIN],  &rv->limb[1][SHOE]
            };
            for (int s = 0; s < 19; ++s) {
                bool optional = (s == 1 || (s >= 3 && s <= 6));
                bool bone = (s == 7 || s == 8 || s == 10 || s == 11 ||
                             s == 13 || s == 14 || s == 16 || s == 17);
                uint16_t idx = 0;
                if (!mr_read(&r, &idx, 2)) { ok = false; break; }
                if (idx == 0xFFFFu) {
                    if (!optional) { ok = false; break; }
                    continue;
                }
                float axis[4];
                if (idx >= num_sprites || !mr_read(&r, axis, sizeof(axis))) { ok = false; break; }
                for (int k = 0; k < 4; ++k)
                    if (!isfinite(axis[k]) || fabsf(axis[k]) > 960.f) { ok = false; break; }
                if (!ok || (bone && hypotf(axis[2], axis[3]) < 1.f)) { ok = false; break; }
                *slots[s] = (Segment){pool[idx], axis[0], axis[1], axis[2], axis[3]};
            }
        }
    }
    if (ok && out->prebaked) {
        ok = mr_read(&r, out->head_nom, sizeof(out->head_nom)) &&
             mr_read(&r, out->body_nom, sizeof(out->body_nom)) &&
             mr_read(&r, out->head_env, sizeof(out->head_env)) &&
             mr_read(&r, out->lock_coverage, sizeof(out->lock_coverage));
        for (int k = 0; k < 16 && ok; ++k)
            if (!isfinite(out->head_nom[k]) || !isfinite(out->body_nom[k])) ok = false;
        for (int k = 0; k < 3 && ok; ++k)
            if (!isfinite(out->head_env[k]) || out->head_env[k] <= 0.f || out->head_env[k] > 240.f) ok = false;
    }
    if (ok && (flags & 32u)) {
        const size_t n = 12 + 16*12*sizeof(float);
        if ((size_t)(r.end-r.cur) < n) ok = false;
        else { out->face_rig = r.cur; r.cur += n; }
    }
    if (ok && (flags & 64u)) {
        ok = out->face_rig && mr_read(&r, &out->layered_views, 2) && out->layered_views;
        for (int i=0; i<FF_COUNT && ok; ++i) {
            uint16_t id;
            ok = mr_read(&r, &id, 2) && id<num_sprites && pool[id].w>=2 && pool[id].h>=2;
            if (ok) out->features[i]=pool[id];
        }
    }
    out->head_2x = (flags & 0x200u) != 0;
    if (ok && (flags & 0x100u)) {
        ok = out->face_rig != NULL;
        for (int i = 0; i < 16 && ok; ++i) {
            for (int pose = 0; pose < 2 && ok; ++pose) {
                uint16_t id;
                ok = mr_read(&r, &id, sizeof(id));
                if (!ok || id == 0xffffu) continue;
                ok = id < num_sprites && !(out->layered_views & (1u << i));
                if (ok) out->face_poses[i][pose] = pool[id];
            }
        }
    }
    out->body_2x = (flags & 0x400u) != 0;
    if (ok && (flags & 0x800u)) {
        ok = mr_read(&r, &out->front_hair_views, sizeof(out->front_hair_views));
    }
    if (ok && (flags & 0x1000u)) {
        uint16_t id = 0xffffu;
        float point[4] = {0};
        ok = mr_read(&r, &id, sizeof(id)) && id < num_sprites && mr_read(&r, point, sizeof(point));
        for (int i = 0; i < 4 && ok; ++i)
            ok = isfinite(point[i]) && fabsf(point[i]) <= 480.f;
        if (ok) out->wing = (Segment){pool[id], point[0], point[1], point[2], point[3]};
    }
    if (ok && (flags & 8u)) {
        const size_t n = 16*2*4*4*2;
        if ((size_t)(r.end-r.cur) != n) ok = false;
        else { out->turn_offsets = (const int8_t *)r.cur; r.cur += n; }
    }
    out->perspective_guard = (flags & 16u) != 0;
    if (r.cur != r.end) ok = false;
    free(pool);
    return ok;
}

void demo_free_registered_blob(RegisteredArt *art_obj) {
    if (!art_obj) return;
    if (art_obj->rig2_storage) {
        free(art_obj->rig2_storage);
    } else {
        uint32_t *seen[320];
        size_t n_seen = 0;
        for (int v = 0; v < 16; ++v) {
            RegisteredView *rv = &art_obj->views[v];
            Segment *segs[] = {
                &rv->head, &rv->hair, &rv->body, &rv->skirt, &rv->collar,
                &rv->locks_art[0], &rv->locks_art[1], &rv->locks_art[2],
                &rv->limb[0][0], &rv->limb[0][1], &rv->limb[0][2],
                &rv->limb[0][3], &rv->limb[0][4], &rv->limb[0][5],
                &rv->limb[1][0], &rv->limb[1][1], &rv->limb[1][2],
                &rv->limb[1][3], &rv->limb[1][4], &rv->limb[1][5],
            };
            for (size_t i = 0; i < sizeof(segs) / sizeof(segs[0]); ++i) {
                uint32_t *p = segs[i]->image.pixels;
                if (!p) continue;
                bool dup = false;
                for (size_t j = 0; j < n_seen; ++j)
                    if (seen[j] == p) { dup = true; break; }
                if (!dup && n_seen < sizeof(seen) / sizeof(seen[0])) {
                    seen[n_seen++] = p;
                    free(p);
                }
            }
        }
    }
    memset(art_obj, 0, sizeof(*art_obj));
}

bool demo_load_registered_blob(const void *data, size_t size, RegisteredArt *out) {
    if (!data || size < 16 || !out) return false;
    demo_free_registered_blob(out);
    const uint8_t *bytes = (const uint8_t *)data;
    if (memcmp(bytes, "RIG2", 4) == 0) {
        uint32_t raw_len = 0;
        memcpy(&raw_len, bytes + 4, 4);
        if (raw_len < 96u || raw_len > 16u * 1024u * 1024u) return false;
        uint8_t *raw = art_malloc(raw_len);
        if (!raw) return false;
        bool ok = stage_asset_inflate(bytes + 8, size - 8, raw, raw_len) &&
                  unpack_rig2_payload(raw, raw_len, out);
        if (ok) out->rig2_storage = raw;
        else {
            free(raw);
            memset(out, 0, sizeof(*out));
        }
        return ok;
    }
    if (memcmp(bytes, "RIG1", 4) == 0) {
        MemReader r = {bytes + 4, bytes + size};
        float vals[19];
        if (!mr_read(&r, vals, sizeof(vals))) return false;
        fill_reg_profile_fields(&out->profile, vals);
        if (!validate_reg_profile(&out->profile)) return false;
        out->hair_locks = true;
        bool ok = true;
        for (int v = 0; v < 16 && ok; ++v) {
            RegisteredView *rv = &out->views[v];
            uint8_t covers = 0;
            if (!mr_read(&r, &covers, 1) || covers > 1) { ok = false; break; }
            rv->covers_arms = covers != 0;
            if (!read_rig1_part(&r, &rv->head, false, false) ||
                !read_rig1_part(&r, &rv->hair, true, false) ||
                !read_rig1_part(&r, &rv->body, false, false) ||
                !read_rig1_part(&r, &rv->collar, true, false)) {
                ok = false;
                break;
            }
            for (int side = 0; side < 2 && ok; ++side)
                for (int j = 0; j < PARTS && ok; ++j)
                    if (!read_rig1_part(&r, &rv->limb[side][j], false, j != HAND && j != SHOE))
                        ok = false;
        }
        if (ok && r.cur == r.end) return true;
        demo_free_registered_blob(out);
        return false;
    }
    return false;
}

static float smooth01(float x);
static float wrap_pi(float a);
static float limit(float value, float bound);

static bool build_reg_limb_chain(LimbChain *dst, const Segment *upper, const Segment *lower, bool is_arm) {
    Layer a = upper->image, b = lower->image;
    if (!a.pixels || !b.pixels) return false;
    float L1 = hypotf(upper->dx, upper->dy);
    float L2 = hypotf(lower->dx, lower->dy);
    if (L1 < 1.f || L2 < 1.f) return false;
    float u1x = upper->dx / L1, u1y = upper->dy / L1;
    float n1x = -u1y, n1y = u1x;
    float u2x = lower->dx / L2, u2y = lower->dy / L2;
    float n2x = -u2y, n2y = u2x;

    float s_min = 0.f, s_max = L1 + L2, d_min = -6.f, d_max = 6.f;
    for (int pass = 0; pass < 2; ++pass) {
        Layer im = pass == 0 ? a : b;
        float px = pass == 0 ? upper->x : lower->x;
        float py = pass == 0 ? upper->y : lower->y;
        float ux = pass == 0 ? u1x : u2x, uy = pass == 0 ? u1y : u2y;
        float nx = pass == 0 ? n1x : n2x, ny = pass == 0 ? n1y : n2y;
        float s_off = pass == 0 ? 0.f : L1;
        for (int y = 0; y < im.h; ++y) {
            const uint32_t *row = im.pixels + y * im.w;
            float ay = (float)(im.y + y) - py;
            for (int x = 0; x < im.w; ++x) {
                if ((row[x] >> 24) < 8u) continue;
                float ax = (float)(im.x + x) - px;
                float s = s_off + ax * ux + ay * uy;
                float d = ax * nx + ay * ny;
                if (s < s_min) s_min = s;
                if (s > s_max) s_max = s;
                if (d < d_min) d_min = d;
                if (d > d_max) d_max = d;
            }
        }
    }
    const float x0 = 240.f, y0 = 120.f;
    int ix0 = (int)floorf(x0 - d_max) - 2;
    int ix1 = (int)ceilf(x0 - d_min) + 2;
    int iy0 = (int)floorf(y0 + s_min) - 2;
    int iy1 = (int)ceilf(y0 + s_max) + 2;
    int W = ix1 - ix0, H = iy1 - iy0;
    if (W < 4 || H < 4 || W > 320 || H > 400) return false;

    uint32_t *pix = art_malloc((size_t)W * (size_t)H * sizeof(uint32_t));
    if (!pix) return false;
    for (int y = 0; y < H; ++y) {
        float s = (float)(iy0 + y) - y0;
        float s2 = s - L1;
        for (int x = 0; x < W; ++x) {
            float d = x0 - (float)(ix0 + x);
            float u_a = (upper->x - (float)a.x) + s * u1x + d * n1x;
            float v_a = (upper->y - (float)a.y) + s * u1y + d * n1y;
            float u_b = (lower->x - (float)b.x) + s2 * u2x + d * n2x;
            float v_b = (lower->y - (float)b.y) + s2 * u2y + d * n2y;
            uint32_t pa = sample_layer_bilinear(a, u_a, v_a);
            uint32_t pb = sample_layer_bilinear(b, u_b, v_b);
            uint32_t out = 0;
            if (is_arm || !pa || !pb) {
                out = premul_over(pa, pb);
            } else {
                float w_low = smooth01((s - (L1 - 4.f)) / 8.f);
                uint32_t cols[2] = {pa, pb};
                float wts[2] = {1.f - w_low, w_low};
                out = blend_weighted_argb(cols, wts, 2, true);
            }
            pix[y * W + x] = out;
        }
    }
    *dst = (LimbChain){
        .image = {ix0, iy0, W, H, pix},
        .x0 = x0, .y0 = y0,
        .x1 = x0, .y1 = y0 + L1,
        .x2 = x0, .y2 = y0 + L1 + L2,
        .d_min = d_min - 2.f, .d_max = d_max + 2.f,
        .t_head = fminf(-0.24f, (s_min - 1.5f) / L1),
        .t_tail = fmaxf(2.22f, 1.f + (s_max - L1 + 1.5f) / L2)
    };
    return true;
}

static bool same_seg_geom(const Segment *a, const Segment *b) {
    return a->image.pixels == b->image.pixels &&
           fabsf(a->x - b->x) < 0.05f && fabsf(a->y - b->y) < 0.05f &&
           fabsf(a->dx - b->dx) < 0.05f && fabsf(a->dy - b->dy) < 0.05f;
}

static void compute_span_nominals(float out_nom[16], bool head_slot) {
    const float step = 6.2831853f / 16.f;
    for (int k = 0; k < 16; ++k) {
        const uint32_t *pk = head_slot ? registered->views[k].head.image.pixels
                                       : registered->views[k].body.image.pixels;
        int lo = 0, hi = 0;
        while (lo < 7 && (head_slot ? registered->views[(k - lo - 1 + 16) & 15].head.image.pixels
                                    : registered->views[(k - lo - 1 + 16) & 15].body.image.pixels) == pk)
            ++lo;
        while (hi < 7 && (head_slot ? registered->views[(k + hi + 1) & 15].head.image.pixels
                                    : registered->views[(k + hi + 1) & 15].body.image.pixels) == pk)
            ++hi;
        float center_idx = (float)k + 0.5f * (float)(hi - lo);
        out_nom[k] = wrap_pi(center_idx * step);
    }
}

// RIG2 sheets are immutable. Cache the covered cells once per view,
// including a texel of padding for bilinear sampling and rounding.
enum { LOCK_GRID = 6 };
typedef struct { uint8_t row[LOCK_GRID]; } LockCoverage;
static LockCoverage lock_coverage[16][HAIR_LOCKS+1];

static LockCoverage lock_cells(Layer layer) {
    LockCoverage mask = {0};
    if (!layer.pixels) return mask;
    for (int y=0; y<LOCK_GRID; ++y) {
        int top = y*layer.h/LOCK_GRID - 1;
        int bottom = (y+1)*layer.h/LOCK_GRID + 2;
        for (int x=0; x<LOCK_GRID; ++x) {
            int left = x*layer.w/LOCK_GRID - 1;
            int right = (x+1)*layer.w/LOCK_GRID + 2;
            for (int j=top<0 ? 0 : top; j<bottom && j<layer.h; ++j) {
                for (int i=left<0 ? 0 : left; i<right && i<layer.w; ++i) {
                    if (layer.pixels[j*layer.w+i]) {
                        mask.row[y] |= 1u<<x;
                        break;
                    }
                }
                if (mask.row[y] & (1u<<x)) break;
            }
        }
    }
    return mask;
}

// Coordinates are in untrimmed head UVs. A strip of untouched texels on all
// sides keeps filtering continuous at the edge of the dynamic rectangle.
typedef struct { float x, y, rx, ry; } FaceRegion;
typedef struct { FaceRegion part[3]; } FaceRig;
typedef struct {
    FaceRig view[16];
    Layer window[16];
    uint32_t skin, lash, lip;
    uint32_t *buffer;
    size_t capacity, offset;
    float lid, mouth, round, wide, gaze_x, gaze_y, until_blink, next_look, gx, gy;
    uint32_t sequence;
} Mimic;
static Mimic mimic;

// Only allocated for two canonical RIG2 roles. Each role keeps its own face
// cache so a role switch never has to allocate or inflate data during drawing.
typedef struct {
    RegisteredArt second;
    Mimic faces[2];
} RigPair;
static RigPair *rig_pair;

static bool prepare_mimic(const RegisteredArt *model, Mimic *state) {
    memset(state, 0, sizeof(*state));
    const uint8_t *data = model->face_rig;
    if (!data) return true;
    memcpy(&state->skin, data, 4);
    memcpy(&state->lash, data+4, 4);
    memcpy(&state->lip, data+8, 4);
    _Static_assert(sizeof(FaceRig) == 12*sizeof(float), "Unexpected RIG2 region padding");
    memcpy(state->view, data+12, sizeof(state->view));
    size_t capacity = 0;
    for (int i=0; i<16; ++i) {
        Layer h = model->views[i].head.image;
        int left=h.x+h.w, top=h.y+h.h, right=h.x, bottom=h.y;
        for (int k=0; k<3; ++k) {
            FaceRegion p = state->view[i].part[k];
            if (p.rx==0 && p.ry==0) continue;
            if (!(p.rx>=1 && p.ry>=1 && p.x-p.rx>=h.x-1 && p.x+p.rx<=h.x+h.w &&
                  p.y-p.ry>=h.y-1 && p.y+p.ry<=h.y+h.h && h.w>=2 && h.h>=2)) return false;
            left=fminf(left,floorf(p.x-p.rx)-1);
            float brow = (k<2 && (model->layered_views & (1u<<i))) ? .8f*p.ry : 0;
            top=fminf(top,floorf(p.y-p.ry-brow)-1);
            right=fmaxf(right,ceilf(p.x+p.rx)+2);
            bottom=fmaxf(bottom,ceilf(p.y+p.ry)+2);
        }
        if (left>=right) continue;
        left=fmaxf(h.x,left); top=fmaxf(h.y,top);
        right=fminf(h.x+h.w,right); bottom=fminf(h.y+h.h,bottom);
        state->window[i]=(Layer){left,top,right-left,bottom-top,NULL};
    }
    // At most two adjacent views can participate in a frame.
    for (int i=0; i<16; ++i) {
        Layer a=state->window[i], b=state->window[(i+1)%16];
        size_t size=(size_t)a.w*a.h+(size_t)b.w*b.h;
        if (size>capacity) capacity=size;
    }
    if (!capacity) return false;
    state->capacity=capacity;
    state->buffer=art_malloc(capacity*sizeof(uint32_t));
    state->sequence=0xa8725u;
    state->until_blink=1.75f;
    return state->buffer!=NULL;
}

#ifdef K2D_HOST_PROBE
size_t demo_face_cache_bytes(void) {
    return mimic.capacity * sizeof(uint32_t);
}
#endif

static float face_random(void) {
    mimic.sequence = mimic.sequence*1664525u + 1013904223u;
    return (mimic.sequence>>8)*(1.f/16777216.f);
}

static void step_mimic(float dt) {
    mimic.offset=0;
    mimic.until_blink-=dt;
    if (mimic.until_blink<-.13f) mimic.until_blink=2.1f+2.8f*face_random();
    float t=mimic.until_blink;
    float close=t>0 ? smooth01(1.f-t/.075f) : 1.f-smooth01((-t-.035f)/.095f);
    if (stage.singing && stage.accent>0.f) {
        close=fmaxf(close,stage.accent);
        // Avoid an automatic second blink immediately after a held note.
        if (stage.accent>.8f) mimic.until_blink=fmaxf(mimic.until_blink,1.f);
    }
    mimic.lid=fmaxf(close,smooth01(stage.pat*1.25f));
    mimic.next_look-=dt;
    if (mimic.next_look<=0) {
        mimic.gx=(face_random()-.5f)*1.6f;
        mimic.gy=(face_random()-.5f)*.8f;
        mimic.next_look=.65f+1.7f*face_random();
    }
    touch_time=fmaxf(0,touch_time-dt);
    float follow=fminf(1,dt*14.f);
    if (stage.singing) {
        // The offline envelope is already filtered and aligned. Do not
        // run the live attack/release filter a second time.
        mimic.mouth=stage.aperture;
        mimic.round=stage.round_lips;
        mimic.wide=stage.spread;
        float focus=.75f*fmaxf(stage.aperture,stage.release);
        float gx=touch_time>0?limit(touch_x,1):mimic.gx*(1-focus);
        float gy=touch_time>0?limit(touch_y,1):mimic.gy*(1-focus)-.22f*stage.accent;
        mimic.gaze_x+=(gx-mimic.gaze_x)*follow;
        mimic.gaze_y+=(gy-mimic.gaze_y)*follow;
        return;
    }
    mimic.gaze_x+=((touch_time>0?limit(touch_x,1):mimic.gx)-mimic.gaze_x)*follow;
    mimic.gaze_y+=((touch_time>0?limit(touch_y,1):mimic.gy)-mimic.gaze_y)*follow;
    float target=stage.running?smooth01((stage.vocal-.12f)/.79f):0;
    mimic.mouth+=(target-mimic.mouth)*fminf(1,dt*(target>mimic.mouth?23.f:16.f));
    mimic.round+=(limit(roundness,1)-mimic.round)*follow;
    mimic.wide+=(limit(width_hint,1)-mimic.wide)*follow;
}

// Each cutout is premultiplied BGRA. Sample normalized coordinates so the
// same texture pool can serve different eye sizes and mirrored poses.
static uint32_t feature_tex(int part, float u, float v) {
    Layer img = registered->features[part];
    if (fabsf(u)>1.f || fabsf(v)>1.f) return 0;
    return sample_layer_bilinear(img, (1+u)*.5f*(img.w-1), (1+v)*.5f*(img.h-1));
}

static inline uint32_t feature_over(uint32_t fg, uint32_t bg) {
    unsigned a=fg>>24;
    return fg + lerp8(bg, 0, a+(a>>7));
}

static void draw_feature(Layer patch, FaceRegion p, bool eye, bool mirror) {
    float open=eye ? 1.f-mimic.lid : mimic.mouth;
    float side=mirror ? -1.f : 1.f;
    float line=.20f*(1-open);
    float sy=1.f/fmaxf(.20f,open);
    float rx=1.f/p.rx, ry=1.f/p.ry;
    float iris_x=.265f*mimic.gaze_x*open;
    float iris_y=.18f*mimic.gaze_y*open;
    unsigned lid=(unsigned)(256*smooth01((.38f-open)/.26f));
    unsigned round=(unsigned)(256*smooth01((mimic.round-.20f)*2.3f));
    float width=.78f+.24f*mimic.wide-.18f*mimic.round;
    float top=eye ? 1.80f : 1.f;
    float brow_y=1.32f + .12f*stage.pat + .05f*open - .06f*mimic.gaze_y;
    float smile=stage.singing ? stage.release : 0.f;
    if (stage.singing) brow_y+=.16f*stage.accent+.09f*smile;
    int skin_g = (mimic.skin >> 8) & 255;
    for (int y=fmaxf(patch.y,ceilf(p.y-top*p.ry)); y<=p.y+p.ry && y<patch.y+patch.h; ++y) {
        float v=(y-p.y)*ry;
        for (int x=fmaxf(patch.x,ceilf(p.x-p.rx)); x<=p.x+p.rx && x<patch.x+patch.w; ++x) {
            float u=(x-p.x)*rx;
            uint32_t *dst=&patch.pixels[(y-patch.y)*patch.w+x-patch.x];
            if ((*dst>>24)<192) continue;
            if (eye && v < -1.f) {
                // Suppress brow strokes where the original fringe is darker than skin.
                int g=(*dst>>8)&255;
                if (g < skin_g-44) continue;
                uint32_t brow=feature_tex(FF_BROW,side*u*1.32f,(v+brow_y)*4.f);
                *dst=feature_over(brow,*dst);
                continue;
            }
            float d=u*u+v*v-.77f*u*u*v*v;
            if (d>=1.f) continue;
            uint32_t ink=0;
            if (eye) {
                if (lid<256) {
                    float h=(v-line)*sy;
                    uint32_t white=feature_tex(FF_WHITE,side*u*1.13f,h*1.40f);
                    uint32_t iris=feature_tex(FF_IRIS,(u-iris_x)*1.80f,(v-iris_y-.09f)*1.35f);
                    // Let a little sclera light through at the lower iris.
                    if (v>0.f) iris=lerp8(iris,0,(unsigned)(v*84.f));
                    unsigned mask=white>>24;
                    // Mix inside the eye, then clip the whole result to the sclera.
                    // Scaling only the iris would thicken the alpha at the rim.
                    unsigned coverage=mask+(mask>>7);
                    ink=lerp8(0,iris,coverage) + lerp8(white,0,(iris>>24)+(iris>>31));
                    ink=feature_over(feature_tex(FF_LASH,side*u,(h+.36f)*1.72f),ink);
                }
                if (lid) {
                    uint32_t lash=stage.pat>.15f ? feature_tex(FF_HAPPY,side*u,v*2.4f)
                                                : feature_tex(FF_BLINK,side*u,(v-.21f)*2.95f);
                    ink=lerp8(ink,lash,lid);
                }
            } else {
                float h=(v+.14f*(1-open))*sy;
                if (lid<256) {
                    ink=feature_tex(FF_OPEN,u/width,h*1.25f);
                    if (round) ink=lerp8(ink,feature_tex(FF_ROUND,u*2.12f,h*1.26f),round);
                }
                if (lid) ink=lerp8(ink,feature_tex(FF_SMILE,u*(1.13f-.15f*smile),(v+.15f+.16f*smile*u*u)*3.04f),lid);
            }
            uint32_t color=feature_over(ink,mimic.skin);
            *dst=lerp8(*dst,color,(unsigned)(256*smooth01((1-d)*5.f)));
        }
    }
}

// Pre-registered poses share head UVs. Missing texels outside the trimmed
// pose are transparent, including the space between the lips in profile.
static inline uint32_t pose_texel(Layer pose, int x, int y) {
    unsigned u = x - pose.x, v = y - pose.y;
    return u < (unsigned)pose.w && v < (unsigned)pose.h ? pose.pixels[v*pose.w+u] : 0;
}

static Layer animate_face(int view) {
    Layer patch=mimic.window[view], src=registered->views[view].head.image;
    if (!patch.w || (size_t)patch.w*patch.h > mimic.capacity-mimic.offset)
        return (Layer){0};
    patch.pixels=mimic.buffer+mimic.offset;
    mimic.offset+=patch.w*patch.h;
    for (int y=0; y<patch.h; ++y)
        memcpy(patch.pixels+y*patch.w,src.pixels+(y+patch.y-src.y)*src.w+patch.x-src.x,
               patch.w*sizeof(uint32_t));
    for (int k=0; k<3; ++k) {
        FaceRegion p=mimic.view[view].part[k];
        if (!p.rx) continue;
        if (registered->layered_views & (1u<<view)) {
            bool mirror = false;
            if (k < 2) {
                FaceRegion other = mimic.view[view].part[1-k];
                mirror = p.x > (other.rx > 0 ? other.x : registered->views[view].head.x);
            }
            draw_feature(patch, p, k<2, mirror);
            continue;
        }
        bool eye=k<2;
        const Layer *poses = registered->face_poses[view];
        Layer rest = (!eye || stage.pat > .15f) && poses[1].pixels ? poses[1] : poses[0];
        bool profile = mimic.view[view].part[0].rx > 0 && !mimic.view[view].part[1].rx;
        bool painted = rest.pixels != NULL;
        float open=eye?1.f-mimic.lid:mimic.mouth;
        // Warp the painted features in place. Keep the lid corners anchored
        // and let the painted mouth return to its native shape on open vowels.
        float width=eye?1.f:.74f+.26f*open-.23f*mimic.round;
        float spread = painted ? .08f : .12f;
        float height = eye ? open : sqrtf(fmaxf(open, 0.f)) * (1.f - spread*mimic.wide);
        float closed=1-smooth01((open-.08f)/(eye?.42f:.22f));
        if (painted && !eye) {
            // Keep a sliver of upper teeth visible on quiet syllables.
            closed = 1.f - smooth01((open - .025f)/.15f);
        }
        float squeeze=1.f/fmaxf(height,.16f);
        float gx=eye?.115f*mimic.gaze_x*open:0;
        float gy=eye?.065f*mimic.gaze_y*open:0;
        if (eye && open==1.f && fabsf(gx)*p.rx+fabsf(gy)*p.ry<.01f) continue;
        for (int y=fmaxf(patch.y,ceilf(p.y-p.ry)); y<=p.y+p.ry && y<patch.y+patch.h; ++y) {
            for (int x=fmaxf(patch.x,ceilf(p.x-p.rx)); x<=p.x+p.rx && x<patch.x+patch.w; ++x) {
                float u=(x-p.x)/p.rx, v=(y-p.y)/p.ry;
                float d=u*u+v*v-.77f*u*u*v*v;
                if (d>=1.f) continue;
                uint32_t *out=&patch.pixels[(y-patch.y)*patch.w+x-patch.x];
                if (painted && profile && !eye) {
                    // The profile silhouette moves with the lips, including transparent pixels.
                    uint32_t lip = pose_texel(rest, x, y);
                    float amount = smooth01(1.f-height)*smooth01((1.f-d)*5.f);
                    *out = lerp8(*out, lip, (unsigned)(256*amount));
                    continue;
                }
                if ((*out>>24)<192) continue;
                float arc=eye ? .01f+(.39f-.78f*stage.pat)*(1-u*u)
                              : -.025f-(.82f+.08f*stage.pat)*u*u;
                if (painted) {
                    // Keep the base of the lashes near its painted resting position.
                    if (eye) arc = stage.pat > .15f ? .35f - .16f*(1-u*u) : .38f+.15f*(1-u*u);
                    else arc = -.12f - .24f*u*u;
                }
                float U=u/width,V=(v-arc*(1-height))*squeeze;
                float inner=fabsf(U)<1 && fabsf(V)<1 ? fmaxf(0,1-U*U-V*V+.77f*U*U*V*V) : 0;
                uint32_t color=mimic.skin;
                if (inner>0 && closed<1) {
                    // Fade displacement, not the source texture, near the lashes.
                    float weight=eye?smooth01((inner-.18f)*1.65f):0;
                    float sx=p.x-src.x+(U-gx*weight)*p.rx;
                    float sy=p.y-src.y+(V-gy*weight)*p.ry;
                    uint32_t art=sample_layer_bilinear(src,sx,sy);
                    float opacity=eye?open+(1-open)*smooth01(inner*5):smooth01(inner*6);
                    if ((art>>24)>192) color=lerp8(color,art,(unsigned)(256*opacity));
                }
                if (closed>0 && painted) {
                    uint32_t ink = pose_texel(rest, x, y);
                    if ((ink>>24) > 192) {
                        // Thin painted smiles lose contrast when reduced to a few screen pixels.
                        if (!eye) {
                            float line = smooth01((219.f - ((ink>>8)&255)) / 80.f);
                            ink = lerp8(ink, mimic.lip, (unsigned)(150*line));
                        }
                        color = lerp8(color, ink, (unsigned)(256*closed));
                    }
                } else if (closed>0) {
                    // Taper both ends and scale the stroke with the authored region.
                    float taper=smooth01(((eye?1.f:.79f)-fabsf(u))*2.5f);
                    float radius=(eye?.091f:.057f)*p.ry*taper;
                    float alpha=taper*smooth01(radius+.65f-fabsf(v-arc)*p.ry);
                    uint32_t ink=lerp8(mimic.skin,eye?mimic.lash:mimic.lip,(unsigned)(alpha*256));
                    color=lerp8(color,ink,(unsigned)(256*closed));
                }
                *out=lerp8(*out,color,(unsigned)(256*smooth01((1-d)*5.f)));
            }
        }
    }
    return patch;
}

static bool reg_chains_owned;

static void free_reg_limb_chains(void) {
    if (reg_chains_owned) {
        uint32_t *seen[64];
        size_t n_seen = 0;
        for (int v = 0; v < 16; ++v) {
            for (int side = 0; side < 2; ++side) {
                uint32_t *ptrs[2] = {
                    reg_arm_chains[v][side].image.pixels,
                    reg_leg_chains[v][side].image.pixels,
                };
                for (int k = 0; k < 2; ++k) {
                    uint32_t *p = ptrs[k];
                    if (!p) continue;
                    bool dup = false;
                    for (size_t j = 0; j < n_seen; ++j)
                        if (seen[j] == p) { dup = true; break; }
                    if (!dup && n_seen < sizeof(seen) / sizeof(seen[0])) {
                        seen[n_seen++] = p;
                        free(p);
                    }
                }
            }
        }
        reg_chains_owned = false;
    }
    memset(reg_arm_chains, 0, sizeof(reg_arm_chains));
    memset(reg_leg_chains, 0, sizeof(reg_leg_chains));
}

static LimbChain limb_chain_from_strip(const RegLimbStrip *s) {
    return (LimbChain){
        .image = s->image,
        .x0 = s->x0, .y0 = s->y0,
        .x1 = s->x1, .y1 = s->y1,
        .x2 = s->x2, .y2 = s->y2,
        .d_min = s->d_min, .d_max = s->d_max,
        .t_head = s->t_head, .t_tail = s->t_tail,
    };
}

static void bind_prebaked(void) {
    memcpy(reg_head_nom, registered->head_nom, sizeof(reg_head_nom));
    memcpy(reg_body_nom, registered->body_nom, sizeof(reg_body_nom));
    reg_head_rx = registered->head_env[0];
    reg_head_ry = registered->head_env[1];
    reg_head_cy = registered->head_env[2];
    for (int v = 0; v < 16; ++v) {
        const RegisteredView *rv = &registered->views[v];
        for (int i = 0; i <= HAIR_LOCKS; ++i)
            memcpy(lock_coverage[v][i].row, registered->lock_coverage[v][i], LOCK_GRID);
        for (int side = 0; side < 2; ++side) {
            reg_arm_chains[v][side] = limb_chain_from_strip(&rv->arm_strip[side]);
            reg_leg_chains[v][side] = limb_chain_from_strip(&rv->leg_strip[side]);
        }
    }
}

static bool prepare_registered(void) {
    free_reg_limb_chains();
    free(mimic.buffer);
    if (!prepare_mimic(registered, &mimic)) return false;

    if (registered->prebaked) {
        bind_prebaked();
        return true;
    }

    // Legacy Host RIG1 stream fallback (e.g. knit_dance.py)
    compute_span_nominals(reg_head_nom, true);
    compute_span_nominals(reg_body_nom, false);

    const Segment *h0 = &registered->views[0].head;
    if (h0->image.pixels) {
        float above = fmaxf(24.f, h0->y - (float)h0->image.y);
        reg_head_rx = fmaxf(28.f, fminf(54.f, (float)h0->image.w * 0.50f));
        reg_head_ry = fmaxf(24.f, fminf(46.f, above * 0.52f));
        reg_head_cy = above * 0.48f;
    }

    reg_chains_owned = true;
    for (int v = 0; v < 16; ++v) {
        const RegisteredView *view = &registered->views[v];
        for (int i=0; i<HAIR_LOCKS; ++i)
            lock_coverage[v][i] = lock_cells(view->locks_art[i].image);
        lock_coverage[v][HAIR_LOCKS] = lock_cells(view->hair.image);
        for (int side = 0; side < 2; ++side) {
            const Segment *parts = registered->views[v].limb[side];
            bool reused_arm = false, reused_leg = false;
            for (int pv = 0; pv < v; ++pv) {
                for (int ps = 0; ps < 2; ++ps) {
                    const Segment *prev = registered->views[pv].limb[ps];
                    if (!reused_arm && same_seg_geom(&parts[UPPER], &prev[UPPER]) &&
                        same_seg_geom(&parts[LOWER], &prev[LOWER])) {
                        reg_arm_chains[v][side] = reg_arm_chains[pv][ps];
                        reused_arm = true;
                    }
                    if (!reused_leg && same_seg_geom(&parts[THIGH], &prev[THIGH]) &&
                        same_seg_geom(&parts[SHIN], &prev[SHIN])) {
                        reg_leg_chains[v][side] = reg_leg_chains[pv][ps];
                        reused_leg = true;
                    }
                }
            }
            if (!reused_arm && !build_reg_limb_chain(&reg_arm_chains[v][side], &parts[UPPER], &parts[LOWER], true)) {
                free_reg_limb_chains();
                return false;
            }
            if (!reused_leg && !build_reg_limb_chain(&reg_leg_chains[v][side], &parts[THIGH], &parts[SHIN], false)) {
                free_reg_limb_chains();
                return false;
            }
        }
    }
    return true;
}

bool demo_attach_role(const void *data, size_t size) {
    if (alternate_ready) return false;
    if (primary_rig) {
        if (!primary_rig->prebaked || !data || size < 16 || memcmp(data, "RIG2", 4)) return false;
        RigPair *pair = art_malloc(sizeof(*pair));
        if (!pair) return false;
        memset(pair, 0, sizeof(*pair));
        if (!demo_load_registered_blob(data, size, &pair->second) ||
            !pair->second.prebaked || !prepare_mimic(&pair->second, &pair->faces[1])) {
            demo_free_registered_blob(&pair->second);
            free(pair);
            return false;
        }
        pair->faces[0] = mimic;
        rig_pair = pair;
        alternate_ready = true;
        return true;
    }
    if (!native_ready || registered) return false;
    if (!demo_load_registered_blob(data, size, &owned_reg_art)) return false;
    registered = &owned_reg_art;
    art = &registered->profile;
    alternate_ready = prepare_registered();
    registered = NULL;
    art = &stage_default_profile;
    if (!alternate_ready) {
        free_reg_limb_chains();
        demo_free_registered_blob(&owned_reg_art);
    }
    return alternate_ready;
}

bool demo_select_role(bool alternate) {
    if ((!native_ready && !primary_rig) || (alternate && !alternate_ready)) return false;
    const RegisteredArt *target = alternate
        ? (rig_pair ? &rig_pair->second : &owned_reg_art) : primary_rig;
    if (registered == target) return true;
    registered = target;
    art = registered ? &registered->profile : &stage_default_profile;
    if (rig_pair) {
        rig_pair->faces[!alternate] = mimic;
        mimic = rig_pair->faces[alternate];
        bind_prebaked();
    }
    demo_reset_motion();
    return true;
}

static void reset_roles(void) {
    demo_camera(1.f, 240.f);
    if (rig_pair) {
        // The active mimic buffer aliases one of these two slots.
        free(rig_pair->faces[0].buffer);
        free(rig_pair->faces[1].buffer);
        demo_free_registered_blob(&rig_pair->second);
        free(rig_pair);
        rig_pair = NULL;
    } else {
        free(mimic.buffer);
    }
    memset(&mimic, 0, sizeof(mimic));
    free_reg_limb_chains();
    demo_free_registered_blob(&owned_reg_art);
    native_ready = alternate_ready = false;
    primary_rig = registered = NULL;
    art = &stage_default_profile;
}

static bool init_registered(const RegisteredArt *views, const uint8_t *motion, size_t bytes) {
    if (!views || !motion || !init_motion(motion,bytes)) return false;
    registered = views;
    art = &views->profile;
    if (!start_renderer(prepare_registered())) return false;
    primary_rig = views;
    return true;
}

bool demo_init_registered(const RegisteredArt *views, const uint8_t *motion, size_t bytes) {
    reset_roles();
    return init_registered(views, motion, bytes);
}

bool demo_init(const void *data,size_t size,const uint8_t *motion,size_t bytes) {
    reset_roles();
    if (data && size >= 16 &&
        (memcmp(data, "RIG2", 4) == 0 || memcmp(data, "RIG1", 4) == 0)) {
        if (!demo_load_registered_blob(data, size, &owned_reg_art)) return false;
        return init_registered(&owned_reg_art, motion, bytes);
    }
    if (!init_motion(motion,bytes)) return false;
    em_scene_bundle_t *bundle=NULL;
    if (em_scene_bundle_open(data,size,&bundle)!=ESP_OK) return false;
    em_canvas_t *canvas=em_canvas_create(480,480);
    screen=art_malloc(480*480*sizeof(*screen));
    white=art_malloc(480*480*sizeof(*white));
    bool ok=canvas && screen && white && prepare(bundle,canvas);
    free(screen);
    screen=NULL;
    free(white);
    white=NULL;
    if (canvas) em_canvas_destroy(canvas);
    em_scene_bundle_close(bundle);
    native_ready = start_renderer(ok);
    return native_ready;
}

static float limit(float value,float bound) {
    return fmaxf(-bound,fminf(bound,value));
}

static float camera_zoom = 1.f, camera_y = 246.f;

bool demo_camera(float zoom, float focus_y) {
    if (!(zoom >= .5f && zoom <= 3.f && focus_y >= 0.f && focus_y <= 480.f)) return false;
    camera_zoom = zoom;
    camera_y = 240.f + (246.f-focus_y)*zoom;
    return true;
}

static float perspective(Vec p) { return camera_zoom*0.89f*650/(650+p.z); }
static Vec project(Vec p) {
    float scale=perspective(p);
    return (Vec){240+p.x*scale,camera_y-p.y*scale,p.z};
}

static Layer face;
// Triangles are consumed after both views have been emitted. Preserve
// each view's UV patch through the entire scanline pass.
static Layer view_faces[2];
static unsigned face_count;
// Bit 7 with the head bit selects a face patch. Alone it selects the
// palm material. Both are mutually exclusive with joint clip IDs.
enum { SPECIAL_MATERIAL = 0x80, REG_FACE_B = 0x40, HAND_MATERIAL = SPECIAL_MATERIAL };
static void update_face(float dt) {
    touch_time=fmaxf(0,touch_time-dt);
    float gx=touch_time>0?touch_x:.65f*sinf(stage.time*1.37f);
    float gy=touch_time>0?touch_y:.38f*sinf(stage.time*.89f);
    look_x+=(gx-look_x)*fminf(1,dt*11);
    look_y+=(gy-look_y)*fminf(1,dt*11);
    float blink_time=fabsf(remainderf(stage.time-1.8f,3.37f));
    float closed=fmaxf(0,1-blink_time/.115f);
    bool vrma_smile = idle_clip_count > 0 && stage.idle > 0.5f &&
                      (stage.idle_cur == 1 || stage.idle_cur == 4 || stage.idle_cur == 5);
    float joy=fmaxf(stage.pat, vrma_smile ? 0.85f : (stage.running?.35f*stage.light:0));
    int vowel=roundness>width_hint+.1f?(stage.vocal>.55f?4:2):
              (stage.vocal>.65f?0:stage.vocal>.34f?3:1);
    float speak=stage.running?fminf(1,fmaxf(0,(stage.vocal-.07f)*6)):0;
    // Reuse the gaze patch between eye updates. Lips keep the full frame rate.
    static float next_eye;
    static int last_mode=-1;
    int mode=(stage.pat>.12f || (vrma_smile && stage.idle_cur==5))?3:closed>.55f?2:closed>.10f?1:0;
    if (last_mode!=mode || stage.time>=next_eye) {
        next_eye=stage.time+.08f;
        last_mode=mode;
        Layer base=mode==3?smile:mode==2?blink[0]:mode==1?half_lid:neutral;
        memcpy(face_buffer.pixels,base.pixels,neutral.w*neutral.h*4);
        if (!mode) {
            unsigned wx=fabsf(look_x)*256, wy=fabsf(look_y)*256;
            const uint32_t *horizontal=gaze[look_x>0].pixels;
            const uint32_t *vertical=gaze[2+(look_y>0)].pixels;
            for (int eye=0;eye<2;++eye) {
                int x0=art->eye_x[eye]-neutral.x-18, y0=art->eye_y-neutral.y-20;
                for (int y=y0;y<=y0+34;++y) for (int x=x0;x<=x0+36;++x) {
                    if ((unsigned)y>=(unsigned)neutral.h || (unsigned)x>=(unsigned)neutral.w) continue;
                    int k=y*neutral.w+x;
                    uint32_t c=neutral.pixels[k];
                    if (horizontal[k]!=c || vertical[k]!=c)
                        face_buffer.pixels[k]=lerp8(lerp8(c,horizontal[k],wx),vertical[k],wy);
                }
            }
        }
    }
    int x0=art->mouth_x-neutral.x-12, y0=art->mouth_y-neutral.y-8;
    for (int y=y0;y<=y0+16;++y) for (int x=x0;x<=x0+24;++x) {
        if ((unsigned)y>=(unsigned)neutral.h || (unsigned)x>=(unsigned)neutral.w) continue;
        int k=y*neutral.w+x;
        uint32_t c=lerp8(neutral.pixels[k],smile.pixels[k],joy*256);
        face_buffer.pixels[k]=lerp8(c,vowels[vowel].pixels[k],speak*256);
    }
    face=face_buffer;
}

// Queue in painter order, then finish each scanline before reusing its Z buffer.
// At most six body/head layers and 16 commands per side including caps.
typedef struct {
    Layer layer, face_patch;
    Vec center;
    int x0,x1,y0,y1;
    float ax,ay,du,dv,uy,vy,dzdx,dzdy;
    bool hair,rear,skirt,head,locks;
    float pin_x,pin_y,hold;
    float radius2;
    uint32_t fill;
} Draw;
static Draw draws[96];
static bool overflow;
static unsigned used;

typedef struct {
    float x, y, z, u, v;
} MeshVert;

typedef struct {
    Layer layer;
    int16_t x0, x1, y0, y1;
    float vx0, vy0, vx1, vy1;
    float dx02, dx01, dx12;
    float u0, du_dx, du_dy;
    float v0, dv_dx, dv_dy;
    float z0, dz_dx, dz_dy;
    uint8_t flags; // bit0=head, bit1=skirt, bit7=registered face (bit6=second patch)
} DrawTri;
enum { MAX_TRIS = 1536, MAX_ORDER = 1800, MAX_XFADE = 16 };
static DrawTri *tris;
static unsigned tri_used;

// Registered limbs share one joint descriptor per pair of triangles.
// High flag bits hold a one-based index. Native mesh flags use bits 0..2.
typedef struct {
    float x, y, dx, dy, radius;
} JointClip;
static JointClip joints[8];
static unsigned joint_count;
static uint16_t *draw_order;
static unsigned order_used;

// Per-band entries point into draw_order, preserving the original blend boundaries.
// A dense band, or a failed optional allocation, uses the full command stream.
enum { BAND_ROWS = 8, BAND_COUNT = 480 / BAND_ROWS, BAND_CAPACITY = 2600 };
typedef struct {
    uint16_t count, start;
    int16_t left, right;
} DrawBand;
typedef struct {
    DrawBand rows[BAND_COUNT];
    uint16_t index[BAND_CAPACITY];
} BandTable;
static BandTable *bands;

static void index_bands(bool fill) {
    for (unsigned i = 0; i < order_used; ++i) {
        uint16_t token = draw_order[i];
        int top, bottom, left, right;
        if (token & 0x8000u) {
            const DrawTri *tri = &tris[token & 0x7fffu];
            left = tri->x0; right = tri->x1;
            top = tri->y0; bottom = tri->y1;
        } else {
            left = draws[token].x0; right = draws[token].x1;
            top = draws[token].y0; bottom = draws[token].y1;
        }
        if (top < 0) top = 0;
        if (bottom > 480) bottom = 480;
        for (int b = top / BAND_ROWS; b * BAND_ROWS < bottom; ++b) {
            DrawBand *band = &bands->rows[b];
            if (!fill) {
                if (left < band->left) band->left = left;
                if (right > band->right) band->right = right;
                ++band->count;
            } else if (band->count != UINT16_MAX) {
                bands->index[band->start + band->count++] = i;
            }
        }
    }
}

static void prepare_bands(void) {
    if (!bands) return;
    for (int b = 0; b < BAND_COUNT; ++b) {
        bands->rows[b] = (DrawBand){ .left = 480 };
    }
    // Dense hair borrows unused index space from empty background bands.
    // Count first, then fill in painter order, preserving blend boundaries.
    index_bands(false);
    unsigned used_indices = 0;
    for (int b = 0; b < BAND_COUNT; ++b) {
        DrawBand *band = &bands->rows[b];
        if (used_indices + band->count > BAND_CAPACITY) {
            band->count = UINT16_MAX; // full command stream for this band
            continue;
        }
        band->start = used_indices;
        used_indices += band->count;
        band->count = 0;
    }
    index_bands(true);
}

static bool alloc_tri_buffers(void) {
    if (!tris) tris = art_malloc((size_t)MAX_TRIS * sizeof(DrawTri));
    if (!draw_order) draw_order = art_malloc((size_t)MAX_ORDER * sizeof(uint16_t));
    if (!bands) bands = art_malloc(sizeof(*bands));
    return tris && draw_order;
}

typedef struct {
    uint16_t start_a, end_a;
    uint16_t start_b, end_b;
    int16_t x0, x1, y0, y1;
    uint16_t w256; // 1..255 blend weight of Group B
} XFadeSpan;
static XFadeSpan xfades[MAX_XFADE];
static unsigned xfade_used;

static void record_xfade(unsigned sa, unsigned ea, unsigned sb, unsigned eb, float w) {
    int w256 = (int)lroundf(w * 256.f);
    if (w256 <= 0 || w256 >= 256 || sa >= ea || sb >= eb || xfade_used >= MAX_XFADE) return;
    int bx0 = 480, bx1 = 0, by0 = 480, by1 = 0;
    for (unsigned i = sa; i < eb; ++i) {
        if (i >= ea && i < sb) continue;
        uint16_t tok = draw_order[i];
        int cx0, cx1, cy0, cy1;
        if (tok & 0x8000u) {
            const DrawTri *t = &tris[tok & 0x7FFFu];
            cx0 = t->x0; cx1 = t->x1; cy0 = t->y0; cy1 = t->y1;
        } else {
            const Draw *d = &draws[tok];
            cx0 = d->x0; cx1 = d->x1; cy0 = d->y0; cy1 = d->y1;
        }
        if (cx0 < bx0) bx0 = cx0;
        if (cx1 > bx1) bx1 = cx1;
        if (cy0 < by0) by0 = cy0;
        if (cy1 > by1) by1 = cy1;
    }
    if (bx0 < 0) bx0 = 0;
    if (bx1 > 480) bx1 = 480;
    if (by0 < 0) by0 = 0;
    if (by1 > 480) by1 = 480;
    if (bx0 >= bx1 || by0 >= by1) return;
    xfades[xfade_used++] = (XFadeSpan){
        .start_a = (uint16_t)sa, .end_a = (uint16_t)ea,
        .start_b = (uint16_t)sb, .end_b = (uint16_t)eb,
        .x0 = (int16_t)bx0, .x1 = (int16_t)bx1,
        .y0 = (int16_t)by0, .y1 = (int16_t)by1,
        .w256 = (uint16_t)w256
    };
}

static inline uint16_t blend565(uint16_t a, uint16_t b, unsigned w) {
    if (a == b) return a;
    unsigned inv = 256u - w;
    unsigned r  = (((a >> 11) & 31u) * inv + ((b >> 11) & 31u) * w + 128u) >> 8;
    unsigned g  = (((a >> 5)  & 63u) * inv + ((b >> 5)  & 63u) * w + 128u) >> 8;
    unsigned bl = ((a         & 31u) * inv + (b         & 31u) * w + 128u) >> 8;
    return (uint16_t)((r << 11) | (g << 5) | bl);
}

static void emit_tri(Layer layer, MeshVert a, MeshVert b, MeshVert c, uint8_t flags) {
    if (!layer.pixels) return;
    float area = (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
    if (flags & 4u) {
        if (area <= 0.05f) return;
    } else if (fabsf(area) < 0.05f) {
        return;
    }
    float inv_a = 1.0f / area;

    // Plane equations: f(x, y) = f0 + df_dx * x + df_dy * y
    float du_dx = ((b.u - a.u) * (c.y - a.y) - (c.u - a.u) * (b.y - a.y)) * inv_a;
    float du_dy = ((c.u - a.u) * (b.x - a.x) - (b.u - a.u) * (c.x - a.x)) * inv_a;
    float u0    = a.u - du_dx * a.x - du_dy * a.y;

    float dv_dx = ((b.v - a.v) * (c.y - a.y) - (c.v - a.v) * (b.y - a.y)) * inv_a;
    float dv_dy = ((c.v - a.v) * (b.x - a.x) - (b.v - a.v) * (c.x - a.x)) * inv_a;
    float v0    = a.v - dv_dx * a.x - dv_dy * a.y;

    float dz_dx = ((b.z - a.z) * (c.y - a.y) - (c.z - a.z) * (b.y - a.y)) * inv_a;
    float dz_dy = ((c.z - a.z) * (b.x - a.x) - (b.z - a.z) * (c.x - a.x)) * inv_a;
    float z0    = a.z - dz_dx * a.x - dz_dy * a.y;

    // Sort vertices by screen Y: a.y <= b.y <= c.y
    if (b.y < a.y) { MeshVert t = a; a = b; b = t; }
    if (c.y < b.y) { MeshVert t = b; b = c; c = t; }
    if (b.y < a.y) { MeshVert t = a; a = b; b = t; }

    int y0 = (int)ceilf(a.y - 0.5f);
    int y1 = (int)ceilf(c.y - 0.5f);
    if (y0 < 0) y0 = 0;
    if (y1 > 480) y1 = 480;
    if (y0 >= y1) return;

    float min_x = fminf(a.x, fminf(b.x, c.x));
    float max_x = fmaxf(a.x, fmaxf(b.x, c.x));
    int x0 = (int)floorf(min_x);
    int x1 = (int)ceilf(max_x) + 1;
    if (x0 < 0) x0 = 0;
    if (x1 > 480) x1 = 480;
    if (x0 >= x1) return;

    float dy02 = c.y - a.y;
    if (dy02 < 1e-4f) return;
    float dy01 = b.y - a.y;
    float dy12 = c.y - b.y;

    if (tri_used >= MAX_TRIS || order_used >= MAX_ORDER) { overflow = true; return; }
    draw_order[order_used++] = (uint16_t)(0x8000u | tri_used);
    tris[tri_used++] = (DrawTri){
        .layer = layer,
        .x0 = (int16_t)x0, .x1 = (int16_t)x1, .y0 = (int16_t)y0, .y1 = (int16_t)y1,
        .vx0 = a.x, .vy0 = a.y, .vx1 = b.x, .vy1 = b.y,
        .dx02 = (c.x - a.x) / dy02,
        .dx01 = dy01 > 1e-4f ? (b.x - a.x) / dy01 : 0.f,
        .dx12 = dy12 > 1e-4f ? (c.x - b.x) / dy12 : 0.f,
        .u0 = u0, .du_dx = du_dx, .du_dy = du_dy,
        .v0 = v0, .dv_dx = dv_dx, .dv_dy = dv_dy,
        .z0 = z0, .dz_dx = dz_dx, .dz_dy = dz_dy,
        .flags = flags
    };
}

static inline __attribute__((always_inline)) void draw_tri_pixels(
    const DrawTri *t, int y, int16_t *depth, uint16_t *dst, uint8_t flags) {
    float py = (float)y + 0.5f;
    float xa = t->vx0 + (py - t->vy0) * t->dx02;
    float xb = (py < t->vy1)
        ? (t->vx0 + (py - t->vy0) * t->dx01)
        : (t->vx1 + (py - t->vy1) * t->dx12);
    if (xa > xb) { float tmp = xa; xa = xb; xb = tmp; }
    int ix0 = (int)ceilf(xa - 0.5f);
    int ix1 = (int)ceilf(xb - 0.5f);
    if (ix0 < 0) ix0 = 0;
    if (ix1 > 480) ix1 = 480;
    if (ix0 >= ix1) return;

    const Layer layer = t->layer;
    bool special = (flags & SPECIAL_MATERIAL) != 0;
    const Layer patch = special && (flags & 1u) ? view_faces[(flags & REG_FACE_B)!=0] : face;
    const JointClip *joint = !special && (flags >> 3) ? &joints[(flags >> 3)-1] : NULL;
    const bool is_head  = (flags & 1u) != 0;
    const bool is_skirt = (flags & 2u) != 0;
    float px = (float)ix0 + 0.5f;
    float u = t->u0 + t->du_dx * px + t->du_dy * py;
    float v = t->v0 + t->dv_dx * px + t->dv_dy * py;
    float z = t->z0 + t->dz_dx * px + t->dz_dy * py;
    const float du = t->du_dx, dv = t->dv_dx, dz = t->dz_dx;

    for (int x = ix0; x < ix1; ++x, u += du, v += dv, z += dz) {
        float z_eff = z;
        if (joint) {
            // Only the overhang beyond an elbow or knee is rounded.
            float rx = u-joint->x, ry = v-joint->y;
            if (rx*joint->dx + ry*joint->dy > 0 &&
                rx*rx + ry*ry > joint->radius*joint->radius) continue;
        }
        if (is_skirt) {
            float art_y = v + layer.y;
            if (art_y > 240.f) z_eff -= fminf(32.f, (art_y - 240.f) * 0.7f);
        }
        int16_t z16 = (int16_t)(z_eff * 16.f);
        if (z16 >= depth[x]) continue;
        if (u < 0.f || u >= (float)layer.w || v < 0.f || v >= (float)layer.h) continue;

        int ix = (int)u, iy = (int)v;
        uint32_t color = 0;
        bool sampled = false;
        if (is_head && patch.pixels) {
            unsigned fx = (unsigned)(ix + layer.x - patch.x);
            unsigned fy = (unsigned)(iy + layer.y - patch.y);
            if (fx < (unsigned)patch.w && fy < (unsigned)patch.h) {
                const uint32_t *ft = patch.pixels + fy * patch.w + fx;
                color = ft[0];
                if (fx + 1 < (unsigned)patch.w && fy + 1 < (unsigned)patch.h) {
                    const uint32_t *fn = ft + patch.w;
                    unsigned tx = (unsigned)((u - ix) * 256.f);
                    unsigned ty = (unsigned)((v - iy) * 256.f);
                    color = lerp8(lerp8(color, ft[1], tx), lerp8(fn[0], fn[1], tx), ty);
                }
                sampled = true;
            }
        }
        if (!sampled) {
            const uint32_t *texel = layer.pixels + iy * layer.w + ix;
            color = texel[0];
            if (ix + 1 < layer.w && iy + 1 < layer.h) {
                const uint32_t *next = texel + layer.w;
                if (!(color | texel[1] | next[0] | next[1])) continue;
                unsigned tx = (unsigned)((u - ix) * 256.f);
                unsigned ty = (unsigned)((v - iy) * 256.f);
                color = tri_bilinear(texel, next, tx, ty);
            }
        }
        if (!color) continue;
        if (flags == HAND_MATERIAL) {
            unsigned alpha = color >> 24;
            uint32_t skin = registered && registered->face_rig ? mimic.skin : art->skin;
            // Preserve premultiplication and the painted outline.
            unsigned strength = ((color >> 16) & 255u) / 3u;
            color = lerp8(color,lerp8(0,skin,alpha+(alpha>>7)),strength);
        }
        if ((color >> 24) > 200) depth[x] = z16;
        if ((color >> 24) == 255)
            dst[x] = ((color >> 8) & 0xf800) | ((color >> 5) & 0x07e0) | ((color >> 3) & 31);
        else
            dst[x] = composite(color, dst[x]);
    }
}

// Plain hair/limb triangles need none of the per-pixel special cases.
static void draw_tri_row(const DrawTri *t, int y, int16_t *depth, uint16_t *dst) {
    if (!t->flags) draw_tri_pixels(t, y, depth, dst, 0);
    else draw_tri_pixels(t, y, depth, dst, t->flags);
}

// Inverse affine mapping in the segment's projected frame. Interpolate
// camera depth along the segment and compare per covered texel.
static void paint_ex(Layer layer, Layer face_patch, Vec anchor, float ax, float ay, float angle,
                     float sx, float sy, float dzdx, float dzdy, bool hair) {
    Vec center=project(anchor);
    float c=cosf(angle),s=sinf(angle);
    float u=layer.x+layer.w*.5f-ax,v=layer.y+layer.h*.5f-ay;
    float cx=center.x+c*sx*u-s*sy*v,cy=center.y+s*sx*u+c*sy*v;
    float rx=(fabsf(c*sx)*layer.w+fabsf(s*sy)*layer.h)*.5f+1;
    float ry=(fabsf(s*sx)*layer.w+fabsf(c*sy)*layer.h)*.5f+1;
    if (layer.y>=215 && layer.y<240 && layer.w>80) { rx+=10; ry+=5; }
    if (hair) {
        float margin=70*fmaxf(fabsf(sway[0]),fabsf(sway[1]));
        rx+=fabsf(c*sx)*margin;
        ry+=fabsf(s*sx)*margin;
    }
    int x0=fmaxf(0,cx-rx),x1=fminf(480,cx+rx+1);
    int y0=fmaxf(0,cy-ry),y1=fminf(480,cy+ry+1);
    float du=c/sx,dv=-s/sy;
    bool rear=false;
    if (hair) {
        for (int i=5;i<=11;++i) if (heads[i].pixels==layer.pixels) rear=true;
    }
    if (used>=sizeof(draws)/sizeof(draws[0]) || order_used>=MAX_ORDER) { overflow=true; return; }
    draw_order[order_used++]=(uint16_t)used;
    draws[used++]=(Draw){
        .layer=layer,.face_patch=face_patch,.center={center.x,center.y,anchor.z},
        .x0=x0,.x1=x1,.y0=y0,.y1=y1,.ax=ax,.ay=ay,
        .du=du,.dv=dv,.uy=s/sx,.vy=c/sy,.dzdx=dzdx,.dzdy=dzdy,
        .head=ay==183 && ax==239,.hair=hair,.rear=rear,.skirt=!hair && layer.y>=215 && layer.y<240 && layer.w>80
    };
}

static void paint(Layer layer,Vec anchor,float ax,float ay,float angle,
                  float sx,float sy,float dzdx,float dzdy,bool hair) {
    paint_ex(layer, (Layer){0}, anchor, ax, ay, angle, sx, sy, dzdx, dzdy, hair);
}

// Head-local inverse warp, keyed to the two views currently being composited.
// 25 columns x 23 rows; offsets in quarter-pixel units at 8-pixel spacing.
static const int8_t *active_field;
static int field_a, field_b;
static float field_mix, field_gain;

static void select_head_field(int a, int b, float blend) {
    active_field = NULL;
    int view = a > 8 ? 16 - a : a;
    if (!correct_head || a == b || view < 1 || view > 3 || blend <= .002f) return;
    field_a = a;
    field_b = b;
    field_mix = blend;
    active_field = head_field[(a > 8 ? 3 : 0) + view - 1];
}

static inline void head_offset(float x, float y, float weight, float *u, float *v) {
    float gx = (x - 143.f) * .125f, gy = (y - 15.f) * .125f;
    *u = *v = 0;
    if (gx < 0 || gy < 0 || gx >= 24 || gy >= 22) return;
    int col = (int)gx, row = (int)gy;
    const int8_t *p = active_field + (row*25+col)*2;
    float fx = gx-col, fy = gy-row;
    float a = p[0]+fx*(p[2]-p[0]), b = p[50]+fx*(p[52]-p[50]);
    float c = p[1]+fx*(p[3]-p[1]), d = p[51]+fx*(p[53]-p[51]);
    *u = (a+fy*(b-a))*weight;
    *v = (c+fy*(d-c))*weight;
}

// Compile the ordinary path without a per-pixel warp test or extra float state.
// Three separately damped locks. Blend the seams in UV space so they
// never leave a hole in the shared painting.
static float smooth01(float x);
typedef struct { float offset, speed; } LockGuide;
static LockGuide guides[3];
static void step_locks(float turn, float tilt, float dt, bool reset) {
    if (reset) {
        memset(guides, 0, sizeof(guides));
        return;
    }
    if (dt <= 0) return;
    dt = fminf(dt, .05f);
    for (int i=0; i<3; ++i) {
        LockGuide *g = &guides[i];
        float k = i==1 ? 95.f : (i==0 ? 48.f : 58.f);
        float gain = i==1 ? .45f : 1.f;
        float goal = gain * limit(-turn/dt*1.7f + tilt*10.f, 8.f);
        g->speed += (k*(goal-g->offset)-1.5f*sqrtf(k)*g->speed)*dt;
        g->offset = limit(g->offset+dt*g->speed, 9.f);
    }
}

static inline __attribute__((always_inline)) void draw_row_impl(
        const Draw *cmd, int y, int16_t *depth, uint16_t *dst, float warp) {
    const Vec center=cmd->center;
    const int x0=cmd->x0,x1=cmd->x1;
    if (cmd->fill) {
        float dy=y-center.y;
        int16_t z=(center.z+3.5f)*16;
        for (int x=x0;x<x1;++x) {
            float dx=x-center.x;
            if (z>=depth[x] || dx*dx+dy*dy>cmd->radius2) continue;
            dst[x]=composite(cmd->fill,dst[x]);
            depth[x]=z;
        }
        return;
    }
    const Layer layer=cmd->layer;
    const Layer fp=cmd->face_patch;
    const float du=cmd->du,dv=cmd->dv,ax=cmd->ax,ay=cmd->ay;
    const bool hair=cmd->hair;
    float a=ax-layer.x+du*(x0-center.x)+cmd->uy*(y-center.y);
    float b=ay-layer.y+dv*(x0-center.x)+cmd->vy*(y-center.y);
    float ox=0, oy=0, step_x=0, step_y=0;
    for (int x=x0;x<x1;++x,a+=du,b+=dv) {
        if (warp==0 && (b<0 || b>=layer.h) && !cmd->hold) continue;
        float u=a, v=b;
        if (warp != 0) {
            if (((x-x0)&7)==0) {
                float next_x, next_y;
                head_offset(a+layer.x,b+layer.y,warp,&ox,&oy);
                head_offset(a+layer.x+8*du,b+layer.y+8*dv,warp,&next_x,&next_y);
                step_x = (next_x-ox)*.125f;
                step_y = (next_y-oy)*.125f;
            }
            u+=ox; v+=oy;
            ox+=step_x; oy+=step_y;
        }
        if (cmd->hold>0) {
            // Inverse skinning: collar-side samples follow the torso. The
            // weight falls smoothly to zero before the sleeve cuff.
            float rx=x-center.x, ry=y-center.y;
            float w=fmaxf(0,1-(rx*rx+ry*ry)/(art->sleeve_blend*art->sleeve_blend));
            w=w*w*cmd->hold;
            u+=w*(ax-layer.x+cmd->pin_x*rx+cmd->pin_y*ry-a);
            v+=w*(ay-layer.y-cmd->pin_y*rx+cmd->pin_x*ry-b);
        }
        float lock_depth = 0;
        if (cmd->locks && v+layer.y > ay) {
            float t = smooth01((v+layer.y-ay)/fmaxf(1,layer.y+layer.h-ay));
            float fraction = u/layer.w;
            float left = 1-smooth01((fraction-.29f+.05f*t)/.09f);
            float right = smooth01((fraction-.62f-.05f*t)/.09f);
            float core = 1-left-right;
            u -= t*(left*guides[0].offset + core*guides[1].offset + right*guides[2].offset);
            if (cmd->rear) lock_depth = t*(2.f*(left+right)-14.f*core);
        }
        float art_y=v+layer.y;
        if (hair && art_y>164) {
            float t=(art_y-164)/140;
            u-=sway[a+layer.x>239]*t*t*58;
        }
        if (cmd->skirt && art_y>236) {
            float t=(art_y-236)*.015f;
            u-=stage.skirt*t*t;
        }
        if (u<0 || u>=layer.w || v<0 || v>=layer.h) continue;
        int ix=(int)u,iy=(int)v;
        const uint32_t *texel=layer.pixels+iy*layer.w+ix;
        uint32_t color=texel[0];
        bool sampled = false;
        if (cmd->head && fp.pixels) {
            unsigned fx=ix+layer.x-fp.x, fy=iy+layer.y-fp.y;
            if (fx<(unsigned)fp.w && fy<(unsigned)fp.h) {
                color=fp.pixels[fy*fp.w+fx];
                if (fx+1<(unsigned)fp.w && fy+1<(unsigned)fp.h) {
                    const uint32_t *ft=fp.pixels+fy*fp.w+fx;
                    const uint32_t *fn=ft+fp.w;
                    unsigned tx=(unsigned)((u-ix)*256);
                    unsigned ty=(unsigned)((v-iy)*256);
                    color=lerp8(lerp8(color,ft[1],tx),lerp8(fn[0],fn[1],tx),ty);
                }
                sampled = true;
            }
        }
        if (!sampled && (registered || layer.w<=85 || cmd->head) && ix+1<layer.w && iy+1<layer.h) {
            if (!(color|texel[1]|texel[layer.w]|texel[layer.w+1])) continue;
            unsigned tx=(unsigned)((u-ix)*256);
            unsigned ty=(unsigned)((v-iy)*256);
            const uint32_t *next=texel+layer.w;
            color=lerp8(lerp8(color,texel[1],tx),lerp8(next[0],next[1],tx),ty);
        }
        if (!color) continue;
        float z=center.z+lock_depth+(u+layer.x-ax)*cmd->dzdx+(art_y-ay)*cmd->dzdy;
        if (hair && !cmd->rear && art_y>166) {
            float side=fabsf(u+layer.x-239);
            float t=fminf(1,fmaxf(0,(art_y-192+side*.32f)/32));
            z+=100*t*t*(3-2*t);
        }
        // Keep the skirt surface in front of the upper thigh anchors.
        if (cmd->skirt && art_y>240)
            z-=fminf(32,(art_y-240)*.7f);
        if (z*16>=depth[x]) continue;
        if ((color>>24)>200) depth[x]=(int16_t)(z*16);
        if ((color>>24)==255)
            dst[x]=((color>>8)&0xf800)|((color>>5)&0x07e0)|((color>>3)&31);
        else
            dst[x]=composite(color,dst[x]);
    }
}

static void draw_row(const Draw *cmd, int y, int16_t *depth, uint16_t *dst) {
    if (active_field && cmd->head && field_gain > 0.f) {
        if (cmd->layer.pixels == heads[field_a].pixels || cmd->layer.pixels == heads[field_b].pixels) {
            float factor = cmd->layer.pixels == heads[field_a].pixels ? -field_mix : 1.f-field_mix;
            draw_row_impl(cmd,y,depth,dst,.25f*factor*field_gain);
            return;
        }
    }
    draw_row_impl(cmd,y,depth,dst,0.f);
}

static uint16_t xf_dst_buf[2][480];
static int16_t  xf_dep_buf[2][480];
static int16_t  xf_orig_dep[2][480];

static inline void exec_token_row(uint16_t tok, int y, int16_t *depth, uint16_t *dst) {
    if (tok & 0x8000u) {
        const DrawTri *t = &tris[tok & 0x7FFFu];
        if (y >= t->y0 && y < t->y1) draw_tri_row(t, y, depth, dst);
    } else {
        const Draw *cmd = &draws[tok];
        if (y >= cmd->y0 && y < cmd->y1) draw_row(cmd, y, depth, dst);
    }
}

static void render_rows(int parity) {
    int16_t depth[480];
    int beam_shift=(int)(24*sinf(stage.time*1.6f));
    uint16_t dst[480] __attribute__((aligned(16)));
    uint16_t *dst_b = xf_dst_buf[parity];
    int16_t  *dep_b = xf_dep_buf[parity];
    int16_t  *dep_0 = xf_orig_dep[parity];

    for (int y=parity;y<480;y+=2) {

        // The stage has already painted its background. Only copy rows and
        // columns intersecting the character, including the ground shadow.
        int left = 0, right = 480;
        if (stage.overlay_bg) {
            if (bands && abs(y-stage.shadow_y) >= 10) {
                const DrawBand *bounds = &bands->rows[y / BAND_ROWS];
                left = bounds->left & ~7;
                right = (bounds->right+7) & ~7;
                if (left >= right) continue;
            }
            memcpy(dst+left, screen+y*480+left, (right-left)*sizeof(*dst));
        } else {
            uint16_t background=((3+y/65)<<11)|((7+y/30)<<5)|(11+y/43);
            if (stage.background) memcpy(dst,stage.background+y*480,960);
            else for (int x=0;x<480;++x) dst[x]=background;
        }
        int dy=y-stage.shadow_y;
        if (abs(dy)<10) {
            int radius=stage.shadow_width*sqrtf(1-.01f*dy*dy);
            for (int x=stage.shadow_x-radius;x<=stage.shadow_x+radius;++x)
                if ((unsigned)x<480) {
                    int dx=x-stage.shadow_x;
                    int weight=100-dy*dy-100*dx*dx/(stage.shadow_width*stage.shadow_width);
                    if (weight>0) dst[x]=composite((uint32_t)weight<<24,dst[x]);
                }
        }
        // Two moving spotlight beams (skipped when external stage_fx backdrop is active).
        if (!stage.overlay_bg && stage.light>=.25f) for (int side=-1;side<=1;side+=2) {
            int x0=240+side*(int)(164-y*.21f+beam_shift);
            int width=12+y/13;
            int visible=(int)(width*(1-.25f/stage.light));
            float gradient=4*stage.light/width;
            for (int dx=-visible;dx<=visible;++dx) {
                int k=x0+dx;
                if ((unsigned)k>=480) continue;
                int light=(int)(gradient*(width-abs(dx)));
                uint16_t c=dst[k];
                if ((c&31)<27 && ((c>>5)&63)<59 && (c>>11)<27)
                    dst[k]=c+light*0x821;
            }
        }
        memset(depth,0x7f,sizeof(depth));
        const DrawBand *band = bands ? &bands->rows[y / BAND_ROWS] : NULL;
        const uint16_t *indices = band && band->count != UINT16_MAX
            ? bands->index + band->start : NULL;
        const unsigned count = indices ? band->count : order_used;
        unsigned xf_idx = 0;
        for (unsigned pos = 0; pos < count;) {
            unsigned i = indices ? indices[pos] : pos;
            // A filtered row may enter a blend in the middle of either group.
            while (xf_idx < xfade_used && i >= xfades[xf_idx].end_b) ++xf_idx;
            if (xf_idx < xfade_used && i >= xfades[xf_idx].start_a) {
                const XFadeSpan *xf = &xfades[xf_idx++];
                unsigned first = pos;
                do {
                    ++pos;
                } while (pos < count && (indices ? indices[pos] : pos) < xf->end_b);
                if (y < xf->y0 || y >= xf->y1) continue;
                int bx0 = xf->x0, bx1 = xf->x1;
                if (bx0 < left) bx0 = left;
                if (bx1 > right) bx1 = right;
                if (bx1 <= bx0) continue;
                size_t span_bytes = (size_t)(bx1 - bx0) * sizeof(uint16_t);
                memcpy(dst_b + bx0, dst + bx0, span_bytes);
                memcpy(dep_b + bx0, depth + bx0, span_bytes);
                memcpy(dep_0 + bx0, depth + bx0, span_bytes);
                for (unsigned j = first; j < pos; ++j) {
                    unsigned k = indices ? indices[j] : j;
                    if (k < xf->end_a)
                        exec_token_row(draw_order[k], y, depth, dst);
                    else if (k >= xf->start_b)
                        exec_token_row(draw_order[k], y, dep_b, dst_b);
                }
                unsigned w = xf->w256;
                for (int x = bx0; x < bx1; ++x) {
                    dst[x] = blend565(dst[x], dst_b[x], w);
                    int16_t d0 = dep_0[x], da = depth[x], db = dep_b[x];
                    bool ha = (da < d0), hb = (db < d0);
                    if (ha && hb)
                        depth[x] = (int16_t)(((int)(256u - w) * da + (int)w * db + 128) >> 8);
                    else if (ha)
                        depth[x] = (w < 160u) ? da : d0;
                    else if (hb)
                        depth[x] = (w >= 96u) ? db : d0;
                }
                continue;
            }
            exec_token_row(draw_order[i], y, depth, dst);
            ++pos;
        }
        memcpy(screen+y*480+left,dst+left,(right-left)*sizeof(*dst));
    }
}

#ifdef ESP_PLATFORM
static void helper(void *arg) {
    for (;;) {
        xSemaphoreTake(ready,portMAX_DELAY);
        render_rows(1);
        xSemaphoreGive(finished);
    }
}
#endif

static const uint8_t *finger_data;

bool demo_fingers(const uint8_t *data,size_t bytes) {
    if (!data || bytes!=loaded_banks*FRAMES*10) return false;
    finger_data=data;
    return true;
}

static float curl_at(uint32_t ms,int digit) {
    if (bridge_frame) {
        const uint8_t *f = bridge_frame + BONES * sizeof(Key) + digit;
        return (f[0] + (f[BRIDGE_STEP]-f[0])*bridge_fraction)/255.f;
    }
    unsigned row=(ms/20000%loaded_banks)*FRAMES;
    unsigned t=(ms%20000)*30;
    const uint8_t *a=finger_data+10*(row+t/1000)+digit;
    return (a[0]+(a[10]-a[0])*(float)(t%1000)*.001f)/255.f;
}

enum { PALM_OPEN, PALM_HALF, PALM_FIST, PALM_POINT, PALM_V, PALM_COUNT };
typedef struct {
    Layer image;
    float x, y, index_x, index_y, thumb_x, thumb_y;
} HandPose;

static HandPose poses[PALM_COUNT];
static bool hands_loaded, hand_override[2];
static float hand_curls[2][5];

bool demo_hand_atlas(const void *data, size_t bytes) {
    if (!data) {
        hands_loaded=false;
        memset(hand_override,0,sizeof(hand_override));
        return true;
    }
    if (bytes<4 || memcmp(data,"HND1",4) || ((uintptr_t)data&3u)) return false;
    MemReader reader={(const uint8_t *)data+4,(const uint8_t *)data+bytes};
    HandPose parsed[PALM_COUNT];
    for (int i=0;i<PALM_COUNT;++i) {
        uint16_t dims[2];
        float axes[6];
        if (!mr_read(&reader,dims,sizeof(dims)) || !mr_read(&reader,axes,sizeof(axes))) return false;
        if (dims[0]<2 || dims[0]>64 || dims[1]<2 || dims[1]>64) return false;
        size_t len=(size_t)dims[0]*dims[1]*4;
        if ((size_t)(reader.end-reader.cur)<len) return false;
        for (int j=0;j<6;++j) if (!isfinite(axes[j]) || fabsf(axes[j])>64) return false;
        if (axes[0]<0 || axes[0]>=dims[0] || axes[1]<0 || axes[1]>=dims[1] || axes[3]>=0) return false;
        Layer image={0,0,dims[0],dims[1],(uint32_t *)reader.cur};
        parsed[i]=(HandPose){image,axes[0],axes[1],axes[2],axes[3],axes[4],axes[5]};
        reader.cur+=len;
    }
    if (reader.cur!=reader.end) return false;
    memcpy(poses,parsed,sizeof(poses));
    memset(hand_override,0,sizeof(hand_override));
    hands_loaded=true;
    return true;
}

bool demo_hand_input(unsigned side, const float *curls) {
    if (side>1 || !hands_loaded) return false;
    if (curls) {
        for (int k=0;k<5;++k)
            if (!(curls[k]>=0.f && curls[k]<=1.f)) return false;
        memcpy(hand_curls[side],curls,sizeof(hand_curls[side]));
    }
    hand_override[side]=curls!=NULL;
    return true;
}

// Local UV pivots are authored in the same upright frame as the painted palm.
// Only displace vertices beyond the digit roots; keep both edges of the wrist fixed.
static void hand_mesh(int pose, const float curl[5], Vec center, float angle, float sx, float sy) {
    const HandPose *p=&poses[pose];
    float c=cosf(angle),s=sinf(angle);
    float thumb=curl[0]-(pose==PALM_OPEN?.35f:pose==PALM_HALF?.6f:1.f);
    float index=curl[1]-(pose==PALM_FIST?1.f:pose==PALM_HALF?.5f:0.f);
    float group=(curl[2]+curl[3]+curl[4])/3.f;
    float rest=pose==PALM_OPEN?0.f:pose==PALM_HALF?.5f:pose==PALM_V?.67f:1.f;
    MeshVert row[2][6];
    for (int j=0;j<=5;++j) {
        float v=(p->image.h-1)*(j*.2f);
        for (int i=0;i<=5;++i) {
            float u=(p->image.w-1)*(i*.2f);
            float x=u-p->x, y=v-p->y;
            float spread=smooth01((-y-2.f)/fmaxf(1.f,-p->thumb_y-2.f));
            // The thumb may lie on either side of a mirrored atlas.
            float dt = p->thumb_x > 0 ? fminf(0, p->thumb_x-x) : fmaxf(0, p->thumb_x-x);
            dt *= spread;
            float di=fmaxf(0,p->index_y-y);
            float focus=smooth01(1.f-fabsf(x-p->index_x)/8.f);
            float dx=x+.48f*thumb*dt;
            float dy=y+.24f*thumb*dt+di*(.48f*index*focus+.28f*(group-rest)*(1-focus));
            row[j&1][i]=(MeshVert){center.x+c*sx*dx-s*sy*dy,center.y+s*sx*dx+c*sy*dy,center.z,u,v};
        }
        if (j) for (int i=0;i<5;++i) {
            MeshVert *a=&row[(j-1)&1][i],*b=&row[j&1][i];
            emit_tri(p->image,a[0],a[1],b[1],HAND_MATERIAL);
            emit_tri(p->image,a[0],b[1],b[0],HAND_MATERIAL);
        }
    }
}

static void pose_hand(int side, Vec wrist, float angle, float yaw, float lower,
                      float floor_z, uint32_t ms, uint32_t from, float mix) {
    float curl[5];
    for (int k=0;k<5;++k) {
        int digit=side*5+k;
        if (hand_override[side]) curl[k]=hand_curls[side][k];
        else {
            float value=curl_at(ms,digit)*mix+curl_at(from,digit)*(1.f-mix);
            curl[k]=value+(.12f-value)*stage.idle;
        }
    }
    float folded=(curl[3]+curl[4])*.5f;
    float grip=(curl[1]+curl[2]+2*folded)*.25f;
    int a,b;
    float blend;
    if (folded>.62f && curl[1]<.39f && folded-curl[1]>.38f) {
        a=PALM_V; b=PALM_POINT;
        blend=smooth01((curl[2]-.25f)/.5f);
    } else if (grip<.5f) {
        a=PALM_OPEN; b=PALM_HALF;
        blend=smooth01((grip-.22f)/.24f);
    } else {
        a=PALM_HALF; b=PALM_FIST;
        blend=smooth01((grip-.57f)/.24f);
    }
    Vec center=project(wrist);
    center.z=fmaxf(floor_z,wrist.z-2.f);
    float sy=perspective(wrist)*lower*.52f/32.f;
    float sx=sy*(.80f+.19f*fabsf(cosf(yaw)));
    if (side != (cosf(yaw)<0.f)) sx=-sx;
    unsigned start=order_used;
    if (blend<.998f) hand_mesh(a,curl,center,angle+1.57079633f,sx,sy);
    unsigned mid=order_used;
    if (blend>.002f) hand_mesh(b,curl,center,angle+1.57079633f,sx,sy);
    if (blend>.002f && blend<.998f) record_xfade(start,mid,mid,order_used,blend);
}

static void paint_hand_sprite(int side, int view, int source, Vec wrist,
                              float angle, float scale, float curl_squash) {
    const Segment *part = &limbs[0][source][HAND];
    bool flip = (side != source) != (view == 2);
    float direction = atan2f(part->dy, flip ? -part->dx : part->dx);
    float width = (view & 1) ? .84f : 1.f;
    wrist.z -= 2.f;
    paint(part->image, wrist, part->x, part->y, angle + 1.57079633f - direction,
          (flip ? -1.f : 1.f) * width * scale, scale * curl_squash, 0, 0, false);
}

static void draw_hand(int side, int view, Vec wrist, float angle, float scale,
                      uint32_t ms, uint32_t from, float mix, bool allow_xfade) {
    float clenched = 0.f;
    for (int i = 1; i < 5; ++i) {
        int digit = side * 5 + i;
        float curl = curl_at(ms, digit) * mix + curl_at(from, digit) * (1.f - mix);
        curl += ((idle_clip_count ? .12f : .24f) - curl) * stage.idle;
        clenched += curl * .25f;
    }
    clenched = fminf(1.f, fmaxf(0.f, clenched));
    // Smoothly foreshorten painted hand slightly as fingers curl, and cross-fade
    // between EMS1's genuine hand-painted open hand (source=1) & closed hand (source=0)
    // instead of popping to procedural flat circles.
    float squash_open   = 1.00f - 0.10f * clenched;
    float squash_closed = 0.94f + 0.06f * clenched;
    float t = (clenched - 0.36f) / 0.32f;
    if (t <= 0.f || (!allow_xfade && clenched < 0.52f)) {
        paint_hand_sprite(side, view, 1, wrist, angle, scale, squash_open);
    } else if (t >= 1.f || !allow_xfade) {
        paint_hand_sprite(side, view, 0, wrist, angle, scale, squash_closed);
    } else {
        float w = t * t * (3.f - 2.f * t);
        unsigned sa = order_used;
        paint_hand_sprite(side, view, 1, wrist, angle, scale, squash_open);
        unsigned ea = order_used;
        paint_hand_sprite(side, view, 0, wrist, angle, scale, squash_closed);
        unsigned eb = order_used;
        record_xfade(sa, ea, ea, eb, w);
    }
}

static Vec along(Vec origin,Vec from,Vec to,float length) {
    Vec d=add(to,mul(from,-1));
    return add(origin,mul(d,length/sqrtf(fmaxf(.0001f,dot(d,d)))));
}

bool demo_draw(uint16_t *frame,uint32_t ms) {
    return demo_blend(frame,ms,0,1);
}

bool demo_blend(uint16_t *frame,uint32_t ms,uint32_t from,float mix) {
    return demo_step(frame,ms,from,mix,1.f/30);
}

static void update_hair(Vec skull,float tilt,float dt) {
    static Vec last;
    static float velocity[2];
    static bool started;
    if (!started || stage.hair_reset || dt>.15f) {
        last=skull;
        started=true;
        stage.hair_reset=false;
        velocity[0]=velocity[1]=sway[0]=sway[1]=0;
    }
    if (dt<=0) return;
    dt=fminf(.05f,fmaxf(.005f,dt));
    float drag=limit((skull.x-last.x)*.0022f/dt,.35f);
    float lift=limit((last.y-skull.y)*.0014f/dt,.2f);
    last=skull;
    for (int side=0;side<2;++side) {
        float target=-.72f*tilt-drag+(side?-lift:lift);
        velocity[side]=(velocity[side]+34*(target-sway[side])*dt)*expf(-4.2f*dt);
        sway[side]=limit(sway[side]+velocity[side]*dt,.48f);
    }
}

// Continuous 2-bone DQS-style angle-preserving 2D skinned limb strip.
// Eliminates rigid cutout gaps, V-notches, and solid-color cap() patches while
// keeping 100% of the hand-painted artwork continuous across knees & elbows.
static float smooth01(float x) {
    if (x <= 0.f) return 0.f;
    if (x >= 1.f) return 1.f;
    return x * x * (3.f - 2.f * x);
}

static float wrap_pi(float a) {
    return remainderf(a, 6.2831853f);
}

static inline Vec vec_norm(Vec v) {
    return mul(v, 1.f / sqrtf(fmaxf(1e-6f, dot(v, v))));
}

static void emit_limb_chain(const LimbChain *ch, Vec A3, Vec B3, Vec C3,
                            float pin_angle, float pin_hold) {
    if (!ch || !ch->image.pixels) return;
    Vec A = project(A3), B = project(B3), C = project(C3);
    float sA = perspective(A3), sB = perspective(B3), sC = perspective(C3);

    float d10x = ch->x1 - ch->x0, d10y = ch->y1 - ch->y0;
    float d20x = ch->x2 - ch->x1, d20y = ch->y2 - ch->y1;
    float L10 = hypotf(d10x, d10y), L20 = hypotf(d20x, d20y);
    if (L10 < 1.f || L20 < 1.f) return;
    float u10x = d10x / L10, u10y = d10y / L10;
    float u20x = d20x / L20, u20y = d20y / L20;
    float n10x = -u10y, n10y = u10x;
    float n20x = -u20y, n20y = u20x;
    float nbx = n10x + n20x, nby = n10y + n20y;
    float nbl = hypotf(nbx, nby);
    if (nbl > 1e-4f) { nbx /= nbl; nby /= nbl; } else { nbx = n10x; nby = n10y; }

    float d1x = B.x - A.x, d1y = B.y - A.y;
    float d2x = C.x - B.x, d2y = C.y - B.y;
    float L1 = hypotf(d1x, d1y), L2 = hypotf(d2x, d2y);
    float th1 = (L1 >= 2.5f) ? atan2f(d1y, d1x) : atan2f(d10y, d10x);
    float th2 = (L2 >= 2.5f) ? atan2f(d2y, d2x) : th1;
    float dth = limit(remainderf(th2 - th1, 6.2831853f), 2.05f);

    // 9 rings along the limb: extra density across the knee/elbow bend zone [0.78..1.22]
    static const float t_rings[9] = { -0.24f, 0.0f, 0.45f, 0.76f, 1.00f, 1.24f, 1.55f, 2.00f, 2.22f };
    MeshVert vL[9], vR[9];
    const float lx = (float)ch->image.x, ly = (float)ch->image.y;

    for (int k = 0; k < 9; ++k) {
        float t = t_rings[k];
        // Rest-pose UV centerline & lateral normal
        float rcx, rcy, rnx, rny;
        if (t < 0.99f) {
            rcx = ch->x0 + t * d10x;
            rcy = ch->y0 + t * d10y;
            rnx = n10x; rny = n10y;
        } else if (t > 1.01f) {
            rcx = ch->x1 + (t - 1.f) * d20x;
            rcy = ch->y1 + (t - 1.f) * d20y;
            rnx = n20x; rny = n20y;
        } else {
            rcx = ch->x1; rcy = ch->y1;
            rnx = nbx; rny = nby;
        }
        float uL = rcx + ch->d_min * rnx - lx, v_L = rcy + ch->d_min * rny - ly;
        float uR = rcx + ch->d_max * rnx - lx, v_R = rcy + ch->d_max * rny - ly;

        // Posed centerline, Z depth, and perspective width scale
        float pcx, pcy, zc, sc;
        if (t <= 1.0f) {
            pcx = A.x + t * d1x;
            pcy = A.y + t * d1y;
            zc  = A3.z + t * (B3.z - A3.z);
            sc  = sA + t * (sB - sA);
        } else {
            float tl = t - 1.0f;
            pcx = B.x + tl * d2x;
            pcy = B.y + tl * d2y;
            zc  = B3.z + tl * (C3.z - B3.z);
            sc  = sB + tl * (sC - sB);
        }

        // Smooth angle-interpolated cross-section normal + joint Bezier fillet
        float w = smooth01((t - 0.68f) / 0.64f);
        if (t > 0.68f && t < 1.32f) {
            float sb = (t - 0.68f) / 0.64f;
            float f_b = 0.5f * sb * (1.f - sb);
            pcx += f_b * (-0.32f * d1x + 0.32f * d2x);
            pcy += f_b * (-0.32f * d1y + 0.32f * d2y);
        }
        float th = th1 + w * dth;
        if (pin_hold > 0.f && t < 0.35f) {
            float pw = (1.f - smooth01((t + 0.10f) / 0.45f)) * pin_hold;
            th += pw * limit(remainderf(pin_angle - th, 6.2831853f), 0.75f);
        }
        // Subtle miter thickness preservation without sharp-bend self-intersection
        float joint_bell = 1.f - fabsf(2.f * w - 1.f);
        float miter = 1.f / fmaxf(0.88f, cosf(0.45f * dth * joint_bell));
        float sc_w = sc * miter;
        float nx = -sinf(th), ny = cosf(th);

        vL[k] = (MeshVert){ pcx + ch->d_min * sc_w * nx, pcy + ch->d_min * sc_w * ny, zc, uL, v_L };
        vR[k] = (MeshVert){ pcx + ch->d_max * sc_w * nx, pcy + ch->d_max * sc_w * ny, zc, uR, v_R };
    }

    for (int k = 0; k < 8; ++k) {
        emit_tri(ch->image, vL[k], vR[k], vR[k + 1], 0);
        emit_tri(ch->image, vL[k], vR[k + 1], vL[k + 1], 0);
    }
}

// Live2D-style 4x4 cylindrical pseudo-3D mesh warp for front head (yaw + pitch).
// Keeps full 5-vowel lip-sync, gaze tracking, and smile alive across +/-33..45 deg turns!
static void emit_head_mesh(Layer layer, Vec anchor, float ax, float ay,
                           float roll, float scale, float yaw, float pitch) {
    if (!layer.pixels) return;
    Vec center = project(anchor);
    float cr = cosf(roll), sr = sinf(roll);
    float syaw = sinf(yaw), cyaw = cosf(yaw * 0.62f);
    float spitch = sinf(pitch);
    // Anchor the chin/neck pivot (ax, ay) strictly at (0, 0) so the head rotates
    // ON the neck like a ball joint and NEVER floats or slides off the neck!
    float ny_p = limit((ay - (float)art->eye_y) / 62.f, 1.f);
    float dome_p = fmaxf(0.f, 1.f - 0.30f * ny_p * ny_p);
    float off_x0 = syaw * (16.5f * dome_p * 0.20f);
    float off_y0 = spitch * (7.5f * dome_p * 0.20f);
    MeshVert g[4][4];
    for (int gy = 0; gy < 4; ++gy) {
        float tv = (float)gy / 3.f;
        float v = tv * (float)layer.h;
        float art_y = v + (float)layer.y;
        float ny = limit((art_y - (float)art->eye_y) / 62.f, 1.f);
        // Smooth chin-to-face factor: pinned near chin (ay=183), full Live2D turn across eyes/cheeks
        float face_w = 0.20f + 0.80f * smooth01((ay - art_y + 4.f) / 38.f);
        for (int gx = 0; gx < 4; ++gx) {
            float tu = (float)gx / 3.f;
            float u = tu * (float)layer.w;
            float art_x = u + (float)layer.x;
            float nx = limit((art_x - ax) / 62.f, 1.f);
            float dome = fmaxf(0.f, 1.f - 0.65f * nx * nx - 0.30f * ny * ny);

            float lx = (art_x - ax) * cyaw + (syaw * 16.5f * dome * face_w - off_x0);
            float ly = (art_y - ay) + (spitch * 7.5f * dome * face_w - off_y0);
            // Subtle perspective scale across near/far cheek
            float p_sc = 1.f + syaw * nx * 0.06f;
            lx *= p_sc; ly *= p_sc;

            float sx = center.x + scale * (cr * lx - sr * ly);
            float sy = center.y + scale * (sr * lx + cr * ly);
            g[gy][gx] = (MeshVert){ sx, sy, anchor.z, u, v };
        }
    }
    for (int gy = 0; gy < 3; ++gy) {
        for (int gx = 0; gx < 3; ++gx) {
            emit_tri(layer, g[gy][gx], g[gy][gx + 1], g[gy + 1][gx + 1], 1u);
            emit_tri(layer, g[gy][gx], g[gy + 1][gx + 1], g[gy + 1][gx], 1u);
        }
    }
}

// Live2D-style 4x4 cylindrical pseudo-3D mesh warp for all 4 quadrant views of shirt & skirt.
// Locks both shirt hem and skirt waistband to the identical waist_yaw & dome at art_y=236
// so upper/lower body twists NEVER shear or tear at the waist seam!
static void emit_body_mesh(Layer layer, int view, Vec anchor, float ax, float ay,
                           float tilt, float scale, float waist_yaw, float end_yaw, bool is_skirt) {
    if (!layer.pixels) return;
    Vec center = project(anchor);
    float ct = cosf(tilt), st = sinf(tilt);
    float squash_k = (view == 0) ? 0.22f : ((view == 2) ? 0.16f : 0.10f);
    float shift_w = (view == 0) ? 8.8f : ((view == 2) ? 6.8f : 4.4f);
    float shift_e = (view == 0) ? (is_skirt ? 8.5f : 9.5f)
                  : ((view == 2) ? (is_skirt ? 6.5f : 7.5f) : (is_skirt ? 4.0f : 4.8f));
    MeshVert g[4][4];
    for (int gy = 0; gy < 4; ++gy) {
        float tv = (float)gy / 3.f;
        float v = tv * (float)layer.h;
        float art_y = v + (float)layer.y;
        float w_end = is_skirt ? smooth01((art_y - 236.f) / 26.f)
                               : smooth01((236.f - art_y) / 30.f);
        float row_yaw = waist_yaw + w_end * wrap_pi(end_yaw - waist_yaw);
        float syaw = sinf(row_yaw);
        float x_squash = (1.f - squash_k) + squash_k * cosf(row_yaw);
        float half_w = 42.f + w_end * (is_skirt ? 10.f : -6.f);
        float shift_px = shift_w + w_end * (shift_e - shift_w);
        for (int gx = 0; gx < 4; ++gx) {
            float tu = (float)gx / 3.f;
            float u = tu * (float)layer.w;
            float art_x = u + (float)layer.x;
            float nx = limit((art_x - ax) / half_w, 1.f);
            float dome = fmaxf(0.f, 1.f - 0.75f * nx * nx);

            float lx = (art_x - ax) * x_squash + syaw * shift_px * dome;
            float ly = (art_y - ay);
            if (is_skirt && art_y > 236.f) {
                float sk = (art_y - 236.f) * 0.015f;
                lx += stage.skirt * sk * sk * 1.35f;
            }
            float sx = center.x + scale * (ct * lx - st * ly);
            float sy = center.y + scale * (st * lx + ct * ly);
            g[gy][gx] = (MeshVert){ sx, sy, anchor.z, u, v };
        }
    }
    uint8_t fl = is_skirt ? 2u : 0u;
    for (int gy = 0; gy < 3; ++gy) {
        for (int gx = 0; gx < 3; ++gx) {
            emit_tri(layer, g[gy][gx], g[gy][gx + 1], g[gy + 1][gx + 1], fl);
            emit_tri(layer, g[gy][gx], g[gy + 1][gx + 1], g[gy + 1][gx], fl);
        }
    }
}

// Parametric 3D lofted elliptical cylinder for torso & pleated skirt (Hybrid B).
// Uses 16 circumferential segments x 8 vertical bands + backface culling.
static void emit_param3d_body(const BodyCyl *cyl, Vec anchor, float tilt,
                              float waist_yaw, float end_yaw, bool is_skirt) {
    if (!cyl || !cyl->image.pixels || cyl->h < 4) return;
    enum { N_PHI = 16, N_Y = 8 };
    MeshVert g[N_Y + 1][N_PHI + 1];
    float ct = cosf(tilt), st = sinf(tilt);
    uint8_t fl = (uint8_t)((is_skirt ? 2u : 0u) | 4u);

    for (int j = 0; j <= N_Y; ++j) {
        int r = (j * (cyl->h - 1)) / N_Y;
        float art_y = (float)(cyl->y0 + r);
        float vf = (float)r;
        float w_end = is_skirt ? smooth01((art_y - 236.f) / 26.f)
                               : smooth01((236.f - art_y) / 30.f);
        float row_yaw = waist_yaw + w_end * wrap_pi(end_yaw - waist_yaw);
        float cy = cosf(row_yaw), sy = sinf(row_yaw);
        float rx = cyl->rx[r], rz = cyl->rz[r];
        float ly = 236.f - art_y;
        float swing_x = 0.f;
        if (is_skirt && art_y > 236.f) {
            float sk = (art_y - 236.f) * 0.015f;
            swing_x = stage.skirt * sk * sk * 1.15f;
        }
        for (int i = 0; i <= N_PHI; ++i) {
            float phi = -3.14159265f + 6.2831853f * ((float)i / (float)N_PHI);
            float uf = ((float)i / (float)N_PHI) * (float)(cyl->image.w - 1);
            float px_loc = rx * sinf(phi);
            float pz_loc = -rz * cosf(phi);
            float x_rot = px_loc * cy - pz_loc * sy;
            float z_rot = px_loc * sy + pz_loc * cy;
            Vec p3 = {
                anchor.x + ct * x_rot + st * ly + swing_x,
                anchor.y - st * x_rot + ct * ly,
                anchor.z + z_rot
            };
            Vec ps = project(p3);
            g[j][i] = (MeshVert){ ps.x, ps.y, p3.z, uf, vf };
        }
    }
    for (int j = 0; j < N_Y; ++j) {
        for (int i = 0; i < N_PHI; ++i) {
            emit_tri(cyl->image, g[j][i], g[j][i + 1], g[j + 1][i + 1], fl);
            emit_tri(cyl->image, g[j][i], g[j + 1][i + 1], g[j + 1][i], fl);
        }
    }
}

static float yaw_of(Quat q) {
    // Gimbal-lock-free heading across deep bows / backbends:
    // combine forward vector (f.x, -f.z) with orthogonal right vector (r.z, r.x)
    Vec f = rotate(q, (Vec){0, 0, -1});
    Vec r = rotate(q, (Vec){1, 0, 0});
    float fl2 = f.x * f.x + f.z * f.z;
    float rl2 = r.x * r.x + r.z * r.z;
    float wf = smooth01((sqrtf(fl2) - 0.25f) / 0.35f);
    float wr = (1.f - wf) * smooth01((sqrtf(rl2) - 0.25f) / 0.35f);
    float hx = wf * f.x + wr * r.z;
    float hz = wf * (-f.z) + wr * r.x;
    if (hx * hx + hz * hz < 1e-6f) return atan2f(r.z, r.x);
    return atan2f(hx, hz); // 0 = facing camera, + = turning screen-right
}

static float pitch_of(Quat q) {
    Vec f = rotate(q, (Vec){0, 0, -1});
    return limit(asinf(limit(f.y, 0.95f)), 0.35f);
}

// Stateless C1-continuous 4-quadrant view blend schedule:
// [-49..+49 deg]: pure front 2.5D mesh (view 0)
// [ 49.. 65 deg]: smooth cross-fade 0 <-> 1/3
// [ 65..121 deg]: pure side profile (view 1/3)
// [121..137 deg]: smooth cross-fade 1/3 <-> 2
// [137..180 deg]: pure back view (view 2, zero +/-180 wrap discontinuity)
static float eval_quad_blend(float yaw, int *va, int *vb) {
    float deg = yaw * 57.29578f;
    float ad = fabsf(deg);
    int side_v = (deg >= 0.f) ? 1 : 3;
    if (ad <= 49.f) {
        *va = 0; *vb = 0; return 0.f;
    } else if (ad < 65.f) {
        *va = 0; *vb = side_v; return smooth01((ad - 49.f) / 16.f);
    } else if (ad <= 121.f) {
        *va = side_v; *vb = side_v; return 0.f;
    } else if (ad < 137.f) {
        *va = side_v; *vb = 2; return smooth01((ad - 121.f) / 16.f);
    } else {
        *va = 2; *vb = 2; return 0.f;
    }
}

// Brisker 10-deg limb/boot blend schedule so legs & shoes never linger as 4-leg ghosts
static float eval_limb_blend(float yaw, int *va, int *vb) {
    float deg = yaw * 57.29578f;
    float ad = fabsf(deg);
    int side_v = (deg >= 0.f) ? 1 : 3;
    if (ad <= 53.f) {
        *va = 0; *vb = 0; return 0.f;
    } else if (ad < 63.f) {
        *va = 0; *vb = side_v; return smooth01((ad - 53.f) / 10.f);
    } else if (ad <= 124.f) {
        *va = side_v; *vb = side_v; return 0.f;
    } else if (ad < 134.f) {
        *va = side_v; *vb = 2; return smooth01((ad - 124.f) / 10.f);
    } else {
        *va = 2; *vb = 2; return 0.f;
    }
}

// Stateless C1-continuous 16-angle head blend schedule:
// [-24..+24 deg]: pure live-expression front head (heads[0] + physics twin-tails)
// [ 24.. 31 deg]: crisp cross-fade 0 <-> 1 (22.5 deg) or 15 (337.5 deg)
// [ 31.. 38 deg]: pure 22.5-deg slice (1 or 15)
// [ 38.. 44 deg]: crisp cross-fade 1 <-> 2 (45 deg) or 15 <-> 14
// [ 44..180 deg]: turnaround slices with brisk [0.40..0.60] switches so 2-eye <-> 1-eye never lingers on 3 ghost eyes
static float eval_head_blend(float yaw, bool pat_active, int *ha, int *hb) {
    float deg = yaw * 57.29578f;
    float ad = fabsf(deg);
    int sgn = (deg >= 0.f) ? 1 : -1;
    float front_end = pat_active ? 27.f : 24.f;
    if (ad <= front_end) {
        *ha = 0; *hb = 0; return 0.f;
    } else if (ad < 31.f) {
        *ha = 0;
        *hb = (sgn > 0) ? 1 : 15;
        return smooth01((ad - front_end) / (31.f - front_end));
    } else if (ad <= 38.f) {
        int v1 = (sgn > 0) ? 1 : 15;
        *ha = v1; *hb = v1; return 0.f;
    } else if (ad < 44.f) {
        *ha = (sgn > 0) ? 1 : 15;
        *hb = (sgn > 0) ? 2 : 14;
        return smooth01((ad - 38.f) / 6.f);
    }
    float f = fminf(8.f, ad / 22.5f);
    int i0 = (int)floorf(f);
    if (i0 >= 8) {
        *ha = 8; *hb = 8; return 0.f;
    }
    float frac = f - (float)i0;
    int a_idx = (sgn > 0) ? i0 : ((16 - i0) & 15);
    int b_idx = (sgn > 0) ? (i0 + 1) : ((16 - (i0 + 1)) & 15);
    if (frac <= 0.40f) {
        *ha = a_idx; *hb = a_idx; return 0.f;
    } else if (frac >= 0.60f) {
        *ha = b_idx; *hb = b_idx; return 0.f;
    }
    *ha = a_idx; *hb = b_idx;
    return smooth01((frac - 0.40f) / 0.20f);
}

// Chibi / stylized proportion retargeting with C1-continuous soft repulsion fields
// (zero boolean step teleports and zero sign-flip across the nose centerline).
static void retarget_chibi_arm(int side, float front_w, Vec hip, Vec neck, Vec skull,
                               Vec shoulder, Vec *elbow, Vec *wrist,
                               float len_u, float len_l) {
    int sign = side ? 1 : -1;
    // 1) Continuous face repulsion envelope around head center (scaled to character head art)
    float hcx = neck.x;
    float hcy = neck.y + (registered ? reg_head_cy : 43.f);
    float rx  = registered ? reg_head_rx : 52.f;
    float ry  = registered ? reg_head_ry : 42.f;
    for (int pass = 0; pass < 2; ++pass) {
        Vec *pt = pass == 0 ? elbow : wrist;
        float dx = pt->x - hcx, dy = pt->y - hcy;
        float ell = (dx * dx) / (rx * rx) + (dy * dy) / (ry * ry);
        if (ell < 1.f) {
            float eye_w = smooth01((dy + 22.f) / 10.f) * (1.f - smooth01((dy - 28.f) / 10.f));
            float z_w   = smooth01((pt->z - (skull.z - 24.f)) / 10.f);
            float act   = fmaxf(eye_w, z_w);
            float push  = smooth01(1.f - sqrtf(fmaxf(0.0001f, ell))) * act;
            if (push > 0.001f) {
                float bx = dx + (float)sign * 8.f;
                float dir_x = bx / sqrtf(bx * bx + 144.f);
                float strength = (registered ? 22.f : 30.f) + 8.f * eye_w;
                pt->x += dir_x * push * strength;
                pt->y -= push * 5.f;
                float target_z = fminf(pt->z, skull.z - 14.f);
                pt->z += (target_z - pt->z) * push;
            }
        }
    }
    // 2) Smoothly keep arms visible on frontal views instead of vanishing behind the blouse
    if (front_w > 0.001f) {
        float ex_rel = (elbow->x - hip.x) * (float)sign;
        float wy_e = smooth01((elbow->y - (hip.y - 16.f)) / 10.f) * (1.f - smooth01((elbow->y - (neck.y + 8.f)) / 10.f));
        float wz_e = smooth01((elbow->z - (hip.z - 10.f)) / 8.f);
        float we = front_w * wy_e * wz_e * smooth01((23.f - ex_rel) / 14.f) * smooth01((ex_rel + 18.f) / 12.f);
        elbow->x += (float)sign * (23.f - ex_rel) * we * 0.75f;

        float wx_rel = (wrist->x - hip.x) * (float)sign;
        float wy_w = smooth01((wrist->y - (hip.y - 20.f)) / 10.f) * (1.f - smooth01((wrist->y - (neck.y + 10.f)) / 10.f));
        float wz_w = smooth01((wrist->z - (hip.z - 8.f)) / 8.f);
        float ww = front_w * wy_w * wz_w * smooth01((21.f - wx_rel) / 14.f) * smooth01((wx_rel + 16.f) / 12.f);
        wrist->x += (float)sign * (21.f - wx_rel) * ww * 0.75f;
    }
    // Re-enforce painted bone lengths after soft chibi retargeting
    *elbow = along(shoulder, shoulder, *elbow, len_u);
    *wrist = along(*elbow, *elbow, *wrist, len_l);
}

// Mount an independently painted layer without moving its projected pivot
// when the surface is sorted in front of or behind another layer.
static void mount(const Segment *part, Vec anchor, float angle, float scale, float depth) {
    if (!part->image.pixels) return;
    float old_scale = perspective(anchor);
    anchor.z += depth;
    float ratio = old_scale / perspective(anchor);
    anchor.x *= ratio;
    anchor.y *= ratio;
    if (registered->body_2x) scale *= .5f;
    paint(part->image, anchor, part->x, part->y, angle, scale, scale, 0, 0, false);
}

// Continuous C1 16-slice turnaround blend for registered characters.
// Collapses to a single view whenever adjacent slices share identical artwork.
static float eval_reg_slice_blend(float yaw, float half_band, int *oa, int *ob) {
    const float step = 6.2831853f / 16.f;
    float u = wrap_pi(yaw) / step;
    if (u < 0.f) u += 16.f;
    int i0 = ((int)floorf(u)) & 15;
    int i1 = (i0 + 1) & 15;
    float frac = u - floorf(u);
    float lo = 0.5f - half_band, hi = 0.5f + half_band;
    if (frac <= lo) { *oa = *ob = i0; return 0.f; }
    if (frac >= hi) { *oa = *ob = i1; return 0.f; }
    *oa = i0; *ob = i1;
    return smooth01((frac - lo) / (2.f * half_band));
}

static bool same_reg_head_view(int a, int b) {
    const RegisteredView *va = &registered->views[a], *vb = &registered->views[b];
    if (((registered->front_hair_views >> a) & 1u) != ((registered->front_hair_views >> b) & 1u) ||
        va->covers_arms != vb->covers_arms ||
        va->head.image.pixels != vb->head.image.pixels ||
        va->hair.image.pixels != vb->hair.image.pixels)
        return false;
    for (int i = 0; i < HAIR_LOCKS; ++i)
        if (va->locks_art[i].image.pixels != vb->locks_art[i].image.pixels) return false;
    return true;
}

static bool same_reg_torso_view(int a, int b) {
    const RegisteredView *va = &registered->views[a], *vb = &registered->views[b];
    return va->body.image.pixels == vb->body.image.pixels &&
           va->skirt.image.pixels == vb->skirt.image.pixels &&
           va->collar.image.pixels == vb->collar.image.pixels;
}

static float reg_collar_shift(int v, float body_yaw) {
    float nom = reg_body_nom[v];
    float res = limit(wrap_pi(body_yaw - nom), 0.45f);
    float frontness = fabsf(cosf(nom));
    float shift_neck = 3.2f + 2.4f * frontness;
    return sinf(res) * shift_neck;
}

// 2.5D cylindrical waist-locked body + skirt-sway mesh for registered outfits
static void emit_reg_garment_layer(const Segment *seg, int v, Vec anchor, float z_off,
                                   float tilt, float scale, float torso_yaw,
                                   float body_yaw, float pelvis_yaw, bool with_skirt_bias) {
    Layer layer = seg->image;
    if (!layer.pixels) return;
    Vec center = project(anchor);
    // The collar keeps its own 1x neckline coordinates.
    float unit = registered->body_2x && seg != &registered->views[v].collar ? .5f : 1.f;
    float ct = cosf(tilt), st = sinf(tilt);
    float nom = reg_body_nom[v];
    float frontness = fabsf(cosf(nom));
    float squash_k = 0.08f + 0.08f * frontness;
    float shift_waist = 2.8f + 2.2f * frontness;
    float shift_neck  = 3.2f + 2.4f * frontness;
    float shift_hem   = 2.6f + 2.0f * frontness;
    float res_waist  = limit(wrap_pi(torso_yaw  - nom), 0.45f);
    float res_chest  = limit(wrap_pi(body_yaw   - nom), 0.45f);
    float res_pelvis = limit(wrap_pi(pelvis_yaw - nom), 0.45f);
    float half_w = fmaxf(24.f, (float)layer.w * unit * 0.42f);

    enum { GX = 4, GY = 4 };
    MeshVert g[GY + 1][GX + 1];
    for (int gy = 0; gy <= GY; ++gy) {
        float tv = (float)gy / (float)GY;
        float vv = tv * (float)layer.h;
        float rel_y = (vv + (float)layer.y - seg->y) * unit;
        float row_yaw = res_waist;
        float shift_px = shift_waist;
        if (rel_y < 0.f) {
            float wu = smooth01(-rel_y / 34.f);
            row_yaw  = res_waist + wu * (res_chest - res_waist);
            shift_px = shift_waist + wu * (shift_neck - shift_waist);
        } else {
            float wd = smooth01(rel_y / 30.f);
            row_yaw  = res_waist + wd * (res_pelvis - res_waist);
            shift_px = shift_waist + wd * (shift_hem - shift_waist);
        }
        float syaw = sinf(row_yaw);
        float x_squash = (1.f - squash_k) + squash_k * cosf(row_yaw);
        float z_row = anchor.z + z_off;
        if (with_skirt_bias && rel_y > 4.f)
            z_row -= fminf(26.f, (rel_y - 4.f) * 0.65f);

        for (int gx = 0; gx <= GX; ++gx) {
            float tu = (float)gx / (float)GX;
            float uu = tu * (float)layer.w;
            float rel_x = (uu + (float)layer.x - seg->x) * unit;
            float nx = limit(rel_x / half_w, 1.f);
            float dome = fmaxf(0.f, 1.f - 0.72f * nx * nx);
            float lx = rel_x * x_squash + syaw * shift_px * dome;
            float ly = rel_y;
            if (with_skirt_bias && rel_y > 2.f) {
                float sk = rel_y * 0.015f;
                lx += stage.skirt * sk * sk * 1.25f;
                if (registered->wing.image.pixels) {
                    // As the wings open, lift the outer pleats without moving the waist seam.
                    float flare = stage.wing_spread * smooth01(rel_y / fmaxf(1.f, art->leg_start));
                    lx += .24f * flare * rel_x;
                    ly -= .08f * flare * nx*nx * rel_y;
                }
            }
            float sx = center.x + scale * (ct * lx - st * ly);
            float sy = center.y + scale * (st * lx + ct * ly);
            g[gy][gx] = (MeshVert){ sx, sy, z_row, uu, vv };
        }
    }
    for (int gy = 0; gy < GY; ++gy) {
        for (int gx = 0; gx < GX; ++gx) {
            emit_tri(layer, g[gy][gx], g[gy][gx + 1], g[gy + 1][gx + 1], 0);
            emit_tri(layer, g[gy][gx], g[gy + 1][gx + 1], g[gy + 1][gx], 0);
        }
    }
}

// Both anchors use the source frame of their parent, including mirroring.
// Use the upper skin strip and the embroidered rim from one neckline crop.
static void emit_neck(const Segment *c, int v, Vec shirt, float tilt, float scale,
                      float body_yaw, float jaw_sx, float jaw_sy) {
    Layer tex = c->image;
    if (!tex.pixels) return;
    float u = c->x + c->dx - tex.x, rim = c->y + c->dy - tex.y;
    if (rim < 2.f || rim >= tex.h-1 || u < 1 || u >= tex.w-1) return;
    float half = fminf(.32f * (float)tex.w, fminf(u - 1.f, (float)tex.w - 2.f - u));
    if (half < 1.f) return;
    float ct = cosf(tilt), st = sinf(tilt);
    float lx = c->dx + reg_collar_shift(v,body_yaw);
    Vec p = project(shirt);
    Vec base = {p.x+scale*(ct*lx-st*c->dy), p.y+scale*(st*lx+ct*c->dy),
                shirt.z-art->collar_depth*.55f};
    // Project the rear and front rims separately. Rear is tucked under skin.
    for (int front=0; front<2; ++front) {
        MeshVert g[4];
        for (int i=0;i<4;++i) {
            float tu = (i&1) ? tex.w-1.f : 0;
            float tv = (i&2) ? (front ? tex.h-1.f : rim+2.f) : rim;
            float x = tu-u, y = tv-rim-(front ? 0.f : 1.8f);
            g[i]=(MeshVert){base.x+scale*(ct*x-st*y),base.y+scale*(st*x+ct*y),
                shirt.z-art->collar_depth*(front ? 1.f : .2f),tu,tv};
        }
        emit_tri(tex,g[0],g[1],g[3],0);
        emit_tri(tex,g[0],g[3],g[2],0);
    }
    // Rotate the strip across the projected neck, not across the shoulders.
    float dx=base.x-st*scale*1.8f-jaw_sx, dy=base.y+ct*scale*1.8f-jaw_sy;
    float dist=hypotf(dx,dy);
    if (dist<1.f) return;
    float nx=dy/dist, ny=-dx/dist;
    MeshVert grid[4][3];
    for (int i=0; i<=3; ++i) {
        float t=i/3.f;
        float w=scale*half*(i==0 ? .85f : .98f);
        float x=jaw_sx+t*dx;
        float y=jaw_sy+t*dy;
        for (int j=-1; j<=1; ++j)
            grid[i][j+1]=(MeshVert){x+(nx+t*(ct-nx))*w*j,y+(ny+t*(st-ny))*w*j,base.z,
                u+j*half,1.f+t*(rim-2.f)};
    }
    for (int i=0; i<3; ++i) for (int j=0; j<2; ++j) {
        MeshVert *a=&grid[i][j],*b=&grid[i+1][j];
        emit_tri(tex,a[0],a[1],b[1],0);
        emit_tri(tex,a[0],b[1],b[0],0);
    }
}

static void emit_reg_torso_view(int v, Vec shirt, float tilt, float scale,
                                float torso_yaw, float body_yaw, float pelvis_yaw,
                                float jaw_sx, float jaw_sy) {
    const RegisteredView *rv = &registered->views[v];
    if (rv->skirt.image.pixels) {
        emit_reg_garment_layer(&rv->skirt, v, shirt, 0.f, tilt, scale, torso_yaw, body_yaw, pelvis_yaw, true);
        emit_reg_garment_layer(&rv->body,  v, shirt, -0.4f, tilt, scale, torso_yaw, body_yaw, pelvis_yaw, false);
    } else {
        emit_reg_garment_layer(&rv->body, v, shirt, 0.f, tilt, scale, torso_yaw, body_yaw, pelvis_yaw, true);
    }
    if (registered->neck_mesh) emit_neck(&rv->collar, v, shirt, tilt, scale, body_yaw, jaw_sx, jaw_sy);
    else emit_reg_garment_layer(&rv->collar, v, shirt, -art->collar_depth, tilt, scale, torso_yaw, body_yaw, pelvis_yaw, false);
}

// Continuous 2-bone skinned strip for registered limbs with puff-sleeve cap preservation & Z floor
static void emit_reg_limb_chain(const LimbChain *ch, Vec A3, Vec B3, Vec C3,
                                float pin_angle, float pin_hold, float min_z, bool arm) {
    if (!ch || !ch->image.pixels) return;
    Vec A = project(A3), B = project(B3), C = project(C3);
    float sA = perspective(A3), sB = perspective(B3), sC = perspective(C3);

    // Strip pivots, widths and UVs are texels. Joint positions stay in screen space.
    if (registered->body_2x) {
        sA *= .5f;
        sB *= .5f;
        sC *= .5f;
    }
    float d10x = ch->x1 - ch->x0, d10y = ch->y1 - ch->y0;
    float d20x = ch->x2 - ch->x1, d20y = ch->y2 - ch->y1;
    float L10 = hypotf(d10x, d10y), L20 = hypotf(d20x, d20y);
    if (L10 < 1.f || L20 < 1.f) return;
    float u10x = d10x / L10, u10y = d10y / L10;
    float u20x = d20x / L20, u20y = ch->y2 != ch->y1 ? d20y / L20 : 1.f;
    float n10x = -u10y, n10y = u10x;
    float n20x = -u20y, n20y = u20x;
    float nbx = n10x + n20x, nby = n10y + n20y;
    float nbl = hypotf(nbx, nby);
    if (nbl > 1e-4f) { nbx /= nbl; nby /= nbl; } else { nbx = n10x; nby = n10y; }

    float d1x = B.x - A.x, d1y = B.y - A.y;
    float d2x = C.x - B.x, d2y = C.y - B.y;
    float L1 = hypotf(d1x, d1y), L2 = hypotf(d2x, d2y);
    float th1 = (L1 >= 2.5f) ? atan2f(d1y, d1x) : (pin_hold > 0.f ? pin_angle : 1.57079633f);
    float th2 = (L2 >= 2.5f) ? atan2f(d2y, d2x) : th1;
    float bend = remainderf(th2 - th1, 6.2831853f);
    float dth = limit(bend, 2.05f);
    // Beyond the strip's bend limit, form two independent cross sections
    // at the elbow. Full folds use the bone directions even across +/-pi.
    // Rotate two seam rings before the inside edge of a wide sleeve self-intersects.
    float fold = arm ? smooth01((fabsf(bend) - 1.05f) / .65f) : 0.f;
    // A puff sleeve sits in front of the shoulder axis, even during a slight turn.
    // Fade the surface depth to the upper arm before the elbow.
    float cap_depth = pin_hold > 0.f ? .40f * fminf(ch->d_max, -ch->d_min) : 0.f;
    if (registered->body_2x) cap_depth *= .5f;
    float ux1 = cosf(th1), uy1 = sinf(th1);
    float ux2 = cosf(th2), uy2 = sinf(th2);
    float L1_cap = fmaxf(L1, L10 * sA * 0.78f);
    float L2_cap = fmaxf(L2, L20 * sC * 0.72f);

    const float t_rings[9] = {
        ch->t_head < 0.f ? ch->t_head : -0.24f,
        0.0f, 0.45f, 0.76f, 1.00f, 1.24f, 1.55f, 2.00f,
        ch->t_tail > 2.f ? ch->t_tail : 2.22f
    };
    MeshVert vL[9], vR[9];
    const float lx = (float)ch->image.x, ly = (float)ch->image.y;

    MeshVert mid = {0};
    float elbow_scale = 0.f, elbow_angle = 0.f;
    for (int k = 0; k < 9; ++k) {
        float t = t_rings[k];
        float rcx, rcy, rnx, rny;
        if (t < 0.99f) {
            rcx = ch->x0 + t * d10x;
            rcy = ch->y0 + t * d10y;
            rnx = n10x; rny = n10y;
        } else if (t > 1.01f) {
            rcx = ch->x1 + (t - 1.f) * d20x;
            rcy = ch->y1 + (t - 1.f) * d20y;
            rnx = n20x; rny = n20y;
        } else {
            rcx = ch->x1; rcy = ch->y1;
            rnx = nbx; rny = nby;
        }
        float uL = rcx + ch->d_min * rnx - lx, v_L = rcy + ch->d_min * rny - ly;
        float uR = rcx + ch->d_max * rnx - lx, v_R = rcy + ch->d_max * rny - ly;

        float pcx, pcy, zc, sc;
        if (t < 0.f) {
            pcx = A.x + (t * L1_cap) * ux1;
            pcy = A.y + (t * L1_cap) * uy1;
            zc  = A3.z;
            sc  = sA;
        } else if (t <= 1.0f) {
            pcx = A.x + t * d1x;
            pcy = A.y + t * d1y;
            zc  = A3.z + t * (B3.z - A3.z);
            sc  = sA + t * (sB - sA);
        } else if (t <= 2.0f) {
            float tl = t - 1.0f;
            pcx = B.x + tl * d2x;
            pcy = B.y + tl * d2y;
            zc  = B3.z + tl * (C3.z - B3.z);
            sc  = sB + tl * (sC - sB);
        } else {
            float over = t - 2.0f;
            pcx = C.x + (over * L2_cap) * ux2;
            pcy = C.y + (over * L2_cap) * uy2;
            zc  = C3.z;
            sc  = sC;
        }
        if (t < .68f) zc -= cap_depth * (1.f - smooth01(t / .68f));
        zc = fmaxf(min_z, zc);

        float w = smooth01((t - 0.68f) / 0.64f);
        if (t > 0.68f && t < 1.32f) {
            float sb = (t - 0.68f) / 0.64f;
            float f_b = 0.5f * sb * (1.f - sb) * (1.f - fold);
            pcx += f_b * (-0.32f * d1x + 0.32f * d2x);
            pcy += f_b * (-0.32f * d1y + 0.32f * d2y);
        }
        float th = th1 + w * dth;
        if (fold > 0.f && k >= 3) {
            float target = k > 4 ? th1 + bend : th1;
            th += fold * (target - th);
        }
        if (pin_hold > 0.f && t < 0.35f) {
            float pw = (1.f - smooth01((t + 0.10f) / 0.45f)) * pin_hold;
            th += pw * limit(remainderf(pin_angle - th, 6.2831853f), 0.75f);
        }
        float joint_bell = 1.f - fabsf(2.f * w - 1.f);
        float miter = 1.f / fmaxf(0.88f, cosf(0.45f * dth * joint_bell));
        float sc_w = sc * (miter + fold * (1.f - miter));
        if (k == 4) {
            mid = (MeshVert){pcx, pcy, zc, rcx-lx, rcy-ly};
            elbow_scale = sc_w;
            elbow_angle = th;
        }
        float nx = -sinf(th), ny = cosf(th);

        vL[k] = (MeshVert){ pcx + ch->d_min * sc_w * nx, pcy + ch->d_min * sc_w * ny, zc, uL, v_L };
        vR[k] = (MeshVert){ pcx + ch->d_max * sc_w * nx, pcy + ch->d_max * sc_w * ny, zc, uR, v_R };
    }

    for (int k = 0; k < 8; ++k) {
        if (k == 4 && fold > 0.f) {
            // Sweep only the outside of the elbow. Keep sampling the
            // original seam so the painted outline and thickness survive.
            float sweep = fold * bend;
            MeshVert last = bend > 0.f ? vL[k] : vR[k];
            float radius = (bend > 0.f ? ch->d_min : ch->d_max) * elbow_scale;
            for (int i = 1; i <= 6; ++i) {
                float angle = elbow_angle + sweep * ((float)i / 6.f);
                float nx = -sinf(angle), ny = cosf(angle);
                MeshVert edge = {mid.x + radius*nx, mid.y + radius*ny, mid.z, last.u, last.v};
                emit_tri(ch->image, mid, last, edge, 0);
                last = edge;
            }
            // Reuse the seam UVs on the second, forearm-aligned ring.
            float nx = -sinf(elbow_angle+sweep), ny = cosf(elbow_angle+sweep);
            vL[k].x = mid.x + ch->d_min * elbow_scale * nx;
            vL[k].y = mid.y + ch->d_min * elbow_scale * ny;
            vR[k].x = mid.x + ch->d_max * elbow_scale * nx;
            vR[k].y = mid.y + ch->d_max * elbow_scale * ny;
        }
        emit_tri(ch->image, vL[k], vR[k], vR[k + 1], 0);
        emit_tri(ch->image, vL[k], vR[k + 1], vL[k + 1], 0);
    }
}

// One immutable choice per pose. The two raster workers only see the
// resulting vertices, and never consult the next frame's view selection.
typedef struct {
    const int8_t *grid;
    float weight;
    int locks, peer;
} TurnFit;

static float select_registered_head(float yaw, int *a, int *b, TurnFit *fit) {
    const float step = 6.2831853f / 16.f;
    float mix = eval_reg_slice_blend(yaw, registered->turn_offsets ? .5f : .10f, a, b);
    if (*a == *b) return 0.f;
    if (same_reg_head_view(*a, *b)) { *b = *a; return 0.f; }
    const RegisteredView *from = &registered->views[*a], *to = &registered->views[*b];
    // With an alignment grid, select one face even for adjacent 22.5° cuts.
    // Blending whole heads duplicates the eyes and hair ties at the boundary.
    if (!registered->turn_offsets &&
        fabsf(wrap_pi(reg_head_nom[*b]-reg_head_nom[*a])) <= .46f) return mix;
    bool second = mix >= .5f;
    if (registered->turn_offsets) {
        // One face at a time. Pull both poses toward the shared boundary,
        // returning to the unmodified grid at each slot center.
        fit->grid = registered->turn_offsets + (*a*2+second)*32;
        float distance = fabsf(wrap_pi(yaw-(*a+.5f)*step));
        fit->weight = smooth01(1.f-distance/(.5f*step));
        // Only stagger independently painted locks. Never separate a head
        // with baked-in hair from its own view.
        int rear_delta = 0;
        if (from->locks_art[HAIR_LOCK_C].image.pixels && to->locks_art[HAIR_LOCK_C].image.pixels)
            rear_delta = (int)to->covers_arms - (int)from->covers_arms;
        fit->locks = mix >= (.5f + .22f*rear_delta) ? *b : *a;
        fit->peer = fit->locks == *a ? *b : *a;
    } else if (from->covers_arms || to->covers_arms) {
        return mix;
    }
    if (second) *a = *b;
    else *b = *a;
    return 0.f;
}

static void emit_reg_lock_layer(const TurnFit *fit, int view, const Segment *seg, int lock_idx, Vec skull, float shirt_z,
                                float roll, float scale, float res_yaw, float turn_s, bool rear_curtain) {
    Layer layer = seg->image;
    if (!layer.pixels) return;
    Vec center = project(skull);
    float syaw = sinf(res_yaw), cyaw = 0.94f + 0.06f * cosf(res_yaw);
    bool framed = (registered->front_hair_views & (1u << view)) != 0;
    bool front = lock_idx < 0 && framed;
    float unit = front && registered->body_2x ? .5f : 1.f;
    float bottom_y = (float)(layer.y + layer.h);
    float span_dn = fmaxf(20.f, (bottom_y - seg->y)*unit);
    float half_w = fmaxf(24.f, (float)layer.w * unit * 0.45f);
    enum { GX = LOCK_GRID, GY = LOCK_GRID };
    float shift = 0.f, drop = 0.f, root = 0.f, overlap = 0.f;
    if (fit->grid && !front) {
        const RegisteredView *peer = &registered->views[fit->peer];
        const Segment *to = lock_idx<0 ? &peer->hair : &peer->locks_art[lock_idx];
        if (to->image.pixels && !(lock_idx < 0 && (registered->front_hair_views & (1u << fit->peer)))) {
            float target = to->image.x+to->image.w*.5f-to->x;
            float source = layer.x+layer.w*.5f-seg->x;
            shift = fit->weight*limit((target-source)*.5f-syaw*4.f,.16f*half_w+.08f*span_dn);
            if (!rear_curtain && peer->covers_arms)
                root = limit((target-source)*.64f, span_dn*.20f)*fit->weight;
            if (!rear_curtain && layer.y-seg->y > -.15f*span_dn)
                overlap = (fit->weight/16.f)*span_dn*(peer->covers_arms ? 1.15f : .48f);
            drop = fit->weight*.5f*limit(to->image.y+to->image.h-to->y-span_dn,.15f*span_dn);
        }
    }
    const LockCoverage *coverage = &lock_coverage[view][lock_idx < 0 ? HAIR_LOCKS : lock_idx];
    MeshVert g[GY + 1][GX + 1];

    for (int gy = 0; gy <= GY; ++gy) {
        float tv = (float)gy / (float)GY;
        float vv = tv * (float)layer.h;
        float art_y = vv + (float)layer.y;
        float rel_y = (art_y - seg->y)*unit;
        float t_drop = rel_y > 0.f ? smooth01(rel_y / span_dn) : 0.f;
        float row_roll = roll * (1.f - 0.72f * t_drop);
        float cr = cosf(row_roll), sr = sinf(row_roll);

        for (int gx = 0; gx <= GX; ++gx) {
            float tu = (float)gx / (float)GX;
            float uu = tu * (float)layer.w;
            float rel_x = (uu + (float)layer.x - seg->x)*unit;
            float nx = limit(rel_x / half_w, 1.f);

            float sway_px = 0.f, wC = 0.f;
            if (registered->hair_locks && t_drop > 0.f) {
                if (lock_idx >= 0) {
                    sway_px = t_drop * guides[lock_idx].offset;
                    wC = (lock_idx == 1) ? 1.f : 0.f;
                } else {
                    float left  = 1.f - smooth01((tu - 0.29f + 0.05f * t_drop) / 0.11f);
                    float right = smooth01((tu - 0.62f - 0.05f * t_drop) / 0.11f);
                    wC = fmaxf(0.f, 1.f - left - right);
                    sway_px = t_drop * (left * guides[0].offset + wC * guides[1].offset + right * guides[2].offset);
                }
            }
            float dome = fmaxf(0.f, 1.f - 0.65f * nx * nx);
            float lx = rel_x * cyaw + syaw * 5.0f * dome * (1.f - 0.6f * t_drop) + sway_px;
            lx += root*(1.f-t_drop)+shift*t_drop;
            float ly = rel_y + drop*t_drop - overlap*(1.f-t_drop);

            if (framed) {
                // Loose locks fan out on a turn. Short tendrils stay close to the chest.
                float fan = front ? .26f : 1.f;
                float lift = fan * t_drop * fminf(1.f, fabsf(rel_x)/60.f);
                lx += lift * rel_x * (.010f * fabsf(stage.skirt) - .035f);
                ly -= lift * (.75f * fabsf(stage.skirt) + .18f * fabsf(sway_px));
            }
            float z_v;
            if (rear_curtain) {
                float near_x = fmaxf(0.f, nx * turn_s);
                float t_z = smooth01((rel_y + 10.f * near_x) / 12.f);
                float z_back = (shirt_z - art->collar_depth - 4.5f) - 2.0f * wC * t_drop + 2.5f * near_x;
                z_v = skull.z + t_z * (z_back - skull.z);
            } else {
                float t_z = smooth01((rel_y + 8.f) / 28.f);
                z_v = skull.z + 14.f + 70.f * t_z;
                // Swept-back outer curls pass behind outstretched arms.
                if (framed && !front) z_v += 62.f * smooth01((fabsf(rel_x) - 23.f) / 36.f);
            }

            // An auxiliary hair layer can be front tendrils or a backing behind the locks.
            if (front) {
                // Settle over the collar, behind the jaw. Keep the roots pinned at the ears.
                z_v = skull.z + 3.f + 4.f*t_drop;
            } else if (lock_idx == -2) z_v += 3.f;
            // Keep the roots close to the head. Let the tips pass behind
            // the wrist before the shoulder emerges from the curtain.
            if (rear_curtain && lock_idx >= 0)
                z_v -= 6.f*(1.f-t_drop)*smooth01(rel_y/12.f);
            float sx = center.x + scale * (cr * lx - sr * ly);
            float sy = center.y + scale * (sr * lx + cr * ly);
            g[gy][gx] = (MeshVert){ sx, sy, z_v, uu, vv };
        }
    }
    for (int gy = 0; gy < GY; ++gy) {
        for (int gx = 0; gx < GX; ++gx) {
            if (!(coverage->row[gy] & (1u<<gx))) continue;
            emit_tri(layer, g[gy][gx], g[gy][gx + 1], g[gy + 1][gx + 1], 0);
            emit_tri(layer, g[gy][gx], g[gy + 1][gx + 1], g[gy + 1][gx], 0);
        }
    }
}


static void emit_reg_head_hair_mesh(const TurnFit *fit, const Segment *seg, Layer fp, Vec skull, float shirt_z,
                                    float roll, float scale, float res_yaw, float head_pitch,
                                    float turn_s, bool rear_long_hair) {
    Layer layer = seg->image;
    if (!layer.pixels) return;
    Vec center = project(skull);
    float syaw = sinf(res_yaw), cyaw = cosf(res_yaw * 0.58f);
    float spitch = sinf(head_pitch);
    // Keep the mesh and turn offsets in model units. Only UVs use texels.
    float unit = registered->head_2x ? .5f : 1.f;
    float top_span = fmaxf(24.f, (seg->y - (float)layer.y)*unit);
    float bot_span = fmaxf(1.f, ((float)(layer.y + layer.h) - seg->y)*unit);
    float eye_y = seg->y*unit - top_span * 0.42f;
    float half_w = fmaxf(24.f, (float)layer.w * unit * 0.45f);

    // Anchor neck pivot (seg->x, seg->y) strictly at (0, 0)
    float ny_p = limit((seg->y*unit - eye_y) / (top_span * 0.75f), 1.f);
    float dome_p = fmaxf(0.f, 1.f - 0.30f * ny_p * ny_p);
    float off_x0 = syaw * (15.5f * dome_p * 0.20f);
    float off_y0 = spitch * (6.5f * dome_p * 0.20f);

    if (!rear_long_hair) {
        MeshVert g[4][4];
        for (int gy = 0; gy < 4; ++gy) {
            float tv = (float)gy / 3.f;
            float vv = tv * (float)layer.h;
            float art_y = (vv + (float)layer.y)*unit;
            float ny = limit((art_y - eye_y) / (top_span * 0.75f), 1.f);
            float face_w = 0.20f + 0.80f * smooth01((seg->y*unit - art_y + 4.f) / 32.f);
            float cr = cosf(roll), sr = sinf(roll);
            for (int gx = 0; gx < 4; ++gx) {
                float tu = (float)gx / 3.f;
                float uu = tu * (float)layer.w;
                float rel_x = (uu + (float)layer.x - seg->x)*unit;
                float nx = limit(rel_x / half_w, 1.f);
                float dome = fmaxf(0.f, 1.f - 0.65f * nx * nx - 0.30f * ny * ny);
                float lx = rel_x * cyaw + (syaw * 15.5f * dome * face_w - off_x0);
                float ly = (art_y - seg->y*unit) + (spitch * 6.5f * dome * face_w - off_y0);
                float p_sc = 1.f + syaw * nx * 0.05f;
                lx *= p_sc; ly *= p_sc;
                if (fit->grid && gy != 3) {
                    int offset = 2*(gy*4+gx);
                    lx += fit->grid[offset]*(fit->weight/16.f);
                    ly += fit->grid[offset+1]*(fit->weight/16.f);
                }
                float sx = center.x + scale * (cr * lx - sr * ly);
                float sy = center.y + scale * (sr * lx + cr * ly);
                g[gy][gx] = (MeshVert){ sx, sy, skull.z, uu, vv };
            }
        }
        uint8_t fl = 0;
        if (fp.pixels && face_count < 2) {
            fl = 1u | SPECIAL_MATERIAL | (face_count ? REG_FACE_B : 0u);
            view_faces[face_count++] = fp;
        }
        for (int gy = 0; gy < 3; ++gy) {
            for (int gx = 0; gx < 3; ++gx) {
                emit_tri(layer, g[gy][gx], g[gy][gx + 1], g[gy + 1][gx + 1], fl);
                emit_tri(layer, g[gy][gx], g[gy + 1][gx + 1], g[gy + 1][gx], fl);
            }
        }

        return;
    }

    float v_neck = fminf((float)layer.h - 2.f, fmaxf(2.f, seg->y - (float)layer.y));
    enum { GX = 6, GY = 8, G_NECK = 3 };
    MeshVert g[GY + 1][GX + 1];
    for (int gy = 0; gy <= GY; ++gy) {
        float vv = (gy <= G_NECK)
            ? (v_neck * ((float)gy / (float)G_NECK))
            : (v_neck + ((float)layer.h - v_neck) * ((float)(gy - G_NECK) / (float)(GY - G_NECK)));
        float art_y = vv + (float)layer.y;
        float rel_y = art_y - seg->y;
        float t_drop = rel_y > 0.f ? smooth01(rel_y / fmaxf(22.f, bot_span)) : 0.f;
        float row_roll = roll * (1.f - 0.72f * t_drop);
        float cr = cosf(row_roll), sr = sinf(row_roll);
        float ny = limit((art_y - eye_y) / (top_span * 0.75f), 1.f);
        float face_w = (rel_y <= 0.f) ? (0.20f + 0.80f * smooth01((-rel_y + 4.f) / 32.f)) : 0.20f * (1.f - t_drop);

        for (int gx = 0; gx <= GX; ++gx) {
            float tu = (float)gx / (float)GX;
            float uu = tu * (float)layer.w;
            float rel_x = (uu + (float)layer.x) - seg->x;
            float nx = limit(rel_x / half_w, 1.f);
            float dome = fmaxf(0.f, 1.f - 0.65f * nx * nx - 0.30f * ny * ny);

            float sway_px = 0.f, wC = 0.f;
            if (registered->hair_locks && t_drop > 0.f) {
                float left  = 1.f - smooth01((tu - 0.29f + 0.05f * t_drop) / 0.11f);
                float right = smooth01((tu - 0.62f - 0.05f * t_drop) / 0.11f);
                wC = fmaxf(0.f, 1.f - left - right);
                sway_px = t_drop * (left * guides[0].offset + wC * guides[1].offset + right * guides[2].offset);
            }

            float lx = rel_x * (cyaw + (1.f - cyaw) * t_drop * 0.5f)
                     + (syaw * 10.5f * dome * face_w - off_x0 * (1.f - t_drop)) + sway_px;
            float ly = rel_y + (spitch * 5.0f * dome * face_w - off_y0 * (1.f - t_drop));

            float z_v = skull.z;
            if (rel_y > -6.f) {
                float near_x = fmaxf(0.f, nx * turn_s);
                float t_z = smooth01((rel_y + 10.f * near_x) / 12.f);
                float z_back = (shirt_z - art->collar_depth - 4.5f) - 2.0f * wC * t_drop + 2.5f * near_x;
                z_v = skull.z + t_z * (z_back - skull.z);
            }

            float sx = center.x + scale * (cr * lx - sr * ly);
            float sy = center.y + scale * (sr * lx + cr * ly);
            g[gy][gx] = (MeshVert){ sx, sy, z_v, uu, vv };
        }
    }
    for (int gy = 0; gy < GY; ++gy) {
        for (int gx = 0; gx < GX; ++gx) {
            emit_tri(layer, g[gy][gx], g[gy][gx + 1], g[gy + 1][gx + 1], 0);
            emit_tri(layer, g[gy][gx], g[gy + 1][gx + 1], g[gy + 1][gx], 0);
        }
    }
}

static void emit_reg_head_view(const TurnFit *fit, int h, Vec skull, float shirt_z, float roll, float scale,
                               float head_yaw, float head_pitch, bool do_blink) {
    const int head_view = h;
    const RegisteredView *head = &registered->views[h];
    float head_nom = reg_head_nom[h];
    if (fit->grid) h = fit->locks;
    const RegisteredView *view = &registered->views[h];
    float nom = reg_head_nom[h];
    float res_yaw = limit(wrap_pi(head_yaw - nom), 0.58f);
    float turn_s = sinf(nom);

    bool has_explicit_locks = false;
    for (int i = 0; i < HAIR_LOCKS; ++i)
        if (view->locks_art[i].image.pixels) has_explicit_locks = true;

    if (has_explicit_locks && !view->covers_arms) {
        for (int i = 0; i < HAIR_LOCKS; ++i)
            emit_reg_lock_layer(fit, h, &view->locks_art[i], i, skull, shirt_z, roll, scale, res_yaw, turn_s, false);
    }
    if (view->hair.image.pixels && !view->covers_arms) {
        emit_reg_lock_layer(fit, h, &view->hair, has_explicit_locks ? -2 : -1, skull, shirt_z, roll, scale, res_yaw, turn_s, false);
    }

    Layer fp = {0};
    if (registered->face_rig) fp = animate_face(head_view);
    if (!fp.pixels && fabsf(head_nom) < .40f) {
        if (do_blink && registered->front_blink.pixels) fp = registered->front_blink;
        else if (stage.vocal > 0.25f && registered->front_talk.pixels) fp = registered->front_talk;
        else if (stage.pat > 0.1f && registered->front_smile.pixels) fp = registered->front_smile;
    }

    bool baked_rear_hair = false;
    if (!registered->prebaked && view->covers_arms && !view->hair.image.pixels && !has_explicit_locks) {
        float below_neck = (float)(head->head.image.y + head->head.image.h) - head->head.y;
        baked_rear_hair = below_neck > 22.f;
    }
    emit_reg_head_hair_mesh(fit, &head->head, fp, skull, shirt_z, roll, scale,
                            limit(wrap_pi(head_yaw-head_nom), .58f), head_pitch, turn_s, baked_rear_hair);

    if (view->hair.image.pixels && view->covers_arms) {
        emit_reg_lock_layer(fit, h, &view->hair, has_explicit_locks ? -2 : -1, skull, shirt_z, roll, scale, res_yaw, turn_s, true);
    }
    if (has_explicit_locks && view->covers_arms) {
        for (int i = 0; i < HAIR_LOCKS; ++i)
            emit_reg_lock_layer(fit, h, &view->locks_art[i], i, skull, shirt_z, roll, scale, res_yaw, turn_s, true);
    }
}

static void emit_skirt_view(int v, Vec shirt, float tilt, float scale, float torso_yaw, float pelvis_yaw) {
    static const float waist_x[4] = {239.f, 235.f, 240.f, 245.f};
    static const float v_centers[4] = {0.f, 1.57079633f, 3.14159265f, -1.57079633f};
    float wyaw = limit(wrap_pi(torso_yaw - v_centers[v]), 0.85f);
    float pyaw = limit(wrap_pi(pelvis_yaw - v_centers[v]), 0.85f);
    emit_body_mesh(skirts[v], v, shirt, waist_x[v], 236.f, tilt, scale, wyaw, pyaw, true);
}

static void emit_shirt_view(int v, Vec shirt, float tilt, float scale, float torso_yaw, float body_yaw,
                            float collar_sx, float collar_sy, float head_sx, float head_sy, float roll) {
    static const float waist_x[4] = {239.f, 235.f, 240.f, 245.f};
    static const float v_centers[4] = {0.f, 1.57079633f, 3.14159265f, -1.57079633f};
    if (v == 0) {
        Vec collar = {0, 0, shirt.z + 3.f};
        float col_sc = perspective(collar);
        collar.x = (collar_sx - 240.f) / col_sc;
        collar.y = (camera_y - collar_sy) / col_sc;
        float chin_tuck_x = head_sx + scale * sinf(roll) * 10.f;
        float chin_tuck_y = head_sy - scale * cosf(roll) * 10.f;
        float angle = limit(atan2f(chin_tuck_x - collar_sx, collar_sy - chin_tuck_y), .55f);
        float stretch = hypotf(collar_sx - chin_tuck_x, collar_sy - chin_tuck_y) / (art->neck_base - art->neck_top);
        paint(neck_art, collar, art->axis, art->neck_base, angle, scale,
              fmaxf(scale * 1.05f, stretch), 0, 0, false);
    }
    float wyaw = limit(wrap_pi(torso_yaw - v_centers[v]), 0.85f);
    float byaw = limit(wrap_pi(body_yaw - v_centers[v]), 0.85f);
    emit_body_mesh(shirts[v], v, shirt, waist_x[v], 236.f, tilt, scale, wyaw, byaw, false);
}

static void emit_head_view(int h, Vec skull, float neck_z, float roll, float scale,
                           float head_yaw, float head_pitch, bool do_blink) {
    if (h == 0 || h == 4 || h == 12) {
        Vec center = project(skull);
        float hy_c = limit(head_yaw, 0.62f);
        float hy_s = (h == 0) ? sinf(hy_c) : 0.f;
        for (int side = 0; side < (h == 0 ? 2 : 1); ++side) {
            Layer tail = (h == 0) ? tails[side] : profiles[h == 12];
            float x = (h == 0) ? (side ? 302.f : 176.f) : (h == 4 ? 186.f : 294.f);
            float dx = x - 239.f, dy = -65.f;
            if (h == 0) dx = dx * cosf(hy_c * 0.62f) + hy_s * 9.5f;
            float tz = (h == 0) ? (side ? -hy_s * 14.f : hy_s * 14.f) : 0.f;
            Vec root_t = {0, 0, neck_z + 56.f + tz};
            float sc = perspective(root_t);
            root_t.x = (center.x + scale * (cosf(roll) * dx - sinf(roll) * dy) - 240.f) / sc;
            root_t.y = (camera_y - center.y - scale * (sinf(roll) * dx + cosf(roll) * dy)) / sc;
            paint(tail, root_t, x, 118.f, roll + sway[h == 12 || side] * .65f, scale, scale, 0, 0, false);
        }
    }
    if (h == 0) {
        emit_head_mesh(heads[0], skull, 239.f, 183.f, roll, scale, limit(head_yaw, 0.62f), head_pitch);
    } else {
        float nom_yaw = wrap_pi((float)h * (6.2831853f / 16.f));
        float res_yaw = limit(wrap_pi(head_yaw - nom_yaw), 0.35f);
        float sx = scale * (0.96f + 0.04f * cosf(res_yaw));
        float sy = scale * ((h == 1 || h == 15) ? 0.968f : 1.0f);
        Vec sk_h = skull;
        sk_h.y -= sinf(head_pitch) * 2.5f;
        Layer fp = do_blink ? blink[h] : (Layer){0};
        paint_ex(heads[h], fp, sk_h, 239.f, 183.f, roll, sx, sy, 0, 0, h % 4 != 0 || h == 8);
    }
}

static void emit_leg_view(int side, int v, Vec thigh, Vec knee, Vec ankle, float boot_angle, float hem_depth) {
    if (registered) {
        const Segment *parts = registered->views[v].limb[side];
        emit_reg_limb_chain(&reg_leg_chains[v][side], thigh, knee, ankle, 0.f, 0.f, hem_depth, false);
        mount(&parts[SHOE], ankle, boot_angle, perspective(ankle), fmaxf(-2.f, hem_depth - ankle.z));
        return;
    }
    emit_limb_chain(&leg_chains[v][side], thigh, knee, ankle, 0.f, 0.f);
    const Segment *boot = &limbs[v][side][SHOE];
    float shoe_scale = perspective(ankle);
    paint(boot->image, ankle, boot->x, boot->y, boot_angle, shoe_scale, shoe_scale, 0, 0, false);
}

static void emit_arm_view(int side, int v, Vec shoulder, Vec elbow, Vec wrist,
                          float tilt, float hand_angle, float hand_len, float hand_sc,
                          uint32_t ms, uint32_t from, float mix, bool allow_hand_xfade, float arm_floor) {
    int sign = side ? 1 : -1;
    if (registered) {
        const Segment *parts = registered->views[v].limb[side];
        float frontness = fabsf(cosf(reg_body_nom[v]));
        float pin_ang = 1.57079633f + tilt + frontness * (sign * -0.22f);
        float pin_hold = 0.28f + 0.22f * frontness;
        emit_reg_limb_chain(&reg_arm_chains[v][side], shoulder, elbow, wrist, pin_ang, pin_hold, arm_floor, registered->fold_elbows);
        if (hands_loaded && (finger_data || hand_override[side])) return;
        float rest_hand = hypotf(parts[HAND].dx, parts[HAND].dy) > 1.f
            ? atan2f(parts[HAND].dy, parts[HAND].dx) : 1.57079633f;
        mount(&parts[HAND], wrist, hand_angle - rest_hand, hand_sc, fmaxf(-2.f, arm_floor - wrist.z));
        return;
    }
    float pin_ang = 1.57079633f + tilt + (v == 0 ? (sign * -0.28f) : 0.f);
    emit_limb_chain(&arm_chains[v][side], shoulder, elbow, wrist, pin_ang,
                    v == 0 ? 0.55f : 0.30f);
    if (hands_loaded && (finger_data || hand_override[side])) return;
    if (finger_data) {
        draw_hand(side, v, wrist, hand_angle - 1.57079633f, hand_sc, ms, from, mix, allow_hand_xfade);
    } else {
        const Segment *palm = &limbs[v][side][HAND];
        paint(palm->image, wrist, palm->x, palm->y, hand_angle - atan2f(palm->dy, palm->dx),
              hand_sc, hand_sc * fminf(1.02f, .88f + .12f * hand_len / (14.f * hand_sc)), 0, 0, false);
    }
}

// Mirrored waist ornaments unfold as both arms rise. The tips trail the
// root along a curved hinge, then fold back behind the skirt on side views.
static void emit_wings(const Pose *world, Vec hip, float yaw, float tilt, float dt, bool continuous) {
    const Segment *wing = &registered->wing;
    Layer tex = wing->image;
    float lift = 0.f;
    for (int base = RIGHT; base <= LEFT; base += LEFT - RIGHT) {
        Vec arm = add(world[base+5].pos, mul(world[base+1].pos, -1.f));
        lift += arm.y / sqrtf(fmaxf(.01f, dot(arm, arm)));
    }
    float goal = smooth01((lift + .38f) * 1.08f) * smooth01((cosf(yaw) - .44f) * 2.4f);
    float follow = continuous ? 1.f - expf(-dt * 6.f) : 1.f;
    stage.wing_spread += follow * (goal - stage.wing_spread);
    if (stage.wing_spread < .04f) return;

    float unit = registered->body_2x ? .5f : 1.f;
    float angle = (1.f - stage.wing_spread) * 1.56f;
    float roll = -.45f * tilt;
    float c = cosf(roll), s = sinf(roll);
    for (int side = -1; side <= 1; side += 2) {
        MeshVert prev[2] = {0};
        for (int i = 0; i <= 6; ++i) {
            float t = i / 6.f;
            float u = (tex.w - 1) * t;
            float reach = (tex.x + u - wing->x) * unit;
            float hinge = angle + .08f * t * sinf(stage.time * 4.f - t);
            float x = side * (wing->dx + reach * cosf(hinge));
            float z = hip.z + 14.f + reach * sinf(hinge);
            float billow = 5.f * t*t * sinf(3.8f * stage.time - t + .26f*side);
            MeshVert edge[2];
            for (int j = 0; j < 2; ++j) {
                float v = (tex.h - 1) * j;
                float y = wing->dy + (tex.y + v - wing->y) * unit + billow;
                Vec p = project((Vec){hip.x + c*x - s*y, hip.y - s*x - c*y, z});
                edge[j] = (MeshVert){p.x, p.y, p.z, u, v};
            }
            if (i) {
                emit_tri(tex, prev[0], edge[0], edge[1], 0);
                emit_tri(tex, prev[0], edge[1], prev[1], 0);
            }
            memcpy(prev, edge, sizeof(edge));
        }
    }
}

bool demo_step(uint16_t *frame,uint32_t ms,uint32_t from,float mix,float dt) {
    if (dt>.15f) demo_reset_motion();
    dt=fminf(.06f,fmaxf(0,dt));
    stage.time+=dt;
    // Ease into the tilt. Repeated taps extend the hold without snapping back.
    if (stage.pat_hold > 0) stage.pat=fminf(1.f,stage.pat+dt*5.f);
    else stage.pat=fmaxf(0.f,stage.pat-dt*1.6f);
    stage.pat_hold=fmaxf(0.f,stage.pat_hold-dt);
    const float idle_rate=stage.running ? 1.8f : 1.35f;
    stage.idle+=limit((stage.running?0.f:1.f)-stage.idle,dt*idle_rate);
    step_idle_scheduler(dt);
    stage.light=stage.running?expf(-5*(stage.beat-floorf(stage.beat))):.25f;
    Pose world[BONES];
    solve(world,ms,from,mix);
    screen=frame;
    used=0;
    tri_used=0;
    joint_count=0;
    order_used=0;
    xfade_used=0;
    overflow=false;
    Vec root=world[ROOT].pos;
    Vec hip={root.x*10,(root.y-8)*9,root.z*10};
    // Seat shorter legs against the same stage ground without suppressing jumps.
    const float reach = art->thigh_length + art->shin_length - 1.f;
    if (registered) hip.y += art->leg_start + reach - art->ankle_height;
    Quat chest=world[CHEST].rot;
    Vec up=rotate(chest,(Vec){0,1,0});
    Vec neck=add(hip,mul(up,art->waist-art->neck_pivot));
    float raw_body_yaw   = yaw_of(chest);
    float raw_pelvis_yaw = yaw_of(world[PELVIS].rot);
    float raw_head_yaw   = wrap_pi(raw_body_yaw + limit(wrap_pi(yaw_of(world[HEAD].rot) - raw_body_yaw), 1.30f));
    float raw_head_pitch = pitch_of(world[HEAD].rot);
    const float previous_yaw = stage.f_head_yaw;
    const bool continuous = stage.yaw_valid;
    if (!stage.yaw_valid) {
        stage.f_body_yaw   = raw_body_yaw;
        stage.f_pelvis_yaw = raw_pelvis_yaw;
        stage.f_head_yaw   = raw_head_yaw;
        stage.f_head_pitch = raw_head_pitch;
        stage.yaw_valid    = true;
    } else {
        float ay = 1.f - expf(-fmaxf(0.005f, dt) * 20.f);
        stage.f_body_yaw   = wrap_pi(stage.f_body_yaw   + ay * wrap_pi(raw_body_yaw   - stage.f_body_yaw));
        stage.f_pelvis_yaw = wrap_pi(stage.f_pelvis_yaw + ay * wrap_pi(raw_pelvis_yaw - stage.f_pelvis_yaw));
        stage.f_head_yaw   = wrap_pi(stage.f_head_yaw   + ay * wrap_pi(raw_head_yaw   - stage.f_head_yaw));
        stage.f_head_pitch = stage.f_head_pitch + ay * (raw_head_pitch - stage.f_head_pitch);
    }
    float body_yaw   = stage.f_body_yaw;
    float pelvis_yaw = stage.f_pelvis_yaw;
    float head_yaw   = stage.f_head_yaw;
    float head_pitch = stage.f_head_pitch;

    TurnFit fit = {0};
    // Unified torso yaw drives coherent cross-fade across blouse, skirt, arms & legs
    float torso_yaw = wrap_pi(pelvis_yaw + 0.45f * limit(wrap_pi(body_yaw - pelvis_yaw), 0.70f));
    int va = 0, vb = 0, la = 0, lb = 0, ha = 0, hb = 0;
    float w_torso = 0.f, w_limb = 0.f, w_head = 0.f, front_w = 0.f;
    if (registered) {
        w_torso = eval_reg_slice_blend(torso_yaw, 0.16f, &va, &vb);
        if (va != vb && same_reg_torso_view(va, vb)) { vb = va; w_torso = 0.f; }
        w_limb  = eval_reg_slice_blend(torso_yaw, 0.12f, &la, &lb);
        w_head = select_registered_head(head_yaw, &ha, &hb, &fit);
        front_w = smooth01((cosf(torso_yaw) - 0.35f) / 0.45f);
    } else {
        w_torso = eval_quad_blend(torso_yaw, &va, &vb);
        w_limb  = eval_limb_blend(torso_yaw, &la, &lb);
        front_w = (va == 0 ? (1.f - w_torso) : 0.f) + (vb == 0 ? w_torso : 0.f);
        w_head  = eval_head_blend(head_yaw, stage.pat > .1f, &ha, &hb);
    }

    float tilt=limit(atan2f(up.x,registered ? fmaxf(.35f,up.y) : up.y),.38f);
    float shirt_scale=perspective(hip);
    Vec shirt=add(hip,(Vec){0,0,-5});
    Vec facing_dir=rotate(world[PELVIS].rot,(Vec){0,0,-1});
    float turn=atan2f(facing_dir.x,-facing_dir.z);
    if (!stage.turn_valid) {
        stage.last_turn=turn;
        stage.turn_valid=true;
    }
    float target=limit(remainderf(turn-stage.last_turn,6.2831853f)*2/fmaxf(.01f,dt),8);
    stage.last_turn=turn;
    stage.velocity+=(48*(target-stage.skirt)-11*stage.velocity)*dt;
    stage.skirt=limit(stage.skirt+stage.velocity*dt,8);
    stage.shadow_x=(int)project(hip).x;
    stage.shadow_y=(int)(camera_y+162.f*camera_zoom);
    stage.shadow_width=60-(int)limit(hip.y,16);

    face=(Layer){0};
    face_count=0;
    if (registered && registered->face_rig) step_mimic(dt);
    if (!registered && (ha == 0 || hb == 0)) update_face(dt);
    bool do_blink = (stage.pat > .1f || fabsf(remainderf(stage.time - 1.8f, 3.37f)) < .115f);

    if (registered && registered->wing.image.pixels)
        emit_wings(world, hip, torso_yaw, tilt, dt, continuous);

    // 1) Skirt (registered outfits carry skirt/shorts in their unified 2.5D body layer below)
    if (!registered) {
        if (use_param3d) {
            emit_param3d_body(&skirt_cyl, shirt, tilt, torso_yaw, pelvis_yaw, true);
        } else if (w_torso <= 0.002f || va == vb) {
            emit_skirt_view(va, shirt, tilt, shirt_scale, torso_yaw, pelvis_yaw);
        } else {
            unsigned sa = order_used;
            emit_skirt_view(va, shirt, tilt, shirt_scale, torso_yaw, pelvis_yaw);
            unsigned ea = order_used;
            emit_skirt_view(vb, shirt, tilt, shirt_scale, torso_yaw, pelvis_yaw);
            unsigned eb = order_used;
            record_xfade(sa, ea, ea, eb, w_torso);
        }
    }

    // Continuous C1 collar & head pivot registration (ZERO step jump across body turns!)
    Vec shirt_p = project(shirt);
    float ct_b = cosf(tilt), st_b = sinf(tilt);
    float byaw_c = limit(body_yaw, .82f);
    float collar_lx = use_param3d ? (sinf(body_yaw) * 12.f) : (front_w * (sinf(byaw_c) * 9.5f));
    if (registered) {
        collar_lx = (1.f - w_torso) * reg_collar_shift(va, body_yaw)
                  + w_torso * reg_collar_shift(vb, body_yaw);
    }
    float neck_seat = art->head_seat + (1.f - front_w) * (registered ? 0.f : 1.f);
    float collar_ly = art->neck_base - art->waist;
    float head_ly   = (art->neck_pivot + neck_seat) - art->waist;
    float collar_sx = shirt_p.x + shirt_scale * (ct_b * collar_lx - st_b * collar_ly);
    float collar_sy = shirt_p.y + shirt_scale * (st_b * collar_lx + ct_b * collar_ly);
    float head_sx   = shirt_p.x + shirt_scale * (ct_b * collar_lx - st_b * head_ly);
    float head_sy   = shirt_p.y + shirt_scale * (st_b * collar_lx + ct_b * head_ly);

    Vec skull = {0, 0, neck.z - 28.f};
    if (registered) {
        // In a bow the world neck may recede behind the sweater. Keep the
        // painted chin and skull crown in front of the highest collar surface.
        skull.z = shirt.z - art->collar_depth - 17.f;
    }
    float skull_sc = perspective(skull);
    skull.x = (head_sx - 240.f) / skull_sc;
    skull.y = (camera_y - head_sy) / skull_sc;

    Vec head_up = rotate(world[HEAD].rot, (Vec){0, 1, 0});
    float roll = limit(atan2f(head_up.x, registered ? fmaxf(.35f,head_up.y) : head_up.y), .45f);

    // 2) Neck and upper garment
    if (registered) {
        float jaw_sx = head_sx, jaw_sy = head_sy;
        if (registered->neck_mesh) {
            const Segment *a = &registered->views[ha].head, *b = &registered->views[hb].head;
            float dx = a->dx + w_head*(b->dx-a->dx);
            float dy = a->dy + w_head*(b->dy-a->dy);
            jaw_sx = head_sx + shirt_scale*(cosf(roll)*dx-sinf(roll)*dy);
            jaw_sy = head_sy + shirt_scale*(sinf(roll)*dx+cosf(roll)*dy);
        }
        if (w_torso <= 0.002f || va == vb) {
            emit_reg_torso_view(va, shirt, tilt, shirt_scale, torso_yaw, body_yaw, pelvis_yaw, jaw_sx, jaw_sy);
        } else {
            unsigned sa = order_used;
            emit_reg_torso_view(va, shirt, tilt, shirt_scale, torso_yaw, body_yaw, pelvis_yaw, jaw_sx, jaw_sy);
            unsigned ea = order_used;
            emit_reg_torso_view(vb, shirt, tilt, shirt_scale, torso_yaw, body_yaw, pelvis_yaw, jaw_sx, jaw_sy);
            unsigned eb = order_used;
            record_xfade(sa, ea, ea, eb, w_torso);
        }
    } else if (use_param3d) {
        Vec collar = {0, 0, shirt.z + 3.f};
        float col_sc = perspective(collar);
        collar.x = (collar_sx - 240.f) / col_sc;
        collar.y = (camera_y - collar_sy) / col_sc;
        float chin_tuck_x = head_sx + shirt_scale * sinf(roll) * 10.f;
        float chin_tuck_y = head_sy - shirt_scale * cosf(roll) * 10.f;
        float n_ang = limit(atan2f(chin_tuck_x - collar_sx, collar_sy - chin_tuck_y), .55f);
        float n_str = hypotf(collar_sx - chin_tuck_x, collar_sy - chin_tuck_y) / (art->neck_base - art->neck_top);
        paint(neck_art, collar, art->axis, art->neck_base, n_ang, shirt_scale,
              fmaxf(shirt_scale * 1.05f, n_str), 0, 0, false);
        emit_param3d_body(&shirt_cyl, shirt, tilt, torso_yaw, body_yaw, false);
    } else if (w_torso <= 0.002f || va == vb) {
        emit_shirt_view(va, shirt, tilt, shirt_scale, torso_yaw, body_yaw,
                        collar_sx, collar_sy, head_sx, head_sy, roll);
    } else {
        unsigned sa = order_used;
        emit_shirt_view(va, shirt, tilt, shirt_scale, torso_yaw, body_yaw,
                        collar_sx, collar_sy, head_sx, head_sy, roll);
        unsigned ea = order_used;
        emit_shirt_view(vb, shirt, tilt, shirt_scale, torso_yaw, body_yaw,
                        collar_sx, collar_sy, head_sx, head_sy, roll);
        unsigned eb = order_used;
        record_xfade(sa, ea, ea, eb, w_torso);
    }

    // 3) Head + Hair / Twin-tails (wide 2.5D live mesh + smooth 16-angle cross-fade)
    float head_scale = registered ? shirt_scale : perspective(neck);
    // Fast sweeps can cross an entire blend in a single frame. Fade the
    // correction out there, retaining the original blend and view order.
    float travel = continuous ? fabsf(wrap_pi(head_yaw-previous_yaw))*57.29578f : 0.f;
    field_gain = 1.f-smooth01((travel-1.f)/2.f);
    if (!registered) {
        select_head_field(ha,hb,w_head);
        update_hair(skull, roll, dt);
    } else {
        active_field = NULL;
        if (registered->hair_locks)
            step_locks(wrap_pi(head_yaw-previous_yaw), roll, dt, !continuous || dt>.15f);
    }
    if (registered) {
        if (w_head <= 0.002f || ha == hb) {
            emit_reg_head_view(&fit, ha, skull, shirt.z, roll, head_scale, head_yaw, head_pitch, do_blink);
        } else {
            unsigned sa = order_used;
            emit_reg_head_view(&fit, ha, skull, shirt.z, roll, head_scale, head_yaw, head_pitch, do_blink);
            unsigned ea = order_used;
            emit_reg_head_view(&fit, hb, skull, shirt.z, roll, head_scale, head_yaw, head_pitch, do_blink);
            unsigned eb = order_used;
            record_xfade(sa, ea, ea, eb, w_head);
        }
    } else if (w_head <= 0.002f || ha == hb) {
        emit_head_view(ha, skull, neck.z, roll, head_scale, head_yaw, head_pitch, do_blink);
    } else {
        unsigned sa = order_used;
        emit_head_view(ha, skull, neck.z, roll, head_scale, head_yaw, head_pitch, do_blink);
        unsigned ea = order_used;
        emit_head_view(hb, skull, neck.z, roll, head_scale, head_yaw, head_pitch, do_blink);
        unsigned eb = order_used;
        record_xfade(sa, ea, ea, eb, w_head);
    }

    // Smooth C1 ankle separation & chibi leg reach compression
    Vec ankles[2];
    for (int side = 0; side < 2; ++side) {
        Vec foot = world[FOOT_R + side].pos;
        float fy = (foot.y > 4.0f) ? (4.0f + (foot.y - 4.0f) * 0.52f) : foot.y;
        ankles[side] = (Vec){foot.x * 10.2f, -art->ankle_height + (fy - 1.34f) * 8.6f, foot.z * 10.f};
    }
    float adz = fabsf(ankles[0].z - ankles[1].z);
    float dx_a = ankles[1].x - ankles[0].x;
    float wz_a = 1.f - smooth01((adz - 6.f) / 10.f);
    if (wz_a > 0.001f && dx_a < 20.f && dx_a > -12.f) {
        float push_a = wz_a * smooth01((20.f - dx_a) / 20.f) * smooth01((dx_a + 12.f) / 10.f) * (20.f - dx_a) * 0.42f;
        ankles[0].x -= push_a;
        ankles[1].x += push_a;
    }

    // 4) Legs + Boots (drawn before arms so low hand poses anti-alias cleanly over thighs)
    for (int side = 0; side < 2; ++side) {
        int sign = side ? 1 : -1;
        Vec thigh = add(hip, rotate(world[PELVIS].rot, (Vec){sign * art->leg_spacing, -art->leg_start, 0.f}));
        Vec ankle = ankles[side];
        Vec d = add(ankle, mul(thigh, -1.f));
        float distance = sqrtf(dot(d, d));
        if (distance > reach) {
            ankle = add(thigh, mul(d, reach / distance));
            d = add(ankle, mul(thigh, -1.f));
            distance = reach;
        } else if (distance < 62.f && distance > 0.1f) {
            // Smooth C1 soft-knee floor down to 54px so chibi legs never jackknife
            float soft_d = 54.f + 8.f * smooth01((distance - 28.f) / 34.f);
            if (distance < soft_d) {
                ankle = add(thigh, mul(d, soft_d / distance));
                d = add(ankle, mul(thigh, -1.f));
                distance = soft_d;
            }
        }
        // Pelvis-local anatomical knee pole vector + temporal pole continuity
        Vec pole = vec_norm(rotate(world[PELVIS].rot, (Vec){sign * 0.08f, 0.16f, -1.0f}));
        Vec bend = add(pole, mul(d, -dot(d, pole) / fmaxf(1.f, dot(d, d))));
        float blen = sqrtf(dot(bend, bend));
        if (blen > 0.08f) {
            bend = mul(bend, 1.f / blen);
        } else {
            bend = stage.bend_valid[side] ? stage.prev_bend[side] : (Vec){0, 0, -1};
        }
        if (stage.bend_valid[side]) {
            if (dot(bend, stage.prev_bend[side]) < 0.f) bend = mul(bend, -1.f);
            float ab = 1.f - expf(-fmaxf(0.005f, dt) * 24.f);
            bend = vec_norm(add(stage.prev_bend[side], mul(add(bend, mul(stage.prev_bend[side], -1.f)), ab)));
        }
        stage.prev_bend[side] = bend;
        stage.bend_valid[side] = true;

        float knee_x = (distance * distance + art->thigh_length * art->thigh_length - art->shin_length * art->shin_length) / (2.f * fmaxf(1.f, distance));
        float height = sqrtf(fmaxf(0.f, art->thigh_length * art->thigh_length - knee_x * knee_x));
        Vec knee = add(add(thigh, mul(d, limit(knee_x / fmaxf(distance, 1.f), .5f))),
                       mul(bend, height));

        Vec pk = project(knee), pa = project(ankle);
        float shin_tilt = atan2f(pa.x - pk.x, fmaxf(12.f, pa.y - pk.y));
        float boot_angle = limit(-shin_tilt * 0.50f, 0.40f);

        bool same_leg = (la == lb) || (registered &&
            reg_leg_chains[la][side].image.pixels == reg_leg_chains[lb][side].image.pixels &&
            same_seg_geom(&registered->views[la].limb[side][SHOE], &registered->views[lb].limb[side][SHOE]));
        if (w_limb <= 0.002f || same_leg) {
            emit_leg_view(side, la, thigh, knee, ankle, boot_angle, shirt.z+1.f);
        } else {
            unsigned sa = order_used;
            emit_leg_view(side, la, thigh, knee, ankle, boot_angle, shirt.z+1.f);
            unsigned ea = order_used;
            emit_leg_view(side, lb, thigh, knee, ankle, boot_angle, shirt.z+1.f);
            unsigned eb = order_used;
            record_xfade(sa, ea, ea, eb, w_limb);
        }
    }

    // 5) Arms + Hands (continuous shoulder registration + crisp limb cross-fade)
    float side_lim_w = ((la & 1) ? (1.f - w_limb) : 0.f) + ((lb & 1) ? w_limb : 0.f);
    if (registered) side_lim_w = fabsf(sinf(torso_yaw));
    float tan_limit = art->front_limit + side_lim_w * (art->profile_limit - art->front_limit);
    float length_upper = hypotf(art->elbow_x - art->shoulder, art->elbow_y - art->shoulder_y);
    float length_lower = hypotf(art->wrist_x - art->elbow_x, art->wrist_y - art->elbow_y);
    float shoulder_height = art->waist - art->shoulder_y;

    for (int side = 0; side < 2; ++side) {
        int sign = side ? 1 : -1;
        int base = side ? LEFT : RIGHT;
        Vec shoulder;
        if (registered) {
            float tangent = limit(sign * art->shoulder * cosf(torso_yaw), tan_limit);
            shoulder.x = hip.x + tangent * ct_b + shoulder_height * st_b;
            shoulder.y = hip.y - tangent * st_b + shoulder_height * ct_b;
            shoulder.z = shirt.z + sign * art->shoulder * sinf(torso_yaw) - 3.f;
        } else if (use_param3d) {
            float sx3 = sign * 21.f * cosf(body_yaw);
            float sz3 = +sign * 24.f * sinf(body_yaw) - 5.f;
            shoulder = (Vec){
                hip.x + ct_b * sx3 + st_b * shoulder_height,
                hip.y - st_b * sx3 + ct_b * shoulder_height,
                hip.z + sz3
            };
        } else {
            shoulder = add(hip, rotate(chest, (Vec){sign * art->shoulder, shoulder_height, -12.f}));
            float tangent = (shoulder.x - hip.x) * cosf(tilt) - (shoulder.y - hip.y) * sinf(tilt);
            tangent = limit(tangent, tan_limit);
            if (front_w > 0.001f) {
                float sx_w = 0.78f + 0.22f * cosf(byaw_c);
                float t_front = tangent * sx_w + sinf(byaw_c) * 4.5f;
                tangent += front_w * (t_front - tangent);
            }
            shoulder.x = hip.x + tangent * cosf(tilt) + shoulder_height * sinf(tilt);
            shoulder.y = hip.y - tangent * sinf(tilt) + shoulder_height * cosf(tilt);
        }

        Vec elbow = along(shoulder, world[base + 1].pos, world[base + 3].pos, length_upper);
        Vec wrist = along(elbow, world[base + 3].pos, world[base + 5].pos, length_lower);
        retarget_chibi_arm(side, front_w, hip, neck, skull, shoulder, &elbow, &wrist,
                           length_upper, length_lower);

        // A near forearm pointing into the camera can collapse to wrist
        // width. Ease its screen length without changing the depth order.
        if (registered && registered->perspective_guard && wrist.z < elbow.z && length_lower > 0.f) {
            Vec e = project(elbow), w = project(wrist);
            float dx = w.x-e.x, dy = w.y-e.y;
            float ratio = hypotf(dx,dy)/(length_lower*perspective(wrist));
            float gain = .55f*smooth01((.68f-ratio)/.43f);
            float iw = 1.f/perspective(wrist);
            wrist.x += dx*gain*iw;
            wrist.y -= dy*gain*iw;
        }
        // A near sleeve can still be inside the hair silhouette when the
        // head turns before the shoulders. Release it gradually toward profile.
        float arm_floor = -INFINITY;
        if (registered) {
            float cov = (registered->views[ha].covers_arms ? (1.f - w_head) : 0.f)
                      + (registered->views[hb].covers_arms ? w_head : 0.f);
            float back_sh = smooth01((shoulder.z - (shirt.z - 12.f)) / 8.f);
            bool split = registered->views[ha].locks_art[HAIR_LOCK_C].image.pixels ||
                         registered->views[hb].locks_art[HAIR_LOCK_C].image.pixels;
            float rear = split ? smooth01((-cosf(head_yaw) - .35f) / .50f) : 0.f;
            // A raised near wrist may pass in front of the locks. The far
            // shoulder still receives the original depth constraint.
            float raised = smooth01(1.8f + 2.f*(wrist.y-shoulder.y)/fmaxf(1.f,length_upper));
            rear *= 1.f-raised;
            float mask_w = cov * fmaxf(back_sh, rear);
            if (mask_w > 0.01f) {
                float back_floor = shirt.z - art->collar_depth + 1.5f;
                // Blend from the nearest point of the chain instead of
                // snapping the entire arm to shoulder depth on first contact.
                float near_z = fminf(shoulder.z, fminf(elbow.z, wrist.z-2.f));
                if (split)
                    arm_floor = near_z + mask_w * (back_floor - near_z);
                else
                    arm_floor = mask_w > .85f ? back_floor :
                                shoulder.z + mask_w * (back_floor - shoulder.z);
            }
        }
        Vec axis = rotate(world[base + 5].rot, (Vec){0, -1, 0});
        Vec direction = add(mul(add(wrist, mul(elbow, -1.f)), .65f / length_lower), mul(axis, .35f));
        Vec tip = project(add(wrist, mul(direction, 15.f)));
        Vec pw = project(wrist), pe = project(elbow);
        float hand_len = hypotf(tip.x - pw.x, tip.y - pw.y);
        float hand_angle = hand_len > 2.5f ? atan2f(tip.y - pw.y, tip.x - pw.x)
                                           : atan2f(pw.y - pe.y, pw.x - pe.x);
        float hand_sc = perspective(wrist);

        bool same_arm = (la == lb) || (registered &&
            reg_arm_chains[la][side].image.pixels == reg_arm_chains[lb][side].image.pixels &&
            same_seg_geom(&registered->views[la].limb[side][HAND], &registered->views[lb].limb[side][HAND]));
        if (w_limb <= 0.002f || same_arm) {
            emit_arm_view(side, la, shoulder, elbow, wrist, tilt, hand_angle, hand_len,
                          hand_sc, ms, from, mix, true, arm_floor);
        } else {
            unsigned sa = order_used;
            emit_arm_view(side, la, shoulder, elbow, wrist, tilt, hand_angle, hand_len,
                          hand_sc, ms, from, mix, false, arm_floor);
            unsigned ea = order_used;
            emit_arm_view(side, lb, shoulder, elbow, wrist, tilt, hand_angle, hand_len,
                          hand_sc, ms, from, mix, false, arm_floor);
            unsigned eb = order_used;
            record_xfade(sa, ea, ea, eb, w_limb);
        }
        if (hands_loaded && (finger_data || hand_override[side]))
            pose_hand(side,wrist,hand_angle,torso_yaw,length_lower,arm_floor,ms,from,mix);
    }
    if (overflow) return false;
    prepare_bands();
    // Both workers read the same immutable pose and own disjoint rows.
#ifdef ESP_PLATFORM
    xSemaphoreGive(ready);
    render_rows(0);
    xSemaphoreTake(finished,portMAX_DELAY);
#else
    render_rows(0);
    render_rows(1);
#endif
    return true;
}
