/* This prototype only needs raw RGB565/A8 assets, not JPEG decoding. */
#include "esp_err.h"
esp_err_t em_image_decoder_register_jpeg(void) { return ESP_OK; }
void em_image_decoder_unregister_jpeg(void) {}
