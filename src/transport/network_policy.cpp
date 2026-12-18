#include "transport/network_policy.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cstdlib>
#include <cstring>

#ifdef _WIN32
#  include <winsock2.h>
#  include <ws2tcpip.h>
#else
#  include <arpa/inet.h>
#  include <netdb.h>
#  include <netinet/in.h>
#  include <sys/socket.h>
#  include <unistd.h>
#endif

#include "concurrency/bounded_cache.hpp"
#include "error.hpp"
#include "transport/retry.hpp"

namespace wp::core::transport {

namespace {

wp::core::concurrency::BoundedCache<std::string, std::vector<std::string>> &dns_cache() {
    static wp::core::concurrency::BoundedCache<std::string, std::vector<std::string>> instance(
        64, 32 * 1024, std::chrono::seconds(300)
    );
    return instance;
}

std::string dns_cache_key(std::string_view host, std::uint16_t port, bool ipv6) {
    return lowercase_ascii(host) + ":" + std::to_string(port) + (ipv6 ? ":6" : ":4");
}

std::string strip_brackets_and_zone(std::string_view addr) {
    if (addr.size() >= 2 && addr.front() == '[' && addr.back() == ']') {
        addr.remove_prefix(1);
        addr.remove_suffix(1);
    }
    size_t pct = addr.find('%');
    if (pct != std::string_view::npos) {
        addr = addr.substr(0, pct);
    }
    return std::string(addr);
}

int hex_val(char c) noexcept {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

std::string percent_decode_path(std::string_view input) {
    std::string out;
    out.reserve(input.size());
    for (size_t i = 0; i < input.size(); ++i) {
        if (input[i] == '%' && i + 2 < input.size()) {
            int hi = hex_val(input[i + 1]);
            int lo = hex_val(input[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out.push_back(static_cast<char>((hi << 4) | lo));
                i += 2;
                continue;
            }
        }
        out.push_back(input[i]);
    }
    return out;
}

bool is_ipv4_prohibited(uint32_t host_order, bool is_localhost, bool allow_private) noexcept {
    const uint8_t b0 = static_cast<uint8_t>((host_order >> 24) & 0xFFu);
    const uint8_t b1 = static_cast<uint8_t>((host_order >> 16) & 0xFFu);

    // Loopback 127.0.0.0/8
    if (b0 == 127u) {
        return !(is_localhost || allow_private);
    }
    // Unspecified 0.0.0.0/8
    if (b0 == 0u) return true;
    // Link-local 169.254.0.0/16
    if (b0 == 169u && b1 == 254u) return true;
    // Multicast / reserved >= 224.0.0.0
    if (b0 >= 224u) return true;
    // Private networks: 10/8, 172.16/12, 192.168/16, CGNAT 100.64/10
    const bool is_private =
        (b0 == 10u) ||
        (b0 == 172u && (b1 >= 16u && b1 <= 31u)) ||
        (b0 == 192u && b1 == 168u) ||
        (b0 == 100u && (b1 >= 64u && b1 <= 127u));
    if (is_private) {
        return !allow_private;
    }
    return false;
}

bool is_ipv6_prohibited(const struct in6_addr &addr, bool is_localhost, bool allow_private) noexcept {
    const uint8_t *b = addr.s6_addr;
    // Unspecified ::
    bool all_zero = true;
    for (int i = 0; i < 16; ++i) {
        if (b[i] != 0) {
            all_zero = false;
            break;
        }
    }
    if (all_zero) return true;

    // Loopback ::1
    bool is_v6_loopback = true;
    for (int i = 0; i < 15; ++i) {
        if (b[i] != 0) {
            is_v6_loopback = false;
            break;
        }
    }
    if (is_v6_loopback && b[15] == 1) {
        return !(is_localhost || allow_private);
    }

    // IPv4-mapped ::ffff:a.b.c.d
    bool is_v4_mapped = true;
    for (int i = 0; i < 10; ++i) {
        if (b[i] != 0) {
            is_v4_mapped = false;
            break;
        }
    }
    if (is_v4_mapped && b[10] == 0xFF && b[11] == 0xFF) {
        uint32_t v4 = (static_cast<uint32_t>(b[12]) << 24) |
                      (static_cast<uint32_t>(b[13]) << 16) |
                      (static_cast<uint32_t>(b[14]) << 8) |
                      static_cast<uint32_t>(b[15]);
        return is_ipv4_prohibited(v4, is_localhost, allow_private);
    }

    // Multicast ff00::/8
    if (b[0] == 0xFFu) return true;
    // Link-local fe80::/10
    if (b[0] == 0xFEu && (b[1] & 0xC0u) == 0x80u) return true;
    // ULA fc00::/7
    if ((b[0] & 0xFEu) == 0xFCu) return !allow_private;

    return false;
}

bool no_proxy_bypassed(std::string_view hostname) {
    const char *raw = std::getenv("NO_PROXY");
    if (raw == nullptr || raw[0] == '\0') {
        raw = std::getenv("no_proxy");
    }
    if (raw == nullptr || raw[0] == '\0') return false;

    std::string host = lowercase_ascii(strip_brackets_and_zone(hostname));
    std::string_view sv(raw);
    size_t start = 0;
    while (start <= sv.size()) {
        size_t comma = sv.find(',', start);
        std::string_view token =
            comma == std::string_view::npos ? sv.substr(start) : sv.substr(start, comma - start);
        start = comma == std::string_view::npos ? sv.size() + 1 : comma + 1;
        while (!token.empty() && std::isspace(static_cast<unsigned char>(token.front()))) {
            token.remove_prefix(1);
        }
        while (!token.empty() && std::isspace(static_cast<unsigned char>(token.back()))) {
            token.remove_suffix(1);
        }
        if (token.empty()) continue;
        if (token == "*") return true;
        if (token.front() == '.') token.remove_prefix(1);
        std::string low = lowercase_ascii(token);
        if (host == low || (host.size() > low.size() + 1 && host.ends_with(low) &&
                            host[host.size() - low.size() - 1] == '.')) {
            return true;
        }
    }
    return false;
}

}  // namespace

bool contains_control_chars(std::string_view s) noexcept {
    for (unsigned char c : s) {
        if (c <= 0x1Fu || c == 0x7Fu) return true;
    }
    return false;
}

std::string lowercase_ascii(std::string_view s) {
    std::string out(s);
    for (char &ch : out) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return out;
}

bool iequals_ascii(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

std::optional<ParsedUrl> parse_http_or_ws_url(
    std::string_view raw,
    bool require_http,
    bool require_origin_only,
    wp_error_t *err
) {
    if (raw.empty() || contains_control_chars(raw) || raw.find('\\') != std::string_view::npos) {
        set_error(err, WP_ERR_CONFIGURATION, "Invalid URL characters");
        return std::nullopt;
    }

    size_t scheme_end = raw.find("://");
    if (scheme_end == std::string_view::npos) {
        set_error(err, WP_ERR_CONFIGURATION, "URL must include scheme://");
        return std::nullopt;
    }
    std::string scheme = lowercase_ascii(raw.substr(0, scheme_end));
    const bool valid_scheme = require_http
                                  ? (scheme == "http" || scheme == "https")
                                  : (scheme == "http" || scheme == "https" || scheme == "ws" || scheme == "wss");
    if (!valid_scheme) {
        set_error(err, WP_ERR_CONFIGURATION, "Unsupported URL scheme");
        return std::nullopt;
    }

    std::string_view rest = raw.substr(scheme_end + 3);
    size_t slash = rest.find_first_of("/?#");
    std::string_view authority = slash == std::string_view::npos ? rest : rest.substr(0, slash);
    std::string_view tail = slash == std::string_view::npos ? std::string_view{} : rest.substr(slash);

    if (authority.empty() || authority.find('@') != std::string_view::npos) {
        set_error(err, WP_ERR_CONFIGURATION, "URL authority missing or contains userinfo");
        return std::nullopt;
    }

    if (require_origin_only) {
        if (!tail.empty() && tail != "/") {
            set_error(err, WP_ERR_CONFIGURATION, "Transport origin must not contain path, query, or fragment");
            return std::nullopt;
        }
    } else if (tail.find('#') != std::string_view::npos) {
        set_error(err, WP_ERR_CONFIGURATION, "URL must not contain a fragment");
        return std::nullopt;
    }

    std::string host;
    std::uint16_t port = (scheme == "https" || scheme == "wss") ? 443 : 80;
    if (authority.front() == '[') {
        size_t close = authority.find(']');
        if (close == std::string_view::npos || close == 1) {
            set_error(err, WP_ERR_CONFIGURATION, "Malformed IPv6 host in URL");
            return std::nullopt;
        }
        host = std::string(authority.substr(0, close + 1));
        std::string_view after = authority.substr(close + 1);
        if (!after.empty()) {
            if (after.front() != ':' || after.size() == 1) {
                set_error(err, WP_ERR_CONFIGURATION, "Malformed port in URL");
                return std::nullopt;
            }
            unsigned long p = 0;
            auto [ptr, ec] = std::from_chars(after.data() + 1, after.data() + after.size(), p);
            if (ec != std::errc{} || ptr != after.data() + after.size() || p == 0 || p > 65535) {
                set_error(err, WP_ERR_CONFIGURATION, "Port out of range in URL");
                return std::nullopt;
            }
            port = static_cast<std::uint16_t>(p);
        }
    } else {
        size_t colon = authority.find(':');
        if (colon == std::string_view::npos) {
            host = std::string(authority);
        } else {
            host = std::string(authority.substr(0, colon));
            std::string_view port_sv = authority.substr(colon + 1);
            if (host.empty() || port_sv.empty()) {
                set_error(err, WP_ERR_CONFIGURATION, "Malformed host:port in URL");
                return std::nullopt;
            }
            unsigned long p = 0;
            auto [ptr, ec] = std::from_chars(port_sv.data(), port_sv.data() + port_sv.size(), p);
            if (ec != std::errc{} || ptr != port_sv.data() + port_sv.size() || p == 0 || p > 65535) {
                set_error(err, WP_ERR_CONFIGURATION, "Port out of range in URL");
                return std::nullopt;
            }
            port = static_cast<std::uint16_t>(p);
        }
    }

    if (host.empty()) {
        set_error(err, WP_ERR_CONFIGURATION, "URL host must not be empty");
        return std::nullopt;
    }

    ParsedUrl out;
    out.scheme = std::move(scheme);
    out.host = std::move(host);
    out.port = port;
    out.netloc = std::string(authority);
    out.path_and_query = tail.empty() ? "/" : std::string(tail);
    return out;
}

std::optional<OriginPolicy> OriginPolicy::create(std::string_view origin, wp_error_t *err) {
    auto parsed = parse_http_or_ws_url(origin, /*require_http=*/true, /*require_origin_only=*/true, err);
    if (!parsed.has_value()) {
        return std::nullopt;
    }
    OriginPolicy pol;
    std::string trimmed(origin);
    while (!trimmed.empty() && trimmed.back() == '/') {
        trimmed.pop_back();
    }
    pol.origin_ = std::move(trimmed);
    pol.parsed_ = std::move(*parsed);
    return pol;
}

std::optional<std::string> OriginPolicy::resolve_url(
    std::string_view path_or_url,
    wp_error_t *err
) const {
    if (path_or_url.empty() || contains_control_chars(path_or_url)) {
        set_error(err, WP_ERR_INVALID_ARG, "Transport request path is invalid");
        return std::nullopt;
    }

    std::string owned_rel;
    std::string_view rel = path_or_url;
    if (path_or_url.find("://") != std::string_view::npos) {
        auto parsed = parse_http_or_ws_url(path_or_url, true, false, err);
        if (!parsed.has_value()) return std::nullopt;
        if (parsed->scheme != parsed_.scheme || !iequals_ascii(parsed->netloc, parsed_.netloc)) {
            set_error(err, WP_ERR_INVALID_ARG, "Transport request must remain on its origin");
            return std::nullopt;
        }
        owned_rel = std::move(parsed->path_and_query);
        rel = owned_rel;
    }

    if (rel.empty() || rel.front() != '/' || (rel.size() >= 2 && rel[1] == '/')) {
        set_error(err, WP_ERR_INVALID_ARG, "Transport request must remain on its origin");
        return std::nullopt;
    }
    if (rel.find('#') != std::string_view::npos || rel.find('\\') != std::string_view::npos) {
        set_error(err, WP_ERR_INVALID_ARG, "Transport request must remain on its origin");
        return std::nullopt;
    }

    size_t q = rel.find('?');
    std::string decoded_path = percent_decode_path(q == std::string_view::npos ? rel : rel.substr(0, q));
    if (decoded_path.find("..") != std::string::npos || decoded_path.find('\\') != std::string::npos) {
        set_error(err, WP_ERR_INVALID_ARG, "Transport request path traversal is disallowed");
        return std::nullopt;
    }
    return origin_ + std::string(rel);
}

wp_status_t OriginPolicy::validate_host_header(
    const std::vector<std::pair<std::string, std::string>> &headers,
    wp_error_t *err
) const {
    auto host = find_header_ci(headers, "host");
    if (host.has_value() && !iequals_ascii(*host, parsed_.netloc)) {
        return set_error(err, WP_ERR_INVALID_ARG, "Transport Host header must match its origin");
    }
    return WP_OK;
}

bool is_ip_literal(std::string_view hostname) noexcept {
    std::string clean = strip_brackets_and_zone(hostname);
    struct in_addr v4{};
    struct in6_addr v6{};
    return inet_pton(AF_INET, clean.c_str(), &v4) == 1 ||
           inet_pton(AF_INET6, clean.c_str(), &v6) == 1;
}

wp_status_t validate_ip_address(
    std::string_view ip_str,
    std::string_view hostname,
    bool allow_private_ips,
    wp_error_t *err
) {
    std::string clean = strip_brackets_and_zone(ip_str);
    std::string folded = lowercase_ascii(strip_brackets_and_zone(hostname));
    const bool is_localhost = (folded == "localhost" || folded.ends_with(".localhost"));

    struct in_addr v4{};
    if (inet_pton(AF_INET, clean.c_str(), &v4) == 1) {
        if (is_ipv4_prohibited(ntohl(v4.s_addr), is_localhost, allow_private_ips)) {
            return set_error(err, WP_ERR_INVALID_ARG, "Prohibited destination network address");
        }
        return WP_OK;
    }

    struct in6_addr v6{};
    if (inet_pton(AF_INET6, clean.c_str(), &v6) == 1) {
        if (is_ipv6_prohibited(v6, is_localhost, allow_private_ips)) {
            return set_error(err, WP_ERR_INVALID_ARG, "Prohibited destination network address");
        }
        return WP_OK;
    }
    return set_error(err, WP_ERR_INVALID_ARG, "Invalid network address");
}

bool has_ipv6_connectivity() noexcept {
    static std::atomic<std::int64_t> cached_until_ns{0};
    static std::atomic<bool> cached_value{false};
    const auto now_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                            std::chrono::steady_clock::now().time_since_epoch()
    )
                            .count();
    if (now_ns < cached_until_ns.load(std::memory_order_acquire)) {
        return cached_value.load(std::memory_order_acquire);
    }

    bool ok = false;
#ifdef _WIN32
    SOCKET sock = ::socket(AF_INET6, SOCK_DGRAM, 0);
    if (sock != INVALID_SOCKET) {
        sockaddr_in6 addr{};
        addr.sin6_family = AF_INET6;
        addr.sin6_port = htons(53);
        if (::inet_pton(AF_INET6, "2001:4860:4860::8888", &addr.sin6_addr) == 1) {
            ok = (::connect(sock, reinterpret_cast<const sockaddr *>(&addr), sizeof(addr)) == 0);
        }
        ::closesocket(sock);
    }
#else
    int sock = ::socket(AF_INET6, SOCK_DGRAM, 0);
    if (sock >= 0) {
        sockaddr_in6 addr{};
        addr.sin6_family = AF_INET6;
        addr.sin6_port = htons(53);
        if (::inet_pton(AF_INET6, "2001:4860:4860::8888", &addr.sin6_addr) == 1) {
            ok = (::connect(sock, reinterpret_cast<const sockaddr *>(&addr), sizeof(addr)) == 0);
        }
        ::close(sock);
    }
#endif
    cached_value.store(ok, std::memory_order_release);
    cached_until_ns.store(now_ns + 60'000'000'000LL, std::memory_order_release);
    return ok;
}

wp_status_t resolve_and_pin_host(
    std::string_view hostname,
    std::uint16_t port,
    bool use_ipv6,
    bool allow_private_ips,
    std::vector<std::string> &out_ips,
    wp_error_t *err
) {
    out_ips.clear();
    std::string clean_host = strip_brackets_and_zone(hostname);
    if (clean_host.empty()) {
        return set_error(err, WP_ERR_INVALID_ARG, "Host must not be empty");
    }

    if (is_ip_literal(clean_host)) {
        wp_status_t rc = validate_ip_address(clean_host, clean_host, allow_private_ips, err);
        if (rc == WP_OK) out_ips.push_back(clean_host);
        return rc;
    }

    const bool is_local = (lowercase_ascii(clean_host) == "localhost");
    const bool effective_ipv6 = use_ipv6 && (is_local || has_ipv6_connectivity());

    const std::string key = dns_cache_key(clean_host, port, effective_ipv6);
    if (auto cached = dns_cache().get(key)) {
        for (const std::string &ip : *cached) {
            if (validate_ip_address(ip, clean_host, allow_private_ips, err) != WP_OK) {
                return WP_ERR_INVALID_ARG;
            }
        }
        out_ips = std::move(*cached);
        return WP_OK;
    }

    struct addrinfo hints{};
    hints.ai_family = effective_ipv6 ? AF_UNSPEC : AF_INET;
    hints.ai_socktype = SOCK_STREAM;
#ifdef AI_ADDRCONFIG
    if (effective_ipv6) {
        hints.ai_flags = AI_ADDRCONFIG;
    }
#endif

    struct addrinfo *res = nullptr;
    std::string port_str = std::to_string(port);
    if (getaddrinfo(clean_host.c_str(), port_str.c_str(), &hints, &res) != 0 || res == nullptr) {
        if (res != nullptr) freeaddrinfo(res);
        return set_error(err, WP_ERR_PROVIDER, "Provider host resolution failed");
    }

    std::vector<std::string> v4s;
    std::vector<std::string> v6s;
    char buf[INET6_ADDRSTRLEN]{};
    for (struct addrinfo *cur = res; cur != nullptr; cur = cur->ai_next) {
        if (cur->ai_family == AF_INET) {
            auto *sa = reinterpret_cast<struct sockaddr_in *>(cur->ai_addr);
            if (inet_ntop(AF_INET, &sa->sin_addr, buf, sizeof(buf)) != nullptr) {
                if (std::find(v4s.begin(), v4s.end(), buf) == v4s.end()) {
                    v4s.emplace_back(buf);
                }
            }
        } else if (cur->ai_family == AF_INET6) {
            auto *sa6 = reinterpret_cast<struct sockaddr_in6 *>(cur->ai_addr);
            if (inet_ntop(AF_INET6, &sa6->sin6_addr, buf, sizeof(buf)) != nullptr) {
                if (std::find(v6s.begin(), v6s.end(), buf) == v6s.end()) {
                    v6s.emplace_back(buf);
                }
            }
        }
    }
    freeaddrinfo(res);

    out_ips.reserve(v4s.size() + v6s.size());
    for (auto &ip : v4s) out_ips.push_back(std::move(ip));
    for (auto &ip : v6s) out_ips.push_back(std::move(ip));

    if (out_ips.empty()) {
        return set_error(err, WP_ERR_PROVIDER, "Provider host resolution failed");
    }
    for (const std::string &ip : out_ips) {
        wp_status_t rc = validate_ip_address(ip, clean_host, allow_private_ips, err);
        if (rc != WP_OK) {
            out_ips.clear();
            return rc;
        }
    }

    size_t byte_estimate = key.size();
    for (const auto &ip : out_ips) byte_estimate += ip.size();
    dns_cache().put(key, out_ips, byte_estimate);
    return WP_OK;
}

void invalidate_dns_cache(std::string_view hostname, std::uint16_t port) {
    if (hostname.empty()) return;
    std::string clean = strip_brackets_and_zone(hostname);
    dns_cache().invalidate(dns_cache_key(clean, port, true));
    dns_cache().invalidate(dns_cache_key(clean, port, false));
}

std::string format_curl_resolve_entry(
    std::string_view hostname,
    std::uint16_t port,
    const std::vector<std::string> &ips
) {
    std::string out = strip_brackets_and_zone(hostname) + ":" + std::to_string(port) + ":";
    for (size_t i = 0; i < ips.size(); ++i) {
        if (i > 0) out.push_back(',');
        if (ips[i].find(':') != std::string::npos) {
            out.push_back('[');
            out.append(ips[i]);
            out.push_back(']');
        } else {
            out.append(ips[i]);
        }
    }
    return out;
}

bool has_proxy_configured(
    std::string_view explicit_proxy,
    bool trust_env,
    std::string_view hostname
) {
    if (!explicit_proxy.empty()) return true;
    if (!trust_env) return false;
    static constexpr const char *kVars[] = {
        "HTTP_PROXY", "HTTPS_PROXY", "ALL_PROXY",
        "http_proxy", "https_proxy", "all_proxy",
    };
    for (const char *var : kVars) {
        const char *val = std::getenv(var);
        if (val != nullptr && val[0] != '\0') {
            return !no_proxy_bypassed(hostname);
        }
    }
    return false;
}

std::optional<std::string_view> find_header_ci(
    const std::vector<std::pair<std::string, std::string>> &headers,
    std::string_view target_name
) noexcept {
    for (const auto &[k, v] : headers) {
        if (iequals_ascii(k, target_name)) return std::string_view(v);
    }
    return std::nullopt;
}

wp_status_t check_http_status(
    std::uint32_t status_code,
    const std::vector<std::pair<std::string, std::string>> &headers,
    std::string_view provider_name,
    std::int64_t *out_retry_after_ms,
    wp_error_t *err
) {
    if (out_retry_after_ms) *out_retry_after_ms = -1;
    if (status_code >= 200 && status_code < 300) return WP_OK;

    if (status_code == 401 || status_code == 301 || status_code == 302 ||
        status_code == 303 || status_code == 307 || status_code == 308) {
        return set_error(
            err,
            WP_ERR_ACCOUNT_PAUSED,
            "Provider session expired or redirected; verify the account",
            provider_name,
            status_code
        );
    }
    if (status_code == 403) {
        return set_error(
            err,
            WP_ERR_PROVIDER,
            "Provider denied access (HTTP 403); the request was not retried",
            provider_name,
            status_code
        );
    }
    if (status_code == 404) {
        return set_error(
            err,
            WP_ERR_REMOTE_NOT_FOUND,
            "Remote record was not found",
            provider_name,
            status_code
        );
    }
    if (status_code == 413) {
        return set_error(
            err,
            WP_ERR_PROMPT_TOO_LONG,
            "Prompt exceeds the maximum allowed length",
            provider_name,
            status_code,
            -1,
            WP_TRISTATE_FALSE
        );
    }
    if (status_code == 429) {
        std::int64_t retry_ms = -1;
        if (auto ra = find_header_ci(headers, "retry-after")) {
            if (auto parsed = parse_retry_after_ms(*ra)) {
                retry_ms = *parsed;
            }
        }
        if (out_retry_after_ms) *out_retry_after_ms = retry_ms;
        return set_error(
            err,
            WP_ERR_RATE_LIMITED,
            "Provider rate limit reached",
            provider_name,
            status_code,
            retry_ms,
            WP_TRISTATE_FALSE
        );
    }
    std::string msg = "Provider request failed (HTTP " + std::to_string(status_code) + ")";
    return set_error(err, WP_ERR_PROVIDER, msg, provider_name, status_code);
}

wp_status_t check_declared_content_length(
    const std::vector<std::pair<std::string, std::string>> &headers,
    size_t max_response_bytes,
    wp_error_t *err
) {
    if (auto enc = find_header_ci(headers, "content-encoding")) {
        if (!enc->empty() && !iequals_ascii(*enc, "identity")) {
            return WP_OK;
        }
    }
    auto cl = find_header_ci(headers, "content-length");
    if (!cl.has_value() || cl->empty()) return WP_OK;
    size_t declared = 0;
    auto [ptr, ec] = std::from_chars(cl->data(), cl->data() + cl->size(), declared);
    if (ec == std::errc{} && ptr == cl->data() + cl->size() && declared > max_response_bytes) {
        return set_error(err, WP_ERR_PROVIDER, "Provider response exceeds the size limit");
    }
    return WP_OK;
}

}  // namespace wp::core::transport
