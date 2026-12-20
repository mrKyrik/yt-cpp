#include "app_state.hpp"
#include "auth.hpp"
#include "cli.hpp"
#include "cli_updater.hpp"
#include "downloader.hpp"
#include "input_hud.hpp"
#include "lyrics_info.hpp"
#include "overlays.hpp"
#include "player.hpp"
#include "prefetch.hpp"
#include "process.hpp"
#include "queue.hpp"
#include "tui.hpp"
#include "utils.hpp"
#include "winhttp_wic.hpp"
#include "ytdlp_worker.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

bool resolve_cli_auth(const CliOptions& opts, AuthConfig& out_auth, bool fallback_guest, std::string& out_err) {
    out_err.clear();
    if (!opts.cookies_file.empty()) {
        std::error_code ec;
        if (!std::filesystem::exists(std::filesystem::path(utf8_to_wide(opts.cookies_file)), ec) || ec) {
            out_err = "Cookie file not found: " + opts.cookies_file;
            return false;
        }
        out_auth = {"cookies.txt", "--cookies \"" + sanitize_arg(opts.cookies_file) + "\"", true};
        return true;
    }
    if (!opts.cookies_browser.empty()) {
        out_auth = {"Browser (" + opts.cookies_browser + ")",
                    "--cookies-from-browser \"" + sanitize_arg(opts.cookies_browser) + "\"", true};
        return true;
    }
    if (opts.guest_mode) {
        out_auth = {"Guest Mode", "", false};
        return true;
    }
    std::error_code ec;
    if (fallback_guest) {
        std::filesystem::path cookie_p(utf8_to_wide(kSavedCookieFile));
        if (std::filesystem::exists(cookie_p, ec) && !ec &&
            std::filesystem::file_size(cookie_p, ec) > 200 && !ec) {
            out_auth = {"Saved Session", "--cookies \"" + sanitize_arg(kSavedCookieFile) + "\"", true};
        } else {
            out_auth = {"Guest Mode", "", false};
        }
        return true;
    }
    return false;
}

int run_ytdlp_passthrough(const AuthConfig& auth, const std::string& url, const char* mode_flag) {
    std::string extra = join_extra_ytdlp_args();
    std::string cmd = "python -m yt_dlp " + std::string(mode_flag) + " --no-playlist " +
                      auth.ytdlp_flag + (extra.empty() ? "" : (" " + extra)) +
                      " \"" + sanitize_arg(url) + "\"";
    PipeProcess pp = start_pipe_process(cmd, true, false, 65536);
    if (!pp.ok) {
        std::puts("Error: Could not launch python -m yt_dlp.");
        return 1;
    }
    char buf[4096];
    DWORD r = 0;
    while (g_running && ReadFile(pp.hRead, buf, sizeof(buf), &r, nullptr) && r > 0) {
        std::fwrite(buf, 1, r, stdout);
    }
    std::fflush(stdout);
    DWORD code = 1;
    if (g_running) {
        WaitForSingleObject(pp.pi.hProcess, 10000);
        GetExitCodeProcess(pp.pi.hProcess, &code);
    }
    kill_pipe_process(pp);
    return (code == 0) ? 0 : 1;
}

struct AsyncMetaState {
    AuthConfig auth;
    std::string url;
    VideoItem item;
    std::string err;
    std::atomic<bool> done{false};
    std::atomic<bool> ok{false};
};

DWORD WINAPI async_meta_proc(LPVOID param) {
    auto* sp = static_cast<std::shared_ptr<AsyncMetaState>*>(param);
    auto st = *sp;
    delete sp;
    st->ok = fetch_video_metadata(st->auth, st->url, st->item, st->err);
    st->done = true;
    return 0;
}

bool fetch_meta_with_loader(const AuthConfig& auth, const std::string& url, bool music_mode,
                            VideoItem& out_item, std::string& out_err) {
    auto st = std::make_shared<AsyncMetaState>();
    st->auth = auth;
    st->url = url;
    auto* heap_ptr = new std::shared_ptr<AsyncMetaState>(st);
    HANDLE th = CreateThread(nullptr, 0, async_meta_proc, heap_ptr, 0, nullptr);
    auto start_tp = std::chrono::steady_clock::now();

    if (!th) {
        delete heap_ptr;
        return fetch_video_metadata(auth, url, out_item, out_err);
    }
    while (g_running && !st->done.load()) {
        draw_animated_loader("FETCHING METADATA", url,
                             "Account: " + auth.label,
                             "Extracting info via yt-dlp...",
                             music_mode, start_tp);
        if (_kbhit()) {
            int ch = _getch();
            if (ch == 27 || ch == 'q' || ch == 'Q') {
                CloseHandle(th);
                out_err = "Canceled.";
                return false;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(65));
    }
    CloseHandle(th);
    if (!st->ok.load()) {
        out_err = st->err;
        return false;
    }
    out_item = std::move(st->item);
    return true;
}

void run_standalone_download_panel(const AuthConfig& auth, const VideoItem& item,
                                   bool music_mode, int initial_preset) {
    DownloadUiState dl_ui;
    dl_ui.open_for(item, music_mode, initial_preset);
    bool need_redraw = true;
    TermSize last_ts = get_term_size();

    while (g_running && dl_ui.open) {
        TermSize ts = get_term_size();
        if (ts.cols != last_ts.cols || ts.rows != last_ts.rows) {
            last_ts = ts;
            need_redraw = true;
        }
        if (g_downloads.dirty.exchange(false)) need_redraw = true;

        if (need_redraw) {
            need_redraw = false;
            std::string ui;
            ui.reserve(16384);
            ui.append("\x1b[?2026h\x1b[2J\x1b[H");
            draw_download_panel(ui, ts.cols, ts.rows, dl_ui);
            ui.append("\x1b[?2026l");
            std::fwrite(ui.data(), 1, ui.size(), stdout);
            std::fflush(stdout);
        }

        int key = read_key_timeout(60);
        if (key == -1) continue;
        const int n = static_cast<int>(get_download_presets().size());
        if (key == 27 || key == 'q' || key == 'Q' || key == 'd' || key == 'D') {
            dl_ui.open = false;
        } else if (key == 1001 || key == 'w' || key == 'W') {
            dl_ui.selected_preset = (dl_ui.selected_preset - 1 + n) % n;
            need_redraw = true;
        } else if (key == 1002 || key == 's' || key == 'S') {
            dl_ui.selected_preset = (dl_ui.selected_preset + 1) % n;
            need_redraw = true;
        } else if (key == 13) {
            g_downloads.enqueue(auth, dl_ui.target, dl_ui.selected_preset);
            need_redraw = true;
        }
    }
}

} // namespace

int main(int argc, char* argv[]) {
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
    SetEnvironmentVariableA("PYTHONUTF8", "1");
    SetEnvironmentVariableA("PYTHONIOENCODING", "utf-8");

    cleanup_old_binary();
    init_app_paths();

    CliOptions cli = parse_cli_args(argc, argv);
    if (!cli.error.empty()) {
        std::fprintf(stderr, "Error: %s\n", cli.error.c_str());
        return 1;
    }

    if (!cli.output_dir.empty()) g_downloads_dir = cli.output_dir;
    g_extra_ytdlp_args = cli.extra_ytdlp_args;

    if (cli.mode == CliMode::Help) {
        print_cli_help();
        return 0;
    }
    if (cli.mode == CliMode::Version) {
        return run_version_info();
    }
    if (cli.mode == CliMode::Update) {
        return run_self_update();
    }
    if (cli.mode == CliMode::CheckDeps) {
        return run_check_deps();
    }

    SetConsoleCtrlHandler(console_handler, TRUE);

    // Non-TUI direct CLI modes (print/download straight to standard terminal).
    if (cli.mode == CliMode::ListFormats || cli.mode == CliMode::DumpJson || cli.mode == CliMode::DownloadNow) {
        TargetInfo tinfo = classify_input_target(cli.target);
        if (!tinfo.valid) {
            std::fprintf(stderr, "Error: Invalid URL or video ID: %s\n", cli.target.c_str());
            return 1;
        }
        AuthConfig auth;
        std::string auth_err;
        if (!resolve_cli_auth(cli, auth, true, auth_err)) {
            std::fprintf(stderr, "Error: %s\n", auth_err.c_str());
            return 1;
        }
        if (cli.mode == CliMode::ListFormats) {
            return run_ytdlp_passthrough(auth, tinfo.url, "-F");
        }
        if (cli.mode == CliMode::DumpJson) {
            return run_ytdlp_passthrough(auth, tinfo.url, "-j");
        }
        return run_cli_download(auth, tinfo.url, cli.format_spec, cli.audio_only || cli.music_mode);
    }

    bool music_mode = cli.music_mode;

    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);

    HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD mode = 0;
    GetConsoleMode(hOut, &mode);
    SetConsoleMode(hOut, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
    std::setvbuf(stdout, nullptr, _IOFBF, 256 * 1024);

    g_http.init();
    g_thumbs.init();
    g_track_info.init();
    g_prefetch.init();
    g_downloads.init();

    std::fputs("\x1b[?1049h\x1b[?25l", stdout);
    std::fflush(stdout);

    auto cleanup_all = [&]() {
        g_downloads.shutdown();
        g_cookie_refresher.shutdown();
        g_prefetch.shutdown();
        g_track_info.shutdown();
        g_thumbs.shutdown();
        g_ytdlp.shutdown();
        g_http.shutdown();
        std::fputs("\x1b[0m\x1b[?25h\x1b[?1049l", stdout);
        std::fflush(stdout);
        WSACleanup();
    };

    // Direct TUI playback / download modes (-u/--url, positional URL, -d/--download).
    if (cli.mode == CliMode::PlayUrl || cli.mode == CliMode::DownloadPanel) {
        TargetInfo tinfo = classify_input_target(cli.target);
        AuthConfig auth;
        std::string auth_err;
        if (!tinfo.valid || !resolve_cli_auth(cli, auth, true, auth_err)) {
            cleanup_all();
            std::fprintf(stderr, "Error: %s\n", !tinfo.valid ? ("Invalid URL or video ID: " + cli.target).c_str() : auth_err.c_str());
            return 1;
        }

        VideoItem item;
        std::string meta_err;
        if (!fetch_meta_with_loader(auth, tinfo.url, music_mode, item, meta_err)) {
            cleanup_all();
            std::fprintf(stderr, "Error: %s\n", meta_err.empty() ? "Could not load video metadata." : meta_err.c_str());
            return 1;
        }

        if (cli.mode == CliMode::DownloadPanel) {
            int init_preset = find_download_preset_by_name(cli.format_spec);
            run_standalone_download_panel(auth, item, music_mode || cli.audio_only, init_preset);
            cleanup_all();
            return 0;
        }

        std::vector<VideoItem> single_queue{item};
        int q_idx = 0;
        bool audio_only = cli.audio_only || music_mode;
        PlaybackContext ctx{single_queue, q_idx, -1, false, 0.0, false, "", ""};

        std::string jump_target;
        std::string jump_label;
        while (g_running) {
            PlayResult res = audio_only ? play_audio_cover(auth, ctx) : play_video(auth, ctx, 30);
            if (res == PlayResult::ToggleMode) {
                audio_only = !audio_only;
                continue;
            }
            if ((res == PlayResult::OpenChannel || res == PlayResult::OpenAlbum) && !ctx.nav_target.empty()) {
                jump_target = ctx.nav_target;
                jump_label = ctx.nav_label;
            }
            break;
        }
        if (jump_target.empty()) {
            cleanup_all();
            return 0;
        }
        // Transition cleanly into the interactive browser for the chosen Channel / Album.
        std::vector<VideoItem> nav_videos;
        std::string nav_err;
        int nav_sel = 0;
        int nav_scroll = 0;
        bool nav_reload = true;
        bool nav_redraw = true;
        DownloadUiState nav_dl;
        InfoOverlayState nav_info;
        while (g_running) {
            if (nav_reload) {
                auto st = std::make_shared<AsyncFeedState>();
                st->auth = auth; st->kind = 1; st->target = jump_target; st->limit = 500;
                auto* hp = new std::shared_ptr<AsyncFeedState>(st);
                HANDLE th = CreateThread(nullptr, 0, async_feed_proc, hp, 0, nullptr);
                auto ltp = std::chrono::steady_clock::now();
                if (th) {
                    while (g_running && !st->done.load()) {
                        draw_animated_loader("LOADING FEED", jump_label, "Account: " + auth.label, "Fetching items via yt-dlp...", music_mode, ltp);
                        std::this_thread::sleep_for(std::chrono::milliseconds(65));
                    }
                    CloseHandle(th);
                    nav_videos = std::move(st->result);
                    nav_err = st->err;
                } else {
                    delete hp;
                    nav_videos = fetch_videos(auth, jump_target, "", 500, false, nav_err);
                }
                nav_sel = 0; nav_scroll = 0; nav_reload = false; nav_redraw = true;
            }
            if (g_thumbs.dirty.exchange(false) || g_downloads.dirty.exchange(false) || g_track_info.dirty.exchange(false)) nav_redraw = true;
            if (nav_redraw) {
                nav_redraw = false;
                TermSize ts = get_term_size();
                int list_rows = std::max(5, ts.rows - 6);
                if (nav_sel < nav_scroll) nav_scroll = nav_sel;
                if (nav_sel >= nav_scroll + list_rows) nav_scroll = nav_sel - list_rows + 1;
                std::string ui;
                ui.reserve(32768);
                ui.append("\x1b[?2026h\x1b[2J\x1b[H");
                ui.append("\x1b[48;2;16;20;30m\x1b[38;2;0;229;255m\x1b[1m  " + utf8_truncate(jump_label, ts.cols - 12) + " (" + std::to_string(nav_videos.size()) + ")\x1b[K\x1b[0m\n\n");
                int end_i = std::min<int>(static_cast<int>(nav_videos.size()), nav_scroll + list_rows);
                for (int i = nav_scroll; i < end_i; ++i) {
                    const auto& v = nav_videos[i];
                    if (i == nav_sel) ui.append("  \x1b[48;2;28;38;58m\x1b[38;2;0;229;255m\x1b[1m▌ " + utf8_truncate(v.title, std::max(14, ts.cols - 18)) + " [" + v.duration + "]\x1b[K\x1b[0m\n");
                    else ui.append("    \x1b[38;2;210;218;230m" + utf8_truncate(v.title, std::max(14, ts.cols - 18)) + " \x1b[38;2;120;132;154m[" + v.duration + "]\x1b[0m\n");
                }
                if (nav_dl.open) draw_download_panel(ui, ts.cols, ts.rows - 2, nav_dl);
                if (nav_info.open) {
                    auto snap = g_track_info.get_snapshot(nav_info.target.url());
                    draw_info_overlay(ui, ts.cols, ts.rows - 2, nav_info, snap.metrics, snap.meta_loading);
                }
                ui.append("\x1b[" + std::to_string(ts.rows - 1) + ";1H\x1b[38;2;135;148;172m  [↑/↓] Select [Enter] Play [A] Audio [I] Info [D] Download [Q] Quit\x1b[K\x1b[0m\x1b[?2026l");
                std::fwrite(ui.data(), 1, ui.size(), stdout);
                std::fflush(stdout);
            }
            int k = read_key_timeout(45);
            if (k == -1) continue;
            if (nav_info.open) {
                auto snap = g_track_info.get_snapshot(nav_info.target.url());
                std::string nt, nl;
                InfoOverlayCmd c = nav_info.handle_key(k, snap.metrics, nt, nl);
                if (c == InfoOverlayCmd::OpenChannel || c == InfoOverlayCmd::OpenAlbum) { jump_target = nt; jump_label = nl; nav_reload = true; }
                else if (c == InfoOverlayCmd::Download) nav_dl.open_for(nav_info.target, audio_only);
                nav_redraw = true; continue;
            }
            if (nav_dl.open) {
                int n = static_cast<int>(get_download_presets().size());
                if (k == 27 || k == 'd' || k == 'D' || k == 'q' || k == 'Q') nav_dl.open = false;
                else if (k == 1001 || k == 'w' || k == 'W') nav_dl.selected_preset = (nav_dl.selected_preset - 1 + n) % n;
                else if (k == 1002 || k == 's' || k == 'S') nav_dl.selected_preset = (nav_dl.selected_preset + 1) % n;
                else if (k == 13) g_downloads.enqueue(auth, nav_dl.target, nav_dl.selected_preset);
                nav_redraw = true; continue;
            }
            if (k == 'q' || k == 'Q' || k == 27) break;
            if ((k == 1001 || k == 'w' || k == 'W') && !nav_videos.empty()) { nav_sel = (nav_sel - 1 + static_cast<int>(nav_videos.size())) % static_cast<int>(nav_videos.size()); nav_redraw = true; }
            else if ((k == 1002 || k == 's' || k == 'S') && !nav_videos.empty()) { nav_sel = (nav_sel + 1) % static_cast<int>(nav_videos.size()); nav_redraw = true; }
            else if ((k == 'i' || k == 'I') && !nav_videos.empty() && !nav_videos[nav_sel].is_playlist) { nav_info.open_for(nav_videos[nav_sel], auth); nav_redraw = true; }
            else if ((k == 'd' || k == 'D') && !nav_videos.empty() && !nav_videos[nav_sel].is_playlist) { nav_dl.open_for(nav_videos[nav_sel], audio_only); nav_redraw = true; }
            else if ((k == 13 || k == 'a' || k == 'A') && !nav_videos.empty()) {
                if (nav_videos[nav_sel].is_playlist) { jump_target = nav_videos[nav_sel].url(); jump_label = nav_videos[nav_sel].title; nav_reload = true; }
                else {
                    std::vector<VideoItem> pq; int qi = 0;
                    for (int i = 0; i < static_cast<int>(nav_videos.size()); ++i) { if (nav_videos[i].is_playlist) continue; if (i == nav_sel) qi = static_cast<int>(pq.size()); pq.push_back(nav_videos[i]); }
                    PlaybackContext pctx{pq, qi, -1, false, 0.0, false, "", ""};
                    bool ao = (k == 'a' || k == 'A') ? true : audio_only;
                    while (g_running && qi >= 0 && qi < static_cast<int>(pq.size())) {
                        PlayResult pr = ao ? play_audio_cover(auth, pctx) : play_video(auth, pctx, 30);
                        if (pr == PlayResult::ToggleMode) { ao = !ao; continue; }
                        if (pr == PlayResult::JumpTo && pctx.jump_to_idx >= 0 && pctx.jump_to_idx < static_cast<int>(pq.size())) { qi = pctx.jump_to_idx; pctx.jump_to_idx = -1; continue; }
                        if (pr == PlayResult::Next || pr == PlayResult::Finished) { qi++; continue; }
                        if (pr == PlayResult::Prev) { qi = std::max(0, qi - 1); continue; }
                        if ((pr == PlayResult::OpenChannel || pr == PlayResult::OpenAlbum) && !pctx.nav_target.empty()) { jump_target = pctx.nav_target; jump_label = pctx.nav_label; nav_reload = true; }
                        break;
                    }
                    nav_redraw = true;
                }
            }
        }
        cleanup_all();
        return 0;
    }

    AuthConfig auth;
    std::string pre_auth_err;
    bool has_pre_auth = resolve_cli_auth(cli, auth, (cli.mode == CliMode::Search || cli.mode == CliMode::Radio), pre_auth_err);
    if (!pre_auth_err.empty()) {
        cleanup_all();
        std::fprintf(stderr, "Error: %s\n", pre_auth_err.c_str());
        return 1;
    }

    bool app_running = true;
    bool consumed_cli_feed = false;

    while (g_running && app_running) {
        if (has_pre_auth) {
            has_pre_auth = false;
        } else if (!show_login_screen(auth, music_mode)) {
            break;
        }

        enum class FeedKind { MusicMix, Standard, UserPlaylists };

        FeedKind current_kind = music_mode ? FeedKind::MusicMix : FeedKind::Standard;
        std::string current_target;
        std::string fallback_target;
        std::string current_feed_name;
        int active_tab = 1;
        int mix_seed_offset = 0;

        bool has_prev_feed = false;
        FeedKind prev_kind = current_kind;
        std::string prev_target;
        std::string prev_fallback;
        std::string prev_feed_name;
        int prev_tab = 1;

        auto load_default_tab = [&]() {
            has_prev_feed = false;
            if (music_mode) {
                if (auth.logged_in) {
                    active_tab = 1;
                    current_kind = FeedKind::MusicMix;
                    current_target.clear();
                    fallback_target.clear();
                    current_feed_name = "Music Mix + Playlists";
                } else {
                    active_tab = 5;
                    current_kind = FeedKind::Standard;
                    current_target = "ytsearch25:official music audio";
                    fallback_target.clear();
                    current_feed_name = "Explore Music";
                }
            } else {
                if (auth.logged_in) {
                    active_tab = 1;
                    current_kind = FeedKind::Standard;
                    current_target = ":ytrec";
                    fallback_target.clear();
                    current_feed_name = "Recommended (:ytrec)";
                } else {
                    active_tab = 5;
                    current_kind = FeedKind::Standard;
                    current_target = "ytsearch20:synthwave neon music video";
                    fallback_target.clear();
                    current_feed_name = "Explore (Search)";
                }
            }
        };

        if (!consumed_cli_feed && cli.mode == CliMode::Search) {
            consumed_cli_feed = true;
            active_tab = 5;
            current_kind = FeedKind::Standard;
            current_target = music_mode ? ("ytsearch25:" + cli.search_query + " audio") : ("ytsearch20:" + cli.search_query);
            fallback_target = "ytsearch20:" + cli.search_query;
            current_feed_name = "Search: " + cli.search_query;
        } else if (!consumed_cli_feed && cli.mode == CliMode::Radio) {
            consumed_cli_feed = true;
            TargetInfo ti = classify_input_target(cli.target);
            active_tab = 4;
            current_kind = FeedKind::Standard;
            if (ti.is_youtube && !ti.id.empty()) {
                current_target = "https://music.youtube.com/watch?v=" + ti.id + "&list=RDAMVM" + ti.id;
                fallback_target = "https://www.youtube.com/watch?v=" + ti.id + "&list=RD" + ti.id;
            } else {
                current_target = ti.valid ? ti.url : cli.target;
                fallback_target.clear();
            }
            current_feed_name = "Radio: " + utf8_truncate(ti.id.empty() ? cli.target : ti.id, 28);
        } else {
            load_default_tab();
        }

        std::vector<VideoItem> videos;
        std::string status_msg;
        int selected = 0;
        int scroll_top = 0;
        bool need_reload = true;
        bool need_redraw = true;
        bool back_to_login = false;
        DownloadUiState main_dl_ui;
        InfoOverlayState main_info_ui;
        TermSize last_ts = get_term_size();

        auto launch_radio_from = [&](const VideoItem& seed) {
            if (seed.is_playlist || seed.id.empty()) return;
            has_prev_feed = true;
            prev_kind = current_kind;
            prev_target = current_target;
            prev_fallback = fallback_target;
            prev_feed_name = current_feed_name;
            prev_tab = active_tab;

            active_tab = 4;
            current_kind = FeedKind::Standard;
            current_target = seed.radio_url();
            fallback_target = "https://www.youtube.com/watch?v=" + seed.id + "&list=RD" + seed.id;
            current_feed_name = "Radio: " + utf8_truncate(seed.title, 28);
            need_reload = true;
            need_redraw = true;
        };

        auto run_playback_session = [&](int start_idx, bool audio_only_mode) {
            std::vector<VideoItem> play_queue;
            int q_idx = 0;
            for (int i = 0; i < static_cast<int>(videos.size()); ++i) {
                if (videos[i].is_playlist) continue;
                if (i == start_idx) q_idx = static_cast<int>(play_queue.size());
                play_queue.push_back(videos[i]);
            }
            if (play_queue.empty()) return;

            g_prefetch.clear_pending();
            PlaybackContext ctx{play_queue, q_idx, -1, false, 0.0, false, "", ""};

            while (g_running && !play_queue.empty() &&
                   q_idx >= 0 && q_idx < static_cast<int>(play_queue.size())) {
                PlayResult res = audio_only_mode
                                     ? play_audio_cover(auth, ctx)
                                     : play_video(auth, ctx, 30);

                if (res == PlayResult::Stopped) {
                    break;
                } else if (res == PlayResult::ToggleMode) {
                    audio_only_mode = !audio_only_mode;
                    continue;
                } else if (res == PlayResult::JumpTo) {
                    ctx.resume_sec = 0.0;
                    ctx.start_paused = false;
                    if (ctx.jump_to_idx >= 0 && ctx.jump_to_idx < static_cast<int>(play_queue.size())) {
                        q_idx = ctx.jump_to_idx;
                        ctx.jump_to_idx = -1;
                    } else {
                        break;
                    }
                } else if (res == PlayResult::Next || res == PlayResult::Finished) {
                    ctx.resume_sec = 0.0;
                    ctx.start_paused = false;
                    q_idx++;
                    if (q_idx >= static_cast<int>(play_queue.size())) break;
                } else if (res == PlayResult::Prev) {
                    ctx.resume_sec = 0.0;
                    ctx.start_paused = false;
                    q_idx = std::max(0, q_idx - 1);
                } else if (res == PlayResult::StartRadio) {
                    if (q_idx >= 0 && q_idx < static_cast<int>(play_queue.size())) {
                        launch_radio_from(play_queue[q_idx]);
                    }
                    break;
                } else if ((res == PlayResult::OpenChannel || res == PlayResult::OpenAlbum) && !ctx.nav_target.empty()) {
                    has_prev_feed = true;
                    prev_kind = current_kind;
                    prev_target = current_target;
                    prev_fallback = fallback_target;
                    prev_feed_name = current_feed_name;
                    prev_tab = active_tab;
                    current_kind = FeedKind::Standard;
                    current_target = ctx.nav_target;
                    fallback_target.clear();
                    current_feed_name = utf8_truncate(ctx.nav_label, 28);
                    need_reload = true;
                    break;
                }
            }

            if (!play_queue.empty() && q_idx >= 0 && q_idx < static_cast<int>(play_queue.size())) {
                const std::string& last_id = play_queue[q_idx].id;
                for (int i = 0; i < static_cast<int>(videos.size()); ++i) {
                    if (videos[i].id == last_id) {
                        selected = i;
                        break;
                    }
                }
            }
            need_redraw = true;
        };

        while (g_running && !back_to_login) {
            if (need_reload) {
                status_msg.clear();
                auto st = std::make_shared<AsyncFeedState>();
                st->auth = auth;
                st->kind = (current_kind == FeedKind::MusicMix) ? 0
                                                                : (current_kind == FeedKind::UserPlaylists ? 2 : 1);
                st->target = current_target;
                st->fallback = fallback_target;
                st->seed_offset = mix_seed_offset;
                st->limit = (current_target.rfind("ytsearch", 0) == 0) ? 30 : 500;

                auto* heap_ptr = new std::shared_ptr<AsyncFeedState>(st);
                HANDLE th = CreateThread(nullptr, 0, async_feed_proc, heap_ptr, 0, nullptr);
                auto load_tp = std::chrono::steady_clock::now();

                if (th) {
                    while (g_running && !st->done.load()) {
                        draw_animated_loader("LOADING FEED", current_feed_name,
                                             "Account: " + auth.label,
                                             "Fetching items via yt-dlp...",
                                             music_mode, load_tp);
                        std::this_thread::sleep_for(std::chrono::milliseconds(65));
                    }
                    CloseHandle(th);
                    videos = std::move(st->result);
                    status_msg = st->err;
                } else {
                    delete heap_ptr;
                    if (current_kind == FeedKind::MusicMix) videos = fetch_music_mix_feed(auth, mix_seed_offset, status_msg);
                    else if (current_kind == FeedKind::UserPlaylists) videos = fetch_videos(auth, current_target, fallback_target, st->limit, true, status_msg);
                    else videos = fetch_videos(auth, current_target, fallback_target, st->limit, false, status_msg);
                }

                selected = 0;
                scroll_top = 0;
                need_reload = false;
                need_redraw = true;
            }

            TermSize ts = get_term_size();
            if (ts.cols != last_ts.cols || ts.rows != last_ts.rows) {
                last_ts = ts;
                need_redraw = true;
            }
            if (g_thumbs.dirty.exchange(false) || g_downloads.dirty.exchange(false) || g_track_info.dirty.exchange(false)) {
                need_redraw = true;
            }

            if (need_redraw) {
                need_redraw = false;

                bool show_preview = (!videos.empty() && ts.cols >= 90 && ts.rows >= 20);
                int panel_w = show_preview ? std::clamp((ts.cols * 40) / 100, 34, 110) : 0;
                int left_w = show_preview ? (ts.cols - panel_w - 4) : (ts.cols - 4);
                int list_rows = std::max(5, ts.rows - 8);

                if (selected < scroll_top) scroll_top = selected;
                if (selected >= scroll_top + list_rows) scroll_top = selected - list_rows + 1;

                std::string accent_fg = music_mode ? "\x1b[38;2;255;75;160m" : "\x1b[38;2;0;229;255m";
                std::string accent_bg = music_mode ? "\x1b[48;2;255;75;160m" : "\x1b[48;2;0;229;255m";
                std::string dl_badge = g_downloads.status_badge();

                std::string ui;
                ui.reserve(65536);
                ui.append("\x1b[?2026h\x1b[2J\x1b[H");

                ui.append("\x1b[48;2;16;20;30m" + accent_fg + "\x1b[1m  " +
                          (music_mode ? "♫ YT-CPP // MUSIC MODE  " : "YT-CPP // VIDEO MODE  "));
                ui.append("\x1b[0m\x1b[48;2;16;20;30m\x1b[38;2;150;165;190m  v" + kVersion + "  •  Account: " + auth.label);
                if (show_preview) {
                    ui.append("  \x1b[38;2;95;110;135m• Cover: " + std::to_string(panel_w) + "c");
                }
                if (!dl_badge.empty()) {
                    ui.append("  \x1b[38;2;0;240;195m• " + dl_badge);
                }
                ui.append("\x1b[K\x1b[0m\n");

                auto tab = [&](int idx, const std::string& label) {
                    if (active_tab == idx) {
                        return accent_bg + "\x1b[38;2;10;14;20m\x1b[1m " + label + " \x1b[0m ";
                    }
                    return "\x1b[48;2;28;33;46m\x1b[38;2;175;185;205m " + label + " \x1b[0m ";
                };

                ui.append("\n  ");
                if (music_mode) {
                    ui.append(tab(1, "[1] Music Mix"));
                    ui.append(tab(2, "[2] Liked Music"));
                    ui.append(tab(3, "[3] My Playlists"));
                    ui.append(tab(4, "[4] Radio"));
                    ui.append(tab(5, "[/] Search"));
                } else {
                    ui.append(tab(1, "[1] Recommended"));
                    ui.append(tab(2, "[2] Liked Videos"));
                    ui.append(tab(3, "[3] Watch Later"));
                    ui.append(tab(4, "[4] Radio"));
                    ui.append(tab(5, "[/] Search"));
                }
                ui.append("\n  \x1b[38;2;65;75;95m" + repeat_str("─", std::max(20, ts.cols - 4)) + "\x1b[0m\n");

                if (videos.empty()) {
                    ui.append("\n  \x1b[38;2;255;105;120m" +
                              utf8_truncate(status_msg.empty() ? "List is empty." : status_msg, std::max(20, ts.cols - 6)) +
                              "\x1b[0m\n");
                } else {
                    int end_idx = std::min<int>(static_cast<int>(videos.size()), scroll_top + list_rows);
                    int chan_w = std::clamp(left_w / 4, 14, 26);
                    int title_w = std::max(14, left_w - chan_w - 22);

                    for (int i = scroll_top; i < end_idx; ++i) {
                        const auto& v = videos[i];
                        std::string num = (i + 1 < 10 ? "0" : "") + std::to_string(i + 1);
                        std::string t = utf8_truncate(v.title, title_w);
                        std::string c = utf8_truncate(v.channel, chan_w);
                        std::string d = utf8_truncate(v.duration, 8);

                        if (v.is_user_playlist) {
                            if (i == selected) {
                                ui.append("  \x1b[48;2;58;46;16m\x1b[38;2;255;215;90m\x1b[1m▌ " + num + " ★ ");
                                ui.append("\x1b[38;2;255;245;200m" + t);
                                ui.append("  \x1b[38;2;240;190;90m• " + c);
                                ui.append("  \x1b[38;2;255;215;80m[" + d + "]\x1b[0m\n");
                            } else {
                                ui.append("   \x1b[38;2;185;145;55m " + num + " ★ ");
                                ui.append("\x1b[38;2;255;210;100m\x1b[1m" + t + "\x1b[0m");
                                ui.append("  \x1b[38;2;175;145;80m• " + c);
                                ui.append("  \x1b[38;2;235;185;70m[" + d + "]\x1b[0m\n");
                            }
                        } else if (v.is_playlist) {
                            if (i == selected) {
                                ui.append("  \x1b[48;2;20;48;56m\x1b[38;2;70;235;210m\x1b[1m▌ " + num + " ♫ ");
                                ui.append("\x1b[38;2;240;255;255m" + t);
                                ui.append("  \x1b[38;2;120;210;210m• " + c);
                                ui.append("  \x1b[38;2;90;240;220m[" + d + "]\x1b[0m\n");
                            } else {
                                ui.append("   \x1b[38;2;75;155;150m " + num + " ♫ ");
                                ui.append("\x1b[38;2;140;225;220m" + t);
                                ui.append("  \x1b[38;2;105;145;155m• " + c);
                                ui.append("  \x1b[38;2;90;190;185m[" + d + "]\x1b[0m\n");
                            }
                        } else {
                            if (i == selected) {
                                ui.append("  \x1b[48;2;28;38;58m" + accent_fg + "\x1b[1m▌ " + num + " ");
                                ui.append("\x1b[38;2;255;255;255m" + t);
                                ui.append("  \x1b[38;2;255;110;180m• " + c);
                                ui.append("  \x1b[38;2;150;225;255m[" + d + "]\x1b[0m\n");
                            } else {
                                ui.append("   \x1b[38;2;95;105;125m " + num + " ");
                                ui.append("\x1b[38;2;215;220;230m" + t);
                                ui.append("  \x1b[38;2;120;130;150m• " + c);
                                ui.append("  \x1b[38;2;100;115;135m[" + d + "]\x1b[0m\n");
                            }
                        }
                    }

                    if (show_preview) {
                        int panel_col = ts.cols - panel_w - 1;
                        draw_preview_panel(ui, videos[selected], 5, panel_col, panel_w, list_rows, music_mode);
                    }
                }

                if (main_dl_ui.open) {
                    draw_download_panel(ui, ts.cols, ts.rows - 2, main_dl_ui);
                }
                if (main_info_ui.open) {
                    auto snap = g_track_info.get_snapshot(main_info_ui.target.url());
                    draw_info_overlay(ui, ts.cols, ts.rows - 2, main_info_ui, snap.metrics, snap.meta_loading);
                }

                ui.append("\x1b[" + std::to_string(ts.rows - 2) + ";1H");
                ui.append("  \x1b[38;2;65;75;95m" + repeat_str("─", std::max(20, ts.cols - 4)) + "\x1b[0m\n");
                std::string back_hint = has_prev_feed ? " [Backspace] Back" : "";
                std::string footer =
                    "  " + accent_fg + utf8_truncate(current_feed_name, 26) +
                    "\x1b[38;2;130;140;160m (" + std::to_string(videos.size()) + ")  "
                    "[↑/↓] Sel [Enter] Play [A] Audio [I] Info [D] DL [G] Radio [/] Search [R] Refresh" +
                    back_hint + " [L] Acct [Q] Quit";
                ui.append(footer + "\x1b[K\x1b[?2026l");

                std::fwrite(ui.data(), 1, ui.size(), stdout);
                std::fflush(stdout);
            }

            int key = read_key_timeout(45);
            if (key == -1) continue;

            if (main_info_ui.open) {
                auto snap = g_track_info.get_snapshot(main_info_ui.target.url());
                std::string nav_t, nav_l;
                InfoOverlayCmd cmd = main_info_ui.handle_key(key, snap.metrics, nav_t, nav_l);
                if (cmd == InfoOverlayCmd::OpenChannel || cmd == InfoOverlayCmd::OpenAlbum) {
                    has_prev_feed = true;
                    prev_kind = current_kind;
                    prev_target = current_target;
                    prev_fallback = fallback_target;
                    prev_feed_name = current_feed_name;
                    prev_tab = active_tab;
                    current_kind = FeedKind::Standard;
                    current_target = nav_t;
                    fallback_target.clear();
                    current_feed_name = utf8_truncate(nav_l, 28);
                    need_reload = true;
                } else if (cmd == InfoOverlayCmd::StartRadio) {
                    launch_radio_from(main_info_ui.target);
                } else if (cmd == InfoOverlayCmd::Download) {
                    main_dl_ui.open_for(main_info_ui.target, music_mode);
                }
                need_redraw = true;
                continue;
            }

            if (main_dl_ui.open) {
                const int n = static_cast<int>(get_download_presets().size());
                if (key == 27 || key == 'd' || key == 'D' || key == 'q' || key == 'Q') {
                    main_dl_ui.open = false;
                } else if (key == 1001 || key == 'w' || key == 'W') {
                    main_dl_ui.selected_preset = (main_dl_ui.selected_preset - 1 + n) % n;
                } else if (key == 1002 || key == 's' || key == 'S') {
                    main_dl_ui.selected_preset = (main_dl_ui.selected_preset + 1) % n;
                } else if (key == 13) {
                    g_downloads.enqueue(auth, main_dl_ui.target, main_dl_ui.selected_preset);
                }
                need_redraw = true;
                continue;
            }

            if (key == 'q' || key == 'Q') {
                app_running = false;
                break;
            } else if (key == 'i' || key == 'I') {
                if (!videos.empty() && !videos[selected].is_playlist) {
                    main_info_ui.open_for(videos[selected], auth);
                    need_redraw = true;
                }
            } else if (key == 'd' || key == 'D') {
                if (!videos.empty() && !videos[selected].is_playlist) {
                    main_dl_ui.open_for(videos[selected], music_mode);
                    need_redraw = true;
                }
            } else if (key == 'l' || key == 'L') {
                back_to_login = true;
            } else if (key == 'r' || key == 'R') {
                if (current_kind == FeedKind::MusicMix) mix_seed_offset++;
                need_reload = true;
            } else if (key == 8 && has_prev_feed) {
                current_kind = prev_kind;
                current_target = prev_target;
                fallback_target = prev_fallback;
                current_feed_name = prev_feed_name;
                active_tab = prev_tab;
                has_prev_feed = false;
                need_reload = true;
            } else if (key == '1') {
                has_prev_feed = false;
                active_tab = 1;
                if (music_mode) {
                    current_kind = FeedKind::MusicMix;
                    current_target.clear();
                    fallback_target.clear();
                    current_feed_name = "Music Mix + Playlists";
                } else {
                    current_kind = FeedKind::Standard;
                    current_target = ":ytrec";
                    fallback_target.clear();
                    current_feed_name = "Recommended (:ytrec)";
                }
                need_reload = true;
            } else if (key == '2') {
                has_prev_feed = false;
                active_tab = 2;
                current_kind = FeedKind::Standard;
                if (music_mode) {
                    current_target = "https://music.youtube.com/playlist?list=LM";
                    fallback_target = ":ytfav";
                    current_feed_name = "Liked Music";
                } else {
                    current_target = ":ytfav";
                    fallback_target.clear();
                    current_feed_name = "Liked Videos (:ytfav)";
                }
                need_reload = true;
            } else if (key == '3') {
                has_prev_feed = false;
                active_tab = 3;
                if (music_mode) {
                    current_kind = FeedKind::UserPlaylists;
                    current_target = "https://www.youtube.com/feed/playlists";
                    fallback_target.clear();
                    current_feed_name = "My Playlists";
                } else {
                    current_kind = FeedKind::Standard;
                    current_target = ":ytwatchlater";
                    fallback_target.clear();
                    current_feed_name = "Watch Later";
                }
                need_reload = true;
            } else if ((key == '4' || key == 'g' || key == 'G') && !videos.empty()) {
                launch_radio_from(videos[selected]);
            } else if (key == '/' || key == '5') {
                std::string q = prompt_text_line(music_mode ? "Search YT Music" : "Search YouTube");
                if (!q.empty()) {
                    has_prev_feed = false;
                    active_tab = 5;
                    current_kind = FeedKind::Standard;
                    current_target = music_mode ? ("ytsearch25:" + q + " audio") : ("ytsearch20:" + q);
                    fallback_target = "ytsearch20:" + q;
                    current_feed_name = "Search: " + q;
                    need_reload = true;
                } else {
                    need_redraw = true;
                }
            } else if ((key == 1001 || key == 'w' || key == 'W') && !videos.empty()) {
                selected = (selected - 1 + static_cast<int>(videos.size())) % static_cast<int>(videos.size());
                need_redraw = true;
            } else if ((key == 1002 || key == 's' || key == 'S') && !videos.empty()) {
                selected = (selected + 1) % static_cast<int>(videos.size());
                need_redraw = true;
            } else if (key == 13 && !videos.empty()) {
                if (videos[selected].is_playlist) {
                    has_prev_feed = true;
                    prev_kind = current_kind;
                    prev_target = current_target;
                    prev_fallback = fallback_target;
                    prev_feed_name = current_feed_name;
                    prev_tab = active_tab;

                    current_kind = FeedKind::Standard;
                    current_target = videos[selected].url();
                    fallback_target.clear();
                    current_feed_name = "List: " + utf8_truncate(videos[selected].title, 28);
                    need_reload = true;
                } else {
                    run_playback_session(selected, false);
                }
            } else if ((key == 'a' || key == 'A') && !videos.empty() && !videos[selected].is_playlist) {
                run_playback_session(selected, true);
            }
        }
    }

    cleanup_all();
    return 0;
}
