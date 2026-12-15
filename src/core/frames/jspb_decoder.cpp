#include "core/frames/jspb_decoder.hpp"

#include <algorithm>
#include <charconv>
#include <cstring>

#include "core/error.hpp"

namespace wp::core::frames {

namespace {

bool is_ascii_ws(unsigned char c) noexcept {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
}

// In ASCII runs every byte is exactly one UTF-16 unit. memcpy permits unaligned reads.
size_t ascii_run(const uint8_t *data, size_t size) noexcept {
    size_t pos = 0;
    while (size - pos >= sizeof(uint64_t)) {
        uint64_t block;
        std::memcpy(&block, data + pos, sizeof(block));
        if (block & 0x8080808080808080ULL) break;
        pos += sizeof(block);
    }
    while (pos < size && data[pos] < 0x80) ++pos;
    return pos;
}

size_t expected_utf8_len(unsigned char b0) noexcept {
    if ((b0 & 0xE0) == 0xC0) return 2;
    if ((b0 & 0xF0) == 0xE0) return 3;
    if ((b0 & 0xF8) == 0xF0) return 4;
    return 0;
}

bool validate_utf8_sequence(const uint8_t *p, size_t seq_len) noexcept {
    uint32_t cp = 0;
    uint32_t min_cp = 0;
    if (seq_len == 2) {
        cp = p[0] & 0x1F;
        min_cp = 0x80;
    } else if (seq_len == 3) {
        cp = p[0] & 0x0F;
        min_cp = 0x800;
    } else if (seq_len == 4) {
        cp = p[0] & 0x07;
        min_cp = 0x10000;
    } else {
        return false;
    }
    for (size_t i = 1; i < seq_len; ++i) {
        if ((p[i] & 0xC0) != 0x80) return false;
        cp = (cp << 6) | (p[i] & 0x3F);
    }
    if (cp < min_cp || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
        return false;
    }
    return true;
}

bool contains_non_ws(std::string_view s) noexcept {
    for (unsigned char c : s) {
        if (!is_ascii_ws(c)) return true;
    }
    return false;
}

}  // namespace

JspbDecoder::JspbDecoder(
    std::string prefix,
    size_t max_frame_units,
    bool length_includes_separator
)
    : prefix_(std::move(prefix)),
      max_frame_units_(max_frame_units),
      length_includes_separator_(length_includes_separator) {}

wp_status_t JspbDecoder::decode_utf8_incremental(
    const uint8_t *data,
    size_t len,
    bool final_chunk,
    wp_error_t *err
) {
    std::string combined;
    const uint8_t *ptr = data;
    size_t total = len;
    if (!utf8_carry_.empty()) {
        combined.reserve(utf8_carry_.size() + len);
        combined.append(utf8_carry_);
        if (len > 0) {
            combined.append(reinterpret_cast<const char *>(data), len);
        }
        utf8_carry_.clear();
        ptr = reinterpret_cast<const uint8_t *>(combined.data());
        total = combined.size();
    }

    size_t i = 0;
    while (i < total) {
        if (ptr[i] < 0x80) {
            i += ascii_run(ptr + i, total - i);
            continue;
        }
        size_t seq_len = expected_utf8_len(ptr[i]);
        if (seq_len == 0) {
            return set_error(err, WP_ERR_FRAME_DECODE, "JSPB stream contains invalid UTF-8");
        }
        if (i + seq_len > total) {
            if (final_chunk) {
                return set_error(err, WP_ERR_FRAME_DECODE, "JSPB stream contains invalid UTF-8");
            }
            // Validate partial continuation bytes seen so far before saving carry.
            for (size_t k = i + 1; k < total; ++k) {
                if ((ptr[k] & 0xC0) != 0x80) {
                    return set_error(err, WP_ERR_FRAME_DECODE, "JSPB stream contains invalid UTF-8");
                }
            }
            utf8_carry_.assign(reinterpret_cast<const char *>(ptr + i), total - i);
            break;
        }
        if (!validate_utf8_sequence(ptr + i, seq_len)) {
            return set_error(err, WP_ERR_FRAME_DECODE, "JSPB stream contains invalid UTF-8");
        }
        i += seq_len;
    }

    if (i) pending_.append(reinterpret_cast<const char *>(ptr), i);
    return WP_OK;
}

void JspbDecoder::strip_prefix() {
    if (prefix_checked_) return;
    if (prefix_.empty()) {
        prefix_checked_ = true;
        return;
    }
    if (pending_.size() < prefix_.size()) {
        if (prefix_.compare(0, pending_.size(), pending_) == 0) {
            return;
        }
        prefix_checked_ = true;
        return;
    }
    if (pending_.compare(0, prefix_.size(), prefix_) == 0) {
        pending_.erase(0, prefix_.size());
    }
    prefix_checked_ = true;
}

int JspbDecoder::read_length_marker(std::string_view &pending, wp_error_t *err) {
    if (!prefix_checked_) return 0;
    while (!pending.empty() && is_ascii_ws(pending.front())) pending.remove_prefix(1);
    if (pending.empty()) return 0;

    if (pending[0] < '0' || pending[0] > '9') {
        set_error(err, WP_ERR_FRAME_DECODE, "JSPB stream frame length field is invalid");
        return -1;
    }

    size_t i = 0;
    while (i < pending.size() && pending[i] >= '0' && pending[i] <= '9') {
        ++i;
    }
    if (i == pending.size()) {
        if (i <= 10) return 0;
        set_error(err, WP_ERR_FRAME_DECODE, "JSPB stream frame length is invalid");
        return -1;
    }
    if (pending[i] != '\n') {
        set_error(err, WP_ERR_FRAME_DECODE, "JSPB stream frame length field is invalid");
        return -1;
    }
    if (i > 10) {
        set_error(err, WP_ERR_FRAME_DECODE, "JSPB stream frame exceeds the size limit");
        return -1;
    }

    size_t length = 0;
    auto [ptr, ec] = std::from_chars(pending.data(), pending.data() + i, length);
    if (ec != std::errc{} || ptr != pending.data() + i || length == 0 || length > max_frame_units_) {
        set_error(
            err,
            WP_ERR_FRAME_DECODE,
            length == 0 || length > max_frame_units_
                ? "JSPB stream frame exceeds the size limit"
                : "JSPB stream frame length is invalid"
        );
        return -1;
    }

    expected_units_ = length;
    payload_start_ = (i + 1) - (length_includes_separator_ ? 1u : 0u);
    scanned_bytes_ = 0;
    scanned_units_ = 0;
    return 1;
}

int JspbDecoder::scan_payload(std::string_view pending, wp_error_t *err) {
    if (!expected_units_.has_value()) {
        set_error(err, WP_ERR_FRAME_DECODE, "JSPB frame length is missing");
        return -1;
    }
    const size_t expected = *expected_units_;
    size_t pos = payload_start_ + scanned_bytes_;
    const size_t end = pending.size();

    while (scanned_units_ < expected && pos < end) {
        const auto b0 = static_cast<unsigned char>(pending[pos]);
        if (b0 < 0x80) {
            const auto run = ascii_run(reinterpret_cast<const uint8_t *>(pending.data() + pos),
                                       std::min(end - pos, expected - scanned_units_));
            pos += run;
            scanned_units_ += run;
            continue;
        }
        size_t seq_len = expected_utf8_len(b0);
        if (seq_len == 0 || pos + seq_len > end) {
            set_error(err, WP_ERR_FRAME_DECODE, "JSPB stream contains invalid UTF-8");
            return -1;
        }
        size_t units = (seq_len == 4) ? 2u : 1u;
        if (scanned_units_ + units > expected) {
            set_error(err, WP_ERR_FRAME_DECODE, "JSPB stream frame UTF-16 length is invalid");
            return -1;
        }
        pos += seq_len;
        scanned_units_ += units;
    }
    scanned_bytes_ = pos - payload_start_;
    return scanned_units_ == expected ? 1 : 0;
}

void JspbDecoder::reset_frame() noexcept {
    expected_units_.reset();
    payload_start_ = 0;
    scanned_bytes_ = 0;
    scanned_units_ = 0;
}

wp_status_t JspbDecoder::feed(
    const uint8_t *data,
    size_t len,
    bool final_chunk,
    const std::function<int(std::string_view)> &on_frame,
    wp_error_t *err
) {
    if (len > 0 && data == nullptr) {
        return set_error(err, WP_ERR_INVALID_ARG, "JSPB chunk pointer is null with non-zero length");
    }
    wp_status_t utf8_rc = decode_utf8_incremental(data, len, final_chunk, err);
    if (utf8_rc != WP_OK) return utf8_rc;

    strip_prefix();

    // Consume views in place and compact only the incomplete tail once per feed.
    std::string_view pending(pending_);
    bool stopped = false;
    while (!stopped) {
        if (!expected_units_.has_value()) {
            int marker_rc = read_length_marker(pending, err);
            if (marker_rc < 0) return WP_ERR_FRAME_DECODE;
            if (marker_rc == 0) break;
        }
        int scan_rc = scan_payload(pending, err);
        if (scan_rc < 0) return WP_ERR_FRAME_DECODE;
        if (scan_rc == 0) break;

        size_t end = payload_start_ + scanned_bytes_;
        const auto payload = pending.substr(payload_start_, scanned_bytes_);
        pending.remove_prefix(end);
        reset_frame();
        if (on_frame && on_frame(payload) != 0) {
            stopped = true;
        }
    }

    pending_.erase(0, pending_.size() - pending.size());
    if (max_frame_units_ <= (SIZE_MAX - 16) / 4 && pending_.size() > max_frame_units_ * 4 + 16) {
        return set_error(err, WP_ERR_FRAME_DECODE, "JSPB stream frame exceeds the size limit");
    }
    if (final_chunk && !stopped && contains_non_ws(pending_)) {
        return set_error(err, WP_ERR_FRAME_DECODE, "JSPB stream ended with an incomplete frame");
    }
    return WP_OK;
}

}  // namespace wp::core::frames

extern "C" {

void wp_jspb_config_init(wp_jspb_config_t *cfg) {
    if (cfg == nullptr) return;
    std::memset(cfg, 0, sizeof(*cfg));
    cfg->struct_size = sizeof(wp_jspb_config_t);
    cfg->max_frame_units = 8u * 1024u * 1024u;
    cfg->length_includes_separator = 0;
}

wp_status_t wp_jspb_decoder_create(
    const wp_jspb_config_t *cfg,
    const wp_allocator_t *allocator,
    wp_jspb_decoder_t **out_decoder,
    wp_error_t *err
) {
    if (out_decoder == nullptr) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "out_decoder must not be null");
    }
    *out_decoder = nullptr;

    wp_jspb_config_t effective{};
    wp_jspb_config_init(&effective);
    if (cfg != nullptr) {
        if (cfg->struct_size != sizeof(wp_jspb_config_t)) {
            return wp::core::set_error(err, WP_ERR_ABI_MISMATCH, "wp_jspb_config_t struct_size mismatch");
        }
        effective = *cfg;
    }
    if (effective.max_frame_units == 0) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "max_frame_units must be positive");
    }

    wp::core::Allocator alloc;
    if (!wp::core::Allocator::from_c(allocator, alloc, err)) {
        return WP_ERR_ABI_MISMATCH;
    }

    std::string prefix;
    if (effective.prefix.data != nullptr && effective.prefix.len > 0) {
        prefix.assign(effective.prefix.data, effective.prefix.len);
    }

    void *raw = alloc.allocate(sizeof(wp_jspb_decoder_t));
    if (raw == nullptr) {
        return wp::core::set_error(err, WP_ERR_OUT_OF_MEMORY, "Failed to allocate JSPB decoder");
    }
    try {
        *out_decoder = new (raw) wp_jspb_decoder{
            wp::core::frames::JspbDecoder(
                std::move(prefix),
                effective.max_frame_units,
                effective.length_includes_separator != 0
            ),
            alloc,
        };
    } catch (...) {
        alloc.deallocate(raw);
        return wp::core::set_error(err, WP_ERR_OUT_OF_MEMORY, "Failed to construct JSPB decoder");
    }
    return WP_OK;
}

wp_status_t wp_jspb_decoder_feed(
    wp_jspb_decoder_t *decoder,
    wp_bytes_view_t chunk,
    uint8_t final_chunk,
    wp_jspb_frame_cb on_frame,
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
        [&](std::string_view payload) -> int {
            if (on_frame == nullptr) return 0;
            return on_frame(wp_str_view_t{payload.data(), payload.size()}, userdata);
        },
        err
    );
}

void wp_jspb_decoder_destroy(wp_jspb_decoder_t *decoder) {
    if (decoder == nullptr) return;
    wp::core::Allocator alloc = decoder->allocator;
    decoder->~wp_jspb_decoder();
    alloc.deallocate(decoder);
}

}  // extern "C"
