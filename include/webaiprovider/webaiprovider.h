#ifndef WEBAIPROVIDER_WEBAIPROVIDER_H
#define WEBAIPROVIDER_WEBAIPROVIDER_H

#include <stddef.h>
#include <stdint.h>

#include "abi.h"
#include "details.h"
#include "errors.h"
#include "models.h"
#include "operation.h"
#include "pager.h"
#include "reactor.h"
#include "store.h"
#include "transport.h"
#include "types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Opaque engine handles. */
typedef struct wp_runtime wp_runtime_t;
typedef struct wp_cancel_token wp_cancel_token_t;
typedef struct wp_account wp_account_t;
typedef struct wp_client wp_client_t;
typedef struct wp_stream wp_stream_t;
typedef struct wp_audio_stream wp_audio_stream_t;

/* --- Runtime --- */

typedef struct wp_runtime_options {
    uint32_t struct_size;
    uint32_t worker_threads;      /* 0 = auto */
    const wp_allocator_t *allocator;
} wp_runtime_options_t;

WP_API void wp_runtime_options_init(wp_runtime_options_t *opts);
WP_API wp_status_t wp_runtime_create(
    const wp_runtime_options_t *opts,
    wp_runtime_t **out_runtime,
    wp_error_t *err
);
WP_API void wp_runtime_destroy(wp_runtime_t *runtime);

/* --- Cooperative lock-free cancellation token --- */

WP_API wp_status_t wp_cancel_token_create(
    const wp_allocator_t *allocator,
    wp_cancel_token_t **out_token,
    wp_error_t *err
);
WP_API wp_status_t wp_cancel_token_create_child(
    const wp_cancel_token_t *parent,
    const wp_allocator_t *allocator,
    wp_cancel_token_t **out_child,
    wp_error_t *err
);
WP_API void wp_cancel_token_cancel(wp_cancel_token_t *token);
WP_API uint8_t wp_cancel_token_is_cancelled(const wp_cancel_token_t *token);
WP_API void wp_cancel_token_destroy(wp_cancel_token_t *token);

/* --- Cookie Policy & Account --- */

WP_API wp_status_t wp_cookie_policy_get(
    wp_provider_type_t provider,
    wp_cookie_policy_info_t *out_info,
    wp_error_t *err
);
WP_API wp_status_t wp_cookie_policy_validate(
    wp_provider_type_t provider,
    wp_kv_list_t cookies,
    wp_error_t *err
);

typedef struct wp_account_options {
    uint32_t struct_size;
    wp_provider_type_t provider;
    wp_str_view_t id;             /* optional; generated UUID if empty */
    wp_str_view_t name;
    wp_kv_list_t cookies;
    uint8_t is_active;
} wp_account_options_t;

WP_API void wp_account_options_init(wp_account_options_t *opts);
WP_API wp_status_t wp_account_create(
    wp_runtime_t *runtime,
    const wp_account_options_t *opts,
    wp_account_t **out_account,
    wp_error_t *err
);
WP_API wp_provider_type_t wp_account_provider(const wp_account_t *account);
WP_API wp_str_view_t wp_account_id(const wp_account_t *account);
WP_API wp_str_view_t wp_account_name(const wp_account_t *account);
WP_API wp_status_t wp_account_session_fingerprint(
    const wp_account_t *account,
    wp_owned_str_t *out_sha256_hex,
    wp_error_t *err
);
WP_API void wp_account_destroy(wp_account_t *account);

/* --- Provider Client Lifecycle --- */

typedef struct wp_client_options {
    uint32_t struct_size;
    wp_transport_config_t transport;
    const wp_transport_vtable_t *custom_transport; /* optional */
    wp_str_view_t origin_override;                 /* optional custom origin for tests/proxies */
} wp_client_options_t;

WP_API void wp_client_options_init(wp_client_options_t *opts);
WP_API wp_status_t wp_client_create(
    wp_runtime_t *runtime,
    const wp_account_t *account,
    const wp_client_options_t *opts,
    wp_client_t **out_client,
    wp_error_t *err
);
WP_API wp_status_t wp_client_attach_reactor(
    wp_client_t *client,
    wp_reactor_t *reactor,
    wp_error_t *err
);
WP_API wp_reactor_t *wp_client_reactor(const wp_client_t *client);

WP_API wp_status_t wp_client_open(wp_client_t *client, wp_error_t *err);
WP_API wp_status_t wp_client_close(wp_client_t *client, wp_error_t *err);
WP_API wp_lifecycle_state_t wp_client_lifecycle_state(const wp_client_t *client);
WP_API wp_provider_type_t wp_client_provider(const wp_client_t *client);
WP_API wp_capability_mask_t wp_client_capabilities(const wp_client_t *client);
WP_API uint8_t wp_client_has_capability(const wp_client_t *client, wp_capability_t cap);
WP_API void wp_client_destroy(wp_client_t *client);

/* --- Uniform Resource Operations (Canonical Cross-Language API Surface) --- */

typedef struct wp_stream_event {
    uint32_t struct_size;
    wp_stream_event_kind_t kind;
    wp_operation_state_t operation_state;
    wp_str_view_t part_id;
    wp_str_view_t text;
    wp_str_view_t metadata_json;
    wp_research_status_t research_status;
} wp_stream_event_t;

/* Return 0 to continue streaming, non-zero to cancel. */
typedef int (*wp_stream_event_cb)(const wp_stream_event_t *event, void *userdata);

typedef struct wp_chat_send_options {
    uint32_t struct_size;
    wp_str_view_t chat_id;           /* empty creates a new conversation */
    wp_str_view_t prompt;
    wp_str_view_t model;
    wp_str_view_t effort;
    wp_tool_kind_t tool;
    uint32_t tool_timeout_ms;
    uint8_t temporary;
    wp_cancel_token_t *cancel_token;
    wp_message_action_t action;      /* WP_ACTION_SEND (default), WP_ACTION_EDIT, WP_ACTION_RETRY */
    wp_str_view_t target_message_id; /* required for WP_ACTION_EDIT and WP_ACTION_RETRY */
    const wp_attachment_input_t *attachments;
    size_t attachment_count;
    wp_str_view_t project_id;
} wp_chat_send_options_t;

WP_API void wp_chat_send_options_init(wp_chat_send_options_t *opts);

WP_API wp_status_t wp_chats_send_stream(
    wp_client_t *client,
    const wp_chat_send_options_t *opts,
    wp_stream_event_cb on_event,
    void *userdata,
    wp_timing_snapshot_t *out_timing,
    wp_error_t *err
);
WP_API wp_status_t wp_chats_list_page(
    wp_client_t *client,
    wp_str_view_t cursor,
    uint32_t limit,
    wp_owned_str_t *out_page_json,
    wp_error_t *err
);
WP_API wp_status_t wp_chats_get(
    wp_client_t *client,
    wp_str_view_t chat_id,
    wp_owned_str_t *out_chat_json,
    wp_error_t *err
);
WP_API wp_status_t wp_chats_rename(
    wp_client_t *client,
    wp_str_view_t chat_id,
    wp_str_view_t title,
    wp_error_t *err
);
WP_API wp_status_t wp_chats_delete(
    wp_client_t *client,
    wp_str_view_t chat_id,
    wp_error_t *err
);
WP_API wp_status_t wp_chats_branch(
    wp_client_t *client,
    wp_str_view_t chat_id,
    wp_str_view_t message_id,
    wp_owned_str_t *out_chat_json,
    wp_error_t *err
);
WP_API wp_status_t wp_chats_move_to_project(
    wp_client_t *client,
    wp_str_view_t chat_id,
    wp_str_view_t project_id,     /* empty removes chat from its current project */
    wp_error_t *err
);
WP_API wp_status_t wp_chats_download_resource(
    wp_client_t *client,
    wp_str_view_t chat_id,
    wp_str_view_t resource_uri,
    wp_owned_bytes_t *out_bytes,
    wp_owned_str_t *out_mime_type, /* optional; may be NULL */
    wp_error_t *err
);

WP_API wp_status_t wp_models_list(
    wp_client_t *client,
    uint8_t force_refresh,
    wp_owned_str_t *out_models_json,
    wp_error_t *err
);
WP_API wp_status_t wp_projects_list_page(
    wp_client_t *client,
    wp_str_view_t cursor,
    uint32_t limit,
    wp_owned_str_t *out_page_json,
    wp_error_t *err
);
WP_API wp_status_t wp_projects_get(
    wp_client_t *client,
    wp_str_view_t project_id,
    wp_owned_str_t *out_project_json,
    wp_error_t *err
);
typedef struct wp_project_create_options {
    uint32_t struct_size;
    uint8_t memory_share; /* 1 = shared/global memory (default), 0 = project-only */
} wp_project_create_options_t;

WP_API void wp_project_create_options_init(wp_project_create_options_t *opts);

WP_API wp_status_t wp_projects_create(
    wp_client_t *client,
    wp_str_view_t name,
    wp_str_view_t instructions,
    wp_owned_str_t *out_project_json,
    wp_error_t *err
);
WP_API wp_status_t wp_projects_create_with_options(
    wp_client_t *client,
    wp_str_view_t name,
    wp_str_view_t instructions,
    const wp_project_create_options_t *opts,
    wp_owned_str_t *out_project_json,
    wp_error_t *err
);
WP_API wp_status_t wp_projects_update(
    wp_client_t *client,
    wp_str_view_t project_id,
    wp_str_view_t name,
    wp_str_view_t instructions,
    wp_owned_str_t *out_project_json,
    wp_error_t *err
);
WP_API wp_status_t wp_projects_delete(
    wp_client_t *client,
    wp_str_view_t project_id,
    wp_error_t *err
);
WP_API wp_status_t wp_projects_attachments_list(
    wp_client_t *client,
    wp_str_view_t project_id,
    wp_owned_str_t *out_list_json,
    wp_error_t *err
);
WP_API wp_status_t wp_projects_attachments_upload(
    wp_client_t *client,
    wp_str_view_t project_id,
    wp_str_view_t filename,
    wp_str_view_t mime_type,
    wp_bytes_view_t data,
    wp_owned_str_t *out_attachment_json,
    wp_error_t *err
);
WP_API wp_status_t wp_projects_attachments_delete(
    wp_client_t *client,
    wp_str_view_t project_id,
    wp_str_view_t attachment_id,
    wp_error_t *err
);
WP_API void wp_audio_config_init(wp_audio_config_t *config);
WP_API wp_status_t wp_audio_inspect(
    const uint8_t *audio_bytes,
    size_t audio_len,
    wp_str_view_t filename,
    wp_audio_format_t format_hint,
    uint32_t sample_rate_hz,
    uint16_t channels,
    wp_owned_str_t *out_info_json,
    wp_error_t *err
);
WP_API wp_status_t wp_audio_limits_for_provider(
    wp_provider_type_t provider,
    wp_owned_str_t *out_limits_json,
    wp_error_t *err
);
WP_API wp_status_t wp_audio_limits(
    wp_client_t *client,
    wp_owned_str_t *out_limits_json,
    wp_error_t *err
);
WP_API wp_status_t wp_audio_validate_for_provider(
    wp_provider_type_t provider,
    const uint8_t *audio_bytes,
    size_t audio_len,
    wp_str_view_t filename,
    wp_audio_format_t format_hint,
    uint32_t sample_rate_hz,
    uint16_t channels,
    wp_owned_str_t *out_info_json,
    wp_error_t *err
);
WP_API wp_status_t wp_audio_validate(
    wp_client_t *client,
    const uint8_t *audio_bytes,
    size_t audio_len,
    wp_str_view_t filename,
    wp_audio_format_t format_hint,
    uint32_t sample_rate_hz,
    uint16_t channels,
    wp_owned_str_t *out_info_json,
    wp_error_t *err
);

typedef void (*wp_audio_event_fn)(
    const wp_transcription_event_t *event,
    void *user_data
);

WP_API wp_status_t wp_audio_open_stream(
    wp_client_t *client,
    const wp_audio_config_t *config,
    wp_audio_event_fn on_event,
    void *user_data,
    wp_cancel_token_t *cancel,
    wp_audio_stream_t **out_stream,
    wp_error_t *err
);
WP_API wp_status_t wp_audio_stream_push(
    wp_audio_stream_t *stream,
    const uint8_t *audio_bytes,
    size_t audio_len,
    wp_error_t *err
);
WP_API wp_status_t wp_audio_stream_finish(
    wp_audio_stream_t *stream,
    wp_owned_str_t *out_result_json,
    wp_error_t *err
);
WP_API wp_status_t wp_audio_stream_cancel(
    wp_audio_stream_t *stream,
    wp_error_t *err
);
WP_API void wp_audio_stream_destroy(wp_audio_stream_t *stream);

WP_API wp_status_t wp_audio_transcribe(
    wp_client_t *client,
    const uint8_t *audio_bytes,
    size_t audio_len,
    const wp_audio_config_t *config,
    wp_cancel_token_t *cancel,
    wp_owned_str_t *out_result_json,
    wp_error_t *err
);
WP_API wp_status_t wp_audio_transcribe_stream(
    wp_client_t *client,
    const uint8_t *audio_bytes,
    size_t audio_len,
    const wp_audio_config_t *config,
    wp_audio_event_fn on_event,
    void *user_data,
    wp_cancel_token_t *cancel,
    wp_owned_str_t *out_result_json,
    wp_error_t *err
);

WP_API wp_status_t wp_account_verify(
    wp_client_t *client,
    wp_owned_str_t *out_account_json,
    wp_error_t *err
);
WP_API wp_status_t wp_chats_prepare(
    wp_client_t *client,
    wp_str_view_t chat_id,
    wp_owned_str_t *out_chat_json,
    wp_error_t *err
);
WP_API wp_status_t wp_projects_list_chats(
    wp_client_t *client,
    wp_str_view_t project_id,
    uint32_t limit,
    wp_str_view_t cursor,
    wp_owned_str_t *out_chats_json,
    wp_error_t *err
);
WP_API wp_status_t wp_projects_options(
    wp_client_t *client,
    wp_owned_str_t *out_options_json,
    wp_error_t *err
);

WP_API wp_status_t wp_research_start(
    wp_client_t *client,
    wp_str_view_t prompt,
    wp_str_view_t chat_id,
    wp_str_view_t model_id,
    wp_cancel_token_t *cancel,
    wp_owned_str_t *out_session_json,
    wp_error_t *err
);
WP_API wp_status_t wp_research_approve(
    wp_client_t *client,
    wp_str_view_t session_id,
    wp_str_view_t chat_id,
    wp_cancel_token_t *cancel,
    wp_owned_str_t *out_session_json,
    wp_error_t *err
);
WP_API wp_status_t wp_research_poll(
    wp_client_t *client,
    wp_str_view_t session_id,
    wp_str_view_t chat_id,
    wp_cancel_token_t *cancel,
    wp_owned_str_t *out_session_json,
    wp_error_t *err
);
WP_API wp_status_t wp_research_cancel(
    wp_client_t *client,
    wp_str_view_t session_id,
    wp_error_t *err
);

typedef struct wp_sentinel_runtime wp_sentinel_runtime_t;

WP_API wp_status_t wp_sentinel_runtime_create(
    wp_sentinel_runtime_t **out_rt,
    wp_error_t *err
);
WP_API void wp_sentinel_runtime_destroy(wp_sentinel_runtime_t *rt);
WP_API wp_status_t wp_sentinel_runtime_prepare_turn(
    wp_sentinel_runtime_t *rt,
    wp_transport_t *transport,
    wp_str_view_t base_url,
    wp_str_view_t headers_json,
    wp_str_view_t flow,
    wp_str_view_t cached_token,
    int force_refresh,
    wp_cancel_token_t *cancel,
    wp_owned_str_t *out_bundle_json,
    wp_error_t *err
);
WP_API wp_status_t wp_sentinel_runtime_build_requirement_token(
    wp_sentinel_runtime_t *rt,
    wp_str_view_t persona,
    wp_str_view_t flow,
    wp_str_view_t user_agent,
    wp_owned_str_t *out_token,
    wp_error_t *err
);
WP_API wp_status_t wp_sentinel_runtime_solve_challenge(
    wp_sentinel_runtime_t *rt,
    wp_str_view_t req_json,
    wp_str_view_t user_agent,
    wp_str_view_t cached_token,
    wp_owned_str_t *out_bundle_json,
    wp_error_t *err
);
WP_API wp_status_t wp_sentinel_runtime_clear(wp_sentinel_runtime_t *rt);

/* --- Reactor-bound Asynchronous Entrypoints --- */

typedef void (*wp_async_status_cb)(
    wp_status_t status,
    const wp_error_t *err,
    void *userdata
);
typedef void (*wp_async_str_cb)(
    wp_status_t status,
    wp_str_view_t result,
    const wp_error_t *err,
    void *userdata
);
typedef void (*wp_async_bytes_cb)(
    wp_status_t status,
    wp_bytes_view_t bytes,
    wp_str_view_t mime_type,
    const wp_error_t *err,
    void *userdata
);
typedef void (*wp_async_audio_stream_cb)(
    wp_status_t status,
    wp_audio_stream_t *stream,
    const wp_error_t *err,
    void *userdata
);

WP_API wp_status_t wp_client_open_async(
    wp_client_t *client,
    wp_reactor_t *reactor,
    wp_async_status_cb on_done,
    void *userdata,
    wp_error_t *err
);
WP_API wp_status_t wp_client_close_async(
    wp_client_t *client,
    wp_reactor_t *reactor,
    wp_async_status_cb on_done,
    void *userdata,
    wp_error_t *err
);

WP_API wp_status_t wp_chats_list_async(
    wp_client_t *client,
    wp_reactor_t *reactor,
    wp_str_view_t cursor,
    uint32_t limit,
    wp_async_str_cb on_done,
    void *userdata,
    wp_error_t *err
);
WP_API wp_status_t wp_chats_get_async(
    wp_client_t *client,
    wp_reactor_t *reactor,
    wp_str_view_t chat_id,
    wp_async_str_cb on_done,
    void *userdata,
    wp_error_t *err
);
WP_API wp_status_t wp_chats_rename_async(
    wp_client_t *client,
    wp_reactor_t *reactor,
    wp_str_view_t chat_id,
    wp_str_view_t title,
    wp_async_status_cb on_done,
    void *userdata,
    wp_error_t *err
);
WP_API wp_status_t wp_chats_delete_async(
    wp_client_t *client,
    wp_reactor_t *reactor,
    wp_str_view_t chat_id,
    wp_async_status_cb on_done,
    void *userdata,
    wp_error_t *err
);
WP_API wp_status_t wp_chats_branch_async(
    wp_client_t *client,
    wp_reactor_t *reactor,
    wp_str_view_t chat_id,
    wp_str_view_t message_id,
    wp_async_str_cb on_done,
    void *userdata,
    wp_error_t *err
);
WP_API wp_status_t wp_chats_move_to_project_async(
    wp_client_t *client,
    wp_reactor_t *reactor,
    wp_str_view_t chat_id,
    wp_str_view_t project_id,
    wp_async_status_cb on_done,
    void *userdata,
    wp_error_t *err
);
WP_API wp_status_t wp_chats_prepare_async(
    wp_client_t *client,
    wp_reactor_t *reactor,
    wp_str_view_t chat_id,
    wp_async_str_cb on_done,
    void *userdata,
    wp_error_t *err
);
WP_API wp_status_t wp_chats_download_resource_async(
    wp_client_t *client,
    wp_reactor_t *reactor,
    wp_str_view_t chat_id,
    wp_str_view_t resource_uri,
    wp_async_bytes_cb on_done,
    void *userdata,
    wp_error_t *err
);

WP_API wp_status_t wp_models_list_async(
    wp_client_t *client,
    wp_reactor_t *reactor,
    uint8_t force_refresh,
    wp_async_str_cb on_done,
    void *userdata,
    wp_error_t *err
);

WP_API wp_status_t wp_projects_list_async(
    wp_client_t *client,
    wp_reactor_t *reactor,
    wp_str_view_t cursor,
    uint32_t limit,
    wp_async_str_cb on_done,
    void *userdata,
    wp_error_t *err
);
WP_API wp_status_t wp_projects_get_async(
    wp_client_t *client,
    wp_reactor_t *reactor,
    wp_str_view_t project_id,
    wp_async_str_cb on_done,
    void *userdata,
    wp_error_t *err
);
WP_API wp_status_t wp_projects_create_async(
    wp_client_t *client,
    wp_reactor_t *reactor,
    wp_str_view_t name,
    wp_str_view_t instructions,
    wp_async_str_cb on_done,
    void *userdata,
    wp_error_t *err
);
WP_API wp_status_t wp_projects_create_with_options_async(
    wp_client_t *client,
    wp_reactor_t *reactor,
    wp_str_view_t name,
    wp_str_view_t instructions,
    const wp_project_create_options_t *opts,
    wp_async_str_cb on_done,
    void *userdata,
    wp_error_t *err
);
WP_API wp_status_t wp_projects_update_async(
    wp_client_t *client,
    wp_reactor_t *reactor,
    wp_str_view_t project_id,
    wp_str_view_t name,
    wp_str_view_t instructions,
    wp_async_str_cb on_done,
    void *userdata,
    wp_error_t *err
);
WP_API wp_status_t wp_projects_delete_async(
    wp_client_t *client,
    wp_reactor_t *reactor,
    wp_str_view_t project_id,
    wp_async_status_cb on_done,
    void *userdata,
    wp_error_t *err
);
WP_API wp_status_t wp_projects_attachments_list_async(
    wp_client_t *client,
    wp_reactor_t *reactor,
    wp_str_view_t project_id,
    wp_async_str_cb on_done,
    void *userdata,
    wp_error_t *err
);
WP_API wp_status_t wp_projects_attachments_upload_async(
    wp_client_t *client,
    wp_reactor_t *reactor,
    wp_str_view_t project_id,
    wp_str_view_t filename,
    wp_str_view_t mime_type,
    wp_bytes_view_t data,
    wp_async_str_cb on_done,
    void *userdata,
    wp_error_t *err
);
WP_API wp_status_t wp_projects_attachments_delete_async(
    wp_client_t *client,
    wp_reactor_t *reactor,
    wp_str_view_t project_id,
    wp_str_view_t attachment_id,
    wp_async_status_cb on_done,
    void *userdata,
    wp_error_t *err
);
WP_API wp_status_t wp_projects_list_chats_async(
    wp_client_t *client,
    wp_reactor_t *reactor,
    wp_str_view_t project_id,
    uint32_t limit,
    wp_str_view_t cursor,
    wp_async_str_cb on_done,
    void *userdata,
    wp_error_t *err
);
WP_API wp_status_t wp_projects_options_async(
    wp_client_t *client,
    wp_reactor_t *reactor,
    wp_async_str_cb on_done,
    void *userdata,
    wp_error_t *err
);

WP_API wp_status_t wp_account_verify_async(
    wp_client_t *client,
    wp_reactor_t *reactor,
    wp_async_str_cb on_done,
    void *userdata,
    wp_error_t *err
);

WP_API wp_status_t wp_research_start_async(
    wp_client_t *client,
    wp_reactor_t *reactor,
    wp_str_view_t prompt,
    wp_str_view_t chat_id,
    wp_str_view_t model_id,
    wp_cancel_token_t *cancel,
    wp_async_str_cb on_done,
    void *userdata,
    wp_error_t *err
);
WP_API wp_status_t wp_research_approve_async(
    wp_client_t *client,
    wp_reactor_t *reactor,
    wp_str_view_t session_id,
    wp_str_view_t chat_id,
    wp_cancel_token_t *cancel,
    wp_async_str_cb on_done,
    void *userdata,
    wp_error_t *err
);
WP_API wp_status_t wp_research_poll_async(
    wp_client_t *client,
    wp_reactor_t *reactor,
    wp_str_view_t session_id,
    wp_str_view_t chat_id,
    wp_cancel_token_t *cancel,
    wp_async_str_cb on_done,
    void *userdata,
    wp_error_t *err
);
WP_API wp_status_t wp_research_cancel_async(
    wp_client_t *client,
    wp_reactor_t *reactor,
    wp_str_view_t session_id,
    wp_async_status_cb on_done,
    void *userdata,
    wp_error_t *err
);

WP_API wp_status_t wp_audio_open_stream_async(
    wp_client_t *client,
    wp_reactor_t *reactor,
    const wp_audio_config_t *config,
    wp_audio_event_fn on_event,
    void *user_data,
    wp_cancel_token_t *cancel,
    wp_async_audio_stream_cb on_done,
    void *userdata,
    wp_error_t *err
);
WP_API wp_status_t wp_audio_stream_push_async(
    wp_audio_stream_t *stream,
    wp_reactor_t *reactor,
    const uint8_t *audio_bytes,
    size_t audio_len,
    wp_async_status_cb on_done,
    void *userdata,
    wp_error_t *err
);
WP_API wp_status_t wp_audio_stream_finish_async(
    wp_audio_stream_t *stream,
    wp_reactor_t *reactor,
    wp_async_str_cb on_done,
    void *userdata,
    wp_error_t *err
);
WP_API wp_status_t wp_audio_stream_cancel_async(
    wp_audio_stream_t *stream,
    wp_reactor_t *reactor,
    wp_async_status_cb on_done,
    void *userdata,
    wp_error_t *err
);
WP_API wp_status_t wp_audio_transcribe_async(
    wp_client_t *client,
    wp_reactor_t *reactor,
    const uint8_t *audio_bytes,
    size_t audio_len,
    const wp_audio_config_t *config,
    wp_cancel_token_t *cancel,
    wp_async_str_cb on_done,
    void *userdata,
    wp_error_t *err
);
WP_API wp_status_t wp_audio_transcribe_stream_async(
    wp_client_t *client,
    wp_reactor_t *reactor,
    const uint8_t *audio_bytes,
    size_t audio_len,
    const wp_audio_config_t *config,
    wp_audio_event_fn on_event,
    void *user_data,
    wp_cancel_token_t *cancel,
    wp_async_str_cb on_done,
    void *userdata,
    wp_error_t *err
);

/* --- Native Sentinel PoW & Hashing Primitives --- */

typedef struct wp_sentinel_pow_result {
    uint32_t struct_size;
    uint8_t solved;
    uint64_t nonce;
    uint64_t elapsed_ms;
    wp_owned_str_t token;
} wp_sentinel_pow_result_t;

WP_API wp_status_t wp_sentinel_fnv1a_utf8(
    wp_str_view_t input,
    char out_hex[9],
    wp_error_t *err
);

WP_API wp_status_t wp_sentinel_solve_pow(
    wp_str_view_t seed,
    wp_bytes_view_t prefix,
    wp_bytes_view_t middle,
    wp_bytes_view_t suffix,
    wp_str_view_t difficulty,
    uint64_t max_attempts,
    int64_t initial_elapsed_ns,
    wp_sentinel_pow_result_t *out_result,
    wp_error_t *err
);

WP_API void wp_sentinel_pow_result_free(wp_sentinel_pow_result_t *result);

#ifdef __cplusplus
}
#endif

#endif /* WEBAIPROVIDER_WEBAIPROVIDER_H */
