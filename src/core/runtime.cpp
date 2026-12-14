#include "core/handles.hpp"

#include <cstring>

#include "core/error.hpp"

extern "C" {

void wp_runtime_options_init(wp_runtime_options_t *opts) {
    if (opts == nullptr) return;
    std::memset(opts, 0, sizeof(*opts));
    opts->struct_size = sizeof(wp_runtime_options_t);
}

wp_status_t wp_runtime_create(
    const wp_runtime_options_t *opts,
    wp_runtime_t **out_runtime,
    wp_error_t *err
) {
    if (out_runtime == nullptr) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "out_runtime must not be null");
    }
    *out_runtime = nullptr;

    wp_runtime_options_t effective{};
    wp_runtime_options_init(&effective);
    if (opts != nullptr) {
        if (opts->struct_size != sizeof(wp_runtime_options_t)) {
            return wp::core::set_error(
                err, WP_ERR_ABI_MISMATCH, "wp_runtime_options_t struct_size mismatch"
            );
        }
        effective = *opts;
    }

    wp::core::Allocator alloc;
    if (!wp::core::Allocator::from_c(effective.allocator, alloc, err)) {
        return WP_ERR_ABI_MISMATCH;
    }

    void *raw = alloc.allocate(sizeof(wp_runtime_t));
    if (raw == nullptr) {
        return wp::core::set_error(err, WP_ERR_OUT_OF_MEMORY, "Failed to allocate runtime");
    }
    try {
        *out_runtime = new (raw) wp_runtime{alloc, effective.worker_threads};
    } catch (...) {
        alloc.deallocate(raw);
        return wp::core::set_error(err, WP_ERR_OUT_OF_MEMORY, "Failed to construct runtime");
    }
    return WP_OK;
}

void wp_runtime_destroy(wp_runtime_t *runtime) {
    if (runtime == nullptr) return;
    wp::core::Allocator alloc = runtime->allocator;
    runtime->~wp_runtime();
    alloc.deallocate(runtime);
}

}  // extern "C"
