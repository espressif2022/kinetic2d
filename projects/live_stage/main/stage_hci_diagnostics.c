/* Payload-free HCI tracing. Callback hooks only update 32-bit counters. */
#include <esp_bt.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <inttypes.h>
#include <stdatomic.h>

static const esp_vhci_host_callback_t *host_callbacks;
static _Atomic uint32_t acl_in, acl_out, acl_bytes, hci_events, tx_done;
static _Atomic uint32_t classic_handle = UINT32_MAX;
static _Atomic uint32_t last_acl_ms, last_event_ms;
static _Atomic uint32_t last_cid, gap_event, last_command;

static uint16_t get_u16(const uint8_t *p) {
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static int trace_receive(uint8_t *data, uint16_t len) {
    if (len >= 5 && data[0] == 2 && (get_u16(data+1)&0xfffu) == atomic_load(&classic_handle)) {
        atomic_fetch_add(&acl_in,1);
        atomic_fetch_add(&acl_bytes,len-5);
        atomic_store(&last_acl_ms,(uint32_t)(esp_timer_get_time()/1000));
        if (len >= 9 && (data[2]&0x30u) != 0x10u)
            atomic_store(&last_cid,get_u16(data+7));
    } else if (len >= 3 && data[0] == 4) {
        const uint8_t code = data[1];
        atomic_fetch_add(&hci_events,1);
        atomic_store(&last_event_ms,(uint32_t)(esp_timer_get_time()/1000));
        if (code == 0x03 && len >= 14 && data[3] == 0 && data[12] == 1) {
            atomic_store(&classic_handle,get_u16(data+4)&0xfffu);
        } else if (code == 0x05 && len >= 7 && (get_u16(data+4)&0xfffu) == atomic_load(&classic_handle)) {
            atomic_store(&classic_handle,UINT32_MAX);
            atomic_store(&gap_event,0x500u | data[6]);
        } else if (code == 0x14 && len >= 9 && (get_u16(data+4)&0xfffu) == atomic_load(&classic_handle)) {
            atomic_store(&gap_event,0x1400u | data[6]);
        } else if (code == 0x13 && len >= 4) {
            for (unsigned i=0; i < data[3] && 8+4*i <= len; ++i)
                if ((get_u16(data+4+4*i)&0xfffu) == atomic_load(&classic_handle))
                    atomic_fetch_add(&tx_done,get_u16(data+6+4*i));
        }
    }
    return host_callbacks->notify_host_recv ? host_callbacks->notify_host_recv(data,len) : -1;
}

static void trace_send_available(void) {
    if (host_callbacks->notify_host_send_available) host_callbacks->notify_host_send_available();
}

esp_err_t __real_esp_vhci_host_register_callback(const esp_vhci_host_callback_t *);
void __real_esp_vhci_host_send_packet(uint8_t *, uint16_t);

esp_err_t __wrap_esp_vhci_host_register_callback(const esp_vhci_host_callback_t *cb) {
    static const esp_vhci_host_callback_t tap = {
        .notify_host_send_available = trace_send_available,
        .notify_host_recv = trace_receive,
    };
    host_callbacks = cb;
    return __real_esp_vhci_host_register_callback(cb ? &tap : NULL);
}

void __wrap_esp_vhci_host_send_packet(uint8_t *data, uint16_t len) {
    if (len >= 5 && data[0] == 2 && (get_u16(data+1)&0xfffu) == atomic_load(&classic_handle))
        atomic_fetch_add(&acl_out,1);
    else if (len >= 4 && data[0] == 1)
        atomic_store(&last_command,get_u16(data+1));
    __real_esp_vhci_host_send_packet(data,len);
}

void stage_hci_log(uint32_t now_ms, uint32_t pcm_packets, uint32_t pcm_ms, bool streaming, bool force) {
    static uint32_t previous_ms, prev_in, prev_bytes, prev_out, prev_pcm;
    if (!force && (!streaming || now_ms - previous_ms < 1000)) return;
    uint32_t in=atomic_load(&acl_in), bytes=atomic_load(&acl_bytes), out=atomic_load(&acl_out);
    ESP_LOGI("StageHCI", "ms=%" PRIu32 " acl_rx=%" PRIu32 " (+%" PRIu32 ") bytes=%" PRIu32
             " acl_tx=%" PRIu32 " (+%" PRIu32 ") rx_ms=%" PRIu32 " ev_ms=%" PRIu32
             " pcm=%" PRIu32 " (+%" PRIu32 ") pcm_ms=%" PRIu32
             " cid=0x%" PRIx32 " completed_tx=%" PRIu32 " events=%" PRIu32
             " gap=0x%" PRIx32 " cmd=0x%" PRIx32 " stall=%d",
             now_ms,in,in-prev_in,bytes-prev_bytes,out,out-prev_out,atomic_load(&last_acl_ms),
             atomic_load(&last_event_ms),pcm_packets,pcm_packets-prev_pcm,pcm_ms,
             atomic_load(&last_cid),atomic_load(&tx_done),atomic_load(&hci_events),
             atomic_load(&gap_event),atomic_load(&last_command),(int)force);
    previous_ms=now_ms; prev_in=in; prev_bytes=bytes; prev_out=out; prev_pcm=pcm_packets;
}
