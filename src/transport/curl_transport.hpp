#ifndef WEBAIPROVIDER_CORE_TRANSPORT_CURL_TRANSPORT_HPP
#define WEBAIPROVIDER_CORE_TRANSPORT_CURL_TRANSPORT_HPP

#include <atomic>
#include <chrono>
#include <curl/curl.h>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "async/reactor.hpp"
#include "async/task.hpp"
#include "memory.hpp"
#include "transport/network_policy.hpp"
#include "webaiprovider/webaiprovider.h"

namespace wp::core::transport {

void ensure_curl_global_init();
void apply_default_ca_bundle(CURL *easy) noexcept;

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

struct BackpressureController {
    std::atomic<bool> paused{false};
    std::mutex mu;
    std::shared_ptr<async::EasyHandleRef> easy_ref;

    [[nodiscard]] bool should_pause() const noexcept {
        return paused.load(std::memory_order_acquire);
    }

    void attach_easy(std::shared_ptr<async::EasyHandleRef> ref) {
        std::lock_guard<std::mutex> lock(mu);
        easy_ref = std::move(ref);
    }

    void detach_easy() {
        std::lock_guard<std::mutex> lock(mu);
        easy_ref.reset();
    }

    void request_pause() noexcept {
        paused.store(true, std::memory_order_release);
    }

    void request_resume() {
        paused.store(false, std::memory_order_release);
        std::shared_ptr<async::EasyHandleRef> ref;
        {
            std::lock_guard<std::mutex> lock(mu);
            ref = easy_ref;
        }
        if (ref && ref->active.load(std::memory_order_acquire) && ref->reactor != nullptr) {
            auto inbox = ref->reactor->inbox();
            if (inbox) {
                inbox->post([ref]() {
                    if (ref->active.load(std::memory_order_acquire) &&
                        ref->easy != nullptr && ref->reactor != nullptr) {
                        curl_easy_pause(ref->easy, CURLPAUSE_CONT);
                        ref->reactor->kick_after_unpause(ref->easy);
                    }
                });
            }
        }
    }
};

async::Task<wp_status_t> transport_send_async(
    wp_transport_t *transport,
    const wp_http_request_t *req,
    wp_cancel_token_t *cancel_token,
    wp_http_response_t *out_resp,
    wp_timing_snapshot_t *out_timing,
    wp_error_t *err
);

async::Task<wp_status_t> transport_stream_async(
    wp_transport_t *transport,
    const wp_http_request_t *req,
    wp_cancel_token_t *cancel_token,
    wp_http_head_cb on_head,
    wp_http_chunk_cb on_chunk,
    BackpressureController *bp,
    void *userdata,
    wp_timing_snapshot_t *out_timing,
    wp_error_t *err
);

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
