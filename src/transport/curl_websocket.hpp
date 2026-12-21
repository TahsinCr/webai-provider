#ifndef WEBAIPROVIDER_CORE_TRANSPORT_CURL_WEBSOCKET_HPP
#define WEBAIPROVIDER_CORE_TRANSPORT_CURL_WEBSOCKET_HPP

#include <curl/curl.h>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "async/reactor.hpp"
#include "async/task.hpp"
#include "concurrency/cancel_token.hpp"
#include "memory.hpp"
#include "webaiprovider/webaiprovider.h"

struct wp_ws {
    wp::core::Allocator allocator;
    CURLM *owned_multi = nullptr;
    wp::core::async::Reactor *attached_reactor = nullptr;
    std::weak_ptr<wp::core::async::ReactorInbox> attached_inbox;
    CURL *easy = nullptr;
    size_t max_frame_bytes = 64u * 1024u * 1024u;
    bool closed = false;
    bool use_raw_rfc6455 = false;
    std::vector<uint8_t> raw_rx_buf;
    uint64_t tap_ws_id = 0;
};

namespace wp::core::transport {

async::Task<wp_status_t> ws_connect_async(
    std::string url,
    std::vector<std::pair<std::string, std::string>> headers,
    wp_transport_config_t cfg,
    std::shared_ptr<concurrency::CancelTokenState> cancel,
    wp_ws_t **out_ws,
    wp_error_t *err
);

async::Task<wp_status_t> ws_send_async(
    wp_ws_t *ws,
    std::vector<uint8_t> payload,
    uint32_t flags,
    std::shared_ptr<concurrency::CancelTokenState> cancel,
    wp_error_t *err
);

async::Task<wp_status_t> ws_recv_async(
    wp_ws_t *ws,
    uint32_t timeout_ms,
    std::shared_ptr<concurrency::CancelTokenState> cancel,
    wp_owned_bytes_t *out_payload,
    uint32_t *out_flags,
    wp_error_t *err
);

}  // namespace wp::core::transport

#endif  // WEBAIPROVIDER_CORE_TRANSPORT_CURL_WEBSOCKET_HPP
