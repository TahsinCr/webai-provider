#ifndef WEBAIPROVIDER_PAGER_H
#define WEBAIPROVIDER_PAGER_H

#include <stdint.h>

#include "abi.h"
#include "errors.h"
#include "types.h"

#ifdef __cplusplus
extern "C" {
#endif

struct wp_client;
struct wp_cancel_token;

/*
 * Filter a JSON array of items (chats, projects, responses, models) by query against
 * id/name/title/text fields using mode (case-insensitive).
 * Returns WP_ERR_AMBIGUOUS_MATCH if require_single != 0 and multiple items match.
 */
WP_API wp_status_t wp_query_items_json(
    wp_str_view_t items_json,
    wp_str_view_t query,
    wp_match_mode_t mode,
    uint8_t require_single,
    uint32_t limit,
    wp_owned_str_t *out_items_json,
    wp_error_t *err
);

/*
 * Aggregate top-level chats and project-scoped chats in bounded pages while guarding
 * against repeated cursors and infinite paging.
 * Emits JSON array of normalized chat objects (preserving top-level order and enriching
 * duplicate IDs with project_id).
 */
WP_API wp_status_t wp_chats_list_all_with_projects(
    struct wp_client *client,
    uint32_t limit,
    uint32_t project_limit,
    uint32_t page_size,
    uint32_t max_pages,
    struct wp_cancel_token *cancel,
    wp_owned_str_t *out_chats_json,
    wp_error_t *err
);

#ifdef __cplusplus
}
#endif

#endif /* WEBAIPROVIDER_PAGER_H */
