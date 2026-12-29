#include "stage_audio.h"

#include "bsp/esp_mosaico.h"
#include <esp_iris.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <math.h>
#include <string.h>

#include "stage_bt.h"
#include "stage_pulse.h"

static const char *const kTag = "StageAudio";

static void stage_audio_task(void *arg) {
    stage_audio_t *self = (stage_audio_t *)arg;
    static bt_pulse_t pulse;
    memset(&pulse, 0, sizeof(pulse));

    const unsigned init_vol = atomic_load(&self->volume);
    if (!stage_bt_start((uint8_t)init_vol)) {
        ESP_LOGE(kTag, "Could not start Bluetooth A2DP sink");
        atomic_store(&self->running, false);
        vTaskDelete(NULL);
        return;
    }

    esp_codec_dev_handle_t codec = bsp_audio_codec_speaker_init();
    esp_codec_dev_sample_info_t format;
    memset(&format, 0, sizeof(format));
    format.sample_rate = BSP_AUDIO_DEFAULT_SAMPLE_RATE;
    format.bits_per_sample = BSP_AUDIO_DEFAULT_BITS_PER_SAMPLE;
    format.channel = BSP_AUDIO_DEFAULT_CHANNELS;
    if (!codec || esp_codec_dev_open(codec, &format) != ESP_CODEC_DEV_OK) {
        ESP_LOGE(kTag, "Could not open speaker codec");
        stage_bt_stop();
        atomic_store(&self->running, false);
        vTaskDelete(NULL);
        return;
    }

    esp_codec_dev_handle_t mic = bsp_audio_codec_microphone_init();
    bool mic_open = (mic != NULL && esp_codec_dev_open(mic, &format) == ESP_CODEC_DEV_OK);
    if (mic_open) {
        (void)esp_codec_dev_set_in_gain(mic, 24.0f);
    }

    unsigned volume = init_vol;
    bool bt_muted = true;
    bool bt_prefetch = true;
    unsigned bt_empty_streak = 0;
    int16_t bt_last_l = 0;
    int16_t bt_last_r = 0;
    (void)esp_codec_dev_set_out_vol(codec, (int)volume);
    (void)esp_codec_dev_set_out_mute(codec, true);

    atomic_store(&self->ready, true);
    ESP_LOGI(kTag, "BT Speaker audio pipeline ready (48 kHz)");

    static int16_t mic_pcm[STAGE_AUDIO_BLOCK_FRAMES * 2];
    int16_t tx_pcm[STAGE_AUDIO_BLOCK_FRAMES * 2];
    const size_t block_bytes = (size_t)STAGE_AUDIO_BLOCK_FRAMES * 2u * sizeof(int16_t);
    stage_rhythm_t rhythm;
    stage_rhythm_init(&rhythm);

    esp_iris_media_desc_t audio_description;
    memset(&audio_description, 0, sizeof(audio_description));
    audio_description.width = BSP_AUDIO_DEFAULT_SAMPLE_RATE;
    audio_description.height = 2;
    audio_description.stride = 2 * sizeof(int16_t);
    audio_description.format = ESP_IRIS_AUDIO_FORMAT_PCM_S16LE;

    while (atomic_load(&self->running)) {
        const uint32_t block = atomic_load(&self->blocks);
        const unsigned requested = atomic_load(&self->volume);
        if (requested != volume &&
            esp_codec_dev_set_out_vol(codec, (int)requested) == ESP_CODEC_DEV_OK) {
            volume = requested;
            stage_bt_set_local_volume((uint8_t)volume);
            if (!bt_prefetch &&
                esp_codec_dev_set_out_mute(codec, volume == 0) == ESP_CODEC_DEV_OK) {
                bt_muted = (volume == 0);
            }
        }
        stage_bt_status_t bt_st;
        stage_bt_get_status(&bt_st, true);
        if (bt_st.volume_dirty && (unsigned)bt_st.volume_percent != volume) {
            atomic_store(&self->volume, (unsigned)bt_st.volume_percent);
            if (esp_codec_dev_set_out_vol(codec, (int)bt_st.volume_percent) == ESP_CODEC_DEV_OK) {
                volume = (unsigned)bt_st.volume_percent;
                if (!bt_prefetch &&
                    esp_codec_dev_set_out_mute(codec, volume == 0) == ESP_CODEC_DEV_OK) {
                    bt_muted = (volume == 0);
                }
            }
        }
        stage_bt_poll_health();

        /* 160 ms initial prefetch to absorb Classic BT RF bursts. */
        if (bt_prefetch && stage_bt_buffered_bytes() >= block_bytes * 16u) {
            bt_prefetch = false;
            bt_empty_streak = 0;
            ESP_LOGI(kTag, "BT prefetch ready (%u bytes buffered)",
                     (unsigned)stage_bt_buffered_bytes());
        }

        int result = ESP_CODEC_DEV_OK;
        const bool have_pcm = !bt_prefetch &&
                              stage_bt_read_pcm(tx_pcm, STAGE_AUDIO_BLOCK_FRAMES, 12);
        if (have_pcm) {
            bt_empty_streak = 0;
            bt_last_l = tx_pcm[(STAGE_AUDIO_BLOCK_FRAMES - 1u) * 2u];
            bt_last_r = tx_pcm[(STAGE_AUDIO_BLOCK_FRAMES - 1u) * 2u + 1u];
            const bool want_mute = (volume == 0);
            if (want_mute != bt_muted &&
                esp_codec_dev_set_out_mute(codec, want_mute) == ESP_CODEC_DEV_OK) {
                bt_muted = want_mute;
            }
            stage_rhythm_update(&rhythm, tx_pcm, STAGE_AUDIO_BLOCK_FRAMES, block);
            update_bt_pulse(&pulse, &rhythm);
            atomic_store(&self->level, rhythm.level);
            atomic_store(&self->vocal_level, rhythm.vocal_level);
            atomic_store(&self->vocal_round, rhythm.vocal_round);
            atomic_store(&self->vocal_wide, rhythm.vocal_wide);
            atomic_store(&self->beat_period, rhythm.period);
            atomic_store(&self->beat_period_milli, (unsigned)(rhythm.period_blocks * 1000.0f + 0.5f));
            atomic_store(&self->beat_phase_milli, (unsigned)(rhythm.beat_phase * 1000.0f));
            atomic_store(&self->confidence_milli, (unsigned)(rhythm.confidence * 1000.0f + 0.5f));
            atomic_store(&self->beat_index, rhythm.beat_index);
            atomic_store(&self->onsets, rhythm.onsets);
            result = esp_codec_dev_write(codec, tx_pcm, sizeof(tx_pcm));
            if (result == ESP_CODEC_DEV_OK &&
                mic_open &&
                esp_iris_media_is_streaming(ESP_IRIS_CHANNEL_AUDIO) &&
                stage_bt_buffered_bytes() >= block_bytes * 4u &&
                esp_codec_dev_read(mic, mic_pcm, block_bytes) == ESP_CODEC_DEV_OK) {
                (void)esp_iris_media_submit(ESP_IRIS_CHANNEL_AUDIO, &audio_description,
                                            block + 1u, 0, (const uint8_t *)mic_pcm, block_bytes);
            }
            atomic_fetch_add(&self->blocks, 1u);
            if ((block + 1u) % 400u == 0u) {
                ESP_LOGI(kTag, "BT blocks=%lu level=%u vocal=%u onsets=%lu",
                         (unsigned long)(block + 1u),
                         atomic_load(&self->level),
                         atomic_load(&self->vocal_level),
                         (unsigned long)atomic_load(&self->onsets));
            }
        } else if (!bt_prefetch && ++bt_empty_streak <= 12u) {
            memset(tx_pcm, 0, sizeof(tx_pcm));
            if (bt_empty_streak == 1u && (bt_last_l != 0 || bt_last_r != 0)) {
                const unsigned fade_n = 64u;
                for (unsigned i = 0; i < fade_n; ++i) {
                    const int32_t scale = (int32_t)(fade_n - 1u - i);
                    tx_pcm[i * 2u] = (int16_t)(((int32_t)bt_last_l * scale) / (int32_t)fade_n);
                    tx_pcm[i * 2u + 1u] = (int16_t)(((int32_t)bt_last_r * scale) / (int32_t)fade_n);
                }
                bt_last_l = 0;
                bt_last_r = 0;
            }
            result = esp_codec_dev_write(codec, tx_pcm, sizeof(tx_pcm));
        } else {
            if (!bt_prefetch) {
                /* No PCM during rebuffering: do not carry the previous track's
                 * autocorrelation window into a new stream. */
                memset(&pulse, 0, sizeof(pulse));
                const uint32_t beat = rhythm.beat_index;
                stage_rhythm_init(&rhythm);
                rhythm.beat_index = beat;
            }
            bt_prefetch = true;
            bt_last_l = 0;
            bt_last_r = 0;
            if (!bt_muted && esp_codec_dev_set_out_mute(codec, true) == ESP_CODEC_DEV_OK) {
                bt_muted = true;
            }
            atomic_store(&self->level, (atomic_load(&self->level) * 3u) / 4u);
            atomic_store(&self->vocal_level, (atomic_load(&self->vocal_level) * 3u) / 4u);
            atomic_store(&self->vocal_round, (atomic_load(&self->vocal_round) * 3u) / 4u);
            atomic_store(&self->vocal_wide, 128u);
            const unsigned conf = atomic_load(&self->confidence_milli);
            atomic_store(&self->confidence_milli, (conf * 9u) / 10u);
            vTaskDelay(pdMS_TO_TICKS(10));
        }

        if (result != ESP_CODEC_DEV_OK) {
            ESP_LOGE(kTag, "Codec I/O failed: %d", result);
            break;
        }
    }

    atomic_store(&self->ready, false);
    if (mic_open) {
        esp_codec_dev_close(mic);
    }
    esp_codec_dev_close(codec);
    stage_bt_stop();
    vTaskDelete(NULL);
}

bool stage_audio_start(stage_audio_t *audio, unsigned initial_volume) {
    memset(audio, 0, sizeof(*audio));
    atomic_init(&audio->volume, initial_volume);
    atomic_init(&audio->running, true);
    atomic_init(&audio->ready, false);
    atomic_init(&audio->blocks, 0);
    atomic_init(&audio->onsets, 0);
    atomic_init(&audio->beat_index, 0);
    atomic_init(&audio->level, 0);
    atomic_init(&audio->vocal_level, 0);
    atomic_init(&audio->vocal_round, 0);
    atomic_init(&audio->vocal_wide, 128);
    atomic_init(&audio->beat_period, 50);
    atomic_init(&audio->beat_period_milli, 50000);
    atomic_init(&audio->beat_phase_milli, 0);
    atomic_init(&audio->confidence_milli, 0);

    const BaseType_t audio_core = (CONFIG_SOC_CPU_CORES_NUM > 1) ? 1 : 0;
    if (xTaskCreatePinnedToCore(stage_audio_task, "stage_audio", 12288, audio, 6,
                                NULL, audio_core) != pdPASS) {
        atomic_store(&audio->running, false);
        return false;
    }
    return true;
}
