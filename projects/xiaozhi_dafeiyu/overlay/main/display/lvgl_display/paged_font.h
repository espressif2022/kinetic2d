#pragma once
#include "font_pages.h"
#include "lvgl_font.h"
#include <esp_rom_crc.h>
#include <esp_heap_caps.h>
#include <miniz.h>
#include <memory>
#include <mutex>
#include <new>

class PagedFont final : public LvglCBinFont {
public:
    static bool InflatePage(const uint8_t* src, size_t src_size, uint8_t* dst, size_t dst_size) {
        auto* decoder = static_cast<tinfl_decompressor*>(
            heap_caps_malloc(sizeof(tinfl_decompressor), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (!decoder) {
            return false;
        }
        tinfl_init(decoder);
        size_t in_size = src_size;
        size_t out_size = dst_size;
        const auto status = tinfl_decompress(
            decoder, src, &in_size, dst, dst, &out_size,
            TINFL_FLAG_PARSE_ZLIB_HEADER | TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
        heap_caps_free(decoder);
        return status == TINFL_STATUS_DONE && out_size == dst_size;
    }

    static std::shared_ptr<LvglCBinFont> Load(void* data, size_t n) {
        static_assert(sizeof(lv_font_t)==36 && sizeof(lv_font_fmt_txt_glyph_dsc_t)==16);
        auto bytes = static_cast<uint8_t*>(data);
        if (!FontPages::Valid(bytes, n, [](const uint8_t* p, size_t len) {
            return esp_rom_crc32_le(0,p,len);
        })) return {};
        auto result = std::shared_ptr<PagedFont>(new PagedFont(bytes));
        auto f = const_cast<lv_font_t*>(result->font());
        if (!f || result->bpp()!=4) return {};
        void* cache = heap_caps_malloc(sizeof(FontPages), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!cache) return {};
        result->pages_ = new(cache) FontPages;
        if (!result->pages_->Read(bytes, 0, 1, InflatePage)) return {};
        f->static_bitmap = 0;
        f->user_data = result.get();
        f->get_glyph_bitmap = Bitmap;
        return result;
    }
    ~PagedFont() override { heap_caps_free(pages_); }
private:
    explicit PagedFont(uint8_t* bytes) : LvglCBinFont(bytes+12), data_(bytes) {}
    const uint8_t* data_;
    FontPages* pages_ = nullptr;
    std::mutex mutex_;

    static const void* Bitmap(lv_font_glyph_dsc_t* g, lv_draw_buf_t* draw) {
        if (!draw || g->req_raw_bitmap || !g->gid.index || g->gid.index>=6847) return nullptr;
        auto f = *g->resolved_font;
        auto self = static_cast<PagedFont*>(f.user_data);
        auto dsc = *static_cast<const lv_font_fmt_txt_dsc_t*>(f.dsc);
        // Use LVGL itself to unpack a temporary single-glyph descriptor into draw.
        // No pointer into the page cache can escape the mutex.
        lv_font_fmt_txt_glyph_dsc_t glyphs[2] = {{}, dsc.glyph_dsc[g->gid.index]};
        auto& target = glyphs[1];
        size_t n = g->stride ? g->stride*target.box_h : (target.box_w*target.box_h+1)/2;
        std::lock_guard<std::mutex> lock(self->mutex_);
        if (!self->pages_->Read(self->data_, target.bitmap_index, n, InflatePage))
            return nullptr;
        target.bitmap_index = 0;
        dsc.glyph_bitmap = self->pages_->glyph;
        dsc.glyph_dsc = glyphs;
        f.dsc = &dsc;
        auto local = *g;
        local.resolved_font = &f;
        local.gid.index = 1;
        return lv_font_get_bitmap_fmt_txt(&local, draw);
    }
};
