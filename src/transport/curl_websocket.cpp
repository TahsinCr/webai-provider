#include "transport/curl_websocket.hpp"

#include <openssl/evp.h>
#include <openssl/rand.h>

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#if defined(__has_include)
#  if __has_include(<curl/websockets.h>)
#    include <curl/websockets.h>
#  endif
#endif

#include "async/dns_resolver.hpp"
#include "async/reactor.hpp"
#include "error.hpp"
#include "transport/curl_transport.hpp"
#include "transport/network_policy.hpp"
#include "transport/tap_recorder.hpp"

#ifndef WP_HAS_CURL_WEBSOCKETS
#  define WP_HAS_CURL_WEBSOCKETS 0
#endif

namespace wp::core::transport {

namespace {

constexpr const char *kWsAcceptGuid = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
constexpr size_t kMaxHandshakeHeaderBytes = 64u * 1024u;

bool curl_supports_ws() noexcept {
#if WP_HAS_CURL_WEBSOCKETS && !defined(WP_FORCE_RAW_WEBSOCKETS)
    const curl_version_info_data *info = curl_version_info(CURLVERSION_NOW);
    if (info != nullptr && info->protocols != nullptr) {
        for (const char *const *p = info->protocols; *p != nullptr; ++p) {
            if (std::strcmp(*p, "ws") == 0) {
                return true;
            }
        }
    }
#endif
    return false;
}

std::string base64_encode(const uint8_t *data, size_t len) {
    if (len == 0) return {};
    std::string out(((len + 2) / 3) * 4 + 1, '\0');
    int written = EVP_EncodeBlock(
        reinterpret_cast<unsigned char *>(out.data()), data, static_cast<int>(len)
    );
    if (written < 0) return {};
    out.resize(static_cast<size_t>(written));
    return out;
}

std::string trim_ascii_ws(std::string_view sv) {
    while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\r')) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r')) {
        sv.remove_suffix(1);
    }
    return std::string(sv);
}

wp_socket_t get_active_socket(CURL *easy) noexcept {
    curl_socket_t sock = CURL_SOCKET_BAD;
    if (curl_easy_getinfo(easy, CURLINFO_ACTIVESOCKET, &sock) != CURLE_OK ||
        sock == CURL_SOCKET_BAD) {
        return WP_INVALID_SOCKET;
    }
    return static_cast<wp_socket_t>(sock);
}

async::Task<wp_status_t> raw_send_all_async(
    async::Reactor &reactor,
    CURL *easy,
    wp_socket_t sock,
    std::vector<uint8_t> data,
    uint32_t timeout_ms,
    std::shared_ptr<concurrency::CancelTokenState> cancel,
    wp_error_t *err
) {
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(timeout_ms > 0 ? timeout_ms : 5000u);
    size_t offset = 0;
    while (offset < data.size()) {
        if (cancel && cancel->is_cancelled()) {
            co_return wp::core::set_error(err, WP_ERR_CANCELLED, "WebSocket send cancelled");
        }
        size_t sent = 0;
        CURLcode rc = curl_easy_send(easy, data.data() + offset, data.size() - offset, &sent);
        if (rc == CURLE_AGAIN) {
            if (std::chrono::steady_clock::now() >= deadline) {
                co_return wp::core::set_error(err, WP_ERR_STREAM, "WebSocket send timed out");
            }
            if (sock == WP_INVALID_SOCKET) {
                sock = get_active_socket(easy);
            }
            uint32_t ready = co_await reactor.wait_socket(sock, WP_POLL_WRITE, deadline, cancel);
            if (ready == 0) {
                if (cancel && cancel->is_cancelled()) {
                    co_return wp::core::set_error(err, WP_ERR_CANCELLED, "WebSocket send cancelled");
                }
                co_return wp::core::set_error(err, WP_ERR_STREAM, "WebSocket send timed out");
            }
            continue;
        }
        if (rc != CURLE_OK) {
            co_return wp::core::set_error(err, WP_ERR_STREAM, curl_easy_strerror(rc));
        }
        if (sent == 0) {
            co_return wp::core::set_error(err, WP_ERR_STREAM, "WebSocket socket closed while sending");
        }
        offset += sent;
    }
    co_return WP_OK;
}

async::Task<wp_status_t> raw_recv_more_async(
    async::Reactor &reactor,
    CURL *easy,
    wp_socket_t sock,
    std::vector<uint8_t> &buf,
    std::chrono::steady_clock::time_point deadline,
    std::shared_ptr<concurrency::CancelTokenState> cancel,
    wp_error_t *err
) {
    uint8_t chunk[8192];
    for (;;) {
        if (cancel && cancel->is_cancelled()) {
            co_return wp::core::set_error(err, WP_ERR_CANCELLED, "WebSocket receive cancelled");
        }
        size_t nread = 0;
        CURLcode rc = curl_easy_recv(easy, chunk, sizeof(chunk), &nread);
        if (rc == CURLE_AGAIN) {
            if (std::chrono::steady_clock::now() >= deadline) {
                co_return wp::core::set_error(err, WP_ERR_STREAM, "WebSocket receive timed out");
            }
            if (sock == WP_INVALID_SOCKET) {
                sock = get_active_socket(easy);
            }
            if (sock == WP_INVALID_SOCKET) {
                co_return wp::core::set_error(err, WP_ERR_STREAM, "WebSocket socket is unavailable");
            }
            const auto wait_start = std::chrono::steady_clock::now();
            uint32_t ready = co_await reactor.wait_socket(sock, WP_POLL_READ, deadline, cancel);
            if (ready == 0) {
                if (cancel && cancel->is_cancelled()) {
                    co_return wp::core::set_error(err, WP_ERR_CANCELLED, "WebSocket receive cancelled");
                }
                co_return wp::core::set_error(err, WP_ERR_STREAM, "WebSocket receive timed out");
            }
            if ((ready & WP_POLL_ERROR) != 0 && (ready & WP_POLL_READ) == 0) {
                co_return wp::core::set_error(err, WP_ERR_STREAM, "WebSocket connection closed");
            }
            if (std::chrono::steady_clock::now() - wait_start < std::chrono::milliseconds(1)) {
                (void)co_await reactor.sleep_for(std::chrono::milliseconds(1), cancel);
            }
            continue;
        }
        if (rc != CURLE_OK) {
            co_return wp::core::set_error(err, WP_ERR_STREAM, curl_easy_strerror(rc));
        }
        if (nread == 0) {
            co_return wp::core::set_error(err, WP_ERR_STREAM, "WebSocket connection closed by peer");
        }
        buf.insert(buf.end(), chunk, chunk + nread);
        co_return WP_OK;
    }
}

async::Task<wp_status_t> raw_ws_handshake_async(
    async::Reactor &reactor,
    CURL *easy,
    const ParsedUrl &parsed,
    const std::vector<std::pair<std::string, std::string>> &headers,
    uint32_t timeout_ms,
    std::shared_ptr<concurrency::CancelTokenState> cancel,
    std::vector<uint8_t> &out_rx_buf,
    wp_error_t *err
) {
    uint8_t nonce[16] = {};
    if (RAND_bytes(nonce, sizeof(nonce)) != 1) {
        co_return wp::core::set_error(err, WP_ERR_PROVIDER, "Failed to generate WebSocket nonce");
    }
    const std::string ws_key = base64_encode(nonce, sizeof(nonce));

    std::string expected_src = ws_key + kWsAcceptGuid;
    uint8_t sha1_digest[EVP_MAX_MD_SIZE] = {};
    unsigned int sha1_len = 0;
    if (EVP_Digest(
            expected_src.data(), expected_src.size(), sha1_digest, &sha1_len, EVP_sha1(), nullptr
        ) != 1) {
        co_return wp::core::set_error(err, WP_ERR_PROVIDER, "Failed to hash WebSocket accept key");
    }
    const std::string expected_accept = base64_encode(sha1_digest, sha1_len);

    std::string req;
    req.reserve(512);
    req.append("GET ");
    req.append(parsed.path_and_query.empty() ? "/" : parsed.path_and_query);
    req.append(" HTTP/1.1\r\nHost: ");
    req.append(parsed.netloc);
    req.append("\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: ");
    req.append(ws_key);
    req.append("\r\nSec-WebSocket-Version: 13\r\n");

    for (const auto &[k, v] : headers) {
        if (k.empty()) continue;
        if (iequals_ascii(k, "Host") ||
            iequals_ascii(k, "Upgrade") ||
            iequals_ascii(k, "Connection") ||
            iequals_ascii(k, "Sec-WebSocket-Key") ||
            iequals_ascii(k, "Sec-WebSocket-Version")) {
            continue;
        }
        req.append(k);
        req.append(": ");
        req.append(v);
        req.append("\r\n");
    }
    req.append("\r\n");

    wp_socket_t sock = get_active_socket(easy);
    std::vector<uint8_t> req_bytes(req.begin(), req.end());
    wp_status_t send_rc = co_await raw_send_all_async(
        reactor, easy, sock, std::move(req_bytes), timeout_ms, cancel, err
    );
    if (send_rc != WP_OK) co_return send_rc;

    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(timeout_ms > 0 ? timeout_ms : 5000u);
    static constexpr const uint8_t kEndHdr[] = {'\r', '\n', '\r', '\n'};
    size_t hdr_end = std::string::npos;
    for (;;) {
        auto it = std::search(out_rx_buf.begin(), out_rx_buf.end(), kEndHdr, kEndHdr + 4);
        if (it != out_rx_buf.end()) {
            hdr_end = static_cast<size_t>(std::distance(out_rx_buf.begin(), it));
            break;
        }
        if (out_rx_buf.size() >= kMaxHandshakeHeaderBytes) {
            co_return wp::core::set_error(err, WP_ERR_STREAM, "WebSocket handshake response too large");
        }
        wp_status_t rrc = co_await raw_recv_more_async(
            reactor, easy, sock, out_rx_buf, deadline, cancel, err
        );
        if (rrc != WP_OK) co_return rrc;
    }

    std::string_view hdr_sv(reinterpret_cast<const char *>(out_rx_buf.data()), hdr_end);
    size_t line_end = hdr_sv.find("\r\n");
    std::string_view status_line =
        (line_end == std::string_view::npos) ? hdr_sv : hdr_sv.substr(0, line_end);
    if (status_line.find(" 101 ") == std::string_view::npos && !status_line.ends_with(" 101")) {
        co_return wp::core::set_error(
            err, WP_ERR_STREAM,
            "WebSocket upgrade rejected by peer (" + std::string(status_line) + ")"
        );
    }

    bool accept_ok = false;
    size_t pos = (line_end == std::string_view::npos) ? hdr_sv.size() : (line_end + 2);
    while (pos < hdr_sv.size()) {
        size_t next = hdr_sv.find("\r\n", pos);
        std::string_view line =
            (next == std::string_view::npos) ? hdr_sv.substr(pos) : hdr_sv.substr(pos, next - pos);
        pos = (next == std::string_view::npos) ? hdr_sv.size() : (next + 2);
        size_t colon = line.find(':');
        if (colon == std::string_view::npos) continue;
        std::string_view key = line.substr(0, colon);
        if (iequals_ascii(key, "Sec-WebSocket-Accept")) {
            if (trim_ascii_ws(line.substr(colon + 1)) == expected_accept) {
                accept_ok = true;
            }
        }
    }
    if (!accept_ok) {
        co_return wp::core::set_error(err, WP_ERR_STREAM, "Invalid Sec-WebSocket-Accept header");
    }

    out_rx_buf.erase(out_rx_buf.begin(), out_rx_buf.begin() + static_cast<std::ptrdiff_t>(hdr_end + 4));
    co_return WP_OK;
}

async::Task<wp_status_t> raw_ws_send_frame_async(
    async::Reactor &reactor,
    wp_ws_t *ws,
    std::vector<uint8_t> payload,
    uint32_t flags,
    std::shared_ptr<concurrency::CancelTokenState> cancel,
    wp_error_t *err
) {
    uint8_t opcode = 0x1;
    if (flags & WP_WS_CLOSE) opcode = 0x8;
    else if (flags & WP_WS_PING) opcode = 0x9;
    else if (flags & WP_WS_PONG) opcode = 0xA;
    else if (flags & WP_WS_BINARY) opcode = 0x2;

    uint8_t mask[4] = {};
    if (RAND_bytes(mask, sizeof(mask)) != 1) {
        co_return wp::core::set_error(err, WP_ERR_PROVIDER, "Failed to generate WebSocket mask");
    }

    const uint64_t plen = static_cast<uint64_t>(payload.size());
    const size_t ext_len = (plen < 126) ? 0u : ((plen <= 0xFFFFu) ? 2u : 8u);
    const size_t hdr_len = 2u + ext_len + 4u;
    std::vector<uint8_t> wire(hdr_len + payload.size());
    size_t pos = 0;
    const uint8_t fin_bit = (flags & WP_WS_CONT) ? 0x00 : 0x80;
    wire[pos++] = static_cast<uint8_t>(fin_bit | opcode);
    if (plen < 126) {
        wire[pos++] = static_cast<uint8_t>(0x80u | plen);
    } else if (plen <= 0xFFFFu) {
        wire[pos++] = static_cast<uint8_t>(0x80u | 126u);
        wire[pos++] = static_cast<uint8_t>((plen >> 8) & 0xFFu);
        wire[pos++] = static_cast<uint8_t>(plen & 0xFFu);
    } else {
        wire[pos++] = static_cast<uint8_t>(0x80u | 127u);
        for (int shift = 56; shift >= 0; shift -= 8) {
            wire[pos++] = static_cast<uint8_t>((plen >> shift) & 0xFFu);
        }
    }
    std::memcpy(wire.data() + pos, mask, 4);
    pos += 4;
    for (size_t i = 0; i < payload.size(); ++i) {
        wire[pos + i] = static_cast<uint8_t>(payload[i] ^ mask[i % 4]);
    }

    wp_socket_t sock = get_active_socket(ws->easy);
    co_return co_await raw_send_all_async(
        reactor, ws->easy, sock, std::move(wire), 5000, std::move(cancel), err
    );
}

async::Task<wp_status_t> raw_ws_recv_message_async(
    async::Reactor &reactor,
    wp_ws_t *ws,
    uint32_t timeout_ms,
    std::shared_ptr<concurrency::CancelTokenState> cancel,
    wp_owned_bytes_t *out_payload,
    uint32_t *out_flags,
    wp_error_t *err
) {
    wp_socket_t sock = get_active_socket(ws->easy);
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(timeout_ms > 0 ? timeout_ms : 5000u);

    std::vector<uint8_t> accum;
    uint32_t mapped_flags = 0;

    for (;;) {
        while (ws->raw_rx_buf.size() < 2) {
            wp_status_t rrc = co_await raw_recv_more_async(
                reactor, ws->easy, sock, ws->raw_rx_buf, deadline, cancel, err
            );
            if (rrc != WP_OK) co_return rrc;
        }

        const uint8_t b0 = ws->raw_rx_buf[0];
        const uint8_t b1 = ws->raw_rx_buf[1];
        const bool fin = (b0 & 0x80u) != 0;
        const uint8_t opcode = b0 & 0x0Fu;
        const bool masked = (b1 & 0x80u) != 0;
        uint64_t plen = b1 & 0x7Fu;
        size_t hdr_len = 2;

        if (plen == 126) {
            hdr_len += 2;
            while (ws->raw_rx_buf.size() < hdr_len) {
                wp_status_t rrc = co_await raw_recv_more_async(
                    reactor, ws->easy, sock, ws->raw_rx_buf, deadline, cancel, err
                );
                if (rrc != WP_OK) co_return rrc;
            }
            plen = (static_cast<uint64_t>(ws->raw_rx_buf[2]) << 8) |
                   static_cast<uint64_t>(ws->raw_rx_buf[3]);
        } else if (plen == 127) {
            hdr_len += 8;
            while (ws->raw_rx_buf.size() < hdr_len) {
                wp_status_t rrc = co_await raw_recv_more_async(
                    reactor, ws->easy, sock, ws->raw_rx_buf, deadline, cancel, err
                );
                if (rrc != WP_OK) co_return rrc;
            }
            plen = 0;
            for (size_t i = 0; i < 8; ++i) {
                plen = (plen << 8) | static_cast<uint64_t>(ws->raw_rx_buf[2 + i]);
            }
        }

        if (plen > ws->max_frame_bytes || plen > (ws->max_frame_bytes - accum.size())) {
            co_return wp::core::set_error(
                err, WP_ERR_PROVIDER, "WebSocket frame exceeds max_response_bytes"
            );
        }

        uint8_t mask_key[4] = {};
        if (masked) {
            while (ws->raw_rx_buf.size() < hdr_len + 4) {
                wp_status_t rrc = co_await raw_recv_more_async(
                    reactor, ws->easy, sock, ws->raw_rx_buf, deadline, cancel, err
                );
                if (rrc != WP_OK) co_return rrc;
            }
            std::memcpy(mask_key, ws->raw_rx_buf.data() + hdr_len, 4);
            hdr_len += 4;
        }

        const size_t total_frame_bytes = hdr_len + static_cast<size_t>(plen);
        while (ws->raw_rx_buf.size() < total_frame_bytes) {
            wp_status_t rrc = co_await raw_recv_more_async(
                reactor, ws->easy, sock, ws->raw_rx_buf, deadline, cancel, err
            );
            if (rrc != WP_OK) co_return rrc;
        }

        const size_t old_size = accum.size();
        accum.insert(
            accum.end(),
            ws->raw_rx_buf.begin() + static_cast<std::ptrdiff_t>(hdr_len),
            ws->raw_rx_buf.begin() + static_cast<std::ptrdiff_t>(total_frame_bytes)
        );
        if (masked) {
            for (size_t i = 0; i < static_cast<size_t>(plen); ++i) {
                accum[old_size + i] ^= mask_key[i % 4];
            }
        }
        ws->raw_rx_buf.erase(
            ws->raw_rx_buf.begin(),
            ws->raw_rx_buf.begin() + static_cast<std::ptrdiff_t>(total_frame_bytes)
        );

        if (opcode == 0x1) mapped_flags |= WP_WS_TEXT;
        else if (opcode == 0x2) mapped_flags |= WP_WS_BINARY;
        else if (opcode == 0x8) {
            mapped_flags |= WP_WS_CLOSE;
            ws->closed = true;
        } else if (opcode == 0x9) mapped_flags |= WP_WS_PING;
        else if (opcode == 0xA) mapped_flags |= WP_WS_PONG;

        if (!fin && opcode != 0x8) {
            continue;
        }
        break;
    }

    if (out_flags != nullptr) *out_flags = mapped_flags;
    if (ws->tap_ws_id != 0) {
        if (TapRecorder *tap = active_tap_recorder()) {
            tap->record_ws_frame(
                ws->tap_ws_id,
                /*inbound=*/true,
                mapped_flags,
                accum.empty() ? nullptr : accum.data(),
                accum.size()
            );
        }
    }
    if (accum.empty()) co_return WP_OK;
    co_return ws->allocator.make_owned_bytes(accum.data(), accum.size(), out_payload, err);
}

std::vector<std::pair<std::string, std::string>> copy_kv_list(wp_kv_list_t list) {
    std::vector<std::pair<std::string, std::string>> out;
    if (list.count == 0 || list.items == nullptr) return out;
    out.reserve(list.count);
    for (size_t i = 0; i < list.count; ++i) {
        const wp_kv_t &kv = list.items[i];
        std::string k = (kv.key.data && kv.key.len > 0) ? std::string(kv.key.data, kv.key.len) : std::string{};
        std::string v = (kv.value.data && kv.value.len > 0) ? std::string(kv.value.data, kv.value.len) : std::string{};
        out.emplace_back(std::move(k), std::move(v));
    }
    return out;
}

}  // namespace

async::Task<wp_status_t> ws_connect_async(
    std::string url,
    std::vector<std::pair<std::string, std::string>> headers,
    wp_transport_config_t cfg,
    std::shared_ptr<concurrency::CancelTokenState> cancel,
    wp_ws_t **out_ws,
    wp_error_t *err
) {
    if (out_ws == nullptr) {
        co_return wp::core::set_error(err, WP_ERR_INVALID_ARG, "out_ws must not be null");
    }
    *out_ws = nullptr;

    async::Reactor *reactor = co_await async::current_reactor();
    if (reactor == nullptr) {
        co_return wp::core::set_error(err, WP_ERR_INVALID_STATE, "No active reactor bound to WebSocket coroutine");
    }

    if (cancel && cancel->is_cancelled()) {
        co_return wp::core::set_error(err, WP_ERR_CANCELLED, "WebSocket connect cancelled");
    }

    auto parsed = parse_http_or_ws_url(
        url, /*require_http=*/false, /*require_origin_only=*/false, err
    );
    if (!parsed.has_value()) {
        co_return WP_ERR_CONFIGURATION;
    }
    if (parsed->scheme != "ws" && parsed->scheme != "wss") {
        co_return wp::core::set_error(
            err, WP_ERR_CONFIGURATION, "WebSocket URL must use ws:// or wss://"
        );
    }

    std::string resolve_entry;
    struct curl_slist *resolve_slist = nullptr;
    const std::string proxy =
        (cfg.proxy_url.data && cfg.proxy_url.len > 0)
            ? std::string(cfg.proxy_url.data, cfg.proxy_url.len)
            : std::string();
    const bool use_proxy = has_proxy_configured(proxy, cfg.trust_env_proxy != 0, parsed->host);

    if (!use_proxy) {
        auto dns_res = co_await async::resolve_host_async(
            *reactor,
            parsed->host,
            parsed->port,
            cfg.allow_ipv6 != 0,
            cfg.allow_private_ips != 0,
            cancel
        );
        if (dns_res.status != WP_OK) {
            co_return wp::core::set_error(err, dns_res.status, dns_res.error_message);
        }
        if (!is_ip_literal(parsed->host)) {
            resolve_entry = format_curl_resolve_entry(parsed->host, parsed->port, dns_res.ips);
            resolve_slist = curl_slist_append(nullptr, resolve_entry.c_str());
        }
    }

    ensure_curl_global_init();
    CURL *easy = curl_easy_init();
    if (easy == nullptr) {
        if (resolve_slist) curl_slist_free_all(resolve_slist);
        co_return wp::core::set_error(err, WP_ERR_OUT_OF_MEMORY, "Failed to initialize curl WebSocket");
    }

    const bool use_raw = !curl_supports_ws();
    std::string url_str;
    if (use_raw) {
        url_str = (parsed->scheme == "wss" ? "https://" : "http://") + parsed->netloc +
                  (parsed->path_and_query.empty() ? "/" : parsed->path_and_query);
        curl_easy_setopt(easy, CURLOPT_CONNECT_ONLY, 1L);
    } else {
        url_str = url;
        curl_easy_setopt(easy, CURLOPT_CONNECT_ONLY, 2L);
    }

    // RFC 6455 upgrades run over a dedicated HTTP/1.1 connection. Forcing HTTP/1.1 and a fresh
    // socket prevents libcurl (notably older builds with nghttp2 and without native WebSocket
    // support) from negotiating ALPN h2 or reusing a pooled HTTP/2 connection from the shared
    // CURLM reactor — which otherwise causes curl_easy_send() to dispatch into http2_send()
    // with a null stream and crash with SIGSEGV. Note: do NOT set CURLOPT_FORBID_REUSE here;
    // libcurl requires the connect-only connection to remain in the handle cache for
    // curl_easy_send()/curl_easy_recv().
    curl_easy_setopt(easy, CURLOPT_HTTP_VERSION, static_cast<long>(CURL_HTTP_VERSION_1_1));
    curl_easy_setopt(easy, CURLOPT_FRESH_CONNECT, 1L);

    curl_easy_setopt(easy, CURLOPT_URL, url_str.c_str());
    curl_easy_setopt(easy, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(easy, CURLOPT_CONNECTTIMEOUT_MS, static_cast<long>(cfg.connect_timeout_ms));
    if (!cfg.verify_tls) {
        curl_easy_setopt(easy, CURLOPT_SSL_VERIFYPEER, 0L);
        curl_easy_setopt(easy, CURLOPT_SSL_VERIFYHOST, 0L);
    } else {
        apply_default_ca_bundle(easy);
    }
    if (!proxy.empty()) {
        curl_easy_setopt(easy, CURLOPT_PROXY, proxy.c_str());
    } else if (!cfg.trust_env_proxy) {
        curl_easy_setopt(easy, CURLOPT_NOPROXY, "*");
    }
    if (resolve_slist != nullptr) {
        curl_easy_setopt(easy, CURLOPT_RESOLVE, resolve_slist);
    }

    struct curl_slist *hdr_slist = nullptr;
    if (!use_raw) {
        for (const auto &[k, v] : headers) {
            if (k.empty()) continue;
            hdr_slist = curl_slist_append(hdr_slist, (k + ": " + v).c_str());
        }
        if (hdr_slist != nullptr) {
            curl_easy_setopt(easy, CURLOPT_HTTPHEADER, hdr_slist);
        }
    }

    CURLcode rc = co_await reactor->perform_easy(
        easy, cancel, nullptr, /*keep_attached_on_ok=*/true
    );
    if (hdr_slist != nullptr) curl_slist_free_all(hdr_slist);
    if (resolve_slist != nullptr) curl_slist_free_all(resolve_slist);

    if (rc != CURLE_OK) {
        long http_code = 0;
        (void)curl_easy_getinfo(easy, CURLINFO_RESPONSE_CODE, &http_code);
        curl_easy_cleanup(easy);
        if (cancel && cancel->is_cancelled()) {
            co_return wp::core::set_error(err, WP_ERR_CANCELLED, "WebSocket handshake cancelled");
        }
        std::string msg = curl_easy_strerror(rc);
        if (http_code > 0) {
            msg += " (HTTP " + std::to_string(http_code) + ")";
        }
        co_return wp::core::set_error(err, WP_ERR_STREAM, msg);
    }

    std::vector<uint8_t> initial_rx;
    if (use_raw) {
        const uint32_t hs_timeout = cfg.connect_timeout_ms > 0 ? cfg.connect_timeout_ms : 5000u;
        wp_status_t hs_rc = co_await raw_ws_handshake_async(
            *reactor, easy, *parsed, headers, hs_timeout, cancel, initial_rx, err
        );
        if (hs_rc != WP_OK) {
            reactor->release_kept_easy(easy, /*cleanup_easy=*/true);
            co_return hs_rc;
        }
    }

    wp::core::Allocator alloc = wp::core::Allocator::system();
    void *raw = alloc.allocate(sizeof(wp_ws_t));
    if (raw == nullptr) {
        reactor->release_kept_easy(easy, /*cleanup_easy=*/true);
        co_return wp::core::set_error(err, WP_ERR_OUT_OF_MEMORY, "Failed to allocate wp_ws_t");
    }
    try {
        uint64_t tap_id = 0;
        if (TapRecorder *tap = active_tap_recorder()) {
            tap_id = tap->begin_ws_session(url);
        }
        *out_ws = new (raw) wp_ws{
            alloc,
            nullptr,
            reactor,
            reactor->inbox(),
            easy,
            cfg.max_response_bytes > 0 ? cfg.max_response_bytes : (64u * 1024u * 1024u),
            false,
            use_raw,
            std::move(initial_rx),
            tap_id,
        };
    } catch (...) {
        reactor->release_kept_easy(easy, /*cleanup_easy=*/true);
        alloc.deallocate(raw);
        co_return wp::core::set_error(err, WP_ERR_OUT_OF_MEMORY, "Failed to construct wp_ws_t");
    }
    co_return WP_OK;
}

async::Task<wp_status_t> ws_send_async(
    wp_ws_t *ws,
    std::vector<uint8_t> payload,
    uint32_t flags,
    std::shared_ptr<concurrency::CancelTokenState> cancel,
    wp_error_t *err
) {
    if (ws == nullptr || ws->easy == nullptr) {
        co_return wp::core::set_error(err, WP_ERR_INVALID_ARG, "Invalid WebSocket handle");
    }
    if (ws->closed) {
        co_return wp::core::set_error(err, WP_ERR_INVALID_STATE, "WebSocket is already closed");
    }
    async::Reactor *reactor = co_await async::current_reactor();
    if (reactor == nullptr) {
        co_return wp::core::set_error(err, WP_ERR_INVALID_STATE, "No active reactor bound to WebSocket coroutine");
    }

    if (ws->tap_ws_id != 0) {
        if (TapRecorder *tap = active_tap_recorder()) {
            tap->record_ws_frame(
                ws->tap_ws_id,
                /*inbound=*/false,
                flags,
                payload.empty() ? nullptr : payload.data(),
                payload.size()
            );
        }
    }
    if (ws->use_raw_rfc6455) {
        co_return co_await raw_ws_send_frame_async(
            *reactor, ws, std::move(payload), flags, std::move(cancel), err
        );
    }

#if !WP_HAS_CURL_WEBSOCKETS
    co_return wp::core::set_error(err, WP_ERR_UNSUPPORTED_OPERATION, "WebSocket support unavailable");
#else
    unsigned int curl_flags = 0;
    if (flags & WP_WS_TEXT) curl_flags |= CURLWS_TEXT;
    if (flags & WP_WS_BINARY) curl_flags |= CURLWS_BINARY;
    if (flags & WP_WS_CONT) curl_flags |= CURLWS_CONT;
    if (flags & WP_WS_CLOSE) curl_flags |= CURLWS_CLOSE;
    if (flags & WP_WS_PING) curl_flags |= CURLWS_PING;
    if (flags & WP_WS_PONG) curl_flags |= CURLWS_PONG;
    if (curl_flags == 0) curl_flags = CURLWS_TEXT;

    wp_socket_t sock = get_active_socket(ws->easy);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(5000);
    size_t offset = 0;
    const size_t total = payload.size();
    do {
        if (cancel && cancel->is_cancelled()) {
            co_return wp::core::set_error(err, WP_ERR_CANCELLED, "WebSocket send cancelled");
        }
        size_t sent = 0;
        const uint8_t *ptr = payload.empty() ? nullptr : (payload.data() + offset);
        CURLcode rc = curl_ws_send(ws->easy, ptr, total - offset, &sent, 0, curl_flags);
        if (rc == CURLE_AGAIN) {
            if (sock == WP_INVALID_SOCKET) sock = get_active_socket(ws->easy);
            if (sock == WP_INVALID_SOCKET) {
                ws->closed = true;
                co_return wp::core::set_error(err, WP_ERR_STREAM, "WebSocket socket is unavailable");
            }
            uint32_t ready = co_await reactor->wait_socket(sock, WP_POLL_WRITE, deadline, cancel);
            if (ready == 0) {
                if (cancel && cancel->is_cancelled()) {
                    co_return wp::core::set_error(err, WP_ERR_CANCELLED, "WebSocket send cancelled");
                }
                co_return wp::core::set_error(err, WP_ERR_STREAM, "WebSocket send timed out");
            }
            if ((ready & WP_POLL_ERROR) != 0 && (ready & WP_POLL_WRITE) == 0) {
                ws->closed = true;
                co_return wp::core::set_error(err, WP_ERR_STREAM, "WebSocket connection closed");
            }
            continue;
        }
        if (rc != CURLE_OK) {
            co_return wp::core::set_error(err, WP_ERR_STREAM, curl_easy_strerror(rc));
        }
        offset += sent;
    } while (offset < total);

    co_return WP_OK;
#endif
}

async::Task<wp_status_t> ws_recv_async(
    wp_ws_t *ws,
    uint32_t timeout_ms,
    std::shared_ptr<concurrency::CancelTokenState> cancel,
    wp_owned_bytes_t *out_payload,
    uint32_t *out_flags,
    wp_error_t *err
) {
    if (ws == nullptr || ws->easy == nullptr || out_payload == nullptr) {
        co_return wp::core::set_error(err, WP_ERR_INVALID_ARG, "ws and out_payload must not be null");
    }
    wp_owned_bytes_free(out_payload);
    if (out_flags != nullptr) *out_flags = 0;

    if (ws->closed) {
        co_return wp::core::set_error(err, WP_ERR_INVALID_STATE, "WebSocket is closed");
    }
    async::Reactor *reactor = co_await async::current_reactor();
    if (reactor == nullptr) {
        co_return wp::core::set_error(err, WP_ERR_INVALID_STATE, "No active reactor bound to WebSocket coroutine");
    }

    if (ws->use_raw_rfc6455) {
        co_return co_await raw_ws_recv_message_async(
            *reactor, ws, timeout_ms, std::move(cancel), out_payload, out_flags, err
        );
    }

#if !WP_HAS_CURL_WEBSOCKETS
    co_return wp::core::set_error(err, WP_ERR_UNSUPPORTED_OPERATION, "WebSocket support unavailable");
#else
    wp_socket_t sock = get_active_socket(ws->easy);
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(timeout_ms > 0 ? timeout_ms : 5000u);

    std::vector<uint8_t> accum;
    uint32_t mapped_flags = 0;
    uint8_t chunk[8192];
    unsigned fast_again_spins = 0;

    for (;;) {
        if (cancel && cancel->is_cancelled()) {
            co_return wp::core::set_error(err, WP_ERR_CANCELLED, "WebSocket receive cancelled");
        }

        size_t nread = 0;
        const struct curl_ws_frame *meta = nullptr;
        CURLcode rc = curl_ws_recv(ws->easy, chunk, sizeof(chunk), &nread, &meta);
        if (rc == CURLE_AGAIN) {
            if (std::chrono::steady_clock::now() >= deadline) {
                co_return wp::core::set_error(err, WP_ERR_STREAM, "WebSocket receive timed out");
            }
            if (sock == WP_INVALID_SOCKET) sock = get_active_socket(ws->easy);
            if (sock == WP_INVALID_SOCKET) {
                ws->closed = true;
                co_return wp::core::set_error(err, WP_ERR_STREAM, "WebSocket socket is unavailable");
            }
            const auto wait_start = std::chrono::steady_clock::now();
            uint32_t ready = co_await reactor->wait_socket(sock, WP_POLL_READ, deadline, cancel);
            if (ready == 0) {
                if (cancel && cancel->is_cancelled()) {
                    co_return wp::core::set_error(err, WP_ERR_CANCELLED, "WebSocket receive cancelled");
                }
                co_return wp::core::set_error(err, WP_ERR_STREAM, "WebSocket receive timed out");
            }
            if ((ready & WP_POLL_ERROR) != 0 && (ready & WP_POLL_READ) == 0) {
                ws->closed = true;
                co_return wp::core::set_error(err, WP_ERR_STREAM, "WebSocket connection closed");
            }
            if (std::chrono::steady_clock::now() - wait_start < std::chrono::milliseconds(1)) {
                ++fast_again_spins;
                if (fast_again_spins >= 8) {
                    if (fast_again_spins >= 32 && (ready & WP_POLL_ERROR) != 0) {
                        ws->closed = true;
                        co_return wp::core::set_error(
                            err, WP_ERR_STREAM, "WebSocket connection stalled or closed"
                        );
                    }
                    (void)co_await reactor->sleep_for(std::chrono::milliseconds(5), cancel);
                }
            } else {
                fast_again_spins = 0;
            }
            continue;
        }
        fast_again_spins = 0;
        if (rc == CURLE_GOT_NOTHING) {
            ws->closed = true;
            co_return wp::core::set_error(err, WP_ERR_STREAM, "WebSocket connection closed by peer");
        }
        if (rc != CURLE_OK) {
            co_return wp::core::set_error(err, WP_ERR_STREAM, curl_easy_strerror(rc));
        }

        if (nread > 0) {
            if (accum.size() + nread > ws->max_frame_bytes) {
                co_return wp::core::set_error(
                    err, WP_ERR_PROVIDER, "WebSocket frame exceeds max_response_bytes"
                );
            }
            accum.insert(accum.end(), chunk, chunk + nread);
        }

        if (meta != nullptr) {
            if (meta->flags & CURLWS_TEXT) mapped_flags |= WP_WS_TEXT;
            if (meta->flags & CURLWS_BINARY) mapped_flags |= WP_WS_BINARY;
            if (meta->flags & CURLWS_CLOSE) {
                mapped_flags |= WP_WS_CLOSE;
                ws->closed = true;
            }
            if (meta->flags & CURLWS_PING) mapped_flags |= WP_WS_PING;
            if (meta->flags & CURLWS_PONG) mapped_flags |= WP_WS_PONG;
            if (meta->bytesleft > 0) {
                continue;
            }
            if ((meta->flags & CURLWS_CONT) != 0 && !(meta->flags & CURLWS_CLOSE)) {
                continue;
            }
        }
        break;
    }

    if (out_flags != nullptr) *out_flags = mapped_flags;
    if (ws->tap_ws_id != 0) {
        if (TapRecorder *tap = active_tap_recorder()) {
            tap->record_ws_frame(
                ws->tap_ws_id,
                /*inbound=*/true,
                mapped_flags,
                accum.empty() ? nullptr : accum.data(),
                accum.size()
            );
        }
    }
    if (accum.empty()) co_return WP_OK;
    co_return ws->allocator.make_owned_bytes(accum.data(), accum.size(), out_payload, err);
#endif
}

}  // namespace wp::core::transport

extern "C" {

wp_status_t wp_ws_connect(
    wp_runtime_t *,
    wp_str_view_t url,
    wp_kv_list_t headers,
    const wp_transport_config_t *cfg,
    wp_cancel_token_t *cancel_token,
    wp_ws_t **out_ws,
    wp_error_t *err
) {
    wp_transport_config_t effective{};
    wp_transport_config_init(&effective);
    if (cfg != nullptr) {
        if (cfg->struct_size != sizeof(wp_transport_config_t)) {
            return wp::core::set_error(
                err, WP_ERR_ABI_MISMATCH, "wp_transport_config_t struct_size mismatch"
            );
        }
        effective = *cfg;
    }
    std::string url_str(url.data ? url.data : "", url.len);
    auto hdrs = wp::core::transport::copy_kv_list(headers);
    std::shared_ptr<wp::core::concurrency::CancelTokenState> cancel =
        cancel_token ? cancel_token->state : nullptr;

    wp::core::transport::ensure_curl_global_init();
    CURLM *ws_multi = curl_multi_init();
    if (ws_multi == nullptr) {
        return wp::core::set_error(err, WP_ERR_OUT_OF_MEMORY, "Failed to create curl multi handle");
    }

    wp_status_t rc = wp::core::async::drive_blocking(
        wp::core::transport::ws_connect_async(
            std::move(url_str), std::move(hdrs), effective, std::move(cancel), out_ws, err
        ),
        ws_multi
    );
    if (rc == WP_OK && out_ws != nullptr && *out_ws != nullptr) {
        (*out_ws)->owned_multi = ws_multi;
    } else {
        curl_multi_cleanup(ws_multi);
    }
    return rc;
}

wp_status_t wp_ws_send(
    wp_ws_t *ws,
    wp_bytes_view_t payload,
    uint32_t flags,
    wp_error_t *err
) {
    std::vector<uint8_t> buf;
    if (payload.len > 0 && payload.data != nullptr) {
        buf.assign(payload.data, payload.data + payload.len);
    }
    return wp::core::async::drive_blocking(
        wp::core::transport::ws_send_async(ws, std::move(buf), flags, nullptr, err),
        ws ? ws->owned_multi : nullptr
    );
}

wp_status_t wp_ws_recv(
    wp_ws_t *ws,
    uint32_t timeout_ms,
    wp_cancel_token_t *cancel_token,
    wp_owned_bytes_t *out_payload,
    uint32_t *out_flags,
    wp_error_t *err
) {
    std::shared_ptr<wp::core::concurrency::CancelTokenState> cancel =
        cancel_token ? cancel_token->state : nullptr;
    return wp::core::async::drive_blocking(
        wp::core::transport::ws_recv_async(
            ws, timeout_ms, std::move(cancel), out_payload, out_flags, err
        ),
        ws ? ws->owned_multi : nullptr
    );
}

wp_status_t wp_ws_close(wp_ws_t *ws, wp_error_t *err) {
    if (ws == nullptr || ws->easy == nullptr) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "Invalid WebSocket handle");
    }
    if (ws->closed) return WP_OK;
    if (ws->use_raw_rfc6455) {
        (void)wp_ws_send(ws, wp_bytes_view_t{nullptr, 0}, WP_WS_CLOSE, nullptr);
    } else {
#if WP_HAS_CURL_WEBSOCKETS
        size_t sent = 0;
        (void)curl_ws_send(ws->easy, "", 0, &sent, 0, CURLWS_CLOSE);
#endif
    }
    ws->closed = true;
    if (ws->tap_ws_id != 0) {
        if (wp::core::transport::TapRecorder *tap = wp::core::transport::active_tap_recorder()) {
            tap->end_ws_session(ws->tap_ws_id);
        }
        ws->tap_ws_id = 0;
    }
    return WP_OK;
}

void wp_ws_destroy(wp_ws_t *ws) {
    if (ws == nullptr) return;
    if (ws->tap_ws_id != 0) {
        if (wp::core::transport::TapRecorder *tap = wp::core::transport::active_tap_recorder()) {
            tap->end_ws_session(ws->tap_ws_id);
        }
        ws->tap_ws_id = 0;
    }
    if (ws->easy != nullptr) {
        if (ws->owned_multi != nullptr) {
            curl_multi_remove_handle(ws->owned_multi, ws->easy);
            curl_easy_cleanup(ws->easy);
        } else if (auto inbox = ws->attached_inbox.lock();
                   inbox && ws->attached_reactor != nullptr) {
            bool reactor_alive = false;
            {
                std::lock_guard<std::mutex> lk(inbox->mu);
                reactor_alive = inbox->alive;
            }
            if (reactor_alive) {
                ws->attached_reactor->release_kept_easy(ws->easy, /*cleanup_easy=*/true);
            } else {
                curl_easy_cleanup(ws->easy);
            }
        } else {
            curl_easy_cleanup(ws->easy);
        }
        ws->easy = nullptr;
    }
    if (ws->owned_multi != nullptr) {
        curl_multi_cleanup(ws->owned_multi);
        ws->owned_multi = nullptr;
    }
    wp::core::Allocator alloc = ws->allocator;
    ws->~wp_ws();
    alloc.deallocate(ws);
}

}  // extern "C"
