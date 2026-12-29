#ifndef TIANYI_STAGE_BT_H
#define TIANYI_STAGE_BT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool initialized;
    bool active;
    bool connected;
    bool streaming;
    bool playing;
    uint32_t sample_rate;
    uint32_t revision;
    uint8_t volume_percent;
    bool volume_dirty;
    char device_name[32];
    char peer_name[48];
    char title[96];
    char artist[96];
} stage_bt_status_t;

bool stage_bt_start(uint8_t initial_volume_percent);
void stage_bt_stop(void);
void stage_bt_set_local_volume(uint8_t volume_percent);
bool stage_bt_read_pcm(int16_t *out_stereo_48k, unsigned frames, uint32_t wait_ms);
size_t stage_bt_buffered_bytes(void);
void stage_bt_poll_health(void);
void stage_bt_get_status(stage_bt_status_t *out, bool clear_volume_dirty);
void stage_bt_toggle_play_pause(void);
void stage_bt_next_track(void);
void stage_bt_prev_track(void);

#ifdef __cplusplus
}
#endif

#endif /* TIANYI_STAGE_BT_H */
