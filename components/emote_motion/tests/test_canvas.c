/* SPDX-License-Identifier: Apache-2.0 */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <string.h>
#include "emote_motion/widget/em_motion_scene.h"
#include "emote_motion/widget/img/em_img_dec_priv.h"
#include "emote_motion/core/runtime/em_core_priv.h"
#include "emote_motion/core/display/em_refr_priv.h"

static void pixel_clip_test(void)
{
    em_core_context_t core={0};em_timer_mgr_init(&core.timer_mgr,30);
    assert(em_image_decoder_init()==ESP_OK);
    em_disp_config_t cfg={.h_res=12,.v_res=10};
    em_disp_t *disp=em_disp_add(&core,&cfg);assert(disp);
    em_obj_t *obj=em_mesh_img_create(disp);assert(obj);
    _Alignas(2) uint8_t tex[]={255,255,128};
    em_image_dsc_t img={.header={.magic=0x19,.cf=EM_COLOR_FORMAT_RGB565A8,.w=1,.h=1,.stride=2},.data=tex,.data_size=3};
    assert(em_mesh_img_set_src(obj,&img)==ESP_OK);
    em_mesh_img_point_q8_t pts[]={{0,0},{12*256,0},{0,10*256},{12*256,10*256}};
    assert(em_mesh_img_set_points_q8(obj,pts,4)==ESP_OK);
    assert(em_obj_align(obj,EM_ALIGN_TOP_LEFT,0,0)==ESP_OK);
    em_refr_update_layout_dirty(disp);
    uint16_t baseline[10*15],actual[10*15],chunks[10*15],workspace[20];
    for(int i=0;i<150;i++)baseline[i]=actual[i]=chunks[i]=(uint16_t)(0x1000+i);
    for(int i=0;i<20;i++)workspace[i]=0x5aa5;
    em_draw_ctx_t draw={.buf=baseline,.buf_area={0,0,12,10},.clip_area={0,0,12,10},.stride=15};
    assert(obj->vfunc.draw(obj,&draw)==ESP_OK);
    uint8_t coverage[4*7];memset(coverage,0xa5,sizeof(coverage));
    for(int y=0;y<4;y++)for(int x=0;x<4;x++)coverage[y*7+x]=x==0?0:x==1?128:255;
    em_mesh_img_clip_t clip={.coverage=coverage,.coverage_bytes=sizeof(coverage),.width=4,.height=4,.stride=7,
        .x=3,.y=3,.workspace=workspace+2,.workspace_pixels=16};
    assert(em_mesh_img_set_clip(obj,&clip)==ESP_OK);
    em_mesh_img_clip_t invalid=clip;invalid.stride=3;
    assert(em_mesh_img_set_clip(obj,&invalid)==ESP_ERR_INVALID_ARG);
    draw.buf=actual;assert(obj->vfunc.draw(obj,&draw)==ESP_OK);
    for(int y=0;y<10;y++)for(int x=0;x<15;x++) {
        size_t i=y*15+x;uint16_t background=(uint16_t)(0x1000+i);
        if(y>=3&&y<7&&x>=3&&x<7) {
            if(x==3)assert(actual[i]==background);
            else if(x>=5)assert(actual[i]==baseline[i]);
            else {
                /* Independent per-channel oracle: source alpha is already in
                 * baseline; the clip contributes a second half-opacity mix. */
                int shifts[]={11,5,0},maxima[]={31,63,31};
                for(int ch=0;ch<3;ch++) {
                    int a=(baseline[i]>>shifts[ch])&maxima[ch],b=(background>>shifts[ch])&maxima[ch];
                    int expected=(a*128+b*127+127)/255;
                    int got=(actual[i]>>shifts[ch])&maxima[ch];assert(abs(got-expected)<=1);
                }
            }
        } else assert(actual[i]==background);
    }
    /* Non-zero destination origin, padded destination stride, split draw tiles. */
    for(int tile=0;tile<2;tile++) {
        int y=tile*5;draw.buf=chunks+y*15;draw.buf_area=(em_area_t){0,y,12,y+5};draw.clip_area=draw.buf_area;
        assert(obj->vfunc.draw(obj,&draw)==ESP_OK);
    }
    assert(!memcmp(actual,chunks,sizeof(actual)));
    assert(workspace[0]==0x5aa5&&workspace[1]==0x5aa5&&workspace[18]==0x5aa5&&workspace[19]==0x5aa5);
    /* Negative mask origin clips safely to the viewport. */
    clip.x=-2;clip.y=-2;assert(em_mesh_img_set_clip(obj,&clip)==ESP_OK);
    draw.buf=actual;draw.buf_area=(em_area_t){0,0,12,10};draw.clip_area=draw.buf_area;
    assert(obj->vfunc.draw(obj,&draw)==ESP_OK);
    /* Change grid after enabling fill. The maximum byte-sized column count
     * needs 512 perimeter entries and must reset its final control point. */
    assert(em_mesh_img_set_clip(obj,NULL)==ESP_OK);
    assert(em_mesh_img_set_scanline_fill(obj,true,(em_color_t){.full=0xf800})==ESP_OK);
    assert(em_mesh_img_set_grid(obj,255,1)==ESP_OK);
    em_mesh_img_point_q8_t strip[512];
    for (int x=0;x<256;++x) {
        strip[x]=(em_mesh_img_point_q8_t){x*12,0};
        strip[256+x]=(em_mesh_img_point_q8_t){x*12,10*256};
    }
    assert(em_mesh_img_set_points_q8(obj,strip,512)==ESP_OK);
    em_refr_update_layout_dirty(disp);
    memset(actual,0,sizeof(actual));
    assert(obj->vfunc.draw(obj,&draw)==ESP_OK);
    assert(actual[5*15+5]==0xf800);
    assert(em_mesh_img_set_scanline_fill(obj,false,(em_color_t){0})==ESP_OK);
    em_disp_delete_children(disp);em_disp_del(disp);free(disp);
    em_timer_mgr_deinit(&core.timer_mgr);em_image_decoder_deinit();
    puts("pixel oracle: source alpha x clip coverage, padded strides, chunks and guards: PASS");
}

static void pose_test(void)
{
    em_core_context_t core={0};em_timer_mgr_init(&core.timer_mgr,30);assert(em_image_decoder_init()==ESP_OK);
    em_disp_config_t cfg={.h_res=64,.v_res=64};em_disp_t *disp=em_disp_add(&core,&cfg);assert(disp);
    const char *names[]={"a","b","c","d","e","f","g"};
    int16_t rest[]={16,32,22,16,42,16,48,32,42,48,22,48,16,32};
    em_motion_meta_t meta={.version=EM_MOTION_SCENE_SCHEMA_VERSION,.viewbox_w=64,.viewbox_h=64};
    em_motion_layout_t layout={.stroke_width=1,.timer_period_ms=33,.damping_div=4};
    em_motion_segment_t segment={.kind=EM_MOTION_SEG_BEZIER_FILL,.joint_count=7};
    em_motion_pose_t pose={.coords=rest};em_motion_action_step_t step={.hold_ticks=2,.facing=1};
    em_motion_action_t action={.steps=&step,.step_count=1,.loop=true};
    em_motion_asset_t asset={.meta=&meta,.joint_names=names,.joint_count=7,.segments=&segment,.segment_count=1,
        .layout=&layout,.poses=&pose,.pose_count=1,.actions=&action,.action_count=1};
    em_motion_player_t player={0};assert(em_motion_player_init_external(&player,disp,&asset)==ESP_OK);
    assert(player.motion.timer==NULL);
    em_mesh_img_point_q8_t points[7];for(int i=0;i<7;i++)points[i]=(em_mesh_img_point_q8_t){rest[i*2]*256,rest[i*2+1]*256};
    assert(em_motion_player_commit_q8(&player,points,7)==ESP_OK);
    em_mesh_img_point_q8_t before,after;assert(em_mesh_img_get_point_q8(player.seg_objs[0],0,&before)==ESP_OK);
    for(int i=0;i<7;i++)points[i].x_q8+=64;
    assert(em_motion_player_commit_q8(&player,points,7)==ESP_OK);
    assert(em_mesh_img_get_point_q8(player.seg_objs[0],0,&after)==ESP_OK);
    assert(after.x_q8-before.x_q8==64);
    assert(em_motion_player_commit_q8(&player,points,6)==ESP_ERR_INVALID_ARG);
    em_motion_player_deinit(&player);
    /* An external solid capsule now uses coverage, but the legacy global
     * color setter must still update its visible scanline color. */
    segment.kind=EM_MOTION_SEG_CAPSULE;segment.joint_b=1;segment.stroke_width=8;
    assert(em_motion_player_init_external(&player,disp,&asset)==ESP_OK);
    assert(em_motion_player_commit_q8(&player,points,7)==ESP_OK);
    assert(em_motion_player_set_color(&player,EM_COLOR_HEX(0xff0000))==ESP_OK);
    em_refr_update_layout_dirty(disp);
    uint16_t image[64*64]={0};em_draw_ctx_t draw={.buf=image,.buf_area={0,0,64,64},.clip_area={0,0,64,64},.stride=64};
    assert(player.seg_objs[0]->vfunc.draw(player.seg_objs[0],&draw)==ESP_OK);
    assert(image[24*64+19]==0xf800);
    em_motion_player_deinit(&player);segment.kind=EM_MOTION_SEG_BEZIER_FILL;
    memset(&player,0,sizeof(player));assert(em_motion_player_init(&player,disp,&asset)==ESP_OK);
    assert(player.motion.timer!=NULL);assert(em_motion_player_sync(&player)==ESP_OK);
    em_motion_player_deinit(&player);em_disp_del(disp);free(disp);
    em_timer_mgr_deinit(&core.timer_mgr);em_image_decoder_deinit();
    puts("external drive has no timer; quarter-pixel geometry survives; legacy playback: PASS");
}

static void subpixel_origin_test(void)
{
    em_core_context_t core={0};em_timer_mgr_init(&core.timer_mgr,30);
    assert(em_image_decoder_init()==ESP_OK);
    em_disp_config_t cfg={.h_res=16,.v_res=16};
    em_disp_t *disp=em_disp_add(&core,&cfg);assert(disp);
    em_obj_t *obj=em_mesh_img_create(disp);assert(obj);
    _Alignas(2) uint8_t tex[]={255,255,255};
    em_image_dsc_t img={.header={.magic=0x19,.cf=EM_COLOR_FORMAT_RGB565A8,.w=1,.h=1,.stride=2},.data=tex,.data_size=3};
    assert(em_mesh_img_set_src(obj,&img)==ESP_OK);
    assert(em_mesh_img_set_aa_inward(obj,true)==ESP_OK);
    assert(em_mesh_img_set_subpixel_origin(obj,true)==ESP_OK);
    /* Shift a 4x4 quad right by +0.75 px (x=4.75..8.75). Floored bbox x is 4. */
    em_mesh_img_point_q8_t pts[]={
        {4*256+192,4*256},{8*256+192,4*256},
        {4*256+192,8*256},{8*256+192,8*256}
    };
    assert(em_mesh_img_set_points_q8(obj,pts,4)==ESP_OK);
    assert(em_obj_align(obj,EM_ALIGN_TOP_LEFT,4,4)==ESP_OK);
    em_refr_update_layout_dirty(disp);
    uint16_t buf[16*16]={0};
    em_draw_ctx_t draw={.buf=buf,.buf_area={0,0,16,16},.clip_area={0,0,16,16},.stride=16};
    assert(obj->vfunc.draw(obj,&draw)==ESP_OK);
    /* Pixel x=4 (center 4.5) is outside x=[4.75, 8.75], x=6 is full interior, x=8 (center 8.5) is inside. */
    assert(buf[6*16+4]==0x0000);
    assert(buf[6*16+6]==0xffff);
    assert(buf[6*16+8]!=0x0000);
    /* Legacy integer-snapped origin shifts x=[4.75, 8.75] to [4.0, 8.0], flipping x=4 inside and x=8 outside. */
    assert(em_mesh_img_set_subpixel_origin(obj,false)==ESP_OK);
    memset(buf,0,sizeof(buf));
    assert(obj->vfunc.draw(obj,&draw)==ESP_OK);
    assert(buf[6*16+4]!=0x0000);
    assert(buf[6*16+8]==0x0000);
    em_disp_delete_children(disp);em_disp_del(disp);free(disp);
    em_timer_mgr_deinit(&core.timer_mgr);em_image_decoder_deinit();
    puts("subpixel origin preserves Q8 fractional placement: PASS");
}

static void subpixel_rest_grid_test(void)
{
    em_core_context_t core={0};em_timer_mgr_init(&core.timer_mgr,30);
    assert(em_image_decoder_init()==ESP_OK);
    em_disp_config_t cfg={.h_res=16,.v_res=16};
    em_disp_t *disp=em_disp_add(&core,&cfg);assert(disp);
    em_obj_t *obj=em_mesh_img_create(disp);assert(obj);
    _Alignas(2) uint8_t tex[10*10*3]={0};
    em_image_dsc_t img={.header={.magic=0x19,.cf=EM_COLOR_FORMAT_RGB565A8,.w=10,.h=10,.stride=20},.data=tex,.data_size=sizeof(tex)};
    assert(em_mesh_img_set_src(obj,&img)==ESP_OK);
    assert(em_mesh_img_set_grid(obj,3,4)==ESP_OK);
    em_mesh_img_point_q8_t p={0};
    assert(em_mesh_img_get_point_q8(obj,5,&p)==ESP_OK);
    assert(p.x_q8==768);
    assert(p.y_q8==576);
    em_disp_delete_children(disp);em_disp_del(disp);free(disp);
    em_timer_mgr_deinit(&core.timer_mgr);em_image_decoder_deinit();
    puts("mesh grid rest points preserve Q8 subpixel spacing: PASS");
}

static void bilinear_toggle_test(void)
{
    em_core_context_t core={0};em_timer_mgr_init(&core.timer_mgr,30);
    assert(em_image_decoder_init()==ESP_OK);
    em_disp_config_t cfg={.h_res=16,.v_res=16};
    em_disp_t *disp=em_disp_add(&core,&cfg);assert(disp);
    em_obj_t *obj=em_mesh_img_create(disp);assert(obj);
    /* 2x2 texture: left col black (0x0000), right col white (0xffff), full alpha. */
    _Alignas(2) uint16_t tex_rgb[4]={0x0000,0xffff,0x0000,0xffff};
    _Alignas(2) uint8_t tex[4*3];
    memcpy(tex,tex_rgb,8);
    memset(tex+8,0xff,4);
    em_image_dsc_t img={.header={.magic=0x19,.cf=EM_COLOR_FORMAT_RGB565A8,.w=2,.h=2,.stride=4},.data=tex,.data_size=sizeof(tex)};
    assert(em_mesh_img_set_src(obj,&img)==ESP_OK);
    assert(em_mesh_img_set_aa_inward(obj,true)==ESP_OK);
    em_mesh_img_point_q8_t pts[4]={{0,0},{12<<8,0},{0,12<<8},{12<<8,12<<8}};
    assert(em_mesh_img_set_points_q8(obj,pts,4)==ESP_OK);
    em_obj_align(obj,EM_ALIGN_TOP_LEFT,2,2);
    uint16_t buf[16*16]={0};
    em_draw_ctx_t draw={.buf=buf,.buf_area={0,0,16,16},.clip_area={0,0,16,16},.stride=16};
    /* Default (bilinear=false): nearest neighbor snaps center x=7 to 0x0000 or 0xffff, never mid-gray. */
    assert(obj->vfunc.draw(obj,&draw)==ESP_OK);
    uint16_t mid_nn=buf[8*16+7];
    assert(mid_nn==0x0000||mid_nn==0xffff);
    /* Dynamic toggle bilinear=true produces interpolated gray at x=7..8. */
    assert(em_mesh_img_set_bilinear(obj,true)==ESP_OK);
    memset(buf,0,sizeof(buf));
    assert(obj->vfunc.draw(obj,&draw)==ESP_OK);
    uint16_t mid_bilerp=buf[8*16+8];
    assert(mid_bilerp!=0x0000&&mid_bilerp!=0xffff);
    em_disp_delete_children(disp);em_disp_del(disp);free(disp);
    em_timer_mgr_deinit(&core.timer_mgr);em_image_decoder_deinit();
    puts("mesh_img dynamic bilinear toggle: PASS");
}

int main(void){pixel_clip_test();pose_test();subpixel_origin_test();subpixel_rest_grid_test();bilinear_toggle_test();return 0;}
