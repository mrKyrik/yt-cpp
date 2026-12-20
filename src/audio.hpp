#pragma once

#include "platform.hpp"
#include "process.hpp"
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

double parse_duration_seconds(const std::string& dur);

// Optional dynamically loaded libmpv backend.
struct DynamicLibMpv {
    HMODULE dll = nullptr;
    using CreateFn = void* (*)();
    using InitFn = int (*)(void*);
    using DestroyFn = void (*)(void*);
    using CmdFn = int (*)(void*, const char**);
    using SetPropStrFn = int (*)(void*, const char*, const char*);
    using SetPropValFn = int (*)(void*, const char*, int, void*);
    using GetPropValFn = int (*)(void*, const char*, int, void*);

    CreateFn create = nullptr;
    InitFn initialize = nullptr;
    DestroyFn destroy = nullptr;
    CmdFn command = nullptr;
    SetPropStrFn set_option_string = nullptr;
    SetPropValFn set_property = nullptr;
    GetPropValFn get_property = nullptr;

    bool load();
};

extern DynamicLibMpv g_mpv;

// Real-time audio player supporting dynamic libmpv and instant waveOut PCM fallback with fade-in/out.
struct PcmAudioPlayer {
    void* mpv_ctx = nullptr;
    PipeProcess pp;
    std::mutex pp_mtx;
    HANDLE thread = nullptr;
    std::atomic<bool> stop_flag{false};
    std::atomic<bool> fade_out_req{false};
    std::atomic<bool> finished{false};
    std::atomic<bool> paused{false};

    std::string live_audio_src;
    double live_seek_sec = 0.0;
    std::shared_ptr<std::vector<uint8_t>> init_prebuf;
    bool init_prebuf_complete = false;
    bool init_fade_in = true;

    bool using_mpv() const { return mpv_ctx != nullptr; }
    void set_paused(bool p) { paused = p; }
    bool is_paused() const { return paused.load(); }
    bool is_finished() const { return finished.load(); }

    void seek_fast(double target_sec);
    bool start(const std::string& audio_src, double seek_sec,
               std::shared_ptr<std::vector<uint8_t>> prebuf_pcm = nullptr,
               bool prebuf_complete = false, bool fade_in = true);
    void stop(bool smooth_fade = false);

    static DWORD WINAPI mpv_monitor_proc(LPVOID param);
    static DWORD WINAPI worker_proc(LPVOID param);
};
