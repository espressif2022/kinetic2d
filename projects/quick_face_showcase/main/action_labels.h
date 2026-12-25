#pragma once

#include <string_view>

inline const char* RosterActionLabel(std::string_view id) {
    struct Entry {
        std::string_view id;
        const char* label;
    };
    static constexpr Entry kLabels[] = {
        {"idle", "待机"}, {"speak", "说话"}, {"listen", "倾听"}, {"wave", "挥手"},
        {"happy", "开心"}, {"wink", "眨眼"}, {"sparkle", "星星眼"}, {"shy", "害羞"},
        {"think", "思考"}, {"surprise", "惊讶"}, {"angry", "生气"}, {"sad", "难过"},
        {"cry", "委屈"}, {"nod", "点头"}, {"shake", "摇头"}, {"sleepy", "犯困"},
    };
    for (const auto& entry : kLabels) {
        if (entry.id == id) return entry.label;
    }
    return "动作";
}
