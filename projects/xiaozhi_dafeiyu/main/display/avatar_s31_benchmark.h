// S31 acceptance instrument. Included only in benchmark firmware.
#pragma once

#include <psa/crypto.h>
#include <atomic>
#include <bit>
#include "esp_display_present_frame_tracker.h"
#include "esp_rom_crc.h"
#include "esp_timer.h"

namespace avatar_bench {
constexpr unsigned warmup = 12;
constexpr unsigned samples = 72;
// 4.43 seconds of production turn and settle at 25 ms, plus the final front frame.
constexpr unsigned turn_samples = 192;
constexpr unsigned turn_rounds = 3;
constexpr unsigned slots = turn_samples + 2;
struct Completion {
    uint64_t id;
    uint32_t us;
};
static DRAM_ATTR Completion completions[slots];
static std::atomic<uint8_t> request;
static int frame = -1;
static bool verify;
static bool turning;
static uint16_t* shadow;
static uint32_t crc, work[turn_samples], gaps[turn_samples];
static psa_hash_operation_t visual_digest = PSA_HASH_OPERATION_INIT;
static uint64_t previous_id;
static unsigned misses, mismatches, committed, atlas_frames, sectors;
static size_t internal_free, psram_free;
static constexpr unsigned internal = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
static constexpr unsigned psram = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;

static void Begin(bool check, bool turn, size_t pixels) {
    verify = check;
    turning = turn;
    shadow =
        check ? static_cast<uint16_t*>(heap_caps_calloc(pixels, sizeof(uint16_t), psram)) : nullptr;
    frame = 0;
    crc = misses = mismatches = committed = atlas_frames = sectors = 0;
    internal_free = psram_free = SIZE_MAX;
    if (verify && turning) {
        if (psa_crypto_init() != PSA_SUCCESS ||
            psa_hash_setup(&visual_digest, PSA_ALG_SHA_256) != PSA_SUCCESS)
            ++misses;
    }
}

static void CheckFrame(const uint16_t* pixels, size_t bytes) {
    if (!shadow || std::memcmp(shadow, pixels, bytes))
        ++mismatches;
    const auto* rgb = reinterpret_cast<const uint8_t*>(pixels);
    crc = esp_rom_crc32_le(crc, rgb, bytes);
    if (turning && psa_hash_update(&visual_digest, rgb, bytes) != PSA_SUCCESS)
        ++misses;
}

struct CacheStats {
    unsigned prefetched = 0;
    unsigned waits = 0;
    unsigned synchronous = 0;
};

static void Finish(esp_display_presenter_t* presenter, const char* role, bool dirty, bool cached,
                   CacheStats cache_stats = {},
                   uint64_t direct_completed_frame = 0, bool direct_quiesce_ok = true) {
    const unsigned measured = frame - warmup;
    esp_display_presenter_frame_status_t status{};
    if (presenter != nullptr) {
        if (esp_display_presenter_quiesce(presenter, 1000) != ESP_OK ||
            esp_display_presenter_get_frame_status(presenter, &status) != ESP_OK ||
            status.completed_transfer_frame != previous_id + committed || !committed)
            ++misses;
    } else {
        if (!direct_quiesce_ok || direct_completed_frame != previous_id + committed || !committed)
            ++misses;
    }
    uint64_t work_sum = 0, gap_sum = 0;
    for (unsigned i = 0; i < measured; ++i)
        work_sum += work[i];
    for (unsigned i = 0; i < committed; ++i) {
        const uint64_t id = previous_id + i + 1;
        const auto& current = completions[id % slots];
        const auto& prev = completions[(id - 1) % slots];
        if (current.id != id || prev.id != id - 1)
            ++misses;
        gaps[i] = current.us - prev.us;
        gap_sum += gaps[i];
    }
    std::sort(work, work + measured);
    std::sort(gaps, gaps + committed);
    char digest[65] = "none";
    if (verify && turning) {
        uint8_t bytes[32];
        size_t written = 0;
        if (psa_hash_finish(&visual_digest, bytes, sizeof(bytes), &written) == PSA_SUCCESS &&
            written == sizeof(bytes)) {
            for (size_t i = 0; i < sizeof(bytes); ++i)
                std::snprintf(digest + 2 * i, 3, "%02x", static_cast<unsigned>(bytes[i]));
        } else {
            ++misses;
        }
        (void)psa_hash_abort(&visual_digest);
    }
    ESP_LOGI("S31Bench",
             "role=%s verify=%u dirty=%u cache=%u frames=%u tx=%u gap_sum=%llu gap95=%lu "
             "work_sum=%llu work95=%lu internal=%u psram=%u crc=%08lx mismatch=%u errors=%u "
             "turn=%u atlas=%u sectors=%u sha256=%s prefetch=%u waits=%u sync=%u",
             role, verify, dirty, cached, measured, committed, gap_sum,
             committed ? gaps[(95 * committed + 99) / 100 - 1] : 0UL, work_sum,
             work[(95 * measured + 99) / 100 - 1],
             unsigned(heap_caps_get_total_size(internal) - internal_free),
             unsigned(heap_caps_get_total_size(psram) - psram_free), crc, mismatches, misses,
             turning, atlas_frames, static_cast<unsigned>(std::popcount(sectors)), digest,
             cache_stats.prefetched, cache_stats.waits, cache_stats.synchronous);
    heap_caps_free(shadow);
    shadow = nullptr;
    verify = false;
    frame = -1;
}
}  // namespace avatar_bench

extern "C" bool __real_esp_display_present_tracker_complete_transfer_frame_isr(
    esp_display_present_frame_tracker_t*, uint64_t);
extern "C" bool IRAM_ATTR __wrap_esp_display_present_tracker_complete_transfer_frame_isr(
    esp_display_present_frame_tracker_t* tracker, uint64_t id) {
    if (!__real_esp_display_present_tracker_complete_transfer_frame_isr(tracker, id))
        return false;
    // Read only after quiescing the producer and draining the LCD transfers.
    avatar_bench::completions[id % avatar_bench::slots] = {
        id, static_cast<uint32_t>(esp_timer_get_time())};
    return true;
}

extern "C" esp_err_t __real_esp_display_present_tracker_complete_frame(
    esp_display_present_frame_tracker_t*, uint64_t, bool, bool);
extern "C" esp_err_t __wrap_esp_display_present_tracker_complete_frame(
    esp_display_present_frame_tracker_t* tracker, uint64_t id,
    bool transfer_complete, bool present_complete) {
    const esp_err_t err = __real_esp_display_present_tracker_complete_frame(
        tracker, id, transfer_complete, present_complete);
#if defined(MOTION_RIG_TE_SYNC) && !MOTION_RIG_TE_SYNC
    if (err == ESP_OK && transfer_complete) {
        avatar_bench::completions[id % avatar_bench::slots] = {
            id, static_cast<uint32_t>(esp_timer_get_time())};
    }
#endif
    return err;
}
