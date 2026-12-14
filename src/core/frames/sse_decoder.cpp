#include "core/frames/sse_decoder.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstring>

#include "core/error.hpp"

namespace wp::core::frames {

namespace {

// Strict RFC 3629 UTF-8 validation with optional U+FFFD replacement.
bool decode_utf8(std::string_view bytes, bool strict, std::string &out) {
    out.clear();
    out.reserve(bytes.size());
    size_t i = 0;
    const size_t n = bytes.size();
    while (i < n) {
        const auto b0 = static_cast<unsigned char>(bytes[i]);
        if (b0 <= 0x7F) {
            out.push_back(static_cast<char>(b0));
            ++i;
            continue;
        }
        size_t expected = 0;
        uint32_t cp = 0;
        uint32_t min_cp = 0;
        if ((b0 & 0xE0) == 0xC0) {
            expected = 2;
            cp = b0 & 0x1F;
            min_cp = 0x80;
        } else if ((b0 & 0xF0) == 0xE0) {
            expected = 3;
            cp = b0 & 0x0F;
            min_cp = 0x800;
        } else if ((b0 & 0xF8) == 0xF0) {
            expected = 4;
            cp = b0 & 0x07;
            min_cp = 0x10000;
        } else {
            if (strict) return false;
            out.append("\xEF\xBF\xBD");
            ++i;
            continue;
        }

        if (i + expected > n) {
            if (strict) return false;
            out.append("\xEF\xBF\xBD");
            ++i;
            continue;
        }

        bool valid = true;
        for (size_t k = 1; k < expected; ++k) {
            const auto bk = static_cast<unsigned char>(bytes[i + k]);
            if ((bk & 0xC0) != 0x80) {
                valid = false;
                break;
            }
            cp = (cp << 6) | (bk & 0x3F);
        }

        if (!valid || cp < min_cp || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
            if (strict) return false;
            out.append("\xEF\xBF\xBD");
            ++i;
            continue;
        }

        out.append(bytes.substr(i, expected));
        i += expected;
    }
    return true;
}

}  // namespace

SseDecoder::SseDecoder(size_t max_event_bytes, size_t max_data_lines, bool strict_utf8)
    : max_event_bytes_(max_event_bytes),
      max_data_lines_(max_data_lines),
      strict_utf8_(strict_utf8) {}

wp_status_t SseDecoder::append_pending(const uint8_t *piece, size_t len, wp_error_t *err) {
    if (len == 0) return WP_OK;
    const size_t cur_len = line_.size();
    bool is_data = cur_len >= 5 && std::memcmp(line_.data(), "data:", 5) == 0;
    if (!is_data && cur_len < 5 && cur_len + len >= 5) {
        char head[5];
        std::memcpy(head, line_.data(), cur_len);
        std::memcpy(head + cur_len, piece, 5 - cur_len);
        is_data = std::memcmp(head, "data:", 5) == 0;
    }
    if (is_data) {
        size_t total_line_len = cur_len + len;
        size_t value_size = total_line_len > 5 ? total_line_len - 5 : 0;
        char first_ch = '\0';
        if (cur_len > 5) {
            first_ch = line_[5];
        } else if (len > (5 - cur_len)) {
            first_ch = static_cast<char>(piece[5 - cur_len]);
        }
        if (value_size > 0 && first_ch == ' ') {
            --value_size;
        }
        size_t sep = data_lines_.empty() ? 0 : 1;
        if (data_size_ + sep + value_size > max_event_bytes_) {
            return set_error(err, WP_ERR_FRAME_DECODE, "SSE event payload exceeds the size limit");
        }
    }
    const size_t overhead = first_line_ ? 9 : 6;
    if (cur_len + len > max_event_bytes_ + overhead) {
        return set_error(err, WP_ERR_FRAME_DECODE, "SSE line exceeds the size limit");
    }
    line_.append(reinterpret_cast<const char *>(piece), len);
    return WP_OK;
}

wp_status_t SseDecoder::feed_line(
    const uint8_t *line_ptr,
    size_t len,
    const std::function<int(const SseEvent &)> &on_frame,
    bool &stopped,
    wp_error_t *err
) {
    std::string_view raw(reinterpret_cast<const char *>(line_ptr), len);
    if (first_line_) {
        if (raw.size() >= 3 && static_cast<unsigned char>(raw[0]) == 0xEF &&
            static_cast<unsigned char>(raw[1]) == 0xBB &&
            static_cast<unsigned char>(raw[2]) == 0xBF) {
            raw.remove_prefix(3);
        }
        first_line_ = false;
    }
    if (raw.size() > max_event_bytes_ + 6) {
        return set_error(err, WP_ERR_FRAME_DECODE, "SSE line exceeds the size limit");
    }

    if (raw.empty()) {
        if (!data_lines_.empty()) {
            std::string joined;
            joined.reserve(data_size_);
            for (size_t i = 0; i < data_lines_.size(); ++i) {
                if (i > 0) joined.push_back('\n');
                joined.append(data_lines_[i]);
            }
            SseEvent ev{std::move(joined), event_, last_id_, retry_ms_};
            data_lines_.clear();
            data_size_ = 0;
            if (on_frame && on_frame(ev) != 0) {
                stopped = true;
            }
        }
        event_ = "message";
        retry_ms_.reset();
        return WP_OK;
    }

    if (raw.front() == ':') {
        return WP_OK;
    }

    size_t colon = raw.find(':');
    std::string_view field = colon == std::string_view::npos ? raw : raw.substr(0, colon);
    std::string_view value = colon == std::string_view::npos ? std::string_view{} : raw.substr(colon + 1);
    if (!value.empty() && value.front() == ' ') {
        value.remove_prefix(1);
    }

    if (field == "data") {
        if (data_lines_.size() >= max_data_lines_) {
            return set_error(err, WP_ERR_FRAME_DECODE, "SSE event exceeds the data line limit");
        }
        size_t added_size = value.size() + (data_lines_.empty() ? 0 : 1);
        if (data_size_ + added_size > max_event_bytes_) {
            return set_error(err, WP_ERR_FRAME_DECODE, "SSE event payload exceeds the size limit");
        }
        std::string decoded;
        if (!decode_utf8(value, strict_utf8_, decoded)) {
            return set_error(err, WP_ERR_FRAME_DECODE, "SSE stream contains invalid UTF-8");
        }
        data_lines_.push_back(std::move(decoded));
        data_size_ += added_size;
    } else if (field == "event") {
        std::string decoded;
        decode_utf8(value, false, decoded);
        event_ = decoded.empty() ? "message" : std::move(decoded);
    } else if (field == "id") {
        if (value.find('\0') == std::string_view::npos) {
            std::string decoded;
            decode_utf8(value, false, decoded);
            last_id_ = std::move(decoded);
        }
    } else if (field == "retry") {
        if (!value.empty() && value.size() <= 10) {
            bool all_digits = true;
            for (unsigned char c : value) {
                if (c < '0' || c > '9') {
                    all_digits = false;
                    break;
                }
            }
            if (all_digits) {
                std::int64_t parsed = 0;
                auto [ptr, ec] = std::from_chars(value.data(), value.data() + value.size(), parsed);
                if (ec == std::errc{} && ptr == value.data() + value.size()) {
                    retry_ms_ = parsed;
                }
            }
        }
    }
    return WP_OK;
}

wp_status_t SseDecoder::feed(
    const uint8_t *data,
    size_t len,
    bool final_chunk,
    const std::function<int(const SseEvent &)> &on_frame,
    wp_error_t *err
) {
    if (len > 0 && data == nullptr) {
        return set_error(err, WP_ERR_INVALID_ARG, "SSE chunk pointer is null with non-zero length");
    }
    size_t offset = 0;
    if (skip_lf_ && len > 0) {
        skip_lf_ = false;
        if (data[0] == '\n') {
            offset = 1;
        }
    }

    bool stopped = false;
    while (offset < len && !stopped) {
        size_t pos = offset;
        while (pos < len && data[pos] != '\n' && data[pos] != '\r') {
            ++pos;
        }
        if (pos == len) {
            wp_status_t rc = append_pending(data + offset, len - offset, err);
            if (rc != WP_OK) return rc;
            offset = len;
            break;
        }

        const uint8_t *line_ptr = data + offset;
        size_t line_len = pos - offset;
        if (!line_.empty()) {
            wp_status_t rc = append_pending(line_ptr, line_len, err);
            if (rc != WP_OK) return rc;
            rc = feed_line(
                reinterpret_cast<const uint8_t *>(line_.data()),
                line_.size(),
                on_frame,
                stopped,
                err
            );
            line_.clear();
            if (rc != WP_OK) return rc;
        } else {
            wp_status_t rc = feed_line(line_ptr, line_len, on_frame, stopped, err);
            if (rc != WP_OK) return rc;
        }

        if (data[pos] == '\r') {
            if (pos + 1 < len && data[pos + 1] == '\n') {
                offset = pos + 2;
            } else {
                offset = pos + 1;
                if (offset == len) {
                    skip_lf_ = true;
                }
            }
        } else {
            offset = pos + 1;
        }
    }

    if (final_chunk && !stopped) {
        if (!line_.empty()) {
            wp_status_t rc = feed_line(
                reinterpret_cast<const uint8_t *>(line_.data()),
                line_.size(),
                on_frame,
                stopped,
                err
            );
            line_.clear();
            if (rc != WP_OK) return rc;
        }
        if (!stopped) {
            wp_status_t rc = feed_line(nullptr, 0, on_frame, stopped, err);
            if (rc != WP_OK) return rc;
        }
    }
    return WP_OK;
}

}  // namespace wp::core::frames

extern "C" {

void wp_sse_config_init(wp_sse_config_t *cfg) {
    if (cfg == nullptr) return;
    std::memset(cfg, 0, sizeof(*cfg));
    cfg->struct_size = sizeof(wp_sse_config_t);
    cfg->max_event_bytes = 2000000u;
    cfg->max_data_lines = 65536u;
    cfg->strict_utf8 = 0;
}

wp_status_t wp_sse_decoder_create(
    const wp_sse_config_t *cfg,
    const wp_allocator_t *allocator,
    wp_sse_decoder_t **out_decoder,
    wp_error_t *err
) {
    if (out_decoder == nullptr) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "out_decoder must not be null");
    }
    *out_decoder = nullptr;

    wp_sse_config_t effective{};
    wp_sse_config_init(&effective);
    if (cfg != nullptr) {
        if (cfg->struct_size != sizeof(wp_sse_config_t)) {
            return wp::core::set_error(err, WP_ERR_ABI_MISMATCH, "wp_sse_config_t struct_size mismatch");
        }
        effective = *cfg;
    }
    if (effective.max_event_bytes == 0 || effective.max_data_lines == 0) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "SSE frame limits must be positive");
    }

    wp::core::Allocator alloc;
    if (!wp::core::Allocator::from_c(allocator, alloc, err)) {
        return WP_ERR_ABI_MISMATCH;
    }

    void *raw = alloc.allocate(sizeof(wp_sse_decoder_t));
    if (raw == nullptr) {
        return wp::core::set_error(err, WP_ERR_OUT_OF_MEMORY, "Failed to allocate SSE decoder");
    }
    try {
        *out_decoder = new (raw) wp_sse_decoder{
            wp::core::frames::SseDecoder(
                effective.max_event_bytes,
                effective.max_data_lines,
                effective.strict_utf8 != 0
            ),
            alloc,
        };
    } catch (...) {
        alloc.deallocate(raw);
        return wp::core::set_error(err, WP_ERR_OUT_OF_MEMORY, "Failed to construct SSE decoder");
    }
    return WP_OK;
}

wp_status_t wp_sse_decoder_feed(
    wp_sse_decoder_t *decoder,
    wp_bytes_view_t chunk,
    uint8_t final_chunk,
    wp_sse_frame_cb on_frame,
    void *userdata,
    wp_error_t *err
) {
    if (decoder == nullptr) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "decoder must not be null");
    }
    return decoder->impl.feed(
        chunk.data,
        chunk.len,
        final_chunk != 0,
        [&](const wp::core::frames::SseEvent &ev) -> int {
            if (on_frame == nullptr) return 0;
            wp_sse_frame_t frame{};
            frame.data = wp_str_view_t{ev.data.data(), ev.data.size()};
            frame.event = wp_str_view_t{ev.event.data(), ev.event.size()};
            if (ev.id.has_value()) {
                frame.has_id = 1;
                frame.id = wp_str_view_t{ev.id->data(), ev.id->size()};
            }
            if (ev.retry_ms.has_value()) {
                frame.has_retry = 1;
                frame.retry_ms = *ev.retry_ms;
            }
            return on_frame(&frame, userdata);
        },
        err
    );
}

void wp_sse_decoder_destroy(wp_sse_decoder_t *decoder) {
    if (decoder == nullptr) return;
    wp::core::Allocator alloc = decoder->allocator;
    decoder->~wp_sse_decoder();
    alloc.deallocate(decoder);
}

}  // extern "C"
