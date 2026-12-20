#include "prefetch.hpp"
#include "process.hpp"
#include "utils.hpp"
#include "ytdlp_worker.hpp"

#include <algorithm>
#include <thread>
#include <utility>

PrefetchManager g_prefetch;

void PrefetchManager::init() {
    InitializeCriticalSection(&cs);
    stop = false;
    worker = CreateThread(nullptr, 0, worker_proc, this, 0, nullptr);
}

void PrefetchManager::shutdown() {
    stop = true;
    if (worker) {
        WaitForSingleObject(worker, 1500);
        CloseHandle(worker);
        worker = nullptr;
    }
    DeleteCriticalSection(&cs);
}

std::string PrefetchManager::make_key(const std::string& id, bool audio_only) {
    return id + (audio_only ? "|A" : "|V");
}

bool PrefetchManager::is_fresh(const Entry& e) const {
    auto mins = std::chrono::duration_cast<std::chrono::minutes>(
                    std::chrono::steady_clock::now() - e.fetched_at).count();
    return mins < 90;
}

bool PrefetchManager::is_ready(const std::string& id, bool audio_only) {
    std::string key = make_key(id, audio_only);
    EnterCriticalSection(&cs);
    auto it = cache.find(key);
    bool ok = (it != cache.end() && is_fresh(it->second));
    if (!ok && audio_only) {
        auto vit = cache.find(make_key(id, false));
        ok = (vit != cache.end() && is_fresh(vit->second) && !vit->second.audio_src.empty());
    }
    LeaveCriticalSection(&cs);
    return ok;
}

bool PrefetchManager::is_prebuffered(const std::string& id, bool audio_only) {
    std::string key = make_key(id, audio_only);
    EnterCriticalSection(&cs);
    auto it = cache.find(key);
    bool ok = (it != cache.end() && is_fresh(it->second) &&
               it->second.pcm_prebuf && !it->second.pcm_prebuf->empty());
    if (!ok && audio_only) {
        auto vit = cache.find(make_key(id, false));
        ok = (vit != cache.end() && is_fresh(vit->second) &&
              vit->second.pcm_prebuf && !vit->second.pcm_prebuf->empty());
    }
    LeaveCriticalSection(&cs);
    return ok;
}

bool PrefetchManager::try_get_full(const std::string& id, bool audio_only,
                                   std::string& video_src, std::string& audio_src,
                                   std::shared_ptr<std::vector<uint8_t>>& out_pcm,
                                   bool& out_pcm_complete,
                                   std::shared_ptr<std::vector<uint8_t>>& out_first_frame) {
    out_pcm.reset();
    out_pcm_complete = false;
    out_first_frame.reset();

    std::string key = make_key(id, audio_only);
    EnterCriticalSection(&cs);
    auto it = cache.find(key);
    if (it != cache.end() && is_fresh(it->second)) {
        video_src = it->second.video_src;
        audio_src = it->second.audio_src;
        out_pcm = it->second.pcm_prebuf;
        out_pcm_complete = it->second.pcm_complete;
        out_first_frame = it->second.first_frame_rgb;
        LeaveCriticalSection(&cs);
        return true;
    }
    if (audio_only) {
        auto vit = cache.find(make_key(id, false));
        if (vit != cache.end() && is_fresh(vit->second) && !vit->second.audio_src.empty()) {
            video_src.clear();
            audio_src = vit->second.audio_src;
            out_pcm = vit->second.pcm_prebuf;
            out_pcm_complete = vit->second.pcm_complete;
            LeaveCriticalSection(&cs);
            return true;
        }
    }
    LeaveCriticalSection(&cs);
    return false;
}

bool PrefetchManager::try_get(const std::string& id, bool audio_only, std::string& video_src, std::string& audio_src) {
    std::shared_ptr<std::vector<uint8_t>> p, f;
    bool c = false;
    return try_get_full(id, audio_only, video_src, audio_src, p, c, f);
}

bool PrefetchManager::is_inflight(const std::string& id, bool audio_only) {
    std::string key = make_key(id, audio_only);
    EnterCriticalSection(&cs);
    bool busy = (active_key == key || queued_keys.count(key) > 0);
    LeaveCriticalSection(&cs);
    return busy;
}

void PrefetchManager::store(const std::string& id, bool audio_only,
                            const std::string& video_src, const std::string& audio_src) {
    std::string key = make_key(id, audio_only);
    EnterCriticalSection(&cs);
    if (cache.size() > 48) {
        cache.clear();
        prebuf_lru.clear();
    }
    auto& e = cache[key];
    e.video_src = video_src;
    e.audio_src = audio_src;
    e.fetched_at = std::chrono::steady_clock::now();
    LeaveCriticalSection(&cs);
}

void PrefetchManager::prefetch(const AuthConfig& auth, const VideoItem& item, bool audio_only) {
    if (item.is_playlist || item.id.empty()) return;
    std::string key = make_key(item.id, audio_only);

    EnterCriticalSection(&cs);
    auto it = cache.find(key);
    bool has_prebuf = (it != cache.end() && is_fresh(it->second) &&
                       it->second.pcm_prebuf && !it->second.pcm_prebuf->empty());
    bool already = has_prebuf || active_key == key || queued_keys.count(key) > 0;
    if (!already) {
        if (pending.size() >= 6) {
            queued_keys.erase(pending.front().key);
            pending.erase(pending.begin());
        }
        pending.push_back({key, item.url(), auth, audio_only});
        queued_keys.insert(key);
    }
    LeaveCriticalSection(&cs);
}

void PrefetchManager::clear_pending() {
    EnterCriticalSection(&cs);
    pending.clear();
    queued_keys.clear();
    LeaveCriticalSection(&cs);
}

bool PrefetchManager::prebuffer_audio_5s(const std::string& audio_src, std::atomic<bool>& stop_flag,
                                         std::shared_ptr<std::vector<uint8_t>>& out_pcm, bool& out_complete) {
    out_complete = false;
    std::string cmd =
        "ffmpeg -loglevel error "
        "-fflags nobuffer -flags low_delay -analyzeduration 300000 -probesize 131072 "
        "-reconnect 1 -reconnect_streamed 1 -reconnect_on_network_error 1 -reconnect_delay_max 5 "
        "-i \"" + sanitize_arg(audio_src) + "\" "
        "-vn -t 5.5 -f s16le -ac 2 -ar 44100 -";

    PipeProcess pp = start_pipe_process(cmd, false, false, 65536);
    if (!pp.ok) return false;

    auto buf = std::make_shared<std::vector<uint8_t>>();
    buf->reserve(kAudioPrebufBytes);

    uint8_t chunk[16384];
    auto start_tp = std::chrono::steady_clock::now();
    bool eof_hit = false;

    while (buf->size() < kAudioPrebufBytes && !stop_flag && g_running) {
        DWORD avail = 0;
        if (!PeekNamedPipe(pp.hRead, nullptr, 0, nullptr, &avail, nullptr)) {
            eof_hit = true;
            break;
        }
        if (avail == 0) {
            if (WaitForSingleObject(pp.pi.hProcess, 0) == WAIT_OBJECT_0) {
                eof_hit = true;
                break;
            }
            auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::steady_clock::now() - start_tp).count();
            if (ms > 9000) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            continue;
        }
        DWORD to_read = static_cast<DWORD>(std::min<size_t>(
            std::min<size_t>(sizeof(chunk), kAudioPrebufBytes - buf->size()), avail));
        DWORD r = 0;
        if (!ReadFile(pp.hRead, chunk, to_read, &r, nullptr) || r == 0) {
            eof_hit = true;
            break;
        }
        buf->insert(buf->end(), chunk, chunk + r);
    }

    kill_pipe_process(pp);
    size_t aligned = buf->size() & ~static_cast<size_t>(3);
    buf->resize(aligned);
    if (buf->size() < 44100 * 4) return false; // Require at least 1 second decoded.

    out_complete = (eof_hit && buf->size() < kAudioPrebufBytes);
    out_pcm = std::move(buf);
    return true;
}

bool PrefetchManager::prebuffer_first_video_frame(const std::string& video_src, std::atomic<bool>& stop_flag,
                                                  std::shared_ptr<std::vector<uint8_t>>& out_frame) {
    std::string cmd =
        "ffmpeg -loglevel error "
        "-fflags nobuffer -flags low_delay -analyzeduration 300000 -probesize 131072 "
        "-i \"" + sanitize_arg(video_src) + "\" "
        "-frames:v 1 -vf \"scale=" + std::to_string(kVideoDecW) + ":" + std::to_string(kVideoDecH) +
        ":flags=fast_bilinear\" -an -f rawvideo -pix_fmt rgb24 -";

    PipeProcess pp = start_pipe_process(cmd, false, false, 131072);
    if (!pp.ok) return false;

    auto frame = std::make_shared<std::vector<uint8_t>>(kVideoFrameBytes);
    size_t got = 0;
    auto start_tp = std::chrono::steady_clock::now();

    while (got < kVideoFrameBytes && !stop_flag && g_running) {
        DWORD avail = 0;
        if (!PeekNamedPipe(pp.hRead, nullptr, 0, nullptr, &avail, nullptr)) break;
        if (avail == 0) {
            if (WaitForSingleObject(pp.pi.hProcess, 0) == WAIT_OBJECT_0) break;
            auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::steady_clock::now() - start_tp).count();
            if (ms > 6000) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            continue;
        }
        DWORD to_read = static_cast<DWORD>(std::min<size_t>(kVideoFrameBytes - got, avail));
        DWORD r = 0;
        if (!ReadFile(pp.hRead, frame->data() + got, to_read, &r, nullptr) || r == 0) break;
        got += r;
    }

    kill_pipe_process(pp);
    if (got < kVideoFrameBytes) return false;
    out_frame = std::move(frame);
    return true;
}

DWORD WINAPI PrefetchManager::worker_proc(LPVOID param) {
    auto* self = static_cast<PrefetchManager*>(param);
    while (!self->stop && g_running) {
        Job job;
        bool has_job = false;
        std::string existing_vsrc, existing_asrc;

        EnterCriticalSection(&self->cs);
        if (!self->pending.empty()) {
            job = std::move(self->pending.front());
            self->pending.erase(self->pending.begin());
            self->queued_keys.erase(job.key);
            auto it = self->cache.find(job.key);
            bool has_url = (it != self->cache.end() && self->is_fresh(it->second));
            bool has_buf = (has_url && it->second.pcm_prebuf && !it->second.pcm_prebuf->empty());
            if (!has_buf) {
                if (has_url) {
                    existing_vsrc = it->second.video_src;
                    existing_asrc = it->second.audio_src;
                }
                self->active_key = job.key;
                has_job = true;
            }
        }
        LeaveCriticalSection(&self->cs);

        if (!has_job) {
            std::this_thread::sleep_for(std::chrono::milliseconds(60));
            continue;
        }

        std::string vsrc = existing_vsrc, asrc = existing_asrc, err;
        bool ok = !asrc.empty();
        if (!ok) {
            ok = resolve_stream(job.auth, job.url, job.audio_only, vsrc, asrc, err);
            if (ok) {
                EnterCriticalSection(&self->cs);
                if (self->cache.size() > 48) {
                    self->cache.clear();
                    self->prebuf_lru.clear();
                }
                auto& e = self->cache[job.key];
                e.video_src = vsrc;
                e.audio_src = asrc;
                e.fetched_at = std::chrono::steady_clock::now();
                LeaveCriticalSection(&self->cs);
            }
        }

        if (ok && !self->stop && g_running) {
            std::shared_ptr<std::vector<uint8_t>> pcm;
            bool pcm_comp = false;
            prebuffer_audio_5s(asrc, self->stop, pcm, pcm_comp);

            std::shared_ptr<std::vector<uint8_t>> fframe;
            if (!job.audio_only && !vsrc.empty() && !self->stop && g_running) {
                prebuffer_first_video_frame(vsrc, self->stop, fframe);
            }

            EnterCriticalSection(&self->cs);
            auto it = self->cache.find(job.key);
            if (it != self->cache.end()) {
                if (pcm) {
                    it->second.pcm_prebuf = std::move(pcm);
                    it->second.pcm_complete = pcm_comp;
                }
                if (fframe) {
                    it->second.first_frame_rgb = std::move(fframe);
                }
                // RAM cap: keep 5s PCM buffers for at most 3 tracks.
                self->prebuf_lru.erase(
                    std::remove(self->prebuf_lru.begin(), self->prebuf_lru.end(), job.key),
                    self->prebuf_lru.end());
                self->prebuf_lru.push_back(job.key);
                while (self->prebuf_lru.size() > 3) {
                    std::string old_k = self->prebuf_lru.front();
                    self->prebuf_lru.erase(self->prebuf_lru.begin());
                    auto oit = self->cache.find(old_k);
                    if (oit != self->cache.end()) {
                        oit->second.pcm_prebuf.reset();
                        oit->second.pcm_complete = false;
                        oit->second.first_frame_rgb.reset();
                    }
                }
            }
            self->active_key.clear();
            LeaveCriticalSection(&self->cs);
        } else {
            EnterCriticalSection(&self->cs);
            self->active_key.clear();
            LeaveCriticalSection(&self->cs);
        }
    }
    return 0;
}
