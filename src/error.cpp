#include "error.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace wp::core {

wp_status_t set_error(
    wp_error_t *err,
    wp_status_t status,
    std::string_view message,
    std::string_view provider,
    std::uint32_t http_status,
    std::int64_t retry_after_ms,
    wp_tristate_t message_submitted,
    wp_capability_t capability,
    bool fatal
) noexcept {
    if (err == nullptr) {
        return status;
    }
    if (err->struct_size == 0) {
        err->struct_size = sizeof(wp_error_t);
    }
    wp_error_reset(err);

    err->status = status;
    err->http_status = http_status;
    err->retry_after_ms = retry_after_ms;
    err->message_submitted = message_submitted;
    err->capability = static_cast<uint32_t>(capability);
    err->fatal = fatal ? 1 : 0;

    const char *canonical = wp_status_code_name(status);
    std::size_t code_len = std::min(std::strlen(canonical), sizeof(err->code) - 1);
    std::memcpy(err->code, canonical, code_len);
    err->code[code_len] = '\0';

    if (!provider.empty()) {
        std::size_t prov_len = std::min(provider.size(), sizeof(err->provider) - 1);
        std::memcpy(err->provider, provider.data(), prov_len);
        err->provider[prov_len] = '\0';
    }

    if (!message.empty()) {
        char *buf = static_cast<char *>(std::malloc(message.size() + 1));
        if (buf != nullptr) {
            std::memcpy(buf, message.data(), message.size());
            buf[message.size()] = '\0';
            err->message = buf;
            err->message_len = message.size();
            err->alloc_ctx_ = nullptr;
            err->free_fn_ = nullptr;
        }
    }
    return status;
}

}  // namespace wp::core

extern "C" {

void wp_error_init(wp_error_t *err) {
    if (err == nullptr) return;
    std::memset(err, 0, sizeof(*err));
    err->struct_size = sizeof(wp_error_t);
    err->retry_after_ms = -1;
    err->message_submitted = WP_TRISTATE_UNKNOWN;
    err->fatal = 1;
}

void wp_error_reset(wp_error_t *err) {
    if (err == nullptr) return;
    if (err->message != nullptr) {
        if (err->free_fn_ != nullptr) {
            err->free_fn_(err->alloc_ctx_, err->message);
        } else {
            std::free(err->message);
        }
    }
    uint32_t preserved_size = err->struct_size == 0 ? sizeof(wp_error_t) : err->struct_size;
    std::memset(err, 0, sizeof(*err));
    err->struct_size = preserved_size;
    err->retry_after_ms = -1;
    err->message_submitted = WP_TRISTATE_UNKNOWN;
    err->fatal = 1;
}

const char *wp_status_code_name(wp_status_t status) {
    switch (status) {
        case WP_OK:
            return "ok";
        case WP_ERR_INVALID_ARG:
            return "invalid_argument";
        case WP_ERR_OUT_OF_MEMORY:
            return "out_of_memory";
        case WP_ERR_BUFFER_TOO_SMALL:
            return "buffer_too_small";
        case WP_ERR_ABI_MISMATCH:
            return "abi_mismatch";
        case WP_ERR_INVALID_STATE:
            return "invalid_state";
        case WP_ERR_CONFIGURATION:
            return "configuration_error";
        case WP_ERR_CANCELLED:
            return "operation_cancelled";
        case WP_ERR_UNSUPPORTED_OPERATION:
            return "unsupported_operation";
        case WP_ERR_AMBIGUOUS_MATCH:
            return "ambiguous_match";
        case WP_ERR_TIMEOUT:
            return "timeout";
        case WP_ERR_PROVIDER:
            return "provider_error";
        case WP_ERR_REQUEST_NOT_SENT:
            return "request_not_sent";
        case WP_ERR_STREAM:
            return "stream_error";
        case WP_ERR_FRAME_DECODE:
            return "frame_decode_error";
        case WP_ERR_REMOTE_NOT_FOUND:
            return "remote_not_found";
        case WP_ERR_COMPATIBILITY:
            return "compatibility_error";
        case WP_ERR_AUTH:
            return "authentication_error";
        case WP_ERR_ACCOUNT_PAUSED:
            return "account_paused";
        case WP_ERR_FEATURE_UNAVAILABLE:
            return "feature_unavailable";
        case WP_ERR_RATE_LIMITED:
            return "rate_limited";
        case WP_ERR_CHAT_RATE_LIMIT:
            return "chat_rate_limit";
        case WP_ERR_PROMPT_TOO_LONG:
            return "prompt_too_long";
        case WP_ERR_CONTENT:
            return "content_error";
        case WP_ERR_AUDIO_VALIDATION:
            return "audio_validation_error";
        case WP_ERR_TRANSCRIPTION:
            return "transcription_error";
        case WP_ERR_PROFILE:
            return "profile_error";
        case WP_ERR_PROFILE_NOT_FOUND:
            return "profile_not_found";
        case WP_ERR_PROFILE_SESSION_NOT_FOUND:
            return "profile_session_not_found";
        case WP_ERR_PROFILE_DEPENDENCY:
            return "profile_dependency_missing";
        case WP_ERR_PROFILE_PERMISSION:
            return "profile_permission_denied";
        case WP_ERR_PROFILE_DATABASE:
            return "profile_database_error";
        case WP_ERR_PROFILE_KEYRING:
            return "profile_keyring_error";
        case WP_ERR_PROFILE_DECRYPTION:
            return "profile_decryption_error";
        case WP_ERR_PROFILE_TIMEOUT:
            return "profile_timeout";
        case WP_ERR_PROFILE_INVALID_RESULT:
            return "profile_invalid_result";
    }
    return "unknown_error";
}

}  // extern "C"
