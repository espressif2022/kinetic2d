#include "../showcase_playback.h"
#include <cassert>

int main() {
    ShowcasePlayback playback;
    assert(!playback.frame_failed());
    assert(!playback.can_preserve_action(true));
    playback.frame_ok();
    assert(playback.can_preserve_action(true));
    assert(!playback.can_preserve_action(false));
    assert(!playback.frame_failed() && !playback.frame_failed());
    assert(playback.frame_failed());
    playback.schedule_next(0, 3);
    assert(playback.take(-1) == 1);
    playback.load_failed(1, false);
    playback.load_failed(4, true); // manual failure preserves the pending auto cursor
    playback.schedule_next(0, 3);
    assert(playback.take(-1) == 2);
    playback.loaded();
    playback.load_failed(3, true);
    playback.schedule_next(0, 5);
    assert(playback.take(-1) == 1);
    playback.schedule_next(2, 3);
    assert(playback.take(1) == 1); // user selection wins
    assert(playback.take(-1) == -1);
}
