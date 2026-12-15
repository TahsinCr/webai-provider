#ifndef WEBAIPROVIDER_CORE_TRANSPORT_CURL_WEBSOCKET_HPP
#define WEBAIPROVIDER_CORE_TRANSPORT_CURL_WEBSOCKET_HPP

#include <curl/curl.h>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "core/memory.hpp"
#include "webaiprovider/webaiprovider.h"

struct wp_ws {
    wp::core::Allocator allocator;
    CURL *easy = nullptr;
    size_t max_frame_bytes = 64u * 1024u * 1024u;
    bool closed = false;
    bool use_raw_rfc6455 = false;
    std::vector<uint8_t> raw_rx_buf;
};

#endif  // WEBAIPROVIDER_CORE_TRANSPORT_CURL_WEBSOCKET_HPP
