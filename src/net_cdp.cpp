#include "net_cdp.hpp"

#include <cstdint>
#include <vector>

bool send_all(SOCKET s, const char* data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        int n = send(s, data + sent, static_cast<int>(len - sent), 0);
        if (n <= 0) return false;
        sent += static_cast<size_t>(n);
    }
    return true;
}

bool recv_exact(SOCKET s, void* dst, size_t len) {
    char* p = static_cast<char*>(dst);
    size_t got = 0;
    while (got < len) {
        int n = recv(s, p + got, static_cast<int>(len - got), 0);
        if (n <= 0) return false;
        got += static_cast<size_t>(n);
    }
    return true;
}

SOCKET connect_localhost(int port, int timeout_ms) {
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return INVALID_SOCKET;

    DWORD tv = static_cast<DWORD>(timeout_ms);
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<u_short>(port));
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);

    if (connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        closesocket(s);
        return INVALID_SOCKET;
    }
    return s;
}

int pick_free_port() {
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return 19222;
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = 0;
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
    int port = 19222;
    if (bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0) {
        int len = sizeof(addr);
        if (getsockname(s, reinterpret_cast<sockaddr*>(&addr), &len) == 0) {
            port = ntohs(addr.sin_port);
        }
    }
    closesocket(s);
    return port;
}

std::string http_get_localhost(int port, const std::string& path) {
    SOCKET s = connect_localhost(port, 1500);
    if (s == INVALID_SOCKET) return "";

    std::string req =
        "GET " + path + " HTTP/1.1\r\n"
        "Host: 127.0.0.1:" + std::to_string(port) + "\r\n"
        "Connection: close\r\n\r\n";

    if (!send_all(s, req.data(), req.size())) {
        closesocket(s);
        return "";
    }

    std::string resp;
    char buf[4096];
    int n = 0;
    while ((n = recv(s, buf, sizeof(buf), 0)) > 0) {
        resp.append(buf, static_cast<size_t>(n));
    }
    closesocket(s);

    size_t body = resp.find("\r\n\r\n");
    if (body == std::string::npos) return "";
    return resp.substr(body + 4);
}

bool ws_send_text(SOCKET s, const std::string& msg) {
    std::vector<uint8_t> frame;
    frame.reserve(msg.size() + 16);
    frame.push_back(0x81);

    size_t len = msg.size();
    if (len < 126) {
        frame.push_back(static_cast<uint8_t>(0x80 | len));
    } else if (len <= 65535) {
        frame.push_back(0x80 | 126);
        frame.push_back(static_cast<uint8_t>((len >> 8) & 0xFF));
        frame.push_back(static_cast<uint8_t>(len & 0xFF));
    } else {
        frame.push_back(0x80 | 127);
        for (int i = 7; i >= 0; --i) {
            frame.push_back(static_cast<uint8_t>((len >> (i * 8)) & 0xFF));
        }
    }

    const uint8_t mask[4] = {0x37, 0xFA, 0x21, 0x3D};
    frame.insert(frame.end(), mask, mask + 4);

    for (size_t i = 0; i < len; ++i) {
        frame.push_back(static_cast<uint8_t>(msg[i]) ^ mask[i & 3]);
    }
    return send_all(s, reinterpret_cast<const char*>(frame.data()), frame.size());
}

bool ws_recv_text(SOCKET s, std::string& out_msg) {
    out_msg.clear();
    while (true) {
        uint8_t hdr[2];
        if (!recv_exact(s, hdr, 2)) return false;

        bool fin = (hdr[0] & 0x80) != 0;
        uint8_t opcode = hdr[0] & 0x0F;
        bool masked = (hdr[1] & 0x80) != 0;
        uint64_t plen = hdr[1] & 0x7F;

        if (plen == 126) {
            uint8_t ext[2];
            if (!recv_exact(s, ext, 2)) return false;
            plen = (static_cast<uint64_t>(ext[0]) << 8) | ext[1];
        } else if (plen == 127) {
            uint8_t ext[8];
            if (!recv_exact(s, ext, 8)) return false;
            plen = 0;
            for (int i = 0; i < 8; ++i) plen = (plen << 8) | ext[i];
        }

        uint8_t mask[4] = {0, 0, 0, 0};
        if (masked && !recv_exact(s, mask, 4)) return false;

        if (plen > 32 * 1024 * 1024) return false;
        std::string payload(static_cast<size_t>(plen), '\0');
        if (plen > 0 && !recv_exact(s, payload.data(), static_cast<size_t>(plen))) return false;
        if (masked) {
            for (size_t i = 0; i < payload.size(); ++i) payload[i] ^= static_cast<char>(mask[i & 3]);
        }

        if (opcode == 0x8) return false;
        if (opcode == 0x9) {
            uint8_t pong[6] = {0x8A, 0x80, 0, 0, 0, 0};
            send_all(s, reinterpret_cast<const char*>(pong), sizeof(pong));
            continue;
        }
        if (opcode == 0xA) continue;

        out_msg.append(payload);
        if (fin) return true;
    }
}

std::string cdp_ws_call(int port, const std::string& ws_path, const std::string& json_cmd, int expected_id) {
    SOCKET s = connect_localhost(port, 3000);
    if (s == INVALID_SOCKET) return "";

    std::string req =
        "GET " + ws_path + " HTTP/1.1\r\n"
        "Host: 127.0.0.1:" + std::to_string(port) + "\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
        "Sec-WebSocket-Version: 13\r\n\r\n";

    if (!send_all(s, req.data(), req.size())) {
        closesocket(s);
        return "";
    }

    std::string header;
    char ch = 0;
    while (header.size() < 4096) {
        if (recv(s, &ch, 1, 0) <= 0) {
            closesocket(s);
            return "";
        }
        header.push_back(ch);
        if (header.size() >= 4 && header.compare(header.size() - 4, 4, "\r\n\r\n") == 0) break;
    }

    if (header.find(" 101 ") == std::string::npos) {
        closesocket(s);
        return "";
    }

    if (!ws_send_text(s, json_cmd)) {
        closesocket(s);
        return "";
    }

    std::string id_token = "\"id\":" + std::to_string(expected_id);
    std::string reply;
    for (int tries = 0; tries < 8; ++tries) {
        if (!ws_recv_text(s, reply)) {
            reply.clear();
            break;
        }
        if (reply.find(id_token) != std::string::npos) break;
    }

    closesocket(s);
    return reply;
}
