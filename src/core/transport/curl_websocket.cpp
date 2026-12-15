#include "core/transport/curl_websocket.hpp"

#include <openssl/evp.h>
#include <openssl/rand.h>

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#ifdef _WIN32
#  include <winsock2.h>
#else
#  include <poll.h>
#endif

#if defined(__has_include)
#  if __has_include(<curl/websockets.h>)
#    include <curl/websockets.h>
#  endif
#endif

#include "core/concurrency/cancel_token.hpp"
#include "core/error.hpp"
#include "core/transport/curl_transport.hpp"
#include "core/transport/network_policy.hpp"

#ifndef WP_HAS_CURL_WEBSOCKETS
#  define WP_HAS_CURL_WEBSOCKETS 0
#endif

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

int ws_progress_cb(void *clientp, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
    auto *tok = static_cast<const wp_cancel_token_t *>(clientp);
    return (tok != nullptr && wp_cancel_token_is_cancelled(tok) != 0) ? 1 : 0;
}

bool wait_socket_ready(curl_socket_t sock, bool for_write, int timeout_ms) {
#ifdef _WIN32
    WSAPOLLFD pfd{};
    pfd.fd = sock;
    pfd.events = for_write ? POLLOUT : POLLIN;
    return WSAPoll(&pfd, 1, timeout_ms) > 0;
#else
    struct pollfd pfd{};
    pfd.fd = sock;
    pfd.events = for_write ? POLLOUT : POLLIN;
    return poll(&pfd, 1, timeout_ms) > 0;
#endif
}

std::string base64_encode(const uint8_t *data, size_t len) {
    if (len == 0) return {};
    std::string out(((len + 2) / 3) * 4 + 1, '\0');
    int written = EVP_EncodeBlock(reinterpret_cast<unsigned char *>(out.data()), data, static_cast<int>(len));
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

wp_status_t raw_send_all(
    CURL *easy,
    curl_socket_t sock,
    const uint8_t *data,
    size_t len,
    uint32_t timeout_ms,
    wp_cancel_token_t *cancel_token,
    wp_error_t *err
) {
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(timeout_ms > 0 ? timeout_ms : 5000u);
    size_t offset = 0;
    while (offset < len) {
        if (cancel_token != nullptr && wp_cancel_token_is_cancelled(cancel_token) != 0) {
            return wp::core::set_error(err, WP_ERR_CANCELLED, "WebSocket send cancelled");
        }
        size_t sent = 0;
        CURLcode rc = curl_easy_send(easy, data + offset, len - offset, &sent);
        if (rc == CURLE_AGAIN) {
            auto now = std::chrono::steady_clock::now();
            if (now >= deadline) {
                return wp::core::set_error(err, WP_ERR_STREAM, "WebSocket send timed out");
            }
            auto rem_ms = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
            int slice = static_cast<int>(std::min<std::int64_t>(25, std::max<std::int64_t>(1, rem_ms)));
            if (sock != CURL_SOCKET_BAD) {
                wait_socket_ready(sock, true, slice);
            }
            continue;
        }
        if (rc != CURLE_OK) {
            return wp::core::set_error(err, WP_ERR_STREAM, curl_easy_strerror(rc));
        }
        if (sent == 0) {
            return wp::core::set_error(err, WP_ERR_STREAM, "WebSocket socket closed while sending");
        }
        offset += sent;
    }
    return WP_OK;
}

wp_status_t raw_recv_more(
    CURL *easy,
    curl_socket_t sock,
    std::vector<uint8_t> &buf,
    std::chrono::steady_clock::time_point deadline,
    wp_cancel_token_t *cancel_token,
    wp_error_t *err
) {
    uint8_t chunk[8192];
    for (;;) {
        if (cancel_token != nullptr && wp_cancel_token_is_cancelled(cancel_token) != 0) {
            return wp::core::set_error(err, WP_ERR_CANCELLED, "WebSocket receive cancelled");
        }
        size_t nread = 0;
        CURLcode rc = curl_easy_recv(easy, chunk, sizeof(chunk), &nread);
        if (rc == CURLE_AGAIN) {
            auto now = std::chrono::steady_clock::now();
            if (now >= deadline) {
                return wp::core::set_error(err, WP_ERR_STREAM, "WebSocket receive timed out");
            }
            auto rem_ms = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
            int slice = static_cast<int>(std::min<std::int64_t>(25, std::max<std::int64_t>(1, rem_ms)));
            if (sock != CURL_SOCKET_BAD) {
                wait_socket_ready(sock, false, slice);
            }
            continue;
        }
        if (rc != CURLE_OK) {
            return wp::core::set_error(err, WP_ERR_STREAM, curl_easy_strerror(rc));
        }
        if (nread == 0) {
            return wp::core::set_error(err, WP_ERR_STREAM, "WebSocket connection closed by peer");
        }
        buf.insert(buf.end(), chunk, chunk + nread);
        return WP_OK;
    }
}

wp_status_t raw_ws_handshake(
    CURL *easy,
    const wp::core::transport::ParsedUrl &parsed,
    wp_kv_list_t headers,
    uint32_t timeout_ms,
    wp_cancel_token_t *cancel_token,
    std::vector<uint8_t> &out_rx_buf,
    wp_error_t *err
) {
    uint8_t nonce[16] = {};
    if (RAND_bytes(nonce, sizeof(nonce)) != 1) {
        return wp::core::set_error(err, WP_ERR_PROVIDER, "Failed to generate WebSocket nonce");
    }
    const std::string ws_key = base64_encode(nonce, sizeof(nonce));

    std::string expected_src = ws_key + kWsAcceptGuid;
    uint8_t sha1_digest[EVP_MAX_MD_SIZE] = {};
    unsigned int sha1_len = 0;
    if (EVP_Digest(
            expected_src.data(), expected_src.size(), sha1_digest, &sha1_len, EVP_sha1(), nullptr
        ) != 1) {
        return wp::core::set_error(err, WP_ERR_PROVIDER, "Failed to hash WebSocket accept key");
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

    for (size_t i = 0; i < headers.count && headers.items != nullptr; ++i) {
        const wp_kv_t &kv = headers.items[i];
        if (!kv.key.data || kv.key.len == 0) continue;
        std::string_view k(kv.key.data, kv.key.len);
        if (wp::core::transport::iequals_ascii(k, "Host") ||
            wp::core::transport::iequals_ascii(k, "Upgrade") ||
            wp::core::transport::iequals_ascii(k, "Connection") ||
            wp::core::transport::iequals_ascii(k, "Sec-WebSocket-Key") ||
            wp::core::transport::iequals_ascii(k, "Sec-WebSocket-Version")) {
            continue;
        }
        req.append(k);
        req.append(": ");
        if (kv.value.data && kv.value.len > 0) req.append(kv.value.data, kv.value.len);
        req.append("\r\n");
    }
    req.append("\r\n");

    curl_socket_t sock = CURL_SOCKET_BAD;
    curl_easy_getinfo(easy, CURLINFO_ACTIVESOCKET, &sock);

    wp_status_t send_rc = raw_send_all(
        easy,
        sock,
        reinterpret_cast<const uint8_t *>(req.data()),
        req.size(),
        timeout_ms,
        cancel_token,
        err
    );
    if (send_rc != WP_OK) return send_rc;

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
            return wp::core::set_error(err, WP_ERR_STREAM, "WebSocket handshake response too large");
        }
        wp_status_t rrc = raw_recv_more(easy, sock, out_rx_buf, deadline, cancel_token, err);
        if (rrc != WP_OK) return rrc;
    }

    std::string_view hdr_sv(reinterpret_cast<const char *>(out_rx_buf.data()), hdr_end);
    size_t line_end = hdr_sv.find("\r\n");
    std::string_view status_line = (line_end == std::string_view::npos) ? hdr_sv : hdr_sv.substr(0, line_end);
    if (status_line.find(" 101 ") == std::string_view::npos &&
        !status_line.ends_with(" 101")) {
        return wp::core::set_error(err, WP_ERR_STREAM, "WebSocket upgrade rejected by peer");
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
        if (wp::core::transport::iequals_ascii(key, "Sec-WebSocket-Accept")) {
            if (trim_ascii_ws(line.substr(colon + 1)) == expected_accept) {
                accept_ok = true;
            }
        }
    }
    if (!accept_ok) {
        return wp::core::set_error(err, WP_ERR_STREAM, "Invalid Sec-WebSocket-Accept header");
    }

    out_rx_buf.erase(out_rx_buf.begin(), out_rx_buf.begin() + static_cast<std::ptrdiff_t>(hdr_end + 4));
    return WP_OK;
}

wp_status_t raw_ws_send_frame(
    wp_ws_t *ws,
    wp_bytes_view_t payload,
    uint32_t flags,
    wp_error_t *err
) {
    uint8_t opcode = 0x1;
    if (flags & WP_WS_CLOSE) opcode = 0x8;
    else if (flags & WP_WS_PING) opcode = 0x9;
    else if (flags & WP_WS_PONG) opcode = 0xA;
    else if (flags & WP_WS_BINARY) opcode = 0x2;

    uint8_t mask[4] = {};
    if (RAND_bytes(mask, sizeof(mask)) != 1) {
        return wp::core::set_error(err, WP_ERR_PROVIDER, "Failed to generate WebSocket mask");
    }

    const uint64_t plen = static_cast<uint64_t>(payload.len);
    const size_t ext_len = (plen < 126) ? 0u : ((plen <= 0xFFFFu) ? 2u : 8u);
    const size_t hdr_len = 2u + ext_len + 4u;
    std::vector<uint8_t> wire(hdr_len + payload.len);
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
    for (size_t i = 0; i < payload.len; ++i) {
        wire[pos + i] = static_cast<uint8_t>(payload.data[i] ^ mask[i % 4]);
    }

    curl_socket_t sock = CURL_SOCKET_BAD;
    curl_easy_getinfo(ws->easy, CURLINFO_ACTIVESOCKET, &sock);
    return raw_send_all(ws->easy, sock, wire.data(), wire.size(), 5000, nullptr, err);
}

wp_status_t raw_ws_recv_message(
    wp_ws_t *ws,
    uint32_t timeout_ms,
    wp_cancel_token_t *cancel_token,
    wp_owned_bytes_t *out_payload,
    uint32_t *out_flags,
    wp_error_t *err
) {
    curl_socket_t sock = CURL_SOCKET_BAD;
    curl_easy_getinfo(ws->easy, CURLINFO_ACTIVESOCKET, &sock);
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(timeout_ms > 0 ? timeout_ms : 5000u);

    std::vector<uint8_t> accum;
    uint32_t mapped_flags = 0;

    for (;;) {
        while (ws->raw_rx_buf.size() < 2) {
            wp_status_t rrc = raw_recv_more(ws->easy, sock, ws->raw_rx_buf, deadline, cancel_token, err);
            if (rrc != WP_OK) return rrc;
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
                wp_status_t rrc = raw_recv_more(ws->easy, sock, ws->raw_rx_buf, deadline, cancel_token, err);
                if (rrc != WP_OK) return rrc;
            }
            plen = (static_cast<uint64_t>(ws->raw_rx_buf[2]) << 8) |
                   static_cast<uint64_t>(ws->raw_rx_buf[3]);
        } else if (plen == 127) {
            hdr_len += 8;
            while (ws->raw_rx_buf.size() < hdr_len) {
                wp_status_t rrc = raw_recv_more(ws->easy, sock, ws->raw_rx_buf, deadline, cancel_token, err);
                if (rrc != WP_OK) return rrc;
            }
            plen = 0;
            for (size_t i = 0; i < 8; ++i) {
                plen = (plen << 8) | static_cast<uint64_t>(ws->raw_rx_buf[2 + i]);
            }
        }

        if (plen > ws->max_frame_bytes || plen > (ws->max_frame_bytes - accum.size())) {
            return wp::core::set_error(
                err, WP_ERR_PROVIDER, "WebSocket frame exceeds max_response_bytes"
            );
        }

        uint8_t mask_key[4] = {};
        if (masked) {
            while (ws->raw_rx_buf.size() < hdr_len + 4) {
                wp_status_t rrc = raw_recv_more(ws->easy, sock, ws->raw_rx_buf, deadline, cancel_token, err);
                if (rrc != WP_OK) return rrc;
            }
            std::memcpy(mask_key, ws->raw_rx_buf.data() + hdr_len, 4);
            hdr_len += 4;
        }

        const size_t total_frame_bytes = hdr_len + static_cast<size_t>(plen);
        while (ws->raw_rx_buf.size() < total_frame_bytes) {
            wp_status_t rrc = raw_recv_more(ws->easy, sock, ws->raw_rx_buf, deadline, cancel_token, err);
            if (rrc != WP_OK) return rrc;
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
    if (accum.empty()) return WP_OK;
    return ws->allocator.make_owned_bytes(accum.data(), accum.size(), out_payload, err);
}

}  // namespace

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
    if (out_ws == nullptr) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "out_ws must not be null");
    }
    *out_ws = nullptr;

    if (cancel_token != nullptr && wp_cancel_token_is_cancelled(cancel_token) != 0) {
        return wp::core::set_error(err, WP_ERR_CANCELLED, "WebSocket connect cancelled");
    }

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

    std::string_view url_sv(url.data ? url.data : "", url.len);
    auto parsed = wp::core::transport::parse_http_or_ws_url(
        url_sv, /*require_http=*/false, /*require_origin_only=*/false, err
    );
    if (!parsed.has_value()) {
        return WP_ERR_CONFIGURATION;
    }
    if (parsed->scheme != "ws" && parsed->scheme != "wss") {
        return wp::core::set_error(
            err, WP_ERR_CONFIGURATION, "WebSocket URL must use ws:// or wss://"
        );
    }

    std::vector<std::string> ips;
    std::string resolve_entry;
    struct curl_slist *resolve_slist = nullptr;
    const std::string proxy =
        (effective.proxy_url.data && effective.proxy_url.len > 0)
            ? std::string(effective.proxy_url.data, effective.proxy_url.len)
            : std::string();
    const bool use_proxy = wp::core::transport::has_proxy_configured(
        proxy, effective.trust_env_proxy != 0, parsed->host
    );

    if (!use_proxy) {
        wp_status_t dns_rc = wp::core::transport::resolve_and_pin_host(
            parsed->host,
            parsed->port,
            effective.allow_ipv6 != 0,
            effective.allow_private_ips != 0,
            ips,
            err
        );
        if (dns_rc != WP_OK) return dns_rc;
        if (!wp::core::transport::is_ip_literal(parsed->host)) {
            resolve_entry =
                wp::core::transport::format_curl_resolve_entry(parsed->host, parsed->port, ips);
            resolve_slist = curl_slist_append(nullptr, resolve_entry.c_str());
        }
    }

    wp::core::transport::ensure_curl_global_init();
    CURL *easy = curl_easy_init();
    if (easy == nullptr) {
        if (resolve_slist) curl_slist_free_all(resolve_slist);
        return wp::core::set_error(err, WP_ERR_OUT_OF_MEMORY, "Failed to initialize curl WebSocket");
    }

    const bool use_raw = !curl_supports_ws();
    std::string url_str;
    if (use_raw) {
        url_str = (parsed->scheme == "wss" ? "https://" : "http://") + parsed->netloc +
                  (parsed->path_and_query.empty() ? "/" : parsed->path_and_query);
        curl_easy_setopt(easy, CURLOPT_CONNECT_ONLY, 1L);
    } else {
        url_str = std::string(url_sv);
        curl_easy_setopt(easy, CURLOPT_CONNECT_ONLY, 2L);
    }

    curl_easy_setopt(easy, CURLOPT_URL, url_str.c_str());
    curl_easy_setopt(easy, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(easy, CURLOPT_CONNECTTIMEOUT_MS, static_cast<long>(effective.connect_timeout_ms));
    if (!effective.verify_tls) {
        curl_easy_setopt(easy, CURLOPT_SSL_VERIFYPEER, 0L);
        curl_easy_setopt(easy, CURLOPT_SSL_VERIFYHOST, 0L);
    }
    if (!proxy.empty()) {
        curl_easy_setopt(easy, CURLOPT_PROXY, proxy.c_str());
    } else if (!effective.trust_env_proxy) {
        curl_easy_setopt(easy, CURLOPT_NOPROXY, "*");
    }
    if (resolve_slist != nullptr) {
        curl_easy_setopt(easy, CURLOPT_RESOLVE, resolve_slist);
    }
    if (cancel_token != nullptr) {
        curl_easy_setopt(easy, CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(easy, CURLOPT_XFERINFOFUNCTION, &ws_progress_cb);
        curl_easy_setopt(easy, CURLOPT_XFERINFODATA, cancel_token);
    }

    struct curl_slist *hdr_slist = nullptr;
    if (!use_raw) {
        for (size_t i = 0; i < headers.count && headers.items != nullptr; ++i) {
            const wp_kv_t &kv = headers.items[i];
            std::string line;
            if (kv.key.data && kv.key.len > 0) line.append(kv.key.data, kv.key.len);
            line.append(": ");
            if (kv.value.data && kv.value.len > 0) line.append(kv.value.data, kv.value.len);
            hdr_slist = curl_slist_append(hdr_slist, line.c_str());
        }
        if (hdr_slist != nullptr) {
            curl_easy_setopt(easy, CURLOPT_HTTPHEADER, hdr_slist);
        }
    }

    CURLcode rc = curl_easy_perform(easy);
    if (hdr_slist != nullptr) curl_slist_free_all(hdr_slist);
    if (resolve_slist != nullptr) curl_slist_free_all(resolve_slist);

    if (rc != CURLE_OK) {
        curl_easy_cleanup(easy);
        if (rc == CURLE_ABORTED_BY_CALLBACK && cancel_token != nullptr &&
            wp_cancel_token_is_cancelled(cancel_token) != 0) {
            return wp::core::set_error(err, WP_ERR_CANCELLED, "WebSocket handshake cancelled");
        }
        return wp::core::set_error(err, WP_ERR_STREAM, curl_easy_strerror(rc));
    }

    std::vector<uint8_t> initial_rx;
    if (use_raw) {
        const uint32_t hs_timeout =
            effective.connect_timeout_ms > 0 ? effective.connect_timeout_ms : 5000u;
        wp_status_t hs_rc =
            raw_ws_handshake(easy, *parsed, headers, hs_timeout, cancel_token, initial_rx, err);
        if (hs_rc != WP_OK) {
            curl_easy_cleanup(easy);
            return hs_rc;
        }
    }

    wp::core::Allocator alloc = wp::core::Allocator::system();
    void *raw = alloc.allocate(sizeof(wp_ws_t));
    if (raw == nullptr) {
        curl_easy_cleanup(easy);
        return wp::core::set_error(err, WP_ERR_OUT_OF_MEMORY, "Failed to allocate wp_ws_t");
    }
    try {
        *out_ws = new (raw) wp_ws{
            alloc,
            easy,
            effective.max_response_bytes > 0 ? effective.max_response_bytes : (64u * 1024u * 1024u),
            false,
            use_raw,
            std::move(initial_rx),
        };
    } catch (...) {
        curl_easy_cleanup(easy);
        alloc.deallocate(raw);
        return wp::core::set_error(err, WP_ERR_OUT_OF_MEMORY, "Failed to construct wp_ws_t");
    }
    return WP_OK;
}

wp_status_t wp_ws_send(
    wp_ws_t *ws,
    wp_bytes_view_t payload,
    uint32_t flags,
    wp_error_t *err
) {
    if (ws == nullptr || ws->easy == nullptr) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "Invalid WebSocket handle");
    }
    if (ws->closed) {
        return wp::core::set_error(err, WP_ERR_INVALID_STATE, "WebSocket is already closed");
    }
    if (ws->use_raw_rfc6455) {
        return raw_ws_send_frame(ws, payload, flags, err);
    }

#if !WP_HAS_CURL_WEBSOCKETS
    (void)payload;
    (void)flags;
    return wp::core::set_error(err, WP_ERR_UNSUPPORTED_OPERATION, "WebSocket support unavailable");
#else
    unsigned int curl_flags = 0;
    if (flags & WP_WS_TEXT) curl_flags |= CURLWS_TEXT;
    if (flags & WP_WS_BINARY) curl_flags |= CURLWS_BINARY;
    if (flags & WP_WS_CONT) curl_flags |= CURLWS_CONT;
    if (flags & WP_WS_CLOSE) curl_flags |= CURLWS_CLOSE;
    if (flags & WP_WS_PING) curl_flags |= CURLWS_PING;
    if (flags & WP_WS_PONG) curl_flags |= CURLWS_PONG;
    if (curl_flags == 0) curl_flags = CURLWS_TEXT;

    curl_socket_t sock = CURL_SOCKET_BAD;
    curl_easy_getinfo(ws->easy, CURLINFO_ACTIVESOCKET, &sock);

    size_t offset = 0;
    const size_t total = payload.len;
    do {
        size_t sent = 0;
        const uint8_t *ptr = (payload.data != nullptr) ? (payload.data + offset) : nullptr;
        CURLcode rc = curl_ws_send(ws->easy, ptr, total - offset, &sent, 0, curl_flags);
        if (rc == CURLE_AGAIN) {
            if (sock == CURL_SOCKET_BAD || !wait_socket_ready(sock, true, 1000)) {
                return wp::core::set_error(err, WP_ERR_STREAM, "WebSocket send timed out");
            }
            continue;
        }
        if (rc != CURLE_OK) {
            return wp::core::set_error(err, WP_ERR_STREAM, curl_easy_strerror(rc));
        }
        offset += sent;
    } while (offset < total);

    return WP_OK;
#endif
}

wp_status_t wp_ws_recv(
    wp_ws_t *ws,
    uint32_t timeout_ms,
    wp_cancel_token_t *cancel_token,
    wp_owned_bytes_t *out_payload,
    uint32_t *out_flags,
    wp_error_t *err
) {
    if (ws == nullptr || ws->easy == nullptr || out_payload == nullptr) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "ws and out_payload must not be null");
    }
    wp_owned_bytes_free(out_payload);
    if (out_flags != nullptr) *out_flags = 0;

    if (ws->closed) {
        return wp::core::set_error(err, WP_ERR_INVALID_STATE, "WebSocket is closed");
    }
    if (ws->use_raw_rfc6455) {
        return raw_ws_recv_message(ws, timeout_ms, cancel_token, out_payload, out_flags, err);
    }

#if !WP_HAS_CURL_WEBSOCKETS
    (void)timeout_ms;
    (void)cancel_token;
    return wp::core::set_error(err, WP_ERR_UNSUPPORTED_OPERATION, "WebSocket support unavailable");
#else
    curl_socket_t sock = CURL_SOCKET_BAD;
    curl_easy_getinfo(ws->easy, CURLINFO_ACTIVESOCKET, &sock);

    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(timeout_ms > 0 ? timeout_ms : 5000u);

    std::vector<uint8_t> accum;
    uint32_t mapped_flags = 0;
    uint8_t chunk[8192];

    for (;;) {
        if (cancel_token != nullptr && wp_cancel_token_is_cancelled(cancel_token) != 0) {
            return wp::core::set_error(err, WP_ERR_CANCELLED, "WebSocket receive cancelled");
        }

        size_t nread = 0;
        const struct curl_ws_frame *meta = nullptr;
        CURLcode rc = curl_ws_recv(ws->easy, chunk, sizeof(chunk), &nread, &meta);
        if (rc == CURLE_AGAIN) {
            auto now = std::chrono::steady_clock::now();
            if (now >= deadline) {
                return wp::core::set_error(err, WP_ERR_STREAM, "WebSocket receive timed out");
            }
            auto rem_ms = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
            int slice = static_cast<int>(std::min<std::int64_t>(25, std::max<std::int64_t>(1, rem_ms)));
            if (sock != CURL_SOCKET_BAD) {
                wait_socket_ready(sock, false, slice);
            }
            continue;
        }
        if (rc == CURLE_GOT_NOTHING) {
            ws->closed = true;
            return wp::core::set_error(err, WP_ERR_STREAM, "WebSocket connection closed by peer");
        }
        if (rc != CURLE_OK) {
            return wp::core::set_error(err, WP_ERR_STREAM, curl_easy_strerror(rc));
        }

        if (nread > 0) {
            if (accum.size() + nread > ws->max_frame_bytes) {
                return wp::core::set_error(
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
    if (accum.empty()) return WP_OK;
    return ws->allocator.make_owned_bytes(accum.data(), accum.size(), out_payload, err);
#endif
}

wp_status_t wp_ws_close(wp_ws_t *ws, wp_error_t *err) {
    if (ws == nullptr || ws->easy == nullptr) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "Invalid WebSocket handle");
    }
    if (ws->closed) return WP_OK;
    if (ws->use_raw_rfc6455) {
        (void)raw_ws_send_frame(ws, wp_bytes_view_t{nullptr, 0}, WP_WS_CLOSE, nullptr);
    } else {
#if WP_HAS_CURL_WEBSOCKETS
        size_t sent = 0;
        (void)curl_ws_send(ws->easy, "", 0, &sent, 0, CURLWS_CLOSE);
#endif
    }
    ws->closed = true;
    return WP_OK;
}

void wp_ws_destroy(wp_ws_t *ws) {
    if (ws == nullptr) return;
    if (ws->easy != nullptr) {
        curl_easy_cleanup(ws->easy);
        ws->easy = nullptr;
    }
    wp::core::Allocator alloc = ws->allocator;
    ws->~wp_ws();
    alloc.deallocate(ws);
}

}  // extern "C"
