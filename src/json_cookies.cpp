#include "json_cookies.hpp"
#include "platform.hpp"
#include "utils.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <utility>

void skip_ws(const std::string& s, size_t& i) {
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n')) ++i;
}

bool read_json_string(const std::string& s, size_t& i, std::string& out) {
    out.clear();
    skip_ws(s, i);
    if (i >= s.size() || s[i] != '"') return false;
    ++i;
    while (i < s.size()) {
        char c = s[i++];
        if (c == '"') return true;
        if (c == '\\' && i < s.size()) {
            char e = s[i++];
            switch (e) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u':
                    if (i + 4 <= s.size()) {
                        unsigned int code = 0;
                        std::istringstream hex(s.substr(i, 4));
                        hex >> std::hex >> code;
                        i += 4;
                        if (code < 0x80) {
                            out.push_back(static_cast<char>(code));
                        } else if (code < 0x800) {
                            out.push_back(static_cast<char>(0xC0 | (code >> 6)));
                            out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
                        } else {
                            out.push_back(static_cast<char>(0xE0 | (code >> 12)));
                            out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
                            out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
                        }
                    }
                    break;
                default: out.push_back(e); break;
            }
        } else {
            out.push_back(c);
        }
    }
    return false;
}

void skip_json_value(const std::string& s, size_t& i) {
    skip_ws(s, i);
    if (i >= s.size()) return;
    if (s[i] == '"') {
        std::string tmp;
        read_json_string(s, i, tmp);
    } else if (s[i] == '{' || s[i] == '[') {
        char open = s[i++];
        char close = (open == '{') ? '}' : ']';
        int depth = 1;
        while (i < s.size() && depth > 0) {
            if (s[i] == '"') {
                std::string tmp;
                read_json_string(s, i, tmp);
            } else {
                if (s[i] == open) depth++;
                else if (s[i] == close) depth--;
                ++i;
            }
        }
    } else {
        while (i < s.size() && s[i] != ',' && s[i] != '}' && s[i] != ']' &&
               s[i] != ' ' && s[i] != '\r' && s[i] != '\n') {
            ++i;
        }
    }
}

std::string extract_json_field_str(const std::string& json, const std::string& key) {
    std::string needle = "\"" + key + "\"";
    size_t pos = json.find(needle);
    if (pos == std::string::npos) return "";
    pos += needle.size();
    skip_ws(json, pos);
    if (pos >= json.size() || json[pos] != ':') return "";
    ++pos;
    std::string val;
    read_json_string(json, pos, val);
    return val;
}

bool is_relevant_domain(const std::string& d) {
    return d.find("youtube.com") != std::string::npos ||
           d.find("google.com") != std::string::npos ||
           d.find("youtu.be") != std::string::npos ||
           d.find("googleusercontent.com") != std::string::npos ||
           d.find("googlevideo.com") != std::string::npos ||
           d.find("ggpht.com") != std::string::npos;
}

std::vector<Cookie> parse_cdp_cookies(const std::string& json) {
    std::vector<Cookie> out;
    size_t pos = json.find("\"cookies\"");
    if (pos == std::string::npos) return out;
    pos = json.find('[', pos);
    if (pos == std::string::npos) return out;
    ++pos;

    while (pos < json.size()) {
        skip_ws(json, pos);
        if (pos >= json.size() || json[pos] == ']') break;
        if (json[pos] == ',') {
            ++pos;
            continue;
        }
        if (json[pos] != '{') {
            skip_json_value(json, pos);
            continue;
        }

        ++pos;
        Cookie c;
        while (pos < json.size()) {
            skip_ws(json, pos);
            if (pos >= json.size() || json[pos] == '}') {
                if (pos < json.size()) ++pos;
                break;
            }
            if (json[pos] == ',') {
                ++pos;
                continue;
            }

            std::string key;
            if (!read_json_string(json, pos, key)) break;
            skip_ws(json, pos);
            if (pos < json.size() && json[pos] == ':') ++pos;
            skip_ws(json, pos);

            if (key == "name") read_json_string(json, pos, c.name);
            else if (key == "value") read_json_string(json, pos, c.value);
            else if (key == "domain") read_json_string(json, pos, c.domain);
            else if (key == "path") read_json_string(json, pos, c.path);
            else if (key == "secure") {
                if (json.compare(pos, 4, "true") == 0) {
                    c.secure = true;
                    pos += 4;
                } else if (json.compare(pos, 5, "false") == 0) {
                    c.secure = false;
                    pos += 5;
                } else {
                    skip_json_value(json, pos);
                }
            } else if (key == "expires") {
                size_t start = pos;
                skip_json_value(json, pos);
                c.expires = std::strtod(json.substr(start, pos - start).c_str(), nullptr);
            } else {
                skip_json_value(json, pos);
            }
        }

        if (!c.name.empty() && is_relevant_domain(c.domain)) {
            out.push_back(std::move(c));
        }
    }
    return out;
}

bool has_youtube_auth(const std::vector<Cookie>& cookies) {
    bool has_sapisid = false;
    bool has_login_info = false;
    for (const auto& c : cookies) {
        if (c.domain.find("youtube.com") != std::string::npos) {
            if ((c.name == "SAPISID" || c.name == "__Secure-3PAPISID" || c.name == "__Secure-1PAPISID") &&
                !c.value.empty()) {
                has_sapisid = true;
            }
            if (c.name == "LOGIN_INFO" && c.value.size() > 10) {
                has_login_info = true;
            }
        }
    }
    return has_sapisid && has_login_info;
}

bool save_netscape_cookies(const std::string& path, const std::vector<Cookie>& cookies) {
    std::string tmp_path = path + ".tmp";
    {
        std::ofstream f(tmp_path, std::ios::binary | std::ios::trunc);
        if (!f) return false;

        f << "# Netscape HTTP Cookie File\n";
        f << "# Generated by yt-cpp\n\n";

        auto clean = [](std::string v) {
            v.erase(std::remove_if(v.begin(), v.end(), [](char ch) {
                return ch == '\t' || ch == '\r' || ch == '\n';
            }), v.end());
            return v;
        };

        for (const auto& c : cookies) {
            if (c.domain.empty() || c.name.empty()) continue;
            std::string dom = clean(c.domain);
            std::string sub = (!dom.empty() && dom[0] == '.') ? "TRUE" : "FALSE";
            std::string pth = c.path.empty() ? "/" : clean(c.path);
            std::string sec = c.secure ? "TRUE" : "FALSE";
            int64_t exp = (c.expires > 0.0) ? static_cast<int64_t>(c.expires) : 0;

            f << dom << '\t' << sub << '\t' << pth << '\t' << sec << '\t'
              << exp << '\t' << clean(c.name) << '\t' << clean(c.value) << '\n';
        }
        if (!f.good()) return false;
    }
    return MoveFileExA(tmp_path.c_str(), path.c_str(),
                       MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
}

std::string find_chromium_browser(std::string& out_name) {
    std::string local = get_env_str("LOCALAPPDATA");
    std::vector<std::pair<std::string, std::string>> candidates = {
        {"Microsoft Edge", "C:\\Program Files (x86)\\Microsoft\\Edge\\Application\\msedge.exe"},
        {"Microsoft Edge", "C:\\Program Files\\Microsoft\\Edge\\Application\\msedge.exe"},
        {"Brave",          "C:\\Program Files\\BraveSoftware\\Brave-Browser\\Application\\brave.exe"},
        {"Brave",          local + "\\BraveSoftware\\Brave-Browser\\Application\\brave.exe"},
        {"Google Chrome",  "C:\\Program Files\\Google\\Chrome\\Application\\chrome.exe"},
        {"Google Chrome",  "C:\\Program Files (x86)\\Google\\Chrome\\Application\\chrome.exe"},
        {"Google Chrome",  local + "\\Google\\Chrome\\Application\\chrome.exe"}
    };

    for (const auto& [name, path] : candidates) {
        if (!path.empty() && std::filesystem::exists(path)) {
            out_name = name;
            return path;
        }
    }
    return "";
}
