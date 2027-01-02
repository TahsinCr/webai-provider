#ifndef WEBAIPROVIDER_ABI_H
#define WEBAIPROVIDER_ABI_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define WP_ABI_VERSION_MAJOR 3u
#define WP_ABI_VERSION_MINOR 0u
#define WP_ABI_VERSION_PATCH 0u
#define WP_ABI_VERSION ((WP_ABI_VERSION_MAJOR << 16) | (WP_ABI_VERSION_MINOR << 8) | WP_ABI_VERSION_PATCH)

#define WP_VERSION_STRING "3.3.8"

#if defined(WP_STATIC)
#  define WP_API
#elif defined(_WIN32)
#  if defined(WP_EXPORTS)
#    define WP_API __declspec(dllexport)
#  else
#    define WP_API __declspec(dllimport)
#  endif
#elif (defined(__GNUC__) && __GNUC__ >= 4) || defined(__clang__)
#  define WP_API __attribute__((visibility("default")))
#else
#  define WP_API
#endif

/* Borrowed UTF-8 string slice (need not be NUL-terminated unless documented). */
typedef struct wp_str_view {
    const char *data;
    size_t len;
} wp_str_view_t;

/* Borrowed byte slice. */
typedef struct wp_bytes_view {
    const uint8_t *data;
    size_t len;
} wp_bytes_view_t;

/* Heap-allocated NUL-terminated UTF-8 string owned by the caller. Release via wp_owned_str_free(). */
typedef struct wp_owned_str {
    char *data;
    size_t len;
    void *alloc_ctx_;
    void (*free_fn_)(void *ctx, void *ptr);
} wp_owned_str_t;

/* Heap-allocated byte buffer owned by the caller. Release via wp_owned_bytes_free(). */
typedef struct wp_owned_bytes {
    uint8_t *data;
    size_t len;
    void *alloc_ctx_;
    void (*free_fn_)(void *ctx, void *ptr);
} wp_owned_bytes_t;

/* Borrowed key/value pair. */
typedef struct wp_kv {
    wp_str_view_t key;
    wp_str_view_t value;
} wp_kv_t;

/* Borrowed array of key/value pairs. */
typedef struct wp_kv_list {
    const wp_kv_t *items;
    size_t count;
} wp_kv_list_t;

/* Owned key/value array backed by a single owned backing allocation. Release via wp_owned_kv_list_free(). */
typedef struct wp_owned_kv_list {
    wp_kv_t *items;
    size_t count;
    void *backing_;
    void *alloc_ctx_;
    void (*free_fn_)(void *ctx, void *ptr);
} wp_owned_kv_list_t;

/* Optional caller-supplied allocator hooks for ABI-owned outputs and objects. */
typedef struct wp_allocator {
    uint32_t struct_size;
    void *ctx;
    void *(*alloc)(void *ctx, size_t size);
    void *(*realloc_fn)(void *ctx, void *ptr, size_t new_size);
    void (*free_fn)(void *ctx, void *ptr);
} wp_allocator_t;

/* Packed ABI version: (major << 16) | (minor << 8) | patch. */
WP_API uint32_t wp_abi_version(void);

/* Check the loaded core before passing records. Patch releases preserve the ABI. */
static inline int wp_abi_is_compatible(uint32_t loaded) {
    return (loaded >> 16) == WP_ABI_VERSION_MAJOR && (loaded >> 8) >= (WP_ABI_VERSION >> 8);
}

/* Null-terminated library semantic version string. */
WP_API const char *wp_version_string(void);

/* Release an owned string and reset its fields to zero. Safe to call with NULL or empty values. */
WP_API void wp_owned_str_free(wp_owned_str_t *str);

/* Release an owned byte buffer and reset its fields to zero. Safe to call with NULL or empty values. */
WP_API void wp_owned_bytes_free(wp_owned_bytes_t *bytes);

/* Release an owned key/value list and reset its fields to zero. Safe to call with NULL. */
WP_API void wp_owned_kv_list_free(wp_owned_kv_list_t *list);

#ifdef __cplusplus
}
#endif

#endif /* WEBAIPROVIDER_ABI_H */
