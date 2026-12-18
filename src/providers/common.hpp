#ifndef WEBAIPROVIDER_CORE_PROVIDERS_COMMON_HPP
#define WEBAIPROVIDER_CORE_PROVIDERS_COMMON_HPP

#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "async/reactor.hpp"
#include "async/task.hpp"
#include "concurrency/single_flight.hpp"
#include "json/json.hpp"
#include "state_machine.hpp"
#include "transport/curl_transport.hpp"
#include "webaiprovider/webaiprovider.h"

namespace wp::core::providers {

struct TransportGuard {
    wp_transport_t *handle = nullptr;
    TransportGuard() = default;
    explicit TransportGuard(wp_transport_t *h) noexcept : handle(h) {}
    ~TransportGuard() { reset(); }
    TransportGuard(const TransportGuard &) = delete;
    TransportGuard &operator=(const TransportGuard &) = delete;
    TransportGuard(TransportGuard &&o) noexcept : handle(std::exchange(o.handle, nullptr)) {}
    TransportGuard &operator=(TransportGuard &&o) noexcept {
        if (this != &o) {
            reset();
            handle = std::exchange(o.handle, nullptr);
        }
        return *this;
    }
    void reset(wp_transport_t *next = nullptr) noexcept {
        if (handle != nullptr) wp_transport_destroy(handle);
        handle = next;
    }
};

struct HttpRespGuard {
    wp_http_response_t raw{};
    HttpRespGuard() { raw.struct_size = sizeof(wp_http_response_t); }
    ~HttpRespGuard() { wp_http_response_free(&raw); }
    HttpRespGuard(const HttpRespGuard &) = delete;
    HttpRespGuard &operator=(const HttpRespGuard &) = delete;

    [[nodiscard]] std::string_view text() const noexcept {
        if (raw.body.data == nullptr || raw.body.len == 0) return {};
        return std::string_view(reinterpret_cast<const char *>(raw.body.data), raw.body.len);
    }
};

inline std::string_view sv_from_c(wp_str_view_t v) noexcept {
    return (v.data != nullptr && v.len > 0) ? std::string_view(v.data, v.len) : std::string_view{};
}

inline std::optional<std::string> extract_http_origin(std::string_view url) {
    size_t scheme_end = url.find("://");
    if (scheme_end == std::string_view::npos) return std::nullopt;
    size_t host_start = scheme_end + 3;
    size_t path_start = url.find('/', host_start);
    return std::string(path_start == std::string_view::npos ? url : url.substr(0, path_start));
}

inline wp_str_view_t c_from_sv(std::string_view s) noexcept {
    return wp_str_view_t{s.empty() ? nullptr : s.data(), s.size()};
}

std::string generate_uuid_v4();
std::string url_encode(std::string_view s);
std::string build_cookie_header(const std::map<std::string, std::string> &cookies);
std::string ascii_lower(std::string_view s);
bool contains_ci(std::string_view haystack, std::string_view needle) noexcept;
std::string base64_encode_bytes(const std::uint8_t *data, size_t len);
bool read_attachment_input(
    const wp_attachment_input_t &att,
    std::string &out_name,
    std::string &out_mime,
    std::vector<std::uint8_t> &out_bytes,
    wp_error_t *err
);
std::string build_multipart_form_data(
    std::string_view field_name,
    std::string_view filename,
    std::string_view content_type,
    const std::uint8_t *data,
    size_t len,
    std::string &out_boundary
);

wp_status_t http_send_raw(
    wp_transport_t *transport,
    std::string_view method,
    std::string_view url,
    const std::vector<std::pair<std::string, std::string>> &headers,
    const std::map<std::string, std::string> &cookies,
    std::string_view body,
    bool check_status,
    wp_cancel_token_t *cancel,
    HttpRespGuard &out_resp,
    wp_timing_snapshot_t *out_timing,
    wp_error_t *err
);

std::optional<wp::core::json::JsonDoc> http_send_json(
    wp_transport_t *transport,
    std::string_view method,
    std::string_view url,
    const std::vector<std::pair<std::string, std::string>> &headers,
    const std::map<std::string, std::string> &cookies,
    std::string_view body,
    bool check_status,
    wp_cancel_token_t *cancel,
    wp_error_t *err
);

async::Task<wp_status_t> http_send_raw_async(
    wp_transport_t *transport,
    std::string method,
    std::string url,
    std::vector<std::pair<std::string, std::string>> headers,
    std::map<std::string, std::string> cookies,
    std::string body,
    bool check_status,
    wp_cancel_token_t *cancel,
    HttpRespGuard &out_resp,
    wp_timing_snapshot_t *out_timing,
    wp_error_t *err
);

async::Task<std::optional<wp::core::json::JsonDoc>> http_send_json_async(
    wp_transport_t *transport,
    std::string method,
    std::string url,
    std::vector<std::pair<std::string, std::string>> headers,
    std::map<std::string, std::string> cookies,
    std::string body,
    bool check_status,
    wp_cancel_token_t *cancel,
    wp_error_t *err
);

async::Task<wp_status_t> http_stream_async(
    wp_transport_t *transport,
    std::string method,
    std::string url,
    std::vector<std::pair<std::string, std::string>> headers,
    std::map<std::string, std::string> cookies,
    std::string body,
    bool check_status,
    wp_cancel_token_t *cancel,
    wp_http_head_cb on_head,
    wp_http_chunk_cb on_chunk,
    transport::BackpressureController *bp,
    void *userdata,
    wp_timing_snapshot_t *out_timing,
    wp_error_t *err
);

std::string normalize_page_json(std::string_view raw, bool is_projects = false);
std::string normalize_models_json(std::string_view raw);

class ModelCatalog {
public:
    using Fetch = std::function<wp_status_t(HttpRespGuard &, wp_error_t *)>;
    using FetchAsync = std::function<async::Task<wp_status_t>(HttpRespGuard &, wp_error_t *)>;
    wp_status_t load(
        bool refresh, std::string_view provider, std::string &out, wp_error_t *err, const Fetch &fetch
    );
    async::Task<wp_status_t> load_async(
        bool refresh, std::string provider, std::string &out, wp_error_t *err, FetchAsync fetch
    );
    void clear();

private:
    struct Result;
    using Snapshot = std::shared_ptr<const Result>;
    using Clock = std::chrono::steady_clock;
    Snapshot current_locked();
    std::mutex mu_;
    Snapshot cached_;
    Clock::time_point expiry_{};
    uint64_t generation_ = 0;
    concurrency::SingleFlight<uint64_t, Snapshot> requests_;
};

class StreamEventEmitter {
public:
    StreamEventEmitter(wp_stream_event_cb cb, void *userdata);

    void mark_preparing() noexcept { machine_.transition(WP_OP_PREPARING); }
    void mark_sending() noexcept { machine_.transition(WP_OP_SENDING); }

    bool emit_thinking_delta(std::string_view part_id, std::string_view text);
    bool emit_thinking_replace(std::string_view part_id, std::string_view text);
    bool emit_output_delta(std::string_view part_id, std::string_view text);
    bool emit_output_replace(std::string_view part_id, std::string_view text);
    bool emit_tool(std::string_view part_id, std::string_view text, std::string_view meta_json);
    bool emit_source(std::string_view meta_json);
    bool emit_artifact(std::string_view part_id, std::string_view text, std::string_view meta_json);
    bool emit_research_plan(
        wp_research_status_t status, std::string_view text, std::string_view meta_json
    );
    bool emit_complete(std::string_view meta_json = {});
    void emit_terminal_failure(bool cancelled);
    [[nodiscard]] wp_status_t result(wp_error_t *err, std::string_view provider) const noexcept;

    [[nodiscard]] bool aborted() const noexcept { return aborted_; }
    [[nodiscard]] bool completed() const noexcept { return terminal_emitted_; }

private:
    void ensure_streaming() noexcept;
    void close_thinking();
    void close_output();
    bool dispatch(
        wp_stream_event_kind_t kind,
        std::string_view part_id = {},
        std::string_view text = {},
        std::string_view meta_json = {},
        wp_research_status_t rstatus = WP_RESEARCH_PLANNING
    );

    wp_stream_event_cb cb_ = nullptr;
    void *userdata_ = nullptr;
    wp::core::StateMachine<wp_operation_state_t> machine_;
    bool thinking_open_ = false;
    std::string thinking_part_id_;
    bool output_open_ = false;
    std::string output_part_id_;
    bool aborted_ = false;
    bool terminal_emitted_ = false;
};

}  // namespace wp::core::providers

#endif  // WEBAIPROVIDER_CORE_PROVIDERS_COMMON_HPP
