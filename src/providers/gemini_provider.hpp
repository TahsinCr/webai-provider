#ifndef WEBAIPROVIDER_CORE_PROVIDERS_GEMINI_PROVIDER_HPP
#define WEBAIPROVIDER_CORE_PROVIDERS_GEMINI_PROVIDER_HPP

#include <array>
#include <chrono>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "concurrency/bounded_cache.hpp"
#include "providers/common.hpp"
#include "providers/provider_engine.hpp"

namespace wp::core::providers {

class GeminiProviderEngine final : public ProviderEngine {
public:
    GeminiProviderEngine(
        std::string origin,
        std::map<std::string, std::string> cookies,
        wp_transport_t *transport
    );

    [[nodiscard]] wp_provider_type_t provider_type() const noexcept override {
        return WP_PROVIDER_GEMINI;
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
    async::Task<wp_status_t> update_project_async(
        std::string project_id,
        std::string name,
        std::string instructions,
        std::string &out_json,
        wp_error_t *err
    ) override;
    async::Task<wp_status_t> delete_project_async(std::string project_id, wp_error_t *err) override;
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
    struct GeminiModelEntry {
        std::string id;
        std::string remote_id;
        std::string title;
        std::optional<std::string> selector_id;
        int capacity = 1;
        int capacity_slot = 12;
        std::optional<int> number;
        std::optional<int> default_thinking;
        std::string default_effort;
        std::vector<std::pair<std::string, int>> efforts;
        std::string description;
    };

    static wp_status_t parse_otAQ7b_catalog(
        std::string_view raw,
        std::vector<GeminiModelEntry> &out_models,
        std::string &out_json,
        wp_error_t *err
    );
    async::Task<void> ensure_models_loaded_async();
    wp_status_t get_ext_transport(
        std::string_view origin_url, wp_transport_t **out_tr, wp_error_t *err
    );
    async::Task<wp_status_t> call_batchexecute_async(
        std::string rpc_id,
        std::string args_json,
        std::string source_path,
        bool allow_empty,
        std::string &out_payload_json,
        wp_error_t *err
    );

    std::vector<std::pair<std::string, std::string>> default_headers() const;

    std::string origin_;
    std::map<std::string, std::string> cookies_;
    TransportGuard transport_;
    mutable std::mutex mu_;
    std::string token_;       // SNlM0e
    std::string bl_;          // cfb2h
    std::string sid_;         // FdrFJe
    std::string push_id_;     // qKIAYe
    std::string language_ = "en";     // TuX5cc
    std::string speech_api_key_;      // VVlN6d
    std::string auth_user_ = "0";     // QrtxK
    std::uint64_t reqid_ = 100000;
    std::vector<GeminiModelEntry> models_meta_;
    std::string default_model_id_;
    std::string models_json_cache_;
    std::chrono::steady_clock::time_point models_expiry_{};
    std::mutex ext_mu_;
    std::map<std::string, TransportGuard> ext_transports_;

    wp::core::concurrency::BoundedCache<std::string, std::array<std::string, 3>> metadata_;
};

}  // namespace wp::core::providers

#endif  // WEBAIPROVIDER_CORE_PROVIDERS_GEMINI_PROVIDER_HPP
