#pragma once

#include "app_state.hpp"
#include <atomic>
#include <string>
#include <vector>

int read_key_timeout(int timeout_ms);
int read_key();
std::string prompt_text_line(const std::string& label);

bool show_login_screen(AuthConfig& out_auth, bool music_mode);

void draw_preview_panel(std::string& ui, const VideoItem& item, int start_row, int panel_col,
                        int panel_w, int panel_h, bool music_mode);

struct AsyncFeedState {
    AuthConfig auth;
    int kind = 0; // 0 = MusicMix, 1 = Standard, 2 = UserPlaylists
    std::string target;
    std::string fallback;
    int seed_offset = 0;
    int limit = 500;
    std::vector<VideoItem> result;
    std::string err;
    std::atomic<bool> done{false};
};

DWORD WINAPI async_feed_proc(LPVOID param);
