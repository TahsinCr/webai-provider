#include <cstring>

#include "core/error.hpp"
#include "core/memory.hpp"
#include "sentinel.h"
#include "webaiprovider/webaiprovider.h"

extern "C" {

wp_status_t wp_sentinel_fnv1a_utf8(
    wp_str_view_t input,
    char out_hex[9],
    wp_error_t *err
) {
    if (out_hex == nullptr || (input.len > 0 && input.data == nullptr)) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "Invalid sentinel hash input");
    }
    int rc = sentinel_fnv1a_avalanche_utf8(input.data ? input.data : "", input.len, out_hex);
    if (rc != SENTINEL_OK) {
        return wp::core::set_error(
            err, WP_ERR_INVALID_ARG, "Invalid UTF-8 passed to sentinel FNV-1a"
        );
    }
    return WP_OK;
}

wp_status_t wp_sentinel_solve_pow(
    wp_str_view_t seed,
    wp_bytes_view_t prefix,
    wp_bytes_view_t middle,
    wp_bytes_view_t suffix,
    wp_str_view_t difficulty,
    uint64_t max_attempts,
    int64_t initial_elapsed_ns,
    wp_sentinel_pow_result_t *out_result,
    wp_error_t *err
) {
    if (out_result == nullptr) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "out_result must not be null");
    }
    if (out_result->struct_size != 0 &&
        out_result->struct_size != sizeof(wp_sentinel_pow_result_t)) {
        return wp::core::set_error(
            err, WP_ERR_ABI_MISMATCH, "wp_sentinel_pow_result_t struct_size mismatch"
        );
    }
    wp_sentinel_pow_result_free(out_result);
    out_result->struct_size = sizeof(wp_sentinel_pow_result_t);

    SentinelPowRequest req{};
    req.seed = seed.data;
    req.seed_len = seed.len;
    req.prefix = prefix.data;
    req.prefix_len = prefix.len;
    req.middle = middle.data;
    req.middle_len = middle.len;
    req.suffix = suffix.data;
    req.suffix_len = suffix.len;
    req.difficulty = difficulty.data;
    req.difficulty_len = difficulty.len;
    req.max_attempts = max_attempts;
    req.initial_elapsed_ns = initial_elapsed_ns;

    SentinelPowFullResult res{};
    int rc = sentinel_solve_pow(&req, &res);
    if (rc != SENTINEL_OK) {
        sentinel_pow_full_result_reset(&res);
        return wp::core::set_error(
            err,
            rc == SENTINEL_ERR_NOMEM ? WP_ERR_OUT_OF_MEMORY : WP_ERR_INVALID_ARG,
            "Sentinel PoW solver failed",
            "chatgpt"
        );
    }

    out_result->solved = res.found != 0 ? 1 : 0;
    out_result->nonce = res.nonce;
    out_result->elapsed_ms = res.elapsed_ms;
    wp_status_t str_rc = WP_OK;
    if (res.token != nullptr && res.token_len > 0) {
        str_rc = wp::core::Allocator::system().make_owned_str(
            std::string_view(res.token, res.token_len), &out_result->token, err
        );
    }
    sentinel_pow_full_result_reset(&res);
    return str_rc;
}

void wp_sentinel_pow_result_free(wp_sentinel_pow_result_t *result) {
    if (result == nullptr) return;
    wp_owned_str_free(&result->token);
    result->solved = 0;
    result->nonce = 0;
    result->elapsed_ms = 0;
}

}  // extern "C"
