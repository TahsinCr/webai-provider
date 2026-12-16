#ifndef WEBAIPROVIDER_CORE_AUDIO_PCM_HPP
#define WEBAIPROVIDER_CORE_AUDIO_PCM_HPP

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "webaiprovider/errors.h"
#include "webaiprovider/types.h"

namespace wp::core::audio {

struct AudioInfo {
    wp_audio_format_t format = WP_AUDIO_PCM16;
    std::size_t size_bytes = 0;
    std::uint32_t sample_rate_hz = 0;
    std::uint16_t channels = 0;
    std::uint16_t sample_width = 0;
    std::optional<double> duration_seconds;
};

wp_audio_format_t detect_audio_format(
    const std::uint8_t *data,
    std::size_t len,
    std::string_view filename = {},
    wp_audio_format_t hint = WP_AUDIO_PCM16,
    bool has_explicit_hint = false
);

std::optional<AudioInfo> inspect_audio_bytes(
    const std::uint8_t *data,
    std::size_t len,
    std::string_view filename = {},
    wp_audio_format_t hint = WP_AUDIO_PCM16,
    bool has_explicit_hint = false,
    std::uint32_t sample_rate_hz = 0,
    std::uint16_t channels = 0,
    wp_error_t *err = nullptr
);

bool extract_wav_pcm16(
    const std::uint8_t *data,
    std::size_t len,
    std::vector<std::uint8_t> &out_pcm,
    std::uint32_t &out_sample_rate,
    std::uint16_t &out_channels,
    wp_error_t *err = nullptr
);

bool downmix_pcm16_to_mono(
    const std::uint8_t *pcm,
    std::size_t len,
    std::uint16_t channels,
    std::vector<std::uint8_t> &out_mono,
    wp_error_t *err = nullptr
);

bool resample_pcm16(
    const std::uint8_t *pcm,
    std::size_t len,
    std::uint32_t src_rate,
    std::uint32_t dst_rate,
    std::vector<std::uint8_t> &out_pcm,
    wp_error_t *err = nullptr
);

bool prepare_pcm16(
    const std::uint8_t *data,
    std::size_t len,
    wp_audio_format_t detected_format,
    std::uint32_t input_sample_rate,
    std::uint16_t input_channels,
    std::uint32_t target_sample_rate,
    std::uint16_t target_channels,
    std::uint32_t default_sample_rate,
    std::vector<std::uint8_t> &out_pcm,
    std::uint32_t &out_sample_rate,
    std::uint16_t &out_channels,
    wp_error_t *err = nullptr
);

std::vector<std::uint8_t> encode_wav_pcm16(
    const std::uint8_t *pcm,
    std::size_t len,
    std::uint32_t sample_rate = 16000,
    std::uint16_t channels = 1
);

std::vector<std::uint8_t> streaming_wav_header(
    std::uint32_t sample_rate = 16000,
    std::uint16_t channels = 1
);

const char *audio_format_name(wp_audio_format_t fmt) noexcept;

}  // namespace wp::core::audio

#endif  // WEBAIPROVIDER_CORE_AUDIO_PCM_HPP
