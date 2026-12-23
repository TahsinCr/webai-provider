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

    async::Task<wp_status_t> delete_chat_async(
        std::string chat_id,
        wp_error_t *err
    ) override;

    async::Task<wp_status_t> branch_chat_async(
        std::string chat_id,
        std::string message_id,
        std::string &out_json,
        wp_error_t *err
    ) override;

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
    async::Task<wp_status_t> create_project_with_options_async(
        std::string name,
        std::string instructions,
        bool memory_share,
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
    async::Task<wp_status_t> research_cancel_async(std::string session_id, wp_error_t *err) override;
    async::Task<wp_status_t> verify_account_async(std::string &out_json, wp_error_t *err) override;
    async::Task<wp_status_t> list_project_chats_async(
        std::string project_id,
        std::uint32_t limit,
        std::string cursor,
        std::string &out_json,
        wp_error_t *err
    ) override;
    async::Task<wp_status_t> project_options_async(std::string &out_json, wp_error_t *err) override;
    async::Task<wp_status_t> research_start_async(
        std::string prompt,
        std::string chat_id,
        std::string model_id,
        std::string &out_json,
        wp_error_t *err
    ) override;
    async::Task<wp_status_t> research_approve_async(
        std::string session_id,
        std::string chat_id,
        std::string &out_json,
        wp_error_t *err
    ) override;
    async::Task<wp_status_t> research_poll_async(
        std::string session_id,
        std::string chat_id,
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
    async::Task<wp_status_t> upload_backend_file_async(
        std::string filename,
        std::string mime_type,
        std::string project_id,
        std::vector<std::uint8_t> data,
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
    bool catalog_used_tpp_{false};
    std::string reg_models_cache_;
    mutable std::mutex sentinel_mu_;
    std::shared_ptr<wp::core::sentinel::SentinelRuntime> sentinel_;

    ModelCatalog catalog_;
};

}  // namespace wp::core::providers

#endif  // WEBAIPROVIDER_CORE_PROVIDERS_CHATGPT_PROVIDER_HPP
