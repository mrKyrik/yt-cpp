#include "lyrics_info.hpp"
#include "input_hud.hpp"
#include "json_cookies.hpp"
#include "utils.hpp"
#include "winhttp_wic.hpp"
#include "ytdlp_worker.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <sstream>
#include <thread>
#include <utility>

TrackInfoManager g_track_info;

namespace {

std::string trim_str(std::string s) {
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) s.pop_back();
    size_t i = 0;
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n')) ++i;
    return s.substr(i);
}

std::string url_encode(const std::string& s) {
    static const char* kHex = "0123456789ABCDEF";
    std::string out;
    out.reserve(s.size() * 3);
    for (unsigned char c : s) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else if (c == ' ') {
            out.append("%20");
        } else {
            out.push_back('%');
            out.push_back(kHex[(c >> 4) & 0x0F]);
            out.push_back(kHex[c & 0x0F]);
        }
    }
    return out;
}

std::string normalize_match_str(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    bool last_sp = true;
    for (unsigned char c : s) {
        if (std::isalnum(c)) {
            out.push_back(static_cast<char>(std::tolower(c)));
            last_sp = false;
        } else if (!last_sp && (c == ' ' || c == '-' || c == '_' || c == '/')) {
            out.push_back(' ');
            last_sp = true;
        }
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

bool artists_match_loosely(const std::string& a, const std::string& b) {
    std::string na = normalize_match_str(a);
    std::string nb = normalize_match_str(b);
    if (na.empty() || nb.empty()) return false;
    if (na == nb) return true;
    if (na.find(nb) != std::string::npos || nb.find(na) != std::string::npos) return true;
    return false;
}

std::string strip_bracket_noise(std::string s) {
    static const char* kNoiseWords[] = {
        "official", "video", "audio", "lyric", "lyrics", "music video",
        "hd", "4k", "hq", "mv", "m/v", "visualizer", "remaster", "topic",
        "vevo", "live", "version", "edit", "feat.", "ft.", "prod."
    };

    auto is_noisy = [](const std::string& inner) {
        std::string low = to_lower_ascii(inner);
        for (const char* w : kNoiseWords) {
            if (low.find(w) != std::string::npos) return true;
        }
        return false;
    };

    for (auto [open_c, close_c] : {std::pair{'(', ')'}, std::pair{'[', ']'}}) {
        size_t pos = 0;
        while ((pos = s.find(open_c, pos)) != std::string::npos) {
            size_t end = s.find(close_c, pos + 1);
            if (end == std::string::npos) break;
            std::string inside = s.substr(pos + 1, end - pos - 1);
            if (is_noisy(inside)) {
                s.erase(pos, end - pos + 1);
            } else {
                pos = end + 1;
            }
        }
    }
    return trim_str(s);
}

std::string clean_artist_name(std::string s) {
    const std::string topic = " - Topic";
    if (s.size() > topic.size() && s.compare(s.size() - topic.size(), topic.size(), topic) == 0) {
        s.erase(s.size() - topic.size());
    }
    const std::string vevo = "VEVO";
    if (s.size() > vevo.size() && s.compare(s.size() - vevo.size(), vevo.size(), vevo) == 0) {
        s.erase(s.size() - vevo.size());
    }
    return trim_str(s);
}

void split_artist_and_track(const std::string& title, const std::string& channel,
                            std::string& out_artist, std::string& out_track) {
    std::string cleaned_title = strip_bracket_noise(title);
    size_t sep = cleaned_title.find(" - ");
    if (sep == std::string::npos) sep = cleaned_title.find(" – ");
    if (sep == std::string::npos) sep = cleaned_title.find(" — ");

    if (sep != std::string::npos) {
        out_artist = trim_str(cleaned_title.substr(0, sep));
        size_t after = sep + (cleaned_title[sep + 1] == '-' ? 3 : 5);
        if (after <= cleaned_title.size()) {
            out_track = trim_str(cleaned_title.substr(after));
        }
    }
    if (out_track.empty()) {
        out_track = cleaned_title;
    }
    if (out_artist.empty()) {
        out_artist = clean_artist_name(channel);
    }
}

bool extract_json_bool(const std::string& json, const std::string& key) {
    std::string needle = "\"" + key + "\"";
    size_t pos = json.find(needle);
    if (pos == std::string::npos) return false;
    pos += needle.size();
    skip_ws(json, pos);
    if (pos >= json.size() || json[pos] != ':') return false;
    ++pos;
    skip_ws(json, pos);
    return json.compare(pos, 4, "true") == 0;
}

double extract_json_double(const std::string& json, const std::string& key) {
    std::string needle = "\"" + key + "\"";
    size_t pos = json.find(needle);
    if (pos == std::string::npos) return 0.0;
    pos += needle.size();
    skip_ws(json, pos);
    if (pos >= json.size() || json[pos] != ':') return 0.0;
    ++pos;
    skip_ws(json, pos);
    return std::strtod(json.c_str() + pos, nullptr);
}

std::vector<LyricLine> parse_plain_lyrics(const std::string& text) {
    std::vector<LyricLine> out;
    std::istringstream iss(text);
    std::string line;
    while (std::getline(iss, line)) {
        line = trim_str(line);
        if (!line.empty()) out.push_back({-1.0, line});
    }
    return out;
}

bool parse_lrclib_object(const std::string& obj_json, LyricsData& out) {
    if (extract_json_bool(obj_json, "instrumental")) {
        out.loaded = true;
        out.instrumental = true;
        out.synced = false;
        out.not_found = false;
        out.source = "LRCLIB";
        return true;
    }

    std::string synced = extract_json_field_str(obj_json, "syncedLyrics");
    if (!synced.empty()) {
        auto parsed = parse_lrc_text(synced);
        if (!parsed.empty()) {
            out.lines = std::move(parsed);
            out.loaded = true;
            out.synced = true;
            out.instrumental = false;
            out.not_found = false;
            out.source = "LRCLIB";
            return true;
        }
    }

    std::string plain = extract_json_field_str(obj_json, "plainLyrics");
    if (!plain.empty()) {
        auto parsed = parse_plain_lyrics(plain);
        if (!parsed.empty()) {
            out.lines = std::move(parsed);
            out.loaded = true;
            out.synced = false;
            out.instrumental = false;
            out.not_found = false;
            out.source = "LRCLIB";
            return true;
        }
    }
    return false;
}

std::vector<std::string> split_json_array_objects(const std::string& json) {
    std::vector<std::string> objs;
    size_t i = 0;
    skip_ws(json, i);
    if (i >= json.size() || json[i] != '[') return objs;
    ++i;
    while (i < json.size()) {
        skip_ws(json, i);
        if (i >= json.size() || json[i] == ']') break;
        if (json[i] == ',') { ++i; continue; }
        if (json[i] != '{') { skip_json_value(json, i); continue; }
        size_t start = i;
        skip_json_value(json, i);
        objs.push_back(json.substr(start, i - start));
    }
    return objs;
}

double score_lrclib_candidate(const std::string& obj, const LyricsData& cand,
                              const std::string& want_artist, const std::string& want_track,
                              int want_dur_sec) {
    std::string got_artist = extract_json_field_str(obj, "artistName");
    std::string got_track = extract_json_field_str(obj, "trackName");
    double got_dur = extract_json_double(obj, "duration");

    // Strongly reject obvious wrong-song matches.
    if (want_dur_sec > 10 && got_dur > 1.0 && std::abs(got_dur - want_dur_sec) > 25.0) {
        return -1000.0;
    }

    double score = 0.0;
    if (artists_match_loosely(got_artist, want_artist)) score += 60.0;
    if (artists_match_loosely(got_track, want_track)) score += 50.0;

    if (want_dur_sec > 10 && got_dur > 1.0) {
        double diff = std::abs(got_dur - want_dur_sec);
        score += std::max(0.0, 30.0 - diff * 1.5);
    }

    if (cand.synced) score += 25.0;
    // Prefer richer / fuller lyric entries among duplicates.
    score += std::min(30.0, static_cast<double>(cand.lines.size()) * 0.6);
    if (cand.instrumental) score += 10.0;
    return score;
}

LyricsData fetch_lyrics_lrclib(const std::string& artist, const std::string& track,
                               const std::string& album, int duration_sec) {
    LyricsData best;
    double best_score = 35.0; // Minimum confidence threshold to avoid wrong-song lyrics.

    auto consider = [&](const std::string& obj) {
        LyricsData cand;
        if (!parse_lrclib_object(obj, cand)) return;
        double sc = score_lrclib_candidate(obj, cand, artist, track, duration_sec);
        if (sc > best_score) {
            best_score = sc;
            best = std::move(cand);
        }
    };

    // 1. Exact/fuzzy /api/get when we have artist & track.
    if (!artist.empty() && !track.empty()) {
        std::string url = "https://lrclib.net/api/get?artist_name=" + url_encode(artist) +
                          "&track_name=" + url_encode(track);
        if (!album.empty()) url += "&album_name=" + url_encode(album);
        if (duration_sec > 10) url += "&duration=" + std::to_string(duration_sec);

        std::string body;
        DWORD status = 0;
        if (http_get_text(url, L"Accept: application/json\r\n", body, &status) && status == 200) {
            consider(body);
        }
    }

    // 2. Search /api/search?q=... and rank ALL candidates by artist/track/duration/richness.
    std::string query = trim_str((artist.empty() ? "" : (artist + " ")) + track);
    if (!query.empty()) {
        std::string url = "https://lrclib.net/api/search?q=" + url_encode(query);
        std::string body;
        DWORD status = 0;
        if (http_get_text(url, L"Accept: application/json\r\n", body, &status) && status == 200) {
            for (const auto& obj : split_json_array_objects(body)) {
                consider(obj);
            }
        }
    }

    if (!best.loaded) {
        best.loaded = true;
        best.not_found = true;
    }
    return best;
}

std::string strip_html_tags(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    bool in_tag = false;
    for (char c : s) {
        if (c == '<') { in_tag = true; continue; }
        if (c == '>') { in_tag = false; continue; }
        if (!in_tag) out.push_back(c);
    }
    // Decode common HTML entities found in YouTube VTT captions.
    auto replace_all = [&](const std::string& from, const std::string& to) {
        size_t pos = 0;
        while ((pos = out.find(from, pos)) != std::string::npos) {
            out.replace(pos, from.size(), to);
            pos += to.size();
        }
    };
    replace_all("&amp;", "&");
    replace_all("&quot;", "\"");
    replace_all("&#39;", "'");
    replace_all("&lt;", "<");
    replace_all("&gt;", ">");
    return trim_str(out);
}

double parse_sub_timestamp(const std::string& ts) {
    // Supports HH:MM:SS.mmm, MM:SS.mmm, HH:MM:SS,mmm
    std::string s = trim_str(ts);
    for (char& c : s) if (c == ',') c = '.';
    std::vector<std::string> parts;
    std::istringstream iss(s);
    std::string tok;
    while (std::getline(iss, tok, ':')) parts.push_back(tok);
    if (parts.size() == 3) {
        return std::atoi(parts[0].c_str()) * 3600.0 +
               std::atoi(parts[1].c_str()) * 60.0 +
               std::strtod(parts[2].c_str(), nullptr);
    }
    if (parts.size() == 2) {
        return std::atoi(parts[0].c_str()) * 60.0 +
               std::strtod(parts[1].c_str(), nullptr);
    }
    return -1.0;
}

LyricsData fetch_lyrics_youtube_captions(const AuthConfig& auth, const std::string& url) {
    LyricsData out;
    std::string sub_url, ext;
    if (!fetch_subtitle_url(auth, url, sub_url, ext)) return out;

    std::string body;
    DWORD status = 0;
    if (!http_get_text(sub_url, nullptr, body, &status) || status < 200 || status >= 300) return out;

    auto lines = parse_vtt_srt_text(body);
    if (!lines.empty()) {
        out.lines = std::move(lines);
        out.loaded = true;
        out.synced = true;
        out.not_found = false;
        out.source = "YT Captions";
    }
    return out;
}

TrackMetrics fetch_rich_metrics(const AuthConfig& auth, const VideoItem& item) {
    TrackMetrics m;
    m.channel = item.channel;
    m.track = item.title;
    if (item.is_direct_media) {
        m.extractor = "Direct Media";
        m.loaded = true;
        return m;
    }

    std::string resp = g_ytdlp.meta_raw(auth.ytdlp_flag, item.url());
    if (resp.empty() || (resp.find("\"ok\":true") == std::string::npos &&
                         resp.find("\"ok\": true") == std::string::npos)) {
        m.failed = true;
        m.loaded = true;
        return m;
    }

    m.channel = extract_json_field_str(resp, "channel");
    if (m.channel.empty()) m.channel = item.channel;
    m.channel_url = extract_json_field_str(resp, "channel_url");
    m.artist = extract_json_field_str(resp, "artist");
    m.track = extract_json_field_str(resp, "track");
    m.album = extract_json_field_str(resp, "album");
    m.view_count = extract_json_field_str(resp, "view_count");
    m.like_count = extract_json_field_str(resp, "like_count");
    m.comment_count = extract_json_field_str(resp, "comment_count");
    m.sub_count = extract_json_field_str(resp, "sub_count");
    m.upload_date = extract_json_field_str(resp, "upload_date");
    m.release_year = extract_json_field_str(resp, "release_year");
    m.extractor = extract_json_field_str(resp, "extractor");
    m.tags = extract_json_field_str(resp, "tags");
    m.description = extract_json_field_str(resp, "description");
    m.duration_sec = extract_json_double(resp, "duration_sec");
    m.loaded = true;
    return m;
}

void draw_box(std::string& ui, int x, int y, int w, int h,
              uint8_t bgR, uint8_t bgG, uint8_t bgB,
              uint8_t brR, uint8_t brG, uint8_t brB,
              const std::string& tag, uint8_t tagR, uint8_t tagG, uint8_t tagB) {
    auto goto_xy = [&](int r, int c) {
        ui.append("\x1b[" + std::to_string(r) + ";" + std::to_string(c) + "H");
    };
    int tag_vis = static_cast<int>(utf8_char_count(tag));
    goto_xy(y, x);
    append_bg(ui, bgR, bgG, bgB);
    append_fg(ui, brR, brG, brB);
    ui.append("╭─");
    append_fg(ui, tagR, tagG, tagB);
    ui.append("\x1b[1m" + tag + "\x1b[0m");
    append_bg(ui, bgR, bgG, bgB);
    append_fg(ui, brR, brG, brB);
    ui.append(repeat_str("─", std::max(0, w - tag_vis - 3)) + "╮\x1b[0m");

    for (int r = 1; r < h - 1; ++r) {
        goto_xy(y + r, x);
        append_bg(ui, bgR, bgG, bgB);
        append_fg(ui, brR, brG, brB);
        ui.append("│" + std::string(static_cast<size_t>(std::max(0, w - 2)), ' ') + "│\x1b[0m");
    }

    goto_xy(y + h - 1, x);
    append_bg(ui, bgR, bgG, bgB);
    append_fg(ui, brR, brG, brB);
    ui.append("╰" + repeat_str("─", std::max(0, w - 2)) + "╯\x1b[0m");
}

} // namespace

std::string format_compact_count(const std::string& raw_digits) {
    if (raw_digits.empty()) return "";
    for (char c : raw_digits) {
        if (!std::isdigit(static_cast<unsigned char>(c))) return raw_digits;
    }
    double val = std::strtod(raw_digits.c_str(), nullptr);
    char buf[32];
    if (val >= 1'000'000'000.0) std::snprintf(buf, sizeof(buf), "%.1fB", val / 1'000'000'000.0);
    else if (val >= 1'000'000.0) std::snprintf(buf, sizeof(buf), "%.1fM", val / 1'000'000.0);
    else if (val >= 10'000.0) std::snprintf(buf, sizeof(buf), "%.0fK", val / 1'000.0);
    else if (val >= 1'000.0) std::snprintf(buf, sizeof(buf), "%.1fK", val / 1'000.0);
    else std::snprintf(buf, sizeof(buf), "%.0f", val);
    return buf;
}

std::string format_upload_date(const std::string& yyyymmdd) {
    if (yyyymmdd.size() == 8) {
        bool all_d = true;
        for (char c : yyyymmdd) if (!std::isdigit(static_cast<unsigned char>(c))) all_d = false;
        if (all_d) {
            return yyyymmdd.substr(0, 4) + "-" + yyyymmdd.substr(4, 2) + "-" + yyyymmdd.substr(6, 2);
        }
    }
    return yyyymmdd;
}

std::vector<LyricLine> parse_lrc_text(const std::string& lrc) {
    std::vector<LyricLine> out;
    std::istringstream iss(lrc);
    std::string raw_line;
    while (std::getline(iss, raw_line)) {
        raw_line = trim_str(raw_line);
        if (raw_line.empty() || raw_line[0] != '[') continue;

        std::vector<double> stamps;
        size_t pos = 0;
        while (pos < raw_line.size() && raw_line[pos] == '[') {
            size_t close = raw_line.find(']', pos + 1);
            if (close == std::string::npos) break;
            std::string tag = raw_line.substr(pos + 1, close - pos - 1);
            pos = close + 1;

            size_t colon = tag.find(':');
            if (colon == std::string::npos || colon == 0) continue;
            bool min_ok = true;
            for (size_t k = 0; k < colon; ++k) {
                if (!std::isdigit(static_cast<unsigned char>(tag[k]))) { min_ok = false; break; }
            }
            if (!min_ok) continue;
            int mins = std::atoi(tag.substr(0, colon).c_str());
            std::string sec_part = tag.substr(colon + 1);
            if (sec_part.empty() || !std::isdigit(static_cast<unsigned char>(sec_part[0]))) continue;
            double secs = std::strtod(sec_part.c_str(), nullptr);
            stamps.push_back(mins * 60.0 + secs);
        }

        if (stamps.empty()) continue;
        std::string lyric = trim_str(raw_line.substr(pos));
        if (lyric.empty()) continue; // Skip blank spacing timestamps so lines stay readable.
        for (double t : stamps) {
            out.push_back({t, lyric});
        }
    }

    std::sort(out.begin(), out.end(), [](const LyricLine& a, const LyricLine& b) {
        return a.time_sec < b.time_sec;
    });
    return out;
}

std::vector<LyricLine> parse_vtt_srt_text(const std::string& text) {
    std::vector<LyricLine> out;
    std::istringstream iss(text);
    std::string line;
    double cur_time = -1.0;
    std::string last_pushed;

    while (std::getline(iss, line)) {
        line = trim_str(line);
        if (line.empty()) {
            cur_time = -1.0;
            continue;
        }
        size_t arrow = line.find("-->");
        if (arrow != std::string::npos) {
            cur_time = parse_sub_timestamp(line.substr(0, arrow));
            continue;
        }
        if (cur_time < 0.0) continue;
        if (line.rfind("WEBVTT", 0) == 0 || line.rfind("NOTE", 0) == 0 || line.rfind("Kind:", 0) == 0 ||
            line.rfind("Language:", 0) == 0) {
            continue;
        }
        std::string clean = strip_html_tags(line);
        if (clean.empty() || clean == last_pushed) continue;
        last_pushed = clean;
        out.push_back({cur_time, clean});
    }
    return out;
}

int get_active_lyric_index(const LyricsData& lyrics, double cur_sec, double total_sec, double offset_sec) {
    if (!lyrics.loaded || lyrics.lines.empty()) return -1;
    double t = cur_sec + offset_sec;
    if (lyrics.synced) {
        // Pre-intro fix: return -1 while playback is before the very first lyric line.
        if (t + 0.15 < lyrics.lines[0].time_sec) return -1;
        int active = 0;
        for (int i = 0; i < static_cast<int>(lyrics.lines.size()); ++i) {
            if (lyrics.lines[i].time_sec <= t + 0.15) active = i;
            else break;
        }
        return active;
    }
    if (total_sec > 1.0) {
        double ratio = std::clamp(t / total_sec, 0.0, 1.0);
        return std::clamp(static_cast<int>(ratio * (lyrics.lines.size() - 1)),
                          0, static_cast<int>(lyrics.lines.size()) - 1);
    }
    return 0;
}

void TrackInfoManager::init() {
    stop = false;
    worker = CreateThread(nullptr, 0, worker_proc, this, 0, nullptr);
}

void TrackInfoManager::shutdown() {
    stop = true;
    if (worker) {
        WaitForSingleObject(worker, 1500);
        CloseHandle(worker);
        worker = nullptr;
    }
}

void TrackInfoManager::request(const AuthConfig& auth, const VideoItem& item) {
    if (item.id.empty() && item.raw_url.empty()) return;
    std::string key = item.url();
    std::lock_guard<std::mutex> lk(mtx);
    auto it = cache.find(key);
    if (it != cache.end() && it->second.meta_done && it->second.lyrics_done) return;
    if (active_key == key) return;
    for (const auto& j : pending) {
        if (j.key == key) return;
    }
    if (pending.size() >= 4) pending.erase(pending.begin());
    pending.push_back({key, auth, item});
}

TrackInfoSnapshot TrackInfoManager::get_snapshot(const std::string& key) {
    TrackInfoSnapshot snap;
    std::lock_guard<std::mutex> lk(mtx);
    auto it = cache.find(key);
    if (it != cache.end()) {
        snap.metrics = it->second.metrics;
        snap.lyrics = it->second.lyrics;
        snap.meta_loading = !it->second.meta_done;
        snap.lyrics_loading = !it->second.lyrics_done;
    }
    return snap;
}

void TrackInfoManager::fetch_entry_async(TrackInfoManager* self, const Job& job) {
    struct LyricsTask {
        std::string artist;
        std::string track;
        int dur_sec = 0;
        LyricsData result;
    };

    std::string guess_artist, guess_track;
    split_artist_and_track(job.item.title, job.item.channel, guess_artist, guess_track);

    int guess_dur = 0;
    {
        std::istringstream iss(job.item.duration);
        std::vector<int> p;
        std::string tok;
        while (std::getline(iss, tok, ':')) {
            if (!tok.empty() && std::isdigit(static_cast<unsigned char>(tok[0]))) p.push_back(std::atoi(tok.c_str()));
        }
        if (p.size() == 2) guess_dur = p[0] * 60 + p[1];
        else if (p.size() == 3) guess_dur = p[0] * 3600 + p[1] * 60 + p[2];
    }

    auto* lt = new LyricsTask{guess_artist, guess_track, guess_dur, {}};
    HANDLE lth = CreateThread(nullptr, 0, [](LPVOID p) -> DWORD {
        auto* t = static_cast<LyricsTask*>(p);
        t->result = fetch_lyrics_lrclib(t->artist, t->track, "", t->dur_sec);
        return 0;
    }, lt, 0, nullptr);

    TrackMetrics m = fetch_rich_metrics(job.auth, job.item);
    {
        std::lock_guard<std::mutex> lk(self->mtx);
        if (self->cache.size() >= 24) self->cache.clear();
        auto& e = self->cache[job.key];
        e.metrics = m;
        e.meta_done = true;
    }
    self->dirty = true;

    LyricsData lyrics;
    if (lth) {
        WaitForSingleObject(lth, 12000);
        CloseHandle(lth);
        lyrics = std::move(lt->result);
    }
    delete lt;

    // Retry LRCLIB if yt-dlp gave cleaner artist/track/album metadata.
    int refined_dur = (m.duration_sec > 1.0) ? static_cast<int>(m.duration_sec) : guess_dur;
    if ((!lyrics.loaded || lyrics.not_found || !lyrics.synced || lyrics.lines.size() < 4) &&
        !self->stop && g_running) {
        std::string refined_artist = !m.artist.empty() ? clean_artist_name(m.artist) : guess_artist;
        std::string refined_track = !m.track.empty() ? m.track : guess_track;
        bool changed = (refined_artist != guess_artist || refined_track != guess_track || !m.album.empty());
        if (changed) {
            LyricsData retry = fetch_lyrics_lrclib(refined_artist, refined_track, m.album, refined_dur);
            if (retry.loaded && !retry.not_found &&
                (retry.lines.size() > lyrics.lines.size() || (retry.synced && !lyrics.synced))) {
                lyrics = std::move(retry);
            }
        }
    }

    // Fallback to YouTube subtitles / automatic captions when LRCLIB misses or is very sparse.
    bool sparse = (!lyrics.loaded || lyrics.not_found ||
                   (!lyrics.instrumental && refined_dur > 60 && lyrics.lines.size() < 4));
    if (sparse && !job.item.is_direct_media && !self->stop && g_running) {
        LyricsData yt_caps = fetch_lyrics_youtube_captions(job.auth, job.item.url());
        if (yt_caps.loaded && yt_caps.lines.size() > lyrics.lines.size()) {
            lyrics = std::move(yt_caps);
        }
    }

    {
        std::lock_guard<std::mutex> lk(self->mtx);
        auto& e = self->cache[job.key];
        e.lyrics = std::move(lyrics);
        e.lyrics_done = true;
        self->active_key.clear();
    }
    self->dirty = true;
}

DWORD WINAPI TrackInfoManager::worker_proc(LPVOID param) {
    auto* self = static_cast<TrackInfoManager*>(param);
    while (!self->stop && g_running) {
        Job job;
        bool has_job = false;
        {
            std::lock_guard<std::mutex> lk(self->mtx);
            if (!self->pending.empty()) {
                job = std::move(self->pending.back());
                self->pending.pop_back();
                self->active_key = job.key;
                has_job = true;
            }
        }
        if (!has_job) {
            std::this_thread::sleep_for(std::chrono::milliseconds(40));
            continue;
        }
        fetch_entry_async(self, job);
    }
    return 0;
}

// Minimal secondary metrics card (no duplicate title, artist, visualizer, or audio bar).
void draw_metrics_panel(std::string& ui, int x, int y, int w, int h,
                        const VideoItem& item, const TrackMetrics& m, bool meta_loading) {
    if (w < 26 || h < 7) return;

    const uint8_t bgR = 14, bgG = 18, bgB = 28;
    const uint8_t brR = 72, brG = 78, brB = 112;
    const int inner_w = w - 4;

    draw_box(ui, x, y, w, h, bgR, bgG, bgB, brR, brG, brB, " ● METRICS ", 168, 178, 212);

    auto goto_xy = [&](int r, int c) {
        ui.append("\x1b[" + std::to_string(r) + ";" + std::to_string(c) + "H");
    };

    int r = y + 1;
    const int max_r = y + h - 2;

    auto draw_row = [&](const std::string& label, const std::string& val,
                        uint8_t valR = 225, uint8_t valG = 232, uint8_t valB = 245) {
        if (r >= max_r) return;
        int lvis = static_cast<int>(utf8_char_count(label));
        int avail = std::max(4, inner_w - lvis);
        goto_xy(r++, x + 2);
        append_bg(ui, bgR, bgG, bgB);
        append_fg(ui, 118, 128, 152);
        ui.append(label);
        append_fg(ui, valR, valG, valB);
        ui.append(utf8_truncate(val, static_cast<size_t>(avail)) + "\x1b[0m");
    };

    if (meta_loading) {
        goto_xy(r, x + 2);
        append_bg(ui, bgR, bgG, bgB);
        append_fg(ui, 128, 138, 165);
        ui.append(utf8_truncate("Loading metrics...", static_cast<size_t>(inner_w)) + "\x1b[0m");
    } else {
        if (!m.album.empty() || !m.release_year.empty()) {
            std::string alb = m.album.empty() ? "—" : m.album;
            if (!m.release_year.empty()) alb += " (" + m.release_year + ")";
            draw_row("Album    : ", alb, 210, 155, 248);
        }
        draw_row("Views    : ", m.view_count.empty() ? "—" : format_compact_count(m.view_count));
        draw_row("Likes    : ", m.like_count.empty() ? "—" : format_compact_count(m.like_count));
        draw_row("Comments : ", m.comment_count.empty() ? "—" : format_compact_count(m.comment_count));
        if (!m.sub_count.empty()) {
            draw_row("Subs     : ", format_compact_count(m.sub_count), 130, 218, 240);
        }
        draw_row("Published: ", m.upload_date.empty() ? "—" : format_upload_date(m.upload_date));
        std::string src = m.extractor.empty() ? (item.is_external ? "External" : "YouTube") : m.extractor;
        draw_row("Source   : ", src, 150, 162, 188);
    }

    // Bottom subtle hint pointing to the full scrollable [I] Info overlay.
    goto_xy(max_r, x + 2);
    append_bg(ui, bgR, bgG, bgB);
    append_fg(ui, 118, 132, 162);
    ui.append(utf8_truncate("[I] Full Info • Channel • Album", static_cast<size_t>(inner_w)) + "\x1b[0m");
}

void draw_lyrics_panel(std::string& ui, int x, int y, int w, int h,
                       const LyricsData& lyrics, bool lyrics_loading,
                       double cur_sec, double total_sec, double offset_sec) {
    if (w < 28 || h < 7) return;

    const uint8_t bgR = 14, bgG = 18, bgB = 28;
    const uint8_t brR = lyrics.synced ? 195 : 105;
    const uint8_t brG = lyrics.synced ? 78 : 95;
    const uint8_t brB = lyrics.synced ? 148 : 135;
    const int inner_w = w - 4;

    std::string offset_tag;
    if (std::abs(offset_sec) >= 0.05) {
        char ob[24];
        std::snprintf(ob, sizeof(ob), " (%+.1fs)", offset_sec);
        offset_tag = ob;
    }

    std::string src_tag = lyrics.source.empty() ? "" : (" • " + lyrics.source);
    std::string tag = lyrics_loading
                          ? " ♫ LYRICS (LOADING...) "
                          : (lyrics.synced
                                 ? (" ♫ SYNCED LYRICS" + src_tag + offset_tag + " ")
                                 : (lyrics.instrumental
                                        ? " ♫ LYRICS "
                                        : (lyrics.not_found ? " ♫ LYRICS " : (" ♫ PLAIN LYRICS" + src_tag + " "))));

    draw_box(ui, x, y, w, h, bgR, bgG, bgB, brR, brG, brB, tag, 255, 120, 195);

    auto goto_xy = [&](int r, int c) {
        ui.append("\x1b[" + std::to_string(r) + ";" + std::to_string(c) + "H");
    };

    const int content_top = y + 1;
    const int content_h = std::max(1, h - 2);
    const int mid_r = content_top + content_h / 2;

    if (lyrics_loading) {
        std::string msg = "♪ Searching LRCLIB / captions...";
        int pad = std::max(0, (inner_w - static_cast<int>(utf8_char_count(msg))) / 2);
        goto_xy(mid_r, x + 2 + pad);
        append_bg(ui, bgR, bgG, bgB);
        append_fg(ui, 150, 165, 192);
        ui.append(utf8_truncate(msg, static_cast<size_t>(inner_w)) + "\x1b[0m");
        return;
    }

    if (lyrics.instrumental) {
        std::string msg = "♪ Instrumental track — enjoy the music!";
        int pad = std::max(0, (inner_w - static_cast<int>(utf8_char_count(msg))) / 2);
        goto_xy(mid_r, x + 2 + pad);
        append_bg(ui, bgR, bgG, bgB);
        append_fg(ui, 235, 175, 220);
        ui.append(utf8_truncate(msg, static_cast<size_t>(inner_w)) + "\x1b[0m");
        return;
    }

    if (lyrics.not_found || lyrics.lines.empty()) {
        std::string msg = "No lyrics found for this track.";
        int pad = std::max(0, (inner_w - static_cast<int>(utf8_char_count(msg))) / 2);
        goto_xy(mid_r, x + 2 + pad);
        append_bg(ui, bgR, bgG, bgB);
        append_fg(ui, 125, 138, 162);
        ui.append(utf8_truncate(msg, static_cast<size_t>(inner_w)) + "\x1b[0m");
        return;
    }

    int active = get_active_lyric_index(lyrics, cur_sec, total_sec, offset_sec);
    int n_lines = static_cast<int>(lyrics.lines.size());

    // Keep the active line roughly 38% down; during intro (active == -1), start at line 0 with all dimmed.
    int anchor_offset = std::max(1, (content_h * 38) / 100);
    int start_idx = (active >= 0) ? std::max(0, active - anchor_offset) : 0;

    int cur_r = content_top;
    int max_r = content_top + content_h - 1;

    if (active == -1 && cur_r <= max_r) {
        goto_xy(cur_r++, x + 2);
        append_bg(ui, bgR, bgG, bgB);
        append_fg(ui, 190, 125, 170);
        std::string intro = "♪ Intro...  (vocals at " + format_mmss(static_cast<int>(lyrics.lines[0].time_sec)) + ")";
        ui.append(utf8_truncate(intro, static_cast<size_t>(inner_w)) + "\x1b[0m");
    }

    for (int i = start_idx; i < n_lines && cur_r <= max_r; ++i) {
        bool is_active = (active >= 0 && i == active);
        int dist = (active >= 0) ? std::abs(i - active) : (i + 2);

        uint8_t fgR, fgG, fgB;
        uint8_t rowBgR = bgR, rowBgG = bgG, rowBgB = bgB;
        if (is_active) {
            fgR = 255; fgG = 255; fgB = 255;
            rowBgR = 40; rowBgG = 24; rowBgB = 50;
        } else if (dist == 1) {
            fgR = 186; fgG = 196; fgB = 216;
        } else if (dist == 2) {
            fgR = 128; fgG = 138; fgB = 160;
        } else {
            fgR = 78; fgG = 86; fgB = 108;
        }

        int wrap_w = std::max(10, inner_w - 2);
        auto wrapped = utf8_wrap(lyrics.lines[i].text, static_cast<size_t>(wrap_w), is_active ? 2 : 1);
        if (wrapped.empty()) continue;

        for (size_t li = 0; li < wrapped.size() && cur_r <= max_r; ++li) {
            goto_xy(cur_r, x + 1);
            append_bg(ui, rowBgR, rowBgG, rowBgB);
            ui.append(std::string(static_cast<size_t>(w - 2), ' '));

            goto_xy(cur_r, x + 2);
            append_bg(ui, rowBgR, rowBgG, rowBgB);
            if (is_active) {
                append_fg(ui, 255, 85, 165);
                ui.append(li == 0 ? "▌ " : "  ");
                append_fg(ui, fgR, fgG, fgB);
                ui.append("\x1b[1m" + wrapped[li] + "\x1b[0m");
            } else {
                append_fg(ui, fgR, fgG, fgB);
                ui.append("  " + wrapped[li] + "\x1b[0m");
            }
            cur_r++;
        }
    }
}
