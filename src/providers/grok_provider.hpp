#ifndef WEBAIPROVIDER_CORE_PROVIDERS_GROK_PROVIDER_HPP
#define WEBAIPROVIDER_CORE_PROVIDERS_GROK_PROVIDER_HPP

#include <chrono>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>

#include "concurrency/bounded_cache.hpp"
#include "providers/common.hpp"
#include "providers/provider_engine.hpp"

namespace wp::core::providers {

// Incremental markup filter stripping <xai:tool_usage_card>...</xai:tool_usage_card> and <grok:render>...</grok:render>.
class GrokTextFilter {
public:
    std::string feed(std::string_view text, bool final = false);

private:
    static size_t safe_end(std::string_view text) noexcept;
    static std::ptrdiff_t find_tag_end(std::string_view text) noexcept;
    std::string visible_piece(std::string_view s);

    std::string pending_;
    bool inside_tool_card_ = false;
    bool started_ = false;
};

class GrokProviderEngine final : public ProviderEngine {
public:
    GrokProviderEngine(
        std::string origin,
        std::map<std::string, std::string> cookies,
        wp_transport_t *transport
    );

    [[nodiscard]] wp_provider_type_t provider_type() const noexcept override {
        return WP_PROVIDER_GROK;
    }

    async::Task<wp_status_t> open_async(wp_error_t *err) override;
    async::Task<wp_status_t> close_async(wp_error_t *err) override;

    async::Task<wp_status_t> send_stream_async(
        const wp_chat_send_options_t *opts,
        wp_stream_event_cb on_event,
        transport::BackpressureController *bp,
        void *userdata,
        wp_timing_snapshot_t *out_timing,
        wp_error_t *err
    ) override;

    async::Task<wp_status_t> list_chats_async(
        std::string cursor,
        std::uint32_t limit,
        std::string &out_json,
        wp_error_t *err
    ) override;

    async::Task<wp_status_t> get_chat_async(
        std::string chat_id,
        std::string &out_json,
        wp_error_t *err
    ) override;

    async::Task<wp_status_t> rename_chat_async(
        std::string chat_id,
        std::string title,
        wp_error_t *err
    ) override;

    async::Task<wp_status_t> delete_chat_async(std::string chat_id, wp_error_t *err) override;

    async::Task<wp_status_t> list_models_async(
        bool force_refresh,
        std::string &out_json,
        wp_error_t *err
    ) override;

    async::Task<wp_status_t> list_projects_async(
        std::string cursor,
        std::uint32_t limit,
        std::string &out_json,
        wp_error_t *err
    ) override;
    async::Task<wp_status_t> get_project_async(
        std::string project_id, std::string &out_json, wp_error_t *err
    ) override;
    async::Task<wp_status_t> create_project_async(
        std::string name,
        std::string instructions,
        std::string &out_json,
        wp_error_t *err
    ) override;
    async::Task<wp_status_t> update_project_async(
        std::string project_id,
        std::string name,
        std::string instructions,
        std::string &out_json,
        wp_error_t *err
    ) override;
    async::Task<wp_status_t> delete_project_async(std::string project_id, wp_error_t *err) override;
    async::Task<wp_status_t> move_chat_to_project_async(
        std::string chat_id, std::string project_id, wp_error_t *err
    ) override;
    async::Task<wp_status_t> list_project_attachments_async(
        std::string project_id, std::string &out_json, wp_error_t *err
    ) override;
    async::Task<wp_status_t> upload_project_attachment_async(
        std::string project_id,
        std::string filename,
        std::string mime_type,
        std::vector<std::uint8_t> data,
        std::string &out_json,
        wp_error_t *err
    ) override;
    async::Task<wp_status_t> delete_project_attachment_async(
        std::string project_id, std::string attachment_id, wp_error_t *err
    ) override;
    async::Task<wp_status_t> download_resource_async(
        std::string chat_id,
        std::string resource_uri,
        std::vector<std::uint8_t> &out_bytes,
        std::string &out_mime_type,
        wp_error_t *err
    ) override;

    wp_status_t audio_limits(std::string &out_json, wp_error_t *err) override;
    async::Task<wp_status_t> verify_account_async(std::string &out_json, wp_error_t *err) override;
    async::Task<wp_status_t> list_project_chats_async(
        std::string project_id,
        std::uint32_t limit,
        std::string cursor,
        std::string &out_json,
        wp_error_t *err
    ) override;
    async::Task<wp_status_t> project_options_async(std::string &out_json, wp_error_t *err) override;
    wp_status_t speech_auth_context(
        wp::core::audio::SpeechAuthContext &out, wp_error_t *err
    ) override;

private:
    struct ModeSpec {
        std::string model_mode;
        std::string model_name;
    };

    std::vector<std::pair<std::string, std::string>> default_headers(bool stream = false) const;
    void resolve_model_spec(
        std::string_view requested,
        std::string &out_mode,
        std::string &out_name
    ) const;

    std::string origin_;
    std::map<std::string, std::string> cookies_;
    TransportGuard transport_;
    wp::core::concurrency::BoundedCache<std::string, std::string> continuations_;
    mutable std::mutex models_mu_;
    std::string cached_models_json_;
    std::string default_model_id_;
    std::unordered_map<std::string, ModeSpec> mode_specs_;
    std::chrono::steady_clock::time_point models_expiry_{};
};

}  // namespace wp::core::providers

#endif  // WEBAIPROVIDER_CORE_PROVIDERS_GROK_PROVIDER_HPP
