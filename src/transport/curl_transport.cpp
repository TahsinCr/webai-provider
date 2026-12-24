#include "transport/curl_transport.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <utility>

#ifdef _WIN32
#  include <windows.h>
#else
#  include <sys/stat.h>
#  include <unistd.h>
#endif

#include "async/dns_resolver.hpp"
#include "concurrency/cancel_token.hpp"
#include "error.hpp"
#include "handles.hpp"
#include "timing.hpp"
#include "transport/tap_recorder.hpp"

#ifndef WP_HAS_CURL_IMPERSONATE
#  define WP_HAS_CURL_IMPERSONATE 0
#endif

namespace wp::core::transport {

namespace {

void cleanup_curl_global() { curl_global_cleanup(); }

std::string sv_to_str(wp_str_view_t v) {
    return (v.data != nullptr && v.len > 0) ? std::string(v.data, v.len) : std::string();
}

bool is_readable_file(const char *path) noexcept {
    if (path == nullptr || path[0] == '\0') return false;
#ifdef _WIN32
    DWORD attrs = GetFileAttributesA(path);
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
#else
    struct stat st{};
    return stat(path, &st) == 0 && S_ISREG(st.st_mode) && access(path, R_OK) == 0;
#endif
}

bool is_readable_dir(const char *path) noexcept {
    if (path == nullptr || path[0] == '\0') return false;
#ifdef _WIN32
    DWORD attrs = GetFileAttributesA(path);
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
#else
    struct stat st{};
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode) && access(path, R_OK | X_OK) == 0;
#endif
}

struct DefaultCaConfig {
    std::string ca_file;
    std::string ca_dir;
};

const DefaultCaConfig &default_ca_config() {
    static DefaultCaConfig cfg;
    static std::once_flag once;
    std::call_once(once, []() {
#if !defined(_WIN32)
        static constexpr const char *kCaFiles[] = {
#if defined(__APPLE__)
            "/etc/ssl/cert.pem",
            "/opt/homebrew/etc/openssl@3/cert.pem",
            "/usr/local/etc/openssl@3/cert.pem",
            "/opt/homebrew/etc/ca-certificates/cert.pem",
            "/usr/local/etc/ca-certificates/cert.pem",
#else
            "/etc/ssl/certs/ca-certificates.crt",
            "/etc/pki/tls/certs/ca-bundle.crt",
            "/etc/ssl/ca-bundle.pem",
            "/etc/pki/ca-trust/extracted/pem/tls-ca-bundle.pem",
            "/etc/ssl/cert.pem",
            "/etc/pki/tls/cacert.pem",
            "/etc/ssl/certs/ca-bundle.crt",
#endif
        };
        for (const char *path : kCaFiles) {
            if (is_readable_file(path)) {
                cfg.ca_file = path;
                return;
            }
        }
#if !defined(__APPLE__)
        static constexpr const char *kCaDirs[] = {
            "/etc/ssl/certs",
            "/system/etc/security/cacerts",
        };
        for (const char *dir : kCaDirs) {
            if (is_readable_dir(dir)) {
                cfg.ca_dir = dir;
                return;
            }
        }
#endif
#endif
    });
    return cfg;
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
    ~EasyGuard() {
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
    BackpressureController *bp = nullptr;
    void *userdata = nullptr;
};

size_t header_callback(char *buffer, size_t size, size_t nitems, void *userdata) {
    const size_t total = size * nitems;
    auto *st = static_cast<TransferState *>(userdata);
    std::string_view line(buffer, total);

    if (line == "\r\n" || line == "\n" || line == "\r") {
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
                if (local_err.message) {
                    st->policy_message.assign(local_err.message, local_err.message_len);
                }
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
                if (local_err.message) {
                    st->policy_message.assign(local_err.message, local_err.message_len);
                }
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

    if (st->is_stream && st->bp != nullptr && st->bp->should_pause()) {
        return CURL_WRITEFUNC_PAUSE;
    }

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

struct PreparedRequest {
    std::string method;
    std::string url;
    std::vector<std::pair<std::string, std::string>> headers;
    std::string cookie_hdr;
    std::vector<uint8_t> body;
    uint32_t timeout_ms = 0;
    bool check_status = true;
};

wp_status_t prepare_request(
    wp_transport_t *transport,
    const wp_http_request_t &req,
    wp_cancel_token_t *cancel_token,
    PreparedRequest &out,
    wp_error_t *err
) {
    if (cancel_token && cancel_token->state->is_cancelled()) {
        return set_error(err, WP_ERR_CANCELLED, "Request cancelled before sending", {}, 0, -1, WP_TRISTATE_FALSE);
    }
    {
        std::lock_guard<std::mutex> lock(transport->rate_limit_mu);
        auto now = std::chrono::steady_clock::now();
        if (transport->rate_limited_until > now) {
            auto remaining = std::chrono::ceil<std::chrono::milliseconds>(transport->rate_limited_until - now);
            return set_error(
                err, WP_ERR_RATE_LIMITED, "Transport rate limit cooldown active", {}, 429,
                remaining.count(), WP_TRISTATE_FALSE
            );
        }
    }
    if (!req.url.data || (req.method.len && !req.method.data) || (req.body.len && !req.body.data)) {
        return set_error(err, WP_ERR_INVALID_ARG, "Invalid request buffer");
    }
    out.method = req.method.len ? sv_to_str(req.method) : "GET";
    if (contains_control_chars(out.method) || out.method.find(' ') != std::string::npos) {
        return set_error(err, WP_ERR_INVALID_ARG, "Invalid HTTP method");
    }
    auto resolved = transport->origin_policy.resolve_url({req.url.data, req.url.len}, err);
    if (!resolved) return WP_ERR_INVALID_ARG;
    out.url = std::move(*resolved);

    out.headers.clear();
    out.cookie_hdr.clear();
    for (const auto *list : {&req.headers, &req.cookies}) {
        if (list->count && !list->items) {
            return set_error(err, WP_ERR_INVALID_ARG, "Missing request headers or cookies");
        }
        if (list == &req.headers) out.headers.reserve(list->count);
        for (size_t i = 0; i < list->count; ++i) {
            const auto &kv = list->items[i];
            if (!kv.key.data || !kv.key.len || (kv.value.len && !kv.value.data)) {
                return set_error(err, WP_ERR_INVALID_ARG, "Invalid header or cookie buffer");
            }
            std::string_view key(kv.key.data, kv.key.len);
            std::string_view value(kv.value.data ? kv.value.data : "", kv.value.len);
            if (contains_control_chars(key) || contains_control_chars(value)) {
                return set_error(err, WP_ERR_INVALID_ARG, "Header or cookie contains invalid control characters");
            }
            if (list == &req.headers) {
                out.headers.emplace_back(key, value);
            } else {
                if (!out.cookie_hdr.empty()) out.cookie_hdr.append("; ");
                out.cookie_hdr.append(key);
                out.cookie_hdr.push_back('=');
                out.cookie_hdr.append(value);
            }
        }
    }
    if (req.body.len > 0 && req.body.data != nullptr) {
        out.body.assign(req.body.data, req.body.data + req.body.len);
    } else {
        out.body.clear();
    }
    out.timeout_ms = req.timeout_ms;
    out.check_status = req.check_status != 0;
    return transport->origin_policy.validate_host_header(out.headers, err);
}

void configure_easy_handle(
    CURL *easy,
    wp_transport_t *transport,
    const PreparedRequest &prepared,
    const HeaderSlistGuard &resolve_slist,
    const HeaderSlistGuard &hdr_slist,
    TransferState &st
) {
    const std::string &host = transport->origin_policy.host();

    curl_easy_setopt(easy, CURLOPT_SHARE, transport->share.raw());
    curl_easy_setopt(easy, CURLOPT_URL, prepared.url.c_str());
    curl_easy_setopt(easy, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(easy, CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(easy, CURLOPT_ACCEPT_ENCODING, "");
    curl_easy_setopt(easy, CURLOPT_HTTP_VERSION, static_cast<long>(CURL_HTTP_VERSION_2TLS));
    curl_easy_setopt(easy, CURLOPT_CONNECTTIMEOUT_MS, static_cast<long>(transport->config.connect_timeout_ms));

    const bool is_stream = st.is_stream;
    const uint32_t base_timeout =
        prepared.timeout_ms > 0 ? prepared.timeout_ms : transport->config.read_timeout_ms;
    if (is_stream && base_timeout >= 2000u) {
        const long low_speed_sec =
            static_cast<long>(std::max<uint32_t>(1u, (base_timeout + 999u) / 1000u));
        curl_easy_setopt(easy, CURLOPT_LOW_SPEED_LIMIT, 1L);
        curl_easy_setopt(easy, CURLOPT_LOW_SPEED_TIME, low_speed_sec);
        const uint32_t hard_cap =
            prepared.timeout_ms > 0 ? prepared.timeout_ms
                                    : std::max<uint32_t>(base_timeout * 3u, 180000u);
        curl_easy_setopt(easy, CURLOPT_TIMEOUT_MS, static_cast<long>(hard_cap));
    } else {
        curl_easy_setopt(easy, CURLOPT_TIMEOUT_MS, static_cast<long>(base_timeout));
    }
    curl_easy_setopt(easy, CURLOPT_DNS_CACHE_TIMEOUT, 300L);

    if (!transport->config.verify_tls) {
        curl_easy_setopt(easy, CURLOPT_SSL_VERIFYPEER, 0L);
        curl_easy_setopt(easy, CURLOPT_SSL_VERIFYHOST, 0L);
    } else {
        apply_default_ca_bundle(easy);
    }
    if (!transport->config.allow_ipv6 ||
        (!is_ip_literal(host) && host != "localhost" && !has_ipv6_connectivity())) {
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

    const std::string &method = prepared.method;
    if (method == "HEAD") {
        curl_easy_setopt(easy, CURLOPT_NOBODY, 1L);
    } else if (method != "GET" || !prepared.body.empty()) {
        curl_easy_setopt(easy, CURLOPT_CUSTOMREQUEST, method.c_str());
    }

    if (!prepared.body.empty()) {
        curl_easy_setopt(easy, CURLOPT_POSTFIELDS, prepared.body.data());
        curl_easy_setopt(easy, CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(prepared.body.size()));
    } else if (method == "POST" || method == "PUT" || method == "PATCH") {
        curl_easy_setopt(easy, CURLOPT_POSTFIELDS, "");
        curl_easy_setopt(easy, CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(0));
    }

    if (hdr_slist.head != nullptr) {
        curl_easy_setopt(easy, CURLOPT_HTTPHEADER, hdr_slist.head);
    }
    if (!prepared.cookie_hdr.empty()) {
        curl_easy_setopt(easy, CURLOPT_COOKIE, prepared.cookie_hdr.c_str());
    }

    curl_easy_setopt(easy, CURLOPT_HEADERFUNCTION, &header_callback);
    curl_easy_setopt(easy, CURLOPT_HEADERDATA, &st);
    curl_easy_setopt(easy, CURLOPT_WRITEFUNCTION, &write_callback);
    curl_easy_setopt(easy, CURLOPT_WRITEDATA, &st);
}

async::Task<wp_status_t> execute_curl_transfer_async(
    wp_transport_t *transport,
    PreparedRequest prepared,
    bool is_stream,
    std::shared_ptr<concurrency::CancelTokenState> cancel_state,
    wp_http_head_cb on_head,
    wp_http_chunk_cb on_chunk,
    BackpressureController *bp,
    void *userdata,
    TransferState &out_result,
    wp_timing_snapshot_t *out_timing,
    wp_error_t *err
) {
    ensure_curl_global_init();
    SendTiming timing("http");

    async::Reactor *reactor = co_await async::current_reactor();
    if (reactor == nullptr) {
        co_return set_error(err, WP_ERR_INVALID_STATE, "No active reactor bound to transfer coroutine");
    }

    const bool is_idempotent = (prepared.method == "GET" || prepared.method == "HEAD");
    const std::string host = transport->origin_policy.host();
    const std::uint16_t port = transport->origin_policy.port();
    const bool use_proxy =
        has_proxy_configured(transport->proxy_url, transport->config.trust_env_proxy != 0, host);

    for (int attempt = 0; attempt < 2; ++attempt) {
        if (attempt && cancel_state && cancel_state->is_cancelled()) {
            co_return set_error(err, WP_ERR_CANCELLED, "Request cancelled before retry", {}, 0, -1, WP_TRISTATE_FALSE);
        }

        TransferState st;
        st.config = &transport->config;
        st.check_status = prepared.check_status;
        st.is_stream = is_stream;
        st.on_head = on_head;
        st.on_chunk = on_chunk;
        st.bp = bp;
        st.userdata = userdata;

        std::string resolve_entry;
        HeaderSlistGuard resolve_slist;
        if (!use_proxy) {
            auto dns_res = co_await async::resolve_host_async(
                *reactor,
                host,
                port,
                transport->config.allow_ipv6 != 0,
                transport->config.allow_private_ips != 0,
                cancel_state
            );
            if (dns_res.status != WP_OK) {
                co_return set_error(
                    err, dns_res.status, dns_res.error_message, {}, 0, -1, WP_TRISTATE_FALSE
                );
            }
            if (!is_ip_literal(host)) {
                resolve_entry = format_curl_resolve_entry(host, port, dns_res.ips);
                resolve_slist.append(resolve_entry);
            }
        }

        HeaderSlistGuard hdr_slist;
        bool has_expect = false;
        bool has_ua = false;
        for (const auto &[k, v] : prepared.headers) {
            if (iequals_ascii(k, "expect")) has_expect = true;
            if (iequals_ascii(k, "user-agent")) has_ua = true;
            hdr_slist.append(k + ": " + v);
        }
        if (!has_expect) {
            hdr_slist.append("Expect:");
        }
        if (!has_ua && transport->impersonate_profile.empty()) {
            hdr_slist.append(
                "User-Agent: Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 "
                "(KHTML, like Gecko) Chrome/136.0.0.0 Safari/537.36"
            );
        }

        EasyGuard easy_guard;
        easy_guard.easy = curl_easy_init();
        if (easy_guard.easy == nullptr) {
            co_return set_error(err, WP_ERR_OUT_OF_MEMORY, "Failed to initialize curl easy handle");
        }
        CURL *easy = easy_guard.easy;
        configure_easy_handle(easy, transport, prepared, resolve_slist, hdr_slist, st);

        std::shared_ptr<async::EasyHandleRef> easy_ref;
        if (bp != nullptr) {
            easy_ref = std::make_shared<async::EasyHandleRef>();
            bp->attach_easy(easy_ref);
        }
        CURLcode easy_rc = co_await reactor->perform_easy(easy, cancel_state, easy_ref);
        if (bp != nullptr) {
            bp->detach_easy();
        }

        if (cancel_state && cancel_state->is_cancelled()) {
            co_return set_error(
                err,
                WP_ERR_CANCELLED,
                "Transport operation cancelled",
                {},
                st.status_code,
                -1,
                st.bytes_received > 0 ? WP_TRISTATE_TRUE : WP_TRISTATE_FALSE
            );
        }

        long http_code = 0;
        if (curl_easy_getinfo(easy, CURLINFO_RESPONSE_CODE, &http_code) == CURLE_OK && http_code > 0) {
            st.status_code = static_cast<std::uint32_t>(http_code);
        }
        record_curl_timings(easy, timing);
        if (out_timing != nullptr) {
            *out_timing = timing.snapshot();
        }

        if (st.rate_limit_retry_ms >= 0) {
            wp_transport_record_rate_limit(transport, st.rate_limit_retry_ms);
        }

        if (st.aborted_by_policy) {
            if (st.policy_status == WP_ERR_RATE_LIMITED) {
                co_return set_error(
                    err,
                    WP_ERR_RATE_LIMITED,
                    st.policy_message,
                    st.provider_name,
                    st.status_code,
                    st.rate_limit_retry_ms,
                    WP_TRISTATE_FALSE
                );
            }
            co_return set_error(
                err,
                st.policy_status,
                st.policy_message,
                st.provider_name,
                st.status_code,
                -1,
                st.policy_status == WP_ERR_PROMPT_TOO_LONG ? WP_TRISTATE_FALSE : WP_TRISTATE_UNKNOWN
            );
        }

        if (st.aborted_by_callback) {
            out_result = std::move(st);
            co_return WP_OK;
        }

        if (easy_rc != CURLE_OK) {
            const bool pre_response = !st.headers_complete && st.bytes_received == 0;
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
            co_return set_error(
                err,
                is_stream ? WP_ERR_STREAM : WP_ERR_PROVIDER,
                curl_easy_strerror(easy_rc),
                {},
                st.status_code,
                -1,
                pre_response ? WP_TRISTATE_FALSE : WP_TRISTATE_TRUE
            );
        }

        if (st.check_status) {
            std::int64_t ra_ms = -1;
            wp_status_t status_rc = check_http_status(st.status_code, st.headers, {}, &ra_ms, err);
            if (ra_ms >= 0) {
                wp_transport_record_rate_limit(transport, ra_ms);
            }
            if (status_rc != WP_OK) {
                co_return status_rc;
            }
        }

        out_result = std::move(st);
        co_return WP_OK;
    }

    co_return set_error(err, WP_ERR_PROVIDER, "Transport transfer failed");
}

}  // namespace

void ensure_curl_global_init() {
    static std::once_flag once;
    std::call_once(once, []() {
        curl_global_init(CURL_GLOBAL_DEFAULT);
        std::atexit(&cleanup_curl_global);
    });
}

void apply_default_ca_bundle(CURL *easy) noexcept {
    if (easy == nullptr) return;
    const char *env_file = std::getenv("SSL_CERT_FILE");
    if (is_readable_file(env_file)) {
        curl_easy_setopt(easy, CURLOPT_CAINFO, env_file);
        return;
    }
    const char *curl_env = std::getenv("CURL_CA_BUNDLE");
    if (is_readable_file(curl_env)) {
        curl_easy_setopt(easy, CURLOPT_CAINFO, curl_env);
        return;
    }
    const char *env_dir = std::getenv("SSL_CERT_DIR");
    if (is_readable_dir(env_dir)) {
        curl_easy_setopt(easy, CURLOPT_CAPATH, env_dir);
        return;
    }
#ifdef _WIN32
#  ifdef CURLSSLOPT_NATIVE_CA
    curl_easy_setopt(easy, CURLOPT_SSL_OPTIONS, static_cast<long>(CURLSSLOPT_NATIVE_CA));
#  endif
#else
    const DefaultCaConfig &cfg = default_ca_config();
    if (!cfg.ca_file.empty()) {
        curl_easy_setopt(easy, CURLOPT_CAINFO, cfg.ca_file.c_str());
    } else if (!cfg.ca_dir.empty()) {
        curl_easy_setopt(easy, CURLOPT_CAPATH, cfg.ca_dir.c_str());
    }
#endif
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
#ifdef CURL_LOCK_DATA_CONNECT
        curl_share_setopt(share_, CURLSHOPT_SHARE, CURL_LOCK_DATA_CONNECT);
#endif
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
    size_t idx = static_cast<size_t>(data);
    if (idx <= CURL_LOCK_DATA_LAST) {
        self->mutexes_[idx].lock();
    }
}

void CurlShareGuard::unlock_cb(CURL *, curl_lock_data data, void *userptr) {
    auto *self = static_cast<CurlShareGuard *>(userptr);
    size_t idx = static_cast<size_t>(data);
    if (idx <= CURL_LOCK_DATA_LAST) {
        self->mutexes_[idx].unlock();
    }
}

CurlMultiPool::~CurlMultiPool() { close(); }

CURLM *CurlMultiPool::acquire() {
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (!idle_.empty()) {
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

async::Task<wp_status_t> transport_send_async(
    wp_transport_t *transport,
    const wp_http_request_t *req,
    wp_cancel_token_t *cancel_token,
    wp_http_response_t *out_resp,
    wp_timing_snapshot_t *out_timing,
    wp_error_t *err
) {
    if (transport == nullptr || req == nullptr || out_resp == nullptr) {
        co_return wp::core::set_error(
            err, WP_ERR_INVALID_ARG, "transport, req, and out_resp must not be null"
        );
    }
    if (req->struct_size != sizeof(wp_http_request_t)) {
        co_return wp::core::set_error(
            err, WP_ERR_ABI_MISMATCH, "wp_http_request_t struct_size mismatch"
        );
    }
    wp_http_response_free(out_resp);
    out_resp->struct_size = sizeof(wp_http_response_t);

    PreparedRequest prepared;
    wp_status_t status = prepare_request(transport, *req, cancel_token, prepared, err);
    if (status != WP_OK) co_return status;

    if (transport->has_custom_vtable && transport->custom_vtable.request_buffered != nullptr) {
        wp_http_request_t forwarded = *req;
        forwarded.url = wp_str_view_t{prepared.url.data(), prepared.url.size()};
        wp_status_t vrc = transport->custom_vtable.request_buffered(
            transport->custom_vtable.ctx, &forwarded, out_resp, err
        );
        if (vrc != WP_OK) co_return vrc;
        if (out_resp->body.len > transport->config.max_response_bytes) {
            wp_http_response_free(out_resp);
            co_return wp::core::set_error(
                err, WP_ERR_PROVIDER, "Provider response exceeds the size limit"
            );
        }
        if (prepared.check_status) {
            std::vector<std::pair<std::string, std::string>> resp_hdrs;
            for (size_t i = 0; i < out_resp->headers.count; ++i) {
                resp_hdrs.emplace_back(
                    sv_to_str(out_resp->headers.items[i].key),
                    sv_to_str(out_resp->headers.items[i].value)
                );
            }
            std::int64_t ra_ms = -1;
            wp_status_t st_rc = check_http_status(out_resp->status_code, resp_hdrs, {}, &ra_ms, err);
            if (st_rc == WP_ERR_RATE_LIMITED && ra_ms >= 0) {
                wp_transport_record_rate_limit(transport, ra_ms);
            }
            if (st_rc != WP_OK) co_return st_rc;
        }
        co_return WP_OK;
    }

    TransferState st;
    std::shared_ptr<concurrency::CancelTokenState> cancel_state =
        cancel_token ? cancel_token->state : nullptr;
    TapRecorder *tap = active_tap_recorder();
    std::string tap_method, tap_url, tap_ct;
    std::vector<uint8_t> tap_req_body;
    if (tap != nullptr) {
        tap_method = prepared.method;
        tap_url = prepared.url;
        tap_req_body = prepared.body;
        for (const auto &[k, v] : prepared.headers) {
            if (iequals_ascii(k, "content-type")) {
                tap_ct = v;
                break;
            }
        }
    }
    wp_status_t rc = co_await execute_curl_transfer_async(
        transport,
        std::move(prepared),
        /*is_stream=*/false,
        std::move(cancel_state),
        nullptr,
        nullptr,
        nullptr,
        nullptr,
        st,
        out_timing,
        err
    );
    if (tap != nullptr && st.status_code > 0) {
        tap->record_http(
            tap_method,
            tap_url,
            tap_ct,
            tap_req_body.empty() ? nullptr : tap_req_body.data(),
            tap_req_body.size(),
            st.status_code,
            st.headers,
            st.body.empty() ? nullptr : st.body.data(),
            st.body.size()
        );
    }
    if (rc != WP_OK) co_return rc;

    out_resp->status_code = st.status_code;
    wp_status_t body_rc = transport->allocator.make_owned_bytes(
        st.body.empty() ? nullptr : st.body.data(), st.body.size(), &out_resp->body, err
    );
    if (body_rc != WP_OK) {
        wp_http_response_free(out_resp);
        co_return body_rc;
    }
    wp_status_t hdr_rc =
        transport->allocator.make_owned_kv_list(st.headers, &out_resp->headers, err);
    if (hdr_rc != WP_OK) {
        wp_http_response_free(out_resp);
        co_return hdr_rc;
    }
    co_return WP_OK;
}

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
) {
    if (transport == nullptr || req == nullptr) {
        co_return wp::core::set_error(err, WP_ERR_INVALID_ARG, "transport and req must not be null");
    }
    if (req->struct_size != sizeof(wp_http_request_t)) {
        co_return wp::core::set_error(
            err, WP_ERR_ABI_MISMATCH, "wp_http_request_t struct_size mismatch"
        );
    }

    PreparedRequest prepared;
    wp_status_t status = prepare_request(transport, *req, cancel_token, prepared, err);
    if (status != WP_OK) co_return status;

    if (transport->has_custom_vtable && transport->custom_vtable.request_stream != nullptr) {
        wp_http_request_t forwarded = *req;
        forwarded.url = wp_str_view_t{prepared.url.data(), prepared.url.size()};
        uint32_t status_code = 0;
        wp_status_t vrc = transport->custom_vtable.request_stream(
            transport->custom_vtable.ctx, &forwarded, on_chunk, userdata, &status_code, err
        );
        if (vrc != WP_OK) co_return vrc;
        if (prepared.check_status) {
            co_return check_http_status(status_code, {}, {}, nullptr, err);
        }
        co_return WP_OK;
    }

    TransferState st;
    std::shared_ptr<concurrency::CancelTokenState> cancel_state =
        cancel_token ? cancel_token->state : nullptr;
    TapRecorder *tap = active_tap_recorder();
    if (tap == nullptr) {
        co_return co_await execute_curl_transfer_async(
            transport,
            std::move(prepared),
            /*is_stream=*/true,
            std::move(cancel_state),
            on_head,
            on_chunk,
            bp,
            userdata,
            st,
            out_timing,
            err
        );
    }

    struct StreamTapCtx {
        wp_http_head_cb orig_head;
        wp_http_chunk_cb orig_chunk;
        void *orig_ud;
        std::chrono::steady_clock::time_point last_ts;
        std::vector<std::pair<uint32_t, std::string>> chunks;
    };
    StreamTapCtx tap_ctx{on_head, on_chunk, userdata, std::chrono::steady_clock::now(), {}};
    std::string tap_method = prepared.method;
    std::string tap_url = prepared.url;
    std::string tap_ct;
    for (const auto &[k, v] : prepared.headers) {
        if (iequals_ascii(k, "content-type")) {
            tap_ct = v;
            break;
        }
    }
    std::vector<uint8_t> tap_req_body = prepared.body;

    wp_http_head_cb head_wrap = [](const wp_http_head_t *head, void *ud) -> int {
        auto *ctx = static_cast<StreamTapCtx *>(ud);
        return ctx->orig_head ? ctx->orig_head(head, ctx->orig_ud) : 0;
    };
    wp_http_chunk_cb chunk_wrap = [](wp_bytes_view_t chunk, void *ud) -> int {
        auto *ctx = static_cast<StreamTapCtx *>(ud);
        auto now = std::chrono::steady_clock::now();
        uint32_t delay = static_cast<uint32_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(now - ctx->last_ts).count()
        );
        ctx->last_ts = now;
        if (chunk.data != nullptr && chunk.len > 0) {
            ctx->chunks.emplace_back(
                delay, std::string(reinterpret_cast<const char *>(chunk.data), chunk.len)
            );
        }
        return ctx->orig_chunk ? ctx->orig_chunk(chunk, ctx->orig_ud) : 0;
    };
    wp_status_t rc = co_await execute_curl_transfer_async(
        transport,
        std::move(prepared),
        /*is_stream=*/true,
        std::move(cancel_state),
        on_head ? head_wrap : nullptr,
        chunk_wrap,
        bp,
        &tap_ctx,
        st,
        out_timing,
        err
    );
    if (st.status_code > 0) {
        if (!tap_ctx.chunks.empty()) {
            tap->record_http_stream(
                tap_method,
                tap_url,
                tap_ct,
                tap_req_body.empty() ? nullptr : tap_req_body.data(),
                tap_req_body.size(),
                st.status_code,
                st.headers,
                tap_ctx.chunks
            );
        } else {
            tap->record_http(
                tap_method,
                tap_url,
                tap_ct,
                tap_req_body.empty() ? nullptr : tap_req_body.data(),
                tap_req_body.size(),
                st.status_code,
                st.headers,
                st.body.empty() ? nullptr : st.body.data(),
                st.body.size()
            );
        }
    }
    co_return rc;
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

    wp_transport_config_t effective_cfg{};
    wp_transport_config_init(&effective_cfg);
    if (cfg != nullptr) {
        if (cfg->struct_size != sizeof(wp_transport_config_t)) {
            return wp::core::set_error(
                err, WP_ERR_ABI_MISMATCH, "wp_transport_config_t struct_size mismatch"
            );
        }
        effective_cfg = *cfg;
    }

    if (custom_vtable != nullptr && custom_vtable->struct_size != sizeof(wp_transport_vtable_t)) {
        return wp::core::set_error(
            err, WP_ERR_ABI_MISMATCH, "wp_transport_vtable_t struct_size mismatch"
        );
    }

    std::string_view origin_sv(origin.data ? origin.data : "", origin.len);
    auto policy = wp::core::transport::OriginPolicy::create(origin_sv, err);
    if (!policy) {
        return WP_ERR_CONFIGURATION;
    }

    wp::core::Allocator alloc =
        runtime ? runtime->allocator : wp::core::Allocator::system();
    void *raw = alloc.allocate(sizeof(wp_transport_t));
    if (raw == nullptr) {
        return wp::core::set_error(err, WP_ERR_OUT_OF_MEMORY, "Failed to allocate transport");
    }
    try {
        auto *tp = new (raw) wp_transport{
            alloc,
            std::move(*policy),
            effective_cfg,
            wp::core::transport::sv_to_str(effective_cfg.impersonate_profile),
            wp::core::transport::sv_to_str(effective_cfg.proxy_url),
            false,
            {},
            {},
            wp::core::transport::CurlMultiPool{4},
            {},
            {},
        };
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
    CURLM *multi = transport ? transport->multi_pool.acquire() : nullptr;
    struct MultiGuard {
        wp_transport_t *tp;
        CURLM *m;
        ~MultiGuard() {
            if (tp && m) tp->multi_pool.release(m, true);
        }
    } mg{transport, multi};
    return wp::core::async::drive_blocking(
        wp::core::transport::transport_send_async(
            transport, req, cancel_token, out_resp, out_timing, err
        ),
        multi
    );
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
    CURLM *multi = transport ? transport->multi_pool.acquire() : nullptr;
    struct MultiGuard {
        wp_transport_t *tp;
        CURLM *m;
        ~MultiGuard() {
            if (tp && m) tp->multi_pool.release(m, true);
        }
    } mg{transport, multi};
    return wp::core::async::drive_blocking(
        wp::core::transport::transport_stream_async(
            transport, req, cancel_token, on_head, on_chunk, nullptr, userdata, out_timing, err
        ),
        multi
    );
}

void wp_transport_record_rate_limit(wp_transport_t *transport, int64_t retry_after_ms) {
    if (transport == nullptr || retry_after_ms <= 0) return;
    using namespace std::chrono;
    const auto now = steady_clock::now();
    const auto max_deadline = steady_clock::time_point::max();
    const auto room = duration_cast<milliseconds>(max_deadline - now).count();
    const auto deadline = retry_after_ms >= room ? max_deadline : now + milliseconds(retry_after_ms);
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
