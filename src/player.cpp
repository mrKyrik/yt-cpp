#include "player.hpp"
#include "audio.hpp"
#include "downloader.hpp"
#include "prefetch.hpp"
#include "process.hpp"
#include "utils.hpp"
#include "winhttp_wic.hpp"
#include "ytdlp_worker.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace {

struct AsyncResolveState {
    AuthConfig auth;
    std::string url;
    bool audio_only = false;
    std::string video_src;
    std::string audio_src;
    std::string err;
    std::atomic<bool> done{false};
    std::atomic<bool> ok{false};
};

DWORD WINAPI async_resolve_proc(LPVOID param) {
    auto* sp = static_cast<std::shared_ptr<AsyncResolveState>*>(param);
    auto st = *sp;
    delete sp;
    bool res = resolve_stream(st->auth, st->url, st->audio_only, st->video_src, st->audio_src, st->err);
    st->ok = res;
    st->done = true;
    return 0;
}

// Fetches stream URLs (plus optional 5s PCM & first-frame RAM buffers) from cache or resolves asynchronously.
bool resolve_stream_with_loader(const AuthConfig& auth, const VideoItem& item, bool audio_only,
                                std::string& video_src, std::string& audio_src,
                                std::shared_ptr<std::vector<uint8_t>>& out_pcm,
                                bool& out_pcm_complete,
                                std::shared_ptr<std::vector<uint8_t>>& out_first_frame,
                                std::string& err_msg,
                                PlayResult& out_abort_res, bool& aborted) {
    aborted = false;
    out_pcm.reset();
    out_pcm_complete = false;
    out_first_frame.reset();

    if (g_prefetch.try_get_full(item.id, audio_only, video_src, audio_src,
                                out_pcm, out_pcm_complete, out_first_frame)) {
        return true;
    }

    auto start_tp = std::chrono::steady_clock::now();
    std::string sub = item.channel + "  •  " + item.duration;
    std::string hint = "[V] Switch Mode   [Q/ESC] Cancel   [N] Next   [P] Prev";

    if (g_prefetch.is_inflight(item.id, audio_only)) {
        while (g_running && g_prefetch.is_inflight(item.id, audio_only)) {
            if (g_prefetch.try_get_full(item.id, audio_only, video_src, audio_src,
                                        out_pcm, out_pcm_complete, out_first_frame)) {
                return true;
            }
            draw_animated_loader("FINISHING PREFETCHED STREAM", item.title, sub, hint, audio_only, start_tp);
            PlaybackAction act = poll_playback_action(false);
            if (act == PlaybackAction::Stopped)    { out_abort_res = PlayResult::Stopped;    aborted = true; return false; }
            if (act == PlaybackAction::Next)       { out_abort_res = PlayResult::Next;       aborted = true; return false; }
            if (act == PlaybackAction::Prev)       { out_abort_res = PlayResult::Prev;       aborted = true; return false; }
            if (act == PlaybackAction::ToggleMode) { out_abort_res = PlayResult::ToggleMode; aborted = true; return false; }
            std::this_thread::sleep_for(std::chrono::milliseconds(65));
        }
        if (g_prefetch.try_get_full(item.id, audio_only, video_src, audio_src,
                                    out_pcm, out_pcm_complete, out_first_frame)) {
            return true;
        }
    }

    auto st = std::make_shared<AsyncResolveState>();
    st->auth = auth;
    st->url = item.url();
    st->audio_only = audio_only;
    auto* heap_ptr = new std::shared_ptr<AsyncResolveState>(st);
    HANDLE th = CreateThread(nullptr, 0, async_resolve_proc, heap_ptr, 0, nullptr);
    if (!th) {
        delete heap_ptr;
        return resolve_stream(auth, item.url(), audio_only, video_src, audio_src, err_msg);
    }

    while (g_running && !st->done.load()) {
        draw_animated_loader(audio_only ? "RESOLVING AUDIO STREAM" : "RESOLVING VIDEO STREAM",
                             item.title, sub, hint, audio_only, start_tp);
        PlaybackAction act = poll_playback_action(false);
        if (act == PlaybackAction::Stopped)    { out_abort_res = PlayResult::Stopped;    aborted = true; break; }
        if (act == PlaybackAction::Next)       { out_abort_res = PlayResult::Next;       aborted = true; break; }
        if (act == PlaybackAction::Prev)       { out_abort_res = PlayResult::Prev;       aborted = true; break; }
        if (act == PlaybackAction::ToggleMode) { out_abort_res = PlayResult::ToggleMode; aborted = true; break; }
        std::this_thread::sleep_for(std::chrono::milliseconds(65));
    }

    CloseHandle(th);
    if (aborted || !g_running) return false;

    if (st->ok.load()) {
        video_src = st->video_src;
        audio_src = st->audio_src;
        g_prefetch.store(item.id, audio_only, video_src, audio_src);
        return true;
    }
    err_msg = st->err;
    return false;
}

// Reads exactly n bytes from a pipe while polling keyboard input and updating wait ticks.
template <typename OnLiveAction, typename OnWaitTick>
bool read_exact_interruptible(PipeProcess& pp, uint8_t* dst, size_t n,
                              bool queue_open, bool dl_open, PlayResult& out_res, bool& interrupted,
                              OnLiveAction&& on_live_action, OnWaitTick&& on_wait_tick) {
    size_t got = 0;
    while (got < n) {
        if (!g_running) {
            out_res = PlayResult::Stopped;
            interrupted = true;
            return false;
        }

        PlaybackAction act = poll_playback_action(queue_open, dl_open);
        if (act == PlaybackAction::Stopped)         { out_res = PlayResult::Stopped;    interrupted = true; return false; }
        else if (act == PlaybackAction::Next)       { out_res = PlayResult::Next;       interrupted = true; return false; }
        else if (act == PlaybackAction::Prev)       { out_res = PlayResult::Prev;       interrupted = true; return false; }
        else if (act == PlaybackAction::StartRadio) { out_res = PlayResult::StartRadio; interrupted = true; return false; }
        else if (act != PlaybackAction::None) {
            if (on_live_action(act)) return false;
        }

        DWORD avail = 0;
        if (!PeekNamedPipe(pp.hRead, nullptr, 0, nullptr, &avail, nullptr)) return false;
        if (avail == 0) {
            if (WaitForSingleObject(pp.pi.hProcess, 0) == WAIT_OBJECT_0) return false;
            on_wait_tick();
            std::this_thread::sleep_for(std::chrono::milliseconds(4));
            continue;
        }

        DWORD to_read = static_cast<DWORD>(std::min<size_t>(n - got, avail));
        DWORD r = 0;
        if (!ReadFile(pp.hRead, dst + got, to_read, &r, nullptr) || r == 0) return false;
        got += r;
    }
    return true;
}

} // namespace

// ---------- Player 1: Full-Screen TrueColor Silhouette Video + Audio ----------

PlayResult play_video(const AuthConfig& auth, PlaybackContext& ctx, int target_fps) {
    if (ctx.playing_idx < 0 || ctx.playing_idx >= static_cast<int>(ctx.queue.size())) {
        return PlayResult::Stopped;
    }
    const VideoItem item = ctx.queue[ctx.playing_idx];
    const double total_sec = parse_duration_seconds(item.duration);

    TermSize ts = get_term_size();
    int cols = ts.cols;
    int rows = std::max(10, ts.rows - 1);

    std::string video_src, audio_src, err;
    std::shared_ptr<std::vector<uint8_t>> prebuf_pcm;
    bool prebuf_complete = false;
    std::shared_ptr<std::vector<uint8_t>> prebuf_first_frame;
    PlayResult abort_res = PlayResult::Stopped;
    bool aborted = false;

    if (!resolve_stream_with_loader(auth, item, false, video_src, audio_src,
                                    prebuf_pcm, prebuf_complete, prebuf_first_frame,
                                    err, abort_res, aborted)) {
        if (aborted) return abort_res;
        std::string msg = "\n\n  \x1b[38;2;255;85;105mFailed to resolve stream: " +
                          (err.empty() ? "Unknown error" : utf8_truncate(err, std::max(10, cols - 28))) +
                          "\n  Press any key to continue...\x1b[0m";
        std::fwrite(msg.data(), 1, msg.size(), stdout);
        std::fflush(stdout);
        while (g_running && !_kbhit()) std::this_thread::sleep_for(std::chrono::milliseconds(20));
        if (_kbhit()) (void)_getch();
        return PlayResult::Stopped;
    }

    const double init_sec = ctx.resume_sec;
    bool pause_after_first_frame = ctx.start_paused;
    ctx.resume_sec = 0.0;
    ctx.start_paused = false;

    trigger_upcoming_prefetches(auth, ctx, false, init_sec, total_sec);

    constexpr int DEC_W = kVideoDecW;
    constexpr int DEC_H = kVideoDecH;
    constexpr size_t frame_bytes = kVideoFrameBytes;

    auto open_video_pipe = [&](double seek_sec) {
        std::string ss_flag;
        if (seek_sec > 0.25) {
            char sb[64];
            std::snprintf(sb, sizeof(sb), "-ss %.2f ", seek_sec);
            ss_flag = sb;
        }
        std::string ff_cmd =
            "ffmpeg -loglevel error "
            "-fflags nobuffer -flags low_delay -analyzeduration 300000 -probesize 131072 "
            "-reconnect 1 -reconnect_streamed 1 -reconnect_on_network_error 1 -reconnect_delay_max 5 " +
            ss_flag + "-i \"" + sanitize_arg(video_src) + "\" "
            "-vf \"fps=" + std::to_string(target_fps) +
            ",scale=" + std::to_string(DEC_W) + ":" + std::to_string(DEC_H) + ":flags=fast_bilinear\" "
            "-an -f rawvideo -pix_fmt rgb24 -";
        return start_pipe_process(ff_cmd, false, false, 131072);
    };

    std::vector<uint8_t> rgb(frame_bytes);
    std::vector<uint8_t> prev_rgb(frame_bytes, 0);
    bool has_prev = false;

    std::vector<uint8_t> scaled_rgb;
    std::vector<uint8_t> luma;
    std::string base_frame_out;
    std::string overlay_out;

    PcmAudioPlayer audio;
    bool audio_started = false;
    bool interrupted = false;
    bool is_paused = false;
    bool need_seek_on_resume = false;
    PlayResult result = PlayResult::Finished;

    constexpr char RAMP[] = " .:-=+*#%@";
    auto build_status_bar = [&]() {
        std::string dl_badge = g_downloads.status_badge();
        std::string dl_part = dl_badge.empty() ? "" : ("  \x1b[38;2;0;240;195m" + dl_badge);
        std::string icon = is_paused
                               ? "\x1b[38;2;255;200;75m ⏸ [PAUSED] "
                               : "\x1b[38;2;0;229;255m ▶ ";
        std::string hints = "  |  [Space] Pause [V] Audio [D] Download [L] Queue [←/→] ±5s [Q] Quit";
        int reserve_w = (is_paused ? 16 : 6) + static_cast<int>(utf8_char_count(hints)) +
                        static_cast<int>(utf8_char_count(dl_badge));
        return "\x1b[" + std::to_string(rows + 1) + ";1H"
               "\x1b[0m\x1b[48;2;18;20;28m" + icon +
               utf8_truncate(item.title, std::max(10, cols - reserve_w)) + dl_part +
               "\x1b[38;2;150;160;180m" + hints + "\x1b[K\x1b[0m";
    };
    std::string status_bar = build_status_bar();

    double base_sec = init_sec;
    auto start_time = std::chrono::steady_clock::now();
    auto buffer_start_tp = start_time;
    auto last_loader_tp = start_time - std::chrono::milliseconds(100);
    auto last_osd_draw_tp = start_time;
    int64_t frame_idx = 0;

    PlaybackHud hud;
    QueueUiState qstate;
    qstate.sync_on_open(ctx);
    DownloadUiState dl_ui;
    bool was_overlay_active = false;
    bool prefetch2_checked = false;

    int pending_seek_delta = 0;
    auto last_seek_key_tp = start_time;

    auto current_playback_sec = [&](std::chrono::steady_clock::time_point now) {
        if (!audio_started || is_paused) return base_sec;
        return base_sec + std::chrono::duration<double>(now - start_time).count();
    };

    auto rebuild_base_frame = [&]() {
        const size_t pixel_count = static_cast<size_t>(cols) * rows;
        scaled_rgb.resize(pixel_count * 3);
        luma.resize(pixel_count);

        for (int y = 0; y < rows; ++y) {
            const int sy = (y * DEC_H) / rows;
            for (int x = 0; x < cols; ++x) {
                const int sx = (x * DEC_W) / cols;
                const size_t si = (static_cast<size_t>(sy) * DEC_W + sx) * 3;
                const size_t di = static_cast<size_t>(y) * cols + x;
                const uint8_t r = rgb[si + 0];
                const uint8_t g = rgb[si + 1];
                const uint8_t b = rgb[si + 2];
                scaled_rgb[di * 3 + 0] = r;
                scaled_rgb[di * 3 + 1] = g;
                scaled_rgb[di * 3 + 2] = b;
                luma[di] = static_cast<uint8_t>((77 * r + 150 * g + 29 * b) >> 8);
            }
        }

        base_frame_out.clear();
        base_frame_out.reserve(pixel_count * 18 + 128);
        base_frame_out.append("\x1b[?2026h\x1b[H");

        int prev_r = -100, prev_g = -100, prev_b = -100;

        for (int y = 0; y < rows; ++y) {
            const int ym = std::max(0, y - 1);
            const int yp = std::min(rows - 1, y + 1);

            for (int x = 0; x < cols; ++x) {
                const int xm = std::max(0, x - 1);
                const int xp = std::min(cols - 1, x + 1);

                const size_t idx = static_cast<size_t>(y) * cols + x;
                const int lum = luma[idx];
                const int edge = std::abs(int(luma[y * cols + xp]) - int(luma[y * cols + xm])) +
                                 std::abs(int(luma[yp * cols + x]) - int(luma[ym * cols + x]));
                const int intensity = std::min(255, lum + (lum >= 12 ? (edge >> 2) : 0));
                const int level = (intensity * 9) / 255;

                if (level == 0) {
                    base_frame_out.push_back(' ');
                    continue;
                }

                const uint8_t r = scaled_rgb[idx * 3 + 0];
                const uint8_t g = scaled_rgb[idx * 3 + 1];
                const uint8_t b = scaled_rgb[idx * 3 + 2];

                if (std::abs(int(r) - prev_r) + std::abs(int(g) - prev_g) +
                        std::abs(int(b) - prev_b) > 18) {
                    base_frame_out.append("\x1b[38;2;");
                    append_u8(base_frame_out, r); base_frame_out.push_back(';');
                    append_u8(base_frame_out, g); base_frame_out.push_back(';');
                    append_u8(base_frame_out, b); base_frame_out.push_back('m');
                    prev_r = r; prev_g = g; prev_b = b;
                }

                base_frame_out.push_back(RAMP[level]);
            }
            base_frame_out.push_back('\n');
        }
    };

    auto flush_screen_with_hud = [&](std::chrono::steady_clock::time_point now) {
        if (base_frame_out.empty()) return;
        if (!ctx.queue_open && !dl_ui.open && !hud.any_active(now)) {
            std::fwrite(base_frame_out.data(), 1, base_frame_out.size(), stdout);
            std::fwrite(status_bar.data(), 1, status_bar.size(), stdout);
            std::fwrite("\x1b[?2026l", 1, 8, stdout);
        } else {
            overlay_out.clear();
            if (ctx.queue_open) {
                draw_queue_overlay(overlay_out, cols, rows, ctx, qstate, false);
            }
            if (hud.any_active(now)) {
                draw_playback_osd(overlay_out, cols, rows, hud, current_playback_sec(now),
                                  total_sec, pending_seek_delta, now, is_paused);
            }
            if (dl_ui.open) {
                draw_download_panel(overlay_out, cols, rows, dl_ui);
            }
            std::fwrite(base_frame_out.data(), 1, base_frame_out.size(), stdout);
            std::fwrite(overlay_out.data(), 1, overlay_out.size(), stdout);
            std::fwrite(status_bar.data(), 1, status_bar.size(), stdout);
            std::fwrite("\x1b[?2026l", 1, 8, stdout);
        }
        std::fflush(stdout);
    };

    // 0 ms instant start: render the prebuffered first frame and kick off the 5s RAM audio immediately.
    if (init_sec < 0.25 && prebuf_first_frame && prebuf_first_frame->size() == frame_bytes) {
        rgb = *prebuf_first_frame;
        prev_rgb = rgb;
        has_prev = true;
        rebuild_base_frame();
        flush_screen_with_hud(std::chrono::steady_clock::now());
    }
    if (!pause_after_first_frame && init_sec < 0.25 && prebuf_pcm && !prebuf_pcm->empty()) {
        if (audio.start(audio_src, 0.0, prebuf_pcm, prebuf_complete, true)) {
            start_time = std::chrono::steady_clock::now();
            audio_started = true;
        }
    }

    PipeProcess video_pp = open_video_pipe(init_sec);
    if (!video_pp.ok) {
        audio.stop(false);
        return PlayResult::Stopped;
    }

    auto handle_live_action = [&](PlaybackAction act) -> bool {
        auto now = std::chrono::steady_clock::now();
        if (act == PlaybackAction::ToggleDownload) {
            if (dl_ui.open) {
                dl_ui.open = false;
            } else {
                const VideoItem& target = (ctx.queue_open && qstate.cursor_idx >= 0 &&
                                           qstate.cursor_idx < static_cast<int>(ctx.queue.size()))
                                              ? ctx.queue[qstate.cursor_idx]
                                              : item;
                dl_ui.open_for(target, false);
            }
            return false;
        }
        if (dl_ui.open) {
            const int n = static_cast<int>(get_download_presets().size());
            if (act == PlaybackAction::DlUp) {
                dl_ui.selected_preset = (dl_ui.selected_preset - 1 + n) % n;
                return false;
            } else if (act == PlaybackAction::DlDown) {
                dl_ui.selected_preset = (dl_ui.selected_preset + 1) % n;
                return false;
            } else if (act == PlaybackAction::DlConfirm) {
                g_downloads.enqueue(auth, dl_ui.target, dl_ui.selected_preset);
                status_bar = build_status_bar();
                return false;
            }
        }
        if (act == PlaybackAction::ToggleMode) {
            ctx.resume_sec = current_playback_sec(now);
            ctx.start_paused = is_paused;
            result = PlayResult::ToggleMode;
            interrupted = true;
            return true;
        }
        if (act == PlaybackAction::TogglePause) {
            if (!is_paused) {
                base_sec = current_playback_sec(now);
                is_paused = true;
                if (audio_started) audio.set_paused(true);
                status_bar = build_status_bar();
                hud.trigger_timeline(now);
            } else {
                is_paused = false;
                status_bar = build_status_bar();
                hud.trigger_timeline(now);
                if (need_seek_on_resume || !audio_started) {
                    need_seek_on_resume = false;
                    if (audio.using_mpv() && audio_started) {
                        audio.seek_fast(base_sec);
                        audio.set_paused(false);
                        start_time = std::chrono::steady_clock::now();
                    } else {
                        audio.stop(false);
                        audio_started = false;
                    }
                    kill_pipe_process(video_pp);
                    video_pp = open_video_pipe(base_sec);
                    frame_idx = 0;
                    has_prev = false;
                    buffer_start_tp = std::chrono::steady_clock::now();
                } else {
                    audio.set_paused(false);
                    start_time = std::chrono::steady_clock::now();
                    frame_idx = 0;
                }
            }
            return false;
        }
        if (act == PlaybackAction::ToggleQueue) {
            ctx.queue_open = !ctx.queue_open;
            if (ctx.queue_open) qstate.sync_on_open(ctx);
            return false;
        }
        if (ctx.queue_open && (act == PlaybackAction::QueueUp || act == PlaybackAction::QueueDown ||
                               act == PlaybackAction::QueueMoveUp || act == PlaybackAction::QueueMoveDown ||
                               act == PlaybackAction::QueueMoveToggle || act == PlaybackAction::QueueRemove ||
                               act == PlaybackAction::QueueJump)) {
            bool mutated = false;
            if (qstate.handle_action(act, ctx, result, mutated)) {
                interrupted = true;
                return true;
            }
            if (mutated) {
                trigger_upcoming_prefetches(auth, ctx, false, current_playback_sec(now), total_sec);
            }
            return false;
        }

        if (act == PlaybackAction::VolUp) {
            g_muted = false;
            g_volume = std::min(100, g_volume.load() + 5);
            hud.trigger_volume(now);
        } else if (act == PlaybackAction::VolDown) {
            g_muted = false;
            g_volume = std::max(0, g_volume.load() - 5);
            hud.trigger_volume(now);
        } else if (act == PlaybackAction::Mute) {
            g_muted = !g_muted.load();
            hud.trigger_volume(now);
        } else if (act == PlaybackAction::SeekBack) {
            pending_seek_delta -= 5;
            last_seek_key_tp = now;
            hud.trigger_seek(-5, now);
        } else if (act == PlaybackAction::SeekFwd) {
            pending_seek_delta += 5;
            last_seek_key_tp = now;
            hud.trigger_seek(+5, now);
        } else if (act == PlaybackAction::ShowHud) {
            hud.trigger_timeline(now);
        }
        return false;
    };

    auto commit_seek_if_due = [&](std::chrono::steady_clock::time_point now) -> bool {
        if (pending_seek_delta == 0) return false;
        auto since = std::chrono::duration_cast<std::chrono::milliseconds>(now - last_seek_key_tp).count();
        if (since < 260) return false;

        double target = std::max(0.0, current_playback_sec(now) + pending_seek_delta);
        if (total_sec > 2.0) target = std::min(target, total_sec - 1.0);
        pending_seek_delta = 0;

        if (is_paused) {
            base_sec = target;
            need_seek_on_resume = true;
            flush_screen_with_hud(now);
            return false;
        }

        if (audio.using_mpv() && audio_started) {
            audio.seek_fast(target);
            start_time = std::chrono::steady_clock::now();
        } else {
            audio.stop(false);
            audio_started = false;
        }
        kill_pipe_process(video_pp);
        video_pp = open_video_pipe(target);
        if (!video_pp.ok) return false;

        base_sec = target;
        frame_idx = 0;
        has_prev = false;
        buffer_start_tp = std::chrono::steady_clock::now();
        return true;
    };

    while (g_running && !interrupted) {
        if (g_downloads.dirty.exchange(false)) {
            status_bar = build_status_bar();
            if (dl_ui.open) flush_screen_with_hud(std::chrono::steady_clock::now());
        }

        if (is_paused) {
            auto now = std::chrono::steady_clock::now();
            PlaybackAction act = poll_playback_action(ctx.queue_open, dl_ui.open);
            if (act == PlaybackAction::Stopped)         { result = PlayResult::Stopped;    interrupted = true; break; }
            else if (act == PlaybackAction::Next)       { result = PlayResult::Next;       interrupted = true; break; }
            else if (act == PlaybackAction::Prev)       { result = PlayResult::Prev;       interrupted = true; break; }
            else if (act == PlaybackAction::StartRadio) { result = PlayResult::StartRadio; interrupted = true; break; }
            else if (act != PlaybackAction::None) {
                if (handle_live_action(act)) break;
                auto tnow = std::chrono::steady_clock::now();
                flush_screen_with_hud(tnow);
                was_overlay_active = hud.any_active(tnow) || ctx.queue_open || dl_ui.open;
                if (!is_paused) continue;
            }

            commit_seek_if_due(now);

            TermSize live_ts = get_term_size();
            if (live_ts.cols != cols || std::max(10, live_ts.rows - 1) != rows) {
                cols = live_ts.cols;
                rows = std::max(10, live_ts.rows - 1);
                status_bar = build_status_bar();
                std::fwrite("\x1b[2J", 1, 4, stdout);
                if (has_prev) rebuild_base_frame();
                flush_screen_with_hud(now);
            }

            bool thumb_ready = ctx.queue_open && g_thumbs.dirty.exchange(false);
            bool hud_now = hud.any_active(now);
            bool osd_tick = hud_now &&
                            std::chrono::duration_cast<std::chrono::milliseconds>(now - last_osd_draw_tp).count() >= 55;
            if (thumb_ready || osd_tick || (was_overlay_active && !(hud_now || ctx.queue_open || dl_ui.open))) {
                last_osd_draw_tp = now;
                flush_screen_with_hud(now);
                was_overlay_active = hud_now || ctx.queue_open || dl_ui.open;
            }

            std::this_thread::sleep_for(std::chrono::milliseconds(16));
            continue;
        }

        if (!video_pp.ok) break;

        bool read_ok = read_exact_interruptible(
            video_pp, rgb.data(), frame_bytes, ctx.queue_open, dl_ui.open, result, interrupted,
            [&](PlaybackAction act) {
                bool abort_now = handle_live_action(act);
                if (!abort_now) {
                    auto now = std::chrono::steady_clock::now();
                    flush_screen_with_hud(now);
                    was_overlay_active = hud.any_active(now) || ctx.queue_open || dl_ui.open;
                }
                return abort_now;
            },
            [&]() {
                auto now = std::chrono::steady_clock::now();
                if (g_downloads.dirty.exchange(false)) {
                    status_bar = build_status_bar();
                    if (!base_frame_out.empty()) flush_screen_with_hud(now);
                }
                if (!audio_started && base_frame_out.empty()) {
                    if (std::chrono::duration_cast<std::chrono::milliseconds>(now - last_loader_tp).count() >= 70) {
                        last_loader_tp = now;
                        draw_animated_loader("BUFFERING FIRST VIDEO FRAME", item.title,
                                             item.channel + "  •  " + item.duration,
                                             "[V] Audio Mode   [Q/ESC] Cancel   [N/P] Track",
                                             false, buffer_start_tp);
                    }
                } else if (ctx.queue_open && g_thumbs.dirty.exchange(false)) {
                    flush_screen_with_hud(now);
                }
            });

        if (interrupted) break;
        if (!read_ok) {
            if (commit_seek_if_due(std::chrono::steady_clock::now())) continue;
            break;
        }

        auto now = std::chrono::steady_clock::now();
        if (commit_seek_if_due(now)) continue;

        if (!audio_started) {
            if (pause_after_first_frame) {
                pause_after_first_frame = false;
                is_paused = true;
                need_seek_on_resume = true;
                status_bar = build_status_bar();
                hud.trigger_timeline(now);
            } else {
                audio.start(audio_src, base_sec, nullptr, false, true);
                start_time = std::chrono::steady_clock::now();
                audio_started = true;
                now = start_time;
            }
        }

        double cur_sec = current_playback_sec(now);
        if (!prefetch2_checked && ((total_sec > 30.0 && (total_sec - cur_sec) <= 30.0) ||
                                   (total_sec > 1.0 && total_sec <= 30.0 && cur_sec >= 3.0) ||
                                   (total_sec <= 1.0 && cur_sec >= 15.0))) {
            prefetch2_checked = true;
            trigger_upcoming_prefetches(auth, ctx, false, cur_sec, total_sec);
        }

        if (!is_paused) {
            double elapsed = std::chrono::duration<double>(now - start_time).count();
            int64_t target_frame = static_cast<int64_t>(elapsed * target_fps);
            if (frame_idx < target_frame - 1) {
                frame_idx++;
                continue;
            }
        }

        TermSize live_ts = get_term_size();
        bool resized_now = (live_ts.cols != cols || std::max(10, live_ts.rows - 1) != rows);
        if (resized_now) {
            cols = live_ts.cols;
            rows = std::max(10, live_ts.rows - 1);
            status_bar = build_status_bar();
            std::fwrite("\x1b[2J", 1, 4, stdout);
        }

        bool frame_changed = !has_prev || resized_now;
        if (!frame_changed) {
            size_t diff_bytes = 0;
            for (size_t i = 0; i < frame_bytes; ++i) {
                if (std::abs(int(rgb[i]) - int(prev_rgb[i])) > 4) {
                    if (++diff_bytes > 12) {
                        frame_changed = true;
                        break;
                    }
                }
            }
        }

        if (frame_changed) {
            prev_rgb = rgb;
            has_prev = true;
            rebuild_base_frame();
        }

        bool thumb_ready = ctx.queue_open && g_thumbs.dirty.exchange(false);
        bool overlay_now = hud.any_active(now) || ctx.queue_open || dl_ui.open;
        if (frame_changed || hud.any_active(now) || thumb_ready || (was_overlay_active && !overlay_now)) {
            flush_screen_with_hud(now);
            was_overlay_active = overlay_now;
        }

        if (is_paused) continue;

        frame_idx++;

        auto next_time =
            start_time +
            std::chrono::microseconds(static_cast<int64_t>(frame_idx * 1'000'000.0 / target_fps));
        while (g_running && !interrupted && !is_paused && std::chrono::steady_clock::now() < next_time) {
            PlaybackAction act = poll_playback_action(ctx.queue_open, dl_ui.open);
            if (act == PlaybackAction::Stopped)         { result = PlayResult::Stopped;    interrupted = true; break; }
            else if (act == PlaybackAction::Next)       { result = PlayResult::Next;       interrupted = true; break; }
            else if (act == PlaybackAction::Prev)       { result = PlayResult::Prev;       interrupted = true; break; }
            else if (act == PlaybackAction::StartRadio) { result = PlayResult::StartRadio; interrupted = true; break; }
            else if (act != PlaybackAction::None) {
                if (handle_live_action(act)) break;
                auto tnow = std::chrono::steady_clock::now();
                flush_screen_with_hud(tnow);
                was_overlay_active = hud.any_active(tnow) || ctx.queue_open || dl_ui.open;
                if (is_paused) break;
            } else if (ctx.queue_open && g_thumbs.dirty.exchange(false)) {
                flush_screen_with_hud(std::chrono::steady_clock::now());
            }

            if (commit_seek_if_due(std::chrono::steady_clock::now())) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    }

    bool smooth_exit = (result == PlayResult::Next || result == PlayResult::Prev ||
                        result == PlayResult::JumpTo || result == PlayResult::Stopped);
    audio.stop(smooth_exit);
    kill_pipe_process(video_pp);
    return result;
}

// ---------- Player 2: Audio + Dynamic Half-Block Cover Art ----------

PlayResult play_audio_cover(const AuthConfig& auth, PlaybackContext& ctx) {
    if (ctx.playing_idx < 0 || ctx.playing_idx >= static_cast<int>(ctx.queue.size())) {
        return PlayResult::Stopped;
    }
    const VideoItem item = ctx.queue[ctx.playing_idx];
    const double total_sec = parse_duration_seconds(item.duration);

    std::string dummy_video, audio_src, err;
    std::shared_ptr<std::vector<uint8_t>> prebuf_pcm;
    bool prebuf_complete = false;
    std::shared_ptr<std::vector<uint8_t>> dummy_frame;
    PlayResult abort_res = PlayResult::Stopped;
    bool aborted = false;

    if (!resolve_stream_with_loader(auth, item, true, dummy_video, audio_src,
                                    prebuf_pcm, prebuf_complete, dummy_frame,
                                    err, abort_res, aborted)) {
        if (aborted) return abort_res;
        TermSize ts = get_term_size();
        std::string msg = "\n\n  \x1b[38;2;255;85;105mFailed to resolve audio stream: " +
                          (err.empty() ? "Unknown error" : utf8_truncate(err, std::max(10, ts.cols - 34))) +
                          "\n  Press any key to continue...\x1b[0m";
        std::fwrite(msg.data(), 1, msg.size(), stdout);
        std::fflush(stdout);
        while (g_running && !_kbhit()) std::this_thread::sleep_for(std::chrono::milliseconds(20));
        if (_kbhit()) (void)_getch();
        return PlayResult::Stopped;
    }

    double base_sec = ctx.resume_sec;
    bool is_paused = ctx.start_paused;
    ctx.resume_sec = 0.0;
    ctx.start_paused = false;

    PcmAudioPlayer audio;
    bool audio_started = false;
    bool need_seek_on_resume = false;

    // 0 ms instant audio: fade in directly from the 5s RAM prebuffer.
    if (!is_paused) {
        if (!audio.start(audio_src, base_sec, prebuf_pcm, prebuf_complete, true)) {
            return PlayResult::Stopped;
        }
        audio_started = true;
    } else {
        need_seek_on_resume = true;
    }

    trigger_upcoming_prefetches(auth, ctx, true, base_sec, total_sec);

    auto start_tp = std::chrono::steady_clock::now();
    PlayResult result = PlayResult::Finished;

    int last_sec = -1;
    TermSize rendered_ts{0, 0};
    int art_w = 0;
    std::vector<std::string> art;

    PlaybackHud hud;
    if (is_paused) hud.trigger_timeline(start_tp);
    QueueUiState qstate;
    qstate.sync_on_open(ctx);
    DownloadUiState dl_ui;
    bool was_hud_active = false;
    bool prefetch2_checked = false;
    int pending_seek_delta = 0;
    auto last_seek_key_tp = start_tp;
    auto last_osd_draw_tp = start_tp;
    bool force_redraw = true;

    auto current_playback_sec = [&](std::chrono::steady_clock::time_point now) {
        if (is_paused || !audio_started) return base_sec;
        return base_sec + std::chrono::duration<double>(now - start_tp).count();
    };

    while (g_running) {
        auto now = std::chrono::steady_clock::now();
        double cur_sec = current_playback_sec(now);

        if (!prefetch2_checked && ((total_sec > 30.0 && (total_sec - cur_sec) <= 30.0) ||
                                   (total_sec > 1.0 && total_sec <= 30.0 && cur_sec >= 3.0) ||
                                   (total_sec <= 1.0 && cur_sec >= 15.0))) {
            prefetch2_checked = true;
            trigger_upcoming_prefetches(auth, ctx, true, cur_sec, total_sec);
        }

        PlaybackAction act = poll_playback_action(ctx.queue_open, dl_ui.open);
        if (act == PlaybackAction::Stopped)         { result = PlayResult::Stopped;    break; }
        else if (act == PlaybackAction::Next)       { result = PlayResult::Next;       break; }
        else if (act == PlaybackAction::Prev)       { result = PlayResult::Prev;       break; }
        else if (act == PlaybackAction::StartRadio) { result = PlayResult::StartRadio; break; }
        else if (act == PlaybackAction::ToggleDownload) {
            if (dl_ui.open) {
                dl_ui.open = false;
            } else {
                const VideoItem& target = (ctx.queue_open && qstate.cursor_idx >= 0 &&
                                           qstate.cursor_idx < static_cast<int>(ctx.queue.size()))
                                              ? ctx.queue[qstate.cursor_idx]
                                              : item;
                dl_ui.open_for(target, true);
            }
            force_redraw = true;
        } else if (dl_ui.open && (act == PlaybackAction::DlUp || act == PlaybackAction::DlDown ||
                                  act == PlaybackAction::DlConfirm)) {
            const int n = static_cast<int>(get_download_presets().size());
            if (act == PlaybackAction::DlUp) dl_ui.selected_preset = (dl_ui.selected_preset - 1 + n) % n;
            else if (act == PlaybackAction::DlDown) dl_ui.selected_preset = (dl_ui.selected_preset + 1) % n;
            else if (act == PlaybackAction::DlConfirm) g_downloads.enqueue(auth, dl_ui.target, dl_ui.selected_preset);
            force_redraw = true;
        } else if (act == PlaybackAction::ToggleMode) {
            ctx.resume_sec = cur_sec;
            ctx.start_paused = is_paused;
            result = PlayResult::ToggleMode;
            break;
        } else if (act == PlaybackAction::TogglePause) {
            if (!is_paused) {
                base_sec = cur_sec;
                is_paused = true;
                if (audio_started) audio.set_paused(true);
            } else {
                is_paused = false;
                if (!audio_started) {
                    if (!audio.start(audio_src, base_sec, base_sec < 0.25 ? prebuf_pcm : nullptr,
                                     prebuf_complete, true)) {
                        result = PlayResult::Stopped;
                        break;
                    }
                    audio_started = true;
                    need_seek_on_resume = false;
                } else if (need_seek_on_resume) {
                    need_seek_on_resume = false;
                    if (audio.using_mpv()) {
                        audio.seek_fast(base_sec);
                        audio.set_paused(false);
                    } else {
                        audio.start(audio_src, base_sec, nullptr, false, false);
                    }
                } else {
                    audio.set_paused(false);
                }
                start_tp = now;
            }
            hud.trigger_timeline(now);
            force_redraw = true;
        } else if (act == PlaybackAction::ToggleQueue) {
            ctx.queue_open = !ctx.queue_open;
            if (ctx.queue_open) qstate.sync_on_open(ctx);
            force_redraw = true;
        } else if (ctx.queue_open && (act == PlaybackAction::QueueUp || act == PlaybackAction::QueueDown ||
                                      act == PlaybackAction::QueueMoveUp || act == PlaybackAction::QueueMoveDown ||
                                      act == PlaybackAction::QueueMoveToggle || act == PlaybackAction::QueueRemove ||
                                      act == PlaybackAction::QueueJump)) {
            bool mutated = false;
            if (qstate.handle_action(act, ctx, result, mutated)) break;
            if (mutated) trigger_upcoming_prefetches(auth, ctx, true, cur_sec, total_sec);
            force_redraw = true;
        } else if (act == PlaybackAction::VolUp) {
            g_muted = false;
            g_volume = std::min(100, g_volume.load() + 5);
            hud.trigger_volume(now);
            force_redraw = true;
        } else if (act == PlaybackAction::VolDown) {
            g_muted = false;
            g_volume = std::max(0, g_volume.load() - 5);
            hud.trigger_volume(now);
            force_redraw = true;
        } else if (act == PlaybackAction::Mute) {
            g_muted = !g_muted.load();
            hud.trigger_volume(now);
            force_redraw = true;
        } else if (act == PlaybackAction::SeekBack) {
            pending_seek_delta -= 5;
            last_seek_key_tp = now;
            hud.trigger_seek(-5, now);
            force_redraw = true;
        } else if (act == PlaybackAction::SeekFwd) {
            pending_seek_delta += 5;
            last_seek_key_tp = now;
            hud.trigger_seek(+5, now);
            force_redraw = true;
        } else if (act == PlaybackAction::ShowHud) {
            hud.trigger_timeline(now);
            force_redraw = true;
        }

        if (pending_seek_delta != 0) {
            auto since = std::chrono::duration_cast<std::chrono::milliseconds>(now - last_seek_key_tp).count();
            if (since >= 260) {
                double target = std::max(0.0, cur_sec + pending_seek_delta);
                if (total_sec > 2.0) target = std::min(target, total_sec - 1.0);
                pending_seek_delta = 0;
                base_sec = target;
                start_tp = now;
                cur_sec = target;
                if (is_paused) {
                    need_seek_on_resume = true;
                } else if (audio.using_mpv() && audio_started) {
                    audio.seek_fast(target);
                } else {
                    audio.start(audio_src, target, nullptr, false, false);
                    audio_started = true;
                }
                force_redraw = true;
            }
        }

        if (pending_seek_delta == 0 && !is_paused && audio_started && audio.is_finished()) {
            result = PlayResult::Finished;
            break;
        }

        TermSize cur_ts = get_term_size();
        bool size_changed = (cur_ts.cols != rendered_ts.cols || cur_ts.rows != rendered_ts.rows);
        int sec = static_cast<int>(cur_sec);

        if (size_changed) {
            rendered_ts = cur_ts;
            art.clear();
            if (cur_ts.cols >= 52 && cur_ts.rows >= 18 && !item.preview_image_url().empty()) {
                double ratio = item.is_square_cover() ? 1.0 : (16.0 / 9.0);
                int max_w = std::min(cur_ts.cols - 10, 110);
                int max_h = std::max(6, cur_ts.rows - 11);
                int w = max_w;
                int h = static_cast<int>(std::round((w / ratio) / 2.0));
                if (h > max_h) {
                    h = max_h;
                    w = std::min(max_w, static_cast<int>(std::round(h * 2.0 * ratio)));
                }
                art_w = std::max(12, w);
                art = render_halfblock_image(item.preview_image_url(), art_w, std::max(6, h));
            }
        }

        bool thumb_ready = ctx.queue_open && g_thumbs.dirty.exchange(false);
        bool dl_dirty = g_downloads.dirty.exchange(false);
        bool hud_now = hud.any_active(now);
        bool osd_tick = hud_now &&
                        std::chrono::duration_cast<std::chrono::milliseconds>(now - last_osd_draw_tp).count() >= 55;

        if (force_redraw || thumb_ready || dl_dirty || sec != last_sec || size_changed || osd_tick ||
            (was_hud_active && !hud_now)) {
            force_redraw = false;
            last_sec = sec;
            last_osd_draw_tp = now;
            was_hud_active = hud_now;

            std::string dl_badge = g_downloads.status_badge();
            std::string ui;
            ui.reserve(32768);
            ui.append("\x1b[?2026h\x1b[2J\x1b[H");

            ui.append("\x1b[48;2;20;18;32m\x1b[38;2;255;85;165m\x1b[1m  ♫ YT-CPP // AUDIO + COVER MODE  ");
            if (is_paused) ui.append("\x1b[38;2;255;200;75m[⏸ PAUSED]  ");
            if (!dl_badge.empty()) ui.append("\x1b[38;2;0;240;195m" + dl_badge + "  ");
            ui.append("\x1b[0m\x1b[48;2;20;18;32m\x1b[K\x1b[0m\n\n");

            if (!art.empty() && cur_ts.cols >= art_w + 4 && cur_ts.rows >= static_cast<int>(art.size()) + 9) {
                int pad = std::max(2, (cur_ts.cols - art_w) / 2);
                std::string sp(pad, ' ');
                for (const auto& line : art) {
                    ui.append(sp);
                    ui.append(line);
                    ui.push_back('\n');
                }
                ui.push_back('\n');
            }

            std::string title_line = utf8_truncate(item.title, std::max(20, cur_ts.cols - 8));
            std::string sub_line = utf8_truncate(item.channel, std::max(20, cur_ts.cols - 20)) +
                                   "  •  " + format_mmss(sec) + " / " + item.duration;

            ui.append("  \x1b[38;2;255;255;255m\x1b[1m" + title_line + "\x1b[0m\n");
            ui.append("  \x1b[38;2;0;229;255m" + sub_line + "\x1b[0m\n\n");

            const char* bars[] = {"▁", "▂", "▃", "▄", "▅", "▆", "▇", "█"};
            ui.append(is_paused ? "  \x1b[38;2;255;200;75m" : "  \x1b[38;2;255;95;175m");
            for (int b = 0; b < 28; ++b) {
                int h = (g_muted.load() || is_paused) ? 0 : ((sec * 5 + b * 3 + (b % 2) * 2) % 8);
                ui.append(bars[h]);
                ui.push_back(' ');
            }
            ui.append("\x1b[0m\n");

            if (ctx.queue_open) {
                draw_queue_overlay(ui, cur_ts.cols, std::max(10, cur_ts.rows - 1), ctx, qstate, true);
            }
            if (hud_now) {
                draw_playback_osd(ui, cur_ts.cols, std::max(10, cur_ts.rows - 1),
                                  hud, cur_sec, total_sec, pending_seek_delta, now, is_paused);
            }
            if (dl_ui.open) {
                draw_download_panel(ui, cur_ts.cols, std::max(10, cur_ts.rows - 1), dl_ui);
            }

            ui.append("\x1b[" + std::to_string(cur_ts.rows) + ";1H");
            ui.append("\x1b[48;2;18;20;28m\x1b[38;2;150;165;190m  [Space] Pause   [V] Video   [D] Download   [L] Queue   [←/→] ±5s   [↑/↓] Vol   [Q] List\x1b[K\x1b[0m\x1b[?2026l");

            std::fwrite(ui.data(), 1, ui.size(), stdout);
            std::fflush(stdout);
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }

    bool smooth_exit = (result == PlayResult::Next || result == PlayResult::Prev ||
                        result == PlayResult::JumpTo || result == PlayResult::Stopped);
    audio.stop(smooth_exit);
    return result;
}
