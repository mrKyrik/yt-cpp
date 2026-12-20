#include "queue.hpp"
#include "prefetch.hpp"
#include "utils.hpp"
#include "winhttp_wic.hpp"

#include <algorithm>
#include <utility>

void QueueUiState::clamp(const PlaybackContext& ctx) {
    if (ctx.queue.empty()) {
        cursor_idx = 0;
        move_mode = false;
        return;
    }
    cursor_idx = std::clamp(cursor_idx, 0, static_cast<int>(ctx.queue.size()) - 1);
}

void QueueUiState::sync_on_open(const PlaybackContext& ctx) {
    cursor_idx = ctx.playing_idx;
    move_mode = false;
    clamp(ctx);
}

void QueueUiState::move_item(PlaybackContext& ctx, int dir) {
    if (ctx.queue.size() < 2) return;
    int target = cursor_idx + dir;
    if (target < 0 || target >= static_cast<int>(ctx.queue.size())) return;

    std::swap(ctx.queue[cursor_idx], ctx.queue[target]);
    if (ctx.playing_idx == cursor_idx) ctx.playing_idx = target;
    else if (ctx.playing_idx == target) ctx.playing_idx = cursor_idx;
    cursor_idx = target;
}

bool QueueUiState::handle_action(PlaybackAction act, PlaybackContext& ctx, PlayResult& out_res, bool& queue_mutated) {
    queue_mutated = false;
    clamp(ctx);
    if (ctx.queue.empty()) return false;

    if (act == PlaybackAction::QueueUp) {
        if (move_mode) {
            move_item(ctx, -1);
            queue_mutated = true;
        } else if (cursor_idx > 0) {
            cursor_idx--;
        }
    } else if (act == PlaybackAction::QueueDown) {
        if (move_mode) {
            move_item(ctx, +1);
            queue_mutated = true;
        } else if (cursor_idx + 1 < static_cast<int>(ctx.queue.size())) {
            cursor_idx++;
        }
    } else if (act == PlaybackAction::QueueMoveUp) {
        move_item(ctx, -1);
        queue_mutated = true;
    } else if (act == PlaybackAction::QueueMoveDown) {
        move_item(ctx, +1);
        queue_mutated = true;
    } else if (act == PlaybackAction::QueueMoveToggle) {
        move_mode = !move_mode;
    } else if (act == PlaybackAction::QueueJump) {
        if (move_mode) {
            move_mode = false;
        } else {
            if (cursor_idx == ctx.playing_idx) {
                ctx.queue_open = false;
            } else {
                ctx.jump_to_idx = cursor_idx;
                out_res = PlayResult::JumpTo;
                return true;
            }
        }
    } else if (act == PlaybackAction::QueueRemove) {
        move_mode = false;
        int rem = cursor_idx;
        ctx.queue.erase(ctx.queue.begin() + rem);
        queue_mutated = true;

        if (ctx.queue.empty()) {
            out_res = PlayResult::Stopped;
            return true;
        }
        if (rem < ctx.playing_idx) {
            ctx.playing_idx--;
            clamp(ctx);
        } else if (rem == ctx.playing_idx) {
            int next_i = std::min(rem, static_cast<int>(ctx.queue.size()) - 1);
            ctx.jump_to_idx = next_i;
            cursor_idx = next_i;
            out_res = PlayResult::JumpTo;
            return true;
        } else {
            clamp(ctx);
        }
    }
    return false;
}

void trigger_upcoming_prefetches(const AuthConfig& auth, const PlaybackContext& ctx,
                                 bool audio_only, double cur_sec, double total_sec) {
    if (ctx.queue.empty()) return;
    int next1 = ctx.playing_idx + 1;
    if (next1 < static_cast<int>(ctx.queue.size())) {
        g_prefetch.prefetch(auth, ctx.queue[next1], audio_only);
    }

    // In the final 30 seconds (or for short/live tracks), prefetch track +2 as well.
    bool want_next2 = false;
    if (total_sec > 30.0) {
        want_next2 = ((total_sec - cur_sec) <= 30.0);
    } else if (total_sec > 1.0) {
        want_next2 = (cur_sec >= 3.0);
    } else {
        want_next2 = (cur_sec >= 15.0);
    }

    int next2 = ctx.playing_idx + 2;
    if (want_next2 && next2 < static_cast<int>(ctx.queue.size())) {
        g_prefetch.prefetch(auth, ctx.queue[next2], audio_only);
    }
}

void draw_queue_overlay(std::string& ui, int cols, int rows,
                        const PlaybackContext& ctx, const QueueUiState& qstate,
                        bool audio_only_mode) {
    if (ctx.queue.empty() || cols < 36 || rows < 12) return;

    const uint8_t bgR = 14, bgG = 18, bgB = 28;
    const int top_r = 2;
    const int bot_r = std::max(top_r + 8, rows - 1);
    const int panel_h = bot_r - top_r + 1;

    // Choose cover-art mode or compact text mode based on terminal dimensions.
    const bool cover_mode = (cols >= 92 && panel_h >= 20);
    const int panel_w = cover_mode
                            ? std::clamp((cols * 46) / 100, 44, 78)
                            : std::clamp(cols - 4, 34, 68);
    const int panel_x = cover_mode
                            ? std::max(1, cols - panel_w)
                            : std::max(1, (cols - panel_w) / 2 + 1);
    const int inner_w = panel_w - 4;

    auto goto_xy = [&](int r, int c) {
        ui.append("\x1b[" + std::to_string(r) + ";" + std::to_string(c) + "H");
    };

    std::string header_txt = qstate.move_mode
                                 ? " ★ MOVE MODE (↑/↓ Move, T Drop) "
                                 : (" ♫ QUEUE (" + std::to_string(ctx.playing_idx + 1) + "/" +
                                    std::to_string(ctx.queue.size()) + ") ");
    int header_vis = static_cast<int>(utf8_char_count(header_txt));

    goto_xy(top_r, panel_x);
    append_bg(ui, bgR, bgG, bgB);
    append_fg(ui, qstate.move_mode ? 255 : 0, qstate.move_mode ? 205 : 229, qstate.move_mode ? 80 : 255);
    ui.append("╭─\x1b[1m" + header_txt + "\x1b[0m");
    append_bg(ui, bgR, bgG, bgB);
    append_fg(ui, qstate.move_mode ? 255 : 70, qstate.move_mode ? 205 : 95, qstate.move_mode ? 80 : 130);
    ui.append(repeat_str("─", std::max(0, panel_w - header_vis - 3)) + "╮\x1b[0m");

    for (int r = top_r + 1; r < bot_r; ++r) {
        goto_xy(r, panel_x);
        append_bg(ui, bgR, bgG, bgB);
        append_fg(ui, 70, 95, 130);
        ui.append("│" + std::string(static_cast<size_t>(panel_w - 2), ' ') + "│\x1b[0m");
    }

    goto_xy(bot_r, panel_x);
    append_bg(ui, bgR, bgG, bgB);
    append_fg(ui, 70, 95, 130);
    ui.append("╰" + repeat_str("─", panel_w - 2) + "╯\x1b[0m");

    // Bottom shortcut hint bar (last 2 rows inside the panel).
    int footer_r = bot_r - 1;
    int sep_r = bot_r - 2;
    goto_xy(sep_r, panel_x + 1);
    append_bg(ui, bgR, bgG, bgB);
    append_fg(ui, 50, 62, 85);
    ui.append(repeat_str("─", panel_w - 2) + "\x1b[0m");

    std::string cmd_help = qstate.move_mode
                               ? "[↑/↓] Move  [T/Enter] Drop  [ESC] Close"
                               : "[↑/↓] Nav [Enter] Jump [+] Add [G] Radio [T] Move [X] Del [L] Close";
    goto_xy(footer_r, panel_x + 2);
    append_bg(ui, bgR, bgG, bgB);
    append_fg(ui, qstate.move_mode ? 255 : 135, qstate.move_mode ? 210 : 150, qstate.move_mode ? 95 : 175);
    ui.append(utf8_truncate(cmd_help, inner_w) + "\x1b[0m");

    // Display window: 1 previous track + selected track + as many upcoming tracks as fit.
    int start_i = std::max(0, qstate.cursor_idx - 1);
    int cur_r = top_r + 1;
    int max_r = sep_r - 1;

    if (!cover_mode) {
        // --- COMPACT TEXT MODE ---
        for (int i = start_i; i < static_cast<int>(ctx.queue.size()) && cur_r <= max_r; ++i, ++cur_r) {
            const auto& v = ctx.queue[i];
            bool is_playing = (i == ctx.playing_idx);
            bool is_focused = (i == qstate.cursor_idx);
            bool ready = g_prefetch.is_ready(v.id, audio_only_mode);

            uint8_t rowBgR = bgR, rowBgG = bgG, rowBgB = bgB;
            if (is_focused) {
                if (qstate.move_mode) { rowBgR = 64; rowBgG = 50; rowBgB = 18; }
                else { rowBgR = 32; rowBgG = 44; rowBgB = 68; }
            }

            goto_xy(cur_r, panel_x + 1);
            append_bg(ui, rowBgR, rowBgG, rowBgB);
            ui.append(std::string(static_cast<size_t>(panel_w - 2), ' '));

            goto_xy(cur_r, panel_x + 2);
            append_bg(ui, rowBgR, rowBgG, rowBgB);

            std::string prefix = is_playing ? "▶ " : (is_focused ? "▌ " : "  ");
            std::string badge = ready && !is_playing ? "⚡" : "";
            std::string num = (i + 1 < 10 ? "0" : "") + std::to_string(i + 1) + " ";

            if (is_playing) {
                append_fg(ui, 0, 245, 185);
                ui.append("\x1b[1m" + prefix + num + utf8_truncate(v.title, std::max(10, inner_w - 14)) + "\x1b[0m");
            } else if (is_focused) {
                append_fg(ui, qstate.move_mode ? 255 : 245, qstate.move_mode ? 225 : 248, qstate.move_mode ? 120 : 255);
                ui.append("\x1b[1m" + prefix + num + utf8_truncate(v.title, std::max(10, inner_w - 14)) + "\x1b[0m");
            } else {
                append_fg(ui, 155, 165, 185);
                ui.append(prefix + num + utf8_truncate(v.title, std::max(10, inner_w - 14)) + "\x1b[0m");
            }

            std::string dur_s = badge + "[" + utf8_truncate(v.duration, 6) + "]";
            int dur_vis = static_cast<int>(utf8_char_count(dur_s));
            goto_xy(cur_r, panel_x + panel_w - 2 - dur_vis);
            append_bg(ui, rowBgR, rowBgG, rowBgB);
            append_fg(ui, is_playing ? 0 : 120, is_playing ? 235 : 135, is_playing ? 185 : 160);
            ui.append(dur_s + "\x1b[0m");
        }
        return;
    }

    // --- COVER-ART MODE (with GDI big title on high-resolution terminals) ---
    const bool hires_gdi = (cols >= 155 && panel_h >= 34);
    const int cover_w = hires_gdi ? 24 : ((panel_w >= 58) ? 16 : 12);
    const int cover_h = hires_gdi ? 8  : ((panel_w >= 58) ? 5  : 4);

    for (int i = start_i; i < static_cast<int>(ctx.queue.size()); ++i) {
        const auto& v = ctx.queue[i];
        bool is_playing = (i == ctx.playing_idx);
        bool is_focused = (i == qstate.cursor_idx);
        bool ready = g_prefetch.is_ready(v.id, audio_only_mode);

        // The currently playing card has a highlighted border, taking +2 rows.
        int card_h = is_playing ? (cover_h + 2) : cover_h;
        if (cur_r + card_h - 1 > max_r) break;

        uint8_t cardBgR = bgR, cardBgG = bgG, cardBgB = bgB;
        if (is_focused && qstate.move_mode) {
            cardBgR = 46; cardBgG = 38; cardBgB = 18;
        } else if (is_focused) {
            cardBgR = 24; cardBgG = 32; cardBgB = 48;
        }

        int content_r = cur_r;
        int content_x = panel_x + 2;
        int content_w = inner_w;

        if (is_playing) {
            uint8_t frR = qstate.move_mode && is_focused ? 255 : 0;
            uint8_t frG = qstate.move_mode && is_focused ? 210 : 235;
            uint8_t frB = qstate.move_mode && is_focused ? 85 : 210;

            std::string ptag = " ▶ PLAYING ";
            int ptag_vis = static_cast<int>(utf8_char_count(ptag));

            goto_xy(cur_r, panel_x + 2);
            append_bg(ui, cardBgR, cardBgG, cardBgB); append_fg(ui, frR, frG, frB);
            ui.append("╭─\x1b[1m" + ptag + "\x1b[0m");
            append_bg(ui, cardBgR, cardBgG, cardBgB); append_fg(ui, frR, frG, frB);
            ui.append(repeat_str("─", std::max(0, inner_w - ptag_vis - 3)) + "╮\x1b[0m");

            for (int r = 1; r <= cover_h; ++r) {
                goto_xy(cur_r + r, panel_x + 2);
                append_bg(ui, cardBgR, cardBgG, cardBgB); append_fg(ui, frR, frG, frB);
                ui.append("│" + std::string(static_cast<size_t>(inner_w - 2), ' ') + "│\x1b[0m");
            }

            goto_xy(cur_r + cover_h + 1, panel_x + 2);
            append_bg(ui, cardBgR, cardBgG, cardBgB); append_fg(ui, frR, frG, frB);
            ui.append("╰" + repeat_str("─", inner_w - 2) + "╯\x1b[0m");

            content_r = cur_r + 1;
            content_x = panel_x + 4;
            content_w = inner_w - 4;
        } else if (is_focused) {
            for (int r = 0; r < cover_h; ++r) {
                goto_xy(cur_r + r, panel_x + 2);
                append_bg(ui, cardBgR, cardBgG, cardBgB);
                append_fg(ui, 255, qstate.move_mode ? 210 : 90, qstate.move_mode ? 80 : 175);
                ui.append("▌" + std::string(static_cast<size_t>(inner_w - 1), ' ') + "\x1b[0m");
            }
            content_x = panel_x + 4;
            content_w = inner_w - 3;
        }

        // Focused cover is full size & 100% brightness; others are cropped 1px & 10% dimmed.
        bool crop_dim = !is_focused;
        float br = crop_dim ? 0.90f : 1.0f;
        std::string img_url = v.preview_image_url();
        std::vector<std::string> art;
        int st = -1;
        if (!img_url.empty()) {
            st = g_thumbs.get_or_request(v.id, img_url, cover_w, cover_h, art, br, crop_dim,
                                         cardBgR, cardBgG, cardBgB);
        }

        if (st == 1 && !art.empty()) {
            for (int r = 0; r < cover_h && r < static_cast<int>(art.size()); ++r) {
                goto_xy(content_r + r, content_x);
                ui.append(art[r]);
            }
        } else {
            int pad = crop_dim ? 1 : 0;
            for (int r = 0; r < cover_h; ++r) {
                goto_xy(content_r + r, content_x + pad);
                append_bg(ui, crop_dim ? 26 : 36, crop_dim ? 32 : 44, crop_dim ? 44 : 60);
                append_fg(ui, 120, 135, 160);
                std::string ph(static_cast<size_t>(std::max(2, cover_w - pad * 2)), ' ');
                if (r == cover_h / 2 && ph.size() >= 3) ph[ph.size() / 2] = '~';
                ui.append(ph + "\x1b[0m");
            }
        }

        int tx = content_x + cover_w + 2;
        int tw = std::max(8, content_w - cover_w - 3);

        // Row 0: index + state tag.
        std::string role;
        if (is_focused && qstate.move_mode) role = "★ MOVING";
        else if (is_playing) role = "NOW PLAYING";
        else if (i < qstate.cursor_idx) role = "PREV";
        else if (is_focused) role = "SELECTED";
        else role = "UP NEXT";
        if (ready && !is_playing) role += "  ⚡READY";

        std::string idx_tag = (i + 1 < 10 ? "0" : "") + std::to_string(i + 1) + " • " + role;
        goto_xy(content_r, tx);
        append_bg(ui, cardBgR, cardBgG, cardBgB);
        if (is_focused && qstate.move_mode) append_fg(ui, 255, 215, 90);
        else if (is_playing) append_fg(ui, 0, 240, 210);
        else if (is_focused) append_fg(ui, 255, 110, 185);
        else append_fg(ui, 115, 130, 155);
        ui.append("\x1b[1m" + utf8_truncate(idx_tag, tw) + "\x1b[0m");

        // Rows 1-2: track title.
        int tr = content_r + 1;
        if (hires_gdi && is_focused && cover_h >= 6) {
            auto big = render_gdi_big_text(v.title, tw, 3, 248, 250, 255, cardBgR, cardBgG, cardBgB);
            for (const auto& bl : big) {
                if (tr >= content_r + cover_h - 1) break;
                goto_xy(tr++, tx);
                ui.append(bl);
            }
        } else {
            auto wrapped = utf8_wrap(v.title, static_cast<size_t>(tw), (cover_h >= 5) ? 2 : 1);
            for (const auto& line : wrapped) {
                goto_xy(tr++, tx);
                append_bg(ui, cardBgR, cardBgG, cardBgB);
                if (is_focused) {
                    append_fg(ui, 248, 250, 255);
                    ui.append("\x1b[1m" + line + "\x1b[0m");
                } else {
                    append_fg(ui, 185, 192, 208);
                    ui.append(line + "\x1b[0m");
                }
            }
        }

        // Bottom row: channel + duration.
        int meta_r = content_r + cover_h - 1;
        if (meta_r >= tr) {
            std::string meta = utf8_truncate(v.channel, std::max(6, tw - 9)) + " [" + v.duration + "]";
            goto_xy(meta_r, tx);
            append_bg(ui, cardBgR, cardBgG, cardBgB);
            append_fg(ui, is_focused ? 145 : 105, is_focused ? 165 : 118, is_focused ? 195 : 140);
            ui.append(utf8_truncate(meta, tw) + "\x1b[0m");
        }

        cur_r += card_h + 1;
    }
}
