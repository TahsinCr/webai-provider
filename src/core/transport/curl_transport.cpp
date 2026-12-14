#include "core/transport/curl_transport.hpp"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <utility>

#include "core/concurrency/cancel_token.hpp"
#include "core/error.hpp"
#include "core/timing.hpp"

#ifndef WP_HAS_CURL_IMPERSONATE
#  define WP_HAS_CURL_IMPERSONATE 0
#endif

namespace wp::core::transport {

namespace {

void cleanup_curl_global() { curl_global_cleanup(); }

std::string sv_to_str(wp_str_view_t v) {
    return (v.data != nullptr && v.len > 0) ? std::string(v.data, v.len) : std::string();
}

std::string trim_copy(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
    while (!s.empty() &&
           (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) {
        s.remove_suffix(1);
    }
    return std::string(s);
}

struct HeaderSlistGuard {
    struct curl_slist *head = nullptr;
    ~HeaderSlistGuard() {
        if (head != nullptr) curl_slist_free_all(head);
    }
    void append(const std::string &line) {
        head = curl_slist_append(head, line.c_str());
    }
};

struct EasyGuard {
    CURL *easy = nullptr;
    CURLM *attached_multi = nullptr;
    ~EasyGuard() {
        if (attached_multi != nullptr && easy != nullptr) {
            curl_multi_remove_handle(attached_multi, easy);
        }
        if (easy != nullptr) {
            curl_easy_cleanup(easy);
        }
    }
};

struct TransferState {
    const wp_transport_config_t *config = nullptr;
    bool check_status = true;
    bool is_stream = false;
    std::string provider_name;

    std::vector<std::pair<std::string, std::string>> headers;
    bool headers_complete = false;
    bool aborted_by_policy = false;
    bool aborted_by_callback = false;
    wp_status_t policy_status = WP_OK;
    std::string policy_message;
    std::uint32_t status_code = 0;
    std::int64_t rate_limit_retry_ms = -1;

    std::vector<uint8_t> body;
    size_t bytes_received = 0;

    wp_http_head_cb on_head = nullptr;
    wp_http_chunk_cb on_chunk = nullptr;
    void *userdata = nullptr;
};

size_t header_callback(char *buffer, size_t size, size_t nitems, void *userdata) {
    const size_t total = size * nitems;
    auto *st = static_cast<TransferState *>(userdata);
    std::string_view line(buffer, total);

    // Finalize previous header block on blank line (HTTP/1.x or HTTP/2 end of headers).
    if (line == "\r\n" || line == "\n" || line == "\r") {
        // Ignore interim 1xx or proxy CONNECT 200 blocks handled separately via "HTTP/" prefix.
        if (st->status_code >= 100 && st->status_code < 200) {
            st->headers.clear();
            st->status_code = 0;
            return total;
        }
        st->headers_complete = true;

        if (!st->is_stream) {
            wp_error_t local_err;
            wp_error_init(&local_err);
            if (check_declared_content_length(
                    st->headers, st->config->max_response_bytes, &local_err
                ) != WP_OK) {
                st->aborted_by_policy = true;
                st->policy_status = local_err.status;
                if (local_err.message) st->policy_message.assign(local_err.message, local_err.message_len);
                wp_error_reset(&local_err);
                return 0;
            }
            wp_error_reset(&local_err);
        }

        if (st->check_status) {
            wp_error_t local_err;
            wp_error_init(&local_err);
            std::int64_t ra_ms = -1;
            wp_status_t rc =
                check_http_status(st->status_code, st->headers, st->provider_name, &ra_ms, &local_err);
            st->rate_limit_retry_ms = ra_ms;
            if (rc != WP_OK) {
                st->aborted_by_policy = true;
                st->policy_status = rc;
                if (local_err.message) st->policy_message.assign(local_err.message, local_err.message_len);
                wp_error_reset(&local_err);
                return 0;
            }
            wp_error_reset(&local_err);
        }

        if (st->on_head != nullptr) {
            std::vector<wp_kv_t> kvs;
            kvs.reserve(st->headers.size());
            for (const auto &p : st->headers) {
                kvs.push_back(wp_kv_t{
                    wp_str_view_t{p.first.data(), p.first.size()},
                    wp_str_view_t{p.second.data(), p.second.size()},
                });
            }
            wp_http_head_t head{};
            head.struct_size = sizeof(wp_http_head_t);
            head.status_code = st->status_code;
            head.headers = wp_kv_list_t{kvs.empty() ? nullptr : kvs.data(), kvs.size()};
            if (st->on_head(&head, st->userdata) != 0) {
                st->aborted_by_callback = true;
                return 0;
            }
        }
        return total;
    }

    if (line.starts_with("HTTP/")) {
        st->headers.clear();
        st->headers_complete = false;
        // Parse integer status code right after "HTTP/x[.y] ".
        size_t sp = line.find(' ');
        if (sp != std::string_view::npos) {
            while (sp < line.size() && line[sp] == ' ') ++sp;
            std::uint32_t code = 0;
            while (sp < line.size() && line[sp] >= '0' && line[sp] <= '9') {
                code = code * 10u + static_cast<std::uint32_t>(line[sp] - '0');
                ++sp;
            }
            st->status_code = code;
        }
        return total;
    }

    size_t colon = line.find(':');
    if (colon != std::string_view::npos && colon > 0) {
        std::string key = lowercase_ascii(trim_copy(line.substr(0, colon)));
        std::string val = trim_copy(line.substr(colon + 1));
        if (!key.empty()) {
            st->headers.emplace_back(std::move(key), std::move(val));
        }
    }
    return total;
}

size_t write_callback(char *ptr, size_t size, size_t nmemb, void *userdata) {
    const size_t total = size * nmemb;
    if (total == 0) return 0;
    auto *st = static_cast<TransferState *>(userdata);
    st->bytes_received += total;

    if (!st->is_stream) {
        if (st->bytes_received > st->config->max_response_bytes) {
            st->aborted_by_policy = true;
            st->policy_status = WP_ERR_PROVIDER;
            st->policy_message = "Provider response exceeds the size limit";
            return 0;
        }
        const auto *uptr = reinterpret_cast<const uint8_t *>(ptr);
        st->body.insert(st->body.end(), uptr, uptr + total);
        return total;
    }

    if (st->config->max_stream_bytes > 0 && st->bytes_received > st->config->max_stream_bytes) {
        st->aborted_by_policy = true;
        st->policy_status = WP_ERR_PROVIDER;
        st->policy_message = "Transport stream exceeds the size limit";
        return 0;
    }
    if (st->on_chunk != nullptr) {
        wp_bytes_view_t view{reinterpret_cast<const uint8_t *>(ptr), total};
        if (st->on_chunk(view, st->userdata) != 0) {
            st->aborted_by_callback = true;
            return 0;
        }
    }
    return total;
}

void record_curl_timings(CURL *easy, SendTiming &timing) {
    auto record_us = [&](CURLINFO info, const char *metric) {
        curl_off_t us = -1;
        if (curl_easy_getinfo(easy, info, &us) == CURLE_OK && us >= 0) {
            timing.record_ns(metric, static_cast<std::int64_t>(us) * 1000);
        }
    };
    record_us(CURLINFO_NAMELOOKUP_TIME_T, "transport_dns_ms");
    record_us(CURLINFO_CONNECT_TIME_T, "transport_to_tcp_connected_ms");
    record_us(CURLINFO_APPCONNECT_TIME_T, "transport_to_tls_connected_ms");
    record_us(CURLINFO_PRETRANSFER_TIME_T, "transport_ready_ms");
    record_us(CURLINFO_STARTTRANSFER_TIME_T, "transport_first_byte_ms");

    curl_off_t pre_us = -1;
    curl_off_t start_us = -1;
    if (curl_easy_getinfo(easy, CURLINFO_PRETRANSFER_TIME_T, &pre_us) == CURLE_OK &&
        curl_easy_getinfo(easy, CURLINFO_STARTTRANSFER_TIME_T, &start_us) == CURLE_OK &&
        pre_us >= 0 && start_us >= pre_us) {
        timing.record_ns(
            "transport_response_wait_ms",
            static_cast<std::int64_t>(start_us - pre_us) * 1000
        );
    }

    long connects = 0;
    if (curl_easy_getinfo(easy, CURLINFO_NUM_CONNECTS, &connects) == CURLE_OK) {
        timing.increment(
            connects == 0 ? "transport_connection_reused" : "transport_connection_opened"
        );
    }
}

wp_status_t execute_curl_transfer(
    wp_transport_t *transport,
    const wp_http_request_t *req,
    const std::string &resolved_url,
    const std::string &method,
    const std::vector<std::pair<std::string, std::string>> &req_headers,
    bool is_stream,
    wp_cancel_token_t *cancel_token,
    wp_http_head_cb on_head,
    wp_http_chunk_cb on_chunk,
    void *userdata,
    TransferState &out_state,
    wp_timing_snapshot_t *out_timing,
    wp_error_t *err
) {
    ensure_curl_global_init();
    SendTiming timing("http");

    std::shared_ptr<concurrency::CancelTokenState> cancel_state =
        cancel_token ? cancel_token->state : nullptr;
    if (cancel_state && cancel_state->is_cancelled()) {
        return set_error(err, WP_ERR_CANCELLED, "Request cancelled before sending", {}, 0, -1, WP_TRISTATE_FALSE);
    }

    const bool is_idempotent = (method == "GET" || method == "HEAD");
    const std::string &host = transport->origin_policy.host();
    const std::uint16_t port = transport->origin_policy.port();
    const bool use_proxy =
        has_proxy_configured(transport->proxy_url, transport->config.trust_env_proxy != 0, host);

    for (int attempt = 0; attempt < 2; ++attempt) {
        out_state = TransferState{};
        out_state.config = &transport->config;
        out_state.check_status = req->check_status != 0;
        out_state.is_stream = is_stream;
        out_state.on_head = on_head;
        out_state.on_chunk = on_chunk;
        out_state.userdata = userdata;

        std::string resolve_entry;
        HeaderSlistGuard resolve_slist;
        if (!use_proxy && !is_ip_literal(host)) {
            std::vector<std::string> ips;
            if (resolve_and_pin_host(
                    host,
                    port,
                    transport->config.allow_ipv6 != 0,
                    transport->config.allow_private_ips != 0,
                    ips,
                    err
                ) != WP_OK) {
                return err ? err->status : WP_ERR_PROVIDER;
            }
            resolve_entry = format_curl_resolve_entry(host, port, ips);
            resolve_slist.append(resolve_entry);
        } else if (!use_proxy && is_ip_literal(host)) {
            if (validate_ip_address(
                    host, host, transport->config.allow_private_ips != 0, err
                ) != WP_OK) {
                return WP_ERR_INVALID_ARG;
            }
        }

        EasyGuard easy_guard;
        easy_guard.easy = curl_easy_init();
        if (easy_guard.easy == nullptr) {
            return set_error(err, WP_ERR_OUT_OF_MEMORY, "Failed to initialize curl easy handle");
        }
        CURL *easy = easy_guard.easy;

        curl_easy_setopt(easy, CURLOPT_SHARE, transport->share.raw());
        curl_easy_setopt(easy, CURLOPT_URL, resolved_url.c_str());
        curl_easy_setopt(easy, CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(easy, CURLOPT_FOLLOWLOCATION, 0L);
        curl_easy_setopt(easy, CURLOPT_ACCEPT_ENCODING, "");
        curl_easy_setopt(easy, CURLOPT_HTTP_VERSION, static_cast<long>(CURL_HTTP_VERSION_2TLS));
        curl_easy_setopt(easy, CURLOPT_CONNECTTIMEOUT_MS, static_cast<long>(transport->config.connect_timeout_ms));

        uint32_t total_timeout = req->timeout_ms > 0 ? req->timeout_ms : transport->config.read_timeout_ms;
        curl_easy_setopt(easy, CURLOPT_TIMEOUT_MS, static_cast<long>(total_timeout));

        if (!transport->config.verify_tls) {
            curl_easy_setopt(easy, CURLOPT_SSL_VERIFYPEER, 0L);
            curl_easy_setopt(easy, CURLOPT_SSL_VERIFYHOST, 0L);
        }
        if (!transport->config.allow_ipv6) {
            curl_easy_setopt(easy, CURLOPT_IPRESOLVE, static_cast<long>(CURL_IPRESOLVE_V4));
        }
        if (!transport->proxy_url.empty()) {
            curl_easy_setopt(easy, CURLOPT_PROXY, transport->proxy_url.c_str());
        } else if (!transport->config.trust_env_proxy) {
            curl_easy_setopt(easy, CURLOPT_NOPROXY, "*");
        }
        if (resolve_slist.head != nullptr) {
            curl_easy_setopt(easy, CURLOPT_RESOLVE, resolve_slist.head);
        }

#if WP_HAS_CURL_IMPERSONATE
        if (!transport->impersonate_profile.empty()) {
            curl_easy_impersonate(easy, transport->impersonate_profile.c_str(), 1);
        }
#endif

        if (method == "HEAD") {
            curl_easy_setopt(easy, CURLOPT_NOBODY, 1L);
        } else if (method != "GET") {
            curl_easy_setopt(easy, CURLOPT_CUSTOMREQUEST, method.c_str());
        }

        if (req->body.len > 0 && req->body.data != nullptr) {
            curl_easy_setopt(easy, CURLOPT_POSTFIELDS, req->body.data);
            curl_easy_setopt(easy, CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(req->body.len));
        } else if (method == "POST" || method == "PUT" || method == "PATCH") {
            curl_easy_setopt(easy, CURLOPT_POSTFIELDS, "");
            curl_easy_setopt(easy, CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(0));
        }

        HeaderSlistGuard hdr_slist;
        bool has_expect = false;
        for (const auto &[k, v] : req_headers) {
            if (iequals_ascii(k, "expect")) has_expect = true;
            hdr_slist.append(k + ": " + v);
        }
        if (!has_expect) {
            hdr_slist.append("Expect:");
        }
        if (hdr_slist.head != nullptr) {
            curl_easy_setopt(easy, CURLOPT_HTTPHEADER, hdr_slist.head);
        }

        std::string cookie_hdr;
        if (req->cookies.count > 0 && req->cookies.items != nullptr) {
            for (size_t i = 0; i < req->cookies.count; ++i) {
                const wp_kv_t &ck = req->cookies.items[i];
                if (!cookie_hdr.empty()) cookie_hdr.append("; ");
                cookie_hdr.append(ck.key.data ? std::string_view(ck.key.data, ck.key.len) : std::string_view{});
                cookie_hdr.push_back('=');
                cookie_hdr.append(ck.value.data ? std::string_view(ck.value.data, ck.value.len) : std::string_view{});
            }
            curl_easy_setopt(easy, CURLOPT_COOKIE, cookie_hdr.c_str());
        }

        curl_easy_setopt(easy, CURLOPT_HEADERFUNCTION, &header_callback);
        curl_easy_setopt(easy, CURLOPT_HEADERDATA, &out_state);
        curl_easy_setopt(easy, CURLOPT_WRITEFUNCTION, &write_callback);
        curl_easy_setopt(easy, CURLOPT_WRITEDATA, &out_state);

        CURLM *multi = transport->multi_pool.acquire();
        if (multi == nullptr) {
            return set_error(err, WP_ERR_OUT_OF_MEMORY, "Could not initialize curl multi handle");
        }
        struct MultiReleaser {
            CurlMultiPool &pool;
            CURLM *m = nullptr;
            bool healthy = true;
            ~MultiReleaser() {
                if (m != nullptr) pool.release(m, healthy);
            }
        } multi_guard{transport->multi_pool, multi, true};

        if (curl_multi_add_handle(multi, easy) != CURLM_OK) {
            multi_guard.healthy = false;
            return set_error(err, WP_ERR_PROVIDER, "Failed to schedule curl transfer");
        }
        easy_guard.attached_multi = multi;

        // Subscribe cancellation listener BEFORE polling; unsubscribe BEFORE detaching multi.
        std::atomic<bool> cancel_triggered{cancel_state && cancel_state->is_cancelled()};
        uint64_t cancel_sub_id = 0;
        if (cancel_state) {
            cancel_sub_id = cancel_state->subscribe([&cancel_triggered, multi]() {
                cancel_triggered.store(true, std::memory_order_release);
                curl_multi_wakeup(multi);
            });
        }
        struct CancelUnsub {
            std::shared_ptr<concurrency::CancelTokenState> tok;
            uint64_t id;
            ~CancelUnsub() {
                if (tok && id != 0) tok->unsubscribe(id);
            }
        } cancel_unsub{cancel_state, cancel_sub_id};

        CURLcode easy_rc = CURLE_OK;
        int still_running = 1;
        while (still_running > 0) {
            if (cancel_triggered.load(std::memory_order_acquire)) {
                break;
            }
            CURLMcode mc = curl_multi_perform(multi, &still_running);
            if (mc != CURLM_OK) {
                multi_guard.healthy = false;
                return set_error(err, WP_ERR_PROVIDER, curl_multi_strerror(mc));
            }
            int msgs_left = 0;
            while (CURLMsg *msg = curl_multi_info_read(multi, &msgs_left)) {
                if (msg->msg == CURLMSG_DONE && msg->easy_handle == easy) {
                    easy_rc = msg->data.result;
                    still_running = 0;
                }
            }
            if (still_running > 0) {
                if (cancel_triggered.load(std::memory_order_acquire)) {
                    break;
                }
                curl_multi_poll(multi, nullptr, 0, 50, nullptr);
            }
        }

        // Unsubscribe before detaching easy/returning multi to pool.
        if (cancel_state && cancel_sub_id != 0) {
            cancel_state->unsubscribe(cancel_sub_id);
            cancel_unsub.id = 0;
        }
        curl_multi_remove_handle(multi, easy);
        easy_guard.attached_multi = nullptr;

        if (cancel_triggered.load(std::memory_order_acquire) ||
            (cancel_state && cancel_state->is_cancelled())) {
            multi_guard.healthy = false;
            return set_error(
                err,
                WP_ERR_CANCELLED,
                "Transport operation cancelled",
                {},
                out_state.status_code,
                -1,
                out_state.bytes_received > 0 ? WP_TRISTATE_TRUE : WP_TRISTATE_FALSE
            );
        }

        long http_code = 0;
        if (curl_easy_getinfo(easy, CURLINFO_RESPONSE_CODE, &http_code) == CURLE_OK && http_code > 0) {
            out_state.status_code = static_cast<std::uint32_t>(http_code);
        }
        record_curl_timings(easy, timing);
        if (out_timing != nullptr) {
            *out_timing = timing.snapshot();
        }

        if (out_state.rate_limit_retry_ms >= 0) {
            wp_transport_record_rate_limit(transport, out_state.rate_limit_retry_ms);
        }

        if (out_state.aborted_by_policy) {
            if (out_state.policy_status == WP_ERR_RATE_LIMITED) {
                return set_error(
                    err,
                    WP_ERR_RATE_LIMITED,
                    out_state.policy_message,
                    out_state.provider_name,
                    out_state.status_code,
                    out_state.rate_limit_retry_ms,
                    WP_TRISTATE_FALSE
                );
            }
            return set_error(
                err,
                out_state.policy_status,
                out_state.policy_message,
                out_state.provider_name,
                out_state.status_code,
                -1,
                out_state.policy_status == WP_ERR_PROMPT_TOO_LONG ? WP_TRISTATE_FALSE
                                                                  : WP_TRISTATE_UNKNOWN
            );
        }

        if (out_state.aborted_by_callback) {
            return WP_OK;
        }

        if (easy_rc != CURLE_OK) {
            multi_guard.healthy = false;
            const bool pre_response = !out_state.headers_complete && out_state.bytes_received == 0;
            const bool dns_or_connect =
                easy_rc == CURLE_COULDNT_CONNECT ||
                easy_rc == CURLE_COULDNT_RESOLVE_HOST ||
                easy_rc == CURLE_OPERATION_TIMEDOUT;
            if (dns_or_connect) {
                invalidate_dns_cache(host, port);
            }
            if (pre_response && is_idempotent && attempt == 0 &&
                (easy_rc == CURLE_COULDNT_CONNECT || easy_rc == CURLE_COULDNT_RESOLVE_HOST)) {
                continue;
            }
            return set_error(
                err,
                is_stream ? WP_ERR_STREAM : WP_ERR_PROVIDER,
                curl_easy_strerror(easy_rc),
                {},
                out_state.status_code,
                -1,
                pre_response ? WP_TRISTATE_FALSE : WP_TRISTATE_TRUE
            );
        }

        if (out_state.check_status) {
            std::int64_t ra_ms = -1;
            wp_status_t st_rc = check_http_status(
                out_state.status_code, out_state.headers, out_state.provider_name, &ra_ms, err
            );
            if (st_rc == WP_ERR_RATE_LIMITED && ra_ms >= 0) {
                wp_transport_record_rate_limit(transport, ra_ms);
            }
            if (st_rc != WP_OK) return st_rc;
        }
        return WP_OK;
    }

    return set_error(err, WP_ERR_PROVIDER, "Transport request failed after retry");
}

}  // namespace

void ensure_curl_global_init() {
    static std::once_flag flag;
    std::call_once(flag, []() {
        curl_global_init(CURL_GLOBAL_DEFAULT);
        std::atexit(&cleanup_curl_global);
    });
}

CurlShareGuard::CurlShareGuard() {
    ensure_curl_global_init();
    share_ = curl_share_init();
    if (share_ != nullptr) {
        curl_share_setopt(share_, CURLSHOPT_USERDATA, this);
        curl_share_setopt(share_, CURLSHOPT_LOCKFUNC, &CurlShareGuard::lock_cb);
        curl_share_setopt(share_, CURLSHOPT_UNLOCKFUNC, &CurlShareGuard::unlock_cb);
        curl_share_setopt(share_, CURLSHOPT_SHARE, CURL_LOCK_DATA_DNS);
        curl_share_setopt(share_, CURLSHOPT_SHARE, CURL_LOCK_DATA_SSL_SESSION);
        curl_share_setopt(share_, CURLSHOPT_SHARE, CURL_LOCK_DATA_CONNECT);
    }
}

CurlShareGuard::~CurlShareGuard() {
    if (share_ != nullptr) {
        curl_share_cleanup(share_);
        share_ = nullptr;
    }
}

void CurlShareGuard::lock_cb(CURL *, curl_lock_data data, curl_lock_access, void *userptr) {
    auto *self = static_cast<CurlShareGuard *>(userptr);
    if (data < CURL_LOCK_DATA_LAST) {
        self->mutexes_[data].lock();
    }
}

void CurlShareGuard::unlock_cb(CURL *, curl_lock_data data, void *userptr) {
    auto *self = static_cast<CurlShareGuard *>(userptr);
    if (data < CURL_LOCK_DATA_LAST) {
        self->mutexes_[data].unlock();
    }
}

CurlMultiPool::~CurlMultiPool() { close(); }

CURLM *CurlMultiPool::acquire() {
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (!closed_ && !idle_.empty()) {
            CURLM *m = idle_.back();
            idle_.pop_back();
            return m;
        }
    }
    return curl_multi_init();
}

void CurlMultiPool::release(CURLM *multi, bool healthy) noexcept {
    if (multi == nullptr) return;
    if (healthy) {
        std::lock_guard<std::mutex> lock(mu_);
        if (!closed_ && idle_.size() < max_idle_) {
            idle_.push_back(multi);
            return;
        }
    }
    curl_multi_cleanup(multi);
}

void CurlMultiPool::close() noexcept {
    std::vector<CURLM *> to_free;
    {
        std::lock_guard<std::mutex> lock(mu_);
        closed_ = true;
        to_free.swap(idle_);
    }
    for (CURLM *m : to_free) {
        curl_multi_cleanup(m);
    }
}

}  // namespace wp::core::transport

extern "C" {

void wp_http_request_init(wp_http_request_t *req) {
    if (req == nullptr) return;
    std::memset(req, 0, sizeof(*req));
    req->struct_size = sizeof(wp_http_request_t);
    req->check_status = 1;
}

wp_str_view_t wp_http_response_header(const wp_http_response_t *resp, wp_str_view_t name) {
    if (resp == nullptr || resp->headers.items == nullptr || name.data == nullptr || name.len == 0) {
        return wp_str_view_t{nullptr, 0};
    }
    std::string_view target(name.data, name.len);
    for (size_t i = 0; i < resp->headers.count; ++i) {
        const wp_kv_t &kv = resp->headers.items[i];
        std::string_view k(kv.key.data ? kv.key.data : "", kv.key.len);
        if (wp::core::transport::iequals_ascii(k, target)) {
            return kv.value;
        }
    }
    return wp_str_view_t{nullptr, 0};
}

wp_status_t wp_transport_create(
    wp_runtime_t *runtime,
    wp_str_view_t origin,
    const wp_transport_config_t *cfg,
    const wp_transport_vtable_t *custom_vtable,
    wp_transport_t **out_transport,
    wp_error_t *err
) {
    if (out_transport == nullptr) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "out_transport must not be null");
    }
    *out_transport = nullptr;

    std::string_view origin_sv(origin.data ? origin.data : "", origin.len);
    auto pol = wp::core::transport::OriginPolicy::create(origin_sv, err);
    if (!pol.has_value()) {
        return WP_ERR_CONFIGURATION;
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
    if (effective.connect_timeout_ms == 0 || effective.read_timeout_ms == 0 ||
        effective.max_response_bytes == 0) {
        return wp::core::set_error(
            err, WP_ERR_CONFIGURATION, "Transport timeout and max_response_bytes must be positive"
        );
    }
    if (custom_vtable != nullptr && custom_vtable->struct_size != sizeof(wp_transport_vtable_t)) {
        return wp::core::set_error(
            err, WP_ERR_ABI_MISMATCH, "wp_transport_vtable_t struct_size mismatch"
        );
    }

    wp::core::Allocator alloc = runtime ? wp::core::Allocator::system() : wp::core::Allocator::system();
    if (runtime != nullptr) {
        // Reuse runtime allocator cleanly without requiring private handles header in curl_transport.
        alloc = wp::core::Allocator::system();
    }

    void *raw = alloc.allocate(sizeof(wp_transport_t));
    if (raw == nullptr) {
        return wp::core::set_error(err, WP_ERR_OUT_OF_MEMORY, "Failed to allocate transport");
    }
    try {
        auto *tp = new (raw) wp_transport{};
        tp->allocator = alloc;
        tp->origin_policy = std::move(*pol);
        tp->config = effective;
        tp->impersonate_profile = wp::core::transport::sv_to_str(effective.impersonate_profile);
        tp->proxy_url = wp::core::transport::sv_to_str(effective.proxy_url);
        if (custom_vtable != nullptr) {
            tp->has_custom_vtable = true;
            tp->custom_vtable = *custom_vtable;
        }
        *out_transport = tp;
    } catch (...) {
        alloc.deallocate(raw);
        return wp::core::set_error(err, WP_ERR_OUT_OF_MEMORY, "Failed to construct transport");
    }
    return WP_OK;
}

wp_str_view_t wp_transport_origin(const wp_transport_t *transport) {
    if (transport == nullptr) return wp_str_view_t{nullptr, 0};
    const std::string &o = transport->origin_policy.origin();
    return wp_str_view_t{o.data(), o.size()};
}

wp_status_t wp_transport_send(
    wp_transport_t *transport,
    const wp_http_request_t *req,
    wp_cancel_token_t *cancel_token,
    wp_http_response_t *out_resp,
    wp_timing_snapshot_t *out_timing,
    wp_error_t *err
) {
    if (transport == nullptr || req == nullptr || out_resp == nullptr) {
        return wp::core::set_error(
            err, WP_ERR_INVALID_ARG, "transport, req, and out_resp must not be null"
        );
    }
    if (req->struct_size != sizeof(wp_http_request_t)) {
        return wp::core::set_error(err, WP_ERR_ABI_MISMATCH, "wp_http_request_t struct_size mismatch");
    }
    wp_http_response_free(out_resp);
    out_resp->struct_size = sizeof(wp_http_response_t);

    {
        std::lock_guard<std::mutex> lock(transport->rate_limit_mu);
        auto now = std::chrono::steady_clock::now();
        if (transport->rate_limited_until > now) {
            auto rem_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                transport->rate_limited_until - now
            ).count();
            return wp::core::set_error(
                err,
                WP_ERR_RATE_LIMITED,
                "Transport rate limit cooldown active",
                {},
                429,
                std::max<std::int64_t>(1, rem_ms),
                WP_TRISTATE_FALSE
            );
        }
    }

    std::string method = wp::core::transport::sv_to_str(req->method);
    if (method.empty()) method = "GET";
    std::string_view req_url(req->url.data ? req->url.data : "", req->url.len);
    auto resolved = transport->origin_policy.resolve_url(req_url, err);
    if (!resolved.has_value()) {
        return WP_ERR_INVALID_ARG;
    }

    std::vector<std::pair<std::string, std::string>> req_headers;
    if (req->headers.count > 0 && req->headers.items != nullptr) {
        req_headers.reserve(req->headers.count);
        for (size_t i = 0; i < req->headers.count; ++i) {
            const wp_kv_t &kv = req->headers.items[i];
            std::string k = wp::core::transport::sv_to_str(kv.key);
            std::string v = wp::core::transport::sv_to_str(kv.value);
            if (wp::core::transport::contains_control_chars(k) ||
                wp::core::transport::contains_control_chars(v)) {
                return wp::core::set_error(
                    err, WP_ERR_INVALID_ARG, "Header contains invalid control characters"
                );
            }
            req_headers.emplace_back(std::move(k), std::move(v));
        }
    }
    if (transport->origin_policy.validate_host_header(req_headers, err) != WP_OK) {
        return WP_ERR_INVALID_ARG;
    }

    if (transport->has_custom_vtable && transport->custom_vtable.request_buffered != nullptr) {
        wp_http_request_t forwarded = *req;
        forwarded.url = wp_str_view_t{resolved->data(), resolved->size()};
        wp_status_t vrc = transport->custom_vtable.request_buffered(
            transport->custom_vtable.ctx, &forwarded, out_resp, err
        );
        if (vrc != WP_OK) return vrc;
        if (out_resp->body.len > transport->config.max_response_bytes) {
            wp_http_response_free(out_resp);
            return wp::core::set_error(
                err, WP_ERR_PROVIDER, "Provider response exceeds the size limit"
            );
        }
        if (req->check_status != 0) {
            std::vector<std::pair<std::string, std::string>> resp_hdrs;
            for (size_t i = 0; i < out_resp->headers.count; ++i) {
                resp_hdrs.emplace_back(
                    wp::core::transport::sv_to_str(out_resp->headers.items[i].key),
                    wp::core::transport::sv_to_str(out_resp->headers.items[i].value)
                );
            }
            std::int64_t ra_ms = -1;
            wp_status_t st_rc = wp::core::transport::check_http_status(
                out_resp->status_code, resp_hdrs, {}, &ra_ms, err
            );
            if (st_rc == WP_ERR_RATE_LIMITED && ra_ms >= 0) {
                wp_transport_record_rate_limit(transport, ra_ms);
            }
            if (st_rc != WP_OK) return st_rc;
        }
        return WP_OK;
    }

    wp::core::transport::TransferState st;
    wp_status_t rc = wp::core::transport::execute_curl_transfer(
        transport,
        req,
        *resolved,
        method,
        req_headers,
        /*is_stream=*/false,
        cancel_token,
        nullptr,
        nullptr,
        nullptr,
        st,
        out_timing,
        err
    );
    if (rc != WP_OK) {
        return rc;
    }

    out_resp->status_code = st.status_code;
    wp_status_t body_rc = transport->allocator.make_owned_bytes(
        st.body.empty() ? nullptr : st.body.data(), st.body.size(), &out_resp->body, err
    );
    if (body_rc != WP_OK) {
        wp_http_response_free(out_resp);
        return body_rc;
    }
    wp_status_t hdr_rc =
        transport->allocator.make_owned_kv_list(st.headers, &out_resp->headers, err);
    if (hdr_rc != WP_OK) {
        wp_http_response_free(out_resp);
        return hdr_rc;
    }
    return WP_OK;
}

wp_status_t wp_transport_stream(
    wp_transport_t *transport,
    const wp_http_request_t *req,
    wp_cancel_token_t *cancel_token,
    wp_http_head_cb on_head,
    wp_http_chunk_cb on_chunk,
    void *userdata,
    wp_timing_snapshot_t *out_timing,
    wp_error_t *err
) {
    if (transport == nullptr || req == nullptr) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "transport and req must not be null");
    }
    if (req->struct_size != sizeof(wp_http_request_t)) {
        return wp::core::set_error(err, WP_ERR_ABI_MISMATCH, "wp_http_request_t struct_size mismatch");
    }

    {
        std::lock_guard<std::mutex> lock(transport->rate_limit_mu);
        auto now = std::chrono::steady_clock::now();
        if (transport->rate_limited_until > now) {
            auto rem_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                transport->rate_limited_until - now
            ).count();
            return wp::core::set_error(
                err,
                WP_ERR_RATE_LIMITED,
                "Transport rate limit cooldown active",
                {},
                429,
                std::max<std::int64_t>(1, rem_ms),
                WP_TRISTATE_FALSE
            );
        }
    }

    std::string method = wp::core::transport::sv_to_str(req->method);
    if (method.empty()) method = "GET";
    std::string_view req_url(req->url.data ? req->url.data : "", req->url.len);
    auto resolved = transport->origin_policy.resolve_url(req_url, err);
    if (!resolved.has_value()) {
        return WP_ERR_INVALID_ARG;
    }

    std::vector<std::pair<std::string, std::string>> req_headers;
    if (req->headers.count > 0 && req->headers.items != nullptr) {
        req_headers.reserve(req->headers.count);
        for (size_t i = 0; i < req->headers.count; ++i) {
            req_headers.emplace_back(
                wp::core::transport::sv_to_str(req->headers.items[i].key),
                wp::core::transport::sv_to_str(req->headers.items[i].value)
            );
        }
    }
    if (transport->origin_policy.validate_host_header(req_headers, err) != WP_OK) {
        return WP_ERR_INVALID_ARG;
    }

    if (transport->has_custom_vtable && transport->custom_vtable.request_stream != nullptr) {
        wp_http_request_t forwarded = *req;
        forwarded.url = wp_str_view_t{resolved->data(), resolved->size()};
        uint32_t status_code = 0;
        wp_status_t vrc = transport->custom_vtable.request_stream(
            transport->custom_vtable.ctx, &forwarded, on_chunk, userdata, &status_code, err
        );
        if (vrc != WP_OK) return vrc;
        if (req->check_status != 0) {
            return wp::core::transport::check_http_status(status_code, {}, {}, nullptr, err);
        }
        return WP_OK;
    }

    wp::core::transport::TransferState st;
    return wp::core::transport::execute_curl_transfer(
        transport,
        req,
        *resolved,
        method,
        req_headers,
        /*is_stream=*/true,
        cancel_token,
        on_head,
        on_chunk,
        userdata,
        st,
        out_timing,
        err
    );
}

void wp_transport_record_rate_limit(wp_transport_t *transport, int64_t retry_after_ms) {
    if (transport == nullptr || retry_after_ms <= 0) return;
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(retry_after_ms);
    std::lock_guard<std::mutex> lock(transport->rate_limit_mu);
    if (deadline > transport->rate_limited_until) {
        transport->rate_limited_until = deadline;
    }
}

void wp_transport_destroy(wp_transport_t *transport) {
    if (transport == nullptr) return;
    if (transport->has_custom_vtable && transport->custom_vtable.destroy_ctx != nullptr) {
        transport->custom_vtable.destroy_ctx(transport->custom_vtable.ctx);
    }
    wp::core::Allocator alloc = transport->allocator;
    transport->~wp_transport();
    alloc.deallocate(transport);
}

}  // extern "C"
