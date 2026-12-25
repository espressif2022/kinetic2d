/*
 * SPDX-FileCopyrightText: 2024-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/event_groups.h"

#include "emote_motion/core/em_types.h"
#include "esp_heap_caps.h"

#include "emote_motion/core/display/em_disp_priv.h"
#include "emote_motion/core/object/em_obj_priv.h"
#include "emote_motion/core/runtime/em_timer_priv.h"

#ifdef __cplusplus
extern "C" {
#endif

/*********************
 *   DEFINES
 *********************/
#define NEED_DELETE         BIT0
#define DELETE_DONE         BIT1
#define WAIT_FLUSH_DONE     BIT2

#define EM_EVENT_INVALIDATE    BIT0
#define EM_EVENT_ALL           0xFF

#define ANIM_NO_TIMER_READY 0xFFFFFFFF

#define EM_RENDER_TASK_IDLE_SLEEP_MS  100

/*********************
 *      TYPEDEFS
 *********************/
typedef struct em_core_context {
    struct {
        SemaphoreHandle_t render_mutex;      /**< Recursive mutex for render/touch */
        EventGroupHandle_t lifecycle_events; /**< NEED_DELETE / DELETE_DONE / WAIT_FLUSH_DONE */
        EventGroupHandle_t render_events;    /**< EM_EVENT_INVALIDATE etc. - wake render task */
    } sync;

    em_timer_mgr_t timer_mgr;             /**< Timer manager (see em_timer_priv.h) */
    em_disp_t *disp;                      /**< Display list (one per screen, malloc'd) */
} em_core_context_t;

/*********************
 *   INTERNAL API
 *********************/

#ifdef __cplusplus
}
#endif
