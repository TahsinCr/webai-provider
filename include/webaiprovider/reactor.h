#ifndef WEBAIPROVIDER_REACTOR_H
#define WEBAIPROVIDER_REACTOR_H

#include <stddef.h>
#include <stdint.h>

#include "abi.h"
#include "errors.h"
#include "types.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef int64_t wp_socket_t;
#define WP_INVALID_SOCKET ((wp_socket_t)-1)

typedef enum wp_poll_events {
    WP_POLL_NONE = 0u,
    WP_POLL_READ = 1u,
    WP_POLL_WRITE = 2u,
    WP_POLL_ERROR = 4u
} wp_poll_events_t;

typedef struct wp_reactor_vtable {
    uint32_t struct_size;
    void *ctx;
    wp_status_t (*watch_socket)(
        void *ctx,
        wp_socket_t sock,
        uint32_t events_mask, /* WP_POLL_NONE = remove & release watch */
        void **socket_userdata,
        wp_error_t *err
    );
    wp_status_t (*set_timer)(
        void *ctx,
        int64_t timeout_ms,   /* < 0 = cancel timer, 0 = fire immediately */
        wp_error_t *err
    );
    void (*wakeup)(void *ctx);      /* optional cross-thread wakeup */
    void (*destroy_ctx)(void *ctx); /* optional */
} wp_reactor_vtable_t;

struct wp_runtime;
typedef struct wp_reactor wp_reactor_t;

WP_API void wp_reactor_vtable_init(wp_reactor_vtable_t *vtable);

/* External host event loop (Python asyncio / Node libuv / custom executor). */
WP_API wp_status_t wp_reactor_create_external(
    struct wp_runtime *runtime,
    const wp_reactor_vtable_t *vtable,
    wp_reactor_t **out_reactor,
    wp_error_t *err
);

/* Single shared background C reactor (1 thread total). */
WP_API wp_status_t wp_reactor_create_shared(
    struct wp_runtime *runtime,
    wp_reactor_t **out_reactor,
    wp_error_t *err
);

WP_API wp_status_t wp_reactor_on_socket(
    wp_reactor_t *reactor,
    wp_socket_t sock,
    uint32_t events_mask,
    wp_error_t *err
);

WP_API wp_status_t wp_reactor_on_timer(wp_reactor_t *reactor, wp_error_t *err);

WP_API wp_status_t wp_reactor_drain_wakeups(wp_reactor_t *reactor, wp_error_t *err);

WP_API void wp_reactor_destroy(wp_reactor_t *reactor);

#ifdef __cplusplus
}
#endif

#endif /* WEBAIPROVIDER_REACTOR_H */
