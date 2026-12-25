/*
 * SPDX-FileCopyrightText: 2024 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*********************
 *      INCLUDES
 *********************/
#include <string.h>

#include "esp_err.h"
#include "esp_log.h"
#include "esp_check.h"
#define EM_LOG_MODULE EM_LOG_MODULE_IMG_DEC
#include "emote_motion/common/em_log_priv.h"

#include "emote_motion/widget/img/em_img_dec_priv.h"

/*********************
 *      DEFINES
 *********************/

#define EM_IMAGE_DECODER_MAX_COUNT 8

/**********************
 *      TYPEDEFS
 **********************/

/**********************
 *  STATIC PROTOTYPES
 **********************/

static esp_err_t em_img_dec_c_array_info_cb(em_image_decoder_t *decoder, em_image_decoder_dsc_t *dsc, em_image_header_t *header);
static esp_err_t em_img_dec_c_array_open_cb(em_image_decoder_t *decoder, em_image_decoder_dsc_t *dsc);
static void em_img_dec_c_array_close_cb(em_image_decoder_t *decoder, em_image_decoder_dsc_t *dsc);
static const void *em_image_decoder_get_payload(const em_image_decoder_dsc_t *dsc);

/**********************
 *  STATIC VARIABLES
 **********************/

static const char *TAG = "img_dec";
static em_image_decoder_t *s_registered_decoders[EM_IMAGE_DECODER_MAX_COUNT] = {NULL};
static uint8_t s_decoder_count = 0;

static em_image_decoder_t s_em_img_decoder_c_array = {
    .name = "c_array",
    .info_cb = em_img_dec_c_array_info_cb,
    .open_cb = em_img_dec_c_array_open_cb,
    .close_cb = em_img_dec_c_array_close_cb,
};

/**********************
 *   STATIC FUNCTIONS
 **********************/

static const void *em_image_decoder_get_payload(const em_image_decoder_dsc_t *dsc)
{
    if (dsc == NULL) {
        return NULL;
    }

    switch (dsc->src.type) {
    case EM_IMG_SRC_TYPE_IMAGE_DSC:
        return dsc->src.data;
    default:
        return NULL;
    }
}

/**********************
 *   PUBLIC FUNCTIONS
 **********************/

em_image_format_t em_image_detect_format(const void *src)
{
    if (src == NULL) {
        return EM_IMAGE_FORMAT_UNKNOWN;
    }

    uint8_t *byte_ptr = (uint8_t *)src;

    if (byte_ptr[0] == C_ARRAY_HEADER_MAGIC) {
        return EM_IMAGE_FORMAT_C_ARRAY;
    }

    return EM_IMAGE_FORMAT_UNKNOWN;
}

esp_err_t em_image_decoder_register(em_image_decoder_t *decoder)
{
    if (decoder == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    if (s_decoder_count >= EM_IMAGE_DECODER_MAX_COUNT) {
        EM_LOGE(TAG, "register image decoder: decoder registry is full");
        return ESP_ERR_NO_MEM;
    }

    s_registered_decoders[s_decoder_count] = decoder;
    s_decoder_count++;

    EM_LOGD(TAG, "register image decoder: %s", decoder->name);
    return ESP_OK;
}

esp_err_t em_image_decoder_info(em_image_decoder_dsc_t *dsc, em_image_header_t *header)
{
    if (dsc == NULL || header == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    for (int i = 0; i < s_decoder_count; i++) {
        em_image_decoder_t *decoder = s_registered_decoders[i];
        if (decoder && decoder->info_cb) {
            esp_err_t ret = decoder->info_cb(decoder, dsc, header);
            if (ret == ESP_OK) {
                EM_LOGD(TAG, "probe image decoder: %s matched source", decoder->name);
                return ESP_OK;
            }
        }
    }

    EM_LOGW(TAG, "probe image decoder: no decoder matched source");
    return ESP_ERR_INVALID_ARG;
}

esp_err_t em_image_decoder_open(em_image_decoder_dsc_t *dsc)
{
    if (dsc == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    for (int i = 0; i < s_decoder_count; i++) {
        em_image_decoder_t *decoder = s_registered_decoders[i];
        if (decoder && decoder->open_cb) {
            esp_err_t ret = decoder->open_cb(decoder, dsc);
            if (ret == ESP_OK) {
                EM_LOGD(TAG, "open image decoder: %s opened source", decoder->name);
                return ESP_OK;
            }
        }
    }

    EM_LOGW(TAG, "open image decoder: no decoder could open source");
    return ESP_ERR_INVALID_ARG;
}

void em_image_decoder_close(em_image_decoder_dsc_t *dsc)
{
    if (dsc == NULL) {
        return;
    }

    for (int i = 0; i < s_decoder_count; i++) {
        em_image_decoder_t *decoder = s_registered_decoders[i];
        if (decoder && decoder->close_cb) {
            decoder->close_cb(decoder, dsc);
        }
    }
}

static esp_err_t em_img_dec_c_array_info_cb(em_image_decoder_t *decoder, em_image_decoder_dsc_t *dsc, em_image_header_t *header)
{
    (void)decoder;

    const void *payload = em_image_decoder_get_payload(dsc);

    if (payload == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    em_image_format_t format = em_image_detect_format(payload);
    if (format != EM_IMAGE_FORMAT_C_ARRAY) {
        return ESP_ERR_INVALID_ARG;
    }

    const em_image_dsc_t *image_desc = (const em_image_dsc_t *)payload;
    memcpy(header, &image_desc->header, sizeof(em_image_header_t));

    return ESP_OK;
}

static esp_err_t em_img_dec_c_array_open_cb(em_image_decoder_t *decoder, em_image_decoder_dsc_t *dsc)
{
    (void)decoder;

    const void *payload = em_image_decoder_get_payload(dsc);

    if (payload == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    em_image_format_t format = em_image_detect_format(payload);
    if (format != EM_IMAGE_FORMAT_C_ARRAY) {
        return ESP_ERR_INVALID_ARG;
    }

    const em_image_dsc_t *image_desc = (const em_image_dsc_t *)payload;
    dsc->data = image_desc->data;
    dsc->data_size = image_desc->data_size;

    return ESP_OK;
}

static void em_img_dec_c_array_close_cb(em_image_decoder_t *decoder, em_image_decoder_dsc_t *dsc)
{
    (void)decoder;
    (void)dsc;
}

esp_err_t em_image_decoder_init(void)
{
    esp_err_t ret = em_image_decoder_register(&s_em_img_decoder_c_array);
    if (ret != ESP_OK) {
        return ret;
    }

    ret = em_image_decoder_register_jpeg();
    if (ret != ESP_OK) {
        em_image_decoder_deinit();
        return ret;
    }

    EM_LOGD(TAG, "init image decoder: %d decoders registered", s_decoder_count);
    return ESP_OK;
}

esp_err_t em_image_decoder_deinit(void)
{
    em_image_decoder_unregister_jpeg();

    for (int i = 0; i < s_decoder_count; i++) {
        s_registered_decoders[i] = NULL;
    }

    s_decoder_count = 0;

    EM_LOGD(TAG, "deinit image decoder: registry cleared");
    return ESP_OK;
}
