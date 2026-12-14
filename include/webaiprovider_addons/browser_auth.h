#ifndef WEBAIPROVIDER_ADDONS_BROWSER_AUTH_H
#define WEBAIPROVIDER_ADDONS_BROWSER_AUTH_H

#include <stddef.h>
#include <stdint.h>

#include "../webaiprovider/abi.h"
#include "../webaiprovider/errors.h"
#include "../webaiprovider/types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define WP_BROWSER_AUTH_ABI_VERSION 1u

typedef struct wp_browser_profile {
    wp_owned_str_t family;
    wp_owned_str_t browser;
    wp_owned_str_t id;
    wp_owned_str_t name;
    wp_owned_str_t cookies_path;
    wp_owned_str_t key_file_path;
} wp_browser_profile_t;

typedef struct wp_browser_profile_list {
    wp_browser_profile_t *items;
    size_t count;
    void *alloc_ctx_;
    void (*free_fn_)(void *ctx, void *ptr);
} wp_browser_profile_list_t;

typedef struct wp_browser_cookie_entry {
    wp_owned_str_t name;
    wp_owned_str_t value;
    wp_owned_str_t domain;
    wp_owned_str_t path;
    int64_t expires_unix;
    uint8_t secure;
} wp_browser_cookie_entry_t;

typedef struct wp_browser_cookie_list {
    wp_browser_cookie_entry_t *items;
    size_t count;
    void *alloc_ctx_;
    void (*free_fn_)(void *ctx, void *ptr);
} wp_browser_cookie_list_t;

WP_API uint32_t wp_browser_auth_abi_version(void);

WP_API wp_status_t wp_browser_list_profiles(
    wp_str_view_t browser_selector,
    const wp_allocator_t *allocator,
    wp_browser_profile_list_t *out_profiles,
    wp_error_t *err
);

WP_API wp_status_t wp_browser_extract_cookies(
    wp_provider_type_t provider,
    wp_str_view_t browser_selector,
    wp_str_view_t profile_id,
    const wp_allocator_t *allocator,
    wp_browser_cookie_list_t *out_cookies,
    wp_error_t *err
);

WP_API void wp_browser_profile_list_free(wp_browser_profile_list_t *list);
WP_API void wp_browser_cookie_list_free(wp_browser_cookie_list_t *list);

#ifdef __cplusplus
}
#endif

#endif /* WEBAIPROVIDER_ADDONS_BROWSER_AUTH_H */
