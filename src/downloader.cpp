#include "downloader.hpp"
#include "input_hud.hpp"
#include "utils.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <thread>
#include <utility>

DownloadManager g_downloads;

const std::vector<DownloadPreset>& get_download_presets() {
    static const std::vector<DownloadPreset> kPresets = {
        {"mp3-320", "Audio • MP3 320 kbps",    "High quality music file (.mp3)",        true,
         "-f \"ba/b\" -x --audio-format mp3 --audio-quality 0"},
        {"mp3-192", "Audio • MP3 192 kbps",    "Balanced size and quality (.mp3)",      true,
         "-f \"ba/b\" -x --audio-format mp3 --audio-quality 192K"},
        {"m4a",     "Audio • M4A / AAC",       "Original audio stream (fast)",          true,
         "-f \"ba[ext=m4a]/ba/b\" -x --audio-format m4a"},
        {"flac",    "Audio • FLAC (Lossless)", "Uncompressed audio archive (.flac)",    true,
         "-f \"ba/b\" -x --audio-format flac"},
        {"1080p",   "Video • 1080p Full HD",   "High resolution MP4 (.mp4)",            false,
         "-f \"bv[height<=1080][ext=mp4]+ba[ext=m4a]/bv[height<=1080]+ba/b[height<=1080]/best\" --merge-output-format mp4"},
        {"720p",    "Video • 720p HD",         "Fast, crisp HD video (.mp4)",           false,
         "-f \"bv[height<=720][ext=mp4]+ba[ext=m4a]/bv[height<=720]+ba/b[height<=720]/best\" --merge-output-format mp4"},
        {"480p",    "Video • 480p Lite",       "Smaller file size (.mp4)",              false,
         "-f \"bv[height<=480][ext=mp4]+ba[ext=m4a]/bv[height<=480]+ba/b[height<=480]/best\" --merge-output-format mp4"},
        {"best",    "Video • Best Available",  "Highest available resolution (.mp4)",   false,
         "-f \"bv+ba/best\" --merge-output-format mp4"}
    };
    return kPresets;
}

int find_download_preset_by_name(const std::string& name) {
    if (name.empty()) return -1;
    std::string key = to_lower_ascii(name);
    if (key == "mp3") key = "mp3-320";
    if (key == "aac") key = "m4a";
    if (key == "1080" || key == "fhd") key = "1080p";
    if (key == "720" || key == "hd") key = "720p";
    if (key == "480" || key == "sd") key = "480p";
    if (key == "max") key = "best";

    const auto& presets = get_download_presets();
    for (int i = 0; i < static_cast<int>(presets.size()); ++i) {
        if (presets[i].slug == key) return i;
    }
    return -1;
}

void DownloadManager::init() {
    stop = false;
    worker = CreateThread(nullptr, 0, worker_proc, this, 0, nullptr);
}

void DownloadManager::shutdown() {
    stop = true;
    {
        std::lock_guard<std::mutex> lk(mtx);
        if (active_pp.pi.hProcess) TerminateProcess(active_pp.pi.hProcess, 0);
    }
    if (worker) {
        WaitForSingleObject(worker, 1500);
        CloseHandle(worker);
        worker = nullptr;
    }
    std::lock_guard<std::mutex> lk(mtx);
    kill_pipe_process(active_pp);
}

void DownloadManager::enqueue(const AuthConfig& auth, const VideoItem& item, int preset_idx) {
    const auto& presets = get_download_presets();
    if (item.is_playlist || item.id.empty() || preset_idx < 0 ||
        preset_idx >= static_cast<int>(presets.size())) return;

    std::lock_guard<std::mutex> lk(mtx);
    Job j;
    j.id = next_id++;
    j.title = item.title;
    j.url = item.url();
    j.preset_label = presets[preset_idx].label;
    j.ytdlp_args = presets[preset_idx].ytdlp_args;
    j.auth = auth;
    jobs.push_back(std::move(j));
    if (jobs.size() > 24) jobs.erase(jobs.begin());
    dirty = true;
}

std::vector<DownloadManager::Job> DownloadManager::snapshot() {
    std::lock_guard<std::mutex> lk(mtx);
    return jobs;
}

std::string DownloadManager::status_badge() {
    std::lock_guard<std::mutex> lk(mtx);
    int queued = 0, done = 0;
    const Job* running = nullptr;
    for (const auto& j : jobs) {
        if (j.state == State::Running) running = &j;
        else if (j.state == State::Queued) queued++;
        else if (j.state == State::Done) done++;
    }
    if (running) {
        char buf[64];
        std::snprintf(buf, sizeof(buf), "⬇ %.0f%%%s",
                      running->percent,
                      queued > 0 ? (" (+" + std::to_string(queued) + ")").c_str() : "");
        return buf;
    }
    if (done > 0) return "✓ Done: " + std::to_string(done);
    return "";
}

bool DownloadManager::run_one_attempt(DownloadManager* self, int job_id, const std::string& cmd, std::string& last_err) {
    PipeProcess pp = start_pipe_process(cmd, true, false, 65536);
    if (!pp.ok) return false;
    {
        std::lock_guard<std::mutex> lk(self->mtx);
        self->active_pp = pp;
    }

    std::string acc;
    char buf[2048];
    DWORD r = 0;
    while (!self->stop && g_running && ReadFile(pp.hRead, buf, sizeof(buf), &r, nullptr) && r > 0) {
        acc.append(buf, r);
        size_t pos = 0;
        while (true) {
            size_t nl = acc.find_first_of("\r\n", pos);
            if (nl == std::string::npos) break;
            std::string line = acc.substr(pos, nl - pos);
            pos = nl + 1;
            if (line.empty()) continue;

            if (line.find("[download]") != std::string::npos) {
                size_t pct_pos = line.find('%');
                if (pct_pos != std::string::npos) {
                    size_t s = pct_pos;
                    while (s > 0 && (std::isdigit(static_cast<unsigned char>(line[s - 1])) || line[s - 1] == '.')) --s;
                    float pct = static_cast<float>(std::strtod(line.substr(s, pct_pos - s).c_str(), nullptr));
                    std::string speed;
                    size_t at_pos = line.find(" at ", pct_pos);
                    if (at_pos != std::string::npos) {
                        size_t eta_pos = line.find(" ETA", at_pos);
                        speed = line.substr(at_pos + 4, (eta_pos == std::string::npos ? line.size() : eta_pos) - (at_pos + 4));
                        while (!speed.empty() && speed.front() == ' ') speed.erase(speed.begin());
                        while (!speed.empty() && speed.back() == ' ') speed.pop_back();
                    }
                    std::lock_guard<std::mutex> lk(self->mtx);
                    for (auto& j : self->jobs) {
                        if (j.id == job_id) {
                            j.percent = std::clamp(pct, 0.0f, 100.0f);
                            char sb[64];
                            std::snprintf(sb, sizeof(sb), "%.1f%%%s%s",
                                          j.percent, speed.empty() ? "" : " • ", speed.c_str());
                            j.status_text = sb;
                            break;
                        }
                    }
                    self->dirty = true;
                }
            } else if (line.find("[ExtractAudio]") != std::string::npos ||
                       line.find("[Merger]") != std::string::npos) {
                std::lock_guard<std::mutex> lk(self->mtx);
                for (auto& j : self->jobs) {
                    if (j.id == job_id) {
                        j.percent = 99.0f;
                        j.status_text = "Converting...";
                        break;
                    }
                }
                self->dirty = true;
            } else if (line.rfind("ERROR:", 0) == 0) {
                last_err = line;
            }
        }
        if (pos > 0) acc.erase(0, pos);
    }

    DWORD code = 1;
    if (!self->stop && g_running) {
        WaitForSingleObject(pp.pi.hProcess, 10000);
        GetExitCodeProcess(pp.pi.hProcess, &code);
    }
    {
        std::lock_guard<std::mutex> lk(self->mtx);
        kill_pipe_process(self->active_pp);
    }
    return (code == 0);
}

DWORD WINAPI DownloadManager::worker_proc(LPVOID param) {
    auto* self = static_cast<DownloadManager*>(param);
    while (!self->stop && g_running) {
        Job job;
        bool found = false;
        {
            std::lock_guard<std::mutex> lk(self->mtx);
            for (auto& j : self->jobs) {
                if (j.state == State::Queued) {
                    j.state = State::Running;
                    j.status_text = "Starting...";
                    job = j;
                    found = true;
                    self->dirty = true;
                    break;
                }
            }
        }
        if (!found) {
            std::this_thread::sleep_for(std::chrono::milliseconds(80));
            continue;
        }

        std::error_code ec;
        std::filesystem::create_directories(std::filesystem::path(utf8_to_wide(g_downloads_dir)), ec);

        std::string extra = join_extra_ytdlp_args();
        std::string out_tmpl = sanitize_arg(g_downloads_dir) + "/%(title).100B [%(id)s].%(ext)s";
        std::string base_out =
            " --no-playlist --newline --progress --no-warnings --windows-filenames --add-metadata "
            "-o \"" + out_tmpl + "\" \"" + sanitize_arg(job.url) + "\"";

        std::string cmd1 = "python -m yt_dlp " + job.auth.ytdlp_flag +
                           (extra.empty() ? "" : (" " + extra)) +
                           " " + job.ytdlp_args + base_out;
        std::string last_err;
        bool ok = run_one_attempt(self, job.id, cmd1, last_err);
        if (!ok && is_youtube_url(job.url) && !self->stop && g_running) {
            std::string cmd2 = "python -m yt_dlp --remote-components ejs:github "
                               "--extractor-args \"youtube:player_client=android_vr\" " +
                               (extra.empty() ? "" : (extra + " ")) +
                               job.ytdlp_args + base_out;
            ok = run_one_attempt(self, job.id, cmd2, last_err);
        }

        {
            std::lock_guard<std::mutex> lk(self->mtx);
            for (auto& j : self->jobs) {
                if (j.id == job.id) {
                    j.state = ok ? State::Done : State::Failed;
                    j.percent = ok ? 100.0f : j.percent;
                    j.status_text = ok ? ("Done (" + sanitize_arg(g_downloads_dir) + ")")
                                       : (last_err.empty() ? "Download failed" : utf8_truncate(last_err, 36));
                    break;
                }
            }
            self->dirty = true;
        }
    }
    return 0;
}

int run_cli_download(const AuthConfig& auth, const std::string& url,
                     const std::string& format_spec, bool audio_default) {
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(utf8_to_wide(g_downloads_dir)), ec);

    std::string ytdlp_fmt_args;
    std::string label;
    if (!format_spec.empty()) {
        int idx = find_download_preset_by_name(format_spec);
        if (idx >= 0) {
            const auto& p = get_download_presets()[idx];
            ytdlp_fmt_args = p.ytdlp_args;
            label = p.label;
        } else {
            // Treat unrecognized value as a raw yt-dlp format selector expression.
            ytdlp_fmt_args = "-f " + quote_cmd_arg(format_spec);
            label = "Custom format: " + format_spec;
        }
    } else {
        int idx = audio_default ? 0 : 4;
        const auto& p = get_download_presets()[idx];
        ytdlp_fmt_args = p.ytdlp_args;
        label = p.label;
    }

    std::string extra = join_extra_ytdlp_args();
    std::string out_tmpl = sanitize_arg(g_downloads_dir) + "/%(title).100B [%(id)s].%(ext)s";
    std::string cmd = "python -m yt_dlp " + auth.ytdlp_flag +
                      (extra.empty() ? "" : (" " + extra)) +
                      " " + ytdlp_fmt_args +
                      " --no-playlist --newline --progress --windows-filenames --add-metadata"
                      " -o \"" + out_tmpl + "\" \"" + sanitize_arg(url) + "\"";

    std::printf("Downloading (%s) -> %s\n", label.c_str(), g_downloads_dir.c_str());
    std::fflush(stdout);

    PipeProcess pp = start_pipe_process(cmd, true, false, 65536);
    if (!pp.ok) {
        std::puts("Error: Could not launch python -m yt_dlp.");
        return 1;
    }

    std::string acc;
    char buf[2048];
    DWORD r = 0;
    while (g_running && ReadFile(pp.hRead, buf, sizeof(buf), &r, nullptr) && r > 0) {
        acc.append(buf, r);
        size_t pos = 0;
        while (true) {
            size_t nl = acc.find_first_of("\r\n", pos);
            if (nl == std::string::npos) break;
            std::string line = acc.substr(pos, nl - pos);
            pos = nl + 1;
            if (line.empty()) continue;
            if (line.find("[download]") != std::string::npos && line.find('%') != std::string::npos) {
                std::printf("\r  %s\x1b[K", line.c_str());
                std::fflush(stdout);
            } else {
                std::printf("\n%s", line.c_str());
                std::fflush(stdout);
            }
        }
        if (pos > 0) acc.erase(0, pos);
    }
    std::puts("");

    DWORD code = 1;
    if (g_running) {
        WaitForSingleObject(pp.pi.hProcess, 10000);
        GetExitCodeProcess(pp.pi.hProcess, &code);
    }
    kill_pipe_process(pp);
    return (code == 0) ? 0 : 1;
}

void DownloadUiState::open_for(const VideoItem& item, bool default_audio, int initial_preset) {
    if (item.is_playlist || item.id.empty()) return;
    target = item;
    const int n = static_cast<int>(get_download_presets().size());
    if (initial_preset >= 0 && initial_preset < n) {
        selected_preset = initial_preset;
    } else {
        selected_preset = default_audio ? 0 : 4; // Audio: MP3 320, Video: 1080p MP4.
    }
    open = true;
}

void draw_download_panel(std::string& ui, int cols, int rows, const DownloadUiState& dl) {
    if (!dl.open || cols < 42 || rows < 16) return;

    const auto& presets = get_download_presets();
    auto jobs = g_downloads.snapshot();

    const int panel_w = std::clamp(cols - 8, 46, 82);
    const int inner_w = panel_w - 4;
    const int recent_rows = std::min<int>(3, static_cast<int>(jobs.size()));
    const int panel_h = std::min(rows - 2, 7 + static_cast<int>(presets.size()) + (recent_rows > 0 ? recent_rows + 2 : 0));
    const int x = std::max(1, (cols - panel_w) / 2 + 1);
    const int y = std::max(2, (rows - panel_h) / 2 + 1);

    const uint8_t bgR = 14, bgG = 18, bgB = 28;
    const uint8_t brR = 0, brG = 235, brB = 195;

    auto goto_xy = [&](int r, int c) {
        ui.append("\x1b[" + std::to_string(r) + ";" + std::to_string(c) + "H");
    };

    std::string tag = " ⬇ DOWNLOADS (" + g_downloads_dir + ") ";
    int tag_vis = static_cast<int>(utf8_char_count(tag));

    goto_xy(y, x);
    append_bg(ui, bgR, bgG, bgB); append_fg(ui, brR, brG, brB);
    ui.append("╭─\x1b[1m" + tag + "\x1b[0m");
    append_bg(ui, bgR, bgG, bgB); append_fg(ui, brR, brG, brB);
    ui.append(repeat_str("─", std::max(0, panel_w - tag_vis - 3)) + "╮\x1b[0m");

    for (int r = 1; r < panel_h - 1; ++r) {
        goto_xy(y + r, x);
        append_bg(ui, bgR, bgG, bgB); append_fg(ui, brR, brG, brB);
        ui.append("│" + std::string(static_cast<size_t>(panel_w - 2), ' ') + "│\x1b[0m");
    }

    goto_xy(y + panel_h - 1, x);
    append_bg(ui, bgR, bgG, bgB); append_fg(ui, brR, brG, brB);
    ui.append("╰" + repeat_str("─", panel_w - 2) + "╯\x1b[0m");

    int cur_r = y + 1;
    // Target track metadata.
    goto_xy(cur_r++, x + 2);
    append_bg(ui, bgR, bgG, bgB); append_fg(ui, 248, 250, 255);
    ui.append("\x1b[1m" + utf8_truncate(dl.target.title, inner_w) + "\x1b[0m");

    goto_xy(cur_r++, x + 2);
    append_bg(ui, bgR, bgG, bgB); append_fg(ui, 140, 155, 180);
    ui.append(utf8_truncate(dl.target.channel + "  •  " + dl.target.duration, inner_w) + "\x1b[0m");

    goto_xy(cur_r++, x + 1);
    append_bg(ui, bgR, bgG, bgB); append_fg(ui, 48, 60, 82);
    ui.append(repeat_str("─", panel_w - 2) + "\x1b[0m");

    // Quality presets.
    int max_preset_r = y + panel_h - 3 - (recent_rows > 0 ? recent_rows + 2 : 0);
    for (int i = 0; i < static_cast<int>(presets.size()) && cur_r <= max_preset_r; ++i, ++cur_r) {
        bool sel = (i == dl.selected_preset);
        uint8_t rbgR = sel ? 28 : bgR, rbgG = sel ? 46 : bgG, rbgB = sel ? 62 : bgB;

        goto_xy(cur_r, x + 1);
        append_bg(ui, rbgR, rbgG, rbgB);
        ui.append(std::string(static_cast<size_t>(panel_w - 2), ' '));

        goto_xy(cur_r, x + 2);
        append_bg(ui, rbgR, rbgG, rbgB);
        if (sel) {
            append_fg(ui, 0, 245, 200);
            ui.append("\x1b[1m▌ " + presets[i].label + "\x1b[0m");
            append_bg(ui, rbgR, rbgG, rbgB); append_fg(ui, 175, 195, 220);
            int rem_w = std::max(0, inner_w - 28);
            if (rem_w > 6) ui.append("  — " + utf8_truncate(presets[i].desc, rem_w - 4));
            ui.append("\x1b[0m");
        } else {
            append_fg(ui, presets[i].audio_only ? 255 : 155, presets[i].audio_only ? 140 : 210, presets[i].audio_only ? 200 : 245);
            ui.append("  " + presets[i].label);
            append_fg(ui, 110, 122, 145);
            int rem_w = std::max(0, inner_w - 28);
            if (rem_w > 6) ui.append("  — " + utf8_truncate(presets[i].desc, rem_w - 4));
            ui.append("\x1b[0m");
        }
    }

    // Active and recent downloads with live progress bar.
    if (recent_rows > 0 && cur_r + 2 < y + panel_h - 1) {
        goto_xy(cur_r++, x + 1);
        append_bg(ui, bgR, bgG, bgB); append_fg(ui, 48, 60, 82);
        ui.append(repeat_str("─", panel_w - 2) + "\x1b[0m");

        goto_xy(cur_r++, x + 2);
        append_bg(ui, bgR, bgG, bgB); append_fg(ui, 0, 229, 255);
        ui.append("\x1b[1mACTIVE / RECENT DOWNLOADS\x1b[0m");

        int start_j = std::max(0, static_cast<int>(jobs.size()) - recent_rows);
        for (int i = static_cast<int>(jobs.size()) - 1; i >= start_j && cur_r < y + panel_h - 2; --i, ++cur_r) {
            const auto& j = jobs[i];
            goto_xy(cur_r, x + 2);
            append_bg(ui, bgR, bgG, bgB);
            if (j.state == DownloadManager::State::Running) {
                int bar_w = 14;
                int fill = std::clamp(static_cast<int>(std::round(j.percent / 100.0f * bar_w)), 0, bar_w);
                append_fg(ui, 240, 245, 255);
                ui.append(utf8_truncate(j.title, std::max(10, inner_w - 36)) + " ");
                if (fill > 0) { append_bg(ui, 242, 248, 255); ui.append(std::string(static_cast<size_t>(fill), ' ')); }
                if (fill < bar_w) { append_bg(ui, 42, 52, 70); ui.append(std::string(static_cast<size_t>(bar_w - fill), ' ')); }
                append_bg(ui, bgR, bgG, bgB); append_fg(ui, 0, 240, 200);
                ui.append(" " + utf8_truncate(j.status_text, 18) + "\x1b[0m");
            } else if (j.state == DownloadManager::State::Done) {
                append_fg(ui, 80, 245, 165);
                ui.append("✓ " + utf8_truncate(j.title, std::max(10, inner_w - 26)) + "  [" + j.status_text + "]\x1b[0m");
            } else if (j.state == DownloadManager::State::Failed) {
                append_fg(ui, 255, 95, 115);
                ui.append("✕ " + utf8_truncate(j.title, std::max(10, inner_w - 28)) + "  " + utf8_truncate(j.status_text, 22) + "\x1b[0m");
            } else {
                append_fg(ui, 160, 175, 200);
                ui.append("… " + utf8_truncate(j.title, std::max(10, inner_w - 18)) + "  [Queued]\x1b[0m");
            }
        }
    }

    // Bottom shortcut hint bar.
    goto_xy(y + panel_h - 2, x + 2);
    append_bg(ui, bgR, bgG, bgB); append_fg(ui, 130, 145, 170);
    ui.append(utf8_truncate("[↑/↓] Select Format   [Enter] Start Download   [D/ESC] Close (Runs in Background)", inner_w) + "\x1b[0m");
}
