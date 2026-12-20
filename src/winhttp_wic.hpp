#pragma once

#include "platform.hpp"
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// Persistent WinHTTP session pool for fast thumbnail downloads.
class WinHttpPool {
    HINTERNET hSession = nullptr;
    std::mutex mtx;
public:
    void init();
    void shutdown();
    bool get_bytes(const std::string& url, std::vector<uint8_t>& out);
};

extern WinHttpPool g_http;

bool http_get_text(const std::string& url, const wchar_t* extra_headers,
                   std::string& out_body, DWORD* out_status = nullptr);

bool wic_decode_and_scale_rgb(const std::vector<uint8_t>& encoded, int dst_w, int dst_h,
                              std::vector<uint8_t>& out_rgb);

std::vector<std::string> rgb_to_halfblock_lines(const std::vector<uint8_t>& rgb, int pix_w, int char_rows);

// Uses GDI to render crisp large half-block titles on high-resolution terminals.
std::vector<std::string> render_gdi_big_text(const std::string& text, int char_w, int char_rows,
                                             uint8_t fg_r, uint8_t fg_g, uint8_t fg_b,
                                             uint8_t bg_r, uint8_t bg_g, uint8_t bg_b);

std::vector<std::string> render_halfblock_image(const std::string& image_url, int char_w, int char_rows,
                                                float brightness = 1.0f, bool crop_1px = false,
                                                uint8_t bg_r = 14, uint8_t bg_g = 18, uint8_t bg_b = 28);

// Background thumbnail downloader and half-block cache manager.
struct ThumbManager {
    struct Req {
        std::string key;
        std::string url;
        int w = 0;
        int h = 0;
        float brightness = 1.0f;
        bool crop_1px = false;
        uint8_t bg_r = 14, bg_g = 18, bg_b = 28;
    };

    CRITICAL_SECTION cs{};
    std::vector<Req> queue;
    std::unordered_set<std::string> queued_keys;
    std::unordered_map<std::string, std::vector<std::string>> cache;
    std::unordered_map<std::string, bool> failed;
    std::atomic<bool> dirty{false};
    std::atomic<bool> stop{false};
    HANDLE worker = nullptr;

    void init();
    void shutdown();
    static std::string make_key(const std::string& id, int w, int h, float brightness, bool crop_1px);
    int get_or_request(const std::string& id, const std::string& url, int w, int h,
                       std::vector<std::string>& out_lines,
                       float brightness = 1.0f, bool crop_1px = false,
                       uint8_t bg_r = 14, uint8_t bg_g = 18, uint8_t bg_b = 28);
    static DWORD WINAPI worker_proc(LPVOID param);
};

extern ThumbManager g_thumbs;
