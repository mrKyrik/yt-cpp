#include "app_state.hpp"
#include "utils.hpp"

#include <filesystem>

const std::string kVersion = YT_CPP_VERSION;
const std::string kGitHubRepo = YT_CPP_REPO;
std::atomic<bool> g_running{true};
std::string kSavedCookieFile = "yt_cpp_cookies.txt";
std::string kPersistentProfileDir = "yt_cpp_profile";
std::string g_downloads_dir = "downloads";
std::vector<std::string> g_extra_ytdlp_args;
std::mutex g_profile_mtx;

std::atomic<int> g_volume{85};
std::atomic<bool> g_muted{false};

std::string get_app_data_dir() {
    wchar_t buf[4096]{};
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, 4096);
    if (n > 0 && n < 4096) {
        std::filesystem::path p = std::filesystem::path(std::wstring(buf, n)) / L"yt-cpp";
        std::error_code ec;
        std::filesystem::create_directories(p, ec);
        if (!ec) return wide_to_utf8(p.wstring());
    }
    return ".";
}

void init_app_paths() {
    std::error_code ec;
    // Preserve backward compatibility if the user already keeps cookies/profile in the working directory.
    if (std::filesystem::exists(std::filesystem::path(L"yt_cpp_cookies.txt"), ec) && !ec) {
        kSavedCookieFile = "yt_cpp_cookies.txt";
        kPersistentProfileDir = "yt_cpp_profile";
        return;
    }
    std::filesystem::path base(utf8_to_wide(get_app_data_dir()));
    kSavedCookieFile = wide_to_utf8((base / L"yt_cpp_cookies.txt").wstring());
    kPersistentProfileDir = wide_to_utf8((base / L"yt_cpp_profile").wstring());
}

std::string quote_cmd_arg(const std::string& arg) {
    std::string clean = sanitize_arg(arg);
    bool needs_quote = clean.empty();
    for (char c : clean) {
        if (c == ' ' || c == '\t' || c == '&' || c == '|' || c == '(' || c == ')' || c == '<' || c == '>' || c == '^') {
            needs_quote = true;
            break;
        }
    }
    if (!needs_quote) return clean;
    return "\"" + clean + "\"";
}

std::string join_extra_ytdlp_args() {
    std::string out;
    for (const auto& a : g_extra_ytdlp_args) {
        if (!out.empty()) out.push_back(' ');
        out.append(quote_cmd_arg(a));
    }
    return out;
}

BOOL WINAPI console_handler(DWORD signal) {
    if (signal == CTRL_C_EVENT || signal == CTRL_CLOSE_EVENT) {
        g_running = false;
        return TRUE;
    }
    return FALSE;
}

std::string VideoItem::url() const {
    if (!raw_url.empty()) return raw_url;
    if (is_playlist) return "https://music.youtube.com/playlist?list=" + id;
    return "https://www.youtube.com/watch?v=" + id;
}

std::string VideoItem::radio_url() const {
    if (is_external || id.empty()) return url();
    return "https://music.youtube.com/watch?v=" + id + "&list=RDAMVM" + id;
}

std::string VideoItem::preview_image_url() const {
    if (!thumbnail.empty() && thumbnail != "NA" &&
        (thumbnail.rfind("http://", 0) == 0 || thumbnail.rfind("https://", 0) == 0)) {
        return upgrade_thumb_url(thumbnail);
    }
    if (!is_external && !is_playlist && !id.empty()) {
        return "https://i.ytimg.com/vi/" + id + "/hqdefault.jpg";
    }
    return "";
}

bool VideoItem::is_square_cover() const {
    std::string u = preview_image_url();
    return u.find("googleusercontent.com") != std::string::npos ||
           u.find("ggpht.com") != std::string::npos;
}

bool looks_like_playlist_id(const std::string& id, const std::string& ie_key) {
    if (ie_key == "YoutubeTab") return true;
    if (id == "LM" || id == "LL" || id == "WL" || id == "RDMM") return true;
    if (id.size() > 13 &&
        (id.rfind("PL", 0) == 0 || id.rfind("RD", 0) == 0 || id.rfind("OLAK", 0) == 0)) {
        return true;
    }
    return false;
}

bool is_youtube_url(const std::string& url) {
    std::string low = to_lower_ascii(url);
    return low.find("youtube.com/") != std::string::npos ||
           low.find("youtu.be/") != std::string::npos ||
           low.find("youtube-nocookie.com/") != std::string::npos;
}

bool is_direct_media_url(const std::string& url) {
    std::string low = to_lower_ascii(url);
    if (low.rfind("http://", 0) != 0 && low.rfind("https://", 0) != 0) return false;
    size_t q = low.find_first_of("?#");
    std::string path = (q == std::string::npos) ? low : low.substr(0, q);
    static const char* kExts[] = {".mp4", ".m3u8", ".webm", ".mkv", ".mov", ".mp3", ".m4a", ".aac", ".flac", ".ogg", ".wav"};
    for (const char* ext : kExts) {
        size_t elen = std::char_traits<char>::length(ext);
        if (path.size() > elen && path.compare(path.size() - elen, elen, ext) == 0) {
            return true;
        }
    }
    return false;
}
