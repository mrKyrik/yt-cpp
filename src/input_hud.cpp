#include "input_hud.hpp"
#include "app_state.hpp"
#include "platform.hpp"
#include "utils.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

PlaybackAction poll_playback_action(bool queue_open, bool dl_open) {
    while (_kbhit()) {
        int ch = _getch();
        if (ch == 0 || ch == 224) {
            int ext = _getch();
            if (dl_open) {
                if (ext == 72) return PlaybackAction::DlUp;
                if (ext == 80) return PlaybackAction::DlDown;
                continue;
            }
            bool shift = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
            if (queue_open) {
                if (ext == 72) return shift ? PlaybackAction::QueueMoveUp : PlaybackAction::QueueUp;
                if (ext == 80) return shift ? PlaybackAction::QueueMoveDown : PlaybackAction::QueueDown;
                if (ext == 83) return PlaybackAction::QueueRemove;
                if (ext == 75) return PlaybackAction::SeekBack;
                if (ext == 77) return PlaybackAction::SeekFwd;
            } else {
                if (ext == 75) return PlaybackAction::SeekBack;
                if (ext == 77) return PlaybackAction::SeekFwd;
                if (ext == 72) return PlaybackAction::VolUp;
                if (ext == 80) return PlaybackAction::VolDown;
            }
        } else if (dl_open) {
            if (ch == 27 || ch == 'd' || ch == 'D' || ch == 'q' || ch == 'Q') return PlaybackAction::ToggleDownload;
            if (ch == 'w' || ch == 'W') return PlaybackAction::DlUp;
            if (ch == 's' || ch == 'S') return PlaybackAction::DlDown;
            if (ch == 13) return PlaybackAction::DlConfirm;
            if (ch == ' ') return PlaybackAction::TogglePause;
        } else if (ch == 27) {
            return queue_open ? PlaybackAction::ToggleQueue : PlaybackAction::Stopped;
        } else if (ch == 'q' || ch == 'Q') {
            return PlaybackAction::Stopped;
        } else if (ch == 'd' || ch == 'D') {
            return PlaybackAction::ToggleDownload;
        } else if (ch == ' ' || ch == 'k' || ch == 'K') {
            return PlaybackAction::TogglePause;
        } else if (ch == 'v' || ch == 'V') {
            return PlaybackAction::ToggleMode;
        } else if (ch == 'l' || ch == 'L') {
            return PlaybackAction::ToggleQueue;
        } else if (ch == 'n' || ch == 'N') {
            return PlaybackAction::Next;
        } else if (ch == 'p' || ch == 'P') {
            return PlaybackAction::Prev;
        } else if (ch == 'g' || ch == 'G') {
            return PlaybackAction::StartRadio;
        } else if (ch == 'm' || ch == 'M') {
            return PlaybackAction::Mute;
        } else if (ch == 'i' || ch == 'I') {
            return PlaybackAction::ToggleInfo;
        } else if (ch == 'o' || ch == 'O') {
            return PlaybackAction::ToggleAddQueue;
        } else if (ch == '[') {
            return PlaybackAction::LyricsSyncBack;
        } else if (ch == ']') {
            return PlaybackAction::LyricsSyncFwd;
        } else if (queue_open && ch == '+') {
            return PlaybackAction::ToggleAddQueue;
        } else if (ch == '+' || ch == '=') {
            return PlaybackAction::VolUp;
        } else if (ch == '-' || ch == '_') {
            return PlaybackAction::VolDown;
        } else if (queue_open) {
            if (ch == 'w' || ch == 'W') return PlaybackAction::QueueUp;
            if (ch == 's' || ch == 'S') return PlaybackAction::QueueDown;
            if (ch == 't' || ch == 'T') return PlaybackAction::QueueMoveToggle;
            if (ch == 'x' || ch == 'X' || ch == 8) return PlaybackAction::QueueRemove;
            if (ch == 13) return PlaybackAction::QueueJump;
        } else if (ch == '\t') {
            return PlaybackAction::ShowHud;
        }
    }
    return PlaybackAction::None;
}

void PlaybackHud::trigger_volume(std::chrono::steady_clock::time_point now) {
    bottom_kind = BottomHudKind::Volume;
    bottom_start = now;
    bottom_until = now + std::chrono::milliseconds(1600);
}

void PlaybackHud::trigger_timeline(std::chrono::steady_clock::time_point now) {
    bottom_kind = BottomHudKind::Timeline;
    bottom_start = now;
    bottom_until = now + std::chrono::milliseconds(1900);
}

void PlaybackHud::trigger_seek(int delta_sec, std::chrono::steady_clock::time_point now) {
    int dir = (delta_sec < 0) ? -1 : 1;
    if (seek_side == dir && now < seek_until) {
        seek_accum_sec += delta_sec;
    } else {
        seek_side = dir;
        seek_accum_sec = delta_sec;
    }
    seek_start = now;
    seek_until = now + std::chrono::milliseconds(1200);
    trigger_timeline(now);
}

bool PlaybackHud::bottom_active(std::chrono::steady_clock::time_point now) const {
    return bottom_kind != BottomHudKind::None && now < bottom_until;
}

bool PlaybackHud::seek_active(std::chrono::steady_clock::time_point now) const {
    return seek_side != 0 && now < seek_until;
}

bool PlaybackHud::any_active(std::chrono::steady_clock::time_point now) const {
    return bottom_active(now) || seek_active(now);
}

float PlaybackHud::calc_fade(std::chrono::steady_clock::time_point now,
                             std::chrono::steady_clock::time_point until) {
    auto rem = std::chrono::duration_cast<std::chrono::milliseconds>(until - now).count();
    if (rem >= 350) return 1.0f;
    if (rem <= 0) return 0.0f;
    return 0.28f + 0.72f * (static_cast<float>(rem) / 350.0f);
}

void append_fg(std::string& s, uint8_t r, uint8_t g, uint8_t b) {
    s.append("\x1b[38;2;");
    append_u8(s, r); s.push_back(';');
    append_u8(s, g); s.push_back(';');
    append_u8(s, b); s.push_back('m');
}

void append_bg(std::string& s, uint8_t r, uint8_t g, uint8_t b) {
    s.append("\x1b[48;2;");
    append_u8(s, r); s.push_back(';');
    append_u8(s, g); s.push_back(';');
    append_u8(s, b); s.push_back('m');
}

uint8_t blend_u8(uint8_t bg, uint8_t fg, float a) {
    return static_cast<uint8_t>(std::clamp(bg + (fg - bg) * a, 0.0f, 255.0f));
}

void draw_playback_osd(std::string& ui, int cols, int rows,
                       const PlaybackHud& hud, double cur_sec, double total_sec,
                       int pending_seek_delta, std::chrono::steady_clock::time_point now,
                       bool is_paused) {
    if (cols < 36 || rows < 10) return;

    int tier = 2;
    if (cols < 76 || rows < 22) tier = 1;
    else if (cols >= 165 && rows >= 42) tier = 3;

    auto goto_xy = [&](int r, int c) {
        ui.append("\x1b[" + std::to_string(r) + ";" + std::to_string(c) + "H");
    };

    const uint8_t bgR = 14, bgG = 18, bgB = 28;
    int bottom_top_y = rows + 1;

    // ---------------- 1. BOTTOM BAR (VOLUME / TIMELINE / PAUSE) ----------------
    if (hud.bottom_active(now)) {
        float a = PlaybackHud::calc_fade(now, hud.bottom_until);
        bool is_vol = (hud.bottom_kind == BottomHudKind::Volume);
        int vol = g_muted.load() ? 0 : g_volume.load();
        bool muted = g_muted.load() || vol == 0;

        double preview_sec = std::max(0.0, cur_sec + pending_seek_delta);
        if (total_sec > 1.0) preview_sec = std::min(preview_sec, total_sec);
        double ratio = is_vol
                           ? (vol / 100.0)
                           : (total_sec > 1.0 ? std::clamp(preview_sec / total_sec, 0.0, 1.0) : 0.0);

        uint8_t brR = blend_u8(bgR, is_vol ? (muted ? 255 : 0) : 255, a);
        uint8_t brG = blend_u8(bgG, is_vol ? (muted ? 90 : 229) : (is_paused ? 200 : 110), a);
        uint8_t brB = blend_u8(bgB, is_vol ? (muted ? 110 : 255) : (is_paused ? 75 : 195), a);

        uint8_t barFillR = blend_u8(bgR, muted && is_vol ? 255 : 244, a);
        uint8_t barFillG = blend_u8(bgG, muted && is_vol ? 90 : 248, a);
        uint8_t barFillB = blend_u8(bgB, muted && is_vol ? 110 : 255, a);

        uint8_t barTrackR = blend_u8(bgR, 44, a);
        uint8_t barTrackG = blend_u8(bgG, 52, a);
        uint8_t barTrackB = blend_u8(bgB, 70, a);

        uint8_t txtR = blend_u8(bgR, 240, a);
        uint8_t txtG = blend_u8(bgG, 245, a);
        uint8_t txtB = blend_u8(bgB, 255, a);

        auto draw_bar_strip = [&](int r, int c, int bar_w) {
            if (bar_w < 6) return;
            int filled = static_cast<int>(std::round(ratio * bar_w));
            filled = std::clamp(filled, 0, bar_w);
            goto_xy(r, c);
            if (filled > 0) {
                append_bg(ui, barFillR, barFillG, barFillB);
                append_fg(ui, brR, brG, brB);
                ui.append(std::string(static_cast<size_t>(std::max(0, filled - 1)), ' '));
                append_bg(ui, brR, brG, brB);
                ui.push_back(' ');
            }
            if (filled < bar_w) {
                append_bg(ui, barTrackR, barTrackG, barTrackB);
                ui.append(std::string(static_cast<size_t>(bar_w - filled), ' '));
            }
            ui.append("\x1b[0m");
        };

        if (tier == 1) {
            int box_w = std::clamp(cols - 4, 32, cols - 2);
            int x = std::max(1, (cols - box_w) / 2 + 1);
            int y = std::max(1, rows - 1);
            bottom_top_y = y;

            goto_xy(y, x);
            append_bg(ui, bgR, bgG, bgB);
            ui.append(std::string(static_cast<size_t>(box_w), ' '));

            std::string left_lbl = is_vol
                                       ? (muted ? " ✕ VOL " : " ♪ VOL ")
                                       : ((is_paused ? " ⏸ " : " ▶ ") + format_mmss(static_cast<int>(preview_sec)) + " ");
            std::string right_lbl = is_vol
                                        ? (" " + std::to_string(vol) + "% ")
                                        : (" " + (total_sec > 1.0 ? format_mmss(static_cast<int>(total_sec)) : "LIVE") + " ");
            int left_vis = static_cast<int>(utf8_char_count(left_lbl));
            int right_vis = static_cast<int>(right_lbl.size());
            int bar_w = std::max(6, box_w - left_vis - right_vis - 2);

            goto_xy(y, x + 1);
            append_bg(ui, bgR, bgG, bgB);
            append_fg(ui, brR, brG, brB);
            ui.append("\x1b[1m" + left_lbl + "\x1b[0m");

            draw_bar_strip(y, x + 1 + left_vis, bar_w);

            goto_xy(y, x + box_w - right_vis);
            append_bg(ui, bgR, bgG, bgB);
            append_fg(ui, txtR, txtG, txtB);
            ui.append(right_lbl + "\x1b[0m");

        } else if (tier == 2) {
            int box_w = std::clamp((cols * 58) / 100, 48, 110);
            int x = std::max(1, (cols - box_w) / 2 + 1);
            int y = std::max(1, rows - 3);
            bottom_top_y = y;

            std::string tag = is_vol
                                  ? (muted ? " MUTED " : " VOLUME ")
                                  : (is_paused ? " ⏸ PAUSED " : " TIMELINE ");
            int tag_len = static_cast<int>(utf8_char_count(tag));

            goto_xy(y, x);
            append_bg(ui, bgR, bgG, bgB);
            append_fg(ui, brR, brG, brB);
            ui.append("╭─\x1b[1m" + tag + "\x1b[0m");
            append_bg(ui, bgR, bgG, bgB);
            append_fg(ui, brR, brG, brB);
            ui.append(repeat_str("─", std::max(0, box_w - tag_len - 3)) + "╮\x1b[0m");

            goto_xy(y + 1, x);
            append_bg(ui, bgR, bgG, bgB);
            append_fg(ui, brR, brG, brB);
            ui.append("│" + std::string(static_cast<size_t>(box_w - 2), ' ') + "│\x1b[0m");

            goto_xy(y + 2, x);
            append_bg(ui, bgR, bgG, bgB);
            append_fg(ui, brR, brG, brB);
            ui.append("╰" + repeat_str("─", box_w - 2) + "╯\x1b[0m");

            std::string icon;
            int icon_vis = 0;
            if (is_vol) {
                if (muted)         { icon = "▟█ ✕ "; icon_vis = 5; }
                else if (vol < 35) { icon = "▟█ ) "; icon_vis = 5; }
                else if (vol < 70) { icon = "▟█ ))"; icon_vis = 5; }
                else               { icon = "▟█)))"; icon_vis = 5; }
            } else {
                icon = (is_paused ? "⏸ " : "▶ ") + format_mmss(static_cast<int>(preview_sec));
                icon_vis = static_cast<int>(utf8_char_count(icon));
            }

            std::string right_txt;
            if (is_vol) {
                char vb[16];
                std::snprintf(vb, sizeof(vb), "%3d%%", vol);
                right_txt = vb;
            } else {
                right_txt = (total_sec > 1.0) ? format_mmss(static_cast<int>(total_sec)) : "LIVE";
                if (pending_seek_delta != 0) {
                    right_txt += (pending_seek_delta > 0 ? " (+" : " (") +
                                 std::to_string(pending_seek_delta) + "s)";
                }
            }
            int right_vis = static_cast<int>(right_txt.size());
            int bar_x = x + 2 + icon_vis + 2;
            int bar_w = std::max(10, box_w - 4 - icon_vis - right_vis - 4);

            goto_xy(y + 1, x + 2);
            append_bg(ui, bgR, bgG, bgB);
            append_fg(ui, brR, brG, brB);
            ui.append("\x1b[1m" + icon + "\x1b[0m");

            draw_bar_strip(y + 1, bar_x, bar_w);

            goto_xy(y + 1, x + box_w - 2 - right_vis);
            append_bg(ui, bgR, bgG, bgB);
            append_fg(ui, txtR, txtG, txtB);
            ui.append("\x1b[1m" + right_txt + "\x1b[0m");

        } else {
            int box_w = std::clamp((cols * 52) / 100, 86, 140);
            int x = std::max(1, (cols - box_w) / 2 + 1);
            int y = std::max(1, rows - 6);
            bottom_top_y = y;

            std::string tag = is_vol
                                  ? (muted ? " MUTED " : " VOLUME CONTROL ")
                                  : (is_paused ? " ⏸ PAUSED " : " PLAYBACK TIMELINE ");
            int tag_len = static_cast<int>(utf8_char_count(tag));

            goto_xy(y, x);
            append_bg(ui, bgR, bgG, bgB);
            append_fg(ui, brR, brG, brB);
            ui.append("╭─\x1b[1m" + tag + "\x1b[0m");
            append_bg(ui, bgR, bgG, bgB);
            append_fg(ui, brR, brG, brB);
            ui.append(repeat_str("─", std::max(0, box_w - tag_len - 3)) + "╮\x1b[0m");

            for (int r = 1; r <= 3; ++r) {
                goto_xy(y + r, x);
                append_bg(ui, bgR, bgG, bgB);
                append_fg(ui, brR, brG, brB);
                ui.append("│" + std::string(static_cast<size_t>(box_w - 2), ' ') + "│\x1b[0m");
            }

            goto_xy(y + 4, x);
            append_bg(ui, bgR, bgG, bgB);
            append_fg(ui, brR, brG, brB);
            ui.append("╰" + repeat_str("─", box_w - 2) + "╯\x1b[0m");

            int icon_block_w = 10;
            if (is_vol) {
                std::string w1 = muted ? "╲ ╱" : (vol >= 70 ? ") )" : (vol >= 35 ? ")  " : "   "));
                std::string w2 = muted ? " ╳ " : (vol >= 70 ? ")))" : (vol >= 35 ? ")) " : ")  "));
                std::string w3 = muted ? "╱ ╲" : (vol >= 70 ? ") )" : (vol >= 35 ? ")  " : "   "));

                goto_xy(y + 1, x + 3);
                append_bg(ui, bgR, bgG, bgB); append_fg(ui, txtR, txtG, txtB); ui.append("  ▟█ ");
                append_fg(ui, brR, brG, brB); ui.append(w1 + "\x1b[0m");

                goto_xy(y + 2, x + 3);
                append_bg(ui, bgR, bgG, bgB); append_fg(ui, txtR, txtG, txtB); ui.append("▐███ ");
                append_fg(ui, brR, brG, brB); ui.append("\x1b[1m" + w2 + "\x1b[0m");

                goto_xy(y + 3, x + 3);
                append_bg(ui, bgR, bgG, bgB); append_fg(ui, txtR, txtG, txtB); ui.append("  ▜█ ");
                append_fg(ui, brR, brG, brB); ui.append(w3 + "\x1b[0m");
            } else if (is_paused) {
                goto_xy(y + 1, x + 3);
                append_bg(ui, bgR, bgG, bgB); append_fg(ui, brR, brG, brB); ui.append(" ██  ██ \x1b[0m");
                goto_xy(y + 2, x + 3);
                append_bg(ui, bgR, bgG, bgB); append_fg(ui, brR, brG, brB); ui.append(" ██  ██ \x1b[0m");
                goto_xy(y + 3, x + 3);
                append_bg(ui, bgR, bgG, bgB); append_fg(ui, brR, brG, brB); ui.append(" ██  ██ \x1b[0m");
            } else {
                goto_xy(y + 1, x + 3);
                append_bg(ui, bgR, bgG, bgB); append_fg(ui, brR, brG, brB); ui.append("  █▙    \x1b[0m");
                goto_xy(y + 2, x + 3);
                append_bg(ui, bgR, bgG, bgB); append_fg(ui, brR, brG, brB); ui.append("  ███▶  \x1b[0m");
                goto_xy(y + 3, x + 3);
                append_bg(ui, bgR, bgG, bgB); append_fg(ui, brR, brG, brB); ui.append("  █▛    \x1b[0m");
            }

            int bar_x = x + 3 + icon_block_w + 1;
            int bar_w = std::max(24, box_w - (bar_x - x) - 3);
            draw_bar_strip(y + 1, bar_x, bar_w);
            draw_bar_strip(y + 2, bar_x, bar_w);

            std::string left_info, right_info;
            if (is_vol) {
                left_info = muted ? "MUTED [M to unmute]" : ("VOLUME: " + std::to_string(vol) + "%");
                right_info = "[↑/↓] Adjust  [M] Mute";
            } else {
                left_info = format_mmss(static_cast<int>(preview_sec)) + " / " +
                            (total_sec > 1.0 ? format_mmss(static_cast<int>(total_sec)) : "LIVE");
                if (pending_seek_delta != 0) {
                    left_info += "   (seeking " + std::string(pending_seek_delta > 0 ? "+" : "") +
                                 std::to_string(pending_seek_delta) + "s...)";
                }
                right_info = is_paused ? "[Space] Resume  [V] Switch Mode" : "[Space] Pause  [←/→] ±5s  [V] Mode";
            }

            goto_xy(y + 3, bar_x);
            append_bg(ui, bgR, bgG, bgB);
            append_fg(ui, txtR, txtG, txtB);
            ui.append("\x1b[1m" + left_info + "\x1b[0m");

            int rx = bar_x + bar_w - static_cast<int>(utf8_char_count(right_info));
            if (rx > bar_x + static_cast<int>(utf8_char_count(left_info)) + 2) {
                goto_xy(y + 3, rx);
                append_bg(ui, bgR, bgG, bgB);
                append_fg(ui, blend_u8(bgR, 140, a), blend_u8(bgG, 155, a), blend_u8(bgB, 180, a));
                ui.append(right_info + "\x1b[0m");
            }
        }
    }

    // ---------------- 2. SIDE ±5s SEEK ANIMATION ----------------
    if (hud.seek_active(now)) {
        float a = PlaybackHud::calc_fade(now, hud.seek_until);
        bool is_fwd = (hud.seek_side > 0);
        auto anim_ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - hud.seek_start).count();
        int phase = static_cast<int>((anim_ms / 85) % 3);

        uint8_t accR = blend_u8(bgR, is_fwd ? 0 : 255, a);
        uint8_t accG = blend_u8(bgG, is_fwd ? 235 : 175, a);
        uint8_t accB = blend_u8(bgB, is_fwd ? 255 : 70, a);

        uint8_t hiR = blend_u8(bgR, 248, a);
        uint8_t hiG = blend_u8(bgG, 250, a);
        uint8_t hiB = blend_u8(bgB, 255, a);

        std::string sec_txt = (hud.seek_accum_sec > 0 ? "+" : "") + std::to_string(hud.seek_accum_sec) + "s";

        const char* fwd_waves[3] = {"»  ", "»» ", "»»»"};
        const char* bwd_waves[3] = {"  «", " ««", "«««"};
        std::string wave = is_fwd ? fwd_waves[phase] : bwd_waves[phase];

        if (tier == 1) {
            std::string badge = is_fwd ? (" " + sec_txt + " " + wave + " ") : (" " + wave + " " + sec_txt + " ");
            int badge_w = static_cast<int>(sec_txt.size()) + 6;
            int x = is_fwd ? std::max(1, cols - badge_w - 1) : 2;
            int y = std::clamp(rows / 2, 1, std::max(1, bottom_top_y - 2));

            goto_xy(y, x);
            append_bg(ui, accR, accG, accB);
            append_fg(ui, 12, 16, 24);
            ui.append("\x1b[1m" + badge + "\x1b[0m");

        } else if (tier == 2) {
            int box_w = 16;
            int box_h = 3;
            int x = is_fwd ? std::max(1, cols - box_w - 2) : 3;
            int y = std::clamp((rows - box_h) / 2, 1, std::max(1, bottom_top_y - box_h - 1));

            goto_xy(y, x);
            append_bg(ui, bgR, bgG, bgB); append_fg(ui, accR, accG, accB);
            ui.append("╭" + repeat_str("─", box_w - 2) + "╮\x1b[0m");

            goto_xy(y + 1, x);
            append_bg(ui, bgR, bgG, bgB); append_fg(ui, accR, accG, accB);
            ui.append("│" + std::string(static_cast<size_t>(box_w - 2), ' ') + "│\x1b[0m");

            goto_xy(y + 2, x);
            append_bg(ui, bgR, bgG, bgB); append_fg(ui, accR, accG, accB);
            ui.append("╰" + repeat_str("─", box_w - 2) + "╯\x1b[0m");

            std::string inner = is_fwd ? (sec_txt + "  " + wave) : (wave + "  " + sec_txt);
            int inner_vis = static_cast<int>(sec_txt.size()) + 5;
            int pad = std::max(0, (box_w - 2 - inner_vis) / 2);

            goto_xy(y + 1, x + 1 + pad);
            append_bg(ui, bgR, bgG, bgB);
            append_fg(ui, hiR, hiG, hiB);
            ui.append("\x1b[1m" + inner + "\x1b[0m");

        } else {
            int box_w = 24;
            int box_h = 5;
            int x = is_fwd ? std::max(1, cols - box_w - 4) : 5;
            int y = std::clamp((rows - box_h) / 2, 1, std::max(1, bottom_top_y - box_h - 1));

            goto_xy(y, x);
            append_bg(ui, bgR, bgG, bgB); append_fg(ui, accR, accG, accB);
            ui.append("╭" + repeat_str("─", box_w - 2) + "╮\x1b[0m");

            for (int r = 1; r <= 3; ++r) {
                goto_xy(y + r, x);
                append_bg(ui, bgR, bgG, bgB); append_fg(ui, accR, accG, accB);
                ui.append("│" + std::string(static_cast<size_t>(box_w - 2), ' ') + "│\x1b[0m");
            }

            goto_xy(y + 4, x);
            append_bg(ui, bgR, bgG, bgB); append_fg(ui, accR, accG, accB);
            ui.append("╰" + repeat_str("─", box_w - 2) + "╯\x1b[0m");

            const char* big_fwd[3] = {"»  ›  ", " »  »»", "»»  »»"};
            const char* big_bwd[3] = {"  ‹  «", "««  « ", "««  ««"};
            std::string big_wave = is_fwd ? big_fwd[phase] : big_bwd[phase];
            int wpad = (box_w - 2 - 6) / 2;

            goto_xy(y + 1, x + 1 + wpad);
            append_bg(ui, bgR, bgG, bgB); append_fg(ui, accR, accG, accB);
            ui.append("\x1b[1m" + big_wave + "\x1b[0m");

            goto_xy(y + 3, x + 1 + wpad);
            append_bg(ui, bgR, bgG, bgB); append_fg(ui, accR, accG, accB);
            ui.append("\x1b[1m" + big_wave + "\x1b[0m");

            std::string center = "  " + sec_txt + "  ";
            int cpad = std::max(0, (box_w - 2 - static_cast<int>(center.size())) / 2);
            goto_xy(y + 2, x + 1 + cpad);
            append_bg(ui, hiR, hiG, hiB);
            append_fg(ui, 12, 16, 24);
            ui.append("\x1b[1m" + center + "\x1b[0m");
        }
    }
}

void draw_animated_loader(const std::string& stage, const std::string& title,
                          const std::string& subtitle, const std::string& hint,
                          bool music_theme, std::chrono::steady_clock::time_point since_tp) {
    TermSize ts = get_term_size();
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                  std::chrono::steady_clock::now() - since_tp).count();

    static const char* kSpin[] = {"⠋", "⠙", "⠹", "⠸", "⠼", "⠴", "⠦", "⠧", "⠇", "⠏"};
    int spin_idx = static_cast<int>((ms / 75) % 10);

    int box_w = std::clamp(ts.cols - 8, 42, 76);
    int inner_w = box_w - 4;
    int bar_w = std::max(18, inner_w - 8);
    int wave_span = std::max(4, bar_w / 4);
    int wave_pos = static_cast<int>((ms / 45) % (bar_w + wave_span)) - wave_span;

    int x = std::max(1, (ts.cols - box_w) / 2 + 1);
    int y = std::max(2, (ts.rows - 8) / 2);

    uint8_t acR = music_theme ? 255 : 0;
    uint8_t acG = music_theme ? 85 : 229;
    uint8_t acB = music_theme ? 165 : 255;

    auto goto_xy = [&](std::string& s, int r, int c) {
        s.append("\x1b[" + std::to_string(r) + ";" + std::to_string(c) + "H");
    };

    char sec_buf[24];
    std::snprintf(sec_buf, sizeof(sec_buf), "%.1fs", ms / 1000.0);

    std::string ui;
    ui.reserve(4096);
    ui.append("\x1b[?2026h\x1b[2J");

    goto_xy(ui, y, x);
    append_bg(ui, 16, 20, 32); append_fg(ui, acR, acG, acB);
    ui.append("╭" + repeat_str("─", box_w - 2) + "╮\x1b[0m");

    for (int r = 1; r <= 6; ++r) {
        goto_xy(ui, y + r, x);
        append_bg(ui, 16, 20, 32); append_fg(ui, acR, acG, acB);
        ui.append("│" + std::string(static_cast<size_t>(box_w - 2), ' ') + "│\x1b[0m");
    }

    goto_xy(ui, y + 7, x);
    append_bg(ui, 16, 20, 32); append_fg(ui, acR, acG, acB);
    ui.append("╰" + repeat_str("─", box_w - 2) + "╯\x1b[0m");

    // Stage + spinner + elapsed time.
    goto_xy(ui, y + 1, x + 2);
    append_bg(ui, 16, 20, 32); append_fg(ui, acR, acG, acB);
    ui.append("\x1b[1m" + std::string(kSpin[spin_idx]) + "  " + utf8_truncate(stage, inner_w - 12) + "\x1b[0m");

    goto_xy(ui, y + 1, x + box_w - 2 - static_cast<int>(std::strlen(sec_buf)));
    append_bg(ui, 16, 20, 32); append_fg(ui, 135, 150, 175);
    ui.append(sec_buf);
    ui.append("\x1b[0m");

    // Title & subtitle.
    goto_xy(ui, y + 3, x + 2);
    append_bg(ui, 16, 20, 32); append_fg(ui, 245, 248, 255);
    ui.append("\x1b[1m" + utf8_truncate(title, inner_w) + "\x1b[0m");

    goto_xy(ui, y + 4, x + 2);
    append_bg(ui, 16, 20, 32); append_fg(ui, 145, 160, 185);
    ui.append(utf8_truncate(subtitle, inner_w) + "\x1b[0m");

    // Sliding neon loading bar.
    goto_xy(ui, y + 5, x + 2);
    for (int i = 0; i < bar_w; ++i) {
        int d = i - wave_pos;
        if (d >= 0 && d < wave_span) {
            float k = 1.0f - std::abs((d + 0.5f) / wave_span - 0.5f) * 1.6f;
            uint8_t r = blend_u8(acR, 255, std::clamp(k, 0.0f, 1.0f));
            uint8_t g = blend_u8(acG, 255, std::clamp(k, 0.0f, 1.0f));
            uint8_t b = blend_u8(acB, 255, std::clamp(k, 0.0f, 1.0f));
            append_bg(ui, r, g, b);
            ui.push_back(' ');
        } else {
            append_bg(ui, 36, 44, 62);
            ui.push_back(' ');
        }
    }
    ui.append("\x1b[0m");

    // Bottom hint.
    goto_xy(ui, y + 6, x + 2);
    append_bg(ui, 16, 20, 32); append_fg(ui, 115, 130, 155);
    ui.append(utf8_truncate(hint, inner_w) + "\x1b[0m\x1b[?2026l");

    std::fwrite(ui.data(), 1, ui.size(), stdout);
    std::fflush(stdout);
}
