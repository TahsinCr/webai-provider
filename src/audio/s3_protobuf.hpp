#ifndef WEBAIPROVIDER_CORE_AUDIO_S3_PROTOBUF_HPP
#define WEBAIPROVIDER_CORE_AUDIO_S3_PROTOBUF_HPP

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "webaiprovider/errors.h"
#include "webaiprovider/types.h"

namespace wp::core::audio {

inline constexpr const char *kGeminiS3Service = "intelligent-dictation";
inline constexpr const char *kGeminiS3AppId = "bard-web-frontend";

struct DecodedS3Response {
    int status = 0;
    std::optional<int> error_code;
    std::string error_message;
    wp_transcription_event_kind_t event_kind = static_cast<wp_transcription_event_kind_t>(0);
    bool has_event = false;
    std::string text;
};

std::string normalize_gemini_language(
    std::string_view language, std::string_view fallback = "en-US"
);

std::optional<std::vector<std::uint8_t>> encode_s3_init_request(
    std::string_view language,
    wp_audio_format_t audio_format = WP_AUDIO_WAV,
    std::uint32_t sample_rate_hz = 16000,
    std::uint16_t channels = 1,
    std::string_view locale = {},
    std::string_view service = kGeminiS3Service,
    std::string_view app_id = kGeminiS3AppId,
    wp_error_t *err = nullptr
);

std::vector<std::uint8_t> encode_s3_audio_chunk(const std::uint8_t *data, std::size_t len);
std::vector<std::uint8_t> encode_s3_end_of_data();

std::optional<DecodedS3Response> decode_s3_response(
    const std::uint8_t *payload, std::size_t len, wp_error_t *err = nullptr
);

std::optional<std::string> build_sapisidhash(
    const std::map<std::string, std::string> &cookies,
    std::string_view origin = "https://gemini.google.com",
    std::optional<std::int64_t> timestamp = std::nullopt
);

class WebChannelFrameDecoder {
public:
    // Feed UTF-8 text chunk and return raw JSON frame strings for each complete WebChannel frame.
    std::vector<std::string> feed(std::string_view chunk);

private:
    std::string buf_;
};

std::optional<std::string> extract_sid_from_webchannel_json(std::string_view frame_json);
std::vector<std::vector<std::uint8_t>> extract_s3_payloads_from_webchannel_json(
    std::string_view frame_json
);

}  // namespace wp::core::audio

#endif  // WEBAIPROVIDER_CORE_AUDIO_S3_PROTOBUF_HPP
