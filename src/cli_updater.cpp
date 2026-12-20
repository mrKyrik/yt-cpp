#include "cli_updater.hpp"
#include "app_state.hpp"
#include "json_cookies.hpp"
#include "platform.hpp"
#include "process.hpp"
#include "utils.hpp"

#include <bcrypt.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace {

std::string trim_line(std::string s) {
    while (!s.empty() && (s.back() == '\r' || s.back() == '\n' || s.back() == ' ' || s.back() == '\t')) s.pop_back();
    size_t i = 0;
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) ++i;
    return s.substr(i);
}

std::string first_line(const std::string& s) {
    size_t nl = s.find_first_of("\r\n");
    return trim_line(nl == std::string::npos ? s : s.substr(0, nl));
}

std::vector<int> parse_semver_parts(const std::string& raw) {
    std::string s = raw;
    if (!s.empty() && (s[0] == 'v' || s[0] == 'V')) s.erase(s.begin());
    size_t dash = s.find_first_of("-+");
    if (dash != std::string::npos) s = s.substr(0, dash);
    std::vector<int> out;
    std::istringstream iss(s);
    std::string tok;
    while (std::getline(iss, tok, '.')) {
        if (tok.empty()) break;
        out.push_back(std::atoi(tok.c_str()));
    }
    while (out.size() < 3) out.push_back(0);
    return out;
}

std::wstring get_self_exe_path_w() {
    wchar_t buf[MAX_PATH * 2]{};
    DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH * 2);
    if (n == 0 || n >= MAX_PATH * 2) return L"";
    return std::wstring(buf, n);
}

struct HttpResult {
    bool ok = false;
    DWORD status = 0;
    std::string body;
};

HttpResult winhttp_get(const std::string& url, const wchar_t* extra_headers,
                       const std::string& out_file_path, bool show_progress) {
    HttpResult res;
    std::wstring ua = utf8_to_wide("yt-cpp/" + kVersion);
    HINTERNET hSession = WinHttpOpen(ua.c_str(), WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                     WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) return res;
    WinHttpSetTimeouts(hSession, 5000, 8000, 10000, 30000);

    std::wstring wurl = utf8_to_wide(url);
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256]{}, path[2048]{}, extra[1024]{};
    uc.lpszHostName = host; uc.dwHostNameLength = 255;
    uc.lpszUrlPath = path; uc.dwUrlPathLength = 2047;
    uc.lpszExtraInfo = extra; uc.dwExtraInfoLength = 1023;
    if (!WinHttpCrackUrl(wurl.c_str(), static_cast<DWORD>(wurl.size()), 0, &uc)) {
        WinHttpCloseHandle(hSession);
        return res;
    }

    std::wstring full_path = std::wstring(uc.lpszUrlPath, uc.dwUrlPathLength) +
                             std::wstring(uc.lpszExtraInfo, uc.dwExtraInfoLength);
    if (full_path.empty()) full_path = L"/";

    HINTERNET hConn = WinHttpConnect(hSession, uc.lpszHostName, uc.nPort, 0);
    if (!hConn) {
        WinHttpCloseHandle(hSession);
        return res;
    }

    DWORD flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET hReq = WinHttpOpenRequest(hConn, L"GET", full_path.c_str(), nullptr,
                                        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (!hReq) {
        WinHttpCloseHandle(hConn);
        WinHttpCloseHandle(hSession);
        return res;
    }

    DWORD redir = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
    WinHttpSetOption(hReq, WINHTTP_OPTION_REDIRECT_POLICY, &redir, sizeof(redir));

    if (extra_headers) {
        WinHttpAddRequestHeaders(hReq, extra_headers, static_cast<DWORD>(-1L),
                                 WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
    }

    if (WinHttpSendRequest(hReq, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
        WinHttpReceiveResponse(hReq, nullptr)) {
        DWORD status = 0, slen = sizeof(status);
        WinHttpQueryHeaders(hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &status, &slen, WINHTTP_NO_HEADER_INDEX);
        res.status = status;

        if (status >= 200 && status < 300) {
            DWORD content_len = 0, clen_sz = sizeof(content_len);
            WinHttpQueryHeaders(hReq, WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER,
                                WINHTTP_HEADER_NAME_BY_INDEX, &content_len, &clen_sz, WINHTTP_NO_HEADER_INDEX);

            std::ofstream fout;
            if (!out_file_path.empty()) {
                fout.open(std::filesystem::path(utf8_to_wide(out_file_path)), std::ios::binary | std::ios::trunc);
                if (!fout) {
                    WinHttpCloseHandle(hReq);
                    WinHttpCloseHandle(hConn);
                    WinHttpCloseHandle(hSession);
                    return res;
                }
            }

            constexpr size_t kMaxBytes = 64 * 1024 * 1024;
            size_t total_read = 0;
            int last_pct = -1;
            DWORD avail = 0;
            bool read_ok = true;

            while (WinHttpQueryDataAvailable(hReq, &avail) && avail > 0) {
                if (total_read + avail > kMaxBytes) { read_ok = false; break; }
                std::vector<char> buf(avail);
                DWORD got = 0;
                if (!WinHttpReadData(hReq, buf.data(), avail, &got) || got == 0) break;
                total_read += got;
                if (fout.is_open()) {
                    fout.write(buf.data(), static_cast<std::streamsize>(got));
                    if (!fout.good()) { read_ok = false; break; }
                } else {
                    res.body.append(buf.data(), got);
                }
                if (show_progress && content_len > 0) {
                    int pct = static_cast<int>((total_read * 100ULL) / content_len);
                    if (pct != last_pct) {
                        last_pct = pct;
                        std::printf("\r  Downloading: %3d%% (%.2f / %.2f MB)",
                                    pct, total_read / (1024.0 * 1024.0), content_len / (1024.0 * 1024.0));
                        std::fflush(stdout);
                    }
                }
            }
            if (show_progress && content_len > 0) std::puts("");
            if (fout.is_open()) fout.close();
            res.ok = read_ok && total_read > 0;
        }
    }

    WinHttpCloseHandle(hReq);
    WinHttpCloseHandle(hConn);
    WinHttpCloseHandle(hSession);
    return res;
}

std::string find_asset_download_url(const std::string& json, const std::string& asset_name) {
    // Walk the top-level "assets" array with proper brace-depth parsing so nested objects
    // like "uploader":{...} never prematurely terminate the asset slice.
    size_t pos = json.find("\"assets\"");
    if (pos == std::string::npos) return "";
    pos = json.find('[', pos);
    if (pos == std::string::npos) return "";
    ++pos;

    while (pos < json.size()) {
        skip_ws(json, pos);
        if (pos >= json.size() || json[pos] == ']') break;
        if (json[pos] == ',') { ++pos; continue; }
        if (json[pos] != '{') { skip_json_value(json, pos); continue; }

        size_t obj_start = pos;
        skip_json_value(json, pos);
        std::string obj = json.substr(obj_start, pos - obj_start);

        std::string name;
        std::string dl_url;
        size_t i = 1;
        while (i < obj.size()) {
            skip_ws(obj, i);
            if (i >= obj.size() || obj[i] == '}') break;
            if (obj[i] == ',') { ++i; continue; }
            std::string key;
            if (!read_json_string(obj, i, key)) break;
            skip_ws(obj, i);
            if (i < obj.size() && obj[i] == ':') ++i;
            skip_ws(obj, i);
            if (key == "name") {
                read_json_string(obj, i, name);
            } else if (key == "browser_download_url") {
                read_json_string(obj, i, dl_url);
            } else {
                skip_json_value(obj, i);
            }
        }
        if (name == asset_name && !dl_url.empty()) {
            return dl_url;
        }
    }
    return "";
}

std::string compute_file_sha256_hex(const std::wstring& path_w) {
    std::ifstream f(std::filesystem::path(path_w), std::ios::binary);
    if (!f) return "";

    BCRYPT_ALG_HANDLE hAlg = nullptr;
    BCRYPT_HASH_HANDLE hHash = nullptr;
    if (BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) return "";
    if (BCryptCreateHash(hAlg, &hHash, nullptr, 0, nullptr, 0, 0) < 0) {
        BCryptCloseAlgorithmProvider(hAlg, 0);
        return "";
    }

    char buf[16384];
    while (f) {
        f.read(buf, sizeof(buf));
        std::streamsize n = f.gcount();
        if (n > 0) {
            if (BCryptHashData(hHash, reinterpret_cast<PUCHAR>(buf), static_cast<ULONG>(n), 0) < 0) {
                BCryptDestroyHash(hHash);
                BCryptCloseAlgorithmProvider(hAlg, 0);
                return "";
            }
        }
    }

    uint8_t digest[32]{};
    bool ok = (BCryptFinishHash(hHash, digest, sizeof(digest), 0) >= 0);
    BCryptDestroyHash(hHash);
    BCryptCloseAlgorithmProvider(hAlg, 0);
    if (!ok) return "";

    static const char* kHex = "0123456789abcdef";
    std::string hex;
    hex.reserve(64);
    for (uint8_t b : digest) {
        hex.push_back(kHex[(b >> 4) & 0x0F]);
        hex.push_back(kHex[b & 0x0F]);
    }
    return hex;
}

std::string parse_expected_sha256(const std::string& sums_text, const std::string& filename) {
    std::istringstream iss(sums_text);
    std::string line;
    std::string target = to_lower_ascii(filename);
    while (std::getline(iss, line)) {
        line = trim_line(line);
        if (line.size() < 66) continue;
        std::string hash = to_lower_ascii(line.substr(0, 64));
        std::string rest = to_lower_ascii(line.substr(64));
        if (rest.find(target) != std::string::npos) {
            return hash;
        }
    }
    return "";
}

struct LatestRelease {
    bool ok = false;
    DWORD status = 0;
    std::string tag;
    std::string exe_url;
    std::string sums_url;
};

LatestRelease fetch_latest_release() {
    LatestRelease rel;
    std::string api_url = "https://api.github.com/repos/" + kGitHubRepo + "/releases/latest";
    HttpResult hr = winhttp_get(api_url, L"Accept: application/vnd.github+json\r\n", "", false);
    rel.status = hr.status;
    if (!hr.ok) return rel;

    rel.tag = extract_json_field_str(hr.body, "tag_name");
    rel.exe_url = find_asset_download_url(hr.body, "yt-cpp.exe");
    rel.sums_url = find_asset_download_url(hr.body, "SHA256SUMS.txt");
    rel.ok = !rel.tag.empty();
    return rel;
}

bool print_dependencies(bool show_install_hints) {
    std::puts("Dependencies:");
    bool all_required_ok = true;

    int rc = -1;
    std::string py_out = first_line(run_capture_output("python --version", true, rc));
    if (rc == 0 && !py_out.empty()) {
        std::printf("  [OK]       python       : %s\n", py_out.c_str());
    } else {
        all_required_ok = false;
        std::puts("  [MISSING]  python       : not found on PATH");
    }

    rc = -1;
    std::string ytdlp_out = first_line(run_capture_output("python -m yt_dlp --version", true, rc));
    if (rc == 0 && !ytdlp_out.empty()) {
        std::printf("  [OK]       yt-dlp       : %s\n", ytdlp_out.c_str());
    } else {
        all_required_ok = false;
        std::puts("  [MISSING]  yt-dlp       : not installed (run: pip install yt-dlp)");
    }

    rc = -1;
    std::string ff_out = first_line(run_capture_output("ffmpeg -version", true, rc));
    if (rc == 0 && !ff_out.empty()) {
        if (ff_out.size() > 54) ff_out = ff_out.substr(0, 54) + "...";
        std::printf("  [OK]       ffmpeg       : %s\n", ff_out.c_str());
    } else {
        all_required_ok = false;
        std::puts("  [MISSING]  ffmpeg       : not found on PATH");
    }

    HMODULE mpv = LoadLibraryA("libmpv-2.dll");
    if (!mpv) mpv = LoadLibraryA("mpv-2.dll");
    if (mpv) {
        FreeLibrary(mpv);
        std::puts("  [OK]       libmpv       : available (optional fast seeking enabled)");
    } else {
        std::puts("  [OPTIONAL] libmpv       : not found (using ffmpeg + waveOut fallback)");
    }

    std::string browser_name;
    std::string browser_path = find_chromium_browser(browser_name);
    if (!browser_path.empty()) {
        std::printf("  [OK]       browser      : %s (for Google pop-up sign-in)\n", browser_name.c_str());
    } else {
        std::puts("  [OPTIONAL] browser      : Edge/Brave/Chrome not found (manual cookies still work)");
    }

    if (show_install_hints && !all_required_ok) {
        std::puts("\nInstall missing required tools:");
        std::puts("  winget install Python.Python.3.12");
        std::puts("  pip install -U yt-dlp");
        std::puts("  winget install Gyan.FFmpeg");
    }
    return all_required_ok;
}

} // namespace

int compare_semver(const std::string& a, const std::string& b) {
    auto pa = parse_semver_parts(a);
    auto pb = parse_semver_parts(b);
    for (size_t i = 0; i < 3; ++i) {
        if (pa[i] < pb[i]) return -1;
        if (pa[i] > pb[i]) return 1;
    }
    return 0;
}

void cleanup_old_binary() {
    std::wstring exe = get_self_exe_path_w();
    if (exe.empty()) return;
    std::wstring old_path = exe + L".old";
    if (GetFileAttributesW(old_path.c_str()) != INVALID_FILE_ATTRIBUTES) {
        DeleteFileW(old_path.c_str());
    }
}

int run_check_deps() {
    std::printf("yt-cpp %s\n\n", kVersion.c_str());
    bool ok = print_dependencies(true);
    std::fflush(stdout);
    return ok ? 0 : 1;
}

int run_version_info() {
    std::printf("yt-cpp %s (repo: https://github.com/%s)\n\n", kVersion.c_str(), kGitHubRepo.c_str());
    print_dependencies(true);

    std::puts("\nGitHub Release Check:");
    LatestRelease rel = fetch_latest_release();
    if (!rel.ok) {
        std::printf("  [INFO] Could not reach GitHub Releases API (HTTP %lu).\n",
                    static_cast<unsigned long>(rel.status));
        std::fflush(stdout);
        return 0;
    }

    int cmp = compare_semver(kVersion, rel.tag);
    std::printf("  Installed : v%s\n", kVersion.c_str());
    std::printf("  Latest    : %s\n", rel.tag.c_str());
    if (cmp < 0) {
        std::puts("  Status    : Update available! Run 'yt-cpp -u' or 'yt-cpp --update' to upgrade.");
    } else if (cmp == 0) {
        std::puts("  Status    : Up to date.");
    } else {
        std::puts("  Status    : Running a newer/development build.");
    }
    std::fflush(stdout);
    return 0;
}

int run_self_update() {
    std::printf("Checking GitHub Releases for %s (current: v%s)...\n", kGitHubRepo.c_str(), kVersion.c_str());
    std::fflush(stdout);

    LatestRelease rel = fetch_latest_release();
    if (!rel.ok) {
        std::printf("Error: Could not fetch latest release metadata (HTTP %lu).\n",
                    static_cast<unsigned long>(rel.status));
        return 1;
    }

    int cmp = compare_semver(kVersion, rel.tag);
    if (cmp >= 0) {
        std::printf("Already up to date (installed: v%s, latest: %s).\n", kVersion.c_str(), rel.tag.c_str());
        return 0;
    }

    if (rel.exe_url.empty()) {
        std::printf("New release %s found, but it does not contain a yt-cpp.exe asset.\n", rel.tag.c_str());
        std::printf("Release page: https://github.com/%s/releases/tag/%s\n", kGitHubRepo.c_str(), rel.tag.c_str());
        return 1;
    }

    std::wstring cur_exe_w = get_self_exe_path_w();
    if (cur_exe_w.empty()) {
        std::puts("Error: Could not determine current executable path.");
        return 1;
    }

    std::wstring new_exe_w = cur_exe_w + L".new";
    std::wstring old_exe_w = cur_exe_w + L".old";
    std::string new_exe = wide_to_utf8(new_exe_w);

    std::printf("Updating v%s -> %s...\n", kVersion.c_str(), rel.tag.c_str());
    std::fflush(stdout);

    HttpResult dl = winhttp_get(rel.exe_url, nullptr, new_exe, true);
    if (!dl.ok) {
        DeleteFileW(new_exe_w.c_str());
        std::printf("Error: Failed to download yt-cpp.exe (HTTP %lu).\n", static_cast<unsigned long>(dl.status));
        return 1;
    }

    if (!rel.sums_url.empty()) {
        HttpResult sums = winhttp_get(rel.sums_url, nullptr, "", false);
        if (sums.ok) {
            std::string expected = parse_expected_sha256(sums.body, "yt-cpp.exe");
            std::string actual = compute_file_sha256_hex(new_exe_w);
            if (!expected.empty() && actual != expected) {
                DeleteFileW(new_exe_w.c_str());
                std::puts("Error: SHA-256 verification failed! Update aborted.");
                std::printf("  Expected: %s\n  Actual  : %s\n", expected.c_str(), actual.c_str());
                return 1;
            }
            if (!expected.empty()) {
                std::puts("  SHA-256 verified.");
            }
        }
    }

    // Windows allows renaming a running executable, then moving the replacement into place.
    DeleteFileW(old_exe_w.c_str());

    if (!MoveFileExW(cur_exe_w.c_str(), old_exe_w.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileW(new_exe_w.c_str());
        std::puts("Error: Could not replace executable (check folder permissions).");
        return 1;
    }
    if (!MoveFileExW(new_exe_w.c_str(), cur_exe_w.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        MoveFileExW(old_exe_w.c_str(), cur_exe_w.c_str(), MOVEFILE_REPLACE_EXISTING);
        DeleteFileW(new_exe_w.c_str());
        std::puts("Error: Could not move new executable into place; rolled back.");
        return 1;
    }

    std::printf("Successfully updated yt-cpp to %s!\n", rel.tag.c_str());
    return 0;
}
