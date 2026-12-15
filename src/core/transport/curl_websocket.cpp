#include "core/transport/curl_websocket.hpp"

#include <chrono>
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

#if WP_HAS_CURL_WEBSOCKETS
namespace {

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

}  // namespace
#endif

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

#if !WP_HAS_CURL_WEBSOCKETS
    (void)url;
    (void)headers;
    (void)cfg;
    (void)cancel_token;
    return wp::core::set_error(
        err, WP_ERR_UNSUPPORTED_OPERATION, "Linked libcurl was built without WebSocket support"
    );
#else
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

    std::string url_str(url_sv);
    curl_easy_setopt(easy, CURLOPT_URL, url_str.c_str());
    curl_easy_setopt(easy, CURLOPT_CONNECT_ONLY, 2L);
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
        };
    } catch (...) {
        curl_easy_cleanup(easy);
        alloc.deallocate(raw);
        return wp::core::set_error(err, WP_ERR_OUT_OF_MEMORY, "Failed to construct wp_ws_t");
    }
    return WP_OK;
#endif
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

#if !WP_HAS_CURL_WEBSOCKETS
    (void)timeout_ms;
    (void)cancel_token;
    return wp::core::set_error(err, WP_ERR_UNSUPPORTED_OPERATION, "WebSocket support unavailable");
#else
    if (ws->closed) {
        return wp::core::set_error(err, WP_ERR_INVALID_STATE, "WebSocket is closed");
    }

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
#if WP_HAS_CURL_WEBSOCKETS
    size_t sent = 0;
    (void)curl_ws_send(ws->easy, "", 0, &sent, 0, CURLWS_CLOSE);
#endif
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
