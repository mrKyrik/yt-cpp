#include "winhttp_wic.hpp"
#include "app_state.hpp"
#include "utils.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <utility>

WinHttpPool g_http;
ThumbManager g_thumbs;

void WinHttpPool::init() {
    std::lock_guard<std::mutex> lk(mtx);
    if (!hSession) {
        hSession = WinHttpOpen(L"yt-cpp/3.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                               WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (hSession) {
            WinHttpSetTimeouts(hSession, 2500, 3000, 3000, 4000);
        }
    }
}

void WinHttpPool::shutdown() {
    std::lock_guard<std::mutex> lk(mtx);
    if (hSession) {
        WinHttpCloseHandle(hSession);
        hSession = nullptr;
    }
}

bool WinHttpPool::get_bytes(const std::string& url, std::vector<uint8_t>& out) {
    out.clear();
    if (!hSession) init();
    if (!hSession) return false;

    std::wstring wurl = utf8_to_wide(url);
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256]{}, path[2048]{};
    uc.lpszHostName = host; uc.dwHostNameLength = 255;
    uc.lpszUrlPath = path; uc.dwUrlPathLength = 2047;
    if (!WinHttpCrackUrl(wurl.c_str(), static_cast<DWORD>(wurl.size()), 0, &uc)) return false;

    HINTERNET hConn = WinHttpConnect(hSession, uc.lpszHostName, uc.nPort, 0);
    if (!hConn) return false;

    DWORD flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET hReq = WinHttpOpenRequest(hConn, L"GET", uc.lpszUrlPath, nullptr,
                                        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (!hReq) {
        WinHttpCloseHandle(hConn);
        return false;
    }

    bool ok = false;
    if (WinHttpSendRequest(hReq, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
        WinHttpReceiveResponse(hReq, nullptr)) {
        DWORD status = 0, slen = sizeof(status);
        WinHttpQueryHeaders(hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &status, &slen, WINHTTP_NO_HEADER_INDEX);
        if (status >= 200 && status < 300) {
            DWORD avail = 0;
            while (WinHttpQueryDataAvailable(hReq, &avail) && avail > 0) {
                if (out.size() + avail > 8 * 1024 * 1024) break;
                size_t old_sz = out.size();
                out.resize(old_sz + avail);
                DWORD read_n = 0;
                if (!WinHttpReadData(hReq, out.data() + old_sz, avail, &read_n) || read_n == 0) {
                    out.resize(old_sz);
                    break;
                }
                out.resize(old_sz + read_n);
            }
            ok = !out.empty();
        }
    }
    WinHttpCloseHandle(hReq);
    WinHttpCloseHandle(hConn);
    return ok;
}

bool http_get_text(const std::string& url, const wchar_t* extra_headers,
                   std::string& out_body, DWORD* out_status) {
    out_body.clear();
    if (out_status) *out_status = 0;

    HINTERNET hSession = WinHttpOpen(L"yt-cpp/0.3.0 (https://github.com/mrKyrik/yt-cpp)",
                                     WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                     WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) return false;
    WinHttpSetTimeouts(hSession, 4000, 5000, 6000, 8000);

    std::wstring wurl = utf8_to_wide(url);
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256]{}, path[2048]{}, extra[2048]{};
    uc.lpszHostName = host; uc.dwHostNameLength = 255;
    uc.lpszUrlPath = path; uc.dwUrlPathLength = 2047;
    uc.lpszExtraInfo = extra; uc.dwExtraInfoLength = 2047;
    if (!WinHttpCrackUrl(wurl.c_str(), static_cast<DWORD>(wurl.size()), 0, &uc)) {
        WinHttpCloseHandle(hSession);
        return false;
    }

    std::wstring full_path = std::wstring(uc.lpszUrlPath, uc.dwUrlPathLength) +
                             std::wstring(uc.lpszExtraInfo, uc.dwExtraInfoLength);
    if (full_path.empty()) full_path = L"/";

    HINTERNET hConn = WinHttpConnect(hSession, uc.lpszHostName, uc.nPort, 0);
    if (!hConn) {
        WinHttpCloseHandle(hSession);
        return false;
    }

    DWORD flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET hReq = WinHttpOpenRequest(hConn, L"GET", full_path.c_str(), nullptr,
                                        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (!hReq) {
        WinHttpCloseHandle(hConn);
        WinHttpCloseHandle(hSession);
        return false;
    }

    DWORD redir = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
    WinHttpSetOption(hReq, WINHTTP_OPTION_REDIRECT_POLICY, &redir, sizeof(redir));
    if (extra_headers) {
        WinHttpAddRequestHeaders(hReq, extra_headers, static_cast<DWORD>(-1L),
                                 WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
    }

    bool ok = false;
    if (WinHttpSendRequest(hReq, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
        WinHttpReceiveResponse(hReq, nullptr)) {
        DWORD status = 0, slen = sizeof(status);
        WinHttpQueryHeaders(hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &status, &slen, WINHTTP_NO_HEADER_INDEX);
        if (out_status) *out_status = status;
        if (status >= 200 && status < 300) {
            DWORD avail = 0;
            while (WinHttpQueryDataAvailable(hReq, &avail) && avail > 0) {
                if (out_body.size() + avail > 2 * 1024 * 1024) break;
                size_t old_sz = out_body.size();
                out_body.resize(old_sz + avail);
                DWORD read_n = 0;
                if (!WinHttpReadData(hReq, out_body.data() + old_sz, avail, &read_n) || read_n == 0) {
                    out_body.resize(old_sz);
                    break;
                }
                out_body.resize(old_sz + read_n);
            }
            ok = !out_body.empty();
        }
    }

    WinHttpCloseHandle(hReq);
    WinHttpCloseHandle(hConn);
    WinHttpCloseHandle(hSession);
    return ok;
}

bool wic_decode_and_scale_rgb(const std::vector<uint8_t>& encoded, int dst_w, int dst_h,
                              std::vector<uint8_t>& out_rgb) {
    if (encoded.empty() || dst_w <= 0 || dst_h <= 0) return false;
    IWICImagingFactory* factory = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
    if (FAILED(hr) || !factory) return false;

    HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, encoded.size());
    if (!hMem) { factory->Release(); return false; }
    void* pMem = GlobalLock(hMem);
    std::memcpy(pMem, encoded.data(), encoded.size());
    GlobalUnlock(hMem);

    IStream* stream = nullptr;
    hr = CreateStreamOnHGlobal(hMem, TRUE, &stream);
    if (FAILED(hr) || !stream) { GlobalFree(hMem); factory->Release(); return false; }

    IWICBitmapDecoder* decoder = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICBitmapClipper* clipper = nullptr;
    IWICBitmapScaler* scaler = nullptr;
    IWICFormatConverter* conv = nullptr;
    bool ok = false;

    do {
        if (FAILED(factory->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnLoad, &decoder))) break;
        if (FAILED(decoder->GetFrame(0, &frame))) break;

        UINT sw = 0, sh = 0;
        if (FAILED(frame->GetSize(&sw, &sh)) || sw == 0 || sh == 0) break;

        double src_ar = static_cast<double>(sw) / sh;
        double dst_ar = static_cast<double>(dst_w) / dst_h;
        WICRect crop{0, 0, static_cast<INT>(sw), static_cast<INT>(sh)};
        if (src_ar > dst_ar) {
            INT nw = std::max(1, static_cast<INT>(std::round(sh * dst_ar)));
            crop.X = (static_cast<INT>(sw) - nw) / 2;
            crop.Width = nw;
        } else if (src_ar < dst_ar) {
            INT nh = std::max(1, static_cast<INT>(std::round(sw / dst_ar)));
            crop.Y = (static_cast<INT>(sh) - nh) / 2;
            crop.Height = nh;
        }

        if (FAILED(factory->CreateBitmapClipper(&clipper))) break;
        if (FAILED(clipper->Initialize(frame, &crop))) break;

        if (FAILED(factory->CreateBitmapScaler(&scaler))) break;
        if (FAILED(scaler->Initialize(clipper, static_cast<UINT>(dst_w), static_cast<UINT>(dst_h),
                                      WICBitmapInterpolationModeFant))) break;

        if (FAILED(factory->CreateFormatConverter(&conv))) break;
        if (FAILED(conv->Initialize(scaler, GUID_WICPixelFormat24bppRGB, WICBitmapDitherTypeNone,
                                    nullptr, 0.0, WICBitmapPaletteTypeCustom))) break;

        UINT stride = static_cast<UINT>(dst_w * 3);
        out_rgb.resize(static_cast<size_t>(stride) * dst_h);
        if (SUCCEEDED(conv->CopyPixels(nullptr, stride, static_cast<UINT>(out_rgb.size()), out_rgb.data()))) {
            ok = true;
        }
    } while (false);

    if (conv) conv->Release();
    if (scaler) scaler->Release();
    if (clipper) clipper->Release();
    if (frame) frame->Release();
    if (decoder) decoder->Release();
    stream->Release();
    factory->Release();
    return ok;
}

std::vector<std::string> rgb_to_halfblock_lines(const std::vector<uint8_t>& rgb, int pix_w, int char_rows) {
    std::vector<std::string> lines;
    lines.reserve(char_rows);
    for (int y = 0; y < char_rows; ++y) {
        std::string row;
        row.reserve(static_cast<size_t>(pix_w) * 28);
        int pr1 = -100, pg1 = -100, pb1 = -100;
        int pr2 = -100, pg2 = -100, pb2 = -100;
        for (int x = 0; x < pix_w; ++x) {
            size_t idx1 = (static_cast<size_t>(y * 2) * pix_w + x) * 3;
            size_t idx2 = (static_cast<size_t>(y * 2 + 1) * pix_w + x) * 3;
            uint8_t r1 = rgb[idx1 + 0], g1 = rgb[idx1 + 1], b1 = rgb[idx1 + 2];
            uint8_t r2 = rgb[idx2 + 0], g2 = rgb[idx2 + 1], b2 = rgb[idx2 + 2];
            if (std::abs(int(r1) - pr1) + std::abs(int(g1) - pg1) + std::abs(int(b1) - pb1) > 6) {
                row.append("\x1b[38;2;");
                append_u8(row, r1); row.push_back(';');
                append_u8(row, g1); row.push_back(';');
                append_u8(row, b1); row.push_back('m');
                pr1 = r1; pg1 = g1; pb1 = b1;
            }
            if (std::abs(int(r2) - pr2) + std::abs(int(g2) - pg2) + std::abs(int(b2) - pb2) > 6) {
                row.append("\x1b[48;2;");
                append_u8(row, r2); row.push_back(';');
                append_u8(row, g2); row.push_back(';');
                append_u8(row, b2); row.push_back('m');
                pr2 = r2; pg2 = g2; pb2 = b2;
            }
            row.append("\xe2\x96\x80");
        }
        row.append("\x1b[0m");
        lines.push_back(std::move(row));
    }
    return lines;
}

std::vector<std::string> render_gdi_big_text(const std::string& text, int char_w, int char_rows,
                                             uint8_t fg_r, uint8_t fg_g, uint8_t fg_b,
                                             uint8_t bg_r, uint8_t bg_g, uint8_t bg_b) {
    if (text.empty() || char_w < 8 || char_rows < 2) return {};
    int pix_w = char_w;
    int pix_h = char_rows * 2;

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = pix_w;
    bmi.bmiHeader.biHeight = -pix_h;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HDC hdc = CreateCompatibleDC(nullptr);
    HBITMAP hbm = CreateDIBSection(hdc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!hbm || !bits) {
        if (hbm) DeleteObject(hbm);
        DeleteDC(hdc);
        return {};
    }

    HGDIOBJ old_bm = SelectObject(hdc, hbm);
    HBRUSH bg_br = CreateSolidBrush(RGB(bg_r, bg_g, bg_b));
    RECT rc{0, 0, pix_w, pix_h};
    FillRect(hdc, &rc, bg_br);
    DeleteObject(bg_br);

    HFONT font = CreateFontW(-pix_h, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
                             DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                             ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    HGDIOBJ old_f = SelectObject(hdc, font);
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, RGB(fg_r, fg_g, fg_b));

    std::wstring wtxt = utf8_to_wide(text);
    DrawTextW(hdc, wtxt.c_str(), static_cast<int>(wtxt.size()), &rc,
              DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    GdiFlush();

    std::vector<uint8_t> rgb(static_cast<size_t>(pix_w) * pix_h * 3);
    const uint8_t* bgra = static_cast<const uint8_t*>(bits);
    for (size_t i = 0; i < static_cast<size_t>(pix_w) * pix_h; ++i) {
        rgb[i * 3 + 0] = bgra[i * 4 + 2];
        rgb[i * 3 + 1] = bgra[i * 4 + 1];
        rgb[i * 3 + 2] = bgra[i * 4 + 0];
    }

    SelectObject(hdc, old_f);
    DeleteObject(font);
    SelectObject(hdc, old_bm);
    DeleteObject(hbm);
    DeleteDC(hdc);
    return rgb_to_halfblock_lines(rgb, pix_w, char_rows);
}

std::vector<std::string> render_halfblock_image(const std::string& image_url, int char_w, int char_rows,
                                                float brightness, bool crop_1px,
                                                uint8_t bg_r, uint8_t bg_g, uint8_t bg_b) {
    if (image_url.empty() || char_w < 6 || char_rows < 3) return {};

    const int pix_w = char_w;
    const int pix_h = char_rows * 2;
    const bool do_crop = crop_1px && pix_w >= 6 && pix_h >= 6;
    const int src_w = do_crop ? (pix_w - 2) : pix_w;
    const int src_h = do_crop ? (pix_h - 2) : pix_h;

    std::vector<uint8_t> encoded;
    if (!g_http.get_bytes(image_url, encoded)) return {};

    std::vector<uint8_t> raw_rgb;
    if (!wic_decode_and_scale_rgb(encoded, src_w, src_h, raw_rgb)) return {};

    std::vector<uint8_t> rgb(static_cast<size_t>(pix_w) * pix_h * 3);
    for (size_t i = 0; i < static_cast<size_t>(pix_w) * pix_h; ++i) {
        rgb[i * 3 + 0] = bg_r;
        rgb[i * 3 + 1] = bg_g;
        rgb[i * 3 + 2] = bg_b;
    }

    const int x_off = do_crop ? 1 : 0;
    const int y_off = do_crop ? 1 : 0;
    const float br = std::clamp(brightness, 0.1f, 1.0f);

    for (int y = 0; y < src_h; ++y) {
        for (int x = 0; x < src_w; ++x) {
            size_t si = (static_cast<size_t>(y) * src_w + x) * 3;
            size_t di = (static_cast<size_t>(y + y_off) * pix_w + (x + x_off)) * 3;
            rgb[di + 0] = static_cast<uint8_t>(std::min(255.0f, raw_rgb[si + 0] * br));
            rgb[di + 1] = static_cast<uint8_t>(std::min(255.0f, raw_rgb[si + 1] * br));
            rgb[di + 2] = static_cast<uint8_t>(std::min(255.0f, raw_rgb[si + 2] * br));
        }
    }
    return rgb_to_halfblock_lines(rgb, pix_w, char_rows);
}

void ThumbManager::init() {
    InitializeCriticalSection(&cs);
    stop = false;
    worker = CreateThread(nullptr, 0, worker_proc, this, 0, nullptr);
}

void ThumbManager::shutdown() {
    stop = true;
    if (worker) {
        WaitForSingleObject(worker, 800);
        CloseHandle(worker);
        worker = nullptr;
    }
    DeleteCriticalSection(&cs);
}

std::string ThumbManager::make_key(const std::string& id, int w, int h, float brightness, bool crop_1px) {
    int b_pct = static_cast<int>(std::round(brightness * 100.0f));
    return id + "|" + std::to_string(w) + "x" + std::to_string(h) +
           "|b" + std::to_string(b_pct) + "|c" + (crop_1px ? "1" : "0");
}

int ThumbManager::get_or_request(const std::string& id, const std::string& url, int w, int h,
                                 std::vector<std::string>& out_lines,
                                 float brightness, bool crop_1px,
                                 uint8_t bg_r, uint8_t bg_g, uint8_t bg_b) {
    std::string key = make_key(id, w, h, brightness, crop_1px);
    EnterCriticalSection(&cs);
    auto it = cache.find(key);
    if (it != cache.end()) {
        out_lines = it->second;
        LeaveCriticalSection(&cs);
        return 1;
    }
    if (failed.count(key)) {
        LeaveCriticalSection(&cs);
        return -1;
    }
    if (!queued_keys.count(key)) {
        if (queue.size() >= 18) {
            queued_keys.erase(queue.front().key);
            queue.erase(queue.begin());
        }
        queue.push_back({key, url, w, h, brightness, crop_1px, bg_r, bg_g, bg_b});
        queued_keys.insert(key);
    }
    LeaveCriticalSection(&cs);
    return 0;
}

DWORD WINAPI ThumbManager::worker_proc(LPVOID param) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    auto* self = static_cast<ThumbManager*>(param);
    while (!self->stop && g_running) {
        Req req;
        bool has_req = false;

        EnterCriticalSection(&self->cs);
        if (!self->queue.empty()) {
            // Prioritize the most recently requested (currently visible) cover.
            req = std::move(self->queue.back());
            self->queue.pop_back();
            self->queued_keys.erase(req.key);
            has_req = !self->cache.count(req.key) && !self->failed.count(req.key);
        }
        LeaveCriticalSection(&self->cs);

        if (!has_req || req.url.empty()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
            continue;
        }

        auto rendered = render_halfblock_image(req.url, req.w, req.h, req.brightness,
                                               req.crop_1px, req.bg_r, req.bg_g, req.bg_b);

        EnterCriticalSection(&self->cs);
        if (!rendered.empty()) {
            if (self->cache.size() >= 48) self->cache.clear();
            self->cache[req.key] = std::move(rendered);
        } else {
            self->failed[req.key] = true;
        }
        self->dirty = true;
        LeaveCriticalSection(&self->cs);
    }
    CoUninitialize();
    return 0;
}
