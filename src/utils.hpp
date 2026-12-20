#pragma once

#include <cstdint>
#include <string>
#include <vector>

struct TermSize {
    int cols = 120;
    int rows = 36;
};

TermSize get_term_size();

inline void append_u8(std::string& s, uint8_t v) {
    if (v >= 100) {
        s.push_back(char('0' + v / 100));
        s.push_back(char('0' + (v / 10) % 10));
        s.push_back(char('0' + v % 10));
    } else if (v >= 10) {
        s.push_back(char('0' + v / 10));
        s.push_back(char('0' + v % 10));
    } else {
        s.push_back(char('0' + v));
    }
}

std::string to_lower_ascii(std::string s);
std::wstring utf8_to_wide(const std::string& s);
std::string wide_to_utf8(const std::wstring& w);
size_t utf8_char_count(const std::string& s);
std::string utf8_truncate(const std::string& s, size_t max_chars);
std::vector<std::string> utf8_wrap(const std::string& s, size_t width, size_t max_lines);
std::string repeat_str(const std::string& s, int n);
std::string sanitize_arg(const std::string& s);
std::string get_env_str(const char* name);
std::string format_mmss(int total_sec);
std::string upgrade_thumb_url(std::string url);
