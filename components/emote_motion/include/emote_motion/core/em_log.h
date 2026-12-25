/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>
#include <stdarg.h>

#ifdef __cplusplus
extern "C" {
#endif

/**********************
 *      TYPEDEFS
 **********************/

typedef enum {
    EM_LOG_LEVEL_NONE = 0,
    EM_LOG_LEVEL_ERROR,
    EM_LOG_LEVEL_WARN,
    EM_LOG_LEVEL_INFO,
    EM_LOG_LEVEL_DEBUG,
    EM_LOG_LEVEL_VERBOSE,
} em_log_level_t;

typedef enum {
    EM_LOG_MODULE_CORE = 0,
    EM_LOG_MODULE_DISP,
    EM_LOG_MODULE_OBJ,
    EM_LOG_MODULE_REFR,
    EM_LOG_MODULE_RENDER,
    EM_LOG_MODULE_TIMER,
    EM_LOG_MODULE_TOUCH,
    EM_LOG_MODULE_IMG_DEC,
    EM_LOG_MODULE_LABEL,
    EM_LOG_MODULE_LABEL_OBJ,
    EM_LOG_MODULE_DRAW_LABEL,
    EM_LOG_MODULE_FONT_LV,
    EM_LOG_MODULE_FONT_FT,
    EM_LOG_MODULE_IMG,
    EM_LOG_MODULE_QRCODE,
    EM_LOG_MODULE_BUTTON,
    EM_LOG_MODULE_ANIM,
    EM_LOG_MODULE_ANIM_DEC,
    EM_LOG_MODULE_MOTION,
    EM_LOG_MODULE_EAF_DEC,
    EM_LOG_MODULE_QRCODE_LIB,
    EM_LOG_MODULE_COUNT,
} em_log_module_t;

/**********************
 *   PUBLIC API
 **********************/

void em_log_set_level(em_log_module_t module, em_log_level_t level);
em_log_level_t em_log_get_level(em_log_module_t module);
void em_log_set_level_all(em_log_level_t level);
bool em_log_should_output(em_log_module_t module, em_log_level_t level);
const char *em_log_module_name(em_log_module_t module);
void em_log_write(em_log_module_t module, em_log_level_t level, const char *tag, const char *format, ...);
void em_log_writev(em_log_module_t module, em_log_level_t level, const char *tag, const char *format, va_list args);

#ifdef __cplusplus
}
#endif
