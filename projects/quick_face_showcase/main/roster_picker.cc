#include "roster_picker.h"

#include <utility>

namespace {
constexpr int kPanelWidth = 332;
constexpr int kPanelHeight = 328;
constexpr int kListInset = 14;
constexpr int kRowHeight = 46;
constexpr int kRowGap = 5;

constexpr uint32_t kPanelBg = 0xFAFCFF;
constexpr uint32_t kPanelBorder = 0xFFFFFF;
constexpr uint32_t kScrimColor = 0x101620;
constexpr uint32_t kTextPrimary = 0x1C2734;
constexpr uint32_t kTextMuted = 0x526476;
constexpr uint32_t kRowBg = 0xEAF0F6;
constexpr uint32_t kRowBorder = 0xD6E0EB;
constexpr uint32_t kRowPressed = 0xD8E4F0;
constexpr uint32_t kActiveBg = 0x26856A;
constexpr uint32_t kActiveBorder = 0x6ECAB0;
constexpr uint32_t kActiveText = 0xFFFFFF;
constexpr uint32_t kAccentText = 0x22785F;

lv_obj_t* Label(lv_obj_t* parent, const lv_font_t* font, const char* text,
                uint32_t color = kTextPrimary) {
    auto* label = lv_label_create(parent);
    lv_label_set_text(label, text);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(color), 0);
    return label;
}

lv_obj_t* LightButton(lv_obj_t* parent, int radius = 12) {
    auto* button = lv_button_create(parent);
    lv_obj_set_style_radius(button, radius, 0);
    lv_obj_set_style_pad_all(button, 0, 0);
    lv_obj_set_style_shadow_width(button, 0, 0);
    lv_obj_set_style_bg_opa(button, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(button, lv_color_hex(kRowBg), 0);
    lv_obj_set_style_border_color(button, lv_color_hex(kRowBorder), 0);
    lv_obj_set_style_border_width(button, 1, 0);
    lv_obj_set_style_bg_color(button, lv_color_hex(kActiveBg), LV_STATE_CHECKED);
    lv_obj_set_style_border_color(button, lv_color_hex(kActiveBorder), LV_STATE_CHECKED);
    lv_obj_set_style_bg_color(button, lv_color_hex(kRowPressed), LV_STATE_PRESSED);
    return button;
}

lv_obj_t* CreateModalShell(lv_obj_t* parent, lv_event_cb_t close_cb, void* user_data,
                           lv_obj_t*& out_panel) {
    auto* overlay = lv_obj_create(parent);
    lv_obj_remove_style_all(overlay);
    lv_obj_set_size(overlay, LV_PCT(100), LV_PCT(100));
    lv_obj_center(overlay);
    lv_obj_set_style_bg_color(overlay, lv_color_hex(kScrimColor), 0);
    lv_obj_set_style_bg_opa(overlay, 115, 0);
    lv_obj_remove_flag(overlay, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(overlay, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(overlay, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(overlay, close_cb, LV_EVENT_CLICKED, user_data);

    // Stay centered inside the display's rounded-corner safe area.
    auto* panel = lv_obj_create(overlay);
    lv_obj_set_size(panel, kPanelWidth, kPanelHeight);
    lv_obj_center(panel);
    lv_obj_remove_flag(panel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(panel, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(panel, lv_color_hex(kPanelBg), 0);
    lv_obj_set_style_bg_opa(panel, 242, 0);
    lv_obj_set_style_border_color(panel, lv_color_hex(kPanelBorder), 0);
    lv_obj_set_style_border_width(panel, 1, 0);
    lv_obj_set_style_radius(panel, 24, 0);
    lv_obj_set_style_pad_all(panel, 0, 0);
    lv_obj_set_style_shadow_width(panel, 0, 0);
    out_panel = panel;
    return overlay;
}

lv_obj_t* CreateHeaderIconButton(lv_obj_t* panel, const char* symbol, lv_align_t align,
                                 int32_t x_ofs, lv_event_cb_t cb, void* user_data) {
    auto* btn = LightButton(panel, LV_RADIUS_CIRCLE);
    lv_obj_set_size(btn, 44, 44);
    lv_obj_align(btn, align, x_ofs, 8);
    lv_obj_set_style_bg_color(btn, lv_color_hex(0xE3EBF3), 0);
    lv_obj_set_style_bg_color(btn, lv_color_hex(0xCBD9E8), LV_STATE_PRESSED);
    lv_obj_set_style_border_width(btn, 0, 0);
    lv_obj_set_ext_click_area(btn, 12);
    auto* lbl = Label(btn, &lv_font_montserrat_16, symbol, kTextMuted);
    lv_obj_remove_flag(lbl, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_center(lbl);
    lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, user_data);
    return btn;
}

lv_obj_t* CreateHeaderBackButton(lv_obj_t* panel, const lv_font_t* font, lv_event_cb_t cb,
                                 void* user_data) {
    auto* btn = LightButton(panel, LV_RADIUS_CIRCLE);
    lv_obj_set_size(btn, 78, 44);
    lv_obj_align(btn, LV_ALIGN_TOP_LEFT, 10, 8);
    lv_obj_set_style_bg_color(btn, lv_color_hex(0xE3EBF3), 0);
    lv_obj_set_style_bg_color(btn, lv_color_hex(0xCBD9E8), LV_STATE_PRESSED);
    lv_obj_set_style_border_width(btn, 0, 0);
    lv_obj_set_flex_flow(btn, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(btn, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(btn, 5, 0);
    lv_obj_set_ext_click_area(btn, 14);

    auto* icon = Label(btn, &lv_font_montserrat_16, LV_SYMBOL_LEFT, kTextPrimary);
    lv_obj_remove_flag(icon, LV_OBJ_FLAG_CLICKABLE);

    auto* text = Label(btn, font, "返回", kTextPrimary);
    lv_obj_remove_flag(text, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, user_data);
    return btn;
}

uint32_t AccentFromPalette(uint32_t rgb) {
    const float r = static_cast<float>((rgb >> 16) & 0xFF);
    const float g = static_cast<float>((rgb >> 8) & 0xFF);
    const float b = static_cast<float>(rgb & 0xFF);
    const float m = (r + g + b) / 3.0f;
    const auto adj = [m](float c) -> uint32_t {
        const float v = (m + (c - m) * 1.75f) * 0.76f;
        return static_cast<uint32_t>(v < 0.0f ? 0.0f : (v > 255.0f ? 255.0f : v + 0.5f));
    };
    return (adj(r) << 16) | (adj(g) << 8) | adj(b);
}

lv_obj_t* CreateColorDot(lv_obj_t* parent, uint32_t rgb, bool on_active) {
    auto* dot = lv_obj_create(parent);
    lv_obj_remove_style_all(dot);
    lv_obj_set_size(dot, 10, 10);
    lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(dot, lv_color_hex(on_active ? rgb : AccentFromPalette(rgb)), 0);
    lv_obj_set_style_border_width(dot, 1, 0);
    lv_obj_set_style_border_color(dot, lv_color_hex(on_active ? 0xFFFFFF : 0xD0DCE8), 0);
    lv_obj_clear_flag(dot, LV_OBJ_FLAG_CLICKABLE);
    return dot;
}
}  // namespace

void RosterPicker::Init(lv_obj_t* parent, const lv_font_t* font, std::vector<Role> roles,
                        Select select, void* context) {
    roles_ = std::move(roles);
    select_ = select;
    context_ = context;
    font_ = font;

    lv_obj_t* panel = nullptr;
    overlay_ = CreateModalShell(parent, OnClose, this, panel);

    back_ = CreateHeaderBackButton(panel, font_, OnBack, this);
    CreateHeaderIconButton(panel, LV_SYMBOL_CLOSE, LV_ALIGN_TOP_RIGHT, -10, OnClose, this);

    heading_ = Label(panel, font_, "选择人物", kTextPrimary);
    lv_obj_set_width(heading_, kPanelWidth - 2 * 60);
    lv_label_set_long_mode(heading_, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_text_align(heading_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(heading_, LV_ALIGN_TOP_MID, 0, 20);

    list_ = lv_obj_create(panel);
    lv_obj_remove_style_all(list_);
    lv_obj_set_size(list_, kPanelWidth - 2 * kListInset, 5 * kRowHeight + 4 * kRowGap);
    lv_obj_align(list_, LV_ALIGN_TOP_MID, 0, 60);
    lv_obj_set_flex_flow(list_, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(list_, kRowGap, 0);
    lv_obj_set_scroll_dir(list_, LV_DIR_VER);
    lv_obj_add_flag(list_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(list_, LV_OBJ_FLAG_SCROLL_CHAIN);
    lv_obj_remove_flag(list_, LV_OBJ_FLAG_SCROLL_ELASTIC);
    lv_obj_set_scrollbar_mode(list_, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_style_bg_opa(list_, LV_OPA_COVER, LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_color(list_, lv_color_hex(0x7DA2BA), LV_PART_SCROLLBAR);
    lv_obj_set_style_width(list_, 3, LV_PART_SCROLLBAR);
    lv_obj_set_style_pad_right(list_, 2, LV_PART_SCROLLBAR);
}

void RosterPicker::Open(size_t current_model) {
    if (roles_.empty()) return;
    current_model_ = current_model;
    lv_obj_remove_flag(overlay_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(overlay_);

    // Jump straight into the current role's outfit list when that role has multiple looks.
    size_t initial_page = SIZE_MAX;
    for (size_t i = 0; i < roles_.size(); ++i) {
        const auto& role = roles_[i];
        if (current_model >= role.first_model &&
            current_model - role.first_model < role.outfits.size()) {
            if (role.outfits.size() > 1) initial_page = i;
            break;
        }
    }
    ShowPage(initial_page);
}

void RosterPicker::Close() {
    lv_obj_add_flag(overlay_, LV_OBJ_FLAG_HIDDEN);
}

bool RosterPicker::IsOpen() const {
    return overlay_ && !lv_obj_has_flag(overlay_, LV_OBJ_FLAG_HIDDEN);
}

void RosterPicker::ShowPage(size_t role) {
    page_role_ = role;
    const bool outfits = role != SIZE_MAX;
    lv_obj_set_flag(back_, LV_OBJ_FLAG_HIDDEN, !outfits);
    lv_obj_set_width(heading_, outfits ? kPanelWidth - 2 * 96 : kPanelWidth - 2 * 60);
    lv_obj_align(heading_, LV_ALIGN_TOP_MID, 0, 20);
    lv_label_set_text(heading_, outfits ? roles_[role].name.c_str() : "选择人物");
    lv_obj_clean(list_);
    lv_obj_scroll_to_y(list_, 0, LV_ANIM_OFF);

    lv_obj_t* selected = nullptr;
    const size_t count = outfits ? roles_[role].outfits.size() : roles_.size();
    for (size_t i = 0; i < count; ++i) {
        const Role& item = roles_[outfits ? role : i];
        const bool active = outfits ? current_model_ == item.first_model + i
                                    : current_model_ >= item.first_model &&
                                          current_model_ - item.first_model < item.outfits.size();
        const bool submenu = !outfits && item.outfits.size() > 1;
        const uint32_t dot_rgb = outfits
            ? (i < item.outfit_colors.size() ? item.outfit_colors[i] : item.color)
            : item.color;

        auto* row = LightButton(list_, 12);
        lv_obj_set_size(row, LV_PCT(100), kRowHeight);
        lv_obj_add_event_cb(row, OnRow, LV_EVENT_CLICKED, this);
        if (active) {
            lv_obj_add_state(row, LV_STATE_CHECKED);
            selected = row;
        }

        auto* dot = CreateColorDot(row, dot_rgb, active);
        lv_obj_align(dot, LV_ALIGN_LEFT_MID, 14, 0);

        auto* name = Label(row, font_, outfits ? item.outfits[i].c_str() : item.name.c_str(),
                           active ? kActiveText : kTextPrimary);
        lv_obj_set_width(name, submenu ? 186 : 230);
        lv_label_set_long_mode(name, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_align(name, LV_ALIGN_LEFT_MID, 32, 0);

        if (submenu) {
            auto* meta = Label(row, font_, "", active ? kActiveText : kAccentText);
            lv_label_set_text_fmt(meta, "%u 套", static_cast<unsigned>(item.outfits.size()));
            lv_obj_align(meta, LV_ALIGN_RIGHT_MID, -34, 0);
        }
        if (submenu || active) {
            auto* mark = Label(row, &lv_font_montserrat_16,
                               submenu ? LV_SYMBOL_RIGHT : LV_SYMBOL_OK,
                               active ? kActiveText : kAccentText);
            lv_obj_align(mark, LV_ALIGN_RIGHT_MID, -14, 0);
        }
    }
    if (selected) {
        lv_obj_update_layout(list_);
        lv_obj_scroll_to_view(selected, LV_ANIM_OFF);
    }
}

void RosterPicker::SelectRow(size_t row) {
    if (page_role_ == SIZE_MAX && roles_[row].outfits.size() > 1) {
        ShowPage(row);
        return;
    }
    const size_t model = page_role_ == SIZE_MAX ? roles_[row].first_model
                                                : roles_[page_role_].first_model + row;
    Close();
    select_(model, context_);
}

void RosterPicker::OnClose(lv_event_t* event) {
    if (lv_event_get_target(event) != lv_event_get_current_target(event)) return;
    static_cast<RosterPicker*>(lv_event_get_user_data(event))->Close();
}

void RosterPicker::OnBack(lv_event_t* event) {
    static_cast<RosterPicker*>(lv_event_get_user_data(event))->ShowPage(SIZE_MAX);
}

void RosterPicker::OnRow(lv_event_t* event) {
    auto& picker = *static_cast<RosterPicker*>(lv_event_get_user_data(event));
    picker.SelectRow(lv_obj_get_index(lv_event_get_current_target_obj(event)));
}

void ActionDrawer::Init(lv_obj_t* parent, const lv_font_t* font, Select select, void* context) {
    select_ = select;
    context_ = context;
    font_ = font;

    lv_obj_t* panel = nullptr;
    overlay_ = CreateModalShell(parent, OnClose, this, panel);

    CreateHeaderIconButton(panel, LV_SYMBOL_CLOSE, LV_ALIGN_TOP_RIGHT, -10, OnClose, this);

    heading_ = Label(panel, font_, "动作列表", kTextPrimary);
    lv_obj_set_width(heading_, kPanelWidth - 2 * 60);
    lv_label_set_long_mode(heading_, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_text_align(heading_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(heading_, LV_ALIGN_TOP_MID, 0, 20);

    // Exact 5 visible rows (5 * 40 + 4 * 10 = 240px) with dedicated right scrollbar gutter.
    grid_ = lv_obj_create(panel);
    lv_obj_remove_style_all(grid_);
    lv_obj_set_size(grid_, kPanelWidth - 2 * kListInset, 5 * 40 + 4 * 10);
    lv_obj_align(grid_, LV_ALIGN_TOP_MID, 0, 62);
    lv_obj_set_flex_flow(grid_, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_flex_align(grid_, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(grid_, 10, 0);
    lv_obj_set_style_pad_column(grid_, 8, 0);
    lv_obj_set_style_pad_right(grid_, 10, 0);
    lv_obj_set_scroll_dir(grid_, LV_DIR_VER);
    lv_obj_add_flag(grid_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(grid_, LV_OBJ_FLAG_SCROLL_CHAIN);
    lv_obj_remove_flag(grid_, LV_OBJ_FLAG_SCROLL_ELASTIC);
    lv_obj_set_scrollbar_mode(grid_, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_style_bg_opa(grid_, LV_OPA_COVER, LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_color(grid_, lv_color_hex(0x7DA2BA), LV_PART_SCROLLBAR);
    lv_obj_set_style_width(grid_, 3, LV_PART_SCROLLBAR);
    lv_obj_set_style_pad_right(grid_, 1, LV_PART_SCROLLBAR);
}

void ActionDrawer::Open(const std::string& role_name, const std::vector<std::string>& labels,
                        size_t current_action) {
    if (labels.empty()) return;
    std::string title = "动作列表 · " + role_name;
    lv_label_set_text(heading_, title.c_str());
    lv_obj_clean(grid_);
    lv_obj_scroll_to_y(grid_, 0, LV_ANIM_OFF);

    // 304 - 10 (right gutter) - 8 (column gap) = 286 => 143px per chip.
    constexpr int kChipWidth = 143;
    constexpr int kChipHeight = 40;
    lv_obj_t* selected = nullptr;

    for (size_t i = 0; i < labels.size(); ++i) {
        const bool active = (i == current_action);
        auto* chip = LightButton(grid_, 12);
        lv_obj_set_size(chip, kChipWidth, kChipHeight);
        lv_obj_add_event_cb(chip, OnChip, LV_EVENT_CLICKED, this);
        if (active) {
            lv_obj_add_state(chip, LV_STATE_CHECKED);
            selected = chip;
            auto* icon = Label(chip, &lv_font_montserrat_16, LV_SYMBOL_PLAY, kActiveText);
            lv_obj_align(icon, LV_ALIGN_LEFT_MID, 10, 0);
        }

        auto* lbl = Label(chip, font_, labels[i].c_str(), active ? kActiveText : kTextPrimary);
        lv_obj_set_width(lbl, active ? kChipWidth - 36 : kChipWidth - 20);
        lv_label_set_long_mode(lbl, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_align(lbl, LV_ALIGN_LEFT_MID, active ? 28 : 12, 0);
    }

    lv_obj_remove_flag(overlay_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(overlay_);
    if (selected) {
        lv_obj_update_layout(grid_);
        lv_obj_scroll_to_view(selected, LV_ANIM_OFF);
    }
}

void ActionDrawer::Close() {
    if (overlay_) lv_obj_add_flag(overlay_, LV_OBJ_FLAG_HIDDEN);
}

bool ActionDrawer::IsOpen() const {
    return overlay_ && !lv_obj_has_flag(overlay_, LV_OBJ_FLAG_HIDDEN);
}

void ActionDrawer::OnClose(lv_event_t* event) {
    if (lv_event_get_target(event) != lv_event_get_current_target(event)) return;
    static_cast<ActionDrawer*>(lv_event_get_user_data(event))->Close();
}

void ActionDrawer::OnChip(lv_event_t* event) {
    auto& drawer = *static_cast<ActionDrawer*>(lv_event_get_user_data(event));
    const size_t idx = lv_obj_get_index(lv_event_get_current_target_obj(event));
    drawer.Close();
    if (drawer.select_) drawer.select_(idx, drawer.context_);
}
