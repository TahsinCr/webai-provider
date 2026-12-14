#ifndef WEBAIPROVIDER_CORE_ERROR_HPP
#define WEBAIPROVIDER_CORE_ERROR_HPP

#include <cstdint>
#include <string_view>

#include "webaiprovider/errors.h"
#include "webaiprovider/types.h"

namespace wp::core {

wp_status_t set_error(
    wp_error_t *err,
    wp_status_t status,
    std::string_view message,
    std::string_view provider = {},
    std::uint32_t http_status = 0,
    std::int64_t retry_after_ms = -1,
    wp_tristate_t message_submitted = WP_TRISTATE_UNKNOWN,
    wp_capability_t capability = WP_CAP_NONE,
    bool fatal = true
) noexcept;

}  // namespace wp::core

#endif  // WEBAIPROVIDER_CORE_ERROR_HPP
