#pragma once

#include "avatar_background.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace avatar_frame {

inline void SwapRgb565(uint16_t* dst, const uint16_t* src, size_t pixel_count) {
    if (!dst || !src || pixel_count == 0) return;
    if ((reinterpret_cast<uintptr_t>(dst) & 3u) == 0u &&
        (reinterpret_cast<uintptr_t>(src) & 3u) == 0u) {
        const auto* src32 = reinterpret_cast<const uint32_t*>(src);
        auto* dst32 = reinterpret_cast<uint32_t*>(dst);
        const size_t pairs = pixel_count / 2;
#if defined(__GNUC__)
#pragma GCC unroll 8
#endif
        for (size_t i = 0; i < pairs; ++i) {
            const uint32_t v = src32[i];
            dst32[i] = ((v & 0x00FF00FFu) << 8) | ((v & 0xFF00FF00u) >> 8);
        }
        if ((pixel_count & 1u) != 0u) {
            const uint16_t v = src[pixel_count - 1];
            dst[pixel_count - 1] = static_cast<uint16_t>((v << 8) | (v >> 8));
        }
        return;
    }
    for (size_t i = 0; i < pixel_count; ++i) {
        const uint16_t v = src[i];
        dst[i] = static_cast<uint16_t>((v << 8) | (v >> 8));
    }
}

inline void SwapRgb565InPlace(uint16_t* fb, int width, int height) {
    if (!fb || width <= 0 || height <= 0) return;
    SwapRgb565(fb, fb, static_cast<size_t>(width) * static_cast<size_t>(height));
}

inline void DrawTiledBackground(uint16_t* fb, const uint16_t* tiles, int width, int height) {
    if (!fb || !tiles || width <= 0 || height <= 0) return;
    avatar_background::DrawTiledRows(fb, tiles, width, 0, height);
}

inline void DrawAvatarGroundShadow(uint16_t* fb, int fb_w, int fb_h, float x, float y,
                                   float scale_ratio, float yaw_deg, const char* role_id,
                                   bool turn_active, float flight_amt = 0.0f) {
    if (!fb || fb_w <= 0 || fb_h <= 0 || scale_ratio <= 0.0f) return;
    const float front_foot_offset =
        (role_id && std::strcmp(role_id, "lingya") == 0) ? 141.0f : 148.0f;
    const float yaw_dist = std::min(yaw_deg, 360.0f - yaw_deg);
    const float turn_blend = turn_active ? std::clamp(yaw_dist / 22.5f, 0.0f, 1.0f) : 0.0f;
    const float cy = y + (front_foot_offset + (148.0f - front_foot_offset) * turn_blend) * scale_ratio;

    const float elev = std::max(0.0f, flight_amt * 28.0f);
    const float air_scale = 1.0f / (1.0f + elev * 0.014f);
    const float rx_scale = 1.0f + 0.30f * std::fabs(std::cos(yaw_deg * (3.14159265f / 180.0f)));
    const float rx = 24.0f * scale_ratio * rx_scale * air_scale;
    const float ry = 5.4f * scale_ratio * (0.75f + 0.25f * air_scale);
    const float max_alpha = 78.0f / (1.0f + elev * 0.025f);
    if (rx <= 0.5f || ry <= 0.5f) return;

    const int x0 = std::max(0, static_cast<int>(std::floor(x - rx)));
    const int x1 = std::min(fb_w - 1, static_cast<int>(std::ceil(x + rx)));
    const int y0 = std::max(0, static_cast<int>(std::floor(cy - ry)));
    const int y1 = std::min(fb_h - 1, static_cast<int>(std::ceil(cy + ry)));
    if (x0 > x1 || y0 > y1) return;

    const float inv_rx2 = 1.0f / (rx * rx);
    const float inv_ry2 = 1.0f / (ry * ry);
    constexpr uint32_t sr5 = 4u, sg6 = 8u, sb5 = 5u;

    for (int py = y0; py <= y1; ++py) {
        const float dy = (static_cast<float>(py) + 0.5f) - cy;
        const float dy2 = dy * dy * inv_ry2;
        if (dy2 >= 1.0f) continue;
        uint16_t* dst = fb + py * fb_w + x0;
        for (int px = x0; px <= x1; ++px, ++dst) {
            const float dx = (static_cast<float>(px) + 0.5f) - x;
            const float d2 = dx * dx * inv_rx2 + dy2;
            if (d2 >= 1.0f) continue;
            const float falloff = d2 < 0.55f ? 1.0f : (1.0f - d2) / 0.45f;
            const uint32_t alpha = static_cast<uint32_t>(max_alpha * falloff);
            if (alpha == 0u) continue;
            const uint32_t inv_a = 255u - alpha;
            const uint16_t d = *dst;
            const uint32_t dr = (d >> 11) & 31u;
            const uint32_t dg = (d >> 5) & 63u;
            const uint32_t db = d & 31u;
            const uint32_t or5 = (sr5 * alpha + dr * inv_a + 127u) / 255u;
            const uint32_t og6 = (sg6 * alpha + dg * inv_a + 127u) / 255u;
            const uint32_t ob5 = (sb5 * alpha + db * inv_a + 127u) / 255u;
            *dst = static_cast<uint16_t>((or5 << 11) | (og6 << 5) | ob5);
        }
    }
}

}  // namespace avatar_frame
