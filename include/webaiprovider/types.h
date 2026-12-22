#ifndef WEBAIPROVIDER_TYPES_H
#define WEBAIPROVIDER_TYPES_H

#include <stddef.h>
#include <stdint.h>

#include "abi.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum wp_provider_type {
    WP_PROVIDER_UNKNOWN = 0,
    WP_PROVIDER_CHATGPT = 1,
    WP_PROVIDER_CLAUDE = 2,
    WP_PROVIDER_GEMINI = 3,
    WP_PROVIDER_GROK = 4
} wp_provider_type_t;

typedef enum wp_capability {
    WP_CAP_NONE = 0,
    WP_CAP_CHAT = 1,
    WP_CAP_TEMPORARY = 2,
    WP_CAP_HISTORY = 3,
    WP_CAP_RENAME = 4,
    WP_CAP_DELETE = 5,
    WP_CAP_AUTH = 6,
    WP_CAP_ATTACHMENTS = 7,
    WP_CAP_RESOURCES = 8,
    WP_CAP_PROJECTS = 9,
    WP_CAP_PROJECT_CREATE = 10,
    WP_CAP_PROJECT_UPDATE = 11,
    WP_CAP_PROJECT_DELETE = 12,
    WP_CAP_PROJECT_MEMBERSHIP = 13,
    WP_CAP_MODELS = 14,
    WP_CAP_EFFORT = 15,
    WP_CAP_MESSAGE_EDIT = 16,
    WP_CAP_MESSAGE_RETRY = 17,
    WP_CAP_CHAT_BRANCH = 18,
    WP_CAP_WEB_SEARCH = 19,
    WP_CAP_IMAGE_GENERATION = 20,
    WP_CAP_DEEP_RESEARCH = 21,
    WP_CAP_TRANSCRIBE = 22,
    WP_CAP_TEMPORARY_MULTI_TURN = 23
} wp_capability_t;

typedef uint64_t wp_capability_mask_t;

#define WP_CAP_BIT(cap) \
    (((long long)(cap) > 0 && (long long)(cap) < 64) ? (UINT64_C(1) << (unsigned)((long long)(cap) - 1)) : UINT64_C(0))

typedef enum wp_lifecycle_state {
    WP_LIFECYCLE_CREATED = 0,
    WP_LIFECYCLE_OPENING = 1,
    WP_LIFECYCLE_OPEN = 2,
    WP_LIFECYCLE_OPEN_FAILED = 3,
    WP_LIFECYCLE_CLOSING = 4,
    WP_LIFECYCLE_CLOSED = 5,
    WP_LIFECYCLE_CLOSE_FAILED = 6
} wp_lifecycle_state_t;

typedef enum wp_operation_state {
    WP_OP_PENDING = 0,
    WP_OP_PREPARING = 1,
    WP_OP_SENDING = 2,
    WP_OP_STREAMING = 3,
    WP_OP_COMPLETED = 4,
    WP_OP_FAILED = 5,
    WP_OP_CANCELLED = 6
} wp_operation_state_t;

typedef enum wp_stream_event_kind {
    WP_EVENT_THINKING_BEGIN = 1,
    WP_EVENT_THINKING_DELTA = 2,
    WP_EVENT_THINKING_REPLACE = 3,
    WP_EVENT_THINKING_END = 4,
    WP_EVENT_OUTPUT_BEGIN = 5,
    WP_EVENT_OUTPUT_DELTA = 6,
    WP_EVENT_OUTPUT_REPLACE = 7,
    WP_EVENT_OUTPUT_END = 8,
    WP_EVENT_GENERATION_END = 9,
    WP_EVENT_VERIFICATION_BEGIN = 10,
    WP_EVENT_RESPONSE_PARTS_RESOLVED = 11,
    WP_EVENT_SOURCE_DISCOVERED = 12,
    WP_EVENT_ARTIFACT_DISCOVERED = 13,
    WP_EVENT_RESEARCH_PLAN_READY = 14,
    WP_EVENT_RESEARCH_PROGRESS = 15,
    WP_EVENT_TOOL_EVENT = 16,
    WP_EVENT_STATUS_TERMINAL = 17
} wp_stream_event_kind_t;

typedef enum wp_audio_format {
    WP_AUDIO_UNKNOWN = 0,
    WP_AUDIO_PCM16 = 1,
    WP_AUDIO_WAV = 2,
    WP_AUDIO_OPUS = 3,
    WP_AUDIO_WEBM_OPUS = 4,
    WP_AUDIO_OGG_VORBIS = 5,
    WP_AUDIO_MP4_AAC = 6
} wp_audio_format_t;

typedef enum wp_transcription_event_kind {
    WP_TRANSCRIBE_SESSION_STARTED = 1,
    WP_TRANSCRIBE_SPEECH_STARTED = 2,
    WP_TRANSCRIBE_SPEECH_STOPPED = 3,
    WP_TRANSCRIBE_PARTIAL = 4,
    WP_TRANSCRIBE_FINAL = 5,
    WP_TRANSCRIBE_DONE = 6,
    WP_TRANSCRIBE_WARNING = 7,
    WP_TRANSCRIBE_ERROR = 8,
    WP_TRANSCRIBE_SERVER_STOP_REQUESTED = 9,
    WP_TRANSCRIBE_SESSION_EXPIRED = 10,
    WP_TRANSCRIBE_DISCONNECTED = 11
} wp_transcription_event_kind_t;

typedef enum wp_research_status {
    WP_RESEARCH_PLANNING = 0,
    WP_RESEARCH_WAITING_FOR_APPROVAL = 1,
    WP_RESEARCH_RUNNING = 2,
    WP_RESEARCH_PAUSED = 3,
    WP_RESEARCH_COMPLETED = 4,
    WP_RESEARCH_CANCELLED = 5,
    WP_RESEARCH_FAILED = 6
} wp_research_status_t;

typedef enum wp_tool_kind {
    WP_TOOL_NONE = 0,
    WP_TOOL_WEB_SEARCH = 1,
    WP_TOOL_IMAGE_GENERATION = 2,
    WP_TOOL_DEEP_RESEARCH = 3
} wp_tool_kind_t;

typedef enum wp_message_action {
    WP_ACTION_SEND = 0,
    WP_ACTION_EDIT = 1,
    WP_ACTION_RETRY = 2
} wp_message_action_t;

typedef enum wp_match_mode {
    WP_MATCH_CONTAINS = 0,
    WP_MATCH_EXACT = 1,
    WP_MATCH_STARTS_WITH = 2,
    WP_MATCH_ENDS_WITH = 3
} wp_match_mode_t;

typedef struct wp_attachment_input {
    wp_str_view_t path;
    wp_str_view_t name;
    wp_str_view_t mime_type;
    const uint8_t *data;
    size_t data_len;
} wp_attachment_input_t;

typedef struct wp_audio_config {
    uint32_t struct_size;
    wp_audio_format_t format;
    uint32_t sample_rate_hz;
    uint16_t channels;
    uint16_t bits_per_sample;
    wp_str_view_t language_hint;
    uint32_t timeout_ms; /* 0 = provider default */
} wp_audio_config_t;

typedef struct wp_transcription_event {
    uint32_t struct_size;
    wp_transcription_event_kind_t kind;
    wp_str_view_t text;
    wp_str_view_t utterance_id;
    wp_str_view_t language;
    wp_str_view_t error_message;
    int is_final;
    int64_t revision;              /* -1 if not provided */
    int64_t audio_start_ms;        /* -1 if not provided */
    int64_t audio_duration_ms;     /* -1 if not provided */
    int64_t session_expires_at_ms; /* -1 if not provided */
} wp_transcription_event_t;

typedef struct wp_timing_snapshot {
    uint32_t struct_size;
    double dns_ms;
    double tcp_connect_ms;
    double tls_connect_ms;
    double ready_ms;
    double first_byte_ms;
    double response_wait_ms;
    double total_ms;
    uint64_t connections_reused;
    uint64_t connections_opened;
} wp_timing_snapshot_t;

typedef struct wp_cookie_policy_info {
    uint32_t struct_size;
    wp_provider_type_t provider;
    wp_str_view_t origin;
    wp_str_view_t host;
    wp_str_view_t browser_domain;
    wp_str_view_t required_cookie;
    uint8_t allow_chunks;
} wp_cookie_policy_info_t;

/* Parse case-insensitive provider name ("chatgpt", "claude", "gemini", "grok"). */
WP_API wp_provider_type_t wp_provider_type_parse(wp_str_view_t name);

/* Return canonical lowercase name ("chatgpt", "claude", "gemini", "grok", or "unknown"). */
WP_API const char *wp_provider_type_name(wp_provider_type_t provider);

/* Return canonical capability string (e.g. "chat", "deep_research", or "none"). */
WP_API const char *wp_capability_name(wp_capability_t cap);

/* Return canonical uppercase lifecycle state name matching LifecycleState enum values. */
WP_API const char *wp_lifecycle_state_name(wp_lifecycle_state_t state);

#ifdef __cplusplus
}
#endif

#endif /* WEBAIPROVIDER_TYPES_H */
