#include "tui.hpp"
#include "auth.hpp"
#include "utils.hpp"
#include "winhttp_wic.hpp"
#include "ytdlp_worker.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <thread>
#include <utility>

int read_key_timeout(int timeout_ms) {
    auto end_tp = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (g_running) {
        if (_kbhit()) {
            int ch = _getch();
            if (ch == 0 || ch == 224) {
                int ext = _getch();
                if (ext == 72) return 1001; // UP
                if (ext == 80) return 1002; // DOWN
                if (ext == 75) return 1003; // LEFT
                if (ext == 77) return 1004; // RIGHT
                if (ext == 73) return 1005; // PGUP
                if (ext == 81) return 1006; // PGDN
                return 0;
            }
            return ch;
        }
        if (timeout_ms >= 0 && std::chrono::steady_clock::now() >= end_tp) {
            return -1;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return 'q';
}

int read_key() {
    return read_key_timeout(-1);
}

std::string prompt_text_line(const std::string& label) {
    TermSize ts = get_term_size();
    std::string ui;
    ui.append("\x1b[" + std::to_string(ts.rows) + ";1H\x1b[48;2;25;28;40m\x1b[38;2;0;229;255m ");
    ui.append(label);
    ui.append(": \x1b[38;2;255;255;255m\x1b[K\x1b[?25h");
    std::fwrite(ui.data(), 1, ui.size(), stdout);
    std::fflush(stdout);

    std::string input;
    while (g_running) {
        int ch = read_key();
        if (ch == 27) {
            input.clear();
            break;
        } else if (ch == 13) {
            break;
        } else if (ch == 8) {
            if (!input.empty()) {
                while (!input.empty() && ((static_cast<unsigned char>(input.back()) & 0xC0) == 0x80)) {
                    input.pop_back();
                }
                if (!input.empty()) input.pop_back();
                std::fputs("\b \b", stdout);
                std::fflush(stdout);
            }
        } else if (ch >= 32 && ch < 127) {
            input.push_back(static_cast<char>(ch));
            std::fputc(ch, stdout);
            std::fflush(stdout);
        }
    }
    std::fputs("\x1b[?25l\x1b[0m", stdout);
    std::fflush(stdout);
    return input;
}

bool show_login_screen(AuthConfig& out_auth, bool music_mode) {
    g_cookie_refresher.disable();

    enum class Action { PopupLogin, SavedCookie, Firefox, ManualCookie, Guest };
    struct Option {
        std::string title;
        std::string desc;
        Action action;
    };

    std::error_code ec;
    bool has_saved = std::filesystem::exists(kSavedCookieFile, ec) &&
                     !ec && std::filesystem::file_size(kSavedCookieFile, ec) > 200 && !ec;

    std::vector<Option> opts;
    if (has_saved) {
        opts.push_back({"Continue with Saved Session", kSavedCookieFile + " (auto-refreshed)", Action::SavedCookie});
    }
    opts.push_back({"Sign In with Google Pop-up", "Log in via browser window with persistent session", Action::PopupLogin});
    opts.push_back({"Sign In with Firefox Cookies", "Reads cookies directly from Firefox if installed", Action::Firefox});
    opts.push_back({"Enter Manual cookies.txt Path", "Use an exported Netscape cookie file", Action::ManualCookie});
    opts.push_back({"Guest Mode (No Sign-in)", "Personalized feeds off; search and radio enabled", Action::Guest});

    int sel = 0;
    std::string note;
    std::string accent = music_mode ? "\x1b[38;2;255;70;155m" : "\x1b[38;2;0;229;255m";

    while (g_running) {
        TermSize ts = get_term_size();
        int w = std::min(ts.cols - 4, 86);

        std::string s;
        s.append("\x1b[?2026h\x1b[2J\x1b[H\n");
        s.append("  " + accent + "\x1b[1m╔══════════════════════════════════════════════════════════════╗\x1b[0m\n");
        if (music_mode) {
            s.append("  " + accent + "\x1b[1m║  ♫ YT-CPP // MUSIC MODE                                      ║\x1b[0m\n");
            s.append("  \x1b[38;2;165;180;205m║  Music Mix • Your Playlists • Radio • Dynamic Cover Art      ║\x1b[0m\n");
        } else {
            s.append("  " + accent + "\x1b[1m║  YT-CPP // VIDEO MODE                                        ║\x1b[0m\n");
            s.append("  \x1b[38;2;165;180;205m║  Google Sign-in • Recommendations • TrueColor ASCII Player   ║\x1b[0m\n");
        }
        s.append("  " + accent + "\x1b[1m╚══════════════════════════════════════════════════════════════╝\x1b[0m\n\n");

        s.append("  \x1b[38;2;0;229;255m\x1b[1mSELECT SIGN-IN METHOD\x1b[0m\n");
        s.append("  \x1b[38;2;70;80;100m" + repeat_str("─", w) + "\x1b[0m\n\n");

        for (int i = 0; i < static_cast<int>(opts.size()); ++i) {
            if (i == sel) {
                s.append("  \x1b[48;2;26;34;52m" + accent + "\x1b[1m ▌ " + opts[i].title + " \x1b[0m\x1b[48;2;26;34;52m");
                s.append("\x1b[38;2;165;180;205m  —  " + utf8_truncate(opts[i].desc, std::max(10, w - 36)) + "\x1b[K\x1b[0m\n");
            } else {
                s.append("   \x1b[38;2;200;205;215m  " + opts[i].title);
                s.append("\x1b[38;2;110;120;135m  —  " + utf8_truncate(opts[i].desc, std::max(10, w - 36)) + "\x1b[0m\n");
            }
        }

        if (!note.empty()) {
            s.append("\n  \x1b[38;2;255;110;110m! " + note + "\x1b[0m\n");
        }

        s.append("\n  \x1b[38;2;70;80;100m" + repeat_str("─", w) + "\x1b[0m\n");
        s.append("  \x1b[38;2;130;140;160m[↑/↓] Select   [Enter] Continue   [Q] Quit\x1b[0m\x1b[?2026l");

        std::fwrite(s.data(), 1, s.size(), stdout);
        std::fflush(stdout);

        int key = read_key();
        if (key == 'q' || key == 'Q' || key == 27) return false;
        if (key == 1001 || key == 'w' || key == 'W') sel = (sel - 1 + static_cast<int>(opts.size())) % static_cast<int>(opts.size());
        if (key == 1002 || key == 's' || key == 'S') sel = (sel + 1) % static_cast<int>(opts.size());

        if (key == 13) {
            note.clear();
            Action act = opts[sel].action;
            if (act == Action::SavedCookie) {
                bool refreshed = false;
                if (std::filesystem::exists(kPersistentProfileDir) &&
                    is_cookie_file_stale(kSavedCookieFile, 15)) {
                    std::fputs("\x1b[?2026h\x1b[2J\x1b[H\n  \x1b[38;2;0;229;255m\x1b[1m● Refreshing session token in background...\x1b[0m\x1b[?2026l", stdout);
                    std::fflush(stdout);
                    refreshed = refresh_cookies_headless(music_mode);
                }
                if (std::filesystem::exists(kPersistentProfileDir)) {
                    g_cookie_refresher.start_or_enable(music_mode, refreshed);
                }
                out_auth = {"Saved Session (" + kSavedCookieFile + ")", "--cookies \"" + kSavedCookieFile + "\"", true};
                return true;
            } else if (act == Action::PopupLogin) {
                if (run_popup_google_login(out_auth, music_mode, note)) {
                    g_cookie_refresher.start_or_enable(music_mode, true);
                    return true;
                }
            } else if (act == Action::Firefox) {
                out_auth = {"Firefox Account", "--cookies-from-browser firefox", true};
                return true;
            } else if (act == Action::ManualCookie) {
                std::string path = prompt_text_line("Path to cookies.txt");
                if (path.empty()) continue;
                if (!std::filesystem::exists(path)) {
                    note = "File not found: " + path;
                    continue;
                }
                out_auth = {"cookies.txt", "--cookies \"" + sanitize_arg(path) + "\"", true};
                return true;
            } else {
                out_auth = {"Guest Mode", "", false};
                return true;
            }
        }
    }
    return false;
}

void draw_preview_panel(std::string& ui, const VideoItem& item, int start_row, int panel_col,
                        int panel_w, int panel_h, bool music_mode) {
    int inner_w = panel_w - 4;
    if (inner_w < 16 || panel_h < 10) return;

    std::string border_col = item.is_user_playlist
                                 ? "\x1b[38;2;195;150;55m"
                                 : (music_mode ? "\x1b[38;2;140;60;110m" : "\x1b[38;2;55;95;125m");
    std::string title_col = item.is_user_playlist
                                ? "\x1b[38;2;255;210;95m"
                                : (music_mode ? "\x1b[38;2;255;95;175m" : "\x1b[38;2;0;229;255m");

    auto goto_xy = [&](int r, int c) {
        ui.append("\x1b[" + std::to_string(r) + ";" + std::to_string(c) + "H");
    };

    std::string header_tag = item.is_user_playlist ? " ★ MY PLAYLIST " : " PREVIEW ";
    int tag_vis_len = static_cast<int>(utf8_char_count(header_tag));

    goto_xy(start_row, panel_col);
    ui.append(border_col + "╭─" + title_col + "\x1b[1m" + header_tag + "\x1b[0m" + border_col +
              repeat_str("─", std::max(0, panel_w - tag_vis_len - 3)) + "╮\x1b[0m\x1b[K");

    for (int r = 1; r < panel_h - 1; ++r) {
        goto_xy(start_row + r, panel_col);
        ui.append(border_col + "│\x1b[0m" + std::string(panel_w - 2, ' ') + border_col + "│\x1b[0m\x1b[K");
    }

    goto_xy(start_row + panel_h - 1, panel_col);
    ui.append(border_col + "╰" + repeat_str("─", panel_w - 2) + "╯\x1b[0m\x1b[K");

    // Scale cover art dynamically to preserve aspect ratio inside the terminal panel.
    int max_img_rows = std::max(5, panel_h - 10);
    double aspect = item.is_square_cover() ? 1.0 : (16.0 / 9.0);
    int img_w = inner_w;
    int img_rows = static_cast<int>(std::round((img_w / aspect) / 2.0));
    if (img_rows > max_img_rows) {
        img_rows = max_img_rows;
        img_w = std::min(inner_w, static_cast<int>(std::round(img_rows * 2.0 * aspect)));
    }
    img_w = std::max(10, img_w);
    img_rows = std::max(4, img_rows);
    int img_x_pad = std::max(0, (inner_w - img_w) / 2);

    int cur_r = start_row + 1;
    std::string img_url = item.preview_image_url();

    if (!img_url.empty()) {
        std::vector<std::string> art;
        int state = g_thumbs.get_or_request(item.id, img_url, img_w, img_rows, art);
        if (state == 1 && !art.empty()) {
            for (int i = 0; i < static_cast<int>(art.size()) && cur_r < start_row + panel_h - 2; ++i) {
                goto_xy(cur_r++, panel_col + 2 + img_x_pad);
                ui.append(art[i]);
            }
        } else {
            int mid = cur_r + img_rows / 2;
            std::string label = (state == 0) ? "Loading cover..." : "No cover preview";
            int pad = std::max(0, (inner_w - static_cast<int>(label.size())) / 2);
            goto_xy(mid, panel_col + 2 + pad);
            ui.append("\x1b[38;2;120;135;155m" + label + "\x1b[0m");
            cur_r += img_rows;
        }
    } else {
        int mid = cur_r + img_rows / 2;
        std::string label = item.is_user_playlist ? "★ MY PLAYLIST"
                                                  : (item.is_playlist ? "♫ PLAYLIST" : "No preview");
        int pad = std::max(0, (inner_w - static_cast<int>(utf8_char_count(label))) / 2);
        goto_xy(mid, panel_col + 2 + pad);
        ui.append(title_col + "\x1b[1m" + label + "\x1b[0m");
        cur_r += img_rows;
    }

    cur_r++;

    auto wrapped = utf8_wrap(item.title, static_cast<size_t>(inner_w), 2);
    for (const auto& line : wrapped) {
        if (cur_r >= start_row + panel_h - 3) break;
        goto_xy(cur_r++, panel_col + 2);
        ui.append((item.is_user_playlist ? "\x1b[38;2;255;225;135m\x1b[1m" : "\x1b[38;2;245;248;255m\x1b[1m") +
                  line + "\x1b[0m");
    }

    if (cur_r < start_row + panel_h - 2) {
        goto_xy(cur_r++, panel_col + 2);
        ui.append("\x1b[38;2;150;165;190m" + utf8_truncate(item.channel, inner_w) + "\x1b[0m");
    }
    if (cur_r < start_row + panel_h - 2) {
        goto_xy(cur_r++, panel_col + 2);
        std::string meta = item.is_user_playlist
                               ? "Type: Personal Playlist"
                               : (item.is_playlist ? "Type: Playlist / Mix" : ("Duration: " + item.duration));
        ui.append(title_col + utf8_truncate(meta, inner_w) + "\x1b[0m");
    }

    if (start_row + panel_h - 2 > cur_r) {
        goto_xy(start_row + panel_h - 2, panel_col + 2);
        if (item.is_playlist) {
            ui.append("\x1b[38;2;140;155;175m" + utf8_truncate("[Enter] Open List   [Backspace] Back", inner_w) + "\x1b[0m");
        } else {
            ui.append("\x1b[38;2;140;155;175m" + utf8_truncate("[Enter] Video [A] Audio [I] Info [G] Radio", inner_w) + "\x1b[0m");
        }
    }
}

DWORD WINAPI async_feed_proc(LPVOID param) {
    auto* sp = static_cast<std::shared_ptr<AsyncFeedState>*>(param);
    auto st = *sp;
    delete sp;

    if (st->kind == 0) {
        st->result = fetch_music_mix_feed(st->auth, st->seed_offset, st->err);
    } else if (st->kind == 2) {
        st->result = fetch_videos(st->auth, st->target, st->fallback, st->limit, true, st->err);
    } else {
        st->result = fetch_videos(st->auth, st->target, st->fallback, st->limit, false, st->err);
    }
    st->done = true;
    return 0;
}
