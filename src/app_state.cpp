#include "app_state.hpp"
#include "utils.hpp"

std::atomic<bool> g_running{true};
const std::string kSavedCookieFile = "yt_cpp_cookies.txt";
const std::string kPersistentProfileDir = "yt_cpp_profile";
std::mutex g_profile_mtx;

std::atomic<int> g_volume{85};
std::atomic<bool> g_muted{false};

BOOL WINAPI console_handler(DWORD signal) {
    if (signal == CTRL_C_EVENT || signal == CTRL_CLOSE_EVENT) {
        g_running = false;
        return TRUE;
    }
    return FALSE;
}

std::string VideoItem::url() const {
    if (is_playlist) return "https://music.youtube.com/playlist?list=" + id;
    return "https://www.youtube.com/watch?v=" + id;
}

std::string VideoItem::radio_url() const {
    return "https://music.youtube.com/watch?v=" + id + "&list=RDAMVM" + id;
}

std::string VideoItem::preview_image_url() const {
    if (!thumbnail.empty() && thumbnail != "NA" &&
        (thumbnail.rfind("http://", 0) == 0 || thumbnail.rfind("https://", 0) == 0)) {
        return upgrade_thumb_url(thumbnail);
    }
    if (!is_playlist && !id.empty()) {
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
