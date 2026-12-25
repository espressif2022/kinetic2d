#pragma once

#include <cstdint>
#include <cstring>

namespace avatar_background {

struct Palette {
    uint32_t top;
    uint32_t bottom;
};

constexpr int kTileWidth = 32;

namespace detail {
constexpr unsigned kFraction = 256;

// The void-and-cluster threshold tile is spatially stable and wraps in both axes.
// Adjacent pixels distribute the 565 rounding error without a regular grid.
inline constexpr uint8_t kThreshold[kTileWidth * kTileWidth] = {
    157, 221,  20, 111, 197,  33, 254, 110, 138,  19, 174, 214,  59,  13, 101, 162,
    224,   7, 137, 213, 108, 194, 248,  18, 181, 223, 122, 153, 184, 108, 140,  34,
    103,  80, 181, 241, 149,  60,   4, 185,  46, 233,  73, 126, 237, 190,  77, 127,
     57, 187, 157, 242,  11,  83,  56, 114, 159,  65, 255,  81,  50, 226,  74, 251,
    201,  43, 137,  10,  96, 230, 130,  87, 201, 151,  98,   5, 157,  50, 208, 255,
     30, 111,  69,  44, 128, 176, 146, 230,  92,  25, 140, 200,  13, 124, 175,   4,
    118, 236,  70, 216, 172,  74, 159, 221,  16,  62, 250, 183, 113,  27, 139,  92,
    167, 235, 196,  95, 225, 204,  41,  12, 171, 211,  42, 105, 161, 213,  58, 148,
    184,  25, 158, 112,  36, 202,  25, 109, 175, 121,  31, 209,  85, 232, 177,  14,
     49, 133,   2, 154,  24,  76, 106, 245, 132,  63, 186, 241,  85,  22, 245,  78,
    229,  91, 207,  56, 240, 123,  52, 244,  70, 227, 144,  46, 161,  65, 117, 194,
    228,  71, 212, 115, 239, 167, 191,  66, 217, 118,   0, 146,  51, 193, 106,  37,
    127,  15, 139, 180,   1, 151, 193,  93, 160,   6, 196, 102, 246,  18, 216,  84,
    141, 102, 171,  60,  38, 134,   7, 152,  90,  29, 232, 179, 125, 223, 144, 172,
    214,  49, 247, 100,  66, 231,  20, 132, 211,  55,  82, 135,  35, 174, 150,  42,
      9, 252,  29, 192, 219,  94, 249,  54, 199, 165, 102,  72,  33,  89,   6,  67,
     97, 164,  79, 198, 117, 173,  86,  47, 249, 115, 180, 228, 200,  75, 111, 232,
    185, 156,  89, 130,  67, 161, 117,  34, 226, 135,  46, 239, 208, 162, 251, 188,
     26, 233,  12, 149,  38, 218, 144, 187,  25, 156,  14,  53, 124,   0, 210,  62,
    122,  51, 204,  11, 236,  27, 213, 174,  84,   9, 192, 122,  19, 136,  48, 115,
    155, 131, 207,  55, 254,   8,  68, 109, 202,  76, 240,  98, 149, 250,  90, 168,
     22, 242, 110, 147, 179,  79, 142,  61, 112, 253, 153,  91,  63, 195,  81, 219,
     36,  64, 106, 171, 126,  94, 162, 237,  35, 131, 209, 172,  31, 184,  40, 145,
    192,  76, 220,  37, 100, 206,   2, 235, 187,  24,  54, 207, 165, 234,   9, 178,
    249, 189,  85, 236,  22, 194, 215,  51, 150,  91,  17,  64, 232,  79, 120, 228,
     97,   5, 166,  66, 247, 124,  50,  97, 160, 133, 221, 105,  26, 116, 146,  95,
    128,   2, 212,  41, 142,  58, 119,   3, 183, 230, 165, 108, 135, 198,  10,  61,
    205, 138, 114, 188,  18, 148, 199, 226,  39,  78, 180,  45, 244,  71, 222,  48,
    167, 109, 154,  78, 227, 170,  88, 246,  73, 122,  55, 211,  26, 155, 241, 173,
     31, 252,  39, 215,  88, 176,  68,  15, 117, 248,   5, 128, 158, 190,  23, 206,
     60, 234,  32, 181, 104,  16, 197, 141,  30, 203,  10, 254,  85,  48,  99, 130,
     81, 160,  64, 143,  30, 236, 100, 163, 194, 145,  93, 212,  61, 101, 140,  86,
     13, 190, 134,  63, 252, 130,  41, 218, 100, 176, 147, 112, 168, 193, 216,  16,
    235, 108, 195, 223, 121,  52, 135, 218,  24,  67, 230,  35, 197,  16, 171, 243,
    123,  91, 218,   5, 203,  83, 164,  56, 241,  76,  38, 220,  58,  28, 145,  66,
    184,  42,   2,  92, 177,  13, 252,  82,  45, 182, 163, 118, 255, 133,  46, 211,
    158,  43, 169, 114, 147,  22, 191, 107,   6, 136, 188,  93, 133, 233, 113, 164,
    224, 125, 153, 244,  78, 148, 190, 107, 208, 129,  88,  11,  74, 182, 106,  70,
     20, 247,  75, 225,  47, 242, 125, 222, 159, 213,  29, 248,   1, 203,  83,  12,
     96,  62, 200,  24, 208,  60,  34, 159,   4, 243,  51, 214, 155,  37, 199, 231,
    141, 186,  26, 102, 179,  69,  90,  27,  59,  86, 119, 153,  64, 170,  45, 195,
    253, 172,  47, 138, 112, 233, 126, 217,  69, 143, 191,  96, 238, 136,   0,  94,
     57, 116, 204, 154,   7, 209, 144, 175, 246, 195,  43, 183, 104, 240, 126, 146,
     32, 110, 215,  80, 165,  11,  87, 176, 101,  33, 166,  21, 115,  53, 224, 168,
    239,  41,  80, 253, 129,  52, 235, 113,   8, 134, 227,  15, 212,  77,  19, 222,
     87, 156,   4, 231,  42, 186, 246,  40, 224, 124, 251,  80, 210, 179,  74, 123,
     12, 214, 174,  29,  98, 192,  32,  68, 167,  99,  72, 143,  52, 164, 119, 185,
     63, 243, 127, 193, 105, 139,  56, 155,  21, 204,  50, 138,   8, 152,  36, 197,
    150, 105, 139,  71, 228, 152,  88, 223, 202,  39, 255, 178,  96, 237,  43, 210,
     15, 175,  49,  75,  23, 206,  84, 116, 189,  73, 110, 182, 217, 103, 231,  82,
     53, 244,  19, 205, 118,   1, 180, 132,  17, 154, 119,  23, 199,   6, 148, 111,
     89, 137, 220, 113, 254, 169, 227,   1, 245, 170,  18, 237,  59,  27, 131, 187,
     95, 168,  44, 183,  58, 250,  44, 107, 238,  57, 217,  79, 132, 225,  70, 251,
    161,  34, 186,   9, 128,  65,  36, 143,  89, 127,  44, 149,  81, 170, 253,   3,
    220, 121, 234, 136,  83, 158, 202,  73, 166,  94, 185,  33, 173, 104,  31, 182,
     57, 234,  82, 151, 196,  95, 160, 203,  61, 222, 188,  99, 198, 116,  68, 152,
     40,  72,  14, 103, 216,  23, 120,  10, 221,  48, 137, 248,  54, 156, 219, 129,
      0, 107, 206,  62, 239,  21, 219, 109,  38, 162,  14, 247,  32, 226,  21, 205,
    142, 177, 200, 147,  53, 177, 238, 145, 189, 114,   3, 198,  97,  17, 196,  86,
    229, 169,  20, 140,  49, 121, 178,   8, 243, 120,  71, 141,  54, 129, 181, 104,
      7,  90, 249,  28, 225,  99,  40,  87,  30, 242, 157,  75, 229, 120,  65, 150,
     47, 123, 250, 189,  92, 229,  69, 151,  84, 201, 173, 215,  93, 163,  77, 240,
    191, 125,  59, 166,  77, 134, 209, 169,  67, 205, 103,  35, 142, 178, 245,  28,
    201,  98,  72,  37, 163,  28, 131, 210,  45, 101,   3,  39, 238,  17, 207,  55,
};

inline unsigned Channel(unsigned top, unsigned bottom, unsigned code_max, float t) {
    const float rgb = top * (1.0f - t) + bottom * t;
    return static_cast<unsigned>(rgb * (code_max * kFraction / 255.0f) + 0.5f);
}
}  // namespace detail

inline void Generate(uint16_t* output, int width, int height, Palette palette) {
    const float inverse_height = height > 1 ? 1.0f / (height - 1) : 0.0f;
    for (int y = 0; y < height; ++y) {
        const float position = y * inverse_height;
        const float t = position * position * (3.0f - 2.0f * position);
        using detail::Channel;
        const unsigned r = Channel(palette.top >> 16, palette.bottom >> 16, 31, t);
        const unsigned g = Channel((palette.top >> 8) & 255, (palette.bottom >> 8) & 255, 63, t);
        const unsigned b = Channel(palette.top & 255, palette.bottom & 255, 31, t);
        const auto* noise = detail::kThreshold + (y % kTileWidth) * kTileWidth;
        for (int x = 0; x < width; ++x) {
            const unsigned threshold = noise[x % kTileWidth];
            *output++ = static_cast<uint16_t>(((r + threshold) / detail::kFraction << 11) |
                                              ((g + threshold) / detail::kFraction << 5) |
                                               (b + threshold) / detail::kFraction);
        }
    }
}

inline void DrawTiledRows(uint16_t* output, const uint16_t* tiles, int width, int y0, int y1) {
    if (width <= 0 || y0 >= y1) return;
    const int full_tiles = width / kTileWidth;
    const int tail_pixels = width % kTileWidth;
    const size_t tail_bytes = static_cast<size_t>(tail_pixels) * sizeof(uint16_t);
    const bool aligned32 = (reinterpret_cast<uintptr_t>(output) & 3u) == 0u &&
                           (reinterpret_cast<uintptr_t>(tiles) & 3u) == 0u &&
                           (width & 1) == 0;
    output += static_cast<size_t>(y0) * static_cast<size_t>(width);
    tiles += static_cast<size_t>(y0) * kTileWidth;
    for (int y = y0; y < y1; ++y) {
        if (aligned32) {
            const auto* src32 = reinterpret_cast<const uint32_t*>(tiles);
            auto* dst32 = reinterpret_cast<uint32_t*>(output);
            for (int i = 0; i < full_tiles; ++i, dst32 += kTileWidth / 2) {
#if defined(__GNUC__)
#pragma GCC unroll 16
#endif
                for (int k = 0; k < kTileWidth / 2; ++k) {
                    dst32[k] = src32[k];
                }
            }
            output = reinterpret_cast<uint16_t*>(dst32);
        } else {
            for (int i = 0; i < full_tiles; ++i) {
                std::memcpy(output, tiles, kTileWidth * sizeof(uint16_t));
                output += kTileWidth;
            }
        }
        if (tail_bytes != 0) {
            std::memcpy(output, tiles, tail_bytes);
            output += tail_pixels;
        }
        tiles += kTileWidth;
    }
}

inline void DrawTiled(uint16_t* output, const uint16_t* tiles, int width, int height) {
    DrawTiledRows(output, tiles, width, 0, height);
}

}  // namespace avatar_background
