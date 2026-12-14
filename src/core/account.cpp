#include "core/handles.hpp"

#include <array>
#include <cstdio>
#include <cstring>
#include <openssl/rand.h>

#include "core/cookie_policy.hpp"
#include "core/error.hpp"

namespace {

std::string generate_uuid_v4() {
    std::array<unsigned char, 16> bytes{};
    if (RAND_bytes(bytes.data(), static_cast<int>(bytes.size())) != 1) {
        return "00000000-0000-4000-8000-000000000000";
    }
    bytes[6] = static_cast<unsigned char>((bytes[6] & 0x0F) | 0x40);
    bytes[8] = static_cast<unsigned char>((bytes[8] & 0x3F) | 0x80);
    char buf[37];
    std::snprintf(
        buf,
        sizeof(buf),
        "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
        bytes[0], bytes[1], bytes[2], bytes[3],
        bytes[4], bytes[5], bytes[6], bytes[7],
        bytes[8], bytes[9], bytes[10], bytes[11],
        bytes[12], bytes[13], bytes[14], bytes[15]
    );
    return std::string(buf, 36);
}

}  // namespace

extern "C" {

void wp_account_options_init(wp_account_options_t *opts) {
    if (opts == nullptr) return;
    std::memset(opts, 0, sizeof(*opts));
    opts->struct_size = sizeof(wp_account_options_t);
    opts->is_active = 1;
}

wp_status_t wp_account_create(
    wp_runtime_t *runtime,
    const wp_account_options_t *opts,
    wp_account_t **out_account,
    wp_error_t *err
) {
    if (out_account == nullptr) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "out_account must not be null");
    }
    *out_account = nullptr;
    if (opts == nullptr) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "wp_account_options_t must not be null");
    }
    if (opts->struct_size != sizeof(wp_account_options_t)) {
        return wp::core::set_error(err, WP_ERR_ABI_MISMATCH, "wp_account_options_t struct_size mismatch");
    }
    if (wp::core::find_cookie_policy(opts->provider) == nullptr) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "Unsupported provider type");
    }

    wp::core::Allocator alloc = runtime ? runtime->allocator : wp::core::Allocator::system();

    std::map<std::string, std::string> cookie_map;
    if (opts->cookies.count > 0) {
        if (opts->cookies.items == nullptr) {
            return wp::core::set_error(err, WP_ERR_INVALID_ARG, "cookies.items must not be null");
        }
        for (size_t i = 0; i < opts->cookies.count; ++i) {
            const wp_kv_t &kv = opts->cookies.items[i];
            if (kv.key.data == nullptr || kv.value.data == nullptr) {
                return wp::core::set_error(err, WP_ERR_INVALID_ARG, "Cookie key and value must not be null");
            }
            std::string_view k(kv.key.data, kv.key.len);
            std::string_view v(kv.value.data, kv.value.len);
            if (wp::core::has_control_chars(k) || wp::core::has_control_chars(v)) {
                return wp::core::set_error(
                    err,
                    WP_ERR_ACCOUNT_PAUSED,
                    "Session record contains invalid control characters",
                    wp_provider_type_name(opts->provider)
                );
            }
            cookie_map[std::string(k)] = std::string(v);
        }
    }

    std::string id = (opts->id.data != nullptr && opts->id.len > 0)
                         ? std::string(opts->id.data, opts->id.len)
                         : generate_uuid_v4();
    std::string name = (opts->name.data != nullptr && opts->name.len > 0)
                           ? std::string(opts->name.data, opts->name.len)
                           : std::string();

    void *raw = alloc.allocate(sizeof(wp_account_t));
    if (raw == nullptr) {
        return wp::core::set_error(err, WP_ERR_OUT_OF_MEMORY, "Failed to allocate account");
    }
    try {
        *out_account = new (raw) wp_account{
            alloc,
            opts->provider,
            std::move(id),
            std::move(name),
            std::move(cookie_map),
            opts->is_active != 0,
        };
    } catch (...) {
        alloc.deallocate(raw);
        return wp::core::set_error(err, WP_ERR_OUT_OF_MEMORY, "Failed to construct account");
    }
    return WP_OK;
}

wp_provider_type_t wp_account_provider(const wp_account_t *account) {
    return account ? account->provider : WP_PROVIDER_UNKNOWN;
}

wp_str_view_t wp_account_id(const wp_account_t *account) {
    if (account == nullptr) return wp_str_view_t{nullptr, 0};
    return wp_str_view_t{account->id.data(), account->id.size()};
}

wp_str_view_t wp_account_name(const wp_account_t *account) {
    if (account == nullptr || account->name.empty()) return wp_str_view_t{nullptr, 0};
    return wp_str_view_t{account->name.data(), account->name.size()};
}

wp_status_t wp_account_session_fingerprint(
    const wp_account_t *account,
    wp_owned_str_t *out_sha256_hex,
    wp_error_t *err
) {
    if (account == nullptr || out_sha256_hex == nullptr) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "account and out_sha256_hex must not be null");
    }
    auto fp = wp::core::compute_session_fingerprint(account->provider, account->cookies);
    if (!fp.has_value()) {
        wp_owned_str_free(out_sha256_hex);
        return wp::core::set_error(
            err,
            WP_ERR_AUTH,
            "No persistent session cookies available for fingerprint",
            wp_provider_type_name(account->provider)
        );
    }
    return account->allocator.make_owned_str(*fp, out_sha256_hex, err);
}

void wp_account_destroy(wp_account_t *account) {
    if (account == nullptr) return;
    wp::core::Allocator alloc = account->allocator;
    account->~wp_account();
    alloc.deallocate(account);
}

}  // extern "C"
