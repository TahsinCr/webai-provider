#ifndef WEBAIPROVIDER_CORE_PROVIDERS_PROVIDER_ENGINE_HPP
#define WEBAIPROVIDER_CORE_PROVIDERS_PROVIDER_ENGINE_HPP

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "core/audio/speech_engines.hpp"
#include "webaiprovider/webaiprovider.h"

namespace wp::core::providers {

class ProviderEngine {
public:
    virtual ~ProviderEngine() = default;

    [[nodiscard]] virtual wp_provider_type_t provider_type() const noexcept = 0;

    virtual wp_status_t open(wp_error_t *err) = 0;
    virtual wp_status_t close(wp_error_t *err) = 0;

    virtual wp_status_t send_stream(
        const wp_chat_send_options_t *opts,
        wp_stream_event_cb on_event,
        void *userdata,
        wp_timing_snapshot_t *out_timing,
        wp_error_t *err
    ) = 0;

    virtual wp_status_t list_chats(
        std::string_view cursor,
        std::uint32_t limit,
        std::string &out_json,
        wp_error_t *err
    ) = 0;

    virtual wp_status_t get_chat(
        std::string_view chat_id,
        std::string &out_json,
        wp_error_t *err
    ) = 0;

    virtual wp_status_t rename_chat(
        std::string_view chat_id,
        std::string_view title,
        wp_error_t *err
    ) = 0;

    virtual wp_status_t delete_chat(
        std::string_view chat_id,
        wp_error_t *err
    ) = 0;

    virtual wp_status_t branch_chat(
        std::string_view chat_id,
        std::string_view message_id,
        std::string &out_json,
        wp_error_t *err
    ) {
        (void)chat_id;
        (void)message_id;
        (void)out_json;
        (void)err;
        return WP_ERR_FEATURE_UNAVAILABLE;
    }

    virtual wp_status_t list_models(
        bool force_refresh,
        std::string &out_json,
        wp_error_t *err
    ) = 0;

    virtual wp_status_t list_projects(
        std::string_view cursor,
        std::uint32_t limit,
        std::string &out_json,
        wp_error_t *err
    ) = 0;

    virtual wp_status_t get_project(
        std::string_view project_id,
        std::string &out_json,
        wp_error_t *err
    ) {
        (void)project_id;
        (void)out_json;
        (void)err;
        return WP_ERR_FEATURE_UNAVAILABLE;
    }

    virtual wp_status_t create_project(
        std::string_view name,
        std::string_view instructions,
        std::string &out_json,
        wp_error_t *err
    ) {
        (void)name;
        (void)instructions;
        (void)out_json;
        (void)err;
        return WP_ERR_FEATURE_UNAVAILABLE;
    }

    virtual wp_status_t update_project(
        std::string_view project_id,
        std::string_view name,
        std::string_view instructions,
        std::string &out_json,
        wp_error_t *err
    ) {
        (void)project_id;
        (void)name;
        (void)instructions;
        (void)out_json;
        (void)err;
        return WP_ERR_FEATURE_UNAVAILABLE;
    }

    virtual wp_status_t delete_project(
        std::string_view project_id,
        wp_error_t *err
    ) {
        (void)project_id;
        (void)err;
        return WP_ERR_FEATURE_UNAVAILABLE;
    }

    virtual wp_status_t move_chat_to_project(
        std::string_view chat_id,
        std::string_view project_id,
        wp_error_t *err
    ) {
        (void)chat_id;
        (void)project_id;
        (void)err;
        return WP_ERR_FEATURE_UNAVAILABLE;
    }

    virtual wp_status_t list_project_attachments(
        std::string_view project_id,
        std::string &out_json,
        wp_error_t *err
    ) {
        (void)project_id;
        (void)out_json;
        (void)err;
        return WP_ERR_FEATURE_UNAVAILABLE;
    }

    virtual wp_status_t upload_project_attachment(
        std::string_view project_id,
        std::string_view filename,
        std::string_view mime_type,
        const std::uint8_t *data,
        size_t len,
        std::string &out_json,
        wp_error_t *err
    ) {
        (void)project_id;
        (void)filename;
        (void)mime_type;
        (void)data;
        (void)len;
        (void)out_json;
        (void)err;
        return WP_ERR_FEATURE_UNAVAILABLE;
    }

    virtual wp_status_t delete_project_attachment(
        std::string_view project_id,
        std::string_view attachment_id,
        wp_error_t *err
    ) {
        (void)project_id;
        (void)attachment_id;
        (void)err;
        return WP_ERR_FEATURE_UNAVAILABLE;
    }

    virtual wp_status_t download_resource(
        std::string_view chat_id,
        std::string_view resource_uri,
        std::vector<std::uint8_t> &out_bytes,
        std::string &out_mime_type,
        wp_error_t *err
    ) {
        (void)chat_id;
        (void)resource_uri;
        (void)out_bytes;
        (void)out_mime_type;
        (void)err;
        return WP_ERR_FEATURE_UNAVAILABLE;
    }

    virtual wp_status_t audio_limits(
        std::string &out_json,
        wp_error_t *err
    ) = 0;

    virtual wp_status_t research_cancel(
        std::string_view session_id,
        wp_error_t *err
    ) {
        (void)session_id;
        (void)err;
        return WP_ERR_FEATURE_UNAVAILABLE;
    }

    virtual wp_status_t verify_account(
        std::string &out_json,
        wp_error_t *err
    ) {
        (void)out_json;
        (void)err;
        return WP_ERR_FEATURE_UNAVAILABLE;
    }

    virtual wp_status_t prepare_chat(
        std::string_view chat_id,
        std::string &out_json,
        wp_error_t *err
    ) {
        return get_chat(chat_id, out_json, err);
    }

    virtual wp_status_t list_project_chats(
        std::string_view project_id,
        std::uint32_t limit,
        std::string_view cursor,
        std::string &out_json,
        wp_error_t *err
    ) {
        (void)project_id;
        (void)limit;
        (void)cursor;
        (void)out_json;
        (void)err;
        return WP_ERR_FEATURE_UNAVAILABLE;
    }

    virtual wp_status_t project_options(
        std::string &out_json,
        wp_error_t *err
    ) {
        (void)out_json;
        (void)err;
        return WP_ERR_FEATURE_UNAVAILABLE;
    }

    virtual wp_status_t research_start(
        std::string_view prompt,
        std::string_view chat_id,
        std::string_view model_id,
        std::string &out_json,
        wp_error_t *err
    ) {
        (void)prompt;
        (void)chat_id;
        (void)model_id;
        (void)out_json;
        (void)err;
        return WP_ERR_FEATURE_UNAVAILABLE;
    }

    virtual wp_status_t research_approve(
        std::string_view session_id,
        std::string_view chat_id,
        std::string &out_json,
        wp_error_t *err
    ) {
        (void)session_id;
        (void)chat_id;
        (void)out_json;
        (void)err;
        return WP_ERR_FEATURE_UNAVAILABLE;
    }

    virtual wp_status_t research_poll(
        std::string_view session_id,
        std::string_view chat_id,
        std::string &out_json,
        wp_error_t *err
    ) {
        (void)session_id;
        (void)chat_id;
        (void)out_json;
        (void)err;
        return WP_ERR_FEATURE_UNAVAILABLE;
    }

    virtual wp_status_t speech_auth_context(
        wp::core::audio::SpeechAuthContext &out,
        wp_error_t *err
    ) {
        (void)out;
        (void)err;
        return WP_ERR_UNSUPPORTED_OPERATION;
    }
};

std::unique_ptr<ProviderEngine> create_provider_engine(
    wp_provider_type_t provider,
    std::string origin,
    const std::map<std::string, std::string> &cookies,
    const wp_transport_config_t &transport_cfg,
    const wp_transport_vtable_t *custom_transport,
    wp_error_t *err
);

}  // namespace wp::core::providers

#endif  // WEBAIPROVIDER_CORE_PROVIDERS_PROVIDER_ENGINE_HPP
