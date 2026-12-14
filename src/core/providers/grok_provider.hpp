#ifndef WEBAIPROVIDER_CORE_PROVIDERS_GROK_PROVIDER_HPP
#define WEBAIPROVIDER_CORE_PROVIDERS_GROK_PROVIDER_HPP

#include <map>
#include <string>
#include <string_view>

#include "core/concurrency/bounded_cache.hpp"
#include "core/concurrency/single_flight.hpp"
#include "core/providers/common.hpp"
#include "core/providers/provider_engine.hpp"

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
    std::vector<std::pair<std::string, std::string>> default_headers(bool stream = false) const;

    std::string origin_;
    std::map<std::string, std::string> cookies_;
    TransportGuard transport_;
    wp::core::concurrency::SingleFlight<std::string, std::string> catalog_flight_;
    wp::core::concurrency::BoundedCache<std::string, std::string> cache_;
    wp::core::concurrency::BoundedCache<std::string, std::string> continuations_;
};

}  // namespace wp::core::providers

#endif  // WEBAIPROVIDER_CORE_PROVIDERS_GROK_PROVIDER_HPP
