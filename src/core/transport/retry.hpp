#ifndef WEBAIPROVIDER_CORE_TRANSPORT_RETRY_HPP
#define WEBAIPROVIDER_CORE_TRANSPORT_RETRY_HPP

#include <cstdint>
#include <optional>
#include <string_view>

namespace wp::core::transport {

// Parse HTTP Retry-After header (seconds or IMF-fixdate/RFC850/asctime GMT) into milliseconds.
std::optional<std::int64_t> parse_retry_after_ms(
    std::string_view value,
    std::optional<std::int64_t> now_unix_sec = std::nullopt
) noexcept;

}  // namespace wp::core::transport

#endif  // WEBAIPROVIDER_CORE_TRANSPORT_RETRY_HPP
