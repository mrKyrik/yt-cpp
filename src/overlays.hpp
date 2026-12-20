#pragma once

#include "app_state.hpp"
#include "lyrics_info.hpp"
#include <atomic>
#include <chrono>
#include <memory>
#include <string>
#include <vector>

enum class InfoOverlayCmd {
    None,
    Closed,
    OpenChannel,
    OpenAlbum,
    StartRadio,
    Download,
    OpenInBrowser
};

struct InfoOverlayState {
    bool open = false;
    bool focus_actions = false; // false = scroll description, true = navigate actions
    int action_idx = 0;
    int desc_scroll = 0;
    VideoItem target;

    void open_for(const VideoItem& item, const AuthConfig& auth);
    void close() { open = false; }
    InfoOverlayCmd handle_key(int key, const TrackMetrics& m, std::string& out_nav_target, std::string& out_nav_label);
};

void draw_info_overlay(std::string& ui, int cols, int rows,
                       const InfoOverlayState& state,
                       const TrackMetrics& m, bool meta_loading);

// Compact pop-up to add any URL/ID or search result to the active queue during playback.
struct AddQueueSearchJob {
    AuthConfig auth;
    std::string query;
    bool is_url = false;
    std::vector<VideoItem> results;
    std::string err;
    std::atomic<bool> done{false};
};

struct AddToQueueUiState {
    bool open = false;
    bool typing = true;         // true = editing query, false = browsing results
    std::string input;
    int sel = 0;
    bool loading = false;
    std::string status;
    std::vector<VideoItem> results;
    std::shared_ptr<AddQueueSearchJob> active_job;

    void open_popup();
    void close();
    void start_search(const AuthConfig& auth, bool music_mode);
    bool poll_job(); // returns true if UI needs redraw
    // Returns 0 = none, 1 = Play Next (after current), 2 = Append to end.
    int handle_key(int key, const AuthConfig& auth, bool music_mode, VideoItem& out_item, bool& out_redraw);
};

void draw_add_to_queue_overlay(std::string& ui, int cols, int rows, const AddToQueueUiState& st);

// Background seamless radio loader that replaces upcoming queue tracks without stopping audio.
struct LiveRadioJob {
    AuthConfig auth;
    VideoItem seed;
    std::vector<VideoItem> tracks;
    std::string err;
    std::atomic<bool> done{false};
};

struct ToastBanner {
    std::string text;
    std::chrono::steady_clock::time_point until{};
    void show(const std::string& msg, int ms = 2600);
    bool active(std::chrono::steady_clock::time_point now) const;
};

void draw_toast(std::string& ui, int cols, const ToastBanner& toast, std::chrono::steady_clock::time_point now);
void open_url_in_browser(const std::string& url);
