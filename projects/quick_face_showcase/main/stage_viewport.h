#pragma once

#include <algorithm>
#include <cmath>

class StageViewport {
public:
    struct Point {
        float x = 0.0f;
        float y = 0.0f;
    };

    static constexpr float kMaxZoom = 3.0f;

    StageViewport(float width, float height) : center_{width * 0.5f, height * 0.5f} {}

    float Zoom() const { return zoom_; }
    bool IsMagnified() const { return zoom_ > 1.0f; }
    float ScreenX(float x) const { return center_.x + (x - center_.x) * zoom_ + pan_.x; }
    float ScreenY(float y) const { return center_.y + (y - center_.y) * zoom_ + pan_.y; }

    void Reset() {
        zoom_ = 1.0f;
        pan_ = {};
    }

    void PanBy(float dx, float dy) {
        pan_.x += dx;
        pan_.y += dy;
        ClampPan();
    }

    void BeginPinch(Point a, Point b) {
        pinch_distance_ = 0.0f;
        UpdatePinch(a, b);
    }

    void UpdatePinch(Point a, Point b) {
        const float distance = std::hypot(a.x - b.x, a.y - b.y);
        const Point midpoint{(a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f};
        if (pinch_distance_ == 0.0f) {
            if (distance < 24.0f) return;
            pinch_distance_ = distance;
            pinch_zoom_ = zoom_;
            pinch_focus_ = {(midpoint.x - center_.x - pan_.x) / zoom_,
                            (midpoint.y - center_.y - pan_.y) / zoom_};
        }

        // Keep the stage point under the initial midpoint beneath the fingers.
        zoom_ = std::clamp(pinch_zoom_ * distance / pinch_distance_, 0.75f, kMaxZoom);
        pan_ = {midpoint.x - center_.x - pinch_focus_.x * zoom_,
                midpoint.y - center_.y - pinch_focus_.y * zoom_};
        ClampPan();
    }

private:
    void ClampPan() {
        const float extra = std::max(zoom_ - 1.0f, 0.0f);
        pan_.x = std::clamp(pan_.x, -center_.x * extra, center_.x * extra);
        pan_.y = std::clamp(pan_.y, -center_.y * extra, center_.y * extra);
    }

    const Point center_;
    Point pan_;
    Point pinch_focus_;
    float zoom_ = 1.0f;
    float pinch_zoom_ = 1.0f;
    float pinch_distance_ = 0.0f;
};
