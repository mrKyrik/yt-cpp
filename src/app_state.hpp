#pragma once

#include "platform.hpp"
#include <atomic>
#include <mutex>
#include <string>
#include <vector>

#ifndef YT_CPP_VERSION
#define YT_CPP_VERSION "0.3.0"
#endif

#ifndef YT_CPP_REPO
#define YT_CPP_REPO "mrKyrik/yt-cpp"
#endif

// Build metadata and global runtime state.
extern const std::string kVersion;
extern const std::string kGitHubRepo;
extern std::atomic<bool> g_running;
extern std::string kSavedCookieFile;
extern std::string kPersistentProfileDir;
extern std::string g_downloads_dir;
extern std::vector<std::string> g_extra_ytdlp_args;
extern std::mutex g_profile_mtx;

// Global audio volume state shared across the audio engine and HUD.
extern std::atomic<int> g_volume;
extern std::atomic<bool> g_muted;

// Video decode dimensions and audio RAM prebuffer size (~5s @ 44.1kHz stereo s16le).
constexpr int kVideoDecW = 240;
constexpr int kVideoDecH = 135;
constexpr size_t kVideoFrameBytes = static_cast<size_t>(kVideoDecW) * kVideoDecH * 3;
constexpr size_t kAudioPrebufBytes = 44100 * 4 * 5;

void init_app_paths();
std::string get_app_data_dir();
std::string join_extra_ytdlp_args();
std::string quote_cmd_arg(const std::string& arg);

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
    std::string raw_url;       // Preserved verbatim for non-YouTube or direct media URLs.
    bool is_playlist = false;
    bool is_user_playlist = false;
    bool is_external = false;  // True for non-YouTube URLs handled generically via yt-dlp/ffmpeg.
    bool is_direct_media = false; // True for direct .mp4/.m3u8/.webm/.mp3 media links.

    std::string url() const;
    std::string radio_url() const;
    std::string preview_image_url() const;
    bool is_square_cover() const;
};

bool looks_like_playlist_id(const std::string& id, const std::string& ie_key);
bool is_youtube_url(const std::string& url);
bool is_direct_media_url(const std::string& url);
