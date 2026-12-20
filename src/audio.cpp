#include "audio.hpp"
#include "app_state.hpp"
#include "utils.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <thread>
#include <utility>

DynamicLibMpv g_mpv;

double parse_duration_seconds(const std::string& dur) {
    if (dur.empty() || dur == "LIVE" || dur == "LIST" || dur == "MY LIST") return 0.0;
    std::vector<int> parts;
    std::istringstream iss(dur);
    std::string tok;
    while (std::getline(iss, tok, ':')) {
        if (tok.empty()) return 0.0;
        for (char c : tok) {
            if (!std::isdigit(static_cast<unsigned char>(c))) return 0.0;
        }
        parts.push_back(std::atoi(tok.c_str()));
    }
    if (parts.size() == 2) return parts[0] * 60.0 + parts[1];
    if (parts.size() == 3) return parts[0] * 3600.0 + parts[1] * 60.0 + parts[2];
    if (parts.size() == 1) return static_cast<double>(parts[0]);
    return 0.0;
}

bool DynamicLibMpv::load() {
    if (dll) return true;
    dll = LoadLibraryA("libmpv-2.dll");
    if (!dll) dll = LoadLibraryA("mpv-2.dll");
    if (!dll) return false;
    create = reinterpret_cast<CreateFn>(GetProcAddress(dll, "mpv_create"));
    initialize = reinterpret_cast<InitFn>(GetProcAddress(dll, "mpv_initialize"));
    destroy = reinterpret_cast<DestroyFn>(GetProcAddress(dll, "mpv_terminate_destroy"));
    command = reinterpret_cast<CmdFn>(GetProcAddress(dll, "mpv_command"));
    set_option_string = reinterpret_cast<SetPropStrFn>(GetProcAddress(dll, "mpv_set_option_string"));
    set_property = reinterpret_cast<SetPropValFn>(GetProcAddress(dll, "mpv_set_property"));
    get_property = reinterpret_cast<GetPropValFn>(GetProcAddress(dll, "mpv_get_property"));
    return create && initialize && destroy && command && set_option_string && set_property && get_property;
}

void PcmAudioPlayer::seek_fast(double target_sec) {
    if (mpv_ctx) {
        char sb[32];
        std::snprintf(sb, sizeof(sb), "%.2f", target_sec);
        const char* cmd[] = {"seek", sb, "absolute", nullptr};
        g_mpv.command(mpv_ctx, cmd);
    }
}

DWORD WINAPI PcmAudioPlayer::mpv_monitor_proc(LPVOID param) {
    auto* self = static_cast<PcmAudioPlayer*>(param);
    constexpr int MPV_FORMAT_DOUBLE = 5;
    constexpr int MPV_FORMAT_FLAG = 3;
    int last_vol = -1;
    int last_paused = -1;
    while (!self->stop_flag && g_running && self->mpv_ctx) {
        if (self->fade_out_req.load()) {
            int cur_v = g_muted.load() ? 0 : g_volume.load();
            for (int step = 5; step >= 0 && !self->stop_flag; --step) {
                double dvol = (cur_v * step) / 5.0;
                g_mpv.set_property(self->mpv_ctx, "volume", MPV_FORMAT_DOUBLE, &dvol);
                std::this_thread::sleep_for(std::chrono::milliseconds(22));
            }
            break;
        }
        int vol = g_muted.load() ? 0 : g_volume.load();
        if (vol != last_vol) {
            double dvol = static_cast<double>(vol);
            g_mpv.set_property(self->mpv_ctx, "volume", MPV_FORMAT_DOUBLE, &dvol);
            last_vol = vol;
        }
        int p = self->paused.load() ? 1 : 0;
        if (p != last_paused) {
            g_mpv.set_property(self->mpv_ctx, "pause", MPV_FORMAT_FLAG, &p);
            last_paused = p;
        }
        int eof = 0;
        if (!p && g_mpv.get_property(self->mpv_ctx, "eof-reached", MPV_FORMAT_FLAG, &eof) >= 0 && eof) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    self->finished = true;
    return 0;
}

bool PcmAudioPlayer::start(const std::string& audio_src, double seek_sec,
                           std::shared_ptr<std::vector<uint8_t>> prebuf_pcm,
                           bool prebuf_complete, bool fade_in) {
    stop(false);
    stop_flag = false;
    fade_out_req = false;
    finished = false;
    paused = false;

    bool use_ram_prebuf = (seek_sec < 0.25 && prebuf_pcm && !prebuf_pcm->empty());

    // When a 5s RAM prebuffer is ready, start directly via waveOut at 0 ms latency.
    if (!use_ram_prebuf && g_mpv.load()) {
        mpv_ctx = g_mpv.create();
        if (mpv_ctx) {
            g_mpv.set_option_string(mpv_ctx, "vid", "no");
            g_mpv.set_option_string(mpv_ctx, "terminal", "no");
            if (seek_sec > 0.25) {
                char sb[32];
                std::snprintf(sb, sizeof(sb), "%.2f", seek_sec);
                g_mpv.set_option_string(mpv_ctx, "start", sb);
            }
            if (g_mpv.initialize(mpv_ctx) >= 0) {
                const char* cmd[] = {"loadfile", audio_src.c_str(), nullptr};
                g_mpv.command(mpv_ctx, cmd);
                thread = CreateThread(nullptr, 0, mpv_monitor_proc, this, 0, nullptr);
                return thread != nullptr;
            }
            g_mpv.destroy(mpv_ctx);
            mpv_ctx = nullptr;
        }
    }

    live_audio_src = audio_src;
    live_seek_sec = seek_sec;
    init_prebuf = use_ram_prebuf ? std::move(prebuf_pcm) : nullptr;
    init_prebuf_complete = use_ram_prebuf ? prebuf_complete : false;
    init_fade_in = fade_in;

    thread = CreateThread(nullptr, 0, worker_proc, this, 0, nullptr);
    return thread != nullptr;
}

void PcmAudioPlayer::stop(bool smooth_fade) {
    if (smooth_fade && thread && !finished.load() && !paused.load() && !g_muted.load()) {
        fade_out_req = true;
        WaitForSingleObject(thread, 240);
    }
    stop_flag = true;
    paused = false;
    {
        std::lock_guard<std::mutex> lk(pp_mtx);
        if (pp.pi.hProcess) TerminateProcess(pp.pi.hProcess, 0);
    }
    if (thread) {
        WaitForSingleObject(thread, 1500);
        CloseHandle(thread);
        thread = nullptr;
    }
    if (mpv_ctx) {
        g_mpv.destroy(mpv_ctx);
        mpv_ctx = nullptr;
    }
    {
        std::lock_guard<std::mutex> lk(pp_mtx);
        kill_pipe_process(pp);
    }
    init_prebuf.reset();
}

DWORD WINAPI PcmAudioPlayer::worker_proc(LPVOID param) {
    auto* self = static_cast<PcmAudioPlayer*>(param);

    WAVEFORMATEX wfx{};
    wfx.wFormatTag = WAVE_FORMAT_PCM;
    wfx.nChannels = 2;
    wfx.nSamplesPerSec = 44100;
    wfx.wBitsPerSample = 16;
    wfx.nBlockAlign = (wfx.nChannels * wfx.wBitsPerSample) / 8;
    wfx.nAvgBytesPerSec = wfx.nSamplesPerSec * wfx.nBlockAlign;

    HANDLE hEvent = CreateEventA(nullptr, FALSE, FALSE, nullptr);
    HWAVEOUT hwo = nullptr;
    if (!hEvent || waveOutOpen(&hwo, WAVE_MAPPER, &wfx,
                               reinterpret_cast<DWORD_PTR>(hEvent), 0, CALLBACK_EVENT) != MMSYSERR_NOERROR) {
        if (hEvent) CloseHandle(hEvent);
        self->finished = true;
        return 0;
    }

    auto launch_live_ffmpeg = [&]() -> bool {
        std::string ss_flag;
        if (self->live_seek_sec > 0.25) {
            char sb[64];
            std::snprintf(sb, sizeof(sb), "-ss %.2f ", self->live_seek_sec);
            ss_flag = sb;
        }
        std::string cmd =
            "ffmpeg -loglevel error "
            "-fflags nobuffer -flags low_delay -analyzeduration 300000 -probesize 131072 "
            "-reconnect 1 -reconnect_streamed 1 -reconnect_on_network_error 1 -reconnect_delay_max 5 " +
            ss_flag + "-i \"" + sanitize_arg(self->live_audio_src) + "\" "
            "-vn -f s16le -ac 2 -ar 44100 -";
        std::lock_guard<std::mutex> lk(self->pp_mtx);
        if (self->stop_flag || !g_running) return false;
        self->pp = start_pipe_process(cmd, false, false, 65536);
        return self->pp.ok;
    };

    const bool has_prebuf = (self->init_prebuf && !self->init_prebuf->empty());
    size_t prebuf_pos = 0;
    bool live_started = false;
    std::thread skip_thread;
    std::atomic<bool> skip_ok{false};

    if (!has_prebuf) {
        if (!launch_live_ffmpeg()) {
            waveOutClose(hwo);
            CloseHandle(hEvent);
            self->finished = true;
            return 0;
        }
        live_started = true;
    }

    constexpr int kNumBufs = 4;     // ~92 ms total hardware queue for responsive controls.
    constexpr int kBufBytes = 4096; // ~23 ms per buffer.
    std::vector<std::vector<uint8_t>> bufs(kNumBufs, std::vector<uint8_t>(kBufBytes));
    std::vector<WAVEHDR> hdrs(kNumBufs);
    std::vector<bool> prepared(kNumBufs, false);

    for (int i = 0; i < kNumBufs; ++i) {
        std::memset(&hdrs[i], 0, sizeof(WAVEHDR));
        hdrs[i].lpData = reinterpret_cast<LPSTR>(bufs[i].data());
        hdrs[i].dwBufferLength = kBufBytes;
        hdrs[i].dwFlags = WHDR_DONE;
    }

    bool was_paused = false;
    auto sync_pause = [&]() {
        bool p = self->paused.load();
        if (p && !was_paused) {
            waveOutPause(hwo);
            was_paused = true;
        } else if (!p && was_paused) {
            waveOutRestart(hwo);
            was_paused = false;
        }
        return p;
    };

    // Smooth fade-in (180 ms) and fade-out (140 ms) envelopes.
    const int64_t fade_in_frames = self->init_fade_in ? 7938 : 0;
    const int64_t fade_out_total = 6174;
    int64_t played_frames = 0;
    int64_t fade_out_pos = -1;

    int cur = 0;
    int bufs_submitted = 0;
    while (!self->stop_flag && g_running) {
        if (sync_pause()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(12));
            continue;
        }
        while (!self->stop_flag && g_running && !(hdrs[cur].dwFlags & WHDR_DONE)) {
            if (sync_pause()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(12));
                continue;
            }
            WaitForSingleObject(hEvent, 12);
        }
        if (self->stop_flag || !g_running) break;
        if (sync_pause()) continue;

        if (prepared[cur]) {
            waveOutUnprepareHeader(hwo, &hdrs[cur], sizeof(WAVEHDR));
            prepared[cur] = false;
        }

        // Start the live stream right after the first 2 RAM buffers are queued, skipping the prebuffered 5s.
        if (has_prebuf && !self->init_prebuf_complete && !live_started && bufs_submitted >= 2) {
            live_started = true;
            if (launch_live_ffmpeg()) {
                size_t to_skip = self->init_prebuf->size();
                skip_thread = std::thread([self, to_skip, &skip_ok]() {
                    uint8_t trash[16384];
                    size_t skipped = 0;
                    while (skipped < to_skip && !self->stop_flag && g_running) {
                        DWORD req = static_cast<DWORD>(std::min<size_t>(sizeof(trash), to_skip - skipped));
                        DWORD r = 0;
                        if (!ReadFile(self->pp.hRead, trash, req, &r, nullptr) || r == 0) {
                            skip_ok = false;
                            return;
                        }
                        skipped += r;
                    }
                    skip_ok = (skipped == to_skip);
                });
            }
        }

        size_t got = 0;
        if (has_prebuf && prebuf_pos < self->init_prebuf->size()) {
            size_t rem = self->init_prebuf->size() - prebuf_pos;
            got = std::min<size_t>(kBufBytes, rem);
            std::memcpy(bufs[cur].data(), self->init_prebuf->data() + prebuf_pos, got);
            prebuf_pos += got;
        } else {
            if (has_prebuf && self->init_prebuf_complete) break;
            if (skip_thread.joinable()) {
                skip_thread.join();
                if (!skip_ok.load()) break;
            }
            if (!live_started) {
                if (!launch_live_ffmpeg()) break;
                live_started = true;
            }
            while (got < kBufBytes && !self->stop_flag && g_running) {
                DWORD r = 0;
                if (!ReadFile(self->pp.hRead, bufs[cur].data() + got,
                              static_cast<DWORD>(kBufBytes - got), &r, nullptr) || r == 0) {
                    break;
                }
                got += r;
            }
        }

        got &= ~static_cast<size_t>(3);
        if (got == 0) break;

        if (fade_out_pos < 0 && self->fade_out_req.load()) {
            fade_out_pos = 0;
        }

        float v = g_muted.load() ? 0.0f : (g_volume.load() / 100.0f);
        float base_gain = v * v;
        auto* samples = reinterpret_cast<int16_t*>(bufs[cur].data());
        size_t frames = got / 4;
        bool fade_out_done = false;

        for (size_t f = 0; f < frames; ++f) {
            float env = 1.0f;
            if (played_frames < fade_in_frames) {
                float t = static_cast<float>(played_frames) / static_cast<float>(fade_in_frames);
                env *= 0.5f * (1.0f - std::cos(3.14159265f * t));
            }
            if (fade_out_pos >= 0) {
                float t = std::min(1.0f, static_cast<float>(fade_out_pos) / static_cast<float>(fade_out_total));
                env *= 0.5f * (1.0f + std::cos(3.14159265f * t));
                fade_out_pos++;
                if (fade_out_pos >= fade_out_total) fade_out_done = true;
            }

            float g = base_gain * env;
            float l = samples[f * 2 + 0] * g;
            float r = samples[f * 2 + 1] * g;
            samples[f * 2 + 0] = static_cast<int16_t>(std::clamp(l, -32768.0f, 32767.0f));
            samples[f * 2 + 1] = static_cast<int16_t>(std::clamp(r, -32768.0f, 32767.0f));
            played_frames++;
        }

        std::memset(&hdrs[cur], 0, sizeof(WAVEHDR));
        hdrs[cur].lpData = reinterpret_cast<LPSTR>(bufs[cur].data());
        hdrs[cur].dwBufferLength = static_cast<DWORD>(got);
        if (waveOutPrepareHeader(hwo, &hdrs[cur], sizeof(WAVEHDR)) == MMSYSERR_NOERROR) {
            prepared[cur] = true;
            waveOutWrite(hwo, &hdrs[cur], sizeof(WAVEHDR));
            bufs_submitted++;
        }
        cur = (cur + 1) % kNumBufs;

        if (fade_out_done) break;
    }

    // Drain remaining queued buffers gracefully on normal end or fade-out.
    if (!self->stop_flag && g_running) {
        bool any_playing = true;
        while (any_playing && !self->stop_flag && g_running) {
            if (sync_pause()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(12));
                continue;
            }
            any_playing = false;
            for (int i = 0; i < kNumBufs; ++i) {
                if (prepared[i] && !(hdrs[i].dwFlags & WHDR_DONE)) {
                    any_playing = true;
                    break;
                }
            }
            if (any_playing) WaitForSingleObject(hEvent, 15);
        }
    }

    if (skip_thread.joinable()) {
        {
            std::lock_guard<std::mutex> lk(self->pp_mtx);
            if (self->pp.pi.hProcess) TerminateProcess(self->pp.pi.hProcess, 0);
        }
        skip_thread.join();
    }

    waveOutReset(hwo);
    for (int i = 0; i < kNumBufs; ++i) {
        if (prepared[i]) waveOutUnprepareHeader(hwo, &hdrs[i], sizeof(WAVEHDR));
    }
    waveOutClose(hwo);
    CloseHandle(hEvent);
    self->finished = true;
    return 0;
}
