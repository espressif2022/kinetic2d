#include "stage_app.h"

#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <nvs_flash.h>

static void stage_task_entry(void *arg) {
    (void)arg;
    static stage_app_t app;
    if (!stage_app_init(&app)) {
        ESP_LOGE("main", "StageApp initialization failed");
        vTaskDelete(NULL);
        return;
    }
    stage_app_run(&app);
    vTaskDelete(NULL);
}

void app_main(void) {
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    /* Pin rendering/UI to Core 1 so Core 0 stays dedicated to BT Controller & Bluedroid. */
    const BaseType_t app_core = (CONFIG_SOC_CPU_CORES_NUM > 1) ? 1 : 0;
    ESP_ERROR_CHECK(xTaskCreatePinnedToCore(stage_task_entry, "stage_task", 32768, NULL, 5,
                                            NULL, app_core) == pdPASS
                        ? ESP_OK
                        : ESP_FAIL);
}
