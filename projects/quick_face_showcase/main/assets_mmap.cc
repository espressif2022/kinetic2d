#include "assets_mmap.h"

#include <cstring>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <spi_flash_mmap.h>

namespace {
constexpr const char* kTag = "AssetsMmap";

struct __attribute__((packed)) MmapAssetRecord {
    char asset_name[32];
    uint32_t asset_size;
    uint32_t asset_offset;
    uint16_t asset_width;
    uint16_t asset_height;
};
static_assert(sizeof(MmapAssetRecord) == 44);

uint32_t ComputeChecksum(const uint8_t* data, uint32_t length) {
    uint32_t sum = 0;
    for (uint32_t i = 0; i < length; ++i) {
        sum += data[i];
    }
    return sum & 0xFFFFU;
}
}  // namespace

AssetsMmap::~AssetsMmap() { Unmount(); }

void AssetsMmap::Unmount() {
    entries_.clear();
    if (mmap_handle_ != 0) {
        esp_partition_munmap(mmap_handle_);
        mmap_handle_ = 0;
    }
    if (psram_fallback_ != nullptr) {
        heap_caps_free(psram_fallback_);
        psram_fallback_ = nullptr;
    }
    mmap_root_ = nullptr;
    partition_ = nullptr;
}

bool AssetsMmap::Mount(const char* partition_label) {
    Unmount();

    partition_ = esp_partition_find_first(ESP_PARTITION_TYPE_ANY, ESP_PARTITION_SUBTYPE_ANY,
                                          partition_label);
    if (!partition_) {
        ESP_LOGE(kTag, "Partition '%s' not found", partition_label);
        return false;
    }

    uint32_t header[3] = {};
    esp_err_t err = esp_partition_read(partition_, 0, header, sizeof(header));
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "Failed to read header: %s", esp_err_to_name(err));
        return false;
    }

    const uint32_t file_count = header[0];
    const uint32_t stored_checksum = header[1];
    const uint32_t combined_len = header[2];
    if (file_count == 0 || combined_len == 0 || combined_len > partition_->size - 12 ||
        sizeof(MmapAssetRecord) * file_count > combined_len) {
        ESP_LOGE(kTag, "Invalid assets header: files=%lu len=%lu part=%lu",
                 static_cast<unsigned long>(file_count),
                 static_cast<unsigned long>(combined_len),
                 static_cast<unsigned long>(partition_->size));
        return false;
    }

    constexpr uint32_t kMmuPageSize = 64 * 1024;
    uint32_t map_size = (12 + combined_len + kMmuPageSize - 1) & ~(kMmuPageSize - 1);
    if (map_size > partition_->size) {
        map_size = partition_->size;
    }

    const uint32_t free_mmap_bytes =
        static_cast<uint32_t>(spi_flash_mmap_get_free_pages(SPI_FLASH_MMAP_DATA)) * kMmuPageSize;
    ESP_LOGI(kTag, "Assets map=%lu KB, free MMU=%lu KB, partition=%lu KB",
             static_cast<unsigned long>(map_size / 1024),
             static_cast<unsigned long>(free_mmap_bytes / 1024),
             static_cast<unsigned long>(partition_->size / 1024));

    const int64_t t0 = esp_timer_get_time();
    if (free_mmap_bytes >= map_size) {
        err = esp_partition_mmap(partition_, 0, map_size, ESP_PARTITION_MMAP_DATA,
                                 reinterpret_cast<const void**>(&mmap_root_), &mmap_handle_);
        if (err != ESP_OK) {
            ESP_LOGW(kTag, "esp_partition_mmap failed (%s); falling back to PSRAM",
                     esp_err_to_name(err));
            mmap_root_ = nullptr;
            mmap_handle_ = 0;
        }
    }

    if (mmap_root_ == nullptr) {
        psram_fallback_ = static_cast<uint8_t*>(
            heap_caps_aligned_alloc(16, 12 + combined_len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (!psram_fallback_) {
            ESP_LOGE(kTag, "Out of PSRAM for assets fallback (%lu bytes)",
                     static_cast<unsigned long>(12 + combined_len));
            return false;
        }
        err = esp_partition_read(partition_, 0, psram_fallback_, 12 + combined_len);
        if (err != ESP_OK) {
            ESP_LOGE(kTag, "Failed to read assets into PSRAM: %s", esp_err_to_name(err));
            Unmount();
            return false;
        }
        mmap_root_ = psram_fallback_;
    }

    const uint32_t checksum = ComputeChecksum(mmap_root_ + 12, combined_len);
    const int64_t dt_ms = (esp_timer_get_time() - t0) / 1000;
    if (checksum != stored_checksum) {
        ESP_LOGE(kTag, "Assets checksum mismatch: calc=0x%04lx stored=0x%04lx",
                 static_cast<unsigned long>(checksum),
                 static_cast<unsigned long>(stored_checksum));
        Unmount();
        return false;
    }

    const size_t table_bytes = sizeof(MmapAssetRecord) * file_count;
    for (uint32_t i = 0; i < file_count; ++i) {
        MmapAssetRecord rec{};
        std::memcpy(&rec, mmap_root_ + 12 + i * sizeof(MmapAssetRecord), sizeof(rec));
        char name_buf[33] = {};
        std::memcpy(name_buf, rec.asset_name, 32);
        const size_t payload_offset = 12 + table_bytes + rec.asset_offset;
        if (payload_offset + 2 + rec.asset_size > 12 + combined_len) {
            ESP_LOGW(kTag, "Skipping truncated asset '%s'", name_buf);
            continue;
        }
        entries_[name_buf] = Entry{payload_offset, rec.asset_size};
    }

    ESP_LOGI(kTag, "Mounted %zu assets in %lld ms (%s)", entries_.size(),
             static_cast<long long>(dt_ms), psram_fallback_ ? "PSRAM" : "flash mmap");
    return true;
}

AssetSpan AssetsMmap::Get(const std::string& name) const {
    const auto it = entries_.find(name);
    if (it == entries_.end() || !mmap_root_) {
        return {};
    }
    const uint8_t* ptr = mmap_root_ + it->second.offset;
    if (ptr[0] != 0x5A || ptr[1] != 0x5A) {
        ESP_LOGE(kTag, "Invalid magic for '%s': %02x %02x", name.c_str(), ptr[0], ptr[1]);
        return {};
    }
    return AssetSpan{ptr + 2, it->second.size};
}
