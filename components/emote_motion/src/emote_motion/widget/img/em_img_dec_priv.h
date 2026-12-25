/*
 * SPDX-FileCopyrightText: 2024 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "emote_motion/widget/em_img.h"

#ifdef __cplusplus
extern "C" {
#endif

/*********************
 *      DEFINES
 *********************/

/**********************
 *      TYPEDEFS
 **********************/

typedef enum {
    EM_IMAGE_FORMAT_UNKNOWN = 0,  /**< Unknown format */
    EM_IMAGE_FORMAT_C_ARRAY = 1,  /**< C array format */
} em_image_format_t;

typedef struct {
    em_img_src_t src;          /**< Typed image source descriptor */
    em_image_header_t header;  /**< Image header information */
    const uint8_t *data;        /**< Decoded/native image pixel data */
    uint32_t data_size;         /**< Size of decoded data */
    bool swap;                  /**< Target framebuffer byte order */
    void *user_data;            /**< User data for decoder */
} em_image_decoder_dsc_t;

typedef struct em_image_decoder_t em_image_decoder_t;

struct em_image_decoder_t {
    const char *name;           /**< Decoder name */
    esp_err_t (*info_cb)(em_image_decoder_t *decoder, em_image_decoder_dsc_t *dsc, em_image_header_t *header);
    esp_err_t (*open_cb)(em_image_decoder_t *decoder, em_image_decoder_dsc_t *dsc);
    void (*close_cb)(em_image_decoder_t *decoder, em_image_decoder_dsc_t *dsc);
};

/**********************
 *   INTERNAL API
 **********************/

em_image_format_t em_image_detect_format(const void *src);
esp_err_t em_image_decoder_register(em_image_decoder_t *decoder);
esp_err_t em_image_decoder_info(em_image_decoder_dsc_t *dsc, em_image_header_t *header);
esp_err_t em_image_decoder_open(em_image_decoder_dsc_t *dsc);
void em_image_decoder_close(em_image_decoder_dsc_t *dsc);
esp_err_t em_image_decoder_init(void);
esp_err_t em_image_decoder_deinit(void);
esp_err_t em_image_decoder_register_jpeg(void);
esp_err_t em_image_decoder_unregister_jpeg(void);

#ifdef __cplusplus
}
#endif
