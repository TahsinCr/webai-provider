#ifndef WEBAIPROVIDER_CORE_TRANSPORT_TAP_RECORDER_HPP
#define WEBAIPROVIDER_CORE_TRANSPORT_TAP_RECORDER_HPP

#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace wp::core::transport {

struct TapChunk {
    uint32_t delay_ms = 0;
    std::string data_b64;
};

struct TapWsFrame {
    bool inbound = false;
    uint32_t flags = 0;
    uint32_t delay_ms = 0;
    std::string data_b64;
};

struct TapHttpRecord {
    std::string scenario;
    std::string kind;  // "http" or "http_stream"
    std::string method;
    std::string path_and_query;
    std::string req_content_type;
    std::string req_body_sha256;
    uint32_t status_code = 0;
    std::vector<std::pair<std::string, std::string>> resp_headers;
    std::string body_b64;         // for "http"
    std::vector<TapChunk> chunks; // for "http_stream"
};

struct TapWsSession {
    uint64_t id = 0;
    std::string scenario;
    std::string path_and_query;
    std::chrono::steady_clock::time_point last_ts;
    std::vector<TapWsFrame> frames;
};

class TapRecorder {
public:
    explicit TapRecorder(std::string output_path);
    ~TapRecorder();

    TapRecorder(const TapRecorder &) = delete;
    TapRecorder &operator=(const TapRecorder &) = delete;

    [[nodiscard]] bool is_open() const noexcept { return fd_ >= 0; }
    [[nodiscard]] uint64_t recorded_count() const noexcept {
        return seq_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] uint64_t bytes_written() const noexcept {
        return bytes_written_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] const std::string &path() const noexcept { return output_path_; }

    void record_http(
        std::string_view method,
        std::string_view url,
        std::string_view req_content_type,
        const uint8_t *req_body,
        size_t req_len,
        uint32_t status_code,
        const std::vector<std::pair<std::string, std::string>> &resp_headers,
        const uint8_t *resp_body,
        size_t resp_len
    );

    void record_http_stream(
        std::string_view method,
        std::string_view url,
        std::string_view req_content_type,
        const uint8_t *req_body,
        size_t req_len,
        uint32_t status_code,
        const std::vector<std::pair<std::string, std::string>> &resp_headers,
        const std::vector<std::pair<uint32_t, std::string>> &raw_chunks
    );

    uint64_t begin_ws_session(std::string_view url);
    void record_ws_frame(
        uint64_t session_id,
        bool inbound,
        uint32_t flags,
        const uint8_t *data,
        size_t len
    );
    void end_ws_session(uint64_t session_id);
    void flush_all_ws();

private:
    void write_json_line(const std::string &line);

    std::string output_path_;
    int fd_ = -1;
    std::atomic<uint64_t> seq_{0};
    std::atomic<uint64_t> next_ws_id_{1};
    std::atomic<uint64_t> bytes_written_{0};
    std::mutex mu_;
    std::vector<TapWsSession> active_ws_;
};

// Returns nullptr during normal library usage (zero overhead).
TapRecorder *active_tap_recorder() noexcept;
void set_active_tap_recorder(TapRecorder *recorder) noexcept;

void set_tap_scenario(std::string_view name);
std::string current_tap_scenario();

// Sanitization helpers exposed for unit testing.
std::string tap_strip_origin(std::string_view url);
std::string tap_base64_encode(const uint8_t *data, size_t len);
std::string tap_sha256_hex(const uint8_t *data, size_t len);
std::string tap_sanitize_text(std::string_view input);
bool tap_is_allowed_response_header(std::string_view name);

class TapRecorderScope {
public:
    explicit TapRecorderScope(TapRecorder *recorder) noexcept
        : prev_(active_tap_recorder()) {
        set_active_tap_recorder(recorder);
    }
    ~TapRecorderScope() noexcept { set_active_tap_recorder(prev_); }

    TapRecorderScope(const TapRecorderScope &) = delete;
    TapRecorderScope &operator=(const TapRecorderScope &) = delete;

private:
    TapRecorder *prev_;
};

class TapScenarioScope {
public:
    explicit TapScenarioScope(std::string_view name) : prev_(current_tap_scenario()) {
        set_tap_scenario(name);
    }
    ~TapScenarioScope() { set_tap_scenario(prev_); }

    TapScenarioScope(const TapScenarioScope &) = delete;
    TapScenarioScope &operator=(const TapScenarioScope &) = delete;

private:
    std::string prev_;
};

}  // namespace wp::core::transport

#endif  // WEBAIPROVIDER_CORE_TRANSPORT_TAP_RECORDER_HPP
