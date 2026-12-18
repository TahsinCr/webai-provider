#ifndef WEBAIPROVIDER_STORE_H
#define WEBAIPROVIDER_STORE_H

#include "abi.h"
#include "errors.h"

#ifdef __cplusplus
extern "C" {
#endif

struct wp_runtime;
typedef struct wp_store wp_store_t;

/* Create an in-memory thread-safe credential/session store. */
WP_API wp_status_t wp_store_create_memory(
    struct wp_runtime *runtime,
    wp_store_t **out_store,
    wp_error_t *err
);

/*
 * Create a file-backed atomic credential/session store.
 * POSIX writes enforce 0600 permissions, O_NOFOLLOW, and symlink rejection.
 */
WP_API wp_status_t wp_store_create_file(
    struct wp_runtime *runtime,
    wp_str_view_t file_path,
    wp_store_t **out_store,
    wp_error_t *err
);

/* Save or overwrite a JSON payload under key. Thread-safe across callers. */
WP_API wp_status_t wp_store_save(
    wp_store_t *store,
    wp_str_view_t key,
    wp_str_view_t payload_json,
    wp_error_t *err
);

/*
 * Load stored JSON payload for key.
 * Returns WP_ERR_REMOTE_NOT_FOUND when the key is absent.
 */
WP_API wp_status_t wp_store_load(
    wp_store_t *store,
    wp_str_view_t key,
    wp_owned_str_t *out_payload_json,
    wp_error_t *err
);

/* Delete a stored key (succeeds idempotently if absent). */
WP_API wp_status_t wp_store_delete(
    wp_store_t *store,
    wp_str_view_t key,
    wp_error_t *err
);

/* List all stored keys as a sorted JSON array of strings. */
WP_API wp_status_t wp_store_list_keys(
    wp_store_t *store,
    wp_owned_str_t *out_keys_json,
    wp_error_t *err
);

WP_API void wp_store_destroy(wp_store_t *store);

#ifdef __cplusplus
}
#endif

#endif /* WEBAIPROVIDER_STORE_H */
