#pragma once

#include "app_state.hpp"
#include "process.hpp"
#include <mutex>
#include <string>
#include <vector>

// Persistent Python yt-dlp worker communicating over JSON-line stdin/stdout pipes.
class PersistentYtDlpWorker {
    PipeProcess pp;
    std::mutex mtx;
    std::string read_buf;

    bool ensure_started();
    static std::string json_escape(const std::string& s);
    std::string send_and_recv(const std::string& json_line);

public:
    void shutdown();
    std::string fetch_raw(const std::string& auth_flag, const std::string& target, int limit);
    std::string resolve_raw(const std::string& auth_flag, const std::string& url, bool audio_only,
                            const std::string& client_json = "");
};

extern PersistentYtDlpWorker g_ytdlp;

std::vector<VideoItem> fetch_videos_single(const AuthConfig& auth, const std::string& target,
                                           int limit, std::string& err_msg);

std::vector<VideoItem> fetch_videos(const AuthConfig& auth, const std::string& target,
                                    const std::string& fallback_target, int limit,
                                    bool mark_user_playlists, std::string& err_msg);

// Fetches personalized YouTube Music recommendations interleaved with user playlists.
std::vector<VideoItem> fetch_music_mix_feed(const AuthConfig& auth, int seed_offset, std::string& err_msg);

bool resolve_stream(const AuthConfig& auth, const std::string& url, bool audio_only,
                    std::string& video_src, std::string& audio_src, std::string& err_msg);
