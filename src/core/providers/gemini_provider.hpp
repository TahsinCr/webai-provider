#ifndef WEBAIPROVIDER_CORE_PROVIDERS_GEMINI_PROVIDER_HPP
#define WEBAIPROVIDER_CORE_PROVIDERS_GEMINI_PROVIDER_HPP

#include <array>
#include <map>
#include <mutex>
#include <string>

#include "core/concurrency/bounded_cache.hpp"
#include "core/concurrency/single_flight.hpp"
#include "core/providers/common.hpp"
#include "core/providers/provider_engine.hpp"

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

    wp_status_t audio_limits(std::string &out_json, wp_error_t *err) override;

private:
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
    std::uint64_t reqid_ = 100000;

    wp::core::concurrency::SingleFlight<std::string, std::string> catalog_flight_;
    wp::core::concurrency::BoundedCache<std::string, std::string> cache_;
    wp::core::concurrency::BoundedCache<std::string, std::array<std::string, 3>> metadata_;
};

}  // namespace wp::core::providers

#endif  // WEBAIPROVIDER_CORE_PROVIDERS_GEMINI_PROVIDER_HPP
