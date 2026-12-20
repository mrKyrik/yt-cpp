#include "app_state.hpp"
#include "auth.hpp"
#include "downloader.hpp"
#include "input_hud.hpp"
#include "player.hpp"
#include "prefetch.hpp"
#include "queue.hpp"
#include "tui.hpp"
#include "utils.hpp"
#include "winhttp_wic.hpp"
#include "ytdlp_worker.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

int main(int argc, char* argv[]) {
    bool music_mode = false;
    for (int i = 1; i < argc; ++i) {
        std::string arg = to_lower_ascii(argv[i]);
        if (arg == "music" || arg == "--music" || arg == "-m") {
            music_mode = true;
        }
    }

    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);

    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
    SetEnvironmentVariableA("PYTHONUTF8", "1");
    SetEnvironmentVariableA("PYTHONIOENCODING", "utf-8");

    HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD mode = 0;
    GetConsoleMode(hOut, &mode);
    SetConsoleMode(hOut, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
    SetConsoleCtrlHandler(console_handler, TRUE);
    std::setvbuf(stdout, nullptr, _IOFBF, 256 * 1024);

    g_http.init();
    g_thumbs.init();
    g_prefetch.init();
    g_downloads.init();

    std::fputs("\x1b[?1049h\x1b[?25l", stdout);
    std::fflush(stdout);

    AuthConfig auth;
    bool app_running = true;

    while (g_running && app_running) {
        if (!show_login_screen(auth, music_mode)) break;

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

        load_default_tab();

        std::vector<VideoItem> videos;
        std::string status_msg;
        int selected = 0;
        int scroll_top = 0;
        bool need_reload = true;
        bool need_redraw = true;
        bool back_to_login = false;
        DownloadUiState main_dl_ui;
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
            PlaybackContext ctx{play_queue, q_idx, -1, false, 0.0, false};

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
                    else if (current_kind == FeedKind::UserPlaylists) videos = fetch_videos(auth, current_target, fallback_target, 30, true, status_msg);
                    else videos = fetch_videos(auth, current_target, fallback_target, 30, false, status_msg);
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
            if (g_thumbs.dirty.exchange(false) || g_downloads.dirty.exchange(false)) {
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
                ui.append("\x1b[0m\x1b[48;2;16;20;30m\x1b[38;2;150;165;190m  Account: " + auth.label);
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

                ui.append("\x1b[" + std::to_string(ts.rows - 2) + ";1H");
                ui.append("  \x1b[38;2;65;75;95m" + repeat_str("─", std::max(20, ts.cols - 4)) + "\x1b[0m\n");
                std::string back_hint = has_prev_feed ? " [Backspace] Back" : "";
                std::string footer =
                    "  " + accent_fg + utf8_truncate(current_feed_name, 28) +
                    "\x1b[38;2;130;140;160m (" + std::to_string(videos.size()) + ")  "
                    "[↑/↓] Select [Enter] Play [A] Audio [D] Download [G] Radio [/] Search [R] Refresh" +
                    back_hint + " [L] Account [Q] Quit";
                ui.append(footer + "\x1b[K\x1b[?2026l");

                std::fwrite(ui.data(), 1, ui.size(), stdout);
                std::fflush(stdout);
            }

            int key = read_key_timeout(45);
            if (key == -1) continue;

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

    g_downloads.shutdown();
    g_cookie_refresher.shutdown();
    g_prefetch.shutdown();
    g_thumbs.shutdown();
    g_ytdlp.shutdown();
    g_http.shutdown();
    std::fputs("\x1b[0m\x1b[?25h\x1b[?1049l", stdout);
    std::fflush(stdout);
    WSACleanup();
    return 0;
}
