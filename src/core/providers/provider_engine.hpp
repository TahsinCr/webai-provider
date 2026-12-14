#ifndef WEBAIPROVIDER_CORE_PROVIDERS_PROVIDER_ENGINE_HPP
#define WEBAIPROVIDER_CORE_PROVIDERS_PROVIDER_ENGINE_HPP

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>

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
