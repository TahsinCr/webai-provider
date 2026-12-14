#ifndef WEBAIPROVIDER_CORE_FRAMES_JSPB_DECODER_HPP
#define WEBAIPROVIDER_CORE_FRAMES_JSPB_DECODER_HPP

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

#include "core/memory.hpp"
#include "webaiprovider/transport.h"

namespace wp::core::frames {

class JspbDecoder {
public:
    explicit JspbDecoder(
        std::string prefix = {},
        size_t max_frame_units = 8 * 1024 * 1024,
        bool length_includes_separator = false
    );

    wp_status_t feed(
        const uint8_t *data,
        size_t len,
        bool final_chunk,
        const std::function<int(std::string_view)> &on_frame,
        wp_error_t *err
    );

private:
    wp_status_t decode_utf8_incremental(const uint8_t *data, size_t len, bool final_chunk, wp_error_t *err);
    void strip_prefix();
    int read_length_marker(std::string_view &pending, wp_error_t *err);  // 1 = ready, 0 = need more, -1 = error
    int scan_payload(std::string_view pending, wp_error_t *err);        // 1 = ready, 0 = need more, -1 = error
    void reset_frame() noexcept;

    std::string prefix_;
    size_t max_frame_units_;
    bool length_includes_separator_;

    std::string utf8_carry_;
    std::string pending_;
    bool prefix_checked_ = false;
    std::optional<size_t> expected_units_;
    size_t payload_start_ = 0;
    size_t scanned_bytes_ = 0;
    size_t scanned_units_ = 0;
};

}  // namespace wp::core::frames

struct wp_jspb_decoder {
    wp::core::frames::JspbDecoder impl;
    wp::core::Allocator allocator;
};

#endif  // WEBAIPROVIDER_CORE_FRAMES_JSPB_DECODER_HPP
