/*
 * SPDX-FileCopyrightText: 2024-2025 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*********************
 *      INCLUDES
 *********************/
#include <stdlib.h>
#include "esp_log.h"
#define EM_LOG_MODULE EM_LOG_MODULE_OBJ
#include "emote_motion/common/em_log_priv.h"
#include "emote_motion/common/em_comm.h"
#include "emote_motion/core/em_obj.h"
#include "emote_motion/core/display/em_refr_priv.h"
#include "emote_motion/core/runtime/em_core_priv.h"

/**********************
 *      DEFINES
 *********************/

/**********************
 *      TYPEDEFS
 **********************/

/**********************
 *  STATIC VARIABLES
 **********************/

static const char *TAG = "obj";

/**********************
 *  STATIC PROTOTYPES
 **********************/

static void em_obj_notify_aligned_dependents(em_obj_t *obj, uint8_t depth);
static void em_obj_detach_aligned_dependents(em_obj_t *obj);
static void em_obj_calc_pos_in_parent_internal(em_obj_t *obj, uint8_t depth);

/**********************
 *   STATIC FUNCTIONS
 **********************/

static void em_obj_notify_aligned_dependents(em_obj_t *obj, uint8_t depth)
{
    if (obj == NULL || obj->disp == NULL || depth > 8) {
        return;
    }

    for (em_obj_child_t *child = obj->disp->child_list; child != NULL; child = child->next) {
        em_obj_t *child_obj = (em_obj_t *)child->src;

        if (child_obj == NULL || child_obj == obj) {
            continue;
        }

        if (child_obj->align.enabled && child_obj->align.target == obj) {
            child_obj->state.layout_dirty = true;
            em_obj_invalidate(child_obj);
            em_obj_notify_aligned_dependents(child_obj, depth + 1);
        }
    }
}

static void em_obj_detach_aligned_dependents(em_obj_t *obj)
{
    if (obj == NULL || obj->disp == NULL) {
        return;
    }

    for (em_obj_child_t *child = obj->disp->child_list; child != NULL; child = child->next) {
        em_obj_t *child_obj = (em_obj_t *)child->src;

        if (child_obj == NULL || child_obj == obj) {
            continue;
        }

        if (child_obj->align.target == obj) {
            child_obj->align.target = NULL;
            child_obj->state.layout_dirty = true;
            em_obj_invalidate(child_obj);
            em_obj_notify_aligned_dependents(child_obj, 1);
        }
    }
}

static void em_obj_calc_pos_in_parent_internal(em_obj_t *obj, uint8_t depth)
{
    em_coord_t origin_x = 0;
    em_coord_t origin_y = 0;
    uint32_t parent_w;
    uint32_t parent_h;

    EM_RETURN_IF_NULL_VOID(obj);

    if (depth > 8) {
        EM_LOGW(TAG, "align depth too large, stop resolving");
        return;
    }

    parent_w = em_disp_get_hor_res(obj->disp);
    parent_h = em_disp_get_ver_res(obj->disp);

    if (obj->align.target != NULL && obj->align.target != obj) {
        em_obj_t *target = obj->align.target;

        if (target->disp == obj->disp) {
            em_obj_calc_pos_in_parent_internal(target, depth + 1);
            origin_x = target->geometry.x;
            origin_y = target->geometry.y;
            parent_w = target->geometry.width;
            parent_h = target->geometry.height;
        }
    }

    em_obj_cal_aligned_pos(obj, parent_w, parent_h, &obj->geometry.x, &obj->geometry.y);
    obj->geometry.x += origin_x;
    obj->geometry.y += origin_y;
}

/**********************
 *   PUBLIC FUNCTIONS
 **********************/

/* Generic object setters */

esp_err_t em_obj_set_pos(em_obj_t *obj, em_coord_t x, em_coord_t y)
{
    EM_RETURN_IF_NULL(obj, ESP_ERR_INVALID_ARG);

    //invalidate the old position
    em_obj_invalidate(obj);

    obj->geometry.x = x;
    obj->geometry.y = y;
    obj->align.enabled = false;
    obj->align.target = NULL;
    //invalidate the new position
    em_obj_invalidate(obj);
    em_obj_notify_aligned_dependents(obj, 0);
    EM_LOGD(TAG, "Set object position: (%d, %d)", x, y);
    return ESP_OK;
}

esp_err_t em_obj_set_size(em_obj_t *obj, uint16_t w, uint16_t h)
{
    EM_RETURN_IF_NULL(obj, ESP_ERR_INVALID_ARG);

    if (obj->type == EM_OBJ_TYPE_ANIMATION ||
            obj->type == EM_OBJ_TYPE_IMAGE ||
            obj->type == EM_OBJ_TYPE_MESH_IMAGE ||
            obj->type == EM_OBJ_TYPE_QRCODE) {
        EM_LOGD(TAG, "Set size is not useful for type: %d", obj->type);
    } else {
        //invalidate the old size
        em_obj_invalidate(obj);

        obj->geometry.width = w;
        obj->geometry.height = h;

        em_obj_update_layout(obj);
        em_obj_invalidate(obj);
        em_obj_notify_aligned_dependents(obj, 0);
    }

    EM_LOGD(TAG, "Set object size: %dx%d", w, h);
    return ESP_OK;
}

esp_err_t em_obj_align(em_obj_t *obj, uint8_t align, em_coord_t x_ofs, em_coord_t y_ofs)
{
    EM_RETURN_IF_NULL(obj, ESP_ERR_INVALID_ARG);
    EM_RETURN_IF_NULL(obj->disp, ESP_ERR_INVALID_STATE);

    if (align > EM_ALIGN_OUT_BOTTOM_RIGHT) {
        EM_LOGW(TAG, "Unknown alignment type: %d", align);
        return ESP_ERR_INVALID_ARG;
    }
    // Invalidate old position first
    em_obj_invalidate(obj);

    // Update alignment parameters and enable alignment
    obj->align.type = align;
    obj->align.x_ofs = x_ofs;
    obj->align.y_ofs = y_ofs;
    obj->align.target = NULL;
    obj->align.enabled = true;

    em_obj_update_layout(obj);

    EM_LOGD(TAG, "Set object alignment: type=%d, offset=(%d, %d)", align, x_ofs, y_ofs);
    return ESP_OK;
}

esp_err_t em_obj_align_to(em_obj_t *obj, em_obj_t *base, uint8_t align, em_coord_t x_ofs, em_coord_t y_ofs)
{
    EM_RETURN_IF_NULL(obj, ESP_ERR_INVALID_ARG);
    EM_RETURN_IF_NULL(obj->disp, ESP_ERR_INVALID_STATE);

    if (align > EM_ALIGN_OUT_BOTTOM_RIGHT) {
        EM_LOGW(TAG, "Unknown alignment type: %d", align);
        return ESP_ERR_INVALID_ARG;
    }

    if (base != NULL && base->disp != obj->disp) {
        EM_LOGW(TAG, "align_to base must be on same display");
        return ESP_ERR_INVALID_ARG;
    }

    if (base == obj) {
        EM_LOGW(TAG, "align_to base cannot be self");
        return ESP_ERR_INVALID_ARG;
    }

    em_obj_invalidate(obj);
    obj->align.type = align;
    obj->align.x_ofs = x_ofs;
    obj->align.y_ofs = y_ofs;
    obj->align.target = base;
    obj->align.enabled = true;

    em_obj_update_layout(obj);
    em_obj_invalidate(obj);

    EM_LOGD(TAG, "Set object align_to: base=%p, type=%d, offset=(%d, %d)", base, align, x_ofs, y_ofs);
    return ESP_OK;
}

esp_err_t em_obj_set_visible(em_obj_t *obj, bool visible)
{
    EM_RETURN_IF_NULL(obj, ESP_ERR_INVALID_ARG);

    obj->state.is_visible = visible;
    em_obj_invalidate(obj);

    EM_LOGD(TAG, "Set object visibility: %s", visible ? "visible" : "hidden");
    return ESP_OK;
}

bool em_obj_get_visible(em_obj_t *obj)
{
    EM_RETURN_IF_NULL(obj, false);

    return obj->state.is_visible;
}

void em_obj_update_layout(em_obj_t *obj)
{
    EM_RETURN_IF_NULL_VOID(obj);

    if (obj->align.enabled) {
        obj->state.layout_dirty = true;
    }
}

/* Internal alignment helpers */

void em_obj_cal_aligned_pos(em_obj_t *obj, uint32_t parent_width, uint32_t parent_height, em_coord_t *x, em_coord_t *y)
{
    EM_RETURN_IF_NULL_VOID(obj);
    EM_RETURN_IF_NULL_VOID(x);
    EM_RETURN_IF_NULL_VOID(y);

    if (!obj->align.enabled) {
        *x = obj->geometry.x;
        *y = obj->geometry.y;
        return;
    }

    em_coord_t calculated_x = 0;
    em_coord_t calculated_y = 0;
    switch (obj->align.type) {
    case EM_ALIGN_TOP_LEFT:
        calculated_x = obj->align.x_ofs;
        calculated_y = obj->align.y_ofs;
        break;
    case EM_ALIGN_TOP_MID:
        calculated_x = ((em_coord_t)parent_width - obj->geometry.width) / 2 + obj->align.x_ofs;
        calculated_y = obj->align.y_ofs;
        break;
    case EM_ALIGN_TOP_RIGHT:
        calculated_x = (em_coord_t)parent_width - obj->geometry.width + obj->align.x_ofs;
        calculated_y = obj->align.y_ofs;
        break;
    case EM_ALIGN_LEFT_MID:
        calculated_x = obj->align.x_ofs;
        calculated_y = ((em_coord_t)parent_height - obj->geometry.height) / 2 + obj->align.y_ofs;
        break;
    case EM_ALIGN_CENTER:
        calculated_x = ((em_coord_t)parent_width - obj->geometry.width) / 2 + obj->align.x_ofs;
        calculated_y = ((em_coord_t)parent_height - obj->geometry.height) / 2 + obj->align.y_ofs;
        break;
    case EM_ALIGN_RIGHT_MID:
        calculated_x = (em_coord_t)parent_width - obj->geometry.width + obj->align.x_ofs;
        calculated_y = ((em_coord_t)parent_height - obj->geometry.height) / 2 + obj->align.y_ofs;
        break;
    case EM_ALIGN_BOTTOM_LEFT:
        calculated_x = obj->align.x_ofs;
        calculated_y = (em_coord_t)parent_height - obj->geometry.height + obj->align.y_ofs;
        break;
    case EM_ALIGN_BOTTOM_MID:
        calculated_x = ((em_coord_t)parent_width - obj->geometry.width) / 2 + obj->align.x_ofs;
        calculated_y = (em_coord_t)parent_height - obj->geometry.height + obj->align.y_ofs;
        break;
    case EM_ALIGN_BOTTOM_RIGHT:
        calculated_x = (em_coord_t)parent_width - obj->geometry.width + obj->align.x_ofs;
        calculated_y = (em_coord_t)parent_height - obj->geometry.height + obj->align.y_ofs;
        break;
    case EM_ALIGN_OUT_TOP_LEFT:
        calculated_x = obj->align.x_ofs;
        calculated_y = -obj->geometry.height + obj->align.y_ofs;
        break;
    case EM_ALIGN_OUT_TOP_MID:
        calculated_x = ((em_coord_t)parent_width - obj->geometry.width) / 2 + obj->align.x_ofs;
        calculated_y = -obj->geometry.height + obj->align.y_ofs;
        break;
    case EM_ALIGN_OUT_TOP_RIGHT:
        calculated_x = (em_coord_t)parent_width + obj->align.x_ofs;
        calculated_y = -obj->geometry.height + obj->align.y_ofs;
        break;
    case EM_ALIGN_OUT_LEFT_TOP:
        calculated_x = -obj->geometry.width + obj->align.x_ofs;
        calculated_y = obj->align.y_ofs;
        break;
    case EM_ALIGN_OUT_LEFT_MID:
        calculated_x = -obj->geometry.width + obj->align.x_ofs;
        calculated_y = ((em_coord_t)parent_height - obj->geometry.height) / 2 + obj->align.y_ofs;
        break;
    case EM_ALIGN_OUT_LEFT_BOTTOM:
        calculated_x = -obj->geometry.width + obj->align.x_ofs;
        calculated_y = (em_coord_t)parent_height + obj->align.y_ofs;
        break;
    case EM_ALIGN_OUT_RIGHT_TOP:
        calculated_x = (em_coord_t)parent_width + obj->align.x_ofs;
        calculated_y = obj->align.y_ofs;
        break;
    case EM_ALIGN_OUT_RIGHT_MID:
        calculated_x = (em_coord_t)parent_width + obj->align.x_ofs;
        calculated_y = ((em_coord_t)parent_height - obj->geometry.height) / 2 + obj->align.y_ofs;
        break;
    case EM_ALIGN_OUT_RIGHT_BOTTOM:
        calculated_x = (em_coord_t)parent_width + obj->align.x_ofs;
        calculated_y = (em_coord_t)parent_height + obj->align.y_ofs;
        break;
    case EM_ALIGN_OUT_BOTTOM_LEFT:
        calculated_x = obj->align.x_ofs;
        calculated_y = (em_coord_t)parent_height + obj->align.y_ofs;
        break;
    case EM_ALIGN_OUT_BOTTOM_MID:
        calculated_x = ((em_coord_t)parent_width - obj->geometry.width) / 2 + obj->align.x_ofs;
        calculated_y = (em_coord_t)parent_height + obj->align.y_ofs;
        break;
    case EM_ALIGN_OUT_BOTTOM_RIGHT:
        calculated_x = (em_coord_t)parent_width + obj->align.x_ofs;
        calculated_y = (em_coord_t)parent_height + obj->align.y_ofs;
        break;
    default:
        EM_LOGW(TAG, "Unknown alignment type: %d", obj->align.type);
        calculated_x = obj->geometry.x;
        calculated_y = obj->geometry.y;
        break;
    }

    *x = calculated_x;
    *y = calculated_y;
}

void em_obj_calc_pos_in_parent(em_obj_t *obj)
{
    em_obj_calc_pos_in_parent_internal(obj, 0);
}

/* Generic getters */

esp_err_t em_obj_get_pos(em_obj_t *obj, em_coord_t *x, em_coord_t *y)
{
    EM_RETURN_IF_NULL(obj, ESP_ERR_INVALID_ARG);
    EM_RETURN_IF_NULL(x, ESP_ERR_INVALID_ARG);
    EM_RETURN_IF_NULL(y, ESP_ERR_INVALID_ARG);

    *x = obj->geometry.x;
    *y = obj->geometry.y;
    return ESP_OK;
}

esp_err_t em_obj_get_size(em_obj_t *obj, uint16_t *w, uint16_t *h)
{
    EM_RETURN_IF_NULL(obj, ESP_ERR_INVALID_ARG);
    EM_RETURN_IF_NULL(w, ESP_ERR_INVALID_ARG);
    EM_RETURN_IF_NULL(h, ESP_ERR_INVALID_ARG);

    *w = obj->geometry.width;
    *h = obj->geometry.height;
    return ESP_OK;
}

/*=====================
 * Touch callback (application listener)
 *====================*/

esp_err_t em_obj_set_touch_cb(em_obj_t *obj, em_obj_touch_cb_t cb, void *user_data)
{
    EM_RETURN_IF_NULL(obj, ESP_ERR_INVALID_ARG);
    obj->user_touch_cb = cb;
    obj->user_touch_data = user_data;
    return ESP_OK;
}

uint32_t em_obj_get_trace_id(em_obj_t *obj)
{
    EM_RETURN_IF_NULL(obj, 0U);
    return obj->trace.create_seq;
}

const char *em_obj_get_class_name(em_obj_t *obj)
{
    EM_RETURN_IF_NULL(obj, NULL);
    return obj->trace.class_name;
}

const char *em_obj_get_trace_tag(em_obj_t *obj)
{
    EM_RETURN_IF_NULL(obj, NULL);
    return obj->trace.create_tag;
}

/*=====================
 * Other functions
 *====================*/

esp_err_t em_obj_delete(em_obj_t *obj)
{
    EM_RETURN_IF_NULL(obj, ESP_ERR_INVALID_ARG);

    if (EM_NOT_NULL(obj->disp)) {
        em_disp_remove_child(obj->disp, obj);
    }

    em_obj_detach_aligned_dependents(obj);
    em_obj_invalidate(obj);
    em_obj_notify_aligned_dependents(obj, 0);

    /* Call object's delete function if available */
    if (obj->vfunc.delete) {
        obj->vfunc.delete(obj);
    }

    free(obj);
    return ESP_OK;
}
