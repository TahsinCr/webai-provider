#ifndef WEBAIPROVIDER_ERRORS_H
#define WEBAIPROVIDER_ERRORS_H

#include <stddef.h>
#include <stdint.h>

#include "abi.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum wp_status {
    WP_OK = 0,

    /* Core / ABI errors (1..99) */
    WP_ERR_INVALID_ARG = 1,
    WP_ERR_OUT_OF_MEMORY = 2,
    WP_ERR_BUFFER_TOO_SMALL = 3,
    WP_ERR_ABI_MISMATCH = 4,
    WP_ERR_INVALID_STATE = 5,
    WP_ERR_CONFIGURATION = 6,
    WP_ERR_CANCELLED = 7,
    WP_ERR_UNSUPPORTED_OPERATION = 8,
    WP_ERR_AMBIGUOUS_MATCH = 9,
    WP_ERR_TIMEOUT = 10,

    /* Transport / Stream errors (100..199) */
    WP_ERR_PROVIDER = 100,
    WP_ERR_REQUEST_NOT_SENT = 101,
    WP_ERR_STREAM = 102,
    WP_ERR_FRAME_DECODE = 103,
    WP_ERR_REMOTE_NOT_FOUND = 104,
    WP_ERR_COMPATIBILITY = 105,

    /* Auth / Limit errors (200..299) */
    WP_ERR_AUTH = 200,
    WP_ERR_ACCOUNT_PAUSED = 201,
    WP_ERR_FEATURE_UNAVAILABLE = 202,
    WP_ERR_RATE_LIMITED = 203,
    WP_ERR_CHAT_RATE_LIMIT = 204,
    WP_ERR_PROMPT_TOO_LONG = 205,

    /* Content / Audio errors (300..399) */
    WP_ERR_CONTENT = 300,
    WP_ERR_AUDIO_VALIDATION = 301,
    WP_ERR_TRANSCRIPTION = 302,

    /* Addon / Profile errors (400..499) */
    WP_ERR_PROFILE = 400,
    WP_ERR_PROFILE_NOT_FOUND = 401,
    WP_ERR_PROFILE_SESSION_NOT_FOUND = 402,
    WP_ERR_PROFILE_DEPENDENCY = 403,
    WP_ERR_PROFILE_PERMISSION = 404,
    WP_ERR_PROFILE_DATABASE = 405,
    WP_ERR_PROFILE_KEYRING = 406,
    WP_ERR_PROFILE_DECRYPTION = 407,
    WP_ERR_PROFILE_TIMEOUT = 408,
    WP_ERR_PROFILE_INVALID_RESULT = 409
} wp_status_t;

typedef enum wp_tristate {
    WP_TRISTATE_UNKNOWN = -1,
    WP_TRISTATE_FALSE = 0,
    WP_TRISTATE_TRUE = 1
} wp_tristate_t;

typedef struct wp_error {
    uint32_t struct_size;
    wp_status_t status;
    uint32_t http_status;
    int64_t retry_after_ms;       /* < 0 when unspecified */
    wp_tristate_t message_submitted;
    uint32_t capability;          /* wp_capability_t (0 when unset) */
    uint8_t fatal;
    char code[64];
    char provider[32];
    char *message;                /* owned NUL-terminated string; release via wp_error_reset() */
    size_t message_len;
    void *alloc_ctx_;
    void (*free_fn_)(void *ctx, void *ptr);
} wp_error_t;

/* Initialize a caller-allocated wp_error_t before passing it to ABI functions. */
WP_API void wp_error_init(wp_error_t *err);

/* Reset err to an empty WP_OK state and free any owned message buffer. Safe with NULL. */
WP_API void wp_error_reset(wp_error_t *err);

/* Return the canonical snake_case code string for a status code (never NULL). */
WP_API const char *wp_status_code_name(wp_status_t status);

#ifdef __cplusplus
}
#endif

#endif /* WEBAIPROVIDER_ERRORS_H */
