#pragma once

#include <cmath>
#include <cstdint>

class StageTurn {
public:
    bool Active() const { return started_us_ != 0; }
    bool Dragging() const { return Active() && released_us_ == 0; }
    // Keep the original action paused through a re-grab and the entire return.
    bool AdvanceReturn(int64_t now_us) {
        if (!released_us_) return false;
        const int64_t elapsed = now_us - released_us_;
        if (elapsed >= return_us_) {
            yaw_ = resume_yaw_;
            return true;
        }
        if (elapsed <= 0) return false;
        const float t = float(elapsed) / float(return_us_);
        SetDragOffset(return_delta_ * t * t * (3.0f - 2.0f * t));
        return false;
    }

    void BeginDrag(int64_t now_us, float displayed_yaw) {
        if (!Active()) {
            started_us_ = now_us;
            resume_yaw_ = displayed_yaw;
        }
        released_us_ = 0;
        drag_start_yaw_ = displayed_yaw;
        yaw_ = displayed_yaw;
    }

    void SetDragOffset(float degrees) {
        yaw_ = std::fmod(drag_start_yaw_ + degrees, 360.0f);
        if (yaw_ < 0.0f) yaw_ += 360.0f;
    }

    void Release(int64_t now_us) {
        if (!Dragging()) return;
        released_us_ = now_us;
        drag_start_yaw_ = yaw_;
        return_delta_ = std::remainder(resume_yaw_ - yaw_, 360.0f);
        const float distance = std::fabs(return_delta_);
        return_us_ = distance < 0.25f ? 0 : 90000 + int64_t(distance * 2000.0f);
    }

    float Yaw() const { return yaw_; }
    float ResumeYaw() const { return resume_yaw_; }
    int64_t PausedUs(int64_t now_us) const {
        return now_us - started_us_;
    }

    void Reset() { *this = {}; }

private:
    int64_t started_us_ = 0;
    int64_t released_us_ = 0;
    int64_t return_us_ = 0;
    float return_delta_ = 0.0f;
    float resume_yaw_ = 0.0f;
    float drag_start_yaw_ = 0.0f;
    float yaw_ = 0.0f;
};
