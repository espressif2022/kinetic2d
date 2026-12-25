#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>

// FCZ1 retains every CBIN metric in flash and pages only the glyph bitmaps.
// The single supported CBIN layout matches scripts/paged_font.py.
struct FontPages {
    static constexpr size_t page_size = 8192, glyph_size = 256;
    static constexpr size_t meta = 147656, pixels = 1139804;
    static constexpr size_t pages = (pixels + page_size - 1) / page_size;
    static constexpr size_t index = 12 + meta, block = index + (pages + 1) * 4;
    static uint32_t word(const uint8_t* ptr) {
        uint32_t v;
        std::memcpy(&v, ptr, 4);
        return v;
    }
    template<class Crc>
    static bool Valid(const uint8_t* ptr, size_t n, Crc crc) {
        if (!ptr || n < block || std::memcmp(ptr, "FCZ1", 4) ||
            word(ptr+4) != meta || word(ptr+8) != pixels ||
            word(ptr+index) != 0 || word(ptr+block-4) != n-block ||
            crc(ptr+12, meta) != 0xc1a135fdu) return false;
        for (size_t p=0; p<pages; ++p)
            if (word(ptr+index+4*p) >= word(ptr+index+4*p+4)) return false;
        return true;
    }
    // Caller owns the mapped, validated file and serializes cache use.
    uint8_t cache[page_size];
    uint8_t glyph[glyph_size];
    size_t resident = pages;
    template<class Inflate>
    bool Read(const uint8_t* ptr, size_t offset, size_t n, Inflate inflate) {
        if (!n || n > glyph_size || offset >= pixels || n > pixels-offset) return false;
        uint8_t* out = glyph;
        while (n) {
            size_t p = offset/page_size, begin = offset%page_size;
            if (p != resident) {
                resident = pages;
                const uint8_t* item = ptr+index+4*p;
                const size_t bytes = std::min(page_size, pixels-p*page_size);
                if (!inflate(ptr+block+word(item), word(item+4)-word(item), cache, bytes)) return false;
                resident = p;
            }
            size_t take = std::min(n, page_size-begin);
            std::memcpy(out, cache+begin, take);
            offset+=take;
            n-=take;
            out+=take;
        }
        return true;
    }
};
