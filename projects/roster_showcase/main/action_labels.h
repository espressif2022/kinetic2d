#pragma once

#include <string_view>

inline const char* RosterActionLabel(std::string_view id) {
    struct Entry {
        std::string_view id;
        const char* label;
    };
    static constexpr Entry kLabels[] = {
        {"idle", "待机"}, {"breathe", "呼吸待机"}, {"wave", "挥手"}, {"walk", "走路"},
        {"groove", "跟着节拍摇摆"}, {"nod", "点头"}, {"shake", "摇头"},
        {"shy", "害羞"}, {"surprise", "惊讶"}, {"bow", "鞠躬"},
        {"hop", "小跳"}, {"listen", "侧耳听"}, {"think", "思考"},
        {"sad", "委屈难过"}, {"angry", "生气"}, {"sleepy", "犯困"},
        {"sleep", "睡觉"}, {"speak", "说话讲解"}, {"gesture", "手势示意"},
        {"playful", "俏皮猫嘴"}, {"worried", "委屈难过"},
        {"sway", "左右摇摆"}, {"side_turn", "侧身回望"}, {"dance_steps", "跳舞步"},
        {"cheer_jump", "跳起来欢呼"}, {"dance_wave", "挥手跳舞"},
        {"sleeve_salute", "抬袖致意"}, {"raven_pose", "乌鸦展翅"},
        {"eyes_demo", "眼神变化"}, {"snack_check", "检查零食"},
        {"salute", "敬礼"}, {"present_snack", "递出零食"}, {"shake_snack", "摇晃零食袋"},
        {"shrug", "耸肩"}, {"hands_on_hips", "双手叉腰"}, {"peek_side_to_side", "左右张望"},
        {"surprise_hop", "吓一跳"}, {"march", "踏步"}, {"sidestep", "侧步"},
        {"blink", "眨眼"}, {"wink", "单眼眨"}, {"look_around", "环顾四周"}, {"happy", "开心"},
        {"face_blink", "眨眼"}, {"face_wink_l", "左眼眨"}, {"face_wink_r", "右眼眨"}, {"face_smile", "笑眼"},
        {"pose-ready", "准备姿势"}, {"pose-grin", "咧嘴笑"}, {"pose-wink", "俏皮眨眼"},
        {"pose-proud", "得意"}, {"pose-puzzled", "疑惑"}, {"pose-shocked", "震惊"},
        {"pose-quiet", "安静"}, {"pose-cheer", "欢呼"},
        {"back_shoulder_triple", "背身三连肩"}, {"switch-shoulders", "交替撞肩"},
        {"low-shoulder", "低身顶肩"}, {"jump-shoulder", "跳起顶肩"}, {"turn-shoulder", "转身顶肩"},
        {"three-dribbles", "三连运球"}, {"crossover", "交叉运球"}, {"through-legs", "胯下运球"},
        {"behind-back", "背后运球"}, {"spin-dribble", "转身运球"}, {"toss-catch", "抛球接住"},
        {"flash-step", "闪身步"}, {"bear-shake", "狗熊哆嗦毛"}, {"rogue-kick", "浪子踢球"},
        {"ponder", "托腮思考"}, {"celebrate", "庆祝"}, {"doze", "小憩"},
        {"double_take", "猛然回头"}, {"signal_lost", "信号丢失"}, {"hot_floor", "地板烫脚"},
        {"undo_snack", "零食撤回"}, {"self_clearance", "给自己放行"},
        {"snack_shoulder_relay", "左右肩三连撞"}, {"snack_shimmy", "抖肩膀"},
        {"snack_low_shoulder", "低身顶袋"}, {"snack_toss_catch", "抛袋接住"},
        {"prodigal_kick", "浪子踢球"}, {"head_sway", "摇头晃脑"},
        {"folk_steps_medley", "热梗串烧"}, {"flash_step", "闪身步"}, {"step_back", "后撤步"},
        {"bear_shiver", "狗熊哆嗦毛"}, {"five_beat_inspection", "闪电五连检"},
    };
    for (const auto& entry : kLabels) {
        if (entry.id == id) return entry.label;
    }
    return "动作";
}
