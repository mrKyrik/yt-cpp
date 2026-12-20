#pragma once

#include "app_state.hpp"
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// Background stream prefetcher (+1 track, and +2 in the last 30s) with 5s PCM & first-frame RAM buffers.
struct PrefetchManager {
    struct Entry {
        std::string video_src;
        std::string audio_src;
        std::shared_ptr<std::vector<uint8_t>> pcm_prebuf;
        bool pcm_complete = false;
        std::shared_ptr<std::vector<uint8_t>> first_frame_rgb;
        std::chrono::steady_clock::time_point fetched_at{};
    };
    struct Job {
        std::string key;
        std::string url;
        AuthConfig auth;
        bool audio_only = false;
    };

    CRITICAL_SECTION cs{};
    std::unordered_map<std::string, Entry> cache;
    std::vector<std::string> prebuf_lru; // Memory cap: keep 5s PCM buffers for at most 3 tracks.
    std::vector<Job> pending;
    std::unordered_set<std::string> queued_keys;
    std::string active_key;
    std::atomic<bool> stop{false};
    HANDLE worker = nullptr;

    void init();
    void shutdown();

    static std::string make_key(const std::string& id, bool audio_only);
    bool is_fresh(const Entry& e) const;
    bool is_ready(const std::string& id, bool audio_only);
    bool is_prebuffered(const std::string& id, bool audio_only);
    bool try_get_full(const std::string& id, bool audio_only,
                      std::string& video_src, std::string& audio_src,
                      std::shared_ptr<std::vector<uint8_t>>& out_pcm,
                      bool& out_pcm_complete,
                      std::shared_ptr<std::vector<uint8_t>>& out_first_frame);
    bool try_get(const std::string& id, bool audio_only, std::string& video_src, std::string& audio_src);
    bool is_inflight(const std::string& id, bool audio_only);
    void store(const std::string& id, bool audio_only, const std::string& video_src, const std::string& audio_src);
    void prefetch(const AuthConfig& auth, const VideoItem& item, bool audio_only);
    void clear_pending();

    static bool prebuffer_audio_5s(const std::string& audio_src, std::atomic<bool>& stop_flag,
                                   std::shared_ptr<std::vector<uint8_t>>& out_pcm, bool& out_complete);
    static bool prebuffer_first_video_frame(const std::string& video_src, std::atomic<bool>& stop_flag,
                                            std::shared_ptr<std::vector<uint8_t>>& out_frame);
    static DWORD WINAPI worker_proc(LPVOID param);
};

extern PrefetchManager g_prefetch;
