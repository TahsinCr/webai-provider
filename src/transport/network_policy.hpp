#ifndef WEBAIPROVIDER_CORE_TRANSPORT_NETWORK_POLICY_HPP
#define WEBAIPROVIDER_CORE_TRANSPORT_NETWORK_POLICY_HPP

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "webaiprovider/errors.h"
#include "webaiprovider/types.h"

namespace wp::core::transport {

struct ParsedUrl {
    std::string scheme;
    std::string host;
    std::uint16_t port = 0;
    std::string netloc;
    std::string path_and_query;
};

bool contains_control_chars(std::string_view s) noexcept;
std::string lowercase_ascii(std::string_view s);
bool iequals_ascii(std::string_view a, std::string_view b) noexcept;

std::optional<ParsedUrl> parse_http_or_ws_url(
    std::string_view raw,
    bool require_http,
    bool require_origin_only,
    wp_error_t *err = nullptr
);

class OriginPolicy {
public:
    static std::optional<OriginPolicy> create(std::string_view origin, wp_error_t *err = nullptr);

    [[nodiscard]] const std::string &origin() const noexcept { return origin_; }
    [[nodiscard]] const std::string &host() const noexcept { return parsed_.host; }
    [[nodiscard]] std::uint16_t port() const noexcept { return parsed_.port; }
    [[nodiscard]] const std::string &netloc() const noexcept { return parsed_.netloc; }

    std::optional<std::string> resolve_url(std::string_view path_or_url, wp_error_t *err = nullptr) const;
    wp_status_t validate_host_header(
        const std::vector<std::pair<std::string, std::string>> &headers,
        wp_error_t *err = nullptr
    ) const;

private:
    std::string origin_;
    ParsedUrl parsed_;
};

// SSRF IP validation & DNS pinning resolver with bounded TTL cache.
bool is_ip_literal(std::string_view hostname) noexcept;
bool has_ipv6_connectivity() noexcept;
wp_status_t validate_ip_address(
    std::string_view ip_str,
    std::string_view hostname,
    bool allow_private_ips,
    wp_error_t *err = nullptr
);
wp_status_t resolve_and_pin_host(
    std::string_view hostname,
    std::uint16_t port,
    bool use_ipv6,
    bool allow_private_ips,
    std::vector<std::string> &out_ips,
    wp_error_t *err = nullptr
);
void invalidate_dns_cache(std::string_view hostname, std::uint16_t port);
std::string format_curl_resolve_entry(
    std::string_view hostname,
    std::uint16_t port,
    const std::vector<std::string> &ips
);
bool has_proxy_configured(
    std::string_view explicit_proxy,
    bool trust_env,
    std::string_view hostname
);

std::optional<std::string_view> find_header_ci(
    const std::vector<std::pair<std::string, std::string>> &headers,
    std::string_view target_name
) noexcept;

wp_status_t check_http_status(
    std::uint32_t status_code,
    const std::vector<std::pair<std::string, std::string>> &headers,
    std::string_view provider_name,
    std::int64_t *out_retry_after_ms,
    wp_error_t *err
);

wp_status_t check_declared_content_length(
    const std::vector<std::pair<std::string, std::string>> &headers,
    size_t max_response_bytes,
    wp_error_t *err
);

}  // namespace wp::core::transport

#endif  // WEBAIPROVIDER_CORE_TRANSPORT_NETWORK_POLICY_HPP
