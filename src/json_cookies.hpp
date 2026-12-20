#pragma once

#include <string>
#include <vector>

struct Cookie {
    std::string name;
    std::string value;
    std::string domain;
    std::string path = "/";
    double expires = 0.0;
    bool secure = false;
};

// Lightweight JSON helpers.
void skip_ws(const std::string& s, size_t& i);
bool read_json_string(const std::string& s, size_t& i, std::string& out);
void skip_json_value(const std::string& s, size_t& i);
std::string extract_json_field_str(const std::string& json, const std::string& key);

// Cookie parsing, validation, and Netscape cookie file serialization.
bool is_relevant_domain(const std::string& d);
std::vector<Cookie> parse_cdp_cookies(const std::string& json);
bool has_youtube_auth(const std::vector<Cookie>& cookies);
bool save_netscape_cookies(const std::string& path, const std::vector<Cookie>& cookies);

// Locate an installed Chromium-based browser (Edge, Brave, or Chrome).
std::string find_chromium_browser(std::string& out_name);
