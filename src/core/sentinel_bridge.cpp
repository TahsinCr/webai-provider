#include <cstring>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "core/error.hpp"
#include "core/json/json.hpp"
#include "core/memory.hpp"
#include "core/providers/common.hpp"
#include "core/sentinel/sentinel_vm.hpp"
#include "sentinel.h"
#include "webaiprovider/webaiprovider.h"

struct wp_sentinel_runtime {
    std::unique_ptr<wp::core::sentinel::SentinelRuntime> impl;
};

namespace {

inline std::string_view sv_from_c(wp_str_view_t v) noexcept {
    return (v.data != nullptr && v.len > 0) ? std::string_view(v.data, v.len) : std::string_view{};
}

}  // namespace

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

wp_status_t wp_sentinel_runtime_create(wp_sentinel_runtime_t **out_rt, wp_error_t *err) {
    if (out_rt == nullptr) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "out_rt must not be null");
    }
    *out_rt = nullptr;
    auto handle = std::make_unique<wp_sentinel_runtime>();
    handle->impl = std::make_unique<wp::core::sentinel::SentinelRuntime>();
    *out_rt = handle.release();
    return WP_OK;
}

void wp_sentinel_runtime_destroy(wp_sentinel_runtime_t *rt) {
    if (rt == nullptr) return;
    if (rt->impl) rt->impl->close();
    delete rt;
}

wp_status_t wp_sentinel_runtime_prepare_turn(
    wp_sentinel_runtime_t *rt,
    wp_transport_t *transport,
    wp_str_view_t base_url,
    wp_str_view_t headers_json,
    wp_str_view_t flow,
    wp_str_view_t cached_token,
    int force_refresh,
    wp_cancel_token_t *cancel,
    wp_owned_str_t *out_bundle_json,
    wp_error_t *err
) {
    if (rt == nullptr || !rt->impl || out_bundle_json == nullptr) {
        return wp::core::set_error(
            err, WP_ERR_INVALID_ARG, "rt and out_bundle_json must not be null", "chatgpt"
        );
    }
    wp_owned_str_free(out_bundle_json);

    std::vector<std::pair<std::string, std::string>> hdrs;
    std::string_view hj = sv_from_c(headers_json);
    if (!hj.empty()) {
        auto doc = wp::core::json::JsonDoc::parse(hj, err);
        if (!doc.has_value()) return WP_ERR_INVALID_ARG;
        if (yyjson_is_obj(doc->root())) {
            yyjson_obj_iter iter = yyjson_obj_iter_with(doc->root());
            yyjson_val *k = nullptr;
            while ((k = yyjson_obj_iter_next(&iter)) != nullptr) {
                yyjson_val *v = yyjson_obj_iter_get_val(k);
                if (auto ks = wp::core::json::JsonDoc::as_str(k)) {
                    if (auto vs = wp::core::json::JsonDoc::as_str(v)) {
                        hdrs.emplace_back(std::string(*ks), std::string(*vs));
                    }
                }
            }
        }
    }

    auto bundle = rt->impl->prepare_turn(
        transport,
        sv_from_c(base_url),
        hdrs,
        {},
        sv_from_c(flow),
        sv_from_c(cached_token),
        force_refresh != 0,
        cancel,
        err
    );
    if (!bundle.has_value()) {
        return (err && err->status != WP_OK) ? err->status : WP_ERR_COMPATIBILITY;
    }
    std::string json_str = wp::core::sentinel::SentinelRuntime::serialize_bundle_json(*bundle);
    return wp::core::Allocator::system().make_owned_str(json_str, out_bundle_json, err);
}

wp_status_t wp_sentinel_runtime_build_requirement_token(
    wp_sentinel_runtime_t *rt,
    wp_str_view_t persona,
    wp_str_view_t flow,
    wp_str_view_t user_agent,
    wp_owned_str_t *out_token,
    wp_error_t *err
) {
    if (rt == nullptr || !rt->impl || out_token == nullptr) {
        return wp::core::set_error(
            err, WP_ERR_INVALID_ARG, "rt and out_token must not be null", "chatgpt"
        );
    }
    wp_owned_str_free(out_token);
    auto tok = rt->impl->build_requirement_token(
        sv_from_c(persona), sv_from_c(flow), sv_from_c(user_agent), err
    );
    if (!tok.has_value()) {
        return (err && err->status != WP_OK) ? err->status : WP_ERR_COMPATIBILITY;
    }
    return wp::core::Allocator::system().make_owned_str(*tok, out_token, err);
}

wp_status_t wp_sentinel_runtime_solve_challenge(
    wp_sentinel_runtime_t *rt,
    wp_str_view_t req_json,
    wp_str_view_t user_agent,
    wp_str_view_t cached_token,
    wp_owned_str_t *out_bundle_json,
    wp_error_t *err
) {
    if (rt == nullptr || !rt->impl || out_bundle_json == nullptr) {
        return wp::core::set_error(
            err, WP_ERR_INVALID_ARG, "rt and out_bundle_json must not be null", "chatgpt"
        );
    }
    wp_owned_str_free(out_bundle_json);
    auto bundle = rt->impl->solve_challenge(
        sv_from_c(req_json), sv_from_c(user_agent), sv_from_c(cached_token), err
    );
    if (!bundle.has_value()) {
        return (err && err->status != WP_OK) ? err->status : WP_ERR_COMPATIBILITY;
    }
    std::string json_str = wp::core::sentinel::SentinelRuntime::serialize_bundle_json(*bundle);
    return wp::core::Allocator::system().make_owned_str(json_str, out_bundle_json, err);
}

wp_status_t wp_sentinel_runtime_clear(wp_sentinel_runtime_t *rt) {
    if (rt == nullptr || !rt->impl) return WP_ERR_INVALID_ARG;
    rt->impl->clear();
    return WP_OK;
}

}  // extern "C"
