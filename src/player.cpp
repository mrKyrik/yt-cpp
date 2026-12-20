#include "player.hpp"
#include "audio.hpp"
#include "downloader.hpp"
#include "lyrics_info.hpp"
#include "overlays.hpp"
#include "prefetch.hpp"
#include "process.hpp"
#include "tui.hpp"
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
#include <unordered_set>
#include <utility>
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

DWORD WINAPI live_radio_proc(LPVOID param) {
    auto* sp = static_cast<std::shared_ptr<LiveRadioJob>*>(param);
    auto job = *sp;
    delete sp;

    auto tracks = fetch_videos_single(job->auth, job->seed.radio_url(), 30, job->err);
    if (tracks.empty() && !job->seed.is_external && !job->seed.id.empty()) {
        std::string rd_url = "https://www.youtube.com/watch?v=" + job->seed.id + "&list=RD" + job->seed.id;
        tracks = fetch_videos_single(job->auth, rd_url, 30, job->err);
    }
    for (auto& t : tracks) {
        if (!t.is_playlist && !t.id.empty() && t.id != job->seed.id) {
            job->tracks.push_back(std::move(t));
        }
    }
    job->done = true;
    return 0;
}

std::shared_ptr<LiveRadioJob> launch_live_radio(const AuthConfig& auth, const VideoItem& seed) {
    auto job = std::make_shared<LiveRadioJob>();
    job->auth = auth;
    job->seed = seed;
    auto* heap_ptr = new std::shared_ptr<LiveRadioJob>(job);
    HANDLE th = CreateThread(nullptr, 0, live_radio_proc, heap_ptr, 0, nullptr);
    if (!th) {
        delete heap_ptr;
        return nullptr;
    }
    CloseHandle(th);
    return job;
}

// Replaces upcoming tracks (playing_idx + 1 .. end) seamlessly without stopping playback.
bool poll_live_radio(std::shared_ptr<LiveRadioJob>& radio_job, PlaybackContext& ctx,
                     const AuthConfig& auth, bool audio_only, double cur_sec, double total_sec,
                     ToastBanner& toast) {
    if (!radio_job || !radio_job->done.load()) return false;
    auto tracks = std::move(radio_job->tracks);
    std::string err = radio_job->err;
    radio_job.reset();

    if (tracks.empty()) {
        toast.show(err.empty() ? "No radio tracks found." : ("Radio error: " + utf8_truncate(err, 32)));
        return true;
    }

    std::unordered_set<std::string> seen;
    if (ctx.playing_idx >= 0 && ctx.playing_idx < static_cast<int>(ctx.queue.size())) {
        seen.insert(ctx.queue[ctx.playing_idx].id);
        ctx.queue.resize(static_cast<size_t>(ctx.playing_idx + 1));
    } else {
        ctx.queue.clear();
    }

    int added = 0;
    for (auto& t : tracks) {
        if (seen.insert(t.id).second) {
            ctx.queue.push_back(std::move(t));
            added++;
        }
    }
    g_prefetch.clear_pending();
    trigger_upcoming_prefetches(auth, ctx, audio_only, cur_sec, total_sec);
    toast.show("♫ Radio loaded (+" + std::to_string(added) + " tracks queued)");
    return true;
}

// mode: 1 = Play Next (right after playing_idx), 2 = Append to end.
void insert_into_queue(PlaybackContext& ctx, const VideoItem& item, int mode,
                       const AuthConfig& auth, bool audio_only, double cur_sec, double total_sec,
                       ToastBanner& toast) {
    if (mode == 1) {
        int pos = std::min(static_cast<int>(ctx.queue.size()), ctx.playing_idx + 1);
        ctx.queue.insert(ctx.queue.begin() + pos, item);
        toast.show("+ Next: " + utf8_truncate(item.title, 34));
    } else {
        ctx.queue.push_back(item);
        toast.show("+ Added to queue: " + utf8_truncate(item.title, 28));
    }
    trigger_upcoming_prefetches(auth, ctx, audio_only, cur_sec, total_sec);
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
        if (act == PlaybackAction::Stopped)   { out_res = PlayResult::Stopped; interrupted = true; return false; }
        else if (act == PlaybackAction::Next) { out_res = PlayResult::Next;    interrupted = true; return false; }
        else if (act == PlaybackAction::Prev) { out_res = PlayResult::Prev;    interrupted = true; return false; }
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
        std::string hints = "  |  [Space] Pause [V] Audio [I] Info [O] +Queue [G] Radio [D] DL [L] Queue [Q] Quit";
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
    InfoOverlayState info_ui;
    AddToQueueUiState addq_ui;
    std::shared_ptr<LiveRadioJob> radio_job;
    ToastBanner toast;
    bool was_overlay_active = false;
    bool prefetch2_checked = false;

    int pending_seek_delta = 0;
    auto last_seek_key_tp = start_time;

    auto current_playback_sec = [&](std::chrono::steady_clock::time_point now) {
        if (!audio_started || is_paused) return base_sec;
        return base_sec + std::chrono::duration<double>(now - start_time).count();
    };

    auto focused_item = [&]() -> const VideoItem& {
        if (ctx.queue_open && qstate.cursor_idx >= 0 &&
            qstate.cursor_idx < static_cast<int>(ctx.queue.size())) {
            return ctx.queue[qstate.cursor_idx];
        }
        return item;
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
        bool has_any = ctx.queue_open || dl_ui.open || info_ui.open || addq_ui.open ||
                       hud.any_active(now) || toast.active(now);
        if (!has_any) {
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
            if (info_ui.open) {
                TrackInfoSnapshot snap = g_track_info.get_snapshot(info_ui.target.url());
                draw_info_overlay(overlay_out, cols, rows, info_ui, snap.metrics, snap.meta_loading);
            }
            if (addq_ui.open) {
                draw_add_to_queue_overlay(overlay_out, cols, rows, addq_ui);
            }
            if (toast.active(now)) {
                draw_toast(overlay_out, cols, toast, now);
            }
            std::fwrite(base_frame_out.data(), 1, base_frame_out.size(), stdout);
            std::fwrite(overlay_out.data(), 1, overlay_out.size(), stdout);
            std::fwrite(status_bar.data(), 1, status_bar.size(), stdout);
            std::fwrite("\x1b[?2026l", 1, 8, stdout);
        }
        std::fflush(stdout);
    };

    // 0 ms instant start.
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

    auto trigger_radio_seamless = [&]() {
        VideoItem seed = focused_item();
        radio_job = launch_live_radio(auth, seed);
        toast.show("♫ Loading radio from: " + utf8_truncate(seed.title, 26));
    };

    auto handle_modal_overlays = [&]() -> bool {
        while (g_running && !interrupted && (info_ui.open || addq_ui.open)) {
            auto now = std::chrono::steady_clock::now();
            bool redraw = g_track_info.dirty.exchange(false) || g_downloads.dirty.exchange(false);
            if (addq_ui.poll_job()) redraw = true;
            if (poll_live_radio(radio_job, ctx, auth, false, current_playback_sec(now), total_sec, toast)) {
                redraw = true;
            }
            if (redraw) flush_screen_with_hud(now);

            int key = read_key_timeout(45);
            if (key == -1) continue;
            if (info_ui.open) {
                TrackInfoSnapshot snap = g_track_info.get_snapshot(info_ui.target.url());
                std::string nav_t, nav_l;
                InfoOverlayCmd cmd = info_ui.handle_key(key, snap.metrics, nav_t, nav_l);
                if (cmd == InfoOverlayCmd::OpenChannel) {
                    ctx.nav_target = nav_t; ctx.nav_label = nav_l;
                    result = PlayResult::OpenChannel; interrupted = true; return true;
                } else if (cmd == InfoOverlayCmd::OpenAlbum) {
                    ctx.nav_target = nav_t; ctx.nav_label = nav_l;
                    result = PlayResult::OpenAlbum; interrupted = true; return true;
                } else if (cmd == InfoOverlayCmd::StartRadio) {
                    trigger_radio_seamless();
                } else if (cmd == InfoOverlayCmd::Download) {
                    dl_ui.open_for(info_ui.target, false);
                } else if (cmd == InfoOverlayCmd::OpenInBrowser) {
                    toast.show("Opened in browser.");
                }
                flush_screen_with_hud(std::chrono::steady_clock::now());
            } else if (addq_ui.open) {
                VideoItem picked;
                bool rdr = false;
                int add_mode = addq_ui.handle_key(key, auth, false, picked, rdr);
                if (add_mode > 0) {
                    insert_into_queue(ctx, picked, add_mode, auth, false, current_playback_sec(now), total_sec, toast);
                }
                if (rdr) flush_screen_with_hud(std::chrono::steady_clock::now());
            }
        }
        return false;
    };

    auto handle_live_action = [&](PlaybackAction act) -> bool {
        auto now = std::chrono::steady_clock::now();
        if (act == PlaybackAction::StartRadio) {
            trigger_radio_seamless();
            return false;
        }
        if (act == PlaybackAction::ToggleInfo) {
            info_ui.open_for(focused_item(), auth);
            flush_screen_with_hud(now);
            return handle_modal_overlays();
        }
        if (act == PlaybackAction::ToggleAddQueue) {
            addq_ui.open_popup();
            flush_screen_with_hud(now);
            return handle_modal_overlays();
        }
        if (act == PlaybackAction::ToggleDownload) {
            if (dl_ui.open) dl_ui.open = false;
            else dl_ui.open_for(focused_item(), false);
            return false;
        }
        if (dl_ui.open) {
            const int n = static_cast<int>(get_download_presets().size());
            if (act == PlaybackAction::DlUp) { dl_ui.selected_preset = (dl_ui.selected_preset - 1 + n) % n; return false; }
            if (act == PlaybackAction::DlDown) { dl_ui.selected_preset = (dl_ui.selected_preset + 1) % n; return false; }
            if (act == PlaybackAction::DlConfirm) {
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
        if (poll_live_radio(radio_job, ctx, auth, false, current_playback_sec(std::chrono::steady_clock::now()), total_sec, toast)) {
            flush_screen_with_hud(std::chrono::steady_clock::now());
        }

        if (is_paused) {
            auto now = std::chrono::steady_clock::now();
            PlaybackAction act = poll_playback_action(ctx.queue_open, dl_ui.open);
            if (act == PlaybackAction::Stopped)   { result = PlayResult::Stopped; interrupted = true; break; }
            else if (act == PlaybackAction::Next) { result = PlayResult::Next;    interrupted = true; break; }
            else if (act == PlaybackAction::Prev) { result = PlayResult::Prev;    interrupted = true; break; }
            else if (act != PlaybackAction::None) {
                if (handle_live_action(act)) break;
                auto tnow = std::chrono::steady_clock::now();
                flush_screen_with_hud(tnow);
                was_overlay_active = hud.any_active(tnow) || ctx.queue_open || dl_ui.open || toast.active(tnow);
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
            bool hud_now = hud.any_active(now) || toast.active(now);
            bool osd_tick = hud.any_active(now) &&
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
                    was_overlay_active = hud.any_active(now) || ctx.queue_open || dl_ui.open || toast.active(now);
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
        bool overlay_now = hud.any_active(now) || ctx.queue_open || dl_ui.open || toast.active(now);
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
            if (act == PlaybackAction::Stopped)   { result = PlayResult::Stopped; interrupted = true; break; }
            else if (act == PlaybackAction::Next) { result = PlayResult::Next;    interrupted = true; break; }
            else if (act == PlaybackAction::Prev) { result = PlayResult::Prev;    interrupted = true; break; }
            else if (act != PlaybackAction::None) {
                if (handle_live_action(act)) break;
                auto tnow = std::chrono::steady_clock::now();
                flush_screen_with_hud(tnow);
                was_overlay_active = hud.any_active(tnow) || ctx.queue_open || dl_ui.open || toast.active(tnow);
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

    if (!is_paused) {
        if (!audio.start(audio_src, base_sec, prebuf_pcm, prebuf_complete, true)) {
            return PlayResult::Stopped;
        }
        audio_started = true;
    } else {
        need_seek_on_resume = true;
    }

    trigger_upcoming_prefetches(auth, ctx, true, base_sec, total_sec);
    g_track_info.request(auth, item);

    auto start_tp = std::chrono::steady_clock::now();
    PlayResult result = PlayResult::Finished;

    int last_sec = -1;
    int last_lyric_idx = -2;
    double lyrics_offset_sec = 0.0;
    TermSize rendered_ts{0, 0};
    int art_w = 0;
    std::vector<std::string> art;

    PlaybackHud hud;
    if (is_paused) hud.trigger_timeline(start_tp);
    QueueUiState qstate;
    qstate.sync_on_open(ctx);
    DownloadUiState dl_ui;
    InfoOverlayState info_ui;
    AddToQueueUiState addq_ui;
    std::shared_ptr<LiveRadioJob> radio_job;
    ToastBanner toast;
    bool was_hud_active = false;
    bool was_toast_active = false;
    bool prefetch2_checked = false;
    int pending_seek_delta = 0;
    auto last_seek_key_tp = start_tp;
    auto last_osd_draw_tp = start_tp;
    bool force_redraw = true;

    auto current_playback_sec = [&](std::chrono::steady_clock::time_point now) {
        if (is_paused || !audio_started) return base_sec;
        return base_sec + std::chrono::duration<double>(now - start_tp).count();
    };

    auto focused_item = [&]() -> const VideoItem& {
        if (ctx.queue_open && qstate.cursor_idx >= 0 &&
            qstate.cursor_idx < static_cast<int>(ctx.queue.size())) {
            return ctx.queue[qstate.cursor_idx];
        }
        return item;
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

        if (poll_live_radio(radio_job, ctx, auth, true, cur_sec, total_sec, toast)) {
            force_redraw = true;
        }
        if (addq_ui.poll_job()) {
            force_redraw = true;
        }

        if (info_ui.open || addq_ui.open) {
            int key = read_key_timeout(0);
            if (key != -1 && key != 0) {
                if (info_ui.open) {
                    TrackInfoSnapshot snap = g_track_info.get_snapshot(info_ui.target.url());
                    std::string nav_t, nav_l;
                    InfoOverlayCmd cmd = info_ui.handle_key(key, snap.metrics, nav_t, nav_l);
                    if (cmd == InfoOverlayCmd::OpenChannel) {
                        ctx.nav_target = nav_t; ctx.nav_label = nav_l;
                        result = PlayResult::OpenChannel; break;
                    } else if (cmd == InfoOverlayCmd::OpenAlbum) {
                        ctx.nav_target = nav_t; ctx.nav_label = nav_l;
                        result = PlayResult::OpenAlbum; break;
                    } else if (cmd == InfoOverlayCmd::StartRadio) {
                        VideoItem seed = info_ui.target;
                        radio_job = launch_live_radio(auth, seed);
                        toast.show("♫ Loading radio from: " + utf8_truncate(seed.title, 26));
                    } else if (cmd == InfoOverlayCmd::Download) {
                        dl_ui.open_for(info_ui.target, true);
                    } else if (cmd == InfoOverlayCmd::OpenInBrowser) {
                        toast.show("Opened in browser.");
                    }
                    force_redraw = true;
                } else if (addq_ui.open) {
                    VideoItem picked;
                    bool rdr = false;
                    int add_mode = addq_ui.handle_key(key, auth, true, picked, rdr);
                    if (add_mode > 0) {
                        insert_into_queue(ctx, picked, add_mode, auth, true, cur_sec, total_sec, toast);
                    }
                    if (rdr) force_redraw = true;
                }
            }
        } else {
            PlaybackAction act = poll_playback_action(ctx.queue_open, dl_ui.open);
            if (act == PlaybackAction::Stopped)   { result = PlayResult::Stopped; break; }
            else if (act == PlaybackAction::Next) { result = PlayResult::Next;    break; }
            else if (act == PlaybackAction::Prev) { result = PlayResult::Prev;    break; }
            else if (act == PlaybackAction::StartRadio) {
                VideoItem seed = focused_item();
                radio_job = launch_live_radio(auth, seed);
                toast.show("♫ Loading radio from: " + utf8_truncate(seed.title, 26));
                force_redraw = true;
            } else if (act == PlaybackAction::ToggleInfo) {
                info_ui.open_for(focused_item(), auth);
                force_redraw = true;
            } else if (act == PlaybackAction::ToggleAddQueue) {
                addq_ui.open_popup();
                force_redraw = true;
            } else if (act == PlaybackAction::LyricsSyncBack) {
                lyrics_offset_sec -= 0.5;
                char tb[48]; std::snprintf(tb, sizeof(tb), "Lyrics sync: %+.1fs", lyrics_offset_sec);
                toast.show(tb, 1600);
                force_redraw = true;
            } else if (act == PlaybackAction::LyricsSyncFwd) {
                lyrics_offset_sec += 0.5;
                char tb[48]; std::snprintf(tb, sizeof(tb), "Lyrics sync: %+.1fs", lyrics_offset_sec);
                toast.show(tb, 1600);
                force_redraw = true;
            } else if (act == PlaybackAction::ToggleDownload) {
                if (dl_ui.open) dl_ui.open = false;
                else dl_ui.open_for(focused_item(), true);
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
        bool split_dashboard = (cur_ts.cols >= 84 && cur_ts.rows >= 26);
        int dash_h = split_dashboard ? std::clamp((cur_ts.rows * 34) / 100, 10, 16) : 0;

        if (size_changed) {
            rendered_ts = cur_ts;
            art.clear();
            if (cur_ts.cols >= 52 && cur_ts.rows >= 18 && !item.preview_image_url().empty()) {
                double ratio = item.is_square_cover() ? 1.0 : (16.0 / 9.0);
                // Reserve space for top bar (2), cover, clean title/artist/visualizer (5), and lower dashboard.
                int max_w = std::min(cur_ts.cols - 10, split_dashboard ? 92 : 110);
                int max_h = split_dashboard
                                ? std::max(5, cur_ts.rows - dash_h - 10)
                                : std::max(6, cur_ts.rows - 11);
                int w = max_w;
                int h = static_cast<int>(std::round((w / ratio) / 2.0));
                if (h > max_h) {
                    h = max_h;
                    w = std::min(max_w, static_cast<int>(std::round(h * 2.0 * ratio)));
                }
                art_w = std::max(12, w);
                art = render_halfblock_image(item.preview_image_url(), art_w, std::max(5, h));
            }
        }

        TrackInfoSnapshot tinfo = g_track_info.get_snapshot(item.url());
        double eff_total = (total_sec > 1.0) ? total_sec : tinfo.metrics.duration_sec;
        int cur_lyric_idx = get_active_lyric_index(tinfo.lyrics, cur_sec, eff_total, lyrics_offset_sec);
        bool info_dirty = g_track_info.dirty.exchange(false);
        bool lyric_changed = split_dashboard && (cur_lyric_idx != last_lyric_idx);

        bool thumb_ready = ctx.queue_open && g_thumbs.dirty.exchange(false);
        bool dl_dirty = g_downloads.dirty.exchange(false);
        bool hud_now = hud.any_active(now);
        bool toast_now = toast.active(now);
        bool osd_tick = hud_now &&
                        std::chrono::duration_cast<std::chrono::milliseconds>(now - last_osd_draw_tp).count() >= 55;

        if (force_redraw || info_dirty || lyric_changed || thumb_ready || dl_dirty ||
            sec != last_sec || size_changed || osd_tick ||
            (was_hud_active && !hud_now) || (was_toast_active && !toast_now)) {
            force_redraw = false;
            last_sec = sec;
            last_lyric_idx = cur_lyric_idx;
            last_osd_draw_tp = now;
            was_hud_active = hud_now;
            was_toast_active = toast_now;

            std::string dl_badge = g_downloads.status_badge();
            std::string ui;
            ui.reserve(49152);
            ui.append("\x1b[?2026h\x1b[2J\x1b[H");

            ui.append("\x1b[48;2;20;18;32m\x1b[38;2;255;85;165m\x1b[1m  ♫ YT-CPP // AUDIO + COVER MODE  ");
            if (is_paused) ui.append("\x1b[38;2;255;200;75m[⏸ PAUSED]  ");
            if (!dl_badge.empty()) ui.append("\x1b[38;2;0;240;195m" + dl_badge + "  ");
            ui.append("\x1b[0m\x1b[48;2;20;18;32m\x1b[K\x1b[0m\n\n");

            int art_rows_drawn = 0;
            if (!art.empty() && cur_ts.cols >= art_w + 4 && cur_ts.rows >= static_cast<int>(art.size()) + 9) {
                int pad = std::max(2, (cur_ts.cols - art_w) / 2);
                std::string sp(pad, ' ');
                for (const auto& line : art) {
                    ui.append(sp);
                    ui.append(line);
                    ui.push_back('\n');
                    art_rows_drawn++;
                }
                ui.push_back('\n');
            }

            // Classic minimal header restored directly beneath cover art: Title, Artist/Time, Visualizer.
            std::string disp_title = !tinfo.metrics.track.empty() ? tinfo.metrics.track : item.title;
            std::string disp_artist = !tinfo.metrics.artist.empty() ? tinfo.metrics.artist : item.channel;
            std::string title_line = utf8_truncate(disp_title, std::max(20, cur_ts.cols - 8));
            std::string sub_line = utf8_truncate(disp_artist, std::max(20, cur_ts.cols - 22)) +
                                   "  •  " + format_mmss(sec) + " / " +
                                   (eff_total > 1.0 ? format_mmss(static_cast<int>(eff_total)) : item.duration);

            ui.append("  \x1b[38;2;255;255;255m\x1b[1m" + title_line + "\x1b[0m\n");
            ui.append("  \x1b[38;2;0;229;255m" + sub_line + "\x1b[0m\n");

            const char* bars[] = {"▁", "▂", "▃", "▄", "▅", "▆", "▇", "█"};
            ui.append(is_paused ? "  \x1b[38;2;255;200;75m" : "  \x1b[38;2;255;95;175m");
            int nbars = std::min(28, std::max(8, (cur_ts.cols - 6) / 2));
            for (int b = 0; b < nbars; ++b) {
                int bh = (g_muted.load() || is_paused) ? 0 : ((sec * 5 + b * 3 + (b % 2) * 2) % 8);
                ui.append(bars[bh]);
                ui.push_back(' ');
            }
            ui.append("\x1b[0m\n");

            if (split_dashboard) {
                int header_end_row = 3 + art_rows_drawn + 4;
                int dash_y = std::max(header_end_row + 1, cur_ts.rows - dash_h - 1);
                int avail_h = (cur_ts.rows - 1) - dash_y;
                if (avail_h >= 7) {
                    int gap = 2;
                    int total_w = cur_ts.cols - 4;
                    int left_w = std::max(28, (total_w - gap) * 34 / 100);
                    int right_w = std::max(30, total_w - gap - left_w);
                    int left_x = 3;
                    int right_x = left_x + left_w + gap;

                    draw_metrics_panel(ui, left_x, dash_y, left_w, avail_h,
                                       item, tinfo.metrics, tinfo.meta_loading);
                    draw_lyrics_panel(ui, right_x, dash_y, right_w, avail_h,
                                      tinfo.lyrics, tinfo.lyrics_loading,
                                      cur_sec, eff_total, lyrics_offset_sec);
                }
            }

            if (ctx.queue_open) {
                draw_queue_overlay(ui, cur_ts.cols, std::max(10, cur_ts.rows - 1), ctx, qstate, true);
            }
            if (hud_now) {
                draw_playback_osd(ui, cur_ts.cols, std::max(10, cur_ts.rows - 1),
                                  hud, cur_sec, eff_total, pending_seek_delta, now, is_paused);
            }
            if (dl_ui.open) {
                draw_download_panel(ui, cur_ts.cols, std::max(10, cur_ts.rows - 1), dl_ui);
            }
            if (info_ui.open) {
                TrackInfoSnapshot snap = g_track_info.get_snapshot(info_ui.target.url());
                draw_info_overlay(ui, cur_ts.cols, std::max(10, cur_ts.rows - 1),
                                  info_ui, snap.metrics, snap.meta_loading);
            }
            if (addq_ui.open) {
                draw_add_to_queue_overlay(ui, cur_ts.cols, std::max(10, cur_ts.rows - 1), addq_ui);
            }
            if (toast_now) {
                draw_toast(ui, cur_ts.cols, toast, now);
            }

            ui.append("\x1b[" + std::to_string(cur_ts.rows) + ";1H");
            ui.append("\x1b[48;2;18;20;28m\x1b[38;2;150;165;190m  [Space] Pause  [V] Video  [I] Info  [O] +Queue  [G] Radio  [L] Queue  [D] DL  [[/]] Sync  [Q] List\x1b[K\x1b[0m\x1b[?2026l");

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
