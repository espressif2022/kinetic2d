/* SPDX-License-Identifier: Apache-2.0 */
/* External poses keep Q8 through canvas mapping and curve tessellation.
 * Legacy integer animation and tessellation paths remain unchanged. */
#include <math.h>
#include <stddef.h>
#include "emote_motion/widget/motion/em_motion_player_priv.h"

typedef struct { float x,y; } point_t;
static point_t cubic(point_t a,point_t b,point_t c,point_t d,float t)
{
    float u=1-t;
    return (point_t){u*u*u*a.x+3*u*u*t*b.x+3*u*t*t*c.x+t*t*t*d.x,
                     u*u*u*a.y+3*u*u*t*b.y+3*u*t*t*c.y+t*t*t*d.y};
}
static point_t curve(const point_t *p,int n,float t)
{
    int k=(n-1)/3, j=(int)(t*k);
    if (j>=k) j=k-1;
    return cubic(p[j*3],p[j*3+1],p[j*3+2],p[j*3+3],t*k-j);
}
static point_t tangent(const point_t *p,int n,float t)
{
    int k=(n-1)/3,j=(int)(t*k);if(j>=k)j=k-1;
    const point_t *c=&p[j*3];float v=t*k-j,u=1-v;
    return (point_t){3*(u*u*(c[1].x-c[0].x)+2*u*v*(c[2].x-c[1].x)+v*v*(c[3].x-c[2].x)),
                     3*(u*u*(c[1].y-c[0].y)+2*u*v*(c[2].y-c[1].y)+v*v*(c[3].y-c[2].y))};
}
static void put(em_mesh_img_point_q8_t *p,float x,float y)
{ p->x_q8=(int32_t)lroundf(x*256); p->y_q8=(int32_t)lroundf(y*256); }

esp_err_t em_motion_player_commit_q8(em_motion_player_t *p,
                                     const em_mesh_img_point_q8_t *pose,size_t count)
{
    if (!p || !p->external_drive || !p->scene.asset || !p->scratch || !pose ||
        count!=p->scene.asset->joint_count) return ESP_ERR_INVALID_ARG;
    const em_motion_asset_t *a=p->scene.asset;
    float scale=fminf((float)p->canvas_w/a->meta->viewbox_w,
                      (float)p->canvas_h/a->meta->viewbox_h);
    float ox=p->canvas_x+(p->canvas_w-a->meta->viewbox_w*scale)*0.5f-a->meta->viewbox_x*scale;
    float oy=p->canvas_y+(p->canvas_h-a->meta->viewbox_h*scale)*0.5f-a->meta->viewbox_y*scale;
    /* Reject unreasonable coordinates before modifying any mesh. */
    for (size_t i=0;i<count;i++) {
        float x=ox+pose[i].x_q8*(scale/256), y=oy+pose[i].y_q8*(scale/256);
        if (!isfinite(x)||!isfinite(y)||fabsf(x)>16000||fabsf(y)>16000)
            return ESP_ERR_INVALID_ARG;
    }
    em_motion_player_runtime_scratch_t *s=p->scratch;
    em_mesh_img_point_q8_t *v=s->external_mesh;
    for (unsigned seg=0;seg<a->segment_count;seg++) {
        const em_motion_segment_t *g=&a->segments[seg];
        em_obj_t *obj=p->seg_objs[seg];
        bool visible=em_motion_player_segment_layer_visible(p,g);
        if (!visible) { em_obj_set_visible(obj,false); continue; }
        point_t c[EM_MOTION_SCENE_MAX_SEG_CTRL_POINTS];
        int n=g->joint_count;
        if (g->kind==EM_MOTION_SEG_CAPSULE) n=2;
        if (g->kind==EM_MOTION_SEG_RING) n=1;
        if (n>(int)EM_MOTION_SCENE_MAX_SEG_CTRL_POINTS) return ESP_ERR_INVALID_ARG;
        for (int i=0;i<n;i++) {
            unsigned idx=g->kind==EM_MOTION_SEG_CAPSULE&&i==1?g->joint_b:g->joint_a+i;
            c[i]=(point_t){ox+pose[idx].x_q8*(scale/256),oy+pose[idx].y_q8*(scale/256)};
        }
        float thick=(g->stroke_width?g->stroke_width:a->layout->stroke_width)*scale;
        int cols=p->seg_grid_cols[seg];
        int pc=(g->kind==EM_MOTION_SEG_MESH_GRID)?n:(cols+1)*2;
        if (pc>MOTION_HUB_FILL_MAX_PTS) return ESP_ERR_INVALID_SIZE;
        if (g->kind==EM_MOTION_SEG_MESH_GRID) {
            for (int i=0;i<pc;i++) {
                put(&v[i],c[i].x,c[i].y);
            }
        } else if (g->kind==EM_MOTION_SEG_RING) {
            float r=(g->radius_hint>0?g->radius_hint:thick*4/scale)*scale;
            for (int i=0;i<=cols;i++) {
                float t=6.28318530718f*i/cols;
                put(&v[i],c[0].x+cosf(t)*(r+thick/2),c[0].y+sinf(t)*(r+thick/2));
                put(&v[cols+1+i],c[0].x+cosf(t)*fmaxf(0,r-thick/2),c[0].y+sinf(t)*fmaxf(0,r-thick/2));
            }
        } else if (g->kind==EM_MOTION_SEG_CAPSULE) {
            float dx=c[1].x-c[0].x,dy=c[1].y-c[0].y;
            float len=hypotf(dx,dy); if (len<0.0001f) { dx=1;dy=0;len=1; }
            float nx=-dy/len*thick/2,ny=dx/len*thick/2;
            put(&v[0],c[0].x+nx,c[0].y+ny); put(&v[1],c[1].x+nx,c[1].y+ny);
            put(&v[2],c[0].x-nx,c[0].y-ny); put(&v[3],c[1].x-nx,c[1].y-ny);
        } else if (g->kind==EM_MOTION_SEG_BEZIER_FILL) {
            if (n==7 || n==13) {
                for (int i=0;i<=cols;i++) {
                    float t=(float)i/cols; point_t hi,lo;
                    if(n==7) {
                        hi=cubic(c[0],c[1],c[2],c[3],t);
                        lo=cubic(c[3],c[4],c[5],c[6],1-t);
                    } else if (t<=0.5f) {
                        hi=cubic(c[9],c[10],c[11],c[12],t*2);
                        lo=cubic(c[9],c[8],c[7],c[6],t*2);
                    } else {
                        hi=cubic(c[0],c[1],c[2],c[3],t*2-1);
                        lo=cubic(c[6],c[5],c[4],c[3],t*2-1);
                    }
                    put(&v[i],hi.x,hi.y);put(&v[cols+1+i],lo.x,lo.y);
                }
            } else {
                point_t center={0};
                for(int i=0;i<cols;i++){point_t q=curve(c,n,(float)i/cols);center.x+=q.x/cols;center.y+=q.y/cols;}
                for(int i=0;i<=cols;i++){point_t q=curve(c,n,(float)i/cols);put(&v[i],center.x,center.y);put(&v[cols+1+i],q.x,q.y);}
            }
        } else {
            for (int i=0;i<=cols;i++) {
                float t=(float)i/cols;
                point_t q=curve(c,n,t);
                point_t derivative=tangent(c,n,t);
                float dx=derivative.x,dy=derivative.y,len=hypotf(dx,dy);
                if(len<0.00001f){dx=1;dy=0;len=1;}
                put(&v[i],q.x-dy/len*thick/2,q.y+dx/len*thick/2);
                put(&v[cols+1+i],q.x+dy/len*thick/2,q.y-dx/len*thick/2);
            }
        }
        int32_t minx=v[0].x_q8,miny=v[0].y_q8;
        for(int i=1;i<pc;i++){if(v[i].x_q8<minx)minx=v[i].x_q8;if(v[i].y_q8<miny)miny=v[i].y_q8;}
        int bx=(int)floorf(minx/256.0f),by=(int)floorf(miny/256.0f);
        for(int i=0;i<pc;i++){v[i].x_q8-=bx*256;v[i].y_q8-=by*256;}
        esp_err_t err=em_obj_align(obj,EM_ALIGN_TOP_LEFT,bx,by);
        if(err==ESP_OK)err=em_mesh_img_set_points_q8(obj,v,pc);
        if(err!=ESP_OK)return err;
        em_obj_set_visible(obj,true);
    }
    p->mesh_dirty=false;
    return ESP_OK;
}
