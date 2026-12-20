#include "utils.hpp"
#include "platform.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>

TermSize get_term_size() {
    TermSize ts;
    HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
    CONSOLE_SCREEN_BUFFER_INFO csbi{};
    if (GetConsoleScreenBufferInfo(hOut, &csbi)) {
        ts.cols = std::max(40, csbi.srWindow.Right - csbi.srWindow.Left + 1);
        ts.rows = std::max(16, csbi.srWindow.Bottom - csbi.srWindow.Top + 1);
    }
    return ts;
}

std::string to_lower_ascii(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::wstring utf8_to_wide(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return L"";
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::string wide_to_utf8(const std::wstring& w) {
    if (w.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return "";
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

size_t utf8_char_count(const std::string& s) {
    size_t count = 0;
    for (size_t i = 0; i < s.size();) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        size_t len = 1;
        if ((c & 0x80) == 0) len = 1;
        else if ((c & 0xE0) == 0xC0) len = 2;
        else if ((c & 0xF0) == 0xE0) len = 3;
        else if ((c & 0xF8) == 0xF0) len = 4;
        if (i + len > s.size()) break;
        if (c >= 0x20 || len > 1) count++;
        i += len;
    }
    return count;
}

std::string utf8_truncate(const std::string& s, size_t max_chars) {
    std::string out;
    size_t count = 0;
    for (size_t i = 0; i < s.size();) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        size_t len = 1;
        if ((c & 0x80) == 0) len = 1;
        else if ((c & 0xE0) == 0xC0) len = 2;
        else if ((c & 0xF0) == 0xE0) len = 3;
        else if ((c & 0xF8) == 0xF0) len = 4;

        if (i + len > s.size()) break;
        if (count >= max_chars) {
            if (max_chars > 3) out.append("...");
            break;
        }
        if (c >= 0x20 || len > 1) {
            out.append(s, i, len);
            count++;
        }
        i += len;
    }
    return out;
}

std::vector<std::string> utf8_wrap(const std::string& s, size_t width, size_t max_lines) {
    std::vector<std::string> lines;
    if (width < 4 || max_lines == 0) return lines;

    std::string cur;
    size_t cur_len = 0;
    for (size_t i = 0; i < s.size();) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        size_t len = 1;
        if ((c & 0x80) == 0) len = 1;
        else if ((c & 0xE0) == 0xC0) len = 2;
        else if ((c & 0xF0) == 0xE0) len = 3;
        else if ((c & 0xF8) == 0xF0) len = 4;
        if (i + len > s.size()) break;

        if (c >= 0x20 || len > 1) {
            if (cur_len >= width) {
                if (lines.size() + 1 >= max_lines) {
                    if (width > 3) {
                        lines.push_back(utf8_truncate(cur, width - 3));
                        // utf8_truncate appends "..." when truncating, so only add if it didn't.
                        if (lines.back().size() < 3 ||
                            lines.back().compare(lines.back().size() - 3, 3, "...") != 0) {
                            lines.back().append("...");
                        }
                    } else {
                        lines.push_back(utf8_truncate(cur, width));
                    }
                    return lines;
                }
                lines.push_back(cur);
                cur.clear();
                cur_len = 0;
                if (len == 1 && c == ' ') {
                    i += len;
                    continue;
                }
            }
            cur.append(s, i, len);
            cur_len++;
        }
        i += len;
    }
    if (!cur.empty() && lines.size() < max_lines) lines.push_back(cur);
    return lines;
}

std::string repeat_str(const std::string& s, int n) {
    std::string r;
    if (n <= 0) return r;
    r.reserve(s.size() * static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) r.append(s);
    return r;
}

std::string sanitize_arg(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        if (c != '"' && c != '\r' && c != '\n') out.push_back(c);
    }
    return out;
}

std::string get_env_str(const char* name) {
    char buf[4096];
    DWORD n = GetEnvironmentVariableA(name, buf, sizeof(buf));
    if (n == 0 || n >= sizeof(buf)) return "";
    return std::string(buf, n);
}

std::string format_mmss(int total_sec) {
    if (total_sec < 0) total_sec = 0;
    int m = total_sec / 60;
    int s = total_sec % 60;
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%02d:%02d", m, s);
    return buf;
}

std::string upgrade_thumb_url(std::string url) {
    if (url.find("googleusercontent.com") != std::string::npos ||
        url.find("ggpht.com") != std::string::npos) {
        size_t pos = url.find("=w");
        if (pos != std::string::npos) {
            size_t end = pos + 2;
            while (end < url.size() && std::isdigit(static_cast<unsigned char>(url[end]))) ++end;
            if (end + 1 < url.size() && url[end] == '-' && url[end + 1] == 'h') {
                end += 2;
                while (end < url.size() && std::isdigit(static_cast<unsigned char>(url[end]))) ++end;
                url.replace(pos, end - pos, "=w544-h544");
            }
        }
    }
    return url;
}
