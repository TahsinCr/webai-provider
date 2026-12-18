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

    wp_status_t delete_chat(std::string_view chat_id, wp_error_t *err) override;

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
    void ensure_models_loaded();
    wp_status_t get_ext_transport(
        std::string_view origin_url, wp_transport_t **out_tr, wp_error_t *err
    );
    wp_status_t call_batchexecute(
        std::string_view rpc_id,
        std::string_view args_json,
        std::string_view source_path,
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
