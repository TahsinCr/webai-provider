#ifndef WEBAIPROVIDER_CORE_AUDIO_SPEECH_ENGINES_HPP
#define WEBAIPROVIDER_CORE_AUDIO_SPEECH_ENGINES_HPP

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "async/reactor.hpp"
#include "async/task.hpp"
#include "audio/audio_pcm.hpp"
#include "webaiprovider/errors.h"
#include "webaiprovider/transport.h"
#include "webaiprovider/types.h"
#include "webaiprovider/webaiprovider.h"

namespace wp::core::audio {

struct SpeechAuthContext {
    wp_provider_type_t provider = WP_PROVIDER_UNKNOWN;
    std::string origin;
    std::string access_token;
    std::string organization_uuid;
    std::string speech_api_key;
    std::string auth_user = "0";
    std::string language = "en-US";
    std::map<std::string, std::string> cookies;
    wp_transport_config_t transport_cfg{};
    wp_transport_t *transport = nullptr;  // optional existing transport for HTTP (Gemini)
};

class AudioStreamSession : public std::enable_shared_from_this<AudioStreamSession> {
public:
    virtual ~AudioStreamSession() = default;

    // Single-implementation C++20 coroutine surface:
    virtual async::Task<wp_status_t> open_async(wp_error_t *err) = 0;
    virtual async::Task<wp_status_t> push_async(
        std::vector<std::uint8_t> bytes, wp_error_t *err
    ) = 0;
    virtual async::Task<wp_status_t> finish_async(
        std::string &out_result_json, wp_error_t *err
    ) = 0;
    virtual async::Task<wp_status_t> cancel_async(wp_error_t *err) = 0;
    virtual void request_stop() noexcept {}

    // Synchronous convenience wrappers (provided via SyncAudioStreamSession or blocking helpers):
    virtual wp_status_t open(wp_error_t *err) {
        return async::drive_blocking(open_async(err));
    }
    virtual wp_status_t push(const std::uint8_t *bytes, std::size_t len, wp_error_t *err) {
        std::vector<std::uint8_t> buf;
        if (bytes != nullptr && len > 0) buf.assign(bytes, bytes + len);
        return async::drive_blocking(push_async(std::move(buf), err));
    }
    virtual wp_status_t finish(std::string &out_result_json, wp_error_t *err) {
        return async::drive_blocking(finish_async(out_result_json, err));
    }
    virtual wp_status_t cancel(wp_error_t *err) {
        return async::drive_blocking(cancel_async(err));
    }
};

std::string provider_audio_limits_json(wp_provider_type_t provider);

std::shared_ptr<AudioStreamSession> create_unopened_speech_session(
    const SpeechAuthContext &auth,
    const wp_audio_config_t *config,
    wp_audio_event_fn on_event,
    void *user_data,
    wp_cancel_token_t *cancel,
    wp_error_t *err
);

std::unique_ptr<AudioStreamSession> create_speech_session(
    const SpeechAuthContext &auth,
    const wp_audio_config_t *config,
    wp_audio_event_fn on_event,
    void *user_data,
    wp_cancel_token_t *cancel,
    wp_error_t *err
);

async::Task<wp_status_t> transcribe_audio_bytes_async(
    SpeechAuthContext auth,
    std::vector<std::uint8_t> audio_bytes,
    wp_audio_config_t config,
    wp_audio_event_fn on_event,
    void *user_data,
    wp_cancel_token_t *cancel,
    std::string &out_result_json,
    wp_error_t *err
);

wp_status_t transcribe_audio_bytes(
    const SpeechAuthContext &auth,
    const std::uint8_t *audio_bytes,
    std::size_t audio_len,
    const wp_audio_config_t *config,
    wp_audio_event_fn on_event,
    void *user_data,
    wp_cancel_token_t *cancel,
    std::string &out_result_json,
    wp_error_t *err
);

}  // namespace wp::core::audio

#endif  // WEBAIPROVIDER_CORE_AUDIO_SPEECH_ENGINES_HPP
