/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*********************
 *      INCLUDES
 *********************/
#include <string.h>

#include "esp_check.h"

#define EM_LOG_MODULE EM_LOG_MODULE_MOTION
#include "emote_motion/common/em_log_priv.h"

#include "emote_motion/core/display/em_disp_priv.h"
#include "emote_motion/widget/em_motion.h"

/*********************
 *      TYPEDEFS
 *********************/

/**********************
 *  STATIC VARIABLES
 **********************/
static const char *TAG = "em_motion";

/**********************
 *  STATIC PROTOTYPES
 **********************/
static void s_timer_cb(void *user_data);

/**********************
 *   STATIC FUNCTIONS
 **********************/

static void s_timer_cb(void *user_data)
{
    em_motion_t *motion = (em_motion_t *)user_data;

    if (motion == NULL) {
        return;
    }

    (void)em_motion_step(motion, false);
}

/**********************
 *   PUBLIC FUNCTIONS
 **********************/

void em_motion_cfg_init(em_motion_cfg_t *cfg, uint16_t timer_period_ms, int16_t damping_div)
{
    if (cfg == NULL) {
        return;
    }

    memset(cfg, 0, sizeof(*cfg));
    cfg->timer_period_ms = timer_period_ms;
    cfg->damping_div     = damping_div;
}

esp_err_t em_motion_init(em_motion_t *motion,
                          em_disp_t *disp,
                          em_obj_t *anchor,
                          const em_motion_cfg_t *cfg,
                          em_motion_tick_cb_t tick_cb,
                          em_motion_apply_cb_t apply_cb,
                          void *user_data)
{
    ESP_RETURN_ON_FALSE(motion != NULL, ESP_ERR_INVALID_ARG, TAG, "motion is NULL");
    ESP_RETURN_ON_FALSE(disp != NULL, ESP_ERR_INVALID_ARG, TAG, "disp is NULL");
    ESP_RETURN_ON_FALSE(anchor != NULL, ESP_ERR_INVALID_ARG, TAG, "anchor is NULL");
    ESP_RETURN_ON_FALSE(cfg != NULL, ESP_ERR_INVALID_ARG, TAG, "cfg is NULL");
    ESP_RETURN_ON_FALSE(tick_cb != NULL, ESP_ERR_INVALID_ARG, TAG, "tick_cb is NULL");
    ESP_RETURN_ON_FALSE(apply_cb != NULL, ESP_ERR_INVALID_ARG, TAG, "apply_cb is NULL");

    memset(motion, 0, sizeof(*motion));
    motion->disp      = disp;
    motion->anchor    = anchor;
    motion->cfg       = *cfg;
    motion->tick_cb   = tick_cb;
    motion->apply_cb  = apply_cb;
    motion->user_data = user_data;

    motion->timer = em_timer_create(disp->ctx, s_timer_cb, motion->cfg.timer_period_ms, motion);
    ESP_RETURN_ON_FALSE(motion->timer != NULL, ESP_ERR_NO_MEM, TAG, "create timer failed");
    return ESP_OK;
}

void em_motion_deinit(em_motion_t *motion)
{
    if (motion == NULL) {
        return;
    }
    if (motion->timer != NULL && motion->disp != NULL) {
        em_timer_delete(motion->disp->ctx, motion->timer);
    }
    memset(motion, 0, sizeof(*motion));
}

esp_err_t em_motion_set_period(em_motion_t *motion, uint16_t period_ms)
{
    ESP_RETURN_ON_FALSE(motion != NULL, ESP_ERR_INVALID_ARG, TAG, "motion is NULL");
    ESP_RETURN_ON_FALSE(motion->timer != NULL, ESP_ERR_INVALID_STATE, TAG, "timer is NULL");
    ESP_RETURN_ON_FALSE(period_ms > 0U, ESP_ERR_INVALID_ARG, TAG, "period is 0");

    motion->cfg.timer_period_ms = period_ms;
    em_timer_set_period(motion->timer, period_ms);
    return ESP_OK;
}

esp_err_t em_motion_step(em_motion_t *motion, bool force_apply)
{
    bool changed;

    ESP_RETURN_ON_FALSE(motion != NULL, ESP_ERR_INVALID_ARG, TAG, "motion is NULL");
    ESP_RETURN_ON_FALSE(motion->tick_cb != NULL && motion->apply_cb != NULL, ESP_ERR_INVALID_STATE, TAG, "callbacks not ready");

    changed = motion->tick_cb(motion, motion->user_data);
    if (changed || force_apply) {
        return motion->apply_cb(motion, motion->user_data, force_apply);
    }
    return ESP_OK;
}

int16_t em_motion_ease_i16(int16_t cur, int16_t tgt, int16_t div)
{
    int32_t diff = (int32_t)tgt - (int32_t)cur;
    int32_t step;

    if (diff == 0) {
        return cur;
    }
    if (div < 1) {
        div = 1;
    }
    step = diff / div;
    if (step == 0) {
        step = (diff > 0) ? 1 : -1;
    }
    return (int16_t)(cur + step);
}
