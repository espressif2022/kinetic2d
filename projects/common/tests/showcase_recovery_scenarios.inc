// Compiled only in the on-device fault regression. Exercise the real mode and
// model entry points after an interrupted StartAction, then resume the playlist.
void RosterApp::CheckRecoveryTransitions() {
    static unsigned phase;
    static unsigned drawn;
    static bool checked_skin;
    if (phase == 0 && current_model_ == 0 && current_action_ == 0 && action_ready_) {
        inject_start_failure_ = true;
        StartAction(0);
        assert(!action_ready_);
        playback_.frame_failed();
        playback_.frame_failed();
        SetParallax(true);
        assert(playback_.can_preserve_action(true));
        drawn = display_frames_.rendered;
        phase = 1;
    } else if (phase == 1 && display_frames_.rendered - drawn >= 3 && parallax_) {
        ESP_LOGI(kTag, "Recovery test: parallax rendered after failed start");
        StartAction(0);
        pending_model_.store(3);
        phase = 2;
    } else if (phase == 2 && !checked_skin && current_model_ == 2 && action_ready_) {
        size_t target = current_model_;
        for (size_t i = 0; i < models_.size(); ++i) {
            if (models_[i].scene_file == loaded_scene_file_ &&
                models_[i].scene_skin != models_[current_model_].scene_skin) {
                target = i;
                break;
            }
        }
        checked_skin = true;
        inject_start_failure_ = true;
        StartAction(current_action_);
        const size_t previous = current_model_;
        if (!action_ready_ && LoadModel(target, true) && action_ready_) {
            ESP_LOGI(kTag, "Recovery test: same bundle restarted action after failed start (%u -> %u)",
                     (unsigned)previous, (unsigned)current_model_);
        }
    }
}
