/*
 * SPDX-FileCopyrightText: 2024-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "esp_err.h"
#include "em_types.h"
#include "emote_motion/core/em_disp.h"

#ifdef __cplusplus
extern "C" {
#endif

/*********************
 *      DEFINES
 *********************/

/* Object types */
#define EM_OBJ_TYPE_SCREEN       0x00  /**< Screen type (reserved) */
#define EM_OBJ_TYPE_IMAGE        0x01
#define EM_OBJ_TYPE_LABEL       0x02
#define EM_OBJ_TYPE_ANIMATION   0x03
#define EM_OBJ_TYPE_QRCODE      0x04
#define EM_OBJ_TYPE_BUTTON      0x05
#define EM_OBJ_TYPE_MESH_IMAGE  0x06
#define EM_OBJ_TYPE_LIST        0x07
#define EM_OBJ_TYPE_FACE_EMOTE  0x08
/* 0x09 reserved for removed dragon emote */
#define EM_OBJ_TYPE_LOBSTER_EMOTE 0x0A
/* 0x0B reserved for removed lobster face emote */
#define EM_OBJ_TYPE_STICKMAN_EMOTE 0x0C

/* Alignment constants (similar to LVGL) */
#define EM_ALIGN_DEFAULT         0x00
#define EM_ALIGN_TOP_LEFT        0x00
#define EM_ALIGN_TOP_MID         0x01
#define EM_ALIGN_TOP_RIGHT       0x02
#define EM_ALIGN_LEFT_MID        0x03
#define EM_ALIGN_CENTER          0x04
#define EM_ALIGN_RIGHT_MID       0x05
#define EM_ALIGN_BOTTOM_LEFT     0x06
#define EM_ALIGN_BOTTOM_MID      0x07
#define EM_ALIGN_BOTTOM_RIGHT    0x08
#define EM_ALIGN_OUT_TOP_LEFT    0x09
#define EM_ALIGN_OUT_TOP_MID     0x0A
#define EM_ALIGN_OUT_TOP_RIGHT   0x0B
#define EM_ALIGN_OUT_LEFT_TOP    0x0C
#define EM_ALIGN_OUT_LEFT_MID    0x0D
#define EM_ALIGN_OUT_LEFT_BOTTOM 0x0E
#define EM_ALIGN_OUT_RIGHT_TOP   0x0F
#define EM_ALIGN_OUT_RIGHT_MID   0x10
#define EM_ALIGN_OUT_RIGHT_BOTTOM 0x11
#define EM_ALIGN_OUT_BOTTOM_LEFT 0x12
#define EM_ALIGN_OUT_BOTTOM_MID  0x13
#define EM_ALIGN_OUT_BOTTOM_RIGHT 0x14

/**********************
 *      TYPEDEFS
 **********************/

/* Opaque object type - actual definition in em_obj_priv.h */
typedef struct em_obj em_obj_t;
typedef struct em_touch_event em_touch_event_t;

/**
 * @brief Application-level touch callback (register with em_obj_set_touch_cb)
 * @param obj Object that received the touch
 * @param event Touch event (PRESS / RELEASE / MOVE)
 * @param user_data User data passed to em_obj_set_touch_cb
 */
typedef void (*em_obj_touch_cb_t)(em_obj_t *obj, const em_touch_event_t *event, void *user_data);

/**********************
 *   PUBLIC API
 **********************/

/**
 * @brief Set the position of an object
 * @param obj Pointer to the object
 * @param x X coordinate
 * @param y Y coordinate
 */
esp_err_t em_obj_set_pos(em_obj_t *obj, em_coord_t x, em_coord_t y);

/**
 * @brief Set the size of an object
 * @param obj Pointer to the object
 * @param w Width
 * @param h Height
 */
esp_err_t em_obj_set_size(em_obj_t *obj, uint16_t w, uint16_t h);

/**
 * @brief Align an object relative to the screen or another object
 * @param obj Pointer to the object to align
 * @param align Alignment type (see EM_ALIGN_* constants)
 * @param x_ofs X offset from the alignment position
 * @param y_ofs Y offset from the alignment position
 */
esp_err_t em_obj_align(em_obj_t *obj, uint8_t align, em_coord_t x_ofs, em_coord_t y_ofs);

/**
 * @brief Align an object relative to another object
 * @param obj Pointer to the object to align
 * @param base Reference object; NULL means align to the display
 * @param align Alignment type (see EM_ALIGN_* constants)
 * @param x_ofs X offset from the alignment position
 * @param y_ofs Y offset from the alignment position
 * @return ESP_OK on success
 */
esp_err_t em_obj_align_to(em_obj_t *obj, em_obj_t *base, uint8_t align, em_coord_t x_ofs, em_coord_t y_ofs);

/**
 * @brief Set object visibility
 * @param obj Object to set visibility for
 * @param visible True to make object visible, false to hide
 */
esp_err_t em_obj_set_visible(em_obj_t *obj, bool visible);

/**
 * @brief Get object visibility
 * @param obj Object to check visibility for
 * @return True if object is visible, false if hidden
 */
bool em_obj_get_visible(em_obj_t *obj);

/**
 * @brief Update object's layout (mark for recalculation before rendering)
 * @param obj Object to update layout
 * @note This is used when object properties that affect layout have changed,
 *       but the actual position calculation needs to be deferred until rendering
 */
void em_obj_update_layout(em_obj_t *obj);

/* Object getters */

/**
 * @brief Get the position of an object
 * @param obj Pointer to the object
 * @param x Pointer to store X coordinate
 * @param y Pointer to store Y coordinate
 */
esp_err_t em_obj_get_pos(em_obj_t *obj, em_coord_t *x, em_coord_t *y);

/**
 * @brief Get the size of an object
 * @param obj Pointer to the object
 * @param w Pointer to store width
 * @param h Pointer to store height
 */
esp_err_t em_obj_get_size(em_obj_t *obj, uint16_t *w, uint16_t *h);

/* Object management */

/**
 * @brief Delete an object
 * @param obj Pointer to the object to delete
 */
esp_err_t em_obj_delete(em_obj_t *obj);

/**
 * @brief Register application touch callback for an object
 *
 * When this object is the hit target of a touch (PRESS/MOVE/RELEASE), the callback
 * is invoked. Pass NULL to unregister.
 *
 * @param obj Object to listen on
 * @param cb Callback (NULL to clear)
 * @param user_data Passed to cb
 * @return ESP_OK on success
 */
esp_err_t em_obj_set_touch_cb(em_obj_t *obj, em_obj_touch_cb_t cb, void *user_data);

/**
 * @brief Get object creation sequence id (monotonic per process lifetime)
 * @param obj Object pointer
 * @return uint32_t Sequence id, 0 if obj is NULL
 */
uint32_t em_obj_get_trace_id(em_obj_t *obj);

/**
 * @brief Get object class name (from registered widget class metadata)
 * @param obj Object pointer
 * @return const char* Class name string, or NULL
 */
const char *em_obj_get_class_name(em_obj_t *obj);

/**
 * @brief Get object creation tag (creation-site annotation)
 * @param obj Object pointer
 * @return const char* Creation tag string, or NULL
 */
const char *em_obj_get_trace_tag(em_obj_t *obj);

#ifdef __cplusplus
}
#endif
