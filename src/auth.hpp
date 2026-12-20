#pragma once

#include "app_state.hpp"
#include <atomic>
#include <chrono>
#include <mutex>
#include <string>

bool is_cookie_file_stale(const std::string& path, int max_age_minutes);
bool refresh_cookies_headless(bool music_mode);

struct CookieRefresher {
    std::mutex mtx;
    std::atomic<bool> enabled{false};
    std::atomic<bool> stop{false};
    std::atomic<bool> music_mode{false};
    std::chrono::steady_clock::time_point last_refresh = std::chrono::steady_clock::now();
    HANDLE worker = nullptr;

    void start_or_enable(bool is_music, bool just_refreshed);
    void disable();
    void shutdown();
    static DWORD WINAPI worker_proc(LPVOID param);
};

extern CookieRefresher g_cookie_refresher;

bool run_popup_google_login(AuthConfig& out_auth, bool music_mode, std::string& status_note);
