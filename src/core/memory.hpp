#ifndef WEBAIPROVIDER_CORE_MEMORY_HPP
#define WEBAIPROVIDER_CORE_MEMORY_HPP

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "webaiprovider/abi.h"
#include "webaiprovider/errors.h"

namespace wp::core {

struct Allocator {
    void *ctx = nullptr;
    void *(*alloc_fn)(void *, size_t) = nullptr;
    void *(*realloc_fn)(void *, void *, size_t) = nullptr;
    void (*free_fn)(void *, void *) = nullptr;

    static Allocator system() noexcept {
        return Allocator{nullptr, &default_alloc, &default_realloc, &default_free};
    }

    static bool from_c(const wp_allocator_t *c_alloc, Allocator &out, wp_error_t *err);

    void *allocate(size_t size) const noexcept {
        size_t n = size == 0 ? 1 : size;
        return alloc_fn ? alloc_fn(ctx, n) : std::malloc(n);
    }

    void deallocate(void *ptr) const noexcept {
        if (ptr == nullptr) return;
        if (free_fn) {
            free_fn(ctx, ptr);
        } else {
            std::free(ptr);
        }
    }

    char *dup_cstr(std::string_view sv, size_t *out_len = nullptr) const noexcept {
        char *buf = static_cast<char *>(allocate(sv.size() + 1));
        if (buf == nullptr) return nullptr;
        if (!sv.empty()) {
            std::memcpy(buf, sv.data(), sv.size());
        }
        buf[sv.size()] = '\0';
        if (out_len) *out_len = sv.size();
        return buf;
    }

    wp_status_t make_owned_str(std::string_view sv, wp_owned_str_t *out, wp_error_t *err) const noexcept;
    wp_status_t make_owned_bytes(
        const uint8_t *data, size_t len, wp_owned_bytes_t *out, wp_error_t *err
    ) const noexcept;
    wp_status_t make_owned_kv_list(
        const std::vector<std::pair<std::string, std::string>> &entries,
        wp_owned_kv_list_t *out,
        wp_error_t *err
    ) const noexcept;

private:
    static void *default_alloc(void *, size_t size) noexcept { return std::malloc(size); }
    static void *default_realloc(void *, void *ptr, size_t size) noexcept {
        return std::realloc(ptr, size);
    }
    static void default_free(void *, void *ptr) noexcept { std::free(ptr); }
};

}  // namespace wp::core

#endif  // WEBAIPROVIDER_CORE_MEMORY_HPP
