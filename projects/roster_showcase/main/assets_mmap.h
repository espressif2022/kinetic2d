#pragma once

#include <cstddef>
#include <cstdint>
#include <esp_partition.h>
#include <string>
#include <unordered_map>

struct AssetSpan {
    const uint8_t* data = nullptr;
    size_t size = 0;
    explicit operator bool() const { return data != nullptr && size > 0; }
};

class AssetsMmap {
public:
    AssetsMmap() = default;
    ~AssetsMmap();

    AssetsMmap(const AssetsMmap&) = delete;
    AssetsMmap& operator=(const AssetsMmap&) = delete;

    bool Mount(const char* partition_label = "assets");
    void Unmount();

    AssetSpan Get(const std::string& name) const;
    size_t Count() const { return entries_.size(); }

private:
    struct Entry {
        size_t offset = 0;
        size_t size = 0;
    };

    const esp_partition_t* partition_ = nullptr;
    esp_partition_mmap_handle_t mmap_handle_ = 0;
    const uint8_t* mmap_root_ = nullptr;
    uint8_t* psram_fallback_ = nullptr;
    std::unordered_map<std::string, Entry> entries_;
};
