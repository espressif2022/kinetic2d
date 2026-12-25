#pragma once

#include <lvgl.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

class RosterPicker {
public:
    struct Role {
        std::string name;
        size_t first_model;
        uint32_t color;
        std::vector<std::string> outfits;
        std::vector<uint32_t> outfit_colors;
    };

    using Select = void (*)(size_t model, void* context);

    void Init(lv_obj_t* parent, const lv_font_t* font, std::vector<Role> roles,
              Select select, void* context);
    void Open(size_t current_model);
    void Close();
    bool IsOpen() const;

private:
    void ShowPage(size_t role);
    void SelectRow(size_t row);
    static void OnClose(lv_event_t* event);
    static void OnBack(lv_event_t* event);
    static void OnRow(lv_event_t* event);

    std::vector<Role> roles_;
    Select select_ = nullptr;
    void* context_ = nullptr;
    const lv_font_t* font_ = nullptr;
    lv_obj_t* overlay_ = nullptr;
    lv_obj_t* back_ = nullptr;
    lv_obj_t* heading_ = nullptr;
    lv_obj_t* list_ = nullptr;
    size_t current_model_ = SIZE_MAX;
    size_t page_role_ = SIZE_MAX;
};

class ActionDrawer {
public:
    using Select = void (*)(size_t action_index, void* context);

    void Init(lv_obj_t* parent, const lv_font_t* font, Select select, void* context);
    void Open(const std::string& role_name, const std::vector<std::string>& labels,
              size_t current_action);
    void Close();
    bool IsOpen() const;

private:
    static void OnClose(lv_event_t* event);
    static void OnChip(lv_event_t* event);

    Select select_ = nullptr;
    void* context_ = nullptr;
    const lv_font_t* font_ = nullptr;
    lv_obj_t* overlay_ = nullptr;
    lv_obj_t* heading_ = nullptr;
    lv_obj_t* grid_ = nullptr;
};
