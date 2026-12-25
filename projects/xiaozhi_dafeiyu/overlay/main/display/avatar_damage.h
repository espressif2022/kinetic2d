#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace avatar_damage {
// Full-width bands stay contiguous in both the RGB565 stage and presenter lease.
struct Band {
    int first;
    int end;  // exclusive
};

inline Band ChangedRows(const uint16_t* previous, const uint16_t* current, int width, int height) {
    const size_t row_bytes = static_cast<size_t>(width) * sizeof(uint16_t);
    const auto equal = [&](int y) {
        const size_t offset = static_cast<size_t>(y) * width;
        return std::memcmp(previous + offset, current + offset, row_bytes) == 0;
    };
    int first = 0;
    int end = height;
    while (first < end && equal(first))
        ++first;
    while (end > first && equal(end - 1))
        --end;
    return {first, end};
}
}  // namespace avatar_damage
