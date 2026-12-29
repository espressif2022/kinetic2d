#include "stage_preferences.h"

#include <mosaico_recovery_contract.h>
#include <nvs.h>
#include <nvs_flash.h>

static const char *const kPreferenceKeys[] = {"volume", "brightness", "timeout", "lang", "theme", "mode"};
static const uint32_t kMinimum[] = {0, 20, 0, STAGE_LANG_EN, 0, 0};
static const uint32_t kMaximum[] = {100, 100, 600, STAGE_LANG_ZH, 2, 2};

static void read_value(nvs_handle_t nvs, stage_preferences_t *prefs, stage_pref_id_t id) {
    uint32_t value;
    if (nvs_get_u32(nvs, kPreferenceKeys[id], &value) == ESP_OK &&
        value >= kMinimum[id] && value <= kMaximum[id]) {
        prefs->value[id] = value;
    }
}

void stage_preferences_load(stage_preferences_t *prefs) {
    *prefs = (stage_preferences_t){.value = {55, 80, 0, STAGE_LANG_ZH}};

    nvs_handle_t nvs;
    if (nvs_flash_init_partition(MOSAICO_SYSMETA_PARTITION) == ESP_OK &&
        nvs_open_from_partition(MOSAICO_SYSMETA_PARTITION, "vibe_prefs", NVS_READONLY, &nvs) == ESP_OK) {
        read_value(nvs, prefs, STAGE_PREF_BRIGHTNESS);
        read_value(nvs, prefs, STAGE_PREF_TIMEOUT);
        read_value(nvs, prefs, STAGE_PREF_LANGUAGE);
        nvs_close(nvs);
    }
    if (nvs_open("stage_prefs", NVS_READONLY, &nvs) == ESP_OK) {
        for (int i = 0; i < STAGE_PREF_COUNT; ++i) read_value(nvs, prefs, (stage_pref_id_t)i);
        nvs_close(nvs);
    }
}

void stage_preferences_save(const stage_preferences_t *prefs, unsigned changed) {
    nvs_handle_t nvs;
    if (nvs_open("stage_prefs", NVS_READWRITE, &nvs) == ESP_OK) {
        for (int i = 0; i < STAGE_PREF_COUNT; ++i) {
            if (changed & (1u << i)) (void)nvs_set_u32(nvs, kPreferenceKeys[i], prefs->value[i]);
        }
        (void)nvs_commit(nvs);
        nvs_close(nvs);
    }
}

void stage_preferences_follow_vibe(stage_preferences_t *prefs) {
    nvs_handle_t nvs;
    if (nvs_open("stage_prefs", NVS_READWRITE, &nvs) == ESP_OK) {
        (void)nvs_erase_key(nvs, kPreferenceKeys[STAGE_PREF_BRIGHTNESS]);
        (void)nvs_erase_key(nvs, kPreferenceKeys[STAGE_PREF_TIMEOUT]);
        (void)nvs_commit(nvs);
        nvs_close(nvs);
    }
    stage_preferences_t inherited;
    stage_preferences_load(&inherited);
    prefs->value[STAGE_PREF_BRIGHTNESS] = inherited.value[STAGE_PREF_BRIGHTNESS];
    prefs->value[STAGE_PREF_TIMEOUT] = inherited.value[STAGE_PREF_TIMEOUT];
}
