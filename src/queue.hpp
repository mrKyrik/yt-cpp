#pragma once

#include "app_state.hpp"
#include "input_hud.hpp"
#include <string>
#include <vector>

struct PlaybackContext {
    std::vector<VideoItem>& queue;
    int& playing_idx;
    int jump_to_idx = -1;
    bool queue_open = false;
    double resume_sec = 0.0;
    bool start_paused = false;
    std::string nav_target;
    std::string nav_label;
};

struct QueueUiState {
    int cursor_idx = 0;
    bool move_mode = false;

    void clamp(const PlaybackContext& ctx);
    void sync_on_open(const PlaybackContext& ctx);
    void move_item(PlaybackContext& ctx, int dir);

    // Returns true if the active track must change or stop (out_res is populated).
    bool handle_action(PlaybackAction act, PlaybackContext& ctx, PlayResult& out_res, bool& queue_mutated);
};

void trigger_upcoming_prefetches(const AuthConfig& auth, const PlaybackContext& ctx,
                                 bool audio_only, double cur_sec, double total_sec);

void draw_queue_overlay(std::string& ui, int cols, int rows,
                        const PlaybackContext& ctx, const QueueUiState& qstate,
                        bool audio_only_mode);
