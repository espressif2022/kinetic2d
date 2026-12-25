#pragma once

#include <algorithm>
#include <cmath>

struct ParallaxFollow {
    float eyes_x{}, eyes_y{}, head_x{}, head_y{}, shoulders{};
    float left_arm{}, right_arm{};

    void Update(float x, float y, bool touch, float dt) {
        x = std::clamp(x, -1.0f, 1.0f);
        y = std::clamp(y, -1.0f, 1.0f);
        auto approach = [dt](float& state, float target, float rate) {
            state += -std::expm1(-rate * dt) * (target - state);
        };
        auto outside = [](float v, float threshold) {
            return std::copysign(std::max(0.0f, std::abs(v) - threshold) / (1 - threshold), v);
        };
        // Fixate first. Small touches stay in the eyes; device tilt leads with the head.
        approach(eyes_x, touch ? x : 0.32f * x, touch ? 30 : 9);
        approach(eyes_y, touch ? y : 0.32f * y, touch ? 30 : 9);
        approach(head_x, outside(x, touch ? 0.14f : 0.04f), touch ? 9 : 7);
        approach(head_y, outside(y, touch ? 0.14f : 0.04f), touch ? 9 : 7);
        approach(shoulders, outside(head_x, touch ? 0.30f : 0.10f), 5);
        // Reach to the near side. A high central target lifts both hands.
        const float lift = touch ? std::max(0.0f, -outside(y, 0.38f)) : 0.0f;
        const float reach = outside(x, touch ? 0.28f : 0.55f) * (touch ? 0.90f : 0.48f);
        const float left = std::max(-reach, lift * 0.75f * (1 - std::max(0.0f, x)));
        const float right = std::max(reach, lift * 0.75f * (1 + std::min(0.0f, x)));
        approach(left_arm, left, left > left_arm ? 7.5f : 4.5f);
        approach(right_arm, right, right > right_arm ? 7.5f : 4.5f);
    }
};
