/* SPDX-License-Identifier: Apache-2.0 */
#include "emote_motion.h"
#include "emote_motion/em_vector.h"
#include "emote_motion/core/runtime/em_core_priv.h"
#include "emote_motion/core/display/em_refr_priv.h"
#include "emote_motion/core/draw/em_blend_priv.h"
#include "emote_motion/widget/img/em_img_dec_priv.h"
#include "esp_timer.h"
#include <stdlib.h>
struct em_canvas {
    em_core_context_t core;
    em_disp_t *display;
    em_draw_ctx_t frame;
    unsigned width,height;
    bool decoder_ready,frame_ready;
    uint16_t unused;
};
static unsigned decoder_users;
em_canvas_t *em_canvas_create(unsigned w,unsigned h)
{
    if(!w||w>512||!h||h>32767)return NULL;
    em_canvas_t *c=calloc(1,sizeof(*c));if(!c)return NULL;
    c->width=w;c->height=h;em_timer_mgr_init(&c->core.timer_mgr,30);
    if(!decoder_users&&em_image_decoder_init()!=ESP_OK)goto fail;
    ++decoder_users;c->decoder_ready=true;
    em_disp_config_t cfg={.h_res=w,.v_res=h,.buffers={.buf1=&c->unused,.buf_pixels=1}};
    c->display=em_disp_add(&c->core,&cfg);if(!c->display)goto fail;
    return c;
fail:em_canvas_destroy(c);return NULL;
}
void em_canvas_destroy(em_canvas_t *c)
{
    if(!c)return;
    if(c->display){em_disp_delete_children(c->display);em_disp_del(c->display);free(c->display);}
    em_timer_mgr_deinit(&c->core.timer_mgr);
    if(c->decoder_ready&&!--decoder_users)em_image_decoder_deinit();
    free(c);
}
em_disp_t *em_canvas_display(em_canvas_t *c){return c?c->display:NULL;}
esp_err_t em_canvas_begin_frame(em_canvas_t *c,uint16_t *pixels,size_t stride)
{
    if(!c||!pixels||stride<c->width||stride>INT16_MAX)return ESP_ERR_INVALID_ARG;
    em_refr_update_layout_dirty(c->display);
    c->frame=(em_draw_ctx_t){.buf=pixels,.buf_area={0,0,c->width,c->height},.clip_area={0,0,c->width,c->height},.stride=stride};
    c->frame_ready=true;return ESP_OK;
}
esp_err_t em_canvas_draw_object(em_canvas_t *c,em_obj_t *obj)
{
    if(!c||!c->frame_ready||!obj)return ESP_ERR_INVALID_ARG;
    if(!obj->state.is_visible||!obj->vfunc.draw)return ESP_OK;
    return obj->vfunc.draw(obj,&c->frame);
}
esp_err_t em_canvas_begin_vector_frame(em_canvas_t *c,uint16_t *pixels,size_t stride)
{
    if(!c||c->width>EM_VG_MAX_WIDTH)return ESP_ERR_INVALID_ARG;
    esp_err_t result=em_canvas_begin_frame(c,pixels,stride);
    if(result==ESP_OK)em_vg_begin_area((uint16_t *)c->frame.buf,(size_t)c->frame.stride,&c->frame.buf_area,&c->frame.clip_area,c->frame.swap);
    return result;
}
esp_err_t em_canvas_sync_vector_priv(em_canvas_t *c)
{
    if(!c||!c->frame_ready||c->width>EM_VG_MAX_WIDTH)return ESP_ERR_INVALID_ARG;
    em_vg_begin_area((uint16_t *)c->frame.buf,(size_t)c->frame.stride,&c->frame.buf_area,&c->frame.clip_area,c->frame.swap);
    return ESP_OK;
}
void em_canvas_end_frame(em_canvas_t *c)
{if(c){c->frame_ready=false;c->display->dirty.count=0;}}
esp_err_t em_canvas_render(em_canvas_t *c,uint16_t *pixels,size_t stride)
{
    esp_err_t result=em_canvas_begin_frame(c,pixels,stride);if(result!=ESP_OK)return result;
    for(em_obj_child_t *child=c->display->child_list;child;child=child->next){
        result=em_canvas_draw_object(c,child->src);if(result!=ESP_OK)break;
    }
    em_canvas_end_frame(c);return result;
}
#ifdef ESP_PLATFORM
#include "esp_attr.h"
#define EM_CANVAS_IRAM IRAM_ATTR
#else
#define EM_CANVAS_IRAM
#endif

void EM_CANVAS_IRAM em_rgb565_fill(uint16_t *p,uint16_t c,size_t n){em_sw_blend_fill(p,c,n);}
uint16_t EM_CANVAS_IRAM em_rgb565_mix(uint16_t fg,uint16_t bg,uint8_t a)
{return em_blend_color_mix8((em_color_t){.full=fg},(em_color_t){.full=bg},a,false).full;}
int64_t em_clock_us(void){return esp_timer_get_time();}
