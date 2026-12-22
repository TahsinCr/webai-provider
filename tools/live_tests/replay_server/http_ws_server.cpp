#include "http_ws_server.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <openssl/evp.h>
#include <openssl/sha.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <map>
#include <sstream>
#include <vector>

namespace wp::replay {

namespace {

std::string lower_ascii(std::string_view s) {
    std::string out(s);
    for (char &c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

void send_all(int fd, const void *data, size_t len) {
    const char *p = static_cast<const char *>(data);
    size_t off = 0;
    while (off < len) {
        ssize_t n = ::send(fd, p + off, len - off, MSG_NOSIGNAL);
        if (n <= 0) break;
        off += static_cast<size_t>(n);
    }
}

void send_http(
    int fd,
    uint32_t status,
    const std::string &reason,
    const std::vector<std::pair<std::string, std::string>> &headers,
    const std::string &body
) {
    std::ostringstream oss;
    oss << "HTTP/1.1 " << status << " " << reason << "\r\n";
    bool has_ct = false;
    for (const auto &[k, v] : headers) {
        std::string lk = lower_ascii(k);
        if (lk == "transfer-encoding" || lk == "content-length") continue;
        if (lk == "content-type") has_ct = true;
        oss << k << ": " << v << "\r\n";
    }
    if (!has_ct) oss << "Content-Type: application/json\r\n";
    oss << "Content-Length: " << body.size() << "\r\n";
    oss << "Connection: close\r\n\r\n";
    std::string head = oss.str();
    send_all(fd, head.data(), head.size());
    if (!body.empty()) send_all(fd, body.data(), body.size());
}

void send_http_chunked(
    int fd,
    uint32_t status,
    const std::vector<std::pair<std::string, std::string>> &headers,
    const std::vector<ReplayChunk> &chunks
) {
    std::ostringstream oss;
    oss << "HTTP/1.1 " << status << " OK\r\n";
    bool has_ct = false;
    for (const auto &[k, v] : headers) {
        std::string lk = lower_ascii(k);
        if (lk == "transfer-encoding" || lk == "content-length") continue;
        if (lk == "content-type") has_ct = true;
        oss << k << ": " << v << "\r\n";
    }
    if (!has_ct) oss << "Content-Type: text/event-stream\r\n";
    oss << "Transfer-Encoding: chunked\r\n";
    oss << "Connection: close\r\n\r\n";
    std::string head = oss.str();
    send_all(fd, head.data(), head.size());
    for (const auto &ch : chunks) {
        if (ch.data.empty()) continue;
        if (ch.delay_ms > 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(std::min<uint32_t>(ch.delay_ms, 50)));
        }
        char sz[32];
        int n = std::snprintf(sz, sizeof(sz), "%zx\r\n", ch.data.size());
        send_all(fd, sz, static_cast<size_t>(n));
        send_all(fd, ch.data.data(), ch.data.size());
        send_all(fd, "\r\n", 2);
    }
    send_all(fd, "0\r\n\r\n", 5);
}

std::string ws_accept_value(const std::string &client_key) {
    static constexpr const char *kGuid = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    std::string combined = client_key + kGuid;
    unsigned char digest[SHA_DIGEST_LENGTH];
    SHA1(reinterpret_cast<const unsigned char *>(combined.data()), combined.size(), digest);
    char b64[64];
    int n = EVP_EncodeBlock(reinterpret_cast<unsigned char *>(b64), digest, SHA_DIGEST_LENGTH);
    return n > 0 ? std::string(b64, static_cast<size_t>(n)) : std::string();
}

void ws_send_frame(int fd, uint8_t opcode, const std::string &payload) {
    std::vector<uint8_t> frame;
    frame.reserve(10 + payload.size());
    frame.push_back(static_cast<uint8_t>(0x80 | (opcode & 0x0f)));
    if (payload.size() < 126) {
        frame.push_back(static_cast<uint8_t>(payload.size()));
    } else if (payload.size() <= 65535) {
        frame.push_back(126);
        frame.push_back(static_cast<uint8_t>((payload.size() >> 8) & 0xff));
        frame.push_back(static_cast<uint8_t>(payload.size() & 0xff));
    } else {
        frame.push_back(127);
        for (int i = 7; i >= 0; --i) {
            frame.push_back(static_cast<uint8_t>((payload.size() >> (i * 8)) & 0xff));
        }
    }
    for (char c : payload) {
        frame.push_back(static_cast<uint8_t>(c));
    }
    send_all(fd, frame.data(), frame.size());
}

}  // namespace

ReplayServer::ReplayServer(TapeMatcher &matcher, bool fault_mode)
    : matcher_(matcher), fault_mode_(fault_mode) {}

ReplayServer::~ReplayServer() {
    stop();
}

bool ReplayServer::start(uint16_t port, std::string &err) {
    listen_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd_ < 0) {
        err = "socket() failed";
        return false;
    }
    int yes = 1;
    ::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(port);
    if (::bind(listen_fd_, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0) {
        err = "bind() failed";
        ::close(listen_fd_);
        listen_fd_ = -1;
        return false;
    }
    if (::listen(listen_fd_, 64) != 0) {
        err = "listen() failed";
        ::close(listen_fd_);
        listen_fd_ = -1;
        return false;
    }
    socklen_t len = sizeof(addr);
    if (::getsockname(listen_fd_, reinterpret_cast<sockaddr *>(&addr), &len) == 0) {
        port_ = ntohs(addr.sin_port);
    }
    stop_ = false;
    accept_thread_ = std::thread([this]() { accept_loop(); });
    return true;
}

void ReplayServer::stop() {
    bool expected = false;
    if (!stop_.compare_exchange_strong(expected, true)) return;
    if (port_ > 0) {
        int wake = ::socket(AF_INET, SOCK_STREAM, 0);
        if (wake >= 0) {
            sockaddr_in addr{};
            addr.sin_family = AF_INET;
            addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            addr.sin_port = htons(port_);
            (void)::connect(wake, reinterpret_cast<sockaddr *>(&addr), sizeof(addr));
            ::close(wake);
        }
    }
    if (accept_thread_.joinable()) accept_thread_.join();
    if (listen_fd_ >= 0) {
        ::close(listen_fd_);
        listen_fd_ = -1;
    }
}

void ReplayServer::accept_loop() {
    while (!stop_.load(std::memory_order_acquire)) {
        sockaddr_in peer{};
        socklen_t plen = sizeof(peer);
        int fd = ::accept(listen_fd_, reinterpret_cast<sockaddr *>(&peer), &plen);
        if (fd < 0) continue;
        if (stop_.load(std::memory_order_acquire)) {
            ::close(fd);
            break;
        }
        std::thread([this, fd]() { handle_client(fd); }).detach();
    }
}

void ReplayServer::handle_ws(int fd, const std::string &path, const std::string &sec_ws_key) {
    std::string accept = ws_accept_value(sec_ws_key);
    std::ostringstream oss;
    oss << "HTTP/1.1 101 Switching Protocols\r\n"
        << "Upgrade: websocket\r\n"
        << "Connection: Upgrade\r\n"
        << "Sec-WebSocket-Accept: " << accept << "\r\n\r\n";
    std::string resp = oss.str();
    send_all(fd, resp.data(), resp.size());

    auto entry = matcher_.match_ws(path);
    if (entry.has_value()) {
        for (const auto &f : entry->ws_frames) {
            if (!f.inbound) continue;
            if (f.delay_ms > 0) {
                std::this_thread::sleep_for(std::chrono::milliseconds(std::min<uint32_t>(f.delay_ms, 50)));
            }
            uint8_t op = (f.flags & 0x02u) ? 0x02 : ((f.flags & 0x08u) ? 0x08 : 0x01);
            ws_send_frame(fd, op, f.data);
        }
    } else {
        ws_send_frame(fd, 0x01, R"({"type":"transcript","text":"replay ok","final":true})");
    }
    ws_send_frame(fd, 0x08, "");
    ::close(fd);
}

void ReplayServer::handle_fault_route(int fd, const std::string &method, const std::string &path) {
    // 1. Control routes
    if (path == "/__ready__") {
        send_http(
            fd, 200, "OK", {},
            R"({"ok":true,"records":)" + std::to_string(matcher_.size()) + "}"
        );
        return;
    }
    if (path == "/__reset__") {
        matcher_.reset();
        send_http(fd, 200, "OK", {}, R"({"reset":true})");
        return;
    }
    // 2. Deterministic fault-injection routes (ChatGPT 404->metadata regression!)
    if (method == "GET" && path == "/backend-api/gizmos/proj_fb/files") {
        send_http(fd, 404, "Not Found", {}, R"({"detail":"Not Found"})");
        return;
    }
    if (method == "GET" && path == "/backend-api/gizmos/proj_fb") {
        send_http(
            fd, 200, "OK", {},
            R"({"gizmo":{"id":"proj_fb","display":{"name":"Fallback Project"}},"files":[{"id":"file_fb_1","name":"notes.txt","mime_type":"text/plain"}]})"
        );
        return;
    }
    if (path.find("fault_429") != std::string::npos) {
        send_http(
            fd, 429, "Too Many Requests",
            {{"Retry-After", "2"}, {"Content-Type", "application/json"}},
            R"({"error":"rate_limited"})"
        );
        return;
    }
    if (path.find("fault_403") != std::string::npos) {
        send_http(fd, 403, "Forbidden", {}, R"({"error":"forbidden"})");
        return;
    }
    if (path.find("fault_501") != std::string::npos) {
        send_http(fd, 501, "Not Implemented", {}, R"({"error":"not_implemented"})");
        return;
    }
    if (path.find("fault_404") != std::string::npos) {
        send_http(fd, 404, "Not Found", {}, R"({"error":"not_found"})");
        return;
    }
    // 3. Minimal deterministic ChatGPT contract responses for pure fault/smoke mode.
    if (method == "GET" && path.rfind("/backend-api/models", 0) == 0) {
        send_http(
            fd, 200, "OK", {},
            R"({"models":[{"slug":"gpt-5-mini","title":"GPT-5 Mini","description":"Parity model","max_tokens":128000}]})"
        );
        return;
    }
    if (method == "GET" && path.rfind("/backend-api/conversations", 0) == 0) {
        send_http(
            fd, 200, "OK", {},
            R"({"items":[{"id":"conv_parity_1","title":"Parity Chat","update_time":1700000000}],"total":1,"limit":10,"offset":0})"
        );
        return;
    }
    if (method == "POST" &&
        (path == "/backend-api/sentinel/chat-requirements" ||
         path == "/backend-api/sentinel/chat-requirements/prepare" ||
         path == "/backend-api/sentinel/chat-requirements/finalize")) {
        send_http(
            fd, 200, "OK", {},
            R"({"token":"sentinel_parity_tok","prepare_token":"sentinel_prep_tok","persona":"chatgpt-paid","proofofwork":{"required":false},"turnstile":{"required":false},"so":{"required":false}})"
        );
        return;
    }
    if (method == "POST" && path == "/backend-api/f/conversation/prepare") {
        send_http(fd, 200, "OK", {}, R"({"status":"ok","conduit_token":"cond_parity"})");
        return;
    }
    if (method == "POST" && path.find("/conversation") != std::string::npos) {
        std::vector<ReplayChunk> chunks{
            {5, "data: {\"message\":{\"id\":\"m_p1\",\"author\":{\"role\":\"assistant\"},\"content\":{\"content_type\":\"text\",\"parts\":[\"Hello \"]}},\"conversation_id\":\"conv_parity_1\"}\n\n"},
            {5, "data: {\"message\":{\"id\":\"m_p1\",\"author\":{\"role\":\"assistant\"},\"content\":{\"content_type\":\"text\",\"parts\":[\"Hello parity!\"]}},\"conversation_id\":\"conv_parity_1\"}\n\n"},
            {0, "data: [DONE]\n\n"},
        };
        send_http_chunked(fd, 200, {{"Content-Type", "text/event-stream"}}, chunks);
        return;
    }
    send_http(fd, 404, "Not Found", {}, R"({"error":"unmatched_replay_route"})");
}

void ReplayServer::handle_client(int fd) {
    std::string raw;
    char buf[4096];
    size_t header_end = std::string::npos;
    while (raw.size() < 65536) {
        ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
        if (n <= 0) break;
        raw.append(buf, static_cast<size_t>(n));
        header_end = raw.find("\r\n\r\n");
        if (header_end != std::string::npos) break;
    }
    if (header_end == std::string::npos) {
        ::close(fd);
        return;
    }
    std::istringstream hs(raw.substr(0, header_end));
    std::string request_line;
    std::getline(hs, request_line);
    if (!request_line.empty() && request_line.back() == '\r') request_line.pop_back();
    std::istringstream rl(request_line);
    std::string method, path, version;
    rl >> method >> path >> version;

    std::map<std::string, std::string> headers;
    std::string line;
    size_t content_len = 0;
    while (std::getline(hs, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        size_t colon = line.find(':');
        if (colon == std::string::npos) continue;
        std::string k = lower_ascii(line.substr(0, colon));
        std::string v = line.substr(colon + 1);
        while (!v.empty() && v.front() == ' ') v.erase(v.begin());
        if (k == "content-length") content_len = static_cast<size_t>(std::strtoull(v.c_str(), nullptr, 10));
        headers[std::move(k)] = std::move(v);
    }
    std::string req_body = raw.substr(header_end + 4);
    while (req_body.size() < content_len && req_body.size() < 4 * 1024 * 1024) {
        ssize_t n = ::recv(fd, buf, std::min(sizeof(buf), content_len - req_body.size()), 0);
        if (n <= 0) break;
        req_body.append(buf, static_cast<size_t>(n));
    }

    if (auto it = headers.find("upgrade"); it != headers.end() && lower_ascii(it->second) == "websocket") {
        std::string key = headers.count("sec-websocket-key") ? headers["sec-websocket-key"] : "";
        handle_ws(fd, path, key);
        return;
    }

    const bool body_fault =
        req_body.find("fault_404") != std::string::npos ||
        req_body.find("fault_429") != std::string::npos ||
        req_body.find("fault_403") != std::string::npos ||
        req_body.find("fault_501") != std::string::npos;
    if (path == "/__ready__" || path == "/__reset__" ||
        (fault_mode_ && (path.find("fault_") != std::string::npos || body_fault ||
                         path.rfind("/backend-api/gizmos/proj_fb", 0) == 0 ||
                         path.rfind("/backend-api/sentinel/chat-requirements", 0) == 0))) {
        std::string match_key = path;
        if (body_fault && match_key.find("fault_") == std::string::npos) {
            if (req_body.find("fault_429") != std::string::npos) match_key += "&fault_429";
            else if (req_body.find("fault_403") != std::string::npos) match_key += "&fault_403";
            else if (req_body.find("fault_501") != std::string::npos) match_key += "&fault_501";
            else match_key += "&fault_404";
        }
        handle_fault_route(fd, method, match_key);
        ::close(fd);
        return;
    }

    if (auto entry = matcher_.match_http(method, path); entry.has_value()) {
        if (entry->kind == "http_stream" && !entry->chunks.empty()) {
            send_http_chunked(fd, entry->status, entry->headers, entry->chunks);
        } else {
            send_http(fd, entry->status, entry->status == 200 ? "OK" : "Replay", entry->headers, entry->body);
        }
        ::close(fd);
        return;
    }

    if (fault_mode_) {
        handle_fault_route(fd, method, path);
    } else {
        send_http(fd, 404, "Not Found", {}, R"({"error":"tape_miss"})");
    }
    ::close(fd);
}

}  // namespace wp::replay
