/* Host-only live stage. All pose, prop, turn and IK work uses the device renderer. */
#include "stage_assets.h"
#include "stage_dance.h"
#include "stage_fx.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <jpeglib.h>
#include <png.h>

static uint16_t bg[3][480*480], frame[480*480];
static stage_ems1_t *rig;
static stage_dance_t dance;
static stage_fx_state_t fx;
static float clock_s, pat, flare, aim_x, aim_y, aim, yaw, crossfade;
static int last_scene;
static uint16_t old_bg[480*480];
static bool dragging, returning;
static float breath;

static void *load(const char *path, size_t *length) {
    FILE *f = fopen(path, "rb");
    assert(f && !fseek(f, 0, SEEK_END));
    *length = ftell(f);
    rewind(f);
    void *bytes = malloc(*length);
    assert(bytes && fread(bytes, 1, *length, f) == *length);
    fclose(f);
    return bytes;
}

static void load_set(const char *path, uint16_t *dst) {
    png_image image = {.version = PNG_IMAGE_VERSION};
    assert(png_image_begin_read_from_file(&image, path));
    image.format = PNG_FORMAT_RGB;
    unsigned char *rgb = malloc(PNG_IMAGE_SIZE(image));
    assert(rgb && png_image_finish_read(&image, NULL, rgb, 0, NULL));
    for (unsigned y=0; y<480; y++) for (unsigned x=0; x<480; x++) {
        unsigned r=0,g=0,b=0;
        for (unsigned j=0; j<3; j++) for (unsigned i=0; i<3; i++) {
            unsigned px = (6*x+2*i+1)*image.width/2880;
            unsigned py = (6*y+2*j+1)*image.height/2880;
            const unsigned char *p = rgb + (py*image.width+px)*3;
            r+=p[0]; g+=p[1]; b+=p[2];
        }
        *dst++ = ((r/72)<<11) | ((g/36)<<5) | (b/72);
    }
    free(rgb);
    png_image_free(&image);
}

void studio_open(void) {
    size_t n;
    uint8_t *raw = load("wardrobe/live_stage.bg", &n);
    assert(stage_asset_inflate(raw+8, n-8, (uint8_t *)bg[0], sizeof(bg[0])));
    free(raw);
    load_set("host/art/rooftop.png", bg[1]);
    load_set("host/art/coast.png", bg[2]);
    raw = load("wardrobe/tianyi_live.ems1", &n);
    rig = stage_ems1_open(raw, n);
    assert(rig);
    stage_dance_init(&dance, 123);
}

static void change_scene(int scene) {
    if (scene == last_scene) return;
    memcpy(old_bg, bg[last_scene], sizeof(old_bg));
    crossfade = .42f;
    last_scene = scene;
    dance.scene = scene;
    stage_dance_request(&dance, scene == 1 ? STAGE_JUMP : scene == 2 ? STAGE_LISTEN : STAGE_WAVE);
}

static void tap(float x, float y) {
    float mx, my;
    if (stage_ems1_part_center(rig, "held_l", &mx, &my) && hypotf(mx-x, my-y)<32) {
        dance.requested_mic = (dance.requested_mic+1)%3;
    } else if (y<212 && fabsf(x - fx.actor_x)<78) {
        pat = 1.5f;
        stage_dance_request(&dance, STAGE_HEART);
    } else if (fabsf(x - fx.actor_x)>98) {
        stage_dance_request(&dance, y>300 ? STAGE_WALK : STAGE_WAVE);
    } else stage_dance_request(&dance, STAGE_LISTEN);
}

static void ambience(float t) {
    if (crossfade > 0) {
        int a = (int)(32*crossfade/.42f);
        for (int i=0; i<480*480; ++i) {
            unsigned src=old_bg[i], dst=frame[i];
            unsigned rb = ((src&0xf81f)*a + (dst&0xf81f)*(32-a)) >> 5;
            unsigned g = ((src&0x7e0)*a + (dst&0x7e0)*(32-a)) >> 5;
            frame[i]=(rb&0xf81f)|(g&0x7e0);
        }
    }
    if (dance.scene==1) {
        for (int i=0; i<9; ++i) {
            int h = (int)(4+10*fx.beat+4*sinf(t*7+i*.88f));
            for (int y=0; y<h; ++y) for(int x=0; x<3; ++x) {
                int pos=(275-y*2)*480+5+i*5+x;
                frame[pos]=frame[(275-y*2)*480+479-pos%480]=y<7 ? 0x2f7f : 0xfb7d;
            }
        }
    } else if (dance.scene==2) {
        for (int i=0; i<20; ++i) {
            float p=fmodf(t*(.06f+.011f*(i%4))+.113f*i,1);
            int x=26+(i*89)%424+21*sinf(t*1.33f+i)+8*sinf(9*p);
            int y=(int)(p*360)+28;
            int tilt=sin(t*3+i)>0 ? 1:-1;
            for(int j=-2;j<=2;j++) {
                int k=(y+tilt*j/2)*480+x+j;
                frame[k]=0xff5c; frame[k+480]=0xfaef;
            }
        }
    }
}

const char *studio_action(void) { return dance.action ? dance.action : "idle"; }
const char *studio_pending(void) { return dance.requested ? dance.requested : ""; }
int studio_mic(void) { return dance.mic | (dance.requested_mic<<8); }
float studio_yaw(void) { return yaw; }
float studio_time(void) { return clock_s; }

const uint16_t *studio_frame(float dt, int scene, int mic, int cue, int gesture, float x, float y) {
    change_scene(scene);
    if (mic >= 0) dance.requested_mic=mic;
    if (cue) stage_dance_request(&dance, cue);
    if (gesture==1) tap(x,y);
    if (gesture==2) { dragging=true; yaw=x; }
    if (gesture==3) { dragging=false; returning=true; }
    if (gesture==4 || gesture==1) {
        aim=1; aim_x=fmaxf(-1,fminf(1,(x-240)/152)); aim_y=fmaxf(-1,fminf(1,(y-165)/155));
    }
    const float beats = clock_s*2;
    const int bar = (int)beats/4;
    const float level = dance.scene==1 ? .83f : dance.scene==2 ? .32f : (bar%8<4 ? .38f:.65f);
    stage_dance_input_t in = {
        .active=true, .level=level, .period_blocks=50, .beat_phase=beats-floorf(beats),
        .beat_index=(uint32_t)beats, .confidence=1,
    };
    unsigned prev=dance.mic;
    float step=stage_dance_step(&dance,rig,&in,dt);
    if (dance.mic!=prev) flare=.8f;
    if (!strcmp(studio_action(),"idol_mic_sing")) {
        float note=fmaxf(0,sinf(6.2832f*beats+.4f));
        stage_ems1_override_channel(rig,"mouth_open",.07f+.46f*note,.7f);
    }
    breath += dt*(1.7f+.36f*level);
    float attention = stage_ems1_channel_value(rig,"held_l_release")>.1f ? 0:aim;
    stage_ems1_override_channel(rig,"gaze_x",aim_x,attention);
    stage_ems1_override_channel(rig,"gaze_y",aim_y,attention);
    stage_ems1_override_channel(rig,"roll",4*aim_x,attention*.55f);
    stage_ems1_override_channel(rig,"head_y",1.5f*sinf(breath)+2*fx.beat,.22f);
    stage_ems1_override_channel(rig,"wink_r",1,pat>1.08f ? sinf((1.5f-pat)*7.48f):0);
    assert(stage_ems1_step(rig,step));
    stage_ems1_camera(rig,!dragging,dt);
    fx.actor_x=240+stage_ems1_channel_value(rig,"stage_x");
    fx.beat=dance.beat_env; fx.bt_level=level; fx.spotlight_s=flare;
    stage_fx_draw_backdrop(frame,bg[scene],clock_s,&fx);
    ambience(clock_s);
    float target=stage_ems1_channel_value(rig,"stage_yaw");
    if (!dragging) {
        float diff=remainderf(target-yaw,360);
        if (!returning || fabsf(diff)<2) { yaw=target; returning=false; }
        else yaw+=diff*(1-expf(-12*dt));
    }
    assert(stage_ems1_render_yaw(rig,frame,480,480,240,268,yaw,dragging));
    stage_fx_draw_live_star(frame,rig);
    if (pat>0) stage_fx_draw_pat_sparkles(frame,240,168,1.5f-pat);
    if (flare>0) {
        float mx,my;
        if(stage_ems1_part_center(rig,"held_l",&mx,&my))
            stage_fx_draw_pat_sparkles(frame,(int)mx,(int)my,(.8f-flare)*2.3f);
    }
    stage_fx_draw_foreground(frame,clock_s,fx.actor_x,268,&fx);
    aim=fmaxf(0,aim-1.25f*dt); pat=fmaxf(0,pat-dt); flare=fmaxf(0,flare-dt);
    crossfade=fmaxf(0,crossfade-dt);
    clock_s+=dt;
    return frame;
}

unsigned long studio_jpeg(unsigned char **out) {
    struct jpeg_compress_struct c;
    struct jpeg_error_mgr err;
    c.err=jpeg_std_error(&err);
    jpeg_create_compress(&c);
    unsigned long size=0;
    *out=NULL;
    jpeg_mem_dest(&c,out,&size);
    c.image_width=c.image_height=480; c.input_components=3; c.in_color_space=JCS_RGB;
    jpeg_set_defaults(&c);
    jpeg_set_quality(&c,92,TRUE);
    jpeg_start_compress(&c,TRUE);
    while(c.next_scanline<480) {
        JSAMPLE row[480*3], *p=row;
        for(int x=0;x<480;++x) {
            uint16_t v=frame[c.next_scanline*480+x];
            *p++=(v>>11)*255/31; *p++=((v>>5)&63)*255/63; *p++=(v&31)*255/31;
        }
        JSAMPROW rows[]={row};
        jpeg_write_scanlines(&c,rows,1);
    }
    jpeg_finish_compress(&c);
    jpeg_destroy_compress(&c);
    return size;
}
void studio_free(void *p) { free(p); }
