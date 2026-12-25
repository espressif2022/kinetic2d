/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "emote_motion/core/em_log.h"

#ifndef EM_LOG_MODULE
#error "EM_LOG_MODULE must be defined before including common/em_log_priv.h"
#endif

#define EM_LOG_WRITE(level, tag, format, ...)                                \
    do {                                                                      \
        if (em_log_should_output(EM_LOG_MODULE, level)) {                   \
            em_log_write(EM_LOG_MODULE, level, tag, format, ##__VA_ARGS__); \
        }                                                                     \
    } while (0)

#define EM_LOGE(tag, format, ...) EM_LOG_WRITE(EM_LOG_LEVEL_ERROR, tag, format, ##__VA_ARGS__)
#define EM_LOGW(tag, format, ...) EM_LOG_WRITE(EM_LOG_LEVEL_WARN, tag, format, ##__VA_ARGS__)
#define EM_LOGI(tag, format, ...) EM_LOG_WRITE(EM_LOG_LEVEL_INFO, tag, format, ##__VA_ARGS__)
#define EM_LOGD(tag, format, ...) EM_LOG_WRITE(EM_LOG_LEVEL_DEBUG, tag, format, ##__VA_ARGS__)
#define EM_LOGV(tag, format, ...) EM_LOG_WRITE(EM_LOG_LEVEL_VERBOSE, tag, format, ##__VA_ARGS__)
