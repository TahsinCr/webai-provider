#ifndef WEBAIPROVIDER_MODELS_H
#define WEBAIPROVIDER_MODELS_H

#include <stdint.h>

#include "abi.h"
#include "errors.h"
#include "types.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Search normalized or raw model catalogs case-insensitively by id/slug/title/name.
 * When require_single != 0 and multiple models match, returns WP_ERR_AMBIGUOUS_MATCH.
 * Returns JSON array of matching model objects.
 */
WP_API wp_status_t wp_models_search(
    wp_str_view_t catalog_json,
    wp_str_view_t query,
    wp_match_mode_t mode,
    uint8_t require_single,
    wp_owned_str_t *out_matches_json,
    wp_error_t *err
);

/*
 * Resolve a model + effort selection from a dynamic catalog JSON with optional
 * static fallback JSON (used when catalog is absent/stale or when a model carries
 * typed static fallback metadata).
 * Returns JSON:
 *   {"model_id":"...","model_title":"...","effort_id":"...","effort_title":"...","from_catalog":true}
 */
WP_API wp_status_t wp_models_resolve_selection(
    wp_str_view_t catalog_json,
    wp_str_view_t requested_model_id,
    wp_str_view_t requested_effort_id,
    wp_str_view_t static_fallback_json,
    wp_owned_str_t *out_selection_json,
    wp_error_t *err
);

#ifdef __cplusplus
}
#endif

#endif /* WEBAIPROVIDER_MODELS_H */
