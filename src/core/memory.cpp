#include "core/memory.hpp"
#include "core/error.hpp"

namespace wp::core {

bool Allocator::from_c(const wp_allocator_t *c_alloc, Allocator &out, wp_error_t *err) {
    if (c_alloc == nullptr) {
        out = system();
        return true;
    }
    if (c_alloc->struct_size != sizeof(wp_allocator_t)) {
        set_error(err, WP_ERR_ABI_MISMATCH, "wp_allocator_t struct_size mismatch");
        return false;
    }
    if (c_alloc->alloc == nullptr || c_alloc->free_fn == nullptr) {
        set_error(err, WP_ERR_INVALID_ARG, "wp_allocator_t requires non-null alloc and free_fn");
        return false;
    }
    out = Allocator{
        c_alloc->ctx,
        c_alloc->alloc,
        c_alloc->realloc_fn,
        c_alloc->free_fn,
    };
    return true;
}

wp_status_t Allocator::make_owned_str(
    std::string_view sv, wp_owned_str_t *out, wp_error_t *err
) const noexcept {
    if (out == nullptr) {
        return set_error(err, WP_ERR_INVALID_ARG, "Output string pointer is null");
    }
    wp_owned_str_free(out);
    char *copy = dup_cstr(sv, &out->len);
    if (copy == nullptr) {
        return set_error(err, WP_ERR_OUT_OF_MEMORY, "Out of memory allocating string");
    }
    out->data = copy;
    out->alloc_ctx_ = ctx;
    out->free_fn_ = free_fn;
    return WP_OK;
}

wp_status_t Allocator::make_owned_bytes(
    const uint8_t *data, size_t len, wp_owned_bytes_t *out, wp_error_t *err
) const noexcept {
    if (out == nullptr) {
        return set_error(err, WP_ERR_INVALID_ARG, "Output bytes pointer is null");
    }
    wp_owned_bytes_free(out);
    if (len == 0) {
        return WP_OK;
    }
    if (data == nullptr) {
        return set_error(err, WP_ERR_INVALID_ARG, "Input byte pointer is null");
    }
    auto *copy = static_cast<uint8_t *>(allocate(len));
    if (copy == nullptr) {
        return set_error(err, WP_ERR_OUT_OF_MEMORY, "Out of memory allocating byte buffer");
    }
    std::memcpy(copy, data, len);
    out->data = copy;
    out->len = len;
    out->alloc_ctx_ = ctx;
    out->free_fn_ = free_fn;
    return WP_OK;
}

wp_status_t Allocator::make_owned_kv_list(
    const std::vector<std::pair<std::string, std::string>> &entries,
    wp_owned_kv_list_t *out,
    wp_error_t *err
) const noexcept {
    if (out == nullptr) {
        return set_error(err, WP_ERR_INVALID_ARG, "Output kv list pointer is null");
    }
    wp_owned_kv_list_free(out);
    if (entries.empty()) {
        return WP_OK;
    }

    size_t str_bytes = 0;
    for (const auto &kv : entries) {
        str_bytes += kv.first.size() + 1 + kv.second.size() + 1;
    }
    const size_t items_bytes = entries.size() * sizeof(wp_kv_t);
    auto *backing = static_cast<uint8_t *>(allocate(items_bytes + str_bytes));
    if (backing == nullptr) {
        return set_error(err, WP_ERR_OUT_OF_MEMORY, "Out of memory allocating key-value list");
    }

    auto *items = reinterpret_cast<wp_kv_t *>(backing);
    char *cursor = reinterpret_cast<char *>(backing + items_bytes);
    for (size_t i = 0; i < entries.size(); ++i) {
        const auto &kv = entries[i];
        if (!kv.first.empty()) {
            std::memcpy(cursor, kv.first.data(), kv.first.size());
        }
        cursor[kv.first.size()] = '\0';
        items[i].key = wp_str_view_t{cursor, kv.first.size()};
        cursor += kv.first.size() + 1;

        if (!kv.second.empty()) {
            std::memcpy(cursor, kv.second.data(), kv.second.size());
        }
        cursor[kv.second.size()] = '\0';
        items[i].value = wp_str_view_t{cursor, kv.second.size()};
        cursor += kv.second.size() + 1;
    }

    out->items = items;
    out->count = entries.size();
    out->backing_ = backing;
    out->alloc_ctx_ = ctx;
    out->free_fn_ = free_fn;
    return WP_OK;
}

}  // namespace wp::core

extern "C" {

void wp_owned_str_free(wp_owned_str_t *str) {
    if (str == nullptr) return;
    if (str->data != nullptr) {
        if (str->free_fn_ != nullptr) {
            str->free_fn_(str->alloc_ctx_, str->data);
        } else {
            std::free(str->data);
        }
    }
    str->data = nullptr;
    str->len = 0;
    str->alloc_ctx_ = nullptr;
    str->free_fn_ = nullptr;
}

void wp_owned_bytes_free(wp_owned_bytes_t *bytes) {
    if (bytes == nullptr) return;
    if (bytes->data != nullptr) {
        if (bytes->free_fn_ != nullptr) {
            bytes->free_fn_(bytes->alloc_ctx_, bytes->data);
        } else {
            std::free(bytes->data);
        }
    }
    bytes->data = nullptr;
    bytes->len = 0;
    bytes->alloc_ctx_ = nullptr;
    bytes->free_fn_ = nullptr;
}

void wp_owned_kv_list_free(wp_owned_kv_list_t *list) {
    if (list == nullptr) return;
    if (list->backing_ != nullptr) {
        if (list->free_fn_ != nullptr) {
            list->free_fn_(list->alloc_ctx_, list->backing_);
        } else {
            std::free(list->backing_);
        }
    }
    list->items = nullptr;
    list->count = 0;
    list->backing_ = nullptr;
    list->alloc_ctx_ = nullptr;
    list->free_fn_ = nullptr;
}

}  // extern "C"
