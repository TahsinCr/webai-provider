#include "core/compression/lz4_codec.hpp"

#include <limits>
#include <lz4.h>

#include "core/error.hpp"
#include "core/memory.hpp"
#include "webaiprovider/transport.h"

namespace wp::core::compression {

wp_status_t lz4_compress_framed(
    const uint8_t *src,
    size_t src_len,
    std::vector<uint8_t> &out,
    wp_error_t *err
) {
    out.clear();
    if (src_len > 0 && src == nullptr) {
        return set_error(err, WP_ERR_INVALID_ARG, "Source buffer pointer is null");
    }
    if (src_len > static_cast<size_t>(LZ4_MAX_INPUT_SIZE)) {
        return set_error(err, WP_ERR_CONTENT, "Input exceeds LZ4 maximum frame size");
    }

    const int src_i = static_cast<int>(src_len);
    const int bound = LZ4_compressBound(src_i);
    if (bound < 0) {
        return set_error(err, WP_ERR_CONTENT, "Invalid LZ4 compression bound");
    }

    out.resize(4u + static_cast<size_t>(bound));
    const uint32_t orig_len = static_cast<uint32_t>(src_len);
    out[0] = static_cast<uint8_t>(orig_len & 0xFFu);
    out[1] = static_cast<uint8_t>((orig_len >> 8) & 0xFFu);
    out[2] = static_cast<uint8_t>((orig_len >> 16) & 0xFFu);
    out[3] = static_cast<uint8_t>((orig_len >> 24) & 0xFFu);

    if (src_len == 0) {
        out.resize(4u);
        return WP_OK;
    }

    int written = LZ4_compress_default(
        reinterpret_cast<const char *>(src),
        reinterpret_cast<char *>(out.data() + 4),
        src_i,
        bound
    );
    if (written <= 0) {
        out.clear();
        return set_error(err, WP_ERR_CONTENT, "LZ4 compression failed");
    }
    out.resize(4u + static_cast<size_t>(written));
    return WP_OK;
}

wp_status_t lz4_decompress_framed(
    const uint8_t *src,
    size_t src_len,
    size_t max_output_bytes,
    std::vector<uint8_t> &out,
    wp_error_t *err
) {
    out.clear();
    if (src == nullptr || src_len < 4u) {
        return set_error(err, WP_ERR_CONTENT, "Corrupt LZ4 frame: missing size header");
    }

    const uint32_t orig_len =
        static_cast<uint32_t>(src[0]) |
        (static_cast<uint32_t>(src[1]) << 8) |
        (static_cast<uint32_t>(src[2]) << 16) |
        (static_cast<uint32_t>(src[3]) << 24);

    if (max_output_bytes > 0 && static_cast<size_t>(orig_len) > max_output_bytes) {
        return set_error(err, WP_ERR_CONTENT, "LZ4 uncompressed size exceeds limit");
    }
    if (static_cast<size_t>(orig_len) > static_cast<size_t>(std::numeric_limits<int>::max()) ||
        src_len - 4u > static_cast<size_t>(std::numeric_limits<int>::max())) {
        return set_error(err, WP_ERR_CONTENT, "LZ4 frame length overflow");
    }
    if (orig_len == 0) {
        if (src_len != 4u) {
            return set_error(err, WP_ERR_CONTENT, "Corrupt empty LZ4 frame");
        }
        return WP_OK;
    }

    out.resize(orig_len);
    int decoded = LZ4_decompress_safe(
        reinterpret_cast<const char *>(src + 4),
        reinterpret_cast<char *>(out.data()),
        static_cast<int>(src_len - 4u),
        static_cast<int>(orig_len)
    );
    if (decoded < 0 || static_cast<uint32_t>(decoded) != orig_len) {
        out.clear();
        return set_error(err, WP_ERR_CONTENT, "LZ4 decompression failed or truncated");
    }
    return WP_OK;
}

}  // namespace wp::core::compression

extern "C" {

wp_status_t wp_lz4_compress(
    wp_bytes_view_t src,
    const wp_allocator_t *allocator,
    wp_owned_bytes_t *out_compressed,
    wp_error_t *err
) {
    if (out_compressed == nullptr) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "out_compressed must not be null");
    }
    wp::core::Allocator alloc;
    if (!wp::core::Allocator::from_c(allocator, alloc, err)) {
        return WP_ERR_ABI_MISMATCH;
    }
    std::vector<uint8_t> tmp;
    wp_status_t rc = wp::core::compression::lz4_compress_framed(src.data, src.len, tmp, err);
    if (rc != WP_OK) return rc;
    return alloc.make_owned_bytes(tmp.data(), tmp.size(), out_compressed, err);
}

wp_status_t wp_lz4_decompress(
    wp_bytes_view_t src,
    size_t max_output_bytes,
    const wp_allocator_t *allocator,
    wp_owned_bytes_t *out_plain,
    wp_error_t *err
) {
    if (out_plain == nullptr) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "out_plain must not be null");
    }
    wp::core::Allocator alloc;
    if (!wp::core::Allocator::from_c(allocator, alloc, err)) {
        return WP_ERR_ABI_MISMATCH;
    }
    std::vector<uint8_t> tmp;
    wp_status_t rc =
        wp::core::compression::lz4_decompress_framed(src.data, src.len, max_output_bytes, tmp, err);
    if (rc != WP_OK) return rc;
    if (tmp.empty()) {
        wp_owned_bytes_free(out_plain);
        return WP_OK;
    }
    return alloc.make_owned_bytes(tmp.data(), tmp.size(), out_plain, err);
}

}  // extern "C"
