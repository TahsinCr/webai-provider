#![allow(non_camel_case_types)]

use std::ffi::{c_char, c_int, c_void};

#[repr(C)]
#[derive(Copy, Clone)]
pub struct wp_str_view_t {
    pub data: *const c_char,
    pub len: usize,
}

#[repr(C)]
#[derive(Copy, Clone)]
pub struct wp_bytes_view_t {
    pub data: *const u8,
    pub len: usize,
}

#[repr(C)]
pub struct wp_owned_str_t {
    pub data: *mut c_char,
    pub len: usize,
    pub alloc_ctx_: *mut c_void,
    pub free_fn_: Option<unsafe extern "C" fn(*mut c_void, *mut c_void)>,
}

#[repr(C)]
pub struct wp_owned_bytes_t {
    pub data: *mut u8,
    pub len: usize,
    pub alloc_ctx_: *mut c_void,
    pub free_fn_: Option<unsafe extern "C" fn(*mut c_void, *mut c_void)>,
}

#[repr(C)]
#[derive(Copy, Clone)]
pub struct wp_kv_t {
    pub key: wp_str_view_t,
    pub value: wp_str_view_t,
}

#[repr(C)]
#[derive(Copy, Clone)]
pub struct wp_kv_list_t {
    pub items: *const wp_kv_t,
    pub count: usize,
}

#[repr(C)]
pub struct wp_allocator_t {
    pub struct_size: u32,
    pub ctx: *mut c_void,
    pub alloc: Option<unsafe extern "C" fn(*mut c_void, usize) -> *mut c_void>,
    pub realloc_fn: Option<unsafe extern "C" fn(*mut c_void, *mut c_void, usize) -> *mut c_void>,
    pub free_fn: Option<unsafe extern "C" fn(*mut c_void, *mut c_void)>,
}

pub type wp_status_t = c_int;
pub const WP_OK: wp_status_t = 0;
pub const WP_ERR_INVALID_ARG: wp_status_t = 1;
pub const WP_ERR_OUT_OF_MEMORY: wp_status_t = 2;
pub const WP_ERR_BUFFER_TOO_SMALL: wp_status_t = 3;
pub const WP_ERR_ABI_MISMATCH: wp_status_t = 4;
pub const WP_ERR_INVALID_STATE: wp_status_t = 5;
pub const WP_ERR_CONFIGURATION: wp_status_t = 6;
pub const WP_ERR_CANCELLED: wp_status_t = 7;
pub const WP_ERR_UNSUPPORTED_OPERATION: wp_status_t = 8;
pub const WP_ERR_AMBIGUOUS_MATCH: wp_status_t = 9;
pub const WP_ERR_TIMEOUT: wp_status_t = 10;
pub const WP_ERR_PROVIDER: wp_status_t = 100;
pub const WP_ERR_REQUEST_NOT_SENT: wp_status_t = 101;
pub const WP_ERR_STREAM: wp_status_t = 102;
pub const WP_ERR_FRAME_DECODE: wp_status_t = 103;
pub const WP_ERR_REMOTE_NOT_FOUND: wp_status_t = 104;
pub const WP_ERR_COMPATIBILITY: wp_status_t = 105;
pub const WP_ERR_AUTH: wp_status_t = 200;
pub const WP_ERR_ACCOUNT_PAUSED: wp_status_t = 201;
pub const WP_ERR_FEATURE_UNAVAILABLE: wp_status_t = 202;
pub const WP_ERR_RATE_LIMITED: wp_status_t = 203;
pub const WP_ERR_CHAT_RATE_LIMIT: wp_status_t = 204;
pub const WP_ERR_PROMPT_TOO_LONG: wp_status_t = 205;
pub const WP_ERR_CONTENT: wp_status_t = 300;
pub const WP_ERR_AUDIO_VALIDATION: wp_status_t = 301;
pub const WP_ERR_TRANSCRIPTION: wp_status_t = 302;
pub const WP_ERR_PROFILE: wp_status_t = 400;
pub const WP_ERR_PROFILE_NOT_FOUND: wp_status_t = 401;
pub const WP_ERR_PROFILE_SESSION_NOT_FOUND: wp_status_t = 402;
pub const WP_ERR_PROFILE_DEPENDENCY: wp_status_t = 403;
pub const WP_ERR_PROFILE_PERMISSION: wp_status_t = 404;
pub const WP_ERR_PROFILE_DATABASE: wp_status_t = 405;
pub const WP_ERR_PROFILE_KEYRING: wp_status_t = 406;
pub const WP_ERR_PROFILE_DECRYPTION: wp_status_t = 407;
pub const WP_ERR_PROFILE_TIMEOUT: wp_status_t = 408;
pub const WP_ERR_PROFILE_INVALID_RESULT: wp_status_t = 409;

pub type wp_tristate_t = c_int;
pub const WP_TRISTATE_UNKNOWN: wp_tristate_t = -1;
pub const WP_TRISTATE_FALSE: wp_tristate_t = 0;
pub const WP_TRISTATE_TRUE: wp_tristate_t = 1;

#[repr(C)]
pub struct wp_error_t {
    pub struct_size: u32,
    pub status: wp_status_t,
    pub http_status: u32,
    pub retry_after_ms: i64,
    pub message_submitted: wp_tristate_t,
    pub capability: u32,
    pub fatal: u8,
    pub code: [c_char; 64],
    pub provider: [c_char; 32],
    pub message: *mut c_char,
    pub message_len: usize,
    pub alloc_ctx_: *mut c_void,
    pub free_fn_: Option<unsafe extern "C" fn(*mut c_void, *mut c_void)>,
}

pub type wp_provider_type_t = c_int;
pub const WP_PROVIDER_UNKNOWN: wp_provider_type_t = 0;
pub const WP_PROVIDER_CHATGPT: wp_provider_type_t = 1;
pub const WP_PROVIDER_CLAUDE: wp_provider_type_t = 2;
pub const WP_PROVIDER_GEMINI: wp_provider_type_t = 3;
pub const WP_PROVIDER_GROK: wp_provider_type_t = 4;

pub type wp_capability_t = c_int;
pub const WP_CAP_NONE: wp_capability_t = 0;
pub const WP_CAP_CHAT: wp_capability_t = 1;
pub const WP_CAP_TEMPORARY: wp_capability_t = 2;
pub const WP_CAP_HISTORY: wp_capability_t = 3;
pub const WP_CAP_RENAME: wp_capability_t = 4;
pub const WP_CAP_DELETE: wp_capability_t = 5;
pub const WP_CAP_AUTH: wp_capability_t = 6;
pub const WP_CAP_ATTACHMENTS: wp_capability_t = 7;
pub const WP_CAP_RESOURCES: wp_capability_t = 8;
pub const WP_CAP_PROJECTS: wp_capability_t = 9;
pub const WP_CAP_PROJECT_CREATE: wp_capability_t = 10;
pub const WP_CAP_PROJECT_UPDATE: wp_capability_t = 11;
pub const WP_CAP_PROJECT_DELETE: wp_capability_t = 12;
pub const WP_CAP_PROJECT_MEMBERSHIP: wp_capability_t = 13;
pub const WP_CAP_MODELS: wp_capability_t = 14;
pub const WP_CAP_EFFORT: wp_capability_t = 15;
pub const WP_CAP_MESSAGE_EDIT: wp_capability_t = 16;
pub const WP_CAP_MESSAGE_RETRY: wp_capability_t = 17;
pub const WP_CAP_CHAT_BRANCH: wp_capability_t = 18;
pub const WP_CAP_WEB_SEARCH: wp_capability_t = 19;
pub const WP_CAP_IMAGE_GENERATION: wp_capability_t = 20;
pub const WP_CAP_DEEP_RESEARCH: wp_capability_t = 21;
pub const WP_CAP_TRANSCRIBE: wp_capability_t = 22;
pub const WP_CAP_TEMPORARY_MULTI_TURN: wp_capability_t = 23;

pub type wp_capability_mask_t = u64;

pub type wp_lifecycle_state_t = c_int;
pub const WP_LIFECYCLE_CREATED: wp_lifecycle_state_t = 0;
pub const WP_LIFECYCLE_OPENING: wp_lifecycle_state_t = 1;
pub const WP_LIFECYCLE_OPEN: wp_lifecycle_state_t = 2;
pub const WP_LIFECYCLE_OPEN_FAILED: wp_lifecycle_state_t = 3;
pub const WP_LIFECYCLE_CLOSING: wp_lifecycle_state_t = 4;
pub const WP_LIFECYCLE_CLOSED: wp_lifecycle_state_t = 5;
pub const WP_LIFECYCLE_CLOSE_FAILED: wp_lifecycle_state_t = 6;

pub type wp_operation_state_t = c_int;
pub const WP_OP_PENDING: wp_operation_state_t = 0;
pub const WP_OP_PREPARING: wp_operation_state_t = 1;
pub const WP_OP_SENDING: wp_operation_state_t = 2;
pub const WP_OP_STREAMING: wp_operation_state_t = 3;
pub const WP_OP_COMPLETED: wp_operation_state_t = 4;
pub const WP_OP_FAILED: wp_operation_state_t = 5;
pub const WP_OP_CANCELLED: wp_operation_state_t = 6;

pub type wp_stream_event_kind_t = c_int;
pub const WP_EVENT_THINKING_BEGIN: wp_stream_event_kind_t = 1;
pub const WP_EVENT_THINKING_DELTA: wp_stream_event_kind_t = 2;
pub const WP_EVENT_THINKING_REPLACE: wp_stream_event_kind_t = 3;
pub const WP_EVENT_THINKING_END: wp_stream_event_kind_t = 4;
pub const WP_EVENT_OUTPUT_BEGIN: wp_stream_event_kind_t = 5;
pub const WP_EVENT_OUTPUT_DELTA: wp_stream_event_kind_t = 6;
pub const WP_EVENT_OUTPUT_REPLACE: wp_stream_event_kind_t = 7;
pub const WP_EVENT_OUTPUT_END: wp_stream_event_kind_t = 8;
pub const WP_EVENT_GENERATION_END: wp_stream_event_kind_t = 9;
pub const WP_EVENT_VERIFICATION_BEGIN: wp_stream_event_kind_t = 10;
pub const WP_EVENT_RESPONSE_PARTS_RESOLVED: wp_stream_event_kind_t = 11;
pub const WP_EVENT_SOURCE_DISCOVERED: wp_stream_event_kind_t = 12;
pub const WP_EVENT_ARTIFACT_DISCOVERED: wp_stream_event_kind_t = 13;
pub const WP_EVENT_RESEARCH_PLAN_READY: wp_stream_event_kind_t = 14;
pub const WP_EVENT_RESEARCH_PROGRESS: wp_stream_event_kind_t = 15;
pub const WP_EVENT_TOOL_EVENT: wp_stream_event_kind_t = 16;
pub const WP_EVENT_STATUS_TERMINAL: wp_stream_event_kind_t = 17;

pub type wp_research_status_t = c_int;
pub const WP_RESEARCH_PLANNING: wp_research_status_t = 0;
pub const WP_RESEARCH_WAITING_FOR_APPROVAL: wp_research_status_t = 1;
pub const WP_RESEARCH_RUNNING: wp_research_status_t = 2;
pub const WP_RESEARCH_PAUSED: wp_research_status_t = 3;
pub const WP_RESEARCH_COMPLETED: wp_research_status_t = 4;
pub const WP_RESEARCH_CANCELLED: wp_research_status_t = 5;
pub const WP_RESEARCH_FAILED: wp_research_status_t = 6;

pub type wp_tool_kind_t = c_int;
pub const WP_TOOL_NONE: wp_tool_kind_t = 0;
pub const WP_TOOL_WEB_SEARCH: wp_tool_kind_t = 1;
pub const WP_TOOL_IMAGE_GENERATION: wp_tool_kind_t = 2;
pub const WP_TOOL_DEEP_RESEARCH: wp_tool_kind_t = 3;

pub type wp_message_action_t = c_int;
pub const WP_ACTION_SEND: wp_message_action_t = 0;
pub const WP_ACTION_EDIT: wp_message_action_t = 1;
pub const WP_ACTION_RETRY: wp_message_action_t = 2;

pub type wp_audio_format_t = c_int;
pub const WP_AUDIO_UNKNOWN: wp_audio_format_t = 0;
pub const WP_AUDIO_PCM16: wp_audio_format_t = 1;
pub const WP_AUDIO_WAV: wp_audio_format_t = 2;
pub const WP_AUDIO_OPUS: wp_audio_format_t = 3;
pub const WP_AUDIO_WEBM_OPUS: wp_audio_format_t = 4;
pub const WP_AUDIO_OGG_VORBIS: wp_audio_format_t = 5;
pub const WP_AUDIO_MP4_AAC: wp_audio_format_t = 6;

pub type wp_transcription_event_kind_t = c_int;
pub const WP_TRANSCRIBE_SESSION_STARTED: wp_transcription_event_kind_t = 1;
pub const WP_TRANSCRIBE_SPEECH_STARTED: wp_transcription_event_kind_t = 2;
pub const WP_TRANSCRIBE_SPEECH_STOPPED: wp_transcription_event_kind_t = 3;
pub const WP_TRANSCRIBE_PARTIAL: wp_transcription_event_kind_t = 4;
pub const WP_TRANSCRIBE_FINAL: wp_transcription_event_kind_t = 5;
pub const WP_TRANSCRIBE_DONE: wp_transcription_event_kind_t = 6;
pub const WP_TRANSCRIBE_WARNING: wp_transcription_event_kind_t = 7;
pub const WP_TRANSCRIBE_ERROR: wp_transcription_event_kind_t = 8;
pub const WP_TRANSCRIBE_SERVER_STOP_REQUESTED: wp_transcription_event_kind_t = 9;
pub const WP_TRANSCRIBE_SESSION_EXPIRED: wp_transcription_event_kind_t = 10;
pub const WP_TRANSCRIBE_DISCONNECTED: wp_transcription_event_kind_t = 11;

#[repr(C)]
#[derive(Copy, Clone)]
pub struct wp_attachment_input_t {
    pub path: wp_str_view_t,
    pub name: wp_str_view_t,
    pub mime_type: wp_str_view_t,
    pub data: *const u8,
    pub data_len: usize,
}

#[repr(C)]
#[derive(Copy, Clone)]
pub struct wp_audio_config_t {
    pub struct_size: u32,
    pub format: wp_audio_format_t,
    pub sample_rate_hz: u32,
    pub channels: u16,
    pub bits_per_sample: u16,
    pub language_hint: wp_str_view_t,
    pub timeout_ms: u32,
}

#[repr(C)]
#[derive(Copy, Clone)]
pub struct wp_transcription_event_t {
    pub struct_size: u32,
    pub kind: wp_transcription_event_kind_t,
    pub text: wp_str_view_t,
    pub utterance_id: wp_str_view_t,
    pub language: wp_str_view_t,
    pub error_message: wp_str_view_t,
    pub is_final: c_int,
    pub revision: i64,
    pub audio_start_ms: i64,
    pub audio_duration_ms: i64,
    pub session_expires_at_ms: i64,
}

pub type wp_audio_event_fn =
    Option<unsafe extern "C" fn(*const wp_transcription_event_t, *mut c_void)>;

#[repr(C)]
#[derive(Copy, Clone, Default)]
pub struct wp_timing_snapshot_t {
    pub struct_size: u32,
    pub dns_ms: f64,
    pub tcp_connect_ms: f64,
    pub tls_connect_ms: f64,
    pub ready_ms: f64,
    pub first_byte_ms: f64,
    pub response_wait_ms: f64,
    pub total_ms: f64,
    pub connections_reused: u64,
    pub connections_opened: u64,
}

#[repr(C)]
pub struct wp_cookie_policy_info_t {
    pub struct_size: u32,
    pub provider: wp_provider_type_t,
    pub origin: wp_str_view_t,
    pub host: wp_str_view_t,
    pub browser_domain: wp_str_view_t,
    pub required_cookie: wp_str_view_t,
    pub allow_chunks: u8,
}

#[repr(C)]
pub struct wp_transport_config_t {
    pub struct_size: u32,
    pub connect_timeout_ms: u32,
    pub read_timeout_ms: u32,
    pub max_response_bytes: usize,
    pub max_stream_bytes: usize,
    pub impersonate_profile: wp_str_view_t,
    pub proxy_url: wp_str_view_t,
    pub allow_ipv6: u8,
    pub verify_tls: u8,
    pub allow_private_ips: u8,
    pub trust_env_proxy: u8,
}

#[repr(C)]
pub struct wp_sse_config_t {
    pub struct_size: u32,
    pub max_event_bytes: usize,
    pub max_data_lines: usize,
    pub strict_utf8: u8,
}

#[repr(C)]
pub struct wp_sse_frame_t {
    pub data: wp_str_view_t,
    pub event: wp_str_view_t,
    pub id: wp_str_view_t,
    pub has_id: u8,
    pub retry_ms: i64,
    pub has_retry: u8,
}

pub type wp_sse_frame_cb =
    Option<unsafe extern "C" fn(*const wp_sse_frame_t, *mut c_void) -> c_int>;

#[repr(C)]
pub struct wp_jspb_config_t {
    pub struct_size: u32,
    pub prefix: wp_str_view_t,
    pub max_frame_units: usize,
    pub length_includes_separator: u8,
}

pub type wp_jspb_frame_cb = Option<unsafe extern "C" fn(wp_str_view_t, *mut c_void) -> c_int>;

#[repr(C)]
pub struct wp_runtime_options_t {
    pub struct_size: u32,
    pub worker_threads: u32,
    pub allocator: *const wp_allocator_t,
}

#[repr(C)]
pub struct wp_account_options_t {
    pub struct_size: u32,
    pub provider: wp_provider_type_t,
    pub id: wp_str_view_t,
    pub name: wp_str_view_t,
    pub cookies: wp_kv_list_t,
    pub is_active: u8,
}

#[repr(C)]
pub struct wp_client_options_t {
    pub struct_size: u32,
    pub transport: wp_transport_config_t,
    pub custom_transport: *const c_void,
    pub origin_override: wp_str_view_t,
}

#[repr(C)]
pub struct wp_stream_event_t {
    pub struct_size: u32,
    pub kind: wp_stream_event_kind_t,
    pub operation_state: wp_operation_state_t,
    pub part_id: wp_str_view_t,
    pub text: wp_str_view_t,
    pub metadata_json: wp_str_view_t,
    pub research_status: wp_research_status_t,
}

pub type wp_stream_event_cb =
    Option<unsafe extern "C" fn(*const wp_stream_event_t, *mut c_void) -> c_int>;

#[repr(C)]
pub struct wp_chat_send_options_t {
    pub struct_size: u32,
    pub chat_id: wp_str_view_t,
    pub prompt: wp_str_view_t,
    pub model: wp_str_view_t,
    pub effort: wp_str_view_t,
    pub tool: wp_tool_kind_t,
    pub tool_timeout_ms: u32,
    pub temporary: u8,
    pub cancel_token: *mut wp_cancel_token_t,
    pub action: wp_message_action_t,
    pub target_message_id: wp_str_view_t,
    pub attachments: *const wp_attachment_input_t,
    pub attachment_count: usize,
    pub project_id: wp_str_view_t,
}

pub enum wp_runtime_t {}
pub enum wp_cancel_token_t {}
pub enum wp_account_t {}
pub enum wp_client_t {}
pub enum wp_audio_stream_t {}
pub enum wp_sentinel_runtime_t {}
pub enum wp_sse_decoder_t {}
pub enum wp_jspb_decoder_t {}
pub enum wp_reactor_t {}
pub enum wp_operation_t {}
pub enum wp_store_t {}

pub type wp_socket_t = i64;
pub const WP_INVALID_SOCKET: wp_socket_t = -1;

pub type wp_poll_events_t = u32;
pub const WP_POLL_NONE: wp_poll_events_t = 0;
pub const WP_POLL_READ: wp_poll_events_t = 1;
pub const WP_POLL_WRITE: wp_poll_events_t = 2;
pub const WP_POLL_ERROR: wp_poll_events_t = 4;

pub type wp_match_mode_t = c_int;
pub const WP_MATCH_CONTAINS: wp_match_mode_t = 0;
pub const WP_MATCH_EXACT: wp_match_mode_t = 1;
pub const WP_MATCH_STARTS_WITH: wp_match_mode_t = 2;
pub const WP_MATCH_ENDS_WITH: wp_match_mode_t = 3;

#[repr(C)]
#[derive(Copy, Clone)]
pub struct wp_reactor_vtable_t {
    pub struct_size: u32,
    pub ctx: *mut c_void,
    pub watch_socket: Option<
        unsafe extern "C" fn(
            *mut c_void,
            wp_socket_t,
            u32,
            *mut *mut c_void,
            *mut wp_error_t,
        ) -> wp_status_t,
    >,
    pub set_timer: Option<unsafe extern "C" fn(*mut c_void, i64, *mut wp_error_t) -> wp_status_t>,
    pub wakeup: Option<unsafe extern "C" fn(*mut c_void)>,
    pub destroy_ctx: Option<unsafe extern "C" fn(*mut c_void)>,
}

#[repr(C)]
#[derive(Copy, Clone)]
pub struct wp_operation_options_t {
    pub struct_size: u32,
    pub high_watermark: u32,
    pub low_watermark: u32,
    pub replay_enabled: u8,
    pub cancel_token: *mut wp_cancel_token_t,
}

#[repr(C)]
#[derive(Copy, Clone)]
pub struct wp_project_create_options_t {
    pub struct_size: u32,
    pub memory_share: u8,
}

pub type wp_operation_notify_cb =
    Option<unsafe extern "C" fn(*mut wp_operation_t, wp_operation_state_t, u64, *mut c_void)>;
pub type wp_async_status_cb =
    Option<unsafe extern "C" fn(wp_status_t, *const wp_error_t, *mut c_void)>;
pub type wp_async_str_cb =
    Option<unsafe extern "C" fn(wp_status_t, wp_str_view_t, *const wp_error_t, *mut c_void)>;
pub type wp_async_bytes_cb = Option<
    unsafe extern "C" fn(
        wp_status_t,
        wp_bytes_view_t,
        wp_str_view_t,
        *const wp_error_t,
        *mut c_void,
    ),
>;
pub type wp_async_audio_stream_cb = Option<
    unsafe extern "C" fn(wp_status_t, *mut wp_audio_stream_t, *const wp_error_t, *mut c_void),
>;

extern "C" {
    pub fn wp_abi_version() -> u32;
    pub fn wp_version_string() -> *const c_char;
    pub fn wp_owned_str_free(s: *mut wp_owned_str_t);
    pub fn wp_owned_bytes_free(bytes: *mut wp_owned_bytes_t);

    pub fn wp_error_init(err: *mut wp_error_t);
    pub fn wp_error_reset(err: *mut wp_error_t);
    pub fn wp_status_code_name(status: wp_status_t) -> *const c_char;

    pub fn wp_provider_type_parse(name: wp_str_view_t) -> wp_provider_type_t;
    pub fn wp_provider_type_name(provider: wp_provider_type_t) -> *const c_char;
    pub fn wp_capability_name(cap: wp_capability_t) -> *const c_char;

    pub fn wp_runtime_options_init(opts: *mut wp_runtime_options_t);
    pub fn wp_runtime_create(
        opts: *const wp_runtime_options_t,
        out_runtime: *mut *mut wp_runtime_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_runtime_destroy(runtime: *mut wp_runtime_t);

    pub fn wp_cancel_token_create(
        allocator: *const wp_allocator_t,
        out_token: *mut *mut wp_cancel_token_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_cancel_token_create_child(
        parent: *const wp_cancel_token_t,
        allocator: *const wp_allocator_t,
        out_child: *mut *mut wp_cancel_token_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_cancel_token_cancel(token: *mut wp_cancel_token_t);
    pub fn wp_cancel_token_is_cancelled(token: *const wp_cancel_token_t) -> u8;
    pub fn wp_cancel_token_destroy(token: *mut wp_cancel_token_t);

    pub fn wp_cookie_policy_get(
        provider: wp_provider_type_t,
        out_info: *mut wp_cookie_policy_info_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_cookie_policy_validate(
        provider: wp_provider_type_t,
        cookies: wp_kv_list_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;

    pub fn wp_account_options_init(opts: *mut wp_account_options_t);
    pub fn wp_account_create(
        runtime: *mut wp_runtime_t,
        opts: *const wp_account_options_t,
        out_account: *mut *mut wp_account_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_account_provider(account: *const wp_account_t) -> wp_provider_type_t;
    pub fn wp_account_id(account: *const wp_account_t) -> wp_str_view_t;
    pub fn wp_account_name(account: *const wp_account_t) -> wp_str_view_t;
    pub fn wp_account_session_fingerprint(
        account: *const wp_account_t,
        out_sha256_hex: *mut wp_owned_str_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_account_destroy(account: *mut wp_account_t);

    pub fn wp_client_options_init(opts: *mut wp_client_options_t);
    pub fn wp_client_create(
        runtime: *mut wp_runtime_t,
        account: *const wp_account_t,
        opts: *const wp_client_options_t,
        out_client: *mut *mut wp_client_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_client_open(client: *mut wp_client_t, err: *mut wp_error_t) -> wp_status_t;
    pub fn wp_client_close(client: *mut wp_client_t, err: *mut wp_error_t) -> wp_status_t;
    pub fn wp_client_lifecycle_state(client: *const wp_client_t) -> wp_lifecycle_state_t;
    pub fn wp_client_provider(client: *const wp_client_t) -> wp_provider_type_t;
    pub fn wp_client_capabilities(client: *const wp_client_t) -> wp_capability_mask_t;
    pub fn wp_client_has_capability(client: *const wp_client_t, cap: wp_capability_t) -> u8;
    pub fn wp_client_destroy(client: *mut wp_client_t);

    pub fn wp_chat_send_options_init(opts: *mut wp_chat_send_options_t);
    pub fn wp_chats_send_stream(
        client: *mut wp_client_t,
        opts: *const wp_chat_send_options_t,
        on_event: wp_stream_event_cb,
        userdata: *mut c_void,
        out_timing: *mut wp_timing_snapshot_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_chats_list_page(
        client: *mut wp_client_t,
        cursor: wp_str_view_t,
        limit: u32,
        out_page_json: *mut wp_owned_str_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_chats_get(
        client: *mut wp_client_t,
        chat_id: wp_str_view_t,
        out_chat_json: *mut wp_owned_str_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_chats_rename(
        client: *mut wp_client_t,
        chat_id: wp_str_view_t,
        title: wp_str_view_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_chats_delete(
        client: *mut wp_client_t,
        chat_id: wp_str_view_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_chats_branch(
        client: *mut wp_client_t,
        chat_id: wp_str_view_t,
        message_id: wp_str_view_t,
        out_chat_json: *mut wp_owned_str_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_chats_move_to_project(
        client: *mut wp_client_t,
        chat_id: wp_str_view_t,
        project_id: wp_str_view_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_chats_download_resource(
        client: *mut wp_client_t,
        chat_id: wp_str_view_t,
        resource_uri: wp_str_view_t,
        out_bytes: *mut wp_owned_bytes_t,
        out_mime_type: *mut wp_owned_str_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;

    pub fn wp_models_list(
        client: *mut wp_client_t,
        force_refresh: u8,
        out_models_json: *mut wp_owned_str_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_projects_list_page(
        client: *mut wp_client_t,
        cursor: wp_str_view_t,
        limit: u32,
        out_page_json: *mut wp_owned_str_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_projects_get(
        client: *mut wp_client_t,
        project_id: wp_str_view_t,
        out_project_json: *mut wp_owned_str_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_projects_create(
        client: *mut wp_client_t,
        name: wp_str_view_t,
        instructions: wp_str_view_t,
        out_project_json: *mut wp_owned_str_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_projects_update(
        client: *mut wp_client_t,
        project_id: wp_str_view_t,
        name: wp_str_view_t,
        instructions: wp_str_view_t,
        out_project_json: *mut wp_owned_str_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_projects_delete(
        client: *mut wp_client_t,
        project_id: wp_str_view_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_projects_attachments_list(
        client: *mut wp_client_t,
        project_id: wp_str_view_t,
        out_list_json: *mut wp_owned_str_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_projects_attachments_upload(
        client: *mut wp_client_t,
        project_id: wp_str_view_t,
        filename: wp_str_view_t,
        mime_type: wp_str_view_t,
        data: wp_bytes_view_t,
        out_attachment_json: *mut wp_owned_str_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_projects_attachments_delete(
        client: *mut wp_client_t,
        project_id: wp_str_view_t,
        attachment_id: wp_str_view_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_audio_config_init(config: *mut wp_audio_config_t);
    pub fn wp_audio_limits_for_provider(
        provider: wp_provider_type_t,
        out_limits_json: *mut wp_owned_str_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_audio_validate_for_provider(
        provider: wp_provider_type_t,
        audio_bytes: *const u8,
        audio_len: usize,
        filename: wp_str_view_t,
        format_hint: wp_audio_format_t,
        sample_rate_hz: u32,
        channels: u16,
        out_info_json: *mut wp_owned_str_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_audio_validate(
        client: *mut wp_client_t,
        audio_bytes: *const u8,
        audio_len: usize,
        filename: wp_str_view_t,
        format_hint: wp_audio_format_t,
        sample_rate_hz: u32,
        channels: u16,
        out_info_json: *mut wp_owned_str_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_audio_limits(
        client: *mut wp_client_t,
        out_limits_json: *mut wp_owned_str_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_audio_open_stream(
        client: *mut wp_client_t,
        config: *const wp_audio_config_t,
        on_event: wp_audio_event_fn,
        user_data: *mut c_void,
        cancel: *mut wp_cancel_token_t,
        out_stream: *mut *mut wp_audio_stream_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_audio_stream_push(
        stream: *mut wp_audio_stream_t,
        audio_bytes: *const u8,
        audio_len: usize,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_audio_stream_finish(
        stream: *mut wp_audio_stream_t,
        out_result_json: *mut wp_owned_str_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_audio_stream_cancel(
        stream: *mut wp_audio_stream_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_audio_stream_destroy(stream: *mut wp_audio_stream_t);
    pub fn wp_audio_transcribe(
        client: *mut wp_client_t,
        audio_bytes: *const u8,
        audio_len: usize,
        config: *const wp_audio_config_t,
        cancel: *mut wp_cancel_token_t,
        out_result_json: *mut wp_owned_str_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_audio_transcribe_stream(
        client: *mut wp_client_t,
        audio_bytes: *const u8,
        audio_len: usize,
        config: *const wp_audio_config_t,
        on_event: wp_audio_event_fn,
        user_data: *mut c_void,
        cancel: *mut wp_cancel_token_t,
        out_result_json: *mut wp_owned_str_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;

    pub fn wp_account_verify(
        client: *mut wp_client_t,
        out_account_json: *mut wp_owned_str_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_chats_prepare(
        client: *mut wp_client_t,
        chat_id: wp_str_view_t,
        out_chat_json: *mut wp_owned_str_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_projects_list_chats(
        client: *mut wp_client_t,
        project_id: wp_str_view_t,
        limit: u32,
        cursor: wp_str_view_t,
        out_chats_json: *mut wp_owned_str_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_projects_options(
        client: *mut wp_client_t,
        out_options_json: *mut wp_owned_str_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;

    pub fn wp_research_start(
        client: *mut wp_client_t,
        prompt: wp_str_view_t,
        chat_id: wp_str_view_t,
        model_id: wp_str_view_t,
        cancel: *mut wp_cancel_token_t,
        out_session_json: *mut wp_owned_str_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_research_approve(
        client: *mut wp_client_t,
        session_id: wp_str_view_t,
        chat_id: wp_str_view_t,
        cancel: *mut wp_cancel_token_t,
        out_session_json: *mut wp_owned_str_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_research_poll(
        client: *mut wp_client_t,
        session_id: wp_str_view_t,
        chat_id: wp_str_view_t,
        cancel: *mut wp_cancel_token_t,
        out_session_json: *mut wp_owned_str_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_research_cancel(
        client: *mut wp_client_t,
        session_id: wp_str_view_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;

    pub fn wp_sentinel_runtime_create(
        out_rt: *mut *mut wp_sentinel_runtime_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_sentinel_runtime_destroy(rt: *mut wp_sentinel_runtime_t);
    pub fn wp_sentinel_runtime_build_requirement_token(
        rt: *mut wp_sentinel_runtime_t,
        persona: wp_str_view_t,
        flow: wp_str_view_t,
        user_agent: wp_str_view_t,
        out_token: *mut wp_owned_str_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_sentinel_runtime_solve_challenge(
        rt: *mut wp_sentinel_runtime_t,
        req_json: wp_str_view_t,
        user_agent: wp_str_view_t,
        cached_token: wp_str_view_t,
        out_bundle_json: *mut wp_owned_str_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_sentinel_runtime_clear(rt: *mut wp_sentinel_runtime_t) -> wp_status_t;

    pub fn wp_sse_config_init(cfg: *mut wp_sse_config_t);
    pub fn wp_sse_decoder_create(
        cfg: *const wp_sse_config_t,
        allocator: *const wp_allocator_t,
        out_decoder: *mut *mut wp_sse_decoder_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_sse_decoder_feed(
        decoder: *mut wp_sse_decoder_t,
        chunk: wp_bytes_view_t,
        final_chunk: u8,
        on_frame: wp_sse_frame_cb,
        userdata: *mut c_void,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_sse_decoder_destroy(decoder: *mut wp_sse_decoder_t);

    pub fn wp_jspb_config_init(cfg: *mut wp_jspb_config_t);
    pub fn wp_jspb_decoder_create(
        cfg: *const wp_jspb_config_t,
        allocator: *const wp_allocator_t,
        out_decoder: *mut *mut wp_jspb_decoder_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_jspb_decoder_feed(
        decoder: *mut wp_jspb_decoder_t,
        chunk: wp_bytes_view_t,
        final_chunk: u8,
        on_frame: wp_jspb_frame_cb,
        userdata: *mut c_void,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_jspb_decoder_destroy(decoder: *mut wp_jspb_decoder_t);

    pub fn wp_sentinel_fnv1a_utf8(
        input: wp_str_view_t,
        out_hex: *mut c_char,
        err: *mut wp_error_t,
    ) -> wp_status_t;

    pub fn wp_retry_after_parse(
        value: wp_str_view_t,
        now_unix_sec: i64,
        out_delay_ms: *mut i64,
    ) -> wp_status_t;

    pub fn wp_lz4_compress(
        src: wp_bytes_view_t,
        allocator: *const wp_allocator_t,
        out_compressed: *mut wp_owned_bytes_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;

    pub fn wp_lz4_decompress(
        src: wp_bytes_view_t,
        max_output_bytes: usize,
        allocator: *const wp_allocator_t,
        out_plain: *mut wp_owned_bytes_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;

    /* --- Reactor (A2 Non-Blocking Core) --- */
    pub fn wp_reactor_vtable_init(vtable: *mut wp_reactor_vtable_t);
    pub fn wp_reactor_create_external(
        runtime: *mut wp_runtime_t,
        vtable: *const wp_reactor_vtable_t,
        out_reactor: *mut *mut wp_reactor_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_reactor_create_shared(
        runtime: *mut wp_runtime_t,
        out_reactor: *mut *mut wp_reactor_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_reactor_on_socket(
        reactor: *mut wp_reactor_t,
        sock: wp_socket_t,
        events_mask: u32,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_reactor_on_timer(reactor: *mut wp_reactor_t, err: *mut wp_error_t) -> wp_status_t;
    pub fn wp_reactor_drain_wakeups(
        reactor: *mut wp_reactor_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_reactor_destroy(reactor: *mut wp_reactor_t);

    pub fn wp_client_attach_reactor(
        client: *mut wp_client_t,
        reactor: *mut wp_reactor_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_client_reactor(client: *const wp_client_t) -> *mut wp_reactor_t;

    /* --- Unified Operation Engine --- */
    pub fn wp_operation_options_init(opts: *mut wp_operation_options_t);
    pub fn wp_operation_create(
        client: *mut wp_client_t,
        send_opts: *const wp_chat_send_options_t,
        op_opts: *const wp_operation_options_t,
        out_op: *mut *mut wp_operation_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_operation_start(
        op: *mut wp_operation_t,
        reactor: *mut wp_reactor_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_operation_run_blocking(op: *mut wp_operation_t, err: *mut wp_error_t) -> wp_status_t;
    pub fn wp_operation_wait_stage(
        op: *mut wp_operation_t,
        target_state: wp_operation_state_t,
        timeout_ms: i64,
        waiter_cancel: *mut wp_cancel_token_t,
        out_state: *mut wp_operation_state_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_operation_register_observer(
        op: *mut wp_operation_t,
        out_observer_id: *mut u64,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_operation_unregister_observer(op: *mut wp_operation_t, observer_id: u64);
    pub fn wp_operation_poll_events(
        op: *mut wp_operation_t,
        from_seq: u64,
        max_events: u32,
        out_events_json: *mut wp_owned_str_t,
        out_next_seq: *mut u64,
        out_eof: *mut u8,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_operation_wait_events(
        op: *mut wp_operation_t,
        from_seq: u64,
        max_events: u32,
        timeout_ms: i64,
        waiter_cancel: *mut wp_cancel_token_t,
        out_events_json: *mut wp_owned_str_t,
        out_next_seq: *mut u64,
        out_eof: *mut u8,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_operation_ack_events(
        op: *mut wp_operation_t,
        observer_id: u64,
        acked_seq: u64,
    ) -> wp_status_t;
    pub fn wp_operation_subscribe_notify(
        op: *mut wp_operation_t,
        cb: wp_operation_notify_cb,
        userdata: *mut c_void,
        out_sub_id: *mut u64,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_operation_unsubscribe_notify(op: *mut wp_operation_t, sub_id: u64);
    pub fn wp_operation_snapshot_response(
        op: *const wp_operation_t,
        out_response_json: *mut wp_owned_str_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_operation_cancel(op: *mut wp_operation_t);
    pub fn wp_operation_state(op: *const wp_operation_t) -> wp_operation_state_t;
    pub fn wp_operation_is_done(op: *const wp_operation_t) -> u8;
    pub fn wp_operation_error(op: *const wp_operation_t, out_err: *mut wp_error_t) -> wp_status_t;
    pub fn wp_operation_timing(
        op: *const wp_operation_t,
        out_timing: *mut wp_timing_snapshot_t,
    ) -> wp_status_t;
    pub fn wp_operation_destroy(op: *mut wp_operation_t);

    /* --- Atomic Credential Store --- */
    pub fn wp_store_create_memory(
        runtime: *mut wp_runtime_t,
        out_store: *mut *mut wp_store_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_store_create_file(
        runtime: *mut wp_runtime_t,
        file_path: wp_str_view_t,
        out_store: *mut *mut wp_store_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_store_save(
        store: *mut wp_store_t,
        key: wp_str_view_t,
        payload_json: wp_str_view_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_store_load(
        store: *mut wp_store_t,
        key: wp_str_view_t,
        out_payload_json: *mut wp_owned_str_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_store_delete(
        store: *mut wp_store_t,
        key: wp_str_view_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_store_list_keys(
        store: *mut wp_store_t,
        out_keys_json: *mut wp_owned_str_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_store_destroy(store: *mut wp_store_t);

    /* --- Shared Core Helpers (Audio / Details / Markdown / Models / Pager) --- */
    pub fn wp_audio_inspect(
        audio_bytes: *const u8,
        audio_len: usize,
        filename: wp_str_view_t,
        format_hint: wp_audio_format_t,
        sample_rate_hz: u32,
        channels: u16,
        out_info_json: *mut wp_owned_str_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_markdown_scan_links(
        markdown: wp_str_view_t,
        max_links: u32,
        max_label_chars: u32,
        out_links_json: *mut wp_owned_str_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_details_extract_sources(
        events_json: wp_str_view_t,
        final_text: wp_str_view_t,
        include_markdown_links: u8,
        out_sources_json: *mut wp_owned_str_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_details_extract_artifacts(
        events_json: wp_str_view_t,
        final_text: wp_str_view_t,
        include_markdown_sandbox_links: u8,
        out_artifacts_json: *mut wp_owned_str_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_details_extract_file_references(
        events_json: wp_str_view_t,
        out_files_json: *mut wp_owned_str_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_models_search(
        catalog_json: wp_str_view_t,
        query: wp_str_view_t,
        mode: wp_match_mode_t,
        require_single: u8,
        out_matches_json: *mut wp_owned_str_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_models_resolve_selection(
        catalog_json: wp_str_view_t,
        requested_model_id: wp_str_view_t,
        requested_effort_id: wp_str_view_t,
        static_fallback_json: wp_str_view_t,
        out_selection_json: *mut wp_owned_str_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_query_items_json(
        items_json: wp_str_view_t,
        query: wp_str_view_t,
        mode: wp_match_mode_t,
        require_single: u8,
        limit: u32,
        out_items_json: *mut wp_owned_str_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_chats_list_all_with_projects(
        client: *mut wp_client_t,
        limit: u32,
        project_limit: u32,
        page_size: u32,
        max_pages: u32,
        cancel: *mut wp_cancel_token_t,
        out_chats_json: *mut wp_owned_str_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;

    /* --- Project Create Options --- */
    pub fn wp_project_create_options_init(opts: *mut wp_project_create_options_t);
    pub fn wp_projects_create_with_options(
        client: *mut wp_client_t,
        name: wp_str_view_t,
        instructions: wp_str_view_t,
        opts: *const wp_project_create_options_t,
        out_project_json: *mut wp_owned_str_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;

    /* --- Reactor-bound Asynchronous Entrypoints --- */
    pub fn wp_client_open_async(
        client: *mut wp_client_t,
        reactor: *mut wp_reactor_t,
        on_done: wp_async_status_cb,
        userdata: *mut c_void,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_client_close_async(
        client: *mut wp_client_t,
        reactor: *mut wp_reactor_t,
        on_done: wp_async_status_cb,
        userdata: *mut c_void,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_chats_list_async(
        client: *mut wp_client_t,
        reactor: *mut wp_reactor_t,
        cursor: wp_str_view_t,
        limit: u32,
        on_done: wp_async_str_cb,
        userdata: *mut c_void,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_chats_get_async(
        client: *mut wp_client_t,
        reactor: *mut wp_reactor_t,
        chat_id: wp_str_view_t,
        on_done: wp_async_str_cb,
        userdata: *mut c_void,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_chats_rename_async(
        client: *mut wp_client_t,
        reactor: *mut wp_reactor_t,
        chat_id: wp_str_view_t,
        title: wp_str_view_t,
        on_done: wp_async_status_cb,
        userdata: *mut c_void,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_chats_delete_async(
        client: *mut wp_client_t,
        reactor: *mut wp_reactor_t,
        chat_id: wp_str_view_t,
        on_done: wp_async_status_cb,
        userdata: *mut c_void,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_chats_branch_async(
        client: *mut wp_client_t,
        reactor: *mut wp_reactor_t,
        chat_id: wp_str_view_t,
        message_id: wp_str_view_t,
        on_done: wp_async_str_cb,
        userdata: *mut c_void,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_chats_move_to_project_async(
        client: *mut wp_client_t,
        reactor: *mut wp_reactor_t,
        chat_id: wp_str_view_t,
        project_id: wp_str_view_t,
        on_done: wp_async_status_cb,
        userdata: *mut c_void,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_chats_prepare_async(
        client: *mut wp_client_t,
        reactor: *mut wp_reactor_t,
        chat_id: wp_str_view_t,
        on_done: wp_async_str_cb,
        userdata: *mut c_void,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_chats_download_resource_async(
        client: *mut wp_client_t,
        reactor: *mut wp_reactor_t,
        chat_id: wp_str_view_t,
        resource_uri: wp_str_view_t,
        on_done: wp_async_bytes_cb,
        userdata: *mut c_void,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_models_list_async(
        client: *mut wp_client_t,
        reactor: *mut wp_reactor_t,
        force_refresh: u8,
        on_done: wp_async_str_cb,
        userdata: *mut c_void,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_projects_list_async(
        client: *mut wp_client_t,
        reactor: *mut wp_reactor_t,
        cursor: wp_str_view_t,
        limit: u32,
        on_done: wp_async_str_cb,
        userdata: *mut c_void,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_projects_get_async(
        client: *mut wp_client_t,
        reactor: *mut wp_reactor_t,
        project_id: wp_str_view_t,
        on_done: wp_async_str_cb,
        userdata: *mut c_void,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_projects_create_async(
        client: *mut wp_client_t,
        reactor: *mut wp_reactor_t,
        name: wp_str_view_t,
        instructions: wp_str_view_t,
        on_done: wp_async_str_cb,
        userdata: *mut c_void,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_projects_create_with_options_async(
        client: *mut wp_client_t,
        reactor: *mut wp_reactor_t,
        name: wp_str_view_t,
        instructions: wp_str_view_t,
        opts: *const wp_project_create_options_t,
        on_done: wp_async_str_cb,
        userdata: *mut c_void,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_projects_update_async(
        client: *mut wp_client_t,
        reactor: *mut wp_reactor_t,
        project_id: wp_str_view_t,
        name: wp_str_view_t,
        instructions: wp_str_view_t,
        on_done: wp_async_str_cb,
        userdata: *mut c_void,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_projects_delete_async(
        client: *mut wp_client_t,
        reactor: *mut wp_reactor_t,
        project_id: wp_str_view_t,
        on_done: wp_async_status_cb,
        userdata: *mut c_void,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_projects_attachments_list_async(
        client: *mut wp_client_t,
        reactor: *mut wp_reactor_t,
        project_id: wp_str_view_t,
        on_done: wp_async_str_cb,
        userdata: *mut c_void,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_projects_attachments_upload_async(
        client: *mut wp_client_t,
        reactor: *mut wp_reactor_t,
        project_id: wp_str_view_t,
        filename: wp_str_view_t,
        mime_type: wp_str_view_t,
        data: wp_bytes_view_t,
        on_done: wp_async_str_cb,
        userdata: *mut c_void,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_projects_attachments_delete_async(
        client: *mut wp_client_t,
        reactor: *mut wp_reactor_t,
        project_id: wp_str_view_t,
        attachment_id: wp_str_view_t,
        on_done: wp_async_status_cb,
        userdata: *mut c_void,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_projects_list_chats_async(
        client: *mut wp_client_t,
        reactor: *mut wp_reactor_t,
        project_id: wp_str_view_t,
        limit: u32,
        cursor: wp_str_view_t,
        on_done: wp_async_str_cb,
        userdata: *mut c_void,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_projects_options_async(
        client: *mut wp_client_t,
        reactor: *mut wp_reactor_t,
        on_done: wp_async_str_cb,
        userdata: *mut c_void,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_account_verify_async(
        client: *mut wp_client_t,
        reactor: *mut wp_reactor_t,
        on_done: wp_async_str_cb,
        userdata: *mut c_void,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_research_start_async(
        client: *mut wp_client_t,
        reactor: *mut wp_reactor_t,
        prompt: wp_str_view_t,
        chat_id: wp_str_view_t,
        model_id: wp_str_view_t,
        cancel: *mut wp_cancel_token_t,
        on_done: wp_async_str_cb,
        userdata: *mut c_void,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_research_approve_async(
        client: *mut wp_client_t,
        reactor: *mut wp_reactor_t,
        session_id: wp_str_view_t,
        chat_id: wp_str_view_t,
        cancel: *mut wp_cancel_token_t,
        on_done: wp_async_str_cb,
        userdata: *mut c_void,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_research_poll_async(
        client: *mut wp_client_t,
        reactor: *mut wp_reactor_t,
        session_id: wp_str_view_t,
        chat_id: wp_str_view_t,
        cancel: *mut wp_cancel_token_t,
        on_done: wp_async_str_cb,
        userdata: *mut c_void,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_research_cancel_async(
        client: *mut wp_client_t,
        reactor: *mut wp_reactor_t,
        session_id: wp_str_view_t,
        on_done: wp_async_status_cb,
        userdata: *mut c_void,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_audio_open_stream_async(
        client: *mut wp_client_t,
        reactor: *mut wp_reactor_t,
        config: *const wp_audio_config_t,
        on_event: wp_audio_event_fn,
        user_data: *mut c_void,
        cancel: *mut wp_cancel_token_t,
        on_done: wp_async_audio_stream_cb,
        userdata: *mut c_void,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_audio_stream_push_async(
        stream: *mut wp_audio_stream_t,
        reactor: *mut wp_reactor_t,
        audio_bytes: *const u8,
        audio_len: usize,
        on_done: wp_async_status_cb,
        userdata: *mut c_void,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_audio_stream_finish_async(
        stream: *mut wp_audio_stream_t,
        reactor: *mut wp_reactor_t,
        on_done: wp_async_str_cb,
        userdata: *mut c_void,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_audio_stream_cancel_async(
        stream: *mut wp_audio_stream_t,
        reactor: *mut wp_reactor_t,
        on_done: wp_async_status_cb,
        userdata: *mut c_void,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_audio_transcribe_async(
        client: *mut wp_client_t,
        reactor: *mut wp_reactor_t,
        audio_bytes: *const u8,
        audio_len: usize,
        config: *const wp_audio_config_t,
        cancel: *mut wp_cancel_token_t,
        on_done: wp_async_str_cb,
        userdata: *mut c_void,
        err: *mut wp_error_t,
    ) -> wp_status_t;
    pub fn wp_audio_transcribe_stream_async(
        client: *mut wp_client_t,
        reactor: *mut wp_reactor_t,
        audio_bytes: *const u8,
        audio_len: usize,
        config: *const wp_audio_config_t,
        on_event: wp_audio_event_fn,
        user_data: *mut c_void,
        cancel: *mut wp_cancel_token_t,
        on_done: wp_async_str_cb,
        userdata: *mut c_void,
        err: *mut wp_error_t,
    ) -> wp_status_t;
}
