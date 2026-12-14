#ifndef WEBAIPROVIDER_CORE_COMPRESSION_LZ4_CODEC_HPP
#define WEBAIPROVIDER_CORE_COMPRESSION_LZ4_CODEC_HPP

#include <cstddef>
#include <cstdint>
#include <vector>

#include "webaiprovider/errors.h"

namespace wp::core::compression {

wp_status_t lz4_compress_framed(
    const uint8_t *src,
    size_t src_len,
    std::vector<uint8_t> &out,
    wp_error_t *err
);

wp_status_t lz4_decompress_framed(
    const uint8_t *src,
    size_t src_len,
    size_t max_output_bytes,
    std::vector<uint8_t> &out,
    wp_error_t *err
);

}  // namespace wp::core::compression

#endif  // WEBAIPROVIDER_CORE_COMPRESSION_LZ4_CODEC_HPP
