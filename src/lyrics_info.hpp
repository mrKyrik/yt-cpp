#pragma once

#include "app_state.hpp"
#include <atomic>
#include <string>
#include <unordered_map>
#include <vector>

struct TrackMetrics {
    std::string artist;
    std::string channel;
    std::string channel_url;
    std::string album;
    std::string track;
    std::string view_count;
    std::string like_count;
    std::string comment_count;
    std::string sub_count;
    std::string upload_date;
    std::string release_year;
    std::string extractor;
    std::string tags;
    std::string description;
    double duration_sec = 0.0;
    bool loaded = false;
    bool failed = false;
};

struct LyricLine {
    double time_sec = 0.0;
    std::string text;
};

struct LyricsData {
    std::vector<LyricLine> lines;
    bool loaded = false;
    bool synced = false;
    bool instrumental = false;
    bool not_found = false;
    std::string source; // "LRCLIB" or "YT Captions"
};

struct TrackInfoSnapshot {
    TrackMetrics metrics;
    LyricsData lyrics;
    bool meta_loading = true;
    bool lyrics_loading = true;
};

class TrackInfoManager {
    struct Entry {
        TrackMetrics metrics;
        LyricsData lyrics;
        bool meta_done = false;
        bool lyrics_done = false;
    };
    struct Job {
        std::string key;
        AuthConfig auth;
        VideoItem item;
    };

    std::mutex mtx;
    std::unordered_map<std::string, Entry> cache;
    std::vector<Job> pending;
    std::string active_key;
    std::atomic<bool> stop{false};
    HANDLE worker = nullptr;

    static DWORD WINAPI worker_proc(LPVOID param);
    static void fetch_entry_async(TrackInfoManager* self, const Job& job);

public:
    std::atomic<bool> dirty{false};

    void init();
    void shutdown();
    void request(const AuthConfig& auth, const VideoItem& item);
    TrackInfoSnapshot get_snapshot(const std::string& key);
};

extern TrackInfoManager g_track_info;

// Helpers exposed for testing and audio player redraw triggers.
std::string format_compact_count(const std::string& raw_digits);
std::string format_upload_date(const std::string& yyyymmdd);
std::vector<LyricLine> parse_lrc_text(const std::string& lrc);
std::vector<LyricLine> parse_vtt_srt_text(const std::string& text);
int get_active_lyric_index(const LyricsData& lyrics, double cur_sec, double total_sec, double offset_sec = 0.0);

// Minimal secondary metrics card (left) & Spotify-style synced lyrics panel (right).
void draw_metrics_panel(std::string& ui, int x, int y, int w, int h,
                        const VideoItem& item, const TrackMetrics& m, bool meta_loading);

void draw_lyrics_panel(std::string& ui, int x, int y, int w, int h,
                       const LyricsData& lyrics, bool lyrics_loading,
                       double cur_sec, double total_sec, double offset_sec = 0.0);
