#ifndef WEBAIPROVIDER_DETAILS_H
#define WEBAIPROVIDER_DETAILS_H

#include <stdint.h>

#include "abi.h"
#include "errors.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Scan inline Markdown links and images while skipping inline code spans and
 * fenced code blocks. Returns a JSON array:
 *   [{"label":"...","url":"...","is_image":false}]
 * Rejected URLs (non-http(s)/non-sandbox, credentials, control chars) are omitted.
 */
WP_API wp_status_t wp_markdown_scan_links(
    wp_str_view_t markdown,
    uint32_t max_links,
    uint32_t max_label_chars,
    wp_owned_str_t *out_links_json,
    wp_error_t *err
);

/*
 * Extract deduplicated source citations from a serialized stream-event JSON array
 * (elements with kind, text, metadata_json) followed optionally by inline Markdown links.
 * Returns JSON array: [{"url":"...","file_id":null,"title":"...","snippet":"...","cited":null}]
 */
WP_API wp_status_t wp_details_extract_sources(
    wp_str_view_t events_json,
    wp_str_view_t final_text,
    uint8_t include_markdown_links,
    wp_owned_str_t *out_sources_json,
    wp_error_t *err
);

/*
 * Extract deduplicated artifacts from serialized stream events and optional
 * sandbox:/mnt/data/... Markdown references.
 * Returns JSON array:
 *   [{"id":"...","name":"...","kind":"...","mime_type":"...","title":"...",
 *     "width":null,"height":null,"download_url":null,"content":null}]
 */
WP_API wp_status_t wp_details_extract_artifacts(
    wp_str_view_t events_json,
    wp_str_view_t final_text,
    uint8_t include_markdown_sandbox_links,
    wp_owned_str_t *out_artifacts_json,
    wp_error_t *err
);

/*
 * Extract validated HTTP(S) file references from stream event metadata.
 * Returns JSON array:
 *   [{"url":"...","name":"...","message_id":null,"media_type":null,"size_bytes":null}]
 */
WP_API wp_status_t wp_details_extract_file_references(
    wp_str_view_t events_json,
    wp_owned_str_t *out_files_json,
    wp_error_t *err
);

#ifdef __cplusplus
}
#endif

#endif /* WEBAIPROVIDER_DETAILS_H */
