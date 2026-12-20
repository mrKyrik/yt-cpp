#pragma once

#include "app_state.hpp"
#include "process.hpp"
#include <atomic>
#include <mutex>
#include <string>
#include <vector>

struct DownloadPreset {
    std::string label;
    std::string desc;
    bool audio_only;
    std::string ytdlp_args;
};

const std::vector<DownloadPreset>& get_download_presets();

struct DownloadManager {
    enum class State { Queued, Running, Done, Failed };
    struct Job {
        int id = 0;
        std::string title;
        std::string url;
        std::string preset_label;
        std::string ytdlp_args;
        AuthConfig auth;
        State state = State::Queued;
        float percent = 0.0f;
        std::string status_text = "Queued";
    };

    std::mutex mtx;
    std::vector<Job> jobs;
    int next_id = 1;
    PipeProcess active_pp;
    std::atomic<bool> dirty{false};
    std::atomic<bool> stop{false};
    HANDLE worker = nullptr;

    void init();
    void shutdown();
    void enqueue(const AuthConfig& auth, const VideoItem& item, int preset_idx);
    std::vector<Job> snapshot();
    std::string status_badge();

    static bool run_one_attempt(DownloadManager* self, int job_id, const std::string& cmd, std::string& last_err);
    static DWORD WINAPI worker_proc(LPVOID param);
};

extern DownloadManager g_downloads;

struct DownloadUiState {
    bool open = false;
    int selected_preset = 0;
    VideoItem target;

    void open_for(const VideoItem& item, bool default_audio);
};

void draw_download_panel(std::string& ui, int cols, int rows, const DownloadUiState& dl);
