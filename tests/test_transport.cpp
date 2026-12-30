#include <arpa/inet.h>
#include <netinet/in.h>
#include <openssl/evp.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "json/json.hpp"
#include "transport/network_policy.hpp"
#include "transport/retry.hpp"
#include "webaiprovider/webaiprovider.hpp"

namespace {

bool read_until_headers_end(int fd, std::string &buf) {
    char tmp[1024];
    while (buf.find("\r\n\r\n") == std::string::npos) {
        ssize_t n = ::recv(fd, tmp, sizeof(tmp), 0);
        if (n <= 0) return false;
        buf.append(tmp, static_cast<size_t>(n));
        if (buf.size() > 65536) return false;
    }
    return true;
}

std::string extract_header_ci(const std::string &raw_headers, const std::string &key) {
    size_t pos = 0;
    while (pos < raw_headers.size()) {
        size_t eol = raw_headers.find("\r\n", pos);
        if (eol == std::string::npos) break;
        std::string line = raw_headers.substr(pos, eol - pos);
        pos = eol + 2;
        size_t colon = line.find(':');
        if (colon == std::string::npos) continue;
        std::string k = line.substr(0, colon);
        if (wp::core::transport::iequals_ascii(k, key)) {
            std::string v = line.substr(colon + 1);
            size_t first = v.find_first_not_of(" \t");
            return first == std::string::npos ? std::string() : v.substr(first);
        }
    }
    return {};
}

std::string compute_ws_accept(const std::string &client_key) {
    static constexpr const char *kMagic = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    std::string combined = client_key + kMagic;
    unsigned char sha1[EVP_MAX_MD_SIZE]{};
    unsigned int sha_len = 0;
    EVP_Digest(combined.data(), combined.size(), sha1, &sha_len, EVP_sha1(), nullptr);
    char b64[64]{};
    int out_len = EVP_EncodeBlock(reinterpret_cast<unsigned char *>(b64), sha1, static_cast<int>(sha_len));
    return std::string(b64, static_cast<size_t>(out_len));
}

void send_all(int fd, const void *data, size_t len) {
    const auto *p = static_cast<const uint8_t *>(data);
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = ::send(fd, p + sent, len - sent, MSG_NOSIGNAL);
        if (n <= 0) break;
        sent += static_cast<size_t>(n);
    }
}

bool recv_exact(int fd, void *dst, size_t len) {
    auto *p = static_cast<uint8_t *>(dst);
    size_t got = 0;
    while (got < len) {
        ssize_t n = ::recv(fd, p + got, len - got, 0);
        if (n <= 0) return false;
        got += static_cast<size_t>(n);
    }
    return true;
}

void handle_ws_session(int fd) {
    for (;;) {
        uint8_t hdr[2]{};
        if (!recv_exact(fd, hdr, 2)) break;
        uint8_t opcode = hdr[0] & 0x0Fu;
        bool masked = (hdr[1] & 0x80u) != 0;
        uint64_t plen = hdr[1] & 0x7Fu;
        if (plen == 126) {
            uint8_t ext[2]{};
            if (!recv_exact(fd, ext, 2)) break;
            plen = (static_cast<uint64_t>(ext[0]) << 8) | ext[1];
        } else if (plen == 127) {
            break;
        }
        uint8_t mask[4]{};
        if (masked && !recv_exact(fd, mask, 4)) break;
        std::vector<uint8_t> payload(plen);
        if (plen > 0 && !recv_exact(fd, payload.data(), plen)) break;
        if (masked) {
            for (size_t i = 0; i < plen; ++i) payload[i] ^= mask[i % 4];
        }

        if (opcode == 0x8u) {
            uint8_t close_frame[2] = {0x88u, 0x00u};
            send_all(fd, close_frame, 2);
            break;
        }
        if (opcode == 0x9u) {
            // Reply PONG to PING.
            std::vector<uint8_t> out = {0x8Au, static_cast<uint8_t>(plen)};
            out.insert(out.end(), payload.begin(), payload.end());
            send_all(fd, out.data(), out.size());
            continue;
        }
        // Echo TEXT or BINARY unmasked back to client.
        std::vector<uint8_t> frame;
        frame.push_back(static_cast<uint8_t>(0x80u | opcode));
        if (plen < 126) {
            frame.push_back(static_cast<uint8_t>(plen));
        } else {
            frame.push_back(126u);
            frame.push_back(static_cast<uint8_t>((plen >> 8) & 0xFFu));
            frame.push_back(static_cast<uint8_t>(plen & 0xFFu));
        }
        frame.insert(frame.end(), payload.begin(), payload.end());
        send_all(fd, frame.data(), frame.size());
    }
}

class LocalTestServer {
public:
    LocalTestServer() {
        listen_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
        assert(listen_fd_ >= 0);
        int yes = 1;
        ::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
        struct sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        assert(::bind(listen_fd_, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) == 0);
        socklen_t len = sizeof(addr);
        assert(::getsockname(listen_fd_, reinterpret_cast<struct sockaddr *>(&addr), &len) == 0);
        port_ = ntohs(addr.sin_port);
        assert(::listen(listen_fd_, 16) == 0);

        thread_ = std::thread([this]() { serve(); });
    }

    ~LocalTestServer() {
        stop_.store(true);
        ::shutdown(listen_fd_, SHUT_RDWR);
        ::close(listen_fd_);
        if (thread_.joinable()) thread_.join();
    }

    std::uint16_t port() const noexcept { return port_; }
    std::string http_origin() const { return "http://127.0.0.1:" + std::to_string(port_); }
    std::string ws_url() const { return "ws://127.0.0.1:" + std::to_string(port_) + "/ws"; }
    int hits() const noexcept { return hits_.load(); }

private:
    void serve() {
        while (!stop_.load()) {
            struct sockaddr_in cli{};
            socklen_t clen = sizeof(cli);
            int fd = ::accept(listen_fd_, reinterpret_cast<struct sockaddr *>(&cli), &clen);
            if (fd < 0) break;
            std::thread(&LocalTestServer::handle_conn, this, fd).detach();
        }
    }

    void handle_conn(int fd) {
        std::string buf;
        while (!stop_.load()) {
            if (!read_until_headers_end(fd, buf)) break;
            size_t hdr_end = buf.find("\r\n\r\n");
            std::string raw_hdrs = buf.substr(0, hdr_end + 2);
            buf.erase(0, hdr_end + 4);

            hits_.fetch_add(1);

            size_t sp1 = raw_hdrs.find(' ');
            size_t sp2 = sp1 == std::string::npos ? std::string::npos : raw_hdrs.find(' ', sp1 + 1);
            std::string method = sp1 != std::string::npos ? raw_hdrs.substr(0, sp1) : "GET";
            std::string path =
                (sp1 != std::string::npos && sp2 != std::string::npos)
                    ? raw_hdrs.substr(sp1 + 1, sp2 - sp1 - 1)
                    : "/";

            std::string cl_str = extract_header_ci(raw_hdrs, "content-length");
            size_t content_len = cl_str.empty() ? 0u : static_cast<size_t>(std::stoull(cl_str));
            while (buf.size() < content_len) {
                char tmp[1024];
                ssize_t n = ::recv(fd, tmp, sizeof(tmp), 0);
                if (n <= 0) break;
                buf.append(tmp, static_cast<size_t>(n));
            }
            std::string body = buf.substr(0, content_len);
            buf.erase(0, content_len);

            if (path == "/ws") {
                std::string key = extract_header_ci(raw_hdrs, "sec-websocket-key");
                std::string accept = compute_ws_accept(key);
                std::string resp =
                    "HTTP/1.1 101 Switching Protocols\r\n"
                    "Upgrade: websocket\r\n"
                    "Connection: Upgrade\r\n"
                    "Sec-WebSocket-Accept: " + accept + "\r\n\r\n";
                send_all(fd, resp.data(), resp.size());
                handle_ws_session(fd);
                break;
            }

            if (path == "/echo") {
                std::string tok = extract_header_ci(raw_hdrs, "x-custom");
                std::string ck = extract_header_ci(raw_hdrs, "cookie");
                std::string out = "{\"method\":\"" + method + "\",\"custom\":\"" + tok +
                                  "\",\"cookie\":\"" + ck + "\",\"body\":" +
                                  (body.empty() ? "null" : body) + "}";
                std::string resp =
                    "HTTP/1.1 200 OK\r\n"
                    "Content-Type: application/json\r\n"
                    "X-Echo-Reply: yes-value\r\n"
                    "Content-Length: " + std::to_string(out.size()) + "\r\n\r\n" + out;
                send_all(fd, resp.data(), resp.size());
                continue;
            }

            if (path == "/sse") {
                std::string hdr =
                    "HTTP/1.1 200 OK\r\n"
                    "Content-Type: text/event-stream\r\n"
                    "Connection: close\r\n\r\n";
                send_all(fd, hdr.data(), hdr.size());
                const char *ev1 = "event: delta\ndata: first\n\n";
                const char *ev2 = "event: delta\ndata: second\n\n";
                send_all(fd, ev1, std::strlen(ev1));
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
                send_all(fd, ev2, std::strlen(ev2));
                break;
            }

            if (path == "/slow") {
                std::string hdr =
                    "HTTP/1.1 200 OK\r\n"
                    "Content-Type: text/plain\r\n"
                    "Connection: close\r\n\r\n"
                    "part1";
                send_all(fd, hdr.data(), hdr.size());
                for (int i = 0; i < 40 && !stop_.load(); ++i) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(50));
                }
                break;
            }

            if (path == "/big-declared") {
                std::string resp =
                    "HTTP/1.1 200 OK\r\n"
                    "Content-Length: 50000\r\n"
                    "Connection: close\r\n\r\nhello";
                send_all(fd, resp.data(), resp.size());
                break;
            }

            if (path == "/big-stream") {
                std::string hdr = "HTTP/1.1 200 OK\r\nConnection: close\r\n\r\n";
                send_all(fd, hdr.data(), hdr.size());
                std::string payload(4096, 'x');
                send_all(fd, payload.data(), payload.size());
                break;
            }

            if (path == "/status-401") {
                const char *r = "HTTP/1.1 401 Unauthorized\r\nContent-Length: 0\r\n\r\n";
                send_all(fd, r, std::strlen(r));
                continue;
            }
            if (path == "/status-302") {
                const char *r = "HTTP/1.1 302 Found\r\nLocation: https://evil.test/\r\nContent-Length: 0\r\n\r\n";
                send_all(fd, r, std::strlen(r));
                continue;
            }
            if (path == "/status-413") {
                const char *r = "HTTP/1.1 413 Payload Too Large\r\nContent-Length: 0\r\n\r\n";
                send_all(fd, r, std::strlen(r));
                continue;
            }
            if (path == "/status-429") {
                const char *r = "HTTP/1.1 429 Too Many Requests\r\nRetry-After: 5\r\nContent-Length: 0\r\n\r\n";
                send_all(fd, r, std::strlen(r));
                continue;
            }

            const char *not_found = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\n\r\n";
            send_all(fd, not_found, std::strlen(not_found));
        }
        ::close(fd);
    }

    int listen_fd_ = -1;
    std::uint16_t port_ = 0;
    std::atomic<bool> stop_{false};
    std::atomic<int> hits_{0};
    std::thread thread_;
};

void test_http_echo_reuse_sse_and_cancel(LocalTestServer &srv) {
    auto rt_res = wp::Runtime::create();
    assert(rt_res.has_value());
    auto rt = std::move(rt_res).value();

    wp_transport_config_t cfg{};
    wp_transport_config_init(&cfg);
    cfg.allow_private_ips = 1;
    cfg.max_response_bytes = 2048;
    cfg.max_stream_bytes = 2048;

    auto tp_res = wp::Transport::create(rt, srv.http_origin(), &cfg);
    assert(tp_res.has_value());
    auto tp = std::move(tp_res).value();

    // Build JSON payload with yyjson JsonBuilder.
    wp::core::json::JsonBuilder jb;
    auto *obj = jb.make_root_obj();
    assert(jb.obj_add_str(obj, "msg", "merhaba"));
    assert(jb.obj_add_i64(obj, "count", 7));
    auto dumped = jb.dump();
    assert(dumped.has_value());

    wp_timing_snapshot_t t1{};
    std::vector<uint8_t> post_bytes(dumped->begin(), dumped->end());
    auto r1 = tp.send(
        "POST",
        "/echo",
        {{"X-Custom", "v1"}},
        {{"sid", "secret"}},
        post_bytes,
        nullptr,
        true,
        &t1
    );
    assert(r1.has_value());
    assert(r1.value().status_code() == 200);
    assert(r1.value().header("x-echo-reply") == "yes-value");
    assert(t1.connections_opened == 1);

    auto doc = wp::core::json::JsonDoc::parse(r1.value().text());
    assert(doc.has_value());
    assert(wp::core::json::JsonDoc::as_str(doc->ptr("/custom")) == "v1");
    assert(wp::core::json::JsonDoc::as_str(doc->ptr("/cookie")) == "sid=secret");
    assert(wp::core::json::JsonDoc::as_str(doc->ptr("/body/msg")) == "merhaba");
    assert(wp::core::json::JsonDoc::as_i64(doc->ptr("/body/count")) == 7);

    // Second request reuses keep-alive connection from CURLSH.
    wp_timing_snapshot_t t2{};
    auto r2 = tp.send("GET", "/echo", {{"X-Custom", "v2"}}, {}, post_bytes, nullptr, true, &t2);
    assert(r2.has_value());
    assert(t2.connections_reused == 1);
    assert(r2.value().text().find(R"("method":"GET")") != std::string::npos);
    assert(r2.value().text().find(*dumped) != std::string::npos);

    // Streaming + SSE decoder integration.
    auto sse_res = wp::SseDecoder::create();
    assert(sse_res.has_value());
    auto sse = std::move(sse_res).value();
    std::vector<wp::SseFrame> events;
    auto s_res = tp.stream("GET", "/sse", [&](std::span<const uint8_t> chunk) {
        auto feed = sse.feed(chunk, false, [&](const wp::SseFrame &ev) {
            events.push_back(ev);
            return true;
        });
        assert(feed.has_value());
        return true;
    });
    assert(s_res.has_value());
    assert(sse.feed({}, true, [&](const wp::SseFrame &ev) {
        events.push_back(ev);
        return true;
    }).has_value());
    assert(events.size() == 2);
    assert(events[0].event == "delta" && events[0].data == "first");
    assert(events[1].data == "second");

    // Mid-stream cancellation wakes curl_multi_poll immediately.
    auto tok_res = wp::CancelToken::create();
    assert(tok_res.has_value());
    auto tok = std::move(tok_res).value();
    std::atomic<bool> saw_first_chunk{false};
    std::thread canceller([&]() {
        while (!saw_first_chunk.load()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        tok.cancel();
    });
    auto t0 = std::chrono::steady_clock::now();
    auto slow_res = tp.stream(
        "GET",
        "/slow",
        [&](std::span<const uint8_t>) {
            saw_first_chunk.store(true);
            return true;
        },
        {},
        {},
        &tok
    );
    canceller.join();
    auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t0
    ).count();
    assert(!slow_res.has_value());
    assert(slow_res.error().status == WP_ERR_CANCELLED);
    assert(elapsed < 1000);
}

void test_policies_errors_rate_limit_and_ssrf(LocalTestServer &srv) {
    auto rt = wp::Runtime::create().value();
    wp_transport_config_t cfg{};
    wp_transport_config_init(&cfg);
    cfg.allow_private_ips = 1;
    cfg.max_response_bytes = 512;
    cfg.max_stream_bytes = 512;

    auto tp = wp::Transport::create(rt, srv.http_origin(), &cfg).value();

    // Path traversal, foreign origin, and Host mismatch rejection.
    auto bad_rel = tp.send("GET", "/../../secret");
    assert(!bad_rel.has_value() && bad_rel.error().status == WP_ERR_INVALID_ARG);
    auto bad_origin = tp.send("GET", "https://evil.example/v1");
    assert(!bad_origin.has_value() && bad_origin.error().status == WP_ERR_INVALID_ARG);
    auto bad_host = tp.send("GET", "/echo", {{"Host", "evil.example"}});
    assert(!bad_host.has_value() && bad_host.error().status == WP_ERR_INVALID_ARG);

    // Oversize declared Content-Length & unknown-length stream guard.
    assert(tp.send("GET", "/big-declared").error().status == WP_ERR_PROVIDER);
    assert(tp.stream("GET", "/big-stream", [](std::span<const uint8_t>) { return true; }).error().status == WP_ERR_PROVIDER);

    // Status mapping (401, 302 no redirect, 404, 413, 429 -> local gate).
    assert(tp.send("GET", "/status-401").error().status == WP_ERR_ACCOUNT_PAUSED);
    assert(tp.send("GET", "/status-302").error().status == WP_ERR_ACCOUNT_PAUSED);
    assert(tp.send("GET", "/does-not-exist").error().status == WP_ERR_REMOTE_NOT_FOUND);
    assert(tp.send("GET", "/status-413").error().status == WP_ERR_PROMPT_TOO_LONG);

    int hits_before_429 = srv.hits();
    auto r429 = tp.send("GET", "/status-429");
    assert(!r429.has_value());
    assert(r429.error().status == WP_ERR_RATE_LIMITED);
    assert(r429.error().retry_after_ms == 5000);
    assert(srv.hits() == hits_before_429 + 1);

    // Subsequent request MUST be rejected locally by transport cooldown without touching server.
    auto gated = tp.send("GET", "/echo");
    assert(!gated.has_value() && gated.error().status == WP_ERR_RATE_LIMITED);
    assert(srv.hits() == hits_before_429 + 1);

    // SSRF IP blocking when allow_private_ips == 0 (link-local, RFC1918, loopback v4/v6).
    wp_transport_config_t strict_cfg{};
    wp_transport_config_init(&strict_cfg);
    strict_cfg.allow_private_ips = 0;
    const char *blocked_origins[] = {
        "http://169.254.169.254",
        "http://10.0.0.1",
        "http://192.168.1.1",
        "http://172.16.0.1",
        "http://127.0.0.1",
        "http://[::1]",
    };
    for (const char *origin : blocked_origins) {
        auto ssrf = wp::Transport::create(rt, origin, &strict_cfg).value();
        assert(!ssrf.send("GET", "/").has_value());
    }
}

void test_websocket_retry_after_and_lz4(LocalTestServer &srv) {
    auto rt = wp::Runtime::create().value();
    wp_transport_config_t cfg{};
    wp_transport_config_init(&cfg);
    cfg.allow_private_ips = 1;

    auto ws_res = wp::WebSocket::connect(rt, srv.ws_url(), &cfg);
    assert(ws_res.has_value());
    auto ws = std::move(ws_res).value();

    assert(ws.send_text("hello-native-ws").has_value());
    auto rx_text = ws.recv(2000);
    assert(rx_text.has_value());
    std::string rx_str(rx_text.value().first.begin(), rx_text.value().first.end());
    assert(rx_str == "hello-native-ws");
    assert((rx_text.value().second & WP_WS_TEXT) != 0);

    std::vector<uint8_t> bin = {0x01, 0x02, 0xFE, 0xFF};
    assert(ws.send_binary(bin).has_value());
    auto rx_bin = ws.recv(2000);
    assert(rx_bin.has_value());
    assert(rx_bin.value().first == bin);
    assert((rx_bin.value().second & WP_WS_BINARY) != 0);
    assert(ws.close().has_value());

    // Retry-After parser parity.
    using wp::core::transport::parse_retry_after_ms;
    assert(parse_retry_after_ms(" 2.5 ") == 2500);
    assert(parse_retry_after_ms("0") == 0);
    assert(!parse_retry_after_ms("-5").has_value());
    assert(!parse_retry_after_ms("nan").has_value());
    assert(!parse_retry_after_ms("inf").has_value());
    assert(parse_retry_after_ms("Wed, 21 Oct 2026 07:28:10 GMT", 1792567680) == 10000);
    assert(parse_retry_after_ms("Wed, 21 Oct 2026 07:28:00 GMT", 1792567690) == 0);

    // LZ4 compression & limit guard.
    wp_error_t err;
    wp_error_init(&err);
    const std::string plain(1024, 'A');
    wp_owned_bytes_t comp{};
    assert(
        wp_lz4_compress(
            wp_bytes_view_t{reinterpret_cast<const uint8_t *>(plain.data()), plain.size()},
            nullptr,
            &comp,
            &err
        ) == WP_OK
    );
    assert(comp.len < plain.size());

    wp_owned_bytes_t decomp{};
    assert(
        wp_lz4_decompress(wp_bytes_view_t{comp.data, comp.len}, 2048, nullptr, &decomp, &err) == WP_OK
    );
    assert(decomp.len == plain.size());
    assert(std::memcmp(decomp.data, plain.data(), plain.size()) == 0);

    wp_owned_bytes_t too_small{};
    assert(
        wp_lz4_decompress(wp_bytes_view_t{comp.data, comp.len}, 100, nullptr, &too_small, &err)
        == WP_ERR_CONTENT
    );

    wp_owned_bytes_free(&comp);
    wp_owned_bytes_free(&decomp);
    wp_owned_bytes_free(&too_small);
    wp_error_reset(&err);
}

struct MockVtableCtx {
    int calls = 0;
};

wp_status_t mock_buffered(
    void *ctx,
    const wp_http_request_t *,
    wp_http_response_t *out_resp,
    wp_error_t *
) {
    auto *m = static_cast<MockVtableCtx *>(ctx);
    m->calls += 1;
    out_resp->status_code = 200;
    const char *msg = "from-custom-vtable";
    const size_t n = std::strlen(msg);
    out_resp->body.data = static_cast<uint8_t *>(std::malloc(n));
    std::memcpy(out_resp->body.data, msg, n);
    out_resp->body.len = n;
    return WP_OK;
}

void test_custom_transport_vtable() {
    auto rt = wp::Runtime::create().value();
    MockVtableCtx mctx{};
    wp_transport_vtable_t vt{};
    vt.struct_size = sizeof(wp_transport_vtable_t);
    vt.ctx = &mctx;
    vt.request_buffered = &mock_buffered;
    vt.request_stream = [](void *ctx, const wp_http_request_t *, wp_http_chunk_cb, void *,
                           uint32_t *status, wp_error_t *) {
        ++static_cast<MockVtableCtx *>(ctx)->calls;
        *status = 200;
        return WP_OK;
    };

    auto tp = wp::Transport::create(rt, "https://chatgpt.com", nullptr, &vt).value();
    auto resp = tp.send("GET", "/backend-api/models");
    assert(resp.has_value());
    assert(resp.value().text() == "from-custom-vtable");
    auto token = wp::CancelToken::create().value();
    token.cancel();
    auto chunk = [](std::span<const uint8_t>) { return true; };
    assert(tp.send("GET", "/", {}, {}, {}, &token).error().status == WP_ERR_CANCELLED);
    assert(tp.stream("GET", "/", chunk, {}, {}, &token).error().status == WP_ERR_CANCELLED);
    assert(tp.stream("GET", "/", chunk, {{"X-Test", "invalid\nvalue"}}).error().status == WP_ERR_INVALID_ARG);
    assert(tp.send("GET", "/", {}, {{"sid", "invalid\rvalue"}}).error().status == WP_ERR_INVALID_ARG);
    wp_transport_record_rate_limit(tp.raw(), INT64_MAX);
    wp_transport_record_rate_limit(tp.raw(), 1);
    auto gated = tp.send("GET", "/");
    assert(gated.error().status == WP_ERR_RATE_LIMITED && gated.error().retry_after_ms > 1000);
    assert(mctx.calls == 1);
}

void test_http_501_maps_to_unsupported() {
    wp_error_t err{};
    wp_error_init(&err);
    wp_status_t st = wp::core::transport::check_http_status(
        501, {}, "grok", nullptr, &err
    );
    assert(st == WP_ERR_UNSUPPORTED_OPERATION);
    assert(err.http_status == 501);
    assert(err.message_submitted == WP_TRISTATE_FALSE);
    wp_error_reset(&err);
}

void test_http_status_message_submitted_tristate() {
    const std::uint32_t unsent[] = {400, 401, 403, 404, 405, 413, 422, 429, 501};
    for (std::uint32_t code : unsent) {
        wp_error_t err{};
        wp_error_init(&err);
        wp_status_t st = wp::core::transport::check_http_status(code, {}, "test", nullptr, &err);
        assert(st != WP_OK);
        assert(err.message_submitted == WP_TRISTATE_FALSE);
        wp_error_reset(&err);
    }
    const std::uint32_t unknown[] = {302, 500, 503};
    for (std::uint32_t code : unknown) {
        wp_error_t err{};
        wp_error_init(&err);
        wp_status_t st = wp::core::transport::check_http_status(code, {}, "test", nullptr, &err);
        assert(st != WP_OK);
        assert(err.message_submitted == WP_TRISTATE_UNKNOWN);
        wp_error_reset(&err);
    }
}

}  // namespace

int main() {
    LocalTestServer srv;
    test_http_echo_reuse_sse_and_cancel(srv);
    test_policies_errors_rate_limit_and_ssrf(srv);
    test_websocket_retry_after_and_lz4(srv);
    test_custom_transport_vtable();
    test_http_501_maps_to_unsupported();
    test_http_status_message_submitted_tristate();
    std::cout << "All native HTTP/2, WebSocket, yyjson, lz4, and policy tests passed." << std::endl;
    return 0;
}
