#include "roster_app.h"

#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <nvs_flash.h>

namespace {
void RosterTaskEntry(void*) {
    static RosterApp app;
    if (!app.Init()) {
        ESP_LOGE("main", "RosterApp initialization failed");
        vTaskDelete(nullptr);
        return;
    }
    app.Run();
    vTaskDelete(nullptr);
}
}  // namespace

extern "C" void app_main(void) {
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    ESP_ERROR_CHECK(xTaskCreatePinnedToCore(RosterTaskEntry, "roster_task", 32768, nullptr, 5,
                                            nullptr, 0) == pdPASS
                        ? ESP_OK
                        : ESP_ERR_NO_MEM);
}
