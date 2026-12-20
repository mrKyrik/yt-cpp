#include "auth.hpp"
#include "json_cookies.hpp"
#include "net_cdp.hpp"

#include <cstdio>
#include <filesystem>
#include <thread>
#include <utility>
#include <vector>

CookieRefresher g_cookie_refresher;

bool is_cookie_file_stale(const std::string& path, int max_age_minutes) {
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) return true;
    auto ftime = std::filesystem::last_write_time(path, ec);
    if (ec) return true;
    auto age = std::chrono::duration_cast<std::chrono::minutes>(
                   std::filesystem::file_time_type::clock::now() - ftime).count();
    return age >= max_age_minutes;
}

bool refresh_cookies_headless(bool music_mode) {
    std::unique_lock<std::mutex> lk(g_profile_mtx, std::try_to_lock);
    if (!lk.owns_lock()) return false;

    std::filesystem::path profile_dir = std::filesystem::absolute(kPersistentProfileDir);
    if (!std::filesystem::exists(profile_dir)) return false;

    std::string browser_name;
    std::string browser_exe = find_chromium_browser(browser_name);
    if (browser_exe.empty()) return false;

    int port = pick_free_port();
    std::string target_url = music_mode ? "https://music.youtube.com/" : "https://www.youtube.com/";

    std::string cmd =
        "\"" + browser_exe + "\" "
        "--headless=new "
        "--disable-gpu "
        "--mute-audio "
        "--user-data-dir=\"" + profile_dir.string() + "\" "
        "--remote-debugging-port=" + std::to_string(port) + " "
        "--remote-allow-origins=* "
        "--no-first-run "
        "--no-default-browser-check "
        "--disable-features=msEdgeAccountConsistency "
        "\"" + target_url + "\"";

    STARTUPINFOA si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    std::vector<char> cmd_buf(cmd.begin(), cmd.end());
    cmd_buf.push_back('\0');

    if (!CreateProcessA(nullptr, cmd_buf.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        return false;
    }

    std::string ws_path;
    auto start_tp = std::chrono::steady_clock::now();
    while (g_running) {
        if (WaitForSingleObject(pi.hProcess, 0) == WAIT_OBJECT_0) break;
        std::string ver = http_get_localhost(port, "/json/version");
        std::string full_ws = extract_json_field_str(ver, "webSocketDebuggerUrl");
        size_t p = full_ws.find("/devtools/");
        if (p != std::string::npos) {
            ws_path = full_ws.substr(p);
            break;
        }
        auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(
                           std::chrono::steady_clock::now() - start_tp).count();
        if (elapsed >= 10) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
    }

    bool updated = false;
    if (!ws_path.empty() && g_running) {
        // Wait for Chromium to load the page and complete Google's RotateCookies request.
        for (int i = 0; i < 24 && g_running; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
        }
        std::string resp = cdp_ws_call(port, ws_path, "{\"id\":1,\"method\":\"Storage.getCookies\"}", 1);
        auto captured = parse_cdp_cookies(resp);
        if (has_youtube_auth(captured) && save_netscape_cookies(kSavedCookieFile, captured)) {
            updated = true;
        }
        cdp_ws_call(port, ws_path, "{\"id\":9,\"method\":\"Browser.close\"}", 9);
    }

    if (WaitForSingleObject(pi.hProcess, 1500) != WAIT_OBJECT_0) {
        TerminateProcess(pi.hProcess, 0);
    }
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return updated;
}

void CookieRefresher::start_or_enable(bool is_music, bool just_refreshed) {
    std::lock_guard<std::mutex> lk(mtx);
    music_mode = is_music;
    if (just_refreshed) last_refresh = std::chrono::steady_clock::now();
    enabled = true;
    if (!worker) {
        stop = false;
        worker = CreateThread(nullptr, 0, worker_proc, this, 0, nullptr);
    }
}

void CookieRefresher::disable() {
    enabled = false;
}

void CookieRefresher::shutdown() {
    stop = true;
    enabled = false;
    if (worker) {
        WaitForSingleObject(worker, 2500);
        CloseHandle(worker);
        worker = nullptr;
    }
}

DWORD WINAPI CookieRefresher::worker_proc(LPVOID param) {
    auto* self = static_cast<CookieRefresher*>(param);
    while (!self->stop && g_running) {
        bool due = false;
        if (self->enabled.load()) {
            std::lock_guard<std::mutex> lk(self->mtx);
            auto mins = std::chrono::duration_cast<std::chrono::minutes>(
                            std::chrono::steady_clock::now() - self->last_refresh).count();
            if (mins >= 18) due = true;
        }

        if (due && !self->stop && g_running) {
            bool ok = refresh_cookies_headless(self->music_mode.load());
            std::lock_guard<std::mutex> lk(self->mtx);
            // Retry in 18 minutes on success, or in 3 minutes on failure.
            self->last_refresh = ok
                ? std::chrono::steady_clock::now()
                : (std::chrono::steady_clock::now() - std::chrono::minutes(15));
        }

        for (int i = 0; i < 10 && !self->stop && g_running; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    }
    return 0;
}

bool run_popup_google_login(AuthConfig& out_auth, bool music_mode, std::string& status_note) {
    std::lock_guard<std::mutex> lk(g_profile_mtx);

    std::string browser_name;
    std::string browser_exe = find_chromium_browser(browser_name);
    if (browser_exe.empty()) {
        status_note = "Could not find Edge, Brave, or Chrome on this system.";
        return false;
    }

    int port = pick_free_port();
    std::filesystem::path profile_dir = std::filesystem::absolute(kPersistentProfileDir);
    std::error_code ec;
    std::filesystem::create_directories(profile_dir, ec);

    std::string target_home = music_mode ? "https%3A%2F%2Fmusic.youtube.com" : "https%3A%2F%2Fwww.youtube.com";
    std::string login_url = "https://accounts.google.com/ServiceLogin?service=youtube&continue=" + target_home;

    std::string cmd =
        "\"" + browser_exe + "\" "
        "--user-data-dir=\"" + profile_dir.string() + "\" "
        "--remote-debugging-port=" + std::to_string(port) + " "
        "--remote-allow-origins=* "
        "--app=\"" + login_url + "\" "
        "--window-size=520,700 "
        "--no-first-run "
        "--no-default-browser-check "
        "--disable-features=msEdgeAccountConsistency";

    STARTUPINFOA si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    std::vector<char> cmd_buf(cmd.begin(), cmd.end());
    cmd_buf.push_back('\0');

    if (!CreateProcessA(nullptr, cmd_buf.data(), nullptr, nullptr, FALSE,
                        0, nullptr, nullptr, &si, &pi)) {
        status_note = "Failed to launch the browser sign-in window.";
        return false;
    }

    auto draw_popup_ui = [&](const std::string& state_line, size_t cookie_count) {
        std::string s;
        s.append("\x1b[?2026h\x1b[2J\x1b[H\n");
        s.append("  \x1b[38;2;0;229;255m\x1b[1m╔══════════════════════════════════════════════════════════════╗\x1b[0m\n");
        s.append("  \x1b[38;2;0;229;255m\x1b[1m║  GOOGLE POP-UP SIGN-IN (" + browser_name + ")\x1b[0m\n");
        s.append("  \x1b[38;2;0;229;255m\x1b[1m╚══════════════════════════════════════════════════════════════╝\x1b[0m\n\n");
        s.append("  \x1b[38;2;235;240;250m1. Sign in with your Google account in the opened window.\x1b[0m\n");
        s.append("  \x1b[38;2;235;240;250m2. Once YouTube loads, cookies will be captured and the window closed.\x1b[0m\n\n");
        s.append("  \x1b[38;2;255;195;80mStatus: \x1b[38;2;255;255;255m" + state_line + "\x1b[0m\n");
        s.append("  \x1b[38;2;140;155;180mCaptured YouTube/Google cookies: " + std::to_string(cookie_count) + "\x1b[0m\n\n");
        s.append("  \x1b[38;2;120;135;160m[Enter] Save cookies now   [ESC] Cancel\x1b[0m\x1b[?2026l");
        std::fwrite(s.data(), 1, s.size(), stdout);
        std::fflush(stdout);
    };

    std::string ws_path;
    bool cdp_connected = false;
    bool success = false;
    std::vector<Cookie> captured;
    auto start_tp = std::chrono::steady_clock::now();

    draw_popup_ui("Launching pop-up window...", 0);

    while (g_running) {
        bool manual_finish = false;
        bool canceled = false;
        while (_kbhit()) {
            int ch = _getch();
            if (ch == 0 || ch == 224) (void)_getch();
            else if (ch == 27 || ch == 'q' || ch == 'Q') canceled = true;
            else if (ch == 13) manual_finish = true;
        }
        if (canceled) {
            status_note = "Sign-in canceled.";
            break;
        }

        if (WaitForSingleObject(pi.hProcess, 0) == WAIT_OBJECT_0) {
            status_note = "Pop-up window was closed before sign-in completed.";
            break;
        }

        if (ws_path.empty()) {
            std::string ver = http_get_localhost(port, "/json/version");
            std::string full_ws = extract_json_field_str(ver, "webSocketDebuggerUrl");
            size_t p = full_ws.find("/devtools/");
            if (p != std::string::npos) {
                ws_path = full_ws.substr(p);
                cdp_connected = true;
                draw_popup_ui("Waiting for Google sign-in...", 0);
            } else {
                auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(
                    std::chrono::steady_clock::now() - start_tp).count();
                if (elapsed > 15) {
                    status_note = "Could not connect to browser remote debugging port.";
                    break;
                }
            }
        } else {
            std::string pages = http_get_localhost(port, "/json/list");
            if (pages.empty() && cdp_connected) {
                status_note = "Pop-up browser connection closed.";
                break;
            }

            std::string resp = cdp_ws_call(port, ws_path, "{\"id\":1,\"method\":\"Storage.getCookies\"}", 1);
            captured = parse_cdp_cookies(resp);

            bool on_youtube =
                (pages.find("https://www.youtube.com") != std::string::npos ||
                 pages.find("https://music.youtube.com") != std::string::npos) &&
                pages.find("accounts.google.com") == std::string::npos;

            bool authed = has_youtube_auth(captured);

            if (authed && on_youtube) {
                draw_popup_ui("Sign-in detected! Finalizing cookies...", captured.size());
                std::this_thread::sleep_for(std::chrono::milliseconds(1500));
                resp = cdp_ws_call(port, ws_path, "{\"id\":2,\"method\":\"Storage.getCookies\"}", 2);
                auto final_cookies = parse_cdp_cookies(resp);
                if (!final_cookies.empty()) captured = std::move(final_cookies);
                success = true;
                break;
            } else if (manual_finish) {
                if (!captured.empty()) {
                    success = true;
                    break;
                }
                draw_popup_ui("No YouTube cookies found yet — please sign in first...", 0);
            } else if (authed) {
                draw_popup_ui("Authenticated — waiting for redirect to YouTube...", captured.size());
            } else {
                draw_popup_ui("Waiting for Google sign-in...", captured.size());
            }
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(500));
    }

    if (!ws_path.empty()) {
        cdp_ws_call(port, ws_path, "{\"id\":9,\"method\":\"Browser.close\"}", 9);
    }
    if (WaitForSingleObject(pi.hProcess, 1500) != WAIT_OBJECT_0) {
        TerminateProcess(pi.hProcess, 0);
    }
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);

    if (success && save_netscape_cookies(kSavedCookieFile, captured)) {
        out_auth = {
            "Google Account (" + std::to_string(captured.size()) + " cookies)",
            "--cookies \"" + kSavedCookieFile + "\"",
            true
        };
        return true;
    }

    if (status_note.empty()) status_note = "Failed to save cookies.";
    return false;
}
