#ifndef WEBAIPROVIDER_OPERATION_H
#define WEBAIPROVIDER_OPERATION_H

#include <stddef.h>
#include <stdint.h>

#include "abi.h"
#include "errors.h"
#include "types.h"

#ifdef __cplusplus
extern "C" {
#endif

struct wp_client;
struct wp_reactor;
struct wp_chat_send_options;
struct wp_stream_event;
struct wp_cancel_token;

typedef struct wp_operation wp_operation_t;

typedef void (*wp_operation_notify_cb)(
    wp_operation_t *op,
    wp_operation_state_t state,
    uint64_t latest_seq,
    void *userdata
);

typedef struct wp_operation_options {
    uint32_t struct_size;
    uint32_t high_watermark;
    uint32_t low_watermark;
    uint8_t replay_enabled;
    struct wp_cancel_token *cancel_token;
} wp_operation_options_t;

WP_API void wp_operation_options_init(wp_operation_options_t *opts);

WP_API wp_status_t wp_operation_create(
    struct wp_client *client,
    const struct wp_chat_send_options *send_opts,
    const wp_operation_options_t *op_opts,
    wp_operation_t **out_op,
    wp_error_t *err
);

WP_API wp_status_t wp_operation_set_send_options(
    wp_operation_t *op,
    const struct wp_chat_send_options *send_opts,
    wp_error_t *err
);

WP_API wp_status_t wp_operation_begin_prepare(wp_operation_t *op, wp_error_t *err);

WP_API wp_status_t wp_operation_fail_prepare(
    wp_operation_t *op,
    wp_status_t status,
    wp_str_view_t message,
    wp_error_t *err
);

WP_API wp_status_t wp_operation_start(
    wp_operation_t *op,
    struct wp_reactor *reactor,
    wp_error_t *err
);

WP_API wp_status_t wp_operation_run_blocking(wp_operation_t *op, wp_error_t *err);

WP_API wp_status_t wp_operation_push_event(
    wp_operation_t *op,
    const struct wp_stream_event *event,
    uint8_t *out_should_pause,
    wp_error_t *err
);

WP_API void wp_operation_finish(
    wp_operation_t *op,
    wp_status_t final_status,
    const wp_error_t *final_err,
    const wp_timing_snapshot_t *timing
);

WP_API void wp_operation_cancel(wp_operation_t *op);

WP_API wp_operation_state_t wp_operation_state(const wp_operation_t *op);

WP_API uint8_t wp_operation_is_done(const wp_operation_t *op);

WP_API wp_status_t wp_operation_error(const wp_operation_t *op, wp_error_t *out_err);

WP_API wp_status_t wp_operation_timing(
    const wp_operation_t *op,
    wp_timing_snapshot_t *out_timing
);

WP_API wp_status_t wp_operation_register_observer(
    wp_operation_t *op,
    uint64_t *out_observer_id,
    wp_error_t *err
);

WP_API void wp_operation_unregister_observer(wp_operation_t *op, uint64_t observer_id);

WP_API wp_status_t wp_operation_poll_events(
    wp_operation_t *op,
    uint64_t from_seq,
    uint32_t max_events,
    wp_owned_str_t *out_events_json,
    uint64_t *out_next_seq,
    uint8_t *out_eof,
    wp_error_t *err
);

WP_API wp_status_t wp_operation_wait_events(
    wp_operation_t *op,
    uint64_t from_seq,
    uint32_t max_events,
    int64_t timeout_ms,
    struct wp_cancel_token *waiter_cancel,
    wp_owned_str_t *out_events_json,
    uint64_t *out_next_seq,
    uint8_t *out_eof,
    wp_error_t *err
);

WP_API wp_status_t wp_operation_ack_events(
    wp_operation_t *op,
    uint64_t observer_id,
    uint64_t acked_seq
);

WP_API wp_status_t wp_operation_wait_stage(
    wp_operation_t *op,
    wp_operation_state_t target_state,
    int64_t timeout_ms,
    struct wp_cancel_token *waiter_cancel,
    wp_operation_state_t *out_state,
    wp_error_t *err
);

WP_API wp_status_t wp_operation_subscribe_notify(
    wp_operation_t *op,
    wp_operation_notify_cb cb,
    void *userdata,
    uint64_t *out_sub_id,
    wp_error_t *err
);

WP_API void wp_operation_unsubscribe_notify(wp_operation_t *op, uint64_t sub_id);

WP_API wp_status_t wp_operation_snapshot_response(
    const wp_operation_t *op,
    wp_owned_str_t *out_response_json,
    wp_error_t *err
);

WP_API void wp_operation_destroy(wp_operation_t *op);

#ifdef __cplusplus
}
#endif

#endif /* WEBAIPROVIDER_OPERATION_H */
