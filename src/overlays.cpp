#include "overlays.hpp"
#include "cli.hpp"
#include "input_hud.hpp"
#include "utils.hpp"
#include "ytdlp_worker.hpp"

#include <shellapi.h>

#include <algorithm>
#include <cstdio>
#include <sstream>
#include <utility>

namespace {

void draw_panel_box(std::string& ui, int x, int y, int w, int h,
                    uint8_t bgR, uint8_t bgG, uint8_t bgB,
                    uint8_t brR, uint8_t brG, uint8_t brB,
                    const std::string& tag, uint8_t tagR, uint8_t tagG, uint8_t tagB) {
    auto goto_xy = [&](int r, int c) {
        ui.append("\x1b[" + std::to_string(r) + ";" + std::to_string(c) + "H");
    };
    int tag_vis = static_cast<int>(utf8_char_count(tag));
    goto_xy(y, x);
    append_bg(ui, bgR, bgG, bgB); append_fg(ui, brR, brG, brB);
    ui.append("╭─");
    append_fg(ui, tagR, tagG, tagB);
    ui.append("\x1b[1m" + tag + "\x1b[0m");
    append_bg(ui, bgR, bgG, bgB); append_fg(ui, brR, brG, brB);
    ui.append(repeat_str("─", std::max(0, w - tag_vis - 3)) + "╮\x1b[0m");

    for (int r = 1; r < h - 1; ++r) {
        goto_xy(y + r, x);
        append_bg(ui, bgR, bgG, bgB); append_fg(ui, brR, brG, brB);
        ui.append("│" + std::string(static_cast<size_t>(std::max(0, w - 2)), ' ') + "│\x1b[0m");
    }

    goto_xy(y + h - 1, x);
    append_bg(ui, bgR, bgG, bgB); append_fg(ui, brR, brG, brB);
    ui.append("╰" + repeat_str("─", std::max(0, w - 2)) + "╯\x1b[0m");
}

std::vector<std::string> wrap_multiline_text(const std::string& text, size_t width) {
    std::vector<std::string> out;
    if (width < 6) return out;
    std::istringstream iss(text);
    std::string para;
    while (std::getline(iss, para)) {
        if (!para.empty() && para.back() == '\r') para.pop_back();
        if (para.empty()) {
            out.push_back("");
            continue;
        }
        auto wrapped = utf8_wrap(para, width, 64);
        for (auto& l : wrapped) out.push_back(std::move(l));
    }
    return out;
}

DWORD WINAPI add_queue_search_proc(LPVOID param) {
    auto* sp = static_cast<std::shared_ptr<AddQueueSearchJob>*>(param);
    auto job = *sp;
    delete sp;

    if (job->is_url) {
        TargetInfo ti = classify_input_target(job->query);
        VideoItem item;
        if (ti.valid && fetch_video_metadata(job->auth, ti.url, item, job->err)) {
            job->results.push_back(std::move(item));
        } else if (job->err.empty()) {
            job->err = "Could not load URL metadata.";
        }
    } else {
        auto items = fetch_videos_single(job->auth, "ytsearch12:" + job->query, 12, job->err);
        for (auto& v : items) {
            if (!v.is_playlist) job->results.push_back(std::move(v));
        }
        if (job->results.empty() && job->err.empty()) {
            job->err = "No videos found.";
        }
    }
    job->done = true;
    return 0;
}

} // namespace

void open_url_in_browser(const std::string& url) {
    if (url.empty()) return;
    std::wstring wurl = utf8_to_wide(url);
    ShellExecuteW(nullptr, L"open", wurl.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void ToastBanner::show(const std::string& msg, int ms) {
    text = msg;
    until = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
}

bool ToastBanner::active(std::chrono::steady_clock::time_point now) const {
    return !text.empty() && now < until;
}

void draw_toast(std::string& ui, int cols, const ToastBanner& toast, std::chrono::steady_clock::time_point now) {
    if (!toast.active(now) || cols < 24) return;
    std::string msg = " " + utf8_truncate(toast.text, static_cast<size_t>(std::max(10, cols - 6))) + " ";
    int vis = static_cast<int>(utf8_char_count(msg));
    int x = std::max(1, cols - vis - 2);
    ui.append("\x1b[2;" + std::to_string(x) + "H");
    append_bg(ui, 26, 56, 68);
    append_fg(ui, 125, 250, 225);
    ui.append("\x1b[1m" + msg + "\x1b[0m");
}

// ---------- [I] Pop-up Info Overlay ----------

void InfoOverlayState::open_for(const VideoItem& item, const AuthConfig& auth) {
    target = item;
    open = true;
    focus_actions = false;
    action_idx = 0;
    desc_scroll = 0;
    g_track_info.request(auth, item);
}

InfoOverlayCmd InfoOverlayState::handle_key(int key, const TrackMetrics& m,
                                            std::string& out_nav_target, std::string& out_nav_label) {
    out_nav_target.clear();
    out_nav_label.clear();
    constexpr int kNumActions = 5;

    if (key == 27 || key == 'i' || key == 'I' || key == 'q' || key == 'Q') {
        open = false;
        return InfoOverlayCmd::Closed;
    }
    if (key == '\t') {
        focus_actions = !focus_actions;
        return InfoOverlayCmd::None;
    }

    if (!focus_actions) {
        if (key == 1001 || key == 'w' || key == 'W') {
            desc_scroll = std::max(0, desc_scroll - 1);
        } else if (key == 1002 || key == 's' || key == 'S') {
            desc_scroll++;
        } else if (key == 1005) { // PgUp
            desc_scroll = std::max(0, desc_scroll - 6);
        } else if (key == 1006) { // PgDn
            desc_scroll += 6;
        } else if (key == 13) {
            focus_actions = true;
        }
        return InfoOverlayCmd::None;
    }

    // Actions focused.
    if (key == 1001 || key == 'w' || key == 'W' || key == 1003) {
        action_idx = (action_idx - 1 + kNumActions) % kNumActions;
        return InfoOverlayCmd::None;
    }
    if (key == 1002 || key == 's' || key == 'S' || key == 1004) {
        action_idx = (action_idx + 1) % kNumActions;
        return InfoOverlayCmd::None;
    }
    if (key == 13) {
        switch (action_idx) {
            case 0: // Open Channel
                if (!m.channel_url.empty()) {
                    out_nav_target = m.channel_url;
                    out_nav_label = "Channel: " + (!m.channel.empty() ? m.channel : target.channel);
                } else {
                    std::string ch = !m.artist.empty() ? m.artist : (!m.channel.empty() ? m.channel : target.channel);
                    out_nav_target = "ytsearch30:" + ch;
                    out_nav_label = "Artist: " + ch;
                }
                open = false;
                return InfoOverlayCmd::OpenChannel;
            case 1: { // Open Album
                std::string artist = !m.artist.empty() ? m.artist : (!m.channel.empty() ? m.channel : target.channel);
                std::string q = !m.album.empty() ? (artist + " " + m.album + " full album")
                                                 : (artist + " " + target.title);
                out_nav_target = "ytsearch30:" + q;
                out_nav_label = !m.album.empty() ? ("Album: " + m.album) : ("Related: " + artist);
                open = false;
                return InfoOverlayCmd::OpenAlbum;
            }
            case 2: // Start Radio
                open = false;
                return InfoOverlayCmd::StartRadio;
            case 3: // Download
                open = false;
                return InfoOverlayCmd::Download;
            case 4: // Open in Browser
                open_url_in_browser(target.url());
                return InfoOverlayCmd::OpenInBrowser;
        }
    }
    return InfoOverlayCmd::None;
}

void draw_info_overlay(std::string& ui, int cols, int rows,
                       const InfoOverlayState& state,
                       const TrackMetrics& m, bool meta_loading) {
    if (!state.open || cols < 46 || rows < 16) return;

    const int pw = std::clamp(cols - 6, 48, 108);
    const int ph = std::clamp(rows - 4, 15, 34);
    const int x = std::max(1, (cols - pw) / 2 + 1);
    const int y = std::max(2, (rows - ph) / 2 + 1);
    const int inner_w = pw - 4;

    const uint8_t bgR = 14, bgG = 18, bgB = 30;
    const uint8_t brR = 0, brG = 215, brB = 245;

    draw_panel_box(ui, x, y, pw, ph, bgR, bgG, bgB, brR, brG, brB, " ℹ TRACK INFO ", 0, 235, 255);

    auto goto_xy = [&](int r, int c) {
        ui.append("\x1b[" + std::to_string(r) + ";" + std::to_string(c) + "H");
    };

    int r = y + 1;
    // Title & artist/album header
    goto_xy(r++, x + 2);
    append_bg(ui, bgR, bgG, bgB); append_fg(ui, 250, 252, 255);
    ui.append("\x1b[1m" + utf8_truncate(!m.track.empty() ? m.track : state.target.title, static_cast<size_t>(inner_w)) + "\x1b[0m");

    std::string sub = !m.artist.empty() ? m.artist : (!m.channel.empty() ? m.channel : state.target.channel);
    if (!m.sub_count.empty()) sub += " (" + format_compact_count(m.sub_count) + " subs)";
    if (!m.album.empty()) sub += "  •  Album: " + m.album;
    if (!m.release_year.empty()) sub += " (" + m.release_year + ")";
    goto_xy(r++, x + 2);
    append_bg(ui, bgR, bgG, bgB); append_fg(ui, 0, 225, 255);
    ui.append(utf8_truncate(sub, static_cast<size_t>(inner_w)) + "\x1b[0m");

    // Metrics summary row
    std::string mets;
    if (meta_loading) {
        mets = "Loading full metadata & description...";
    } else {
        mets = "Views: " + (m.view_count.empty() ? "—" : format_compact_count(m.view_count)) +
               "  •  Likes: " + (m.like_count.empty() ? "—" : format_compact_count(m.like_count)) +
               "  •  Comments: " + (m.comment_count.empty() ? "—" : format_compact_count(m.comment_count)) +
               "  •  Date: " + (m.upload_date.empty() ? "—" : format_upload_date(m.upload_date));
    }
    goto_xy(r++, x + 2);
    append_bg(ui, bgR, bgG, bgB); append_fg(ui, 195, 205, 225);
    ui.append(utf8_truncate(mets, static_cast<size_t>(inner_w)) + "\x1b[0m");

    // URL row
    goto_xy(r++, x + 2);
    append_bg(ui, bgR, bgG, bgB); append_fg(ui, 120, 138, 168);
    ui.append(utf8_truncate(state.target.url(), static_cast<size_t>(inner_w)) + "\x1b[0m");

    // Divider
    goto_xy(r++, x + 1);
    append_bg(ui, bgR, bgG, bgB); append_fg(ui, 48, 62, 88);
    ui.append(repeat_str("─", pw - 2) + "\x1b[0m");

    // Reserve bottom rows for Actions bar + footer
    int footer_r = y + ph - 2;
    int act_sep_r = footer_r - 3;
    int desc_end_r = act_sep_r - 1;
    int desc_h = std::max(3, desc_end_r - r + 1);

    std::string full_text;
    if (!m.description.empty()) full_text = m.description;
    else if (meta_loading) full_text = "Fetching description from yt-dlp...";
    else full_text = "(No description available.)";
    if (!m.tags.empty()) full_text += "\n\nTags: " + m.tags;

    auto lines = wrap_multiline_text(full_text, static_cast<size_t>(inner_w));
    int max_scroll = std::max(0, static_cast<int>(lines.size()) - desc_h);
    int scroll = std::clamp(state.desc_scroll, 0, max_scroll);

    for (int i = 0; i < desc_h && (scroll + i) < static_cast<int>(lines.size()); ++i) {
        goto_xy(r + i, x + 2);
        append_bg(ui, bgR, bgG, bgB);
        append_fg(ui, state.focus_actions ? 148 : 220, state.focus_actions ? 158 : 228, state.focus_actions ? 180 : 242);
        ui.append(lines[scroll + i] + "\x1b[0m");
    }

    // Actions section
    goto_xy(act_sep_r, x + 1);
    append_bg(ui, bgR, bgG, bgB); append_fg(ui, 48, 62, 88);
    ui.append(repeat_str("─", pw - 2) + "\x1b[0m");
    if (max_scroll > 0) {
        std::string pct = " " + std::to_string(scroll + 1) + "-" +
                          std::to_string(std::min<int>(static_cast<int>(lines.size()), scroll + desc_h)) +
                          "/" + std::to_string(lines.size()) + " ";
        goto_xy(act_sep_r, x + pw - 2 - static_cast<int>(pct.size()));
        append_bg(ui, bgR, bgG, bgB); append_fg(ui, 0, 210, 235);
        ui.append(pct + "\x1b[0m");
    }

    const char* labels[5] = {
        "Open Channel",
        m.album.empty() ? "Related" : "Open Album",
        "Start Radio",
        "Download",
        "Open in Browser"
    };

    goto_xy(act_sep_r + 1, x + 2);
    append_bg(ui, bgR, bgG, bgB); append_fg(ui, state.focus_actions ? 255 : 130, state.focus_actions ? 195 : 145, state.focus_actions ? 85 : 172);
    ui.append("\x1b[1mACTIONS:\x1b[0m  ");
    for (int i = 0; i < 5; ++i) {
        bool sel = (state.focus_actions && i == state.action_idx);
        if (sel) {
            append_bg(ui, 0, 215, 245); append_fg(ui, 12, 16, 26);
            ui.append("\x1b[1m " + std::string(labels[i]) + " \x1b[0m ");
        } else {
            append_bg(ui, 28, 36, 54); append_fg(ui, 185, 198, 220);
            ui.append(" " + std::string(labels[i]) + " \x1b[0m ");
        }
    }

    goto_xy(footer_r, x + 2);
    append_bg(ui, bgR, bgG, bgB); append_fg(ui, 122, 138, 165);
    std::string hint = state.focus_actions
                           ? "[←/→] Select Action  [Enter] Run  [Tab] Scroll Description  [I/ESC] Close"
                           : "[↑/↓] Scroll Description  [Tab] Focus Actions  [I/ESC] Close";
    ui.append(utf8_truncate(hint, static_cast<size_t>(inner_w)) + "\x1b[0m");
}

// ---------- Add-to-Queue Pop-up ([O] / Queue [+]) ----------

void AddToQueueUiState::open_popup() {
    open = true;
    typing = true;
    input.clear();
    results.clear();
    sel = 0;
    loading = false;
    status = "Type a search query or paste a YouTube/media URL, then press Enter.";
    active_job.reset();
}

void AddToQueueUiState::close() {
    open = false;
    loading = false;
    active_job.reset();
}

void AddToQueueUiState::start_search(const AuthConfig& auth, bool music_mode) {
    if (input.empty()) return;
    TargetInfo ti = classify_input_target(input);
    auto job = std::make_shared<AddQueueSearchJob>();
    job->auth = auth;
    job->is_url = ti.valid;
    job->query = ti.valid ? ti.url : (music_mode ? (input + " audio") : input);

    active_job = job;
    loading = true;
    results.clear();
    sel = 0;
    typing = false;
    status = ti.valid ? "Resolving URL..." : "Searching...";

    auto* heap_ptr = new std::shared_ptr<AddQueueSearchJob>(job);
    HANDLE th = CreateThread(nullptr, 0, add_queue_search_proc, heap_ptr, 0, nullptr);
    if (!th) {
        delete heap_ptr;
        loading = false;
        active_job.reset();
        status = "Failed to start search thread.";
    } else {
        CloseHandle(th);
    }
}

bool AddToQueueUiState::poll_job() {
    if (!loading || !active_job || !active_job->done.load()) return false;
    results = std::move(active_job->results);
    if (results.empty()) {
        status = active_job->err.empty() ? "No results found." : active_job->err;
        typing = true;
    } else {
        status = "Select a track: [Enter] Play Next  [E] Append to End  [/] New Search";
        typing = false;
        sel = 0;
    }
    loading = false;
    active_job.reset();
    return true;
}

int AddToQueueUiState::handle_key(int key, const AuthConfig& auth, bool music_mode,
                                  VideoItem& out_item, bool& out_redraw) {
    out_redraw = true;
    if (key == 27) {
        close();
        return 0;
    }
    if (typing) {
        if (key == 13) {
            if (!input.empty()) start_search(auth, music_mode);
        } else if (key == 8) {
            if (!input.empty()) {
                while (!input.empty() && ((static_cast<unsigned char>(input.back()) & 0xC0) == 0x80)) {
                    input.pop_back();
                }
                if (!input.empty()) input.pop_back();
            }
        } else if (key >= 32 && key < 127) {
            input.push_back(static_cast<char>(key));
        }
        return 0;
    }

    // Browsing results.
    if (key == '/' || key == 8) {
        typing = true;
        return 0;
    }
    if ((key == 1001 || key == 'w' || key == 'W') && !results.empty()) {
        sel = (sel - 1 + static_cast<int>(results.size())) % static_cast<int>(results.size());
    } else if ((key == 1002 || key == 's' || key == 'S') && !results.empty()) {
        sel = (sel + 1) % static_cast<int>(results.size());
    } else if (key == 13 && !results.empty()) {
        out_item = results[sel];
        close();
        return 1; // Play Next
    } else if ((key == 'e' || key == 'E') && !results.empty()) {
        out_item = results[sel];
        close();
        return 2; // Append to end
    }
    return 0;
}

void draw_add_to_queue_overlay(std::string& ui, int cols, int rows, const AddToQueueUiState& st) {
    if (!st.open || cols < 44 || rows < 14) return;

    const int pw = std::clamp(cols - 8, 48, 86);
    const int ph = std::clamp(rows - 4, 14, 24);
    const int x = std::max(1, (cols - pw) / 2 + 1);
    const int y = std::max(2, (rows - ph) / 2 + 1);
    const int inner_w = pw - 4;

    const uint8_t bgR = 14, bgG = 18, bgB = 30;
    const uint8_t brR = 0, brG = 235, brB = 185;

    draw_panel_box(ui, x, y, pw, ph, bgR, bgG, bgB, brR, brG, brB, " + ADD TO QUEUE ", 0, 245, 200);

    auto goto_xy = [&](int r, int c) {
        ui.append("\x1b[" + std::to_string(r) + ";" + std::to_string(c) + "H");
    };

    // Input bar
    goto_xy(y + 1, x + 2);
    append_bg(ui, 26, 34, 52);
    append_fg(ui, 0, 235, 200);
    std::string prompt = " Search/URL: ";
    std::string disp = utf8_truncate(st.input + (st.typing ? "_" : ""), static_cast<size_t>(std::max(10, inner_w - 14)));
    ui.append(prompt);
    append_fg(ui, 250, 252, 255);
    ui.append(disp);
    int used = static_cast<int>(utf8_char_count(prompt) + utf8_char_count(disp));
    if (inner_w > used) ui.append(std::string(static_cast<size_t>(inner_w - used), ' '));
    ui.append("\x1b[0m");

    goto_xy(y + 2, x + 2);
    append_bg(ui, bgR, bgG, bgB);
    append_fg(ui, 135, 150, 178);
    ui.append(utf8_truncate(st.status, static_cast<size_t>(inner_w)) + "\x1b[0m");

    goto_xy(y + 3, x + 1);
    append_bg(ui, bgR, bgG, bgB); append_fg(ui, 48, 62, 86);
    ui.append(repeat_str("─", pw - 2) + "\x1b[0m");

    int r = y + 4;
    int max_r = y + ph - 3;
    int visible = std::max(1, max_r - r + 1);
    int start_i = 0;
    if (st.sel >= visible) start_i = st.sel - visible + 1;

    for (int i = start_i; i < static_cast<int>(st.results.size()) && r <= max_r; ++i, ++r) {
        const auto& v = st.results[i];
        bool is_sel = (!st.typing && i == st.sel);
        uint8_t rbgR = is_sel ? 30 : bgR, rbgG = is_sel ? 52 : bgG, rbgB = is_sel ? 66 : bgB;

        goto_xy(r, x + 1);
        append_bg(ui, rbgR, rbgG, rbgB);
        ui.append(std::string(static_cast<size_t>(pw - 2), ' '));

        goto_xy(r, x + 2);
        append_bg(ui, rbgR, rbgG, rbgB);
        std::string line = (is_sel ? "▌ " : "  ") + utf8_truncate(v.title, static_cast<size_t>(std::max(12, inner_w - 24))) +
                           "  • " + utf8_truncate(v.channel, 12) + " [" + v.duration + "]";
        append_fg(ui, is_sel ? 0 : 205, is_sel ? 245 : 212, is_sel ? 205 : 228);
        if (is_sel) ui.append("\x1b[1m");
        ui.append(utf8_truncate(line, static_cast<size_t>(inner_w)) + "\x1b[0m");
    }

    goto_xy(y + ph - 2, x + 2);
    append_bg(ui, bgR, bgG, bgB); append_fg(ui, 122, 138, 165);
    std::string hint = st.typing
                           ? "[Enter] Search / Resolve URL   [ESC] Cancel"
                           : "[↑/↓] Select   [Enter] Play Next   [E] Append   [/] Search Again   [ESC] Close";
    ui.append(utf8_truncate(hint, static_cast<size_t>(inner_w)) + "\x1b[0m");
}
