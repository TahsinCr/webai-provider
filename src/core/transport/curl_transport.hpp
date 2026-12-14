#ifndef WEBAIPROVIDER_CORE_TRANSPORT_CURL_TRANSPORT_HPP
#define WEBAIPROVIDER_CORE_TRANSPORT_CURL_TRANSPORT_HPP

#include <chrono>
#include <curl/curl.h>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

#include "core/memory.hpp"
#include "core/transport/network_policy.hpp"
#include "webaiprovider/webaiprovider.h"

namespace wp::core::transport {

void ensure_curl_global_init();

class CurlShareGuard {
public:
    CurlShareGuard();
    ~CurlShareGuard();

    CurlShareGuard(const CurlShareGuard &) = delete;
    CurlShareGuard &operator=(const CurlShareGuard &) = delete;

    [[nodiscard]] CURLSH *raw() const noexcept { return share_; }

private:
    static void lock_cb(CURL *handle, curl_lock_data data, curl_lock_access access, void *userptr);
    static void unlock_cb(CURL *handle, curl_lock_data data, void *userptr);

    CURLSH *share_ = nullptr;
    std::mutex mutexes_[CURL_LOCK_DATA_LAST + 1];
};

class CurlMultiPool {
public:
    explicit CurlMultiPool(size_t max_idle = 4) : max_idle_(max_idle) {}
    ~CurlMultiPool();

    CurlMultiPool(const CurlMultiPool &) = delete;
    CurlMultiPool &operator=(const CurlMultiPool &) = delete;

    CURLM *acquire();
    void release(CURLM *multi, bool healthy = true) noexcept;
    void close() noexcept;

private:
    size_t max_idle_;
    std::mutex mu_;
    std::vector<CURLM *> idle_;
    bool closed_ = false;
};

}  // namespace wp::core::transport

struct wp_transport {
    wp::core::Allocator allocator;
    wp::core::transport::OriginPolicy origin_policy;
    wp_transport_config_t config{};
    std::string impersonate_profile;
    std::string proxy_url;
    bool has_custom_vtable = false;
    wp_transport_vtable_t custom_vtable{};
    wp::core::transport::CurlShareGuard share;
    wp::core::transport::CurlMultiPool multi_pool{4};

    mutable std::mutex rate_limit_mu;
    std::chrono::steady_clock::time_point rate_limited_until{};
};

#endif  // WEBAIPROVIDER_CORE_TRANSPORT_CURL_TRANSPORT_HPP
