/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <string.h>
#include <stdlib.h>
#include <inttypes.h>

#include "esp_check.h"
#define EM_LOG_MODULE EM_LOG_MODULE_OBJ
#include "emote_motion/common/em_log_priv.h"

#include "emote_motion/core/display/em_disp_priv.h"
#include "emote_motion/core/display/em_refr_priv.h"
#include "emote_motion/core/object/em_obj_priv.h"

static const char *TAG = "widget_class";

static const em_widget_class_t *s_widget_classes[UINT8_MAX + 1U];
static uint32_t s_obj_create_seq = 0U;

esp_err_t em_widget_class_register(const em_widget_class_t *klass)
{
    const em_widget_class_t *existing;

    ESP_RETURN_ON_FALSE(klass != NULL, ESP_ERR_INVALID_ARG, TAG, "class is NULL");

    existing = s_widget_classes[klass->type];
    if (existing == NULL) {
        s_widget_classes[klass->type] = klass;
        return ESP_OK;
    }

    ESP_RETURN_ON_FALSE(existing == klass, ESP_ERR_INVALID_STATE, TAG,
                        "class type %u already registered by %s",
                        (unsigned int)klass->type,
                        existing->name ? existing->name : "unknown");
    return ESP_OK;
}

const em_widget_class_t *em_widget_class_get(uint8_t type)
{
    return s_widget_classes[type];
}

esp_err_t em_obj_init_class_instance(em_obj_t *obj, em_disp_t *disp, const em_widget_class_t *klass, void *src)
{
    ESP_RETURN_ON_FALSE(obj != NULL, ESP_ERR_INVALID_ARG, TAG, "object is NULL");
    ESP_RETURN_ON_FALSE(disp != NULL, ESP_ERR_INVALID_ARG, TAG, "display is NULL");
    ESP_RETURN_ON_FALSE(klass != NULL, ESP_ERR_INVALID_ARG, TAG, "class is NULL");

    ESP_RETURN_ON_ERROR(em_widget_class_register(klass), TAG, "register class failed");

    memset(obj, 0, sizeof(*obj));
    obj->type = klass->type;
    obj->klass = em_widget_class_get(klass->type);
    obj->disp = disp;
    obj->src = src;
    obj->state.is_visible = true;
    obj->vfunc.draw = obj->klass->draw;
    obj->vfunc.delete = obj->klass->delete;
    obj->vfunc.update = obj->klass->update;
    obj->vfunc.touch_event = obj->klass->touch_event;
    obj->trace.create_seq = ++s_obj_create_seq;
    obj->trace.class_name = (obj->klass->name != NULL) ? obj->klass->name : "unknown";
    obj->trace.create_tag = obj->trace.class_name;

    em_obj_invalidate(obj);
    return ESP_OK;
}

esp_err_t em_obj_create_class_instance(em_disp_t *disp, const em_widget_class_t *klass,
                                        void *src, uint16_t width, uint16_t height,
                                        const char *create_tag, em_obj_t **out_obj)
{
    em_obj_t *obj;
    esp_err_t ret;

    ESP_RETURN_ON_FALSE(disp != NULL, ESP_ERR_INVALID_ARG, TAG, "display is NULL");
    ESP_RETURN_ON_FALSE(klass != NULL, ESP_ERR_INVALID_ARG, TAG, "class is NULL");
    ESP_RETURN_ON_FALSE(out_obj != NULL, ESP_ERR_INVALID_ARG, TAG, "output object is NULL");

    *out_obj = NULL;
    obj = calloc(1, sizeof(*obj));
    ESP_RETURN_ON_FALSE(obj != NULL, ESP_ERR_NO_MEM, TAG, "no memory for object");

    ret = em_obj_init_class_instance(obj, disp, klass, src);
    if (ret != ESP_OK) {
        free(obj);
        return ret;
    }

    obj->geometry.width = width;
    obj->geometry.height = height;
    if (create_tag != NULL) {
        obj->trace.create_tag = create_tag;
    }

    ret = em_disp_add_child(disp, obj);
    if (ret != ESP_OK) {
        free(obj);
        return ret;
    }

    EM_LOGD(TAG, "created obj#%" PRIu32 " class=%s tag=%s",
             obj->trace.create_seq,
             obj->trace.class_name ? obj->trace.class_name : "unknown",
             obj->trace.create_tag ? obj->trace.create_tag : "unknown");
    *out_obj = obj;
    return ESP_OK;
}
