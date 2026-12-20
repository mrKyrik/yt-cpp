#pragma once

#include "platform.hpp"
#include <atomic>
#include <mutex>
#include <string>

// Global runtime state and configuration constants.
extern std::atomic<bool> g_running;
extern const std::string kSavedCookieFile;
extern const std::string kPersistentProfileDir;
extern std::mutex g_profile_mtx;

// Global audio volume state shared across the audio engine and HUD.
extern std::atomic<int> g_volume;
extern std::atomic<bool> g_muted;

// Video decode dimensions and audio RAM prebuffer size (~5s @ 44.1kHz stereo s16le).
constexpr int kVideoDecW = 240;
constexpr int kVideoDecH = 135;
constexpr size_t kVideoFrameBytes = static_cast<size_t>(kVideoDecW) * kVideoDecH * 3;
constexpr size_t kAudioPrebufBytes = 44100 * 4 * 5;

BOOL WINAPI console_handler(DWORD signal);

struct AuthConfig {
    std::string label;
    std::string ytdlp_flag;
    bool logged_in = false;
};

struct VideoItem {
    std::string id;
    std::string title;
    std::string channel;
    std::string duration;
    std::string thumbnail;
    bool is_playlist = false;
    bool is_user_playlist = false;

    std::string url() const;
    std::string radio_url() const;
    std::string preview_image_url() const;
    bool is_square_cover() const;
};

bool looks_like_playlist_id(const std::string& id, const std::string& ie_key);
