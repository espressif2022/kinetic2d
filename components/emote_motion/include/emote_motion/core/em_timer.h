/*
 * SPDX-FileCopyrightText: 2024-2025 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "em_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/*********************
 *      DEFINES
 *********************/

/**********************
 *      TYPEDEFS
 **********************/

/* Timer callback function type */
typedef void (*em_timer_cb_t)(void *);

/* Timer handle type for external use */
typedef void *em_timer_handle_t;

/**********************
 * GLOBAL PROTOTYPES
 **********************/

/*=====================
 * Timer functions
 *====================*/

/**
 * @brief Create a new timer
 * @param handle Player handle
 * @param timer_cb Timer callback function
 * @param period Timer period in milliseconds
 * @param user_data User data passed to callback
 * @return Timer handle, NULL on error
 */
em_timer_handle_t em_timer_create(void *handle, em_timer_cb_t timer_cb, uint32_t period, void *user_data);

/**
 * @brief Delete a timer
 * @param handle Player handle
 * @param timer Timer handle to delete
 */
void em_timer_delete(void *handle, em_timer_handle_t timer);

/**
 * @brief Pause a timer
 * @param timer Timer handle to pause
 */
void em_timer_pause(em_timer_handle_t timer);

/**
 * @brief Resume a timer
 * @param timer Timer handle to resume
 */
void em_timer_resume(em_timer_handle_t timer);


/**
 * @brief Check if a timer is running
 * @param timer_handle Timer handle to check
 * @return true if timer is running, false otherwise
 */
bool em_timer_is_running(em_timer_handle_t timer_handle);

/**
 * @brief Set timer repeat count
 * @param timer Timer handle to modify
 * @param repeat_count Number of times to repeat (-1 for infinite)
 */
void em_timer_set_repeat_count(em_timer_handle_t timer, int32_t repeat_count);

/**
 * @brief Set timer period
 * @param timer Timer handle to modify
 * @param period New period in milliseconds
 */
void em_timer_set_period(em_timer_handle_t timer, uint32_t period);

/**
 * @brief Reset a timer
 * @param timer Timer handle to reset
 */
void em_timer_reset(em_timer_handle_t timer);

/**
 * @brief Get current system tick
 * @return Current tick value in milliseconds
 */
uint32_t em_timer_tick_get(void);

/**
 * @brief Get actual FPS from timer manager
 * @param handle Player handle
 * @return Actual FPS value, 0 if handle is invalid
 */
uint32_t em_timer_get_actual_fps(void *handle);

#ifdef __cplusplus
}
#endif
