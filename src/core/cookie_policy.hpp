#ifndef WEBAIPROVIDER_CORE_COOKIE_POLICY_HPP
#define WEBAIPROVIDER_CORE_COOKIE_POLICY_HPP

#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "webaiprovider/types.h"

namespace wp::core {

struct CookiePolicySpec {
    wp_provider_type_t provider;
    std::string_view origin;
    std::string_view host;
    std::string_view browser_domain;
    std::string_view required;
    std::vector<std::string_view> alternatives;
    std::vector<std::string_view> names;
    std::vector<std::string_view> secure_names;
    std::vector<std::string_view> critical_names;
    bool allow_chunks = false;

    [[nodiscard]] bool matches_name(std::string_view name) const noexcept;
    [[nodiscard]] bool accepted(
        const std::map<std::string, std::string> &cookies,
        std::string_view required_override = {}
    ) const noexcept;
};

const CookiePolicySpec *find_cookie_policy(wp_provider_type_t provider) noexcept;
bool is_cookie_chunk(std::string_view key, std::string_view base_name) noexcept;
bool domain_matches(std::string_view host, std::string_view cookie_domain) noexcept;
bool has_control_chars(std::string_view text) noexcept;

// Computes SHA-256 hex digest matching webaiprovider.accounts.account.session_fingerprint().
std::optional<std::string> compute_session_fingerprint(
    wp_provider_type_t provider,
    const std::map<std::string, std::string> &cookies
);

std::string canonical_json_string_map(const std::map<std::string, std::string> &items);

}  // namespace wp::core

#endif  // WEBAIPROVIDER_CORE_COOKIE_POLICY_HPP
