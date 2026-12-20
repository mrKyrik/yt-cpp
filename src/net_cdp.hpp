#pragma once

#include "platform.hpp"
#include <string>

// Pure C++ Winsock2 HTTP & WebSocket client for the Chrome DevTools Protocol (CDP).
bool send_all(SOCKET s, const char* data, size_t len);
bool recv_exact(SOCKET s, void* dst, size_t len);
SOCKET connect_localhost(int port, int timeout_ms = 2000);
int pick_free_port();
std::string http_get_localhost(int port, const std::string& path);
bool ws_send_text(SOCKET s, const std::string& msg);
bool ws_recv_text(SOCKET s, std::string& out_msg);
std::string cdp_ws_call(int port, const std::string& ws_path, const std::string& json_cmd, int expected_id);
