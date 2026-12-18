#ifndef WEBAIPROVIDER_CORE_ASYNC_DNS_RESOLVER_HPP
#define WEBAIPROVIDER_CORE_ASYNC_DNS_RESOLVER_HPP

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "async/reactor.hpp"
#include "async/task.hpp"
#include "concurrency/cancel_token.hpp"
#include "webaiprovider/errors.h"

namespace wp::core::async {

struct DnsResolveResult {
    wp_status_t status = WP_OK;
    std::string error_message;
    std::vector<std::string> ips;
};

// Blocking SSRF-validated DNS resolution sharing the same positive (60s) / negative (5s) cache.
wp_status_t resolve_host_sync(
    std::string_view hostname,
    std::uint16_t port,
    bool use_ipv6,
    bool allow_private_ips,
    std::vector<std::string> &out_ips,
    wp_error_t *err = nullptr
);

// Non-blocking SSRF-validated DNS resolution. Cache hits and IP literals return immediately;
// blocking reactors run inline on caller thread; external/shared reactors offload cold misses.
Task<DnsResolveResult> resolve_host_async(
    Reactor &reactor,
    std::string hostname,
    std::uint16_t port,
    bool use_ipv6,
    bool allow_private_ips,
    std::shared_ptr<concurrency::CancelTokenState> cancel
);

void invalidate_host_dns_cache(std::string_view hostname, std::uint16_t port);

}  // namespace wp::core::async

#endif  // WEBAIPROVIDER_CORE_ASYNC_DNS_RESOLVER_HPP
