/*
 * SPDX-FileCopyrightText: 2024-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdint.h>
#include "emote_motion/core/em_obj.h"

#ifdef __cplusplus
extern "C" {
#endif

/*********************
 *      DEFINES
 *********************/
#define DEFAULT_SCREEN_WIDTH  320
#define DEFAULT_SCREEN_HEIGHT 240

#define EM_DRAW_CTX_DEST_PTR(ctx, x, y) \
    ((em_color_t *)((uint8_t *)(ctx)->buf + \
        ((y) - (ctx)->buf_area.y1) * (ctx)->stride * EM_PIXEL_SIZE_16BPP + \
        ((x) - (ctx)->buf_area.x1) * EM_PIXEL_SIZE_16BPP))

/**********************
 *      TYPEDEFS
 **********************/

typedef struct em_draw_ctx {
    void *buf;                  /**< Buffer start (chunk start or offset into full-frame) */
    em_area_t buf_area;        /**< Half-open screen rect [x1, x2) x [y1, y2); buf[0] maps to (buf_area.x1, buf_area.y1) */
    em_area_t clip_area;       /**< Half-open screen rect [x1, x2) x [y1, y2) for this draw pass */
    int stride;                 /**< Row stride in pixels (chunk width or h_res) */
    bool swap;                  /**< Color byte swap */
} em_draw_ctx_t;

typedef esp_err_t (*em_obj_draw_fn_t)(em_obj_t *obj, const em_draw_ctx_t *ctx);
typedef esp_err_t (*em_obj_delete_fn_t)(em_obj_t *obj);
typedef esp_err_t (*em_obj_update_fn_t)(em_obj_t *obj);
typedef void (*em_obj_touch_fn_t)(em_obj_t *obj, const void *event);

typedef struct em_widget_class {
    uint8_t type;                  /**< Stable object type id */
    const char *name;              /**< Debug-friendly class name */
    em_obj_draw_fn_t draw;        /**< Draw callback */
    em_obj_delete_fn_t delete;    /**< Delete callback */
    em_obj_update_fn_t update;    /**< Update callback */
    em_obj_touch_fn_t touch_event;/**< Touch callback */
} em_widget_class_t;

struct em_obj {
    void *src;                  /**< Source data (image, label, etc.) */
    int type;                   /**< Object type */
    const em_widget_class_t *klass; /**< Registered class metadata */
    em_disp_t *disp;           /**< Display this object belongs to (from em_emote_add_disp) */

    struct {
        em_coord_t x;          /**< X position */
        em_coord_t y;          /**< Y position */
        uint16_t width;         /**< Object width */
        uint16_t height;        /**< Object height */
    } geometry;

    struct {
        uint8_t type;           /**< Alignment type (see EM_ALIGN_* constants) */
        em_coord_t x_ofs;      /**< X offset for alignment */
        em_coord_t y_ofs;      /**< Y offset for alignment */
        em_obj_t *target;      /**< Reference object for align_to; NULL means align to display */
        bool enabled;           /**< Whether to use alignment instead of absolute position */
    } align;

    struct {
        bool is_visible: 1;       /**< Object visibility */
        bool layout_dirty: 1;     /**< Whether layout needs to be recalculated before rendering */
        bool dirty: 1;            /**< Whether the object is dirty */
    } state;

    struct {
        em_obj_draw_fn_t draw;       /**< Draw function pointer */
        em_obj_delete_fn_t delete;   /**< Delete function pointer */
        em_obj_update_fn_t update;   /**< Update function pointer */
        em_obj_touch_fn_t touch_event; /**< Touch event (optional, NULL = no handler) */
    } vfunc;

    /** Application touch callback (from em_obj_set_touch_cb) */
    em_obj_touch_cb_t user_touch_cb;
    void *user_touch_data;

    struct {
        uint32_t create_seq;            /**< Monotonic object creation sequence */
        const char *class_name;         /**< Widget class name */
        const char *create_tag;         /**< Creation annotation tag */
    } trace;
};

typedef struct em_obj_child_t {
    void *src;
    struct em_obj_child_t *next;
} em_obj_child_t;

/**********************
 *   INTERNAL API
 **********************/

esp_err_t em_widget_class_register(const em_widget_class_t *klass);
const em_widget_class_t *em_widget_class_get(uint8_t type);
esp_err_t em_obj_init_class_instance(em_obj_t *obj, em_disp_t *disp, const em_widget_class_t *klass, void *src);
esp_err_t em_obj_create_class_instance(em_disp_t *disp, const em_widget_class_t *klass,
                                        void *src, uint16_t width, uint16_t height,
                                        const char *create_tag, em_obj_t **out_obj);

void em_obj_cal_aligned_pos(em_obj_t *obj, uint32_t parent_width, uint32_t parent_height, em_coord_t *x, em_coord_t *y);
void em_obj_calc_pos_in_parent(em_obj_t *obj);

#ifdef __cplusplus
}
#endif
