#ifndef TIANYI_STAGE_PREFERENCES_H
#define TIANYI_STAGE_PREFERENCES_H

#include <stdint.h>

typedef enum {
    STAGE_PREF_VOLUME,
    STAGE_PREF_BRIGHTNESS,
    STAGE_PREF_TIMEOUT,
    STAGE_PREF_LANGUAGE,
    STAGE_PREF_THEME,
    STAGE_PREF_MODE,
    STAGE_PREF_COUNT,
} stage_pref_id_t;

enum {
    STAGE_LANG_EN = 1,
    STAGE_LANG_ZH = 2,
};

typedef struct {
    uint32_t value[STAGE_PREF_COUNT];
} stage_preferences_t;

void stage_preferences_load(stage_preferences_t *prefs);
void stage_preferences_save(const stage_preferences_t *prefs, unsigned changed);
void stage_preferences_follow_vibe(stage_preferences_t *prefs);

#endif /* TIANYI_STAGE_PREFERENCES_H */
