#include "core/providers/provider_engine.hpp"

#include "core/cookie_policy.hpp"
#include "core/error.hpp"
#include "core/providers/chatgpt_provider.hpp"
#include "core/providers/claude_provider.hpp"
#include "core/providers/gemini_provider.hpp"
#include "core/providers/grok_provider.hpp"

namespace wp::core::providers {

std::unique_ptr<ProviderEngine> create_provider_engine(
    wp_provider_type_t provider,
    std::string origin,
    const std::map<std::string, std::string> &cookies,
    const wp_transport_config_t &transport_cfg,
    const wp_transport_vtable_t *custom_transport,
    wp_error_t *err
) {
    if (origin.empty()) {
        const auto *policy = wp::core::find_cookie_policy(provider);
        if (policy == nullptr) {
            set_error(err, WP_ERR_INVALID_ARG, "Unsupported provider type");
            return nullptr;
        }
        origin.assign(policy->origin);
    }

    wp_transport_t *tp = nullptr;
    wp_status_t tr_rc = wp_transport_create(
        nullptr,
        wp_str_view_t{origin.data(), origin.size()},
        &transport_cfg,
        custom_transport,
        &tp,
        err
    );
    if (tr_rc != WP_OK || tp == nullptr) {
        return nullptr;
    }

    switch (provider) {
        case WP_PROVIDER_CHATGPT:
            return std::make_unique<ChatGPTProviderEngine>(std::move(origin), cookies, tp);
        case WP_PROVIDER_CLAUDE:
            return std::make_unique<ClaudeProviderEngine>(std::move(origin), cookies, tp);
        case WP_PROVIDER_GEMINI:
            return std::make_unique<GeminiProviderEngine>(std::move(origin), cookies, tp);
        case WP_PROVIDER_GROK:
            return std::make_unique<GrokProviderEngine>(std::move(origin), cookies, tp);
        case WP_PROVIDER_UNKNOWN:
        default:
            wp_transport_destroy(tp);
            set_error(err, WP_ERR_INVALID_ARG, "Unsupported provider type");
            return nullptr;
    }
}

}  // namespace wp::core::providers
