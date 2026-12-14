#ifndef WEBAIPROVIDER_TRANSPORT_H
#define WEBAIPROVIDER_TRANSPORT_H

#include <stddef.h>
#include <stdint.h>

#include "abi.h"
#include "errors.h"
#include "types.h"

#ifdef __cplusplus
extern "C" {
#endif

struct wp_runtime;
struct wp_cancel_token;

typedef struct wp_transport_config {
    uint32_t struct_size;
    uint32_t connect_timeout_ms;
    uint32_t read_timeout_ms;
    size_t max_response_bytes;
    size_t max_stream_bytes;      /* 0 = unlimited */
    wp_str_view_t impersonate_profile;
    wp_str_view_t proxy_url;
    uint8_t allow_ipv6;
    uint8_t verify_tls;
    uint8_t allow_private_ips;    /* 0 = enforce public/localhost SSRF guard */
    uint8_t trust_env_proxy;      /* 1 = honor HTTP_PROXY/HTTPS_PROXY/NO_PROXY */
} wp_transport_config_t;

typedef struct wp_http_request {
    uint32_t struct_size;
    wp_str_view_t method;
    wp_str_view_t url;            /* relative path ("/v1/...") or same-origin URL */
    wp_kv_list_t headers;
    wp_kv_list_t cookies;
    wp_bytes_view_t body;
    uint32_t timeout_ms;          /* 0 = use transport config default */
    uint8_t check_status;         /* 1 = map HTTP error statuses to wp_status_t */
} wp_http_request_t;

typedef struct wp_http_response {
    uint32_t struct_size;
    uint32_t status_code;
    wp_owned_bytes_t body;
    wp_owned_kv_list_t headers;
} wp_http_response_t;

typedef struct wp_http_head {
    uint32_t struct_size;
    uint32_t status_code;
    wp_kv_list_t headers;
} wp_http_head_t;

/* Return 0 to continue, non-zero to abort cleanly. */
typedef int (*wp_http_head_cb)(const wp_http_head_t *head, void *userdata);
typedef int (*wp_http_chunk_cb)(wp_bytes_view_t chunk, void *userdata);

/* Optional caller-supplied transport vtable (useful for custom/mock/mobile networking). */
typedef struct wp_transport_vtable {
    uint32_t struct_size;
    void *ctx;
    wp_status_t (*request_buffered)(
        void *ctx,
        const wp_http_request_t *req,
        wp_http_response_t *out_resp,
        wp_error_t *err
    );
    wp_status_t (*request_stream)(
        void *ctx,
        const wp_http_request_t *req,
        wp_http_chunk_cb on_chunk,
        void *chunk_userdata,
        uint32_t *out_status_code,
        wp_error_t *err
    );
    void (*destroy_ctx)(void *ctx);
} wp_transport_vtable_t;

typedef struct wp_transport wp_transport_t;
typedef struct wp_ws wp_ws_t;

typedef enum wp_ws_frame_flags {
    WP_WS_TEXT = 1u,
    WP_WS_BINARY = 2u,
    WP_WS_CONT = 4u,
    WP_WS_CLOSE = 8u,
    WP_WS_PING = 16u,
    WP_WS_PONG = 32u
} wp_ws_frame_flags_t;

WP_API void wp_transport_config_init(wp_transport_config_t *cfg);
WP_API void wp_http_request_init(wp_http_request_t *req);
WP_API void wp_http_response_free(wp_http_response_t *resp);
WP_API wp_str_view_t wp_http_response_header(const wp_http_response_t *resp, wp_str_view_t name);

/* --- Native Origin-Scoped HTTP/2 + HTTP/3 + TLS Transport --- */

WP_API wp_status_t wp_transport_create(
    struct wp_runtime *runtime,
    wp_str_view_t origin,
    const wp_transport_config_t *cfg,
    const wp_transport_vtable_t *custom_vtable,
    wp_transport_t **out_transport,
    wp_error_t *err
);
WP_API wp_str_view_t wp_transport_origin(const wp_transport_t *transport);
WP_API wp_status_t wp_transport_send(
    wp_transport_t *transport,
    const wp_http_request_t *req,
    struct wp_cancel_token *cancel_token,
    wp_http_response_t *out_resp,
    wp_timing_snapshot_t *out_timing,
    wp_error_t *err
);
WP_API wp_status_t wp_transport_stream(
    wp_transport_t *transport,
    const wp_http_request_t *req,
    struct wp_cancel_token *cancel_token,
    wp_http_head_cb on_head,
    wp_http_chunk_cb on_chunk,
    void *userdata,
    wp_timing_snapshot_t *out_timing,
    wp_error_t *err
);
WP_API void wp_transport_record_rate_limit(wp_transport_t *transport, int64_t retry_after_ms);
WP_API void wp_transport_destroy(wp_transport_t *transport);

/* --- Native WebSocket Client (libcurl curl_ws_*) --- */

WP_API wp_status_t wp_ws_connect(
    struct wp_runtime *runtime,
    wp_str_view_t url,
    wp_kv_list_t headers,
    const wp_transport_config_t *cfg,
    struct wp_cancel_token *cancel_token,
    wp_ws_t **out_ws,
    wp_error_t *err
);
WP_API wp_status_t wp_ws_send(
    wp_ws_t *ws,
    wp_bytes_view_t payload,
    uint32_t flags,
    wp_error_t *err
);
WP_API wp_status_t wp_ws_recv(
    wp_ws_t *ws,
    uint32_t timeout_ms,
    struct wp_cancel_token *cancel_token,
    wp_owned_bytes_t *out_payload,
    uint32_t *out_flags,
    wp_error_t *err
);
WP_API wp_status_t wp_ws_close(wp_ws_t *ws, wp_error_t *err);
WP_API void wp_ws_destroy(wp_ws_t *ws);

/* --- Retry-After & Bounded LZ4 Utilities --- */

WP_API wp_status_t wp_retry_after_parse(
    wp_str_view_t value,
    int64_t now_unix_sec,
    int64_t *out_delay_ms
);
WP_API wp_status_t wp_lz4_compress(
    wp_bytes_view_t src,
    const wp_allocator_t *allocator,
    wp_owned_bytes_t *out_compressed,
    wp_error_t *err
);
WP_API wp_status_t wp_lz4_decompress(
    wp_bytes_view_t src,
    size_t max_output_bytes,
    const wp_allocator_t *allocator,
    wp_owned_bytes_t *out_plain,
    wp_error_t *err
);

/* --- Bounded incremental Server-Sent Events (SSE) decoder --- */

typedef struct wp_sse_decoder wp_sse_decoder_t;

typedef struct wp_sse_config {
    uint32_t struct_size;
    size_t max_event_bytes;       /* default: 2,000,000 */
    size_t max_data_lines;        /* default: 65,536 */
    uint8_t strict_utf8;          /* 0 = replace invalid UTF-8 with U+FFFD, 1 = fail */
} wp_sse_config_t;

typedef struct wp_sse_frame {
    wp_str_view_t data;
    wp_str_view_t event;
    wp_str_view_t id;
    uint8_t has_id;
    int64_t retry_ms;
    uint8_t has_retry;
} wp_sse_frame_t;

/* Return 0 to continue feeding, non-zero to stop early with WP_OK. */
typedef int (*wp_sse_frame_cb)(const wp_sse_frame_t *frame, void *userdata);

WP_API void wp_sse_config_init(wp_sse_config_t *cfg);
WP_API wp_status_t wp_sse_decoder_create(
    const wp_sse_config_t *cfg,
    const wp_allocator_t *allocator,
    wp_sse_decoder_t **out_decoder,
    wp_error_t *err
);
WP_API wp_status_t wp_sse_decoder_feed(
    wp_sse_decoder_t *decoder,
    wp_bytes_view_t chunk,
    uint8_t final_chunk,
    wp_sse_frame_cb on_frame,
    void *userdata,
    wp_error_t *err
);
WP_API void wp_sse_decoder_destroy(wp_sse_decoder_t *decoder);

/* --- Bounded incremental UTF-16-counted JSPB decoder --- */

typedef struct wp_jspb_decoder wp_jspb_decoder_t;

typedef struct wp_jspb_config {
    uint32_t struct_size;
    wp_str_view_t prefix;                 /* anti-XSSI prefix, e.g. ")]}'" */
    size_t max_frame_units;               /* default: 8 * 1024 * 1024 */
    uint8_t length_includes_separator;    /* non-zero if protocol counts '\n' in length */
} wp_jspb_config_t;

/* Return 0 to continue feeding, non-zero to stop early with WP_OK. */
typedef int (*wp_jspb_frame_cb)(wp_str_view_t json_payload, void *userdata);

WP_API void wp_jspb_config_init(wp_jspb_config_t *cfg);
WP_API wp_status_t wp_jspb_decoder_create(
    const wp_jspb_config_t *cfg,
    const wp_allocator_t *allocator,
    wp_jspb_decoder_t **out_decoder,
    wp_error_t *err
);
WP_API wp_status_t wp_jspb_decoder_feed(
    wp_jspb_decoder_t *decoder,
    wp_bytes_view_t chunk,
    uint8_t final_chunk,
    wp_jspb_frame_cb on_frame,
    void *userdata,
    wp_error_t *err
);
WP_API void wp_jspb_decoder_destroy(wp_jspb_decoder_t *decoder);

#ifdef __cplusplus
}
#endif

#endif /* WEBAIPROVIDER_TRANSPORT_H */
