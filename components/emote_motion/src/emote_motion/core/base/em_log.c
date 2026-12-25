/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*********************
 *      INCLUDES
 *********************/
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "esp_timer.h"

#include "emote_motion/core/em_log.h"

/**********************
 *  STATIC VARIABLES
 **********************/

static const char *s_module_names[EM_LOG_MODULE_COUNT] = {
    [EM_LOG_MODULE_CORE] = "core",
    [EM_LOG_MODULE_DISP] = "disp",
    [EM_LOG_MODULE_OBJ] = "obj",
    [EM_LOG_MODULE_REFR] = "refr",
    [EM_LOG_MODULE_RENDER] = "render",
    [EM_LOG_MODULE_TIMER] = "timer",
    [EM_LOG_MODULE_TOUCH] = "touch",
    [EM_LOG_MODULE_IMG_DEC] = "img_dec",
    [EM_LOG_MODULE_LABEL] = "label",
    [EM_LOG_MODULE_LABEL_OBJ] = "label_obj",
    [EM_LOG_MODULE_DRAW_LABEL] = "draw_label",
    [EM_LOG_MODULE_FONT_LV] = "font_lv",
    [EM_LOG_MODULE_FONT_FT] = "font_ft",
    [EM_LOG_MODULE_IMG] = "img",
    [EM_LOG_MODULE_QRCODE] = "qrcode",
    [EM_LOG_MODULE_BUTTON] = "button",
    [EM_LOG_MODULE_ANIM] = "anim",
    [EM_LOG_MODULE_ANIM_DEC] = "anim_dec",
    [EM_LOG_MODULE_MOTION] = "motion",
    [EM_LOG_MODULE_EAF_DEC] = "eaf_dec",
    [EM_LOG_MODULE_QRCODE_LIB] = "qrcode_lib",
};

static em_log_level_t s_module_levels[EM_LOG_MODULE_COUNT];
static bool s_log_levels_initialized;

/**********************
 *   STATIC FUNCTIONS
 **********************/

#define EM_LOG_COLOR_RED      "\033[0;31m"
#define EM_LOG_COLOR_YELLOW   "\033[0;33m"
#define EM_LOG_COLOR_GREEN    "\033[0;32m"
#define EM_LOG_COLOR_CYAN     "\033[0;36m"
#define EM_LOG_COLOR_WHITE    "\033[0;37m"
#define EM_LOG_COLOR_RESET    "\033[0m"

static char em_log_level_to_char(em_log_level_t level)
{
    switch (level) {
    case EM_LOG_LEVEL_ERROR:
        return 'E';
    case EM_LOG_LEVEL_WARN:
        return 'W';
    case EM_LOG_LEVEL_INFO:
        return 'I';
    case EM_LOG_LEVEL_DEBUG:
        return 'D';
    case EM_LOG_LEVEL_VERBOSE:
        return 'V';
    case EM_LOG_LEVEL_NONE:
    default:
        return 'N';
    }
}

static const char *em_log_level_to_color(em_log_level_t level)
{
    switch (level) {
    case EM_LOG_LEVEL_ERROR:
        return EM_LOG_COLOR_RED;
    case EM_LOG_LEVEL_WARN:
        return EM_LOG_COLOR_YELLOW;
    case EM_LOG_LEVEL_INFO:
        return EM_LOG_COLOR_GREEN;
    case EM_LOG_LEVEL_DEBUG:
        return EM_LOG_COLOR_CYAN;
    case EM_LOG_LEVEL_VERBOSE:
        return EM_LOG_COLOR_WHITE;
    case EM_LOG_LEVEL_NONE:
    default:
        return EM_LOG_COLOR_RESET;
    }
}

static void em_log_init_levels(void)
{
    if (s_log_levels_initialized) {
        return;
    }

    for (int i = 0; i < EM_LOG_MODULE_COUNT; i++) {
        s_module_levels[i] = EM_LOG_LEVEL_INFO;
    }

    s_log_levels_initialized = true;
}

/**********************
 *   PUBLIC FUNCTIONS
 **********************/

void em_log_set_level(em_log_module_t module, em_log_level_t level)
{
    em_log_init_levels();

    if (module < 0 || module >= EM_LOG_MODULE_COUNT) {
        return;
    }

    s_module_levels[module] = level;
}

em_log_level_t em_log_get_level(em_log_module_t module)
{
    em_log_init_levels();

    if (module < 0 || module >= EM_LOG_MODULE_COUNT) {
        return EM_LOG_LEVEL_NONE;
    }

    return s_module_levels[module];
}

void em_log_set_level_all(em_log_level_t level)
{
    em_log_init_levels();

    for (int i = 0; i < EM_LOG_MODULE_COUNT; i++) {
        s_module_levels[i] = level;
    }
}

bool em_log_should_output(em_log_module_t module, em_log_level_t level)
{
    em_log_init_levels();

    if (module < 0 || module >= EM_LOG_MODULE_COUNT) {
        return false;
    }

    if (level == EM_LOG_LEVEL_NONE) {
        return false;
    }

    return level <= s_module_levels[module];
}

const char *em_log_module_name(em_log_module_t module)
{
    if (module < 0 || module >= EM_LOG_MODULE_COUNT) {
        return "unknown";
    }

    return s_module_names[module];
}

void em_log_writev(em_log_module_t module, em_log_level_t level, const char *tag, const char *format, va_list args)
{
    const char *module_name;
    const char *color;
    int64_t ts_us;

    if (!em_log_should_output(module, level)) {
        return;
    }

    module_name = em_log_module_name(module);
    color = em_log_level_to_color(level);
    ts_us = esp_timer_get_time();

    if (tag != NULL && tag[0] != '\0' && strcmp(tag, module_name) != 0) {
        printf("%s%c (%" PRIi64 ") %s/%s: ", color, em_log_level_to_char(level), ts_us / 1000, module_name, tag);
    } else {
        printf("%s%c (%" PRIi64 ") %s: ", color, em_log_level_to_char(level), ts_us / 1000, module_name);
    }

    vprintf(format, args);
    printf("%s\n", EM_LOG_COLOR_RESET);
}

void em_log_write(em_log_module_t module, em_log_level_t level, const char *tag, const char *format, ...)
{
    va_list args;

    va_start(args, format);
    em_log_writev(module, level, tag, format, args);
    va_end(args);
}
