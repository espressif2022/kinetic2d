#pragma once

#include <stddef.h>

// Owned by the render task. Automatic loads run between frames; a manual
// request takes priority over an already scheduled automatic transition.
class ShowcasePlayback {
public:
    bool frame_failed() {
        if (++failures_ < 3) return false;
        failures_ = 0;
        return true;
    }
    void frame_ok() { failures_ = 0; }
    bool can_preserve_action(bool ready) const { return ready && failures_ == 0; }
    void schedule_next(size_t current, size_t count) {
        if (count < 2) return;
        size_t next = (last_attempt_ < 0 ? current + 1 : size_t(last_attempt_) + 1) % count;
        if (next == current) next = (next + 1) % count;
        queued_ = int(next);
    }
    int take(int manual) {
        int next = manual >= 0 ? manual : queued_;
        queued_ = -1;
        return next;
    }
    void loaded() { last_attempt_ = -1; failures_ = 0; }
    void load_failed(int index, bool manual) { if (!manual) last_attempt_ = index; }
private:
    unsigned failures_ = 0;
    int queued_ = -1;
    int last_attempt_ = -1;
};
