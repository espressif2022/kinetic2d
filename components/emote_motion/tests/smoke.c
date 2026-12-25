#include "emote_motion.h"
#include "emote_motion/em_vector.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>
int main(void)
{
    em_canvas_t *a=em_canvas_create(64,64),*b=em_canvas_create(64,64);assert(a&&b);
    em_canvas_destroy(a);
    uint16_t pixels[64*64]={0};assert(em_canvas_render(b,pixels,64)==ESP_OK);
    em_vg_begin(pixels,64,64,64);em_vg_path_begin();em_vg_ellipse(32,32,20,20);em_vg_fill(0xffff,255);
    assert(pixels[32*64+32]==0xffff&&pixels[0]==0);
    memset(pixels,0,sizeof(pixels));assert(em_canvas_begin_vector_frame(b,pixels,64)==ESP_OK);
    em_vg_path_begin();
    em_vg_move_to(8,8);em_vg_line_to(56,8);em_vg_line_to(56,56);em_vg_line_to(8,56);
    em_vg_move_to(20,20);em_vg_line_to(20,44);em_vg_line_to(44,44);em_vg_line_to(44,20);
    em_vg_fill(0xffff,255);assert(pixels[12*64+12]==0xffff&&pixels[32*64+32]==0);
    em_vg_reset_stats();em_vg_path_begin();em_vg_move_to(1,1);
    for(int i=0;i<EM_VG_MAX_EDGES+4;i++)em_vg_line_to(i%2?2:1,i%2?2:1);
    assert(em_vg_get_stats().overflows>0);em_canvas_end_frame(b);
    /* Verify em_vg_begin_area honors clip_area and non-zero buf_area across tiles. */
    uint16_t clipped[64*64]={0};
    em_area_t buf_area={0,0,64,64},clip_area={20,20,44,44};
    em_vg_begin_area(clipped,64,&buf_area,&clip_area,false);
    em_vg_path_begin();em_vg_ellipse(32,32,24,24);em_vg_fill(0xffff,255);
    assert(clipped[32*64+32]==0xffff&&clipped[10*64+32]==0&&clipped[32*64+10]==0);
    assert(em_canvas_render(b,pixels,63)==ESP_ERR_INVALID_ARG);
    em_canvas_destroy(b);return 0;
}
