#include "stage_bt.h"

#include <esp_a2dp_api.h>
#include <esp_avrc_api.h>
#include <esp_bt.h>
#include <esp_bt_device.h>
#include <esp_bt_main.h>
#include <esp_gap_bt_api.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>
#include "sdkconfig.h"
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/ringbuf.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include <inttypes.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef CONFIG_TIANYI_HCI_DIAGNOSTICS
void stage_hci_log(uint32_t now_ms, uint32_t pcm_packets, uint32_t pcm_ms, bool streaming, bool force);
#endif

static const char *const kTag = "StageBT";
static const char *const kBtDeviceName = "Kinetic-Stage";

#define BT_RINGBUF_BYTES         (192u * 1024u)
#define BT_OUT_SAMPLE_RATE       48000u
/* BR DH5 carries ~723 kbps (>2x SBC 328 kbps) while avoiding EDR 2-DH5/3-DH5 mid-song stalls on S31. */
#define BT_RESTRICT_BR_ONLY      1
/* PulseAudio/BlueZ can hold an IDLE A2DP transport open for ~5s after a track finishes before suspending;
 * probe/suspend only after 6.5s of silence, and only disconnect if AVDTP SUSPEND itself gets no ACK / fails. */
#define BT_STALL_SUSPEND_US      (6500000LL)
#define BT_STALL_ACK_TIMEOUT_US  (4000000LL)
#define BT_STATS_LOG_PERIOD_US   (5000000LL)

typedef void (*bt_work_cb_t)(uint16_t event, void *param);

typedef struct {
    bt_work_cb_t cb;
    uint16_t event;
    void *param;
    bool free_meta;
} bt_work_msg_t;

typedef struct {
    SemaphoreHandle_t lock;
    QueueHandle_t work_queue;
    TaskHandle_t work_task;
    RingbufHandle_t ringbuf;
    StaticRingbuffer_t *rb_struct;
    uint8_t *rb_storage;

    bool stack_ready;
    _Atomic bool active;
    bool connected;
    bool streaming;
    bool playing;
    bool volume_dirty;
    bool abs_vol_notify;
    uint8_t local_vol_percent;
    uint8_t avrc_tl;
    esp_avrc_rn_evt_cap_mask_t peer_rn_cap;
    esp_bd_addr_t peer_bda;

    /* Owned by BTC_A2DP_SINK producer; reset requested via atomic flag. */
    _Atomic uint32_t src_rate;
    _Atomic uint8_t src_channels;
    _Atomic bool reset_resampler_req;
    uint32_t resamp_phase_q16;
    int16_t prev_l;
    int16_t prev_r;
    bool have_prev;

    /* Single-consumer ringbuf drain protocol (consumer = stage_audio task). */
    _Atomic uint32_t flush_gen;
    uint32_t drained_gen;

    uint32_t revision;
    char peer_name[48];
    char title[96];
    char artist[96];

    _Atomic uint32_t pkt_count;
    _Atomic uint32_t drop_count;
    _Atomic int64_t last_rx_us;

    int64_t stream_start_us;
    int64_t last_stats_log_us;
    uint32_t last_stats_pkts;
    uint8_t stall_stage; /* 0=healthy, 1=AVDTP suspend in flight, 2=disconnect requested */
    int64_t suspend_req_us;
    bool suspend_failed;
} bt_state_t;

static bt_state_t s_bt;
/* Used exclusively by the single Bluedroid BTC_A2DP_SINK task inside a2d_data_cb(). */
static int16_t s_resamp_out[1024 * 2];

static void lock_state(void) {
    if (s_bt.lock) xSemaphoreTake(s_bt.lock, portMAX_DELAY);
}

static void unlock_state(void) {
    if (s_bt.lock) xSemaphoreGive(s_bt.lock);
}

#if CONFIG_BT_AVRCP_ENABLED
static uint8_t alloc_tl(void) {
    const uint8_t tl = s_bt.avrc_tl & 0x0Fu;
    s_bt.avrc_tl = (uint8_t)((s_bt.avrc_tl + 1u) & 0x0Fu);
    return tl;
}
#endif

static void request_resampler_reset(void) {
    atomic_store(&s_bt.reset_resampler_req, true);
}

static void request_ringbuf_flush(void) {
    atomic_fetch_add(&s_bt.flush_gen, 1u);
}

/* Must only be called from the single consumer task (stage_audio) or when inactive. */
static void drain_ringbuf_consumer(void) {
    if (!s_bt.ringbuf) return;
    const uint32_t target_gen = atomic_load(&s_bt.flush_gen);
    if (s_bt.drained_gen == target_gen) return;
    size_t item_size = 0;
    for (;;) {
        void *item = xRingbufferReceiveUpTo(s_bt.ringbuf, &item_size, 0, 4096);
        if (!item || item_size == 0) break;
        vRingbufferReturnItem(s_bt.ringbuf, item);
    }
    s_bt.drained_gen = target_gen;
}

#if CONFIG_BT_AVRCP_ENABLED
static void copy_utf8_clean(char *dst, size_t cap, const uint8_t *src, int len) {
    if (!dst || cap == 0) return;
    if (!src || len <= 0) {
        dst[0] = '\0';
        return;
    }
    size_t n = (size_t)len;
    if (n >= cap) n = cap - 1u;
    memcpy(dst, src, n);
    dst[n] = '\0';
    /* Avoid splitting a trailing multi-byte UTF-8 character if truncated. */
    while (n > 0 && (dst[n - 1] & 0xC0) == 0x80) {
        size_t start = n - 1;
        while (start > 0 && (dst[start] & 0xC0) == 0x80) --start;
        const uint8_t lead = (uint8_t)dst[start];
        const size_t expected = (lead < 0x80) ? 1 : (lead < 0xE0) ? 2 : (lead < 0xF0) ? 3 : 4;
        if (n - start < expected) {
            dst[start] = '\0';
        }
        break;
    }
}
#endif

static bool dispatch_work(bt_work_cb_t cb, uint16_t event, const void *param, size_t size, bool copy_meta) {
    if (!s_bt.work_queue || !cb) return false;
    bt_work_msg_t msg = {.cb = cb, .event = event, .param = NULL, .free_meta = false};
    if (param && size > 0) {
        msg.param = malloc(size);
        if (!msg.param) return false;
        memcpy(msg.param, param, size);
        if (copy_meta) {
            const esp_avrc_ct_cb_param_t *src = (const esp_avrc_ct_cb_param_t *)param;
            esp_avrc_ct_cb_param_t *dst = (esp_avrc_ct_cb_param_t *)msg.param;
            if (src->meta_rsp.attr_text && src->meta_rsp.attr_length > 0) {
                dst->meta_rsp.attr_text = malloc((size_t)src->meta_rsp.attr_length + 1u);
                if (dst->meta_rsp.attr_text) {
                    memcpy(dst->meta_rsp.attr_text, src->meta_rsp.attr_text, (size_t)src->meta_rsp.attr_length);
                    dst->meta_rsp.attr_text[src->meta_rsp.attr_length] = '\0';
                    msg.free_meta = true;
                }
            } else {
                dst->meta_rsp.attr_text = NULL;
            }
        }
    }
    if (xQueueSend(s_bt.work_queue, &msg, 0) != pdPASS) {
        if (msg.free_meta && msg.param) {
            free(((esp_avrc_ct_cb_param_t *)msg.param)->meta_rsp.attr_text);
        }
        free(msg.param);
        return false;
    }
    return true;
}

static void work_task_entry(void *arg) {
    (void)arg;
    bt_work_msg_t msg;
    while (xQueueReceive(s_bt.work_queue, &msg, portMAX_DELAY) == pdPASS) {
        if (msg.cb) msg.cb(msg.event, msg.param);
        if (msg.free_meta && msg.param) {
            free(((esp_avrc_ct_cb_param_t *)msg.param)->meta_rsp.attr_text);
        }
        free(msg.param);
    }
    vTaskDelete(NULL);
}

#if CONFIG_BT_AVRCP_ENABLED
static void request_metadata(void) {
    const uint8_t mask = ESP_AVRC_MD_ATTR_TITLE | ESP_AVRC_MD_ATTR_ARTIST;
    (void)esp_avrc_ct_send_metadata_cmd(alloc_tl(), mask);
}

static void register_ct_notifications(void) {
    if (esp_avrc_rn_evt_bit_mask_operation(ESP_AVRC_BIT_MASK_OP_TEST, &s_bt.peer_rn_cap,
                                           ESP_AVRC_RN_TRACK_CHANGE)) {
        (void)esp_avrc_ct_send_register_notification_cmd(alloc_tl(), ESP_AVRC_RN_TRACK_CHANGE, 0);
    }
    if (esp_avrc_rn_evt_bit_mask_operation(ESP_AVRC_BIT_MASK_OP_TEST, &s_bt.peer_rn_cap,
                                           ESP_AVRC_RN_PLAY_STATUS_CHANGE)) {
        (void)esp_avrc_ct_send_register_notification_cmd(alloc_tl(), ESP_AVRC_RN_PLAY_STATUS_CHANGE, 0);
    }
}
#endif

static void copy_utf8_cstr(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t len = strnlen(src, cap - 1);
    while (len > 0 && (((uint8_t)src[len] & 0xC0u) == 0x80u)) {
        --len;
    }
    memcpy(dst, src, len);
    dst[len] = '\0';
}

static void gap_cb(esp_bt_gap_cb_event_t event, esp_bt_gap_cb_param_t *param) {
    switch (event) {
    case ESP_BT_GAP_AUTH_CMPL_EVT:
        if (param->auth_cmpl.stat == ESP_BT_STATUS_SUCCESS) {
            lock_state();
            copy_utf8_cstr(s_bt.peer_name, sizeof(s_bt.peer_name),
                           (const char *)param->auth_cmpl.device_name);
            ++s_bt.revision;
            unlock_state();
            ESP_LOGI(kTag, "Paired/authenticated with: %s", param->auth_cmpl.device_name);
        } else {
            ESP_LOGW(kTag, "Auth failed: status=%d", param->auth_cmpl.stat);
        }
        break;
    case ESP_BT_GAP_CFM_REQ_EVT:
        (void)esp_bt_gap_ssp_confirm_reply(param->cfm_req.bda, true);
        break;
    case ESP_BT_GAP_PIN_REQ_EVT: {
        esp_bt_pin_code_t pin = {'0', '0', '0', '0'};
        (void)esp_bt_gap_pin_reply(param->pin_req.bda, true, 4, pin);
        break;
    }
    case ESP_BT_GAP_MODE_CHG_EVT:
        ESP_LOGI(kTag, "GAP mode=%d%s interval=%.2f ms",
                 param->mode_chg.mode,
                 param->mode_chg.mode == ESP_BT_PM_MD_SNIFF ? " (SNIFF)" : "",
                 param->mode_chg.interval * 0.625f);
        break;
    case ESP_BT_GAP_READ_RSSI_DELTA_EVT:
        ESP_LOGI(kTag, "GAP RSSI delta=%d status=0x%x",
                 (int)param->read_rssi_delta.rssi_delta, param->read_rssi_delta.stat);
        break;
    case ESP_BT_GAP_ACL_CONN_CMPL_STAT_EVT: {
        ESP_LOGI(kTag, "ACL connected status=0x%x", param->acl_conn_cmpl_stat.stat);
#if BT_RESTRICT_BR_ONLY
        if (param->acl_conn_cmpl_stat.stat == ESP_BT_STATUS_SUCCESS) {
            const esp_bt_acl_pkt_type_t pkt_mask =
                ESP_BT_ACL_PKT_TYPES_MASK_DM1 | ESP_BT_ACL_PKT_TYPES_MASK_DH1 |
                ESP_BT_ACL_PKT_TYPES_MASK_DM3 | ESP_BT_ACL_PKT_TYPES_MASK_DH3 |
                ESP_BT_ACL_PKT_TYPES_MASK_DM5 | ESP_BT_ACL_PKT_TYPES_MASK_DH5 |
                ESP_BT_ACL_PKT_TYPES_MASK_NO_2_DH1 | ESP_BT_ACL_PKT_TYPES_MASK_NO_3_DH1 |
                ESP_BT_ACL_PKT_TYPES_MASK_NO_2_DH3 | ESP_BT_ACL_PKT_TYPES_MASK_NO_3_DH3 |
                ESP_BT_ACL_PKT_TYPES_MASK_NO_2_DH5 | ESP_BT_ACL_PKT_TYPES_MASK_NO_3_DH5;
            const esp_err_t pkt_err = esp_bt_gap_set_acl_pkt_types(param->acl_conn_cmpl_stat.bda, pkt_mask);
            ESP_LOGI(kTag, "Restrict ACL pkt_types=0x%04x err=%s",
                     (unsigned)pkt_mask, esp_err_to_name(pkt_err));
        }
#endif
        break;
    }
    case ESP_BT_GAP_ACL_PKT_TYPE_CHANGED_EVT:
        ESP_LOGI(kTag, "ACL pkt_types changed status=0x%x mask=0x%04x",
                 param->set_acl_pkt_types.status, (unsigned)param->set_acl_pkt_types.pkt_types);
        break;
    case ESP_BT_GAP_ACL_DISCONN_CMPL_STAT_EVT:
        ESP_LOGI(kTag, "ACL disconnected reason=0x%x", param->acl_disconn_cmpl_stat.reason);
        break;
    default:
        break;
    }
}

static void a2d_work_hdl(uint16_t event, void *param) {
    const esp_a2d_cb_param_t *a2d = (const esp_a2d_cb_param_t *)param;
    switch (event) {
    case ESP_A2D_PROF_STATE_EVT:
        ESP_LOGI(kTag, "A2DP init state=%d", a2d->a2d_prof_stat.init_state);
        if (a2d->a2d_prof_stat.init_state == ESP_A2D_INIT_SUCCESS) {
            (void)esp_a2d_sink_get_delay_value();
        }
        break;
    case ESP_A2D_SNK_GET_DELAY_VALUE_EVT:
        (void)esp_a2d_sink_set_delay_value(a2d->a2d_get_delay_value_stat.delay_value + 50);
        break;
    case ESP_A2D_SNK_SET_DELAY_VALUE_EVT:
        ESP_LOGI(kTag, "A2DP delay report state=%d val=%u",
                 a2d->a2d_set_delay_value_stat.set_state,
                 (unsigned)a2d->a2d_set_delay_value_stat.delay_value);
        break;
    case ESP_A2D_SNK_PSC_CFG_EVT:
        ESP_LOGI(kTag, "A2DP PSC cfg mask=0x%x", (unsigned)a2d->a2d_psc_cfg_stat.psc_mask);
        break;
    case ESP_A2D_MEDIA_CTRL_ACK_EVT:
        ESP_LOGI(kTag, "A2DP media ctrl ack cmd=%d status=%d",
                 a2d->media_ctrl_stat.cmd, a2d->media_ctrl_stat.status);
        if (a2d->media_ctrl_stat.cmd == ESP_A2D_MEDIA_CTRL_SUSPEND) {
            lock_state();
            if (a2d->media_ctrl_stat.status == ESP_A2D_MEDIA_CTRL_ACK_SUCCESS) {
                /* AVDTP cleanly moved back to OPEN; keep connection alive so replay sends fresh AVDTP_START. */
                s_bt.streaming = false;
                s_bt.playing = false;
                s_bt.stall_stage = 0;
                s_bt.suspend_req_us = 0;
                s_bt.suspend_failed = false;
                request_resampler_reset();
                request_ringbuf_flush();
                ++s_bt.revision;
            } else {
                s_bt.suspend_failed = true;
            }
            unlock_state();
        }
        break;
    case ESP_A2D_CONNECTION_STATE_EVT: {
        const bool conn = (a2d->conn_stat.state == ESP_A2D_CONNECTION_STATE_CONNECTED);
        const bool disc = (a2d->conn_stat.state == ESP_A2D_CONNECTION_STATE_DISCONNECTED);
        lock_state();
        if (conn) {
            s_bt.connected = true;
            s_bt.stall_stage = 0;
            s_bt.suspend_req_us = 0;
            s_bt.suspend_failed = false;
            memcpy(s_bt.peer_bda, a2d->conn_stat.remote_bda, sizeof(esp_bd_addr_t));
            ++s_bt.revision;
        } else if (disc) {
            s_bt.connected = false;
            s_bt.streaming = false;
            s_bt.playing = false;
            s_bt.stall_stage = 0;
            s_bt.suspend_req_us = 0;
            s_bt.suspend_failed = false;
            s_bt.title[0] = '\0';
            s_bt.artist[0] = '\0';
            s_bt.peer_name[0] = '\0';
            memset(s_bt.peer_bda, 0, sizeof(esp_bd_addr_t));
            request_resampler_reset();
            request_ringbuf_flush();
            ++s_bt.revision;
        }
        const bool active = atomic_load(&s_bt.active);
        unlock_state();
        if (conn) {
            (void)esp_bt_gap_set_scan_mode(ESP_BT_NON_CONNECTABLE, ESP_BT_NON_DISCOVERABLE);
            ESP_LOGI(kTag, "A2DP connected");
        } else if (disc && active) {
            (void)esp_bt_gap_set_scan_mode(ESP_BT_CONNECTABLE, ESP_BT_GENERAL_DISCOVERABLE);
            ESP_LOGI(kTag, "A2DP disconnected (rsn=%d); discoverable again", a2d->conn_stat.disc_rsn);
        }
        break;
    }
    case ESP_A2D_AUDIO_STATE_EVT: {
        const bool started = (a2d->audio_stat.state == ESP_A2D_AUDIO_STATE_STARTED);
        const int64_t now_us = esp_timer_get_time();
        lock_state();
        s_bt.streaming = started;
        if (started) {
            s_bt.playing = true;
            s_bt.stream_start_us = now_us;
            s_bt.stall_stage = 0;
            s_bt.suspend_req_us = 0;
            s_bt.suspend_failed = false;
            atomic_store(&s_bt.last_rx_us, now_us);
            request_resampler_reset();
        } else {
            s_bt.playing = false;
            s_bt.stall_stage = 0;
            s_bt.suspend_req_us = 0;
            s_bt.suspend_failed = false;
            request_resampler_reset();
            request_ringbuf_flush();
        }
        ++s_bt.revision;
        unlock_state();
        ESP_LOGI(kTag, "A2DP audio state=%s (raw=%d pkts=%" PRIu32 " drops=%" PRIu32 ")",
                 started ? "STARTED" : "SUSPENDED",
                 (int)a2d->audio_stat.state,
                 atomic_load(&s_bt.pkt_count),
                 atomic_load(&s_bt.drop_count));
        break;
    }
    case ESP_A2D_AUDIO_CFG_EVT:
        if (a2d->audio_cfg.mcc.type == ESP_A2D_MCT_SBC) {
            uint32_t rate = 44100;
            const uint8_t sf = a2d->audio_cfg.mcc.cie.sbc_info.samp_freq;
            if (sf & ESP_A2D_SBC_CIE_SF_48K) rate = 48000;
            else if (sf & ESP_A2D_SBC_CIE_SF_44K) rate = 44100;
            else if (sf & ESP_A2D_SBC_CIE_SF_32K) rate = 32000;
            else if (sf & ESP_A2D_SBC_CIE_SF_16K) rate = 16000;
            const uint8_t ch = (a2d->audio_cfg.mcc.cie.sbc_info.ch_mode & ESP_A2D_SBC_CIE_CH_MODE_MONO) ? 1u : 2u;
            atomic_store(&s_bt.src_rate, rate);
            atomic_store(&s_bt.src_channels, ch);
            request_resampler_reset();
            const unsigned max_bitpool = a2d->audio_cfg.mcc.cie.sbc_info.max_bitpool;
            ESP_LOGI(kTag, "A2DP SBC config: %" PRIu32 " Hz, %u ch, max bitpool=%u",
                     rate, (unsigned)ch, max_bitpool);
            if (max_bitpool > CONFIG_TIANYI_SBC_MAX_BITPOOL) {
                ESP_LOGW(kTag, "Source negotiated above requested SBC limit %u, check cached capabilities",
                         (unsigned)CONFIG_TIANYI_SBC_MAX_BITPOOL);
            }
        }
        break;
    default:
        break;
    }
}

static void a2d_cb(esp_a2d_cb_event_t event, esp_a2d_cb_param_t *param) {
    switch (event) {
    case ESP_A2D_PROF_STATE_EVT:
    case ESP_A2D_SNK_GET_DELAY_VALUE_EVT:
    case ESP_A2D_SNK_SET_DELAY_VALUE_EVT:
    case ESP_A2D_SNK_PSC_CFG_EVT:
    case ESP_A2D_MEDIA_CTRL_ACK_EVT:
    case ESP_A2D_CONNECTION_STATE_EVT:
    case ESP_A2D_AUDIO_STATE_EVT:
    case ESP_A2D_AUDIO_CFG_EVT:
        (void)dispatch_work(a2d_work_hdl, (uint16_t)event, param, sizeof(esp_a2d_cb_param_t), false);
        break;
    default:
        break;
    }
}

static void push_pcm_block(const int16_t *stereo, size_t frames) {
    if (!s_bt.ringbuf || frames == 0) return;
    const size_t bytes = frames * 2u * sizeof(int16_t);
    if (xRingbufferSend(s_bt.ringbuf, stereo, bytes, 0) != pdTRUE) {
        atomic_fetch_add(&s_bt.drop_count, 1u);
    }
}

/* Hot path on Bluedroid BTC_A2DP_SINK task: zero UART logging, zero mutexes, batched ringbuf push. */
static void a2d_data_cb(const uint8_t *data, uint32_t len) {
    if (!atomic_load(&s_bt.active) || !s_bt.ringbuf || !data || len < 4u) return;

    atomic_fetch_add(&s_bt.pkt_count, 1u);
    atomic_store(&s_bt.last_rx_us, esp_timer_get_time());

    if (atomic_exchange(&s_bt.reset_resampler_req, false)) {
        s_bt.resamp_phase_q16 = 0u;
        s_bt.prev_l = 0;
        s_bt.prev_r = 0;
        s_bt.have_prev = false;
    }

    const uint32_t rate_raw = atomic_load(&s_bt.src_rate);
    const uint8_t ch_raw = atomic_load(&s_bt.src_channels);
    const uint32_t src_rate = rate_raw ? rate_raw : 44100u;
    const uint8_t src_ch = ch_raw ? ch_raw : 2u;
    const int16_t *in = (const int16_t *)data;
    const size_t in_frames = (size_t)len / ((size_t)src_ch * sizeof(int16_t));
    if (in_frames == 0) return;

    if (src_rate == BT_OUT_SAMPLE_RATE && src_ch == 2u) {
        push_pcm_block(in, in_frames);
        return;
    }

    const size_t cap_frames = sizeof(s_resamp_out) / (2u * sizeof(int16_t));
    size_t out_frames = 0;
    const uint32_t step_q16 = (uint32_t)(((uint64_t)src_rate << 16) / BT_OUT_SAMPLE_RATE);

    if (!s_bt.have_prev) {
        s_bt.prev_l = in[0];
        s_bt.prev_r = (src_ch == 2u) ? in[1] : in[0];
        s_bt.have_prev = true;
        s_bt.resamp_phase_q16 = 0u;
    }

    int16_t cur_l = s_bt.prev_l;
    int16_t cur_r = s_bt.prev_r;
    size_t idx = 0;
    uint32_t phase = s_bt.resamp_phase_q16;

    while (idx < in_frames) {
        cur_l = in[idx * src_ch];
        cur_r = (src_ch == 2u) ? in[idx * src_ch + 1u] : cur_l;
        while (phase < 65536u) {
            const int32_t frac = (int32_t)(phase & 0xFFFFu);
            const int32_t l = (int32_t)s_bt.prev_l + ((((int64_t)cur_l - s_bt.prev_l) * frac) >> 16);
            const int32_t r = (int32_t)s_bt.prev_r + ((((int64_t)cur_r - s_bt.prev_r) * frac) >> 16);
            s_resamp_out[out_frames * 2u] = (int16_t)l;
            s_resamp_out[out_frames * 2u + 1u] = (int16_t)r;
            ++out_frames;
            if (out_frames == cap_frames) {
                push_pcm_block(s_resamp_out, out_frames);
                out_frames = 0;
            }
            phase += step_q16;
        }
        phase -= 65536u;
        s_bt.prev_l = cur_l;
        s_bt.prev_r = cur_r;
        ++idx;
    }
    s_bt.resamp_phase_q16 = phase;
    if (out_frames > 0) {
        push_pcm_block(s_resamp_out, out_frames);
    }
}

#if CONFIG_BT_AVRCP_ENABLED
static void avrc_ct_work_hdl(uint16_t event, void *param) {
    const esp_avrc_ct_cb_param_t *rc = (const esp_avrc_ct_cb_param_t *)param;
    switch (event) {
    case ESP_AVRC_CT_CONNECTION_STATE_EVT:
        if (rc->conn_stat.connected) {
            (void)esp_avrc_ct_send_get_rn_capabilities_cmd(alloc_tl());
        } else {
            lock_state();
            s_bt.peer_rn_cap.bits = 0;
            unlock_state();
        }
        break;
    case ESP_AVRC_CT_GET_RN_CAPABILITIES_RSP_EVT:
        s_bt.peer_rn_cap.bits = rc->get_rn_caps_rsp.evt_set.bits;
        register_ct_notifications();
        request_metadata();
        break;
    case ESP_AVRC_CT_METADATA_RSP_EVT:
        if (rc->meta_rsp.attr_text) {
            lock_state();
            if (rc->meta_rsp.attr_id == ESP_AVRC_MD_ATTR_TITLE) {
                copy_utf8_clean(s_bt.title, sizeof(s_bt.title),
                                rc->meta_rsp.attr_text, rc->meta_rsp.attr_length);
                ++s_bt.revision;
            } else if (rc->meta_rsp.attr_id == ESP_AVRC_MD_ATTR_ARTIST) {
                copy_utf8_clean(s_bt.artist, sizeof(s_bt.artist),
                                rc->meta_rsp.attr_text, rc->meta_rsp.attr_length);
                ++s_bt.revision;
            }
            unlock_state();
            ESP_LOGI(kTag, "AVRCP attr=0x%x: %s", rc->meta_rsp.attr_id, rc->meta_rsp.attr_text);
        }
        break;
    case ESP_AVRC_CT_CHANGE_NOTIFY_EVT:
        if (rc->change_ntf.event_id == ESP_AVRC_RN_TRACK_CHANGE) {
            lock_state();
            s_bt.title[0] = '\0';
            s_bt.artist[0] = '\0';
            ++s_bt.revision;
            unlock_state();
            request_metadata();
            if (esp_avrc_rn_evt_bit_mask_operation(ESP_AVRC_BIT_MASK_OP_TEST, &s_bt.peer_rn_cap,
                                                   ESP_AVRC_RN_TRACK_CHANGE)) {
                (void)esp_avrc_ct_send_register_notification_cmd(alloc_tl(), ESP_AVRC_RN_TRACK_CHANGE, 0);
            }
        } else if (rc->change_ntf.event_id == ESP_AVRC_RN_PLAY_STATUS_CHANGE) {
            const uint8_t st = rc->change_ntf.event_parameter.playback;
            lock_state();
            /* Keep A2DP media state authoritative for s_bt.streaming; only mirror AVRCP playback here. */
            s_bt.playing = (st == ESP_AVRC_PLAYBACK_PLAYING);
            ++s_bt.revision;
            unlock_state();
            ESP_LOGI(kTag, "AVRCP play status=%u", (unsigned)st);
            if (esp_avrc_rn_evt_bit_mask_operation(ESP_AVRC_BIT_MASK_OP_TEST, &s_bt.peer_rn_cap,
                                                   ESP_AVRC_RN_PLAY_STATUS_CHANGE)) {
                (void)esp_avrc_ct_send_register_notification_cmd(alloc_tl(), ESP_AVRC_RN_PLAY_STATUS_CHANGE, 0);
            }
        }
        break;
    default:
        break;
    }
}

static void avrc_ct_cb(esp_avrc_ct_cb_event_t event, esp_avrc_ct_cb_param_t *param) {
    switch (event) {
    case ESP_AVRC_CT_METADATA_RSP_EVT:
        (void)dispatch_work(avrc_ct_work_hdl, (uint16_t)event, param, sizeof(esp_avrc_ct_cb_param_t), true);
        break;
    case ESP_AVRC_CT_CONNECTION_STATE_EVT:
    case ESP_AVRC_CT_GET_RN_CAPABILITIES_RSP_EVT:
    case ESP_AVRC_CT_CHANGE_NOTIFY_EVT:
        (void)dispatch_work(avrc_ct_work_hdl, (uint16_t)event, param, sizeof(esp_avrc_ct_cb_param_t), false);
        break;
    default:
        break;
    }
}

static void avrc_tg_work_hdl(uint16_t event, void *param) {
    const esp_avrc_tg_cb_param_t *rc = (const esp_avrc_tg_cb_param_t *)param;
    switch (event) {
    case ESP_AVRC_TG_REGISTER_NOTIFICATION_EVT:
        if (rc->reg_ntf.event_id == ESP_AVRC_RN_VOLUME_CHANGE) {
            lock_state();
            s_bt.abs_vol_notify = true;
            unlock_state();
        }
        break;
    case ESP_AVRC_TG_SET_ABSOLUTE_VOLUME_CMD_EVT: {
        const uint8_t pct = (uint8_t)(((uint32_t)rc->set_abs_vol.volume * 100u + 63u) / 127u);
        lock_state();
        s_bt.local_vol_percent = pct > 100u ? 100u : pct;
        s_bt.volume_dirty = true;
        ++s_bt.revision;
        unlock_state();
        ESP_LOGI(kTag, "Phone set BT volume: %u%%", (unsigned)s_bt.local_vol_percent);
        break;
    }
    default:
        break;
    }
}

static void avrc_tg_cb(esp_avrc_tg_cb_event_t event, esp_avrc_tg_cb_param_t *param) {
    switch (event) {
    case ESP_AVRC_TG_CONNECTION_STATE_EVT:
    case ESP_AVRC_TG_REGISTER_NOTIFICATION_EVT:
    case ESP_AVRC_TG_SET_ABSOLUTE_VOLUME_CMD_EVT:
        (void)dispatch_work(avrc_tg_work_hdl, (uint16_t)event, param, sizeof(esp_avrc_tg_cb_param_t), false);
        break;
    default:
        break;
    }
}
#endif

static bool ensure_bt_stack_up(void) {
    if (s_bt.stack_ready) return true;

    if (!s_bt.lock) {
        s_bt.lock = xSemaphoreCreateMutex();
        if (!s_bt.lock) return false;
    }
    if (!s_bt.work_queue) {
        s_bt.work_queue = xQueueCreate(24, sizeof(bt_work_msg_t));
        if (!s_bt.work_queue) return false;
    }
    if (!s_bt.work_task) {
        if (xTaskCreatePinnedToCore(work_task_entry, "bt_work", 4096, NULL, 6, &s_bt.work_task, 0) != pdPASS) {
            return false;
        }
    }
    if (!s_bt.ringbuf) {
        s_bt.rb_struct = (StaticRingbuffer_t *)heap_caps_calloc(1, sizeof(StaticRingbuffer_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        s_bt.rb_storage = (uint8_t *)heap_caps_malloc(BT_RINGBUF_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!s_bt.rb_storage) {
            s_bt.rb_storage = (uint8_t *)heap_caps_malloc(BT_RINGBUF_BYTES, MALLOC_CAP_8BIT);
        }
        if (!s_bt.rb_struct || !s_bt.rb_storage) return false;
        s_bt.ringbuf = xRingbufferCreateStatic(BT_RINGBUF_BYTES, RINGBUF_TYPE_BYTEBUF, s_bt.rb_storage, s_bt.rb_struct);
        if (!s_bt.ringbuf) return false;
    }

    (void)esp_bt_controller_mem_release(ESP_BT_MODE_BLE);
    esp_bt_controller_config_t bt_cfg = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
    esp_err_t err = esp_bt_controller_init(&bt_cfg);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(kTag, "BT controller init failed: %s", esp_err_to_name(err));
        return false;
    }
    err = esp_bt_controller_enable(ESP_BT_MODE_CLASSIC_BT);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(kTag, "BT controller enable failed: %s", esp_err_to_name(err));
        return false;
    }

    esp_bluedroid_config_t bd_cfg = BT_BLUEDROID_INIT_CONFIG_DEFAULT();
    err = esp_bluedroid_init_with_cfg(&bd_cfg);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(kTag, "Bluedroid init failed: %s", esp_err_to_name(err));
        return false;
    }
    err = esp_bluedroid_enable();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(kTag, "Bluedroid enable failed: %s", esp_err_to_name(err));
        return false;
    }

    (void)esp_bt_gap_set_device_name(kBtDeviceName);
    esp_bt_cod_t cod = {
        .minor = 0x05,   /* Loudspeaker */
        .major = 0x04,   /* Audio/Video */
        .service = 0x20, /* Rendering */
    };
    (void)esp_bt_gap_set_cod(cod, ESP_BT_INIT_COD);
    (void)esp_bt_gap_register_callback(gap_cb);

    esp_bt_sp_param_t sp = ESP_BT_SP_IOCAP_MODE;
    esp_bt_io_cap_t iocap = ESP_BT_IO_CAP_NONE; /* Just Works pairing */
    (void)esp_bt_gap_set_security_param(sp, &iocap, sizeof(uint8_t));

#if CONFIG_BT_AVRCP_ENABLED
    (void)esp_avrc_ct_register_callback(avrc_ct_cb);
    if (esp_avrc_ct_init() != ESP_OK) return false;
    (void)esp_avrc_tg_register_callback(avrc_tg_cb);
    if (esp_avrc_tg_init() != ESP_OK) return false;
    esp_avrc_rn_evt_cap_mask_t cap = {0};
    (void)esp_avrc_rn_evt_bit_mask_operation(ESP_AVRC_BIT_MASK_OP_SET, &cap, ESP_AVRC_RN_VOLUME_CHANGE);
    (void)esp_avrc_tg_set_rn_evt_cap(&cap);
#endif

    (void)esp_a2d_register_callback(a2d_cb);
    if (esp_a2d_sink_init() != ESP_OK) return false;
    (void)esp_a2d_sink_register_data_callback(a2d_data_cb);

    atomic_store(&s_bt.src_rate, 44100u);
    atomic_store(&s_bt.src_channels, 2u);
    s_bt.stack_ready = true;
    ESP_LOGI(kTag, "Classic BT A2DP Sink ready as '%s'", kBtDeviceName);
    return true;
}

bool stage_bt_start(uint8_t initial_volume_percent) {
    if (!ensure_bt_stack_up()) return false;
    lock_state();
    atomic_store(&s_bt.active, true);
    s_bt.local_vol_percent = initial_volume_percent > 100u ? 100u : initial_volume_percent;
    s_bt.volume_dirty = false;
    s_bt.stall_stage = 0;
    s_bt.suspend_req_us = 0;
    s_bt.suspend_failed = false;
    s_bt.last_stats_log_us = esp_timer_get_time();
    s_bt.last_stats_pkts = atomic_load(&s_bt.pkt_count);
    request_resampler_reset();
    request_ringbuf_flush();
    ++s_bt.revision;
    const bool already_connected = s_bt.connected;
    unlock_state();
    drain_ringbuf_consumer();

    if (!already_connected) {
        (void)esp_bt_gap_set_scan_mode(ESP_BT_CONNECTABLE, ESP_BT_GENERAL_DISCOVERABLE);
    }
    return true;
}

void stage_bt_stop(void) {
    if (!s_bt.stack_ready) return;
    lock_state();
    atomic_store(&s_bt.active, false);
    const bool was_conn = s_bt.connected;
    esp_bd_addr_t bda;
    memcpy(bda, s_bt.peer_bda, sizeof(esp_bd_addr_t));
    s_bt.streaming = false;
    s_bt.playing = false;
    s_bt.stall_stage = 0;
    s_bt.suspend_req_us = 0;
    s_bt.suspend_failed = false;
    request_resampler_reset();
    request_ringbuf_flush();
    ++s_bt.revision;
    unlock_state();
    drain_ringbuf_consumer();

    (void)esp_bt_gap_set_scan_mode(ESP_BT_NON_CONNECTABLE, ESP_BT_NON_DISCOVERABLE);
    if (was_conn) {
        (void)esp_a2d_sink_disconnect(bda);
    }
}

void stage_bt_set_local_volume(uint8_t volume_percent) {
    if (!s_bt.stack_ready) return;
    const uint8_t clamped = volume_percent > 100u ? 100u : volume_percent;
    lock_state();
    if (s_bt.local_vol_percent == clamped) {
        unlock_state();
        return;
    }
    s_bt.local_vol_percent = clamped;
    const bool notify = s_bt.abs_vol_notify;
    if (notify) s_bt.abs_vol_notify = false;
    unlock_state();

    if (notify) {
#if CONFIG_BT_AVRCP_ENABLED
        esp_avrc_rn_param_t rn = {0};
        rn.volume = (uint8_t)(((uint32_t)clamped * 127u + 50u) / 100u);
        (void)esp_avrc_tg_send_rn_rsp(ESP_AVRC_RN_VOLUME_CHANGE, ESP_AVRC_RN_RSP_CHANGED, &rn);
#endif
    }
}

bool stage_bt_read_pcm(int16_t *out_stereo_48k, unsigned frames, uint32_t wait_ms) {
    if (!out_stereo_48k || frames == 0 || !s_bt.ringbuf || !atomic_load(&s_bt.active)) return false;
    drain_ringbuf_consumer();
    const size_t needed = (size_t)frames * 2u * sizeof(int16_t);
    size_t got = 0;
    uint8_t *dst = (uint8_t *)out_stereo_48k;
    const TickType_t deadline = xTaskGetTickCount() + pdMS_TO_TICKS(wait_ms);

    while (got < needed) {
        const TickType_t now = xTaskGetTickCount();
        const TickType_t rem = (deadline > now) ? (deadline - now) : 0;
        size_t chunk = 0;
        void *item = xRingbufferReceiveUpTo(s_bt.ringbuf, &chunk, rem, needed - got);
        if (!item || chunk == 0) break;
        memcpy(dst + got, item, chunk);
        vRingbufferReturnItem(s_bt.ringbuf, item);
        got += chunk;
    }

    if (got == 0) return false;
    if (got < needed) {
        memset(dst + got, 0, needed - got);
    }
    return true;
}

size_t stage_bt_buffered_bytes(void) {
    if (!s_bt.ringbuf) return 0;
    if (s_bt.drained_gen != atomic_load(&s_bt.flush_gen)) return 0;
    size_t free_bytes = xRingbufferGetCurFreeSize(s_bt.ringbuf);
    return (BT_RINGBUF_BYTES > free_bytes) ? (BT_RINGBUF_BYTES - free_bytes) : 0;
}

void stage_bt_poll_health(void) {
    if (!s_bt.stack_ready || !atomic_load(&s_bt.active)) return;
    drain_ringbuf_consumer();

    const int64_t now_us = esp_timer_get_time();
    const uint32_t pkts = atomic_load(&s_bt.pkt_count);
    const uint32_t drops = atomic_load(&s_bt.drop_count);
    const int64_t last_rx = atomic_load(&s_bt.last_rx_us);

    bool do_suspend = false;
    bool do_disconnect = false;
    bool do_log = false;
    uint32_t delta_pkts = 0;
    bool log_streaming = false;
    esp_bd_addr_t bda = {0};

    lock_state();
    if (s_bt.connected) {
        log_streaming = s_bt.streaming;
        if (now_us - s_bt.last_stats_log_us >= BT_STATS_LOG_PERIOD_US) {
            delta_pkts = pkts - s_bt.last_stats_pkts;
            s_bt.last_stats_pkts = pkts;
            s_bt.last_stats_log_us = now_us;
            do_log = true;
        }

        const int64_t ref_us = (last_rx > s_bt.stream_start_us) ? last_rx : s_bt.stream_start_us;
        const int64_t idle_us = (ref_us > 0) ? (now_us - ref_us) : 0;

        if (s_bt.streaming) {
            if (idle_us < 1000000LL) {
                s_bt.stall_stage = 0;
                s_bt.suspend_req_us = 0;
                s_bt.suspend_failed = false;
            } else if (s_bt.stall_stage == 0 && idle_us >= BT_STALL_SUSPEND_US) {
                s_bt.stall_stage = 1;
                s_bt.suspend_req_us = now_us;
                s_bt.suspend_failed = false;
                memcpy(bda, s_bt.peer_bda, sizeof(esp_bd_addr_t));
                do_suspend = true;
            } else if (s_bt.stall_stage == 1 &&
                       (s_bt.suspend_failed || (now_us - s_bt.suspend_req_us) >= BT_STALL_ACK_TIMEOUT_US)) {
                /* Only hard-reset the A2DP link if AVDTP SUSPEND itself failed or timed out (zombie link). */
                s_bt.stall_stage = 2;
                memcpy(bda, s_bt.peer_bda, sizeof(esp_bd_addr_t));
                do_disconnect = true;
            }
        }
    }
    unlock_state();

#ifdef CONFIG_TIANYI_HCI_DIAGNOSTICS
    stage_hci_log(now_us/1000,pkts,last_rx/1000,log_streaming,do_suspend);
#endif
    if (do_log) {
        ESP_LOGI(kTag, "BT stats: pkts=%" PRIu32 " (+%" PRIu32 "/5s) drops=%" PRIu32 " buf=%u streaming=%d rate=%" PRIu32,
                 pkts, delta_pkts, drops, (unsigned)stage_bt_buffered_bytes(),
                 log_streaming ? 1 : 0, atomic_load(&s_bt.src_rate));
    }
    if (do_suspend) {
        ESP_LOGI(kTag, "A2DP media idle/stall (>=6.5s no rx while STREAMING, pkts=%" PRIu32 " drops=%" PRIu32
                 "); probing RSSI + suspending stream to OPEN", pkts, drops);
        (void)esp_bt_gap_read_rssi_delta(bda);
        (void)esp_a2d_media_ctrl(ESP_A2D_MEDIA_CTRL_SUSPEND);
    } else if (do_disconnect) {
        ESP_LOGW(kTag, "A2DP AVDTP SUSPEND failed/timed out (pkts=%" PRIu32 "); resetting zombie A2DP link", pkts);
        (void)esp_a2d_sink_disconnect(bda);
    }
}

void stage_bt_get_status(stage_bt_status_t *out, bool clear_volume_dirty) {
    if (!out) return;
    memset(out, 0, sizeof(*out));
    snprintf(out->device_name, sizeof(out->device_name), "%s", kBtDeviceName);
    if (!s_bt.stack_ready) return;

    lock_state();
    out->initialized = s_bt.stack_ready;
    out->active = atomic_load(&s_bt.active);
    out->connected = s_bt.connected;
    out->streaming = s_bt.streaming;
    out->playing = s_bt.playing;
    out->sample_rate = atomic_load(&s_bt.src_rate);
    out->revision = s_bt.revision;
    out->volume_percent = s_bt.local_vol_percent;
    out->volume_dirty = s_bt.volume_dirty;
    if (clear_volume_dirty) s_bt.volume_dirty = false;
    snprintf(out->peer_name, sizeof(out->peer_name), "%s", s_bt.peer_name);
    snprintf(out->title, sizeof(out->title), "%s", s_bt.title);
    snprintf(out->artist, sizeof(out->artist), "%s", s_bt.artist);
    unlock_state();
}

static void send_avrc_passthrough(uint8_t key_code) {
#if CONFIG_BT_AVRCP_ENABLED
    if (!s_bt.stack_ready || !s_bt.connected) return;
    (void)esp_avrc_ct_send_passthrough_cmd(alloc_tl(), key_code, ESP_AVRC_PT_CMD_STATE_PRESSED);
    (void)esp_avrc_ct_send_passthrough_cmd(alloc_tl(), key_code, ESP_AVRC_PT_CMD_STATE_RELEASED);
#else
    (void)key_code;
#endif
}

void stage_bt_toggle_play_pause(void) {
#if CONFIG_BT_AVRCP_ENABLED
    if (!s_bt.stack_ready || !s_bt.connected) return;
    const bool active_play = s_bt.playing || s_bt.streaming;
    send_avrc_passthrough(active_play ? ESP_AVRC_PT_CMD_PAUSE : ESP_AVRC_PT_CMD_PLAY);
#endif
}

void stage_bt_next_track(void) {
#if CONFIG_BT_AVRCP_ENABLED
    send_avrc_passthrough(ESP_AVRC_PT_CMD_FORWARD);
#endif
}

void stage_bt_prev_track(void) {
#if CONFIG_BT_AVRCP_ENABLED
    send_avrc_passthrough(ESP_AVRC_PT_CMD_BACKWARD);
#endif
}
