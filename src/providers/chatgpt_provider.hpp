#ifndef WEBAIPROVIDER_CORE_PROVIDERS_CHATGPT_PROVIDER_HPP
#define WEBAIPROVIDER_CORE_PROVIDERS_CHATGPT_PROVIDER_HPP

#include <map>
#include <mutex>
#include <optional>
#include <string>

#include "providers/common.hpp"
#include "providers/provider_engine.hpp"
#include "sentinel/sentinel_vm.hpp"

namespace wp::core::providers {

class ChatGPTProviderEngine final : public ProviderEngine {
public:
    ChatGPTProviderEngine(
        std::string origin,
        std::map<std::string, std::string> cookies,
        wp_transport_t *transport
    );

    [[nodiscard]] wp_provider_type_t provider_type() const noexcept override {
        return WP_PROVIDER_CHATGPT;
    }

    wp_status_t open(wp_error_t *err) override;
    wp_status_t close(wp_error_t *err) override;

    wp_status_t send_stream(
        const wp_chat_send_options_t *opts,
        wp_stream_event_cb on_event,
        void *userdata,
        wp_timing_snapshot_t *out_timing,
        wp_error_t *err
    ) override;

    wp_status_t list_chats(
        std::string_view cursor,
        std::uint32_t limit,
        std::string &out_json,
        wp_error_t *err
    ) override;

    wp_status_t get_chat(
        std::string_view chat_id,
        std::string &out_json,
        wp_error_t *err
    ) override;

    wp_status_t rename_chat(
        std::string_view chat_id,
        std::string_view title,
        wp_error_t *err
    ) override;

    wp_status_t delete_chat(
        std::string_view chat_id,
        wp_error_t *err
    ) override;

    wp_status_t branch_chat(
        std::string_view chat_id,
        std::string_view message_id,
        std::string &out_json,
        wp_error_t *err
    ) override;

    wp_status_t list_models(
        bool force_refresh,
        std::string &out_json,
        wp_error_t *err
    ) override;

    wp_status_t list_projects(
        std::string_view cursor,
        std::uint32_t limit,
        std::string &out_json,
        wp_error_t *err
    ) override;
    wp_status_t get_project(
        std::string_view project_id, std::string &out_json, wp_error_t *err
    ) override;
    wp_status_t create_project(
        std::string_view name,
        std::string_view instructions,
        std::string &out_json,
        wp_error_t *err
    ) override;
    wp_status_t update_project(
        std::string_view project_id,
        std::string_view name,
        std::string_view instructions,
        std::string &out_json,
        wp_error_t *err
    ) override;
    wp_status_t delete_project(std::string_view project_id, wp_error_t *err) override;
    wp_status_t move_chat_to_project(
        std::string_view chat_id, std::string_view project_id, wp_error_t *err
    ) override;
    wp_status_t list_project_attachments(
        std::string_view project_id, std::string &out_json, wp_error_t *err
    ) override;
    wp_status_t upload_project_attachment(
        std::string_view project_id,
        std::string_view filename,
        std::string_view mime_type,
        const std::uint8_t *data,
        size_t len,
        std::string &out_json,
        wp_error_t *err
    ) override;
    wp_status_t delete_project_attachment(
        std::string_view project_id, std::string_view attachment_id, wp_error_t *err
    ) override;
    wp_status_t download_resource(
        std::string_view chat_id,
        std::string_view resource_uri,
        std::vector<std::uint8_t> &out_bytes,
        std::string &out_mime_type,
        wp_error_t *err
    ) override;

    wp_status_t audio_limits(std::string &out_json, wp_error_t *err) override;
    wp_status_t research_cancel(std::string_view session_id, wp_error_t *err) override;
    wp_status_t verify_account(std::string &out_json, wp_error_t *err) override;
    wp_status_t list_project_chats(
        std::string_view project_id,
        std::uint32_t limit,
        std::string_view cursor,
        std::string &out_json,
        wp_error_t *err
    ) override;
    wp_status_t project_options(std::string &out_json, wp_error_t *err) override;
    wp_status_t research_start(
        std::string_view prompt,
        std::string_view chat_id,
        std::string_view model_id,
        std::string &out_json,
        wp_error_t *err
    ) override;
    wp_status_t research_approve(
        std::string_view session_id,
        std::string_view chat_id,
        std::string &out_json,
        wp_error_t *err
    ) override;
    wp_status_t research_poll(
        std::string_view session_id,
        std::string_view chat_id,
        std::string &out_json,
        wp_error_t *err
    ) override;
    wp_status_t speech_auth_context(
        wp::core::audio::SpeechAuthContext &out, wp_error_t *err
    ) override;

private:
    struct BranchTarget {
        std::string conversation_id;
        std::string message_id;
        std::string preview_id;
    };

    std::vector<std::pair<std::string, std::string>> auth_headers(bool sse = false) const;
    wp_status_t upload_backend_file(
        std::string_view filename,
        std::string_view mime_type,
        std::string_view project_id,
        const std::uint8_t *data,
        size_t len,
        wp_cancel_token_t *cancel,
        bool allow_404_fallback,
        std::string &out_file_id,
        bool &out_fallback_404,
        wp_error_t *err
    );

    std::string origin_;
    std::map<std::string, std::string> cookies_;
    TransportGuard transport_;
    mutable std::mutex mu_;
    std::string access_token_;
    std::optional<BranchTarget> pending_branch_;
    mutable std::mutex sentinel_mu_;
    std::unique_ptr<wp::core::sentinel::SentinelRuntime> sentinel_;

    ModelCatalog catalog_;
};

}  // namespace wp::core::providers

#endif  // WEBAIPROVIDER_CORE_PROVIDERS_CHATGPT_PROVIDER_HPP
