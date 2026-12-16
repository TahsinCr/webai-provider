#ifndef WEBAIPROVIDER_BROWSER_AUTH_H
#define WEBAIPROVIDER_BROWSER_AUTH_H

#include <stddef.h>
#include <stdint.h>

#include "abi.h"
#include "errors.h"
#include "types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define WP_BROWSER_AUTH_ABI_VERSION 1u

struct wp_runtime;
struct wp_cancel_token;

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

WP_API wp_status_t wp_browser_extract_cookies_from_profile(
    wp_provider_type_t provider,
    wp_str_view_t family,
    wp_str_view_t cookies_path,
    wp_str_view_t key_file_path,
    const wp_allocator_t *allocator,
    wp_browser_cookie_list_t *out_cookies,
    wp_error_t *err
);

WP_API wp_status_t wp_browser_cdp_extract_cookies(
    struct wp_runtime *runtime,
    wp_provider_type_t provider,
    wp_str_view_t cdp_http_url,
    uint32_t timeout_ms,
    struct wp_cancel_token *cancel_token,
    const wp_allocator_t *allocator,
    wp_browser_cookie_list_t *out_cookies,
    wp_error_t *err
);

WP_API wp_status_t wp_browser_login_interactive(
    struct wp_runtime *runtime,
    wp_provider_type_t provider,
    wp_str_view_t browser_selector,
    wp_str_view_t profile_id,
    uint32_t timeout_ms,
    int headless,
    struct wp_cancel_token *cancel_token,
    const wp_allocator_t *allocator,
    wp_browser_cookie_list_t *out_cookies,
    wp_error_t *err
);

WP_API wp_status_t wp_browser_account_from_browser(
    struct wp_runtime *runtime,
    wp_provider_type_t provider,
    wp_str_view_t browser_selector,
    wp_str_view_t profile_id,
    const wp_allocator_t *allocator,
    struct wp_account **out_account,
    wp_error_t *err
);

WP_API wp_status_t wp_browser_account_from_cdp(
    struct wp_runtime *runtime,
    wp_provider_type_t provider,
    wp_str_view_t cdp_http_url,
    uint32_t timeout_ms,
    struct wp_cancel_token *cancel_token,
    const wp_allocator_t *allocator,
    struct wp_account **out_account,
    wp_error_t *err
);

WP_API wp_status_t wp_browser_account_from_login(
    struct wp_runtime *runtime,
    wp_provider_type_t provider,
    wp_str_view_t browser_selector,
    wp_str_view_t profile_id,
    uint32_t timeout_ms,
    int headless,
    struct wp_cancel_token *cancel_token,
    const wp_allocator_t *allocator,
    struct wp_account **out_account,
    wp_error_t *err
);

WP_API void wp_browser_profile_list_free(wp_browser_profile_list_t *list);
WP_API void wp_browser_cookie_list_free(wp_browser_cookie_list_t *list);

#ifdef __cplusplus
}
#endif

#endif /* WEBAIPROVIDER_BROWSER_AUTH_H */
