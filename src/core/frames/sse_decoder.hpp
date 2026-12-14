#ifndef WEBAIPROVIDER_CORE_FRAMES_SSE_DECODER_HPP
#define WEBAIPROVIDER_CORE_FRAMES_SSE_DECODER_HPP

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/memory.hpp"
#include "webaiprovider/transport.h"

namespace wp::core::frames {

struct SseEvent {
    std::string data;
    std::string event = "message";
    std::optional<std::string> id;
    std::optional<std::int64_t> retry_ms;
};

class SseDecoder {
public:
    explicit SseDecoder(
        size_t max_event_bytes = 2'000'000,
        size_t max_data_lines = 65'536,
        bool strict_utf8 = false
    );

    [[nodiscard]] bool valid_config() const noexcept {
        return max_event_bytes_ > 0 && max_data_lines_ > 0;
    }

    wp_status_t feed(
        const uint8_t *data,
        size_t len,
        bool final_chunk,
        const std::function<int(const SseEvent &)> &on_frame,
        wp_error_t *err
    );

private:
    wp_status_t append_pending(const uint8_t *piece, size_t len, wp_error_t *err);
    wp_status_t feed_line(
        const uint8_t *line,
        size_t len,
        const std::function<int(const SseEvent &)> &on_frame,
        bool &stopped,
        wp_error_t *err
    );

    size_t max_event_bytes_;
    size_t max_data_lines_;
    bool strict_utf8_;
    std::string line_;
    std::vector<std::string> data_lines_;
    size_t data_size_ = 0;
    bool skip_lf_ = false;
    bool first_line_ = true;
    std::string event_ = "message";
    std::optional<std::string> last_id_;
    std::optional<std::int64_t> retry_ms_;
};

}  // namespace wp::core::frames

struct wp_sse_decoder {
    wp::core::frames::SseDecoder impl;
    wp::core::Allocator allocator;
};

#endif  // WEBAIPROVIDER_CORE_FRAMES_SSE_DECODER_HPP
