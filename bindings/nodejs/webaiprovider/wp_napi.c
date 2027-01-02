#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include <node_api.h>
#include <uv.h>

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "webaiprovider/webaiprovider.h"

#define NAPI_CHECK(env, expr)                                           \
    do {                                                                \
        if ((expr) != napi_ok) {                                        \
            napi_throw_error((env), NULL, "N-API call failed: " #expr); \
            return NULL;                                                \
        }                                                               \
    } while (0)

enum { STREAM_WINDOW = 64, STREAM_ACK_BATCH = 16 };

typedef struct {
    char *data;
    size_t len;
} wp_cstr_buf_t;

static int copy_utf8_arg(napi_env env, napi_value val, wp_cstr_buf_t *out) {
    out->data = NULL;
    out->len = 0;
    size_t need = 0;
    if (napi_get_value_string_utf8(env, val, NULL, 0, &need) != napi_ok) return -1;
    out->data = (char *)malloc(need + 1u);
    if (!out->data) {
        napi_throw_error(env, NULL, "Out of memory");
        return -1;
    }
    size_t got = 0;
    if (napi_get_value_string_utf8(env, val, out->data, need + 1u, &got) != napi_ok) {
        free(out->data);
        out->data = NULL;
        return -1;
    }
    out->len = got;
    return 0;
}

static wp_str_view_t view_from_buf(const wp_cstr_buf_t *b) {
    wp_str_view_t v;
    v.data = (b && b->data && b->len > 0) ? b->data : NULL;
    v.len = b ? b->len : 0u;
    return v;
}

static napi_value make_wp_error_obj_const(
    napi_env env,
    wp_status_t fallback_status,
    const wp_error_t *err
) {
    wp_status_t st = (err && err->status != WP_OK) ? err->status : fallback_status;
    const char *code_c = (err && err->code[0] != '\0') ? err->code : wp_status_code_name(st);
    const char *prov_c = (err && err->provider[0] != '\0') ? err->provider : "";
    const char *msg_c = (err && err->message && err->message_len > 0) ? err->message : code_c;

    napi_value msg_val, code_val, err_obj;
    napi_create_string_utf8(env, msg_c, NAPI_AUTO_LENGTH, &msg_val);
    napi_create_string_utf8(env, code_c, NAPI_AUTO_LENGTH, &code_val);
    napi_create_error(env, code_val, msg_val, &err_obj);

    napi_value v;
    napi_create_int32(env, (int32_t)st, &v);
    napi_set_named_property(env, err_obj, "wpStatus", v);
    napi_set_named_property(env, err_obj, "wpCode", code_val);
    napi_create_string_utf8(env, prov_c, NAPI_AUTO_LENGTH, &v);
    napi_set_named_property(env, err_obj, "wpProvider", v);
    napi_create_uint32(env, err ? err->http_status : 0u, &v);
    napi_set_named_property(env, err_obj, "wpHttpStatus", v);
    napi_create_int64(env, err ? err->retry_after_ms : -1, &v);
    napi_set_named_property(env, err_obj, "wpRetryAfterMs", v);
    napi_create_uint32(env, err ? err->capability : 0u, &v);
    napi_set_named_property(env, err_obj, "wpCapability", v);
    napi_get_boolean(env, err ? (err->fatal != 0) : true, &v);
    napi_set_named_property(env, err_obj, "wpFatal", v);
    if (!err || err->message_submitted == WP_TRISTATE_UNKNOWN) {
        napi_get_null(env, &v);
    } else {
        napi_get_boolean(env, err->message_submitted == WP_TRISTATE_TRUE, &v);
    }
    napi_set_named_property(env, err_obj, "wpMessageSubmitted", v);
    return err_obj;
}

static napi_value make_wp_error_obj(napi_env env, wp_status_t fallback_status, wp_error_t *err) {
    napi_value err_obj = make_wp_error_obj_const(env, fallback_status, err);
    if (err) wp_error_reset(err);
    return err_obj;
}

static napi_value throw_wp_error(napi_env env, wp_status_t fallback_status, wp_error_t *err) {
    napi_value e = make_wp_error_obj(env, fallback_status, err);
    napi_throw(env, e);
    return NULL;
}

static napi_value make_timing_obj(napi_env env, const wp_timing_snapshot_t *t) {
    napi_value obj, v;
    napi_create_object(env, &obj);
    napi_create_double(env, t ? t->dns_ms : 0.0, &v);
    napi_set_named_property(env, obj, "dnsMs", v);
    napi_create_double(env, t ? t->tcp_connect_ms : 0.0, &v);
    napi_set_named_property(env, obj, "tcpConnectMs", v);
    napi_create_double(env, t ? t->tls_connect_ms : 0.0, &v);
    napi_set_named_property(env, obj, "tlsConnectMs", v);
    napi_create_double(env, t ? t->ready_ms : 0.0, &v);
    napi_set_named_property(env, obj, "readyMs", v);
    napi_create_double(env, t ? t->first_byte_ms : 0.0, &v);
    napi_set_named_property(env, obj, "firstByteMs", v);
    napi_create_double(env, t ? t->response_wait_ms : 0.0, &v);
    napi_set_named_property(env, obj, "responseWaitMs", v);
    napi_create_double(env, t ? t->total_ms : 0.0, &v);
    napi_set_named_property(env, obj, "totalMs", v);
    napi_create_int64(env, t ? (int64_t)t->connections_reused : 0, &v);
    napi_set_named_property(env, obj, "connectionsReused", v);
    napi_create_int64(env, t ? (int64_t)t->connections_opened : 0, &v);
    napi_set_named_property(env, obj, "connectionsOpened", v);
    return obj;
}

static napi_value owned_str_to_js(napi_env env, wp_owned_str_t *s) {
    napi_value out;
    napi_status st = napi_create_string_utf8(env, s->data ? s->data : "", s->len, &out);
    wp_owned_str_free(s);
    if (st != napi_ok) {
        napi_throw_error(env, NULL, "Failed to create JS string");
        return NULL;
    }
    return out;
}

static wp_provider_type_t parse_provider_napi(napi_env env, napi_value val) {
    napi_valuetype t = napi_undefined;
    if (napi_typeof(env, val, &t) != napi_ok) return WP_PROVIDER_UNKNOWN;
    if (t == napi_number) {
        int32_t n = 0;
        napi_get_value_int32(env, val, &n);
        return (wp_provider_type_t)n;
    }
    if (t == napi_string) {
        wp_cstr_buf_t b;
        if (copy_utf8_arg(env, val, &b) != 0) return WP_PROVIDER_UNKNOWN;
        wp_provider_type_t p = wp_provider_type_parse(view_from_buf(&b));
        free(b.data);
        return p;
    }
    napi_throw_type_error(env, NULL, "provider must be a string or number");
    return WP_PROVIDER_UNKNOWN;
}

static int copy_opt_prop_str(napi_env env, napi_value obj, const char *key, wp_cstr_buf_t *out) {
    out->data = NULL;
    out->len = 0;
    bool has = false;
    if (napi_has_named_property(env, obj, key, &has) != napi_ok || !has) return 0;
    napi_value val;
    if (napi_get_named_property(env, obj, key, &val) != napi_ok) return -1;
    napi_valuetype t = napi_undefined;
    napi_typeof(env, val, &t);
    if (t == napi_undefined || t == napi_null) return 0;
    if (t != napi_string) return -1;
    return copy_utf8_arg(env, val, out);
}

static int copy_opt_prop_u32(napi_env env, napi_value obj, const char *key, uint32_t *out) {
    bool has = false;
    if (napi_has_named_property(env, obj, key, &has) != napi_ok || !has) return 0;
    napi_value val;
    if (napi_get_named_property(env, obj, key, &val) != napi_ok) return -1;
    napi_valuetype t = napi_undefined;
    napi_typeof(env, val, &t);
    if (t == napi_undefined || t == napi_null) return 0;
    if (t != napi_number) return -1;
    return napi_get_value_uint32(env, val, out) == napi_ok ? 0 : -1;
}

static int copy_opt_prop_i32(napi_env env, napi_value obj, const char *key, int32_t *out) {
    bool has = false;
    if (napi_has_named_property(env, obj, key, &has) != napi_ok || !has) return 0;
    napi_value val;
    if (napi_get_named_property(env, obj, key, &val) != napi_ok) return -1;
    napi_valuetype t = napi_undefined;
    napi_typeof(env, val, &t);
    if (t == napi_undefined || t == napi_null) return 0;
    if (t != napi_number) return -1;
    return napi_get_value_int32(env, val, out) == napi_ok ? 0 : -1;
}

static int copy_opt_prop_bool(napi_env env, napi_value obj, const char *key, bool *out) {
    bool has = false;
    if (napi_has_named_property(env, obj, key, &has) != napi_ok || !has) return 0;
    napi_value val;
    if (napi_get_named_property(env, obj, key, &val) != napi_ok) return -1;
    napi_valuetype t = napi_undefined;
    napi_typeof(env, val, &t);
    if (t == napi_undefined || t == napi_null) return 0;
    if (t != napi_boolean) return -1;
    return napi_get_value_bool(env, val, out) == napi_ok ? 0 : -1;
}

static int copy_bytes_val(napi_env env, napi_value val, uint8_t **out_data, size_t *out_len) {
    *out_data = NULL;
    *out_len = 0;
    bool is_buf = false;
    bool is_ta = false;
    napi_is_buffer(env, val, &is_buf);
    napi_is_typedarray(env, val, &is_ta);
    void *src = NULL;
    size_t slen = 0;
    if (is_buf) {
        napi_get_buffer_info(env, val, &src, &slen);
    } else if (is_ta) {
        napi_typedarray_type tt;
        napi_value ab;
        size_t off = 0;
        napi_get_typedarray_info(env, val, &tt, &slen, &src, &ab, &off);
    } else {
        napi_valuetype t = napi_undefined;
        napi_typeof(env, val, &t);
        if (t == napi_string) {
            wp_cstr_buf_t tmp = {NULL, 0};
            if (copy_utf8_arg(env, val, &tmp) != 0) return -1;
            *out_data = (uint8_t *)tmp.data;
            *out_len = tmp.len;
            return 0;
        }
        return -1;
    }
    if (slen > 0 && src) {
        *out_data = (uint8_t *)malloc(slen);
        if (!*out_data) return -1;
        memcpy(*out_data, src, slen);
        *out_len = slen;
    }
    return 0;
}

typedef struct {
    wp_kv_t *kvs;
    char **strs;
    size_t count;
} napi_kv_pack_t;

static void free_napi_kv_pack(napi_kv_pack_t *p) {
    if (p->strs) {
        for (size_t i = 0; i < p->count * 2u; ++i) free(p->strs[i]);
        free(p->strs);
        p->strs = NULL;
    }
    free(p->kvs);
    p->kvs = NULL;
    p->count = 0;
}

static int pack_kv_from_js_object(napi_env env, napi_value obj, napi_kv_pack_t *pack) {
    memset(pack, 0, sizeof(*pack));
    napi_value keys;
    if (napi_get_property_names(env, obj, &keys) != napi_ok) return -1;
    uint32_t len = 0;
    if (napi_get_array_length(env, keys, &len) != napi_ok) return -1;
    if (len == 0) return 0;

    pack->kvs = (wp_kv_t *)calloc((size_t)len, sizeof(wp_kv_t));
    pack->strs = (char **)calloc((size_t)len * 2u, sizeof(char *));
    if (!pack->kvs || !pack->strs) {
        free_napi_kv_pack(pack);
        napi_throw_error(env, NULL, "Out of memory");
        return -1;
    }

    for (uint32_t i = 0; i < len; ++i) {
        napi_value k_val, v_val, k_str, v_str;
        napi_get_element(env, keys, i, &k_val);
        napi_get_property(env, obj, k_val, &v_val);
        if (napi_coerce_to_string(env, k_val, &k_str) != napi_ok ||
            napi_coerce_to_string(env, v_val, &v_str) != napi_ok) {
            free_napi_kv_pack(pack);
            return -1;
        }
        wp_cstr_buf_t kb, vb;
        if (copy_utf8_arg(env, k_str, &kb) != 0) {
            free_napi_kv_pack(pack);
            return -1;
        }
        if (copy_utf8_arg(env, v_str, &vb) != 0) {
            free(kb.data);
            free_napi_kv_pack(pack);
            return -1;
        }
        pack->strs[pack->count * 2u] = kb.data;
        pack->strs[pack->count * 2u + 1u] = vb.data;
        pack->kvs[pack->count].key = view_from_buf(&kb);
        pack->kvs[pack->count].value = view_from_buf(&vb);
        pack->count += 1u;
    }
    return 0;
}

/* ============================================================================
 * Per-napi_env Native libuv A2 Reactor (zero extra OS threads)
 * ============================================================================ */

typedef struct wp_uv_reactor wp_uv_reactor_t;
typedef struct wp_js_send_stream send_stream_req_t;

typedef struct {
    wp_uv_reactor_t *default_reactor;
} wp_uv_env_data_t;

typedef struct {
    uv_poll_t poll;
    wp_uv_reactor_t *ctx;
    wp_socket_t sock;
    bool closing;
} wp_uv_sock_t;

struct wp_uv_reactor {
    napi_env env;
    uv_loop_t *loop;
    wp_reactor_t *reactor;
    uv_timer_t timer;
    uv_async_t wakeup_async;
    napi_ref async_resource_ref;
    napi_async_context async_ctx;
    int open_handles;
    int active_ops;
    bool closing;
    bool destroyed;
    send_stream_req_t *active_streams;
};

static void uv_reactor_op_begin(wp_uv_reactor_t *ctx) {
    if (!ctx || ctx->closing) return;
    ctx->active_ops += 1;
    if (ctx->active_ops == 1) {
        uv_ref((uv_handle_t *)&ctx->wakeup_async);
    }
}

static void uv_reactor_op_end(wp_uv_reactor_t *ctx) {
    if (!ctx || ctx->closing) return;
    if (ctx->active_ops > 0) {
        ctx->active_ops -= 1;
        if (ctx->active_ops == 0) {
            uv_unref((uv_handle_t *)&ctx->wakeup_async);
        }
    }
}

static void uv_reactor_handle_closed(wp_uv_reactor_t *ctx) {
    if (!ctx) return;
    ctx->open_handles -= 1;
    if (ctx->destroyed && ctx->open_handles == 0) {
        free(ctx);
    }
}

static void uv_on_poll_close(uv_handle_t *h) {
    wp_uv_sock_t *s = (wp_uv_sock_t *)h->data;
    if (!s) return;
    wp_uv_reactor_t *ctx = s->ctx;
    free(s);
    uv_reactor_handle_closed(ctx);
}

static void uv_on_aux_close(uv_handle_t *h) {
    wp_uv_reactor_t *ctx = (wp_uv_reactor_t *)h->data;
    uv_reactor_handle_closed(ctx);
}

typedef struct {
    napi_handle_scope hscope;
    napi_callback_scope cb_scope;
    bool entered;
} uv_scope_t;

static bool uv_reactor_enter(wp_uv_reactor_t *ctx, uv_scope_t *sc) {
    sc->hscope = NULL;
    sc->cb_scope = NULL;
    sc->entered = false;
    if (!ctx || ctx->closing || !ctx->reactor) return false;
    if (napi_open_handle_scope(ctx->env, &sc->hscope) != napi_ok) return false;
    napi_value res;
    if (napi_get_reference_value(ctx->env, ctx->async_resource_ref, &res) != napi_ok ||
        napi_open_callback_scope(ctx->env, res, ctx->async_ctx, &sc->cb_scope) != napi_ok) {
        napi_close_handle_scope(ctx->env, sc->hscope);
        sc->hscope = NULL;
        return false;
    }
    sc->entered = true;
    return true;
}

static void uv_reactor_leave(wp_uv_reactor_t *ctx, uv_scope_t *sc) {
    if (!sc->entered) return;
    napi_close_callback_scope(ctx->env, sc->cb_scope);
    napi_close_handle_scope(ctx->env, sc->hscope);
    sc->entered = false;
}

static void uv_on_poll(uv_poll_t *handle, int status, int events) {
    wp_uv_sock_t *s = (wp_uv_sock_t *)handle->data;
    if (!s || s->closing || !s->ctx || s->ctx->closing || !s->ctx->reactor) return;
    wp_uv_reactor_t *ctx = s->ctx;
    uint32_t mask = WP_POLL_NONE;
    if (status < 0) {
        mask = WP_POLL_ERROR | WP_POLL_READ | WP_POLL_WRITE;
    } else {
        if (events & UV_READABLE) mask |= WP_POLL_READ;
        if (events & UV_WRITABLE) mask |= WP_POLL_WRITE;
#ifdef UV_DISCONNECT
        if (events & UV_DISCONNECT) mask |= WP_POLL_ERROR;
#endif
    }
    uv_scope_t sc;
    if (!uv_reactor_enter(ctx, &sc)) return;
    wp_error_t err;
    wp_error_init(&err);
    (void)wp_reactor_on_socket(ctx->reactor, s->sock, mask, &err);
    wp_error_reset(&err);
    uv_reactor_leave(ctx, &sc);
}

static void uv_on_timer(uv_timer_t *handle) {
    wp_uv_reactor_t *ctx = (wp_uv_reactor_t *)handle->data;
    uv_scope_t sc;
    if (!uv_reactor_enter(ctx, &sc)) return;
    wp_error_t err;
    wp_error_init(&err);
    (void)wp_reactor_on_timer(ctx->reactor, &err);
    wp_error_reset(&err);
    uv_reactor_leave(ctx, &sc);
}

static void uv_on_wakeup(uv_async_t *handle) {
    wp_uv_reactor_t *ctx = (wp_uv_reactor_t *)handle->data;
    uv_scope_t sc;
    if (!uv_reactor_enter(ctx, &sc)) return;
    wp_error_t err;
    wp_error_init(&err);
    (void)wp_reactor_drain_wakeups(ctx->reactor, &err);
    wp_error_reset(&err);
    uv_reactor_leave(ctx, &sc);
}

static wp_status_t uv_watch_socket(
    void *vctx,
    wp_socket_t sock,
    uint32_t mask,
    void **socket_userdata,
    wp_error_t *err
) {
    (void)err;
    wp_uv_reactor_t *ctx = (wp_uv_reactor_t *)vctx;
    wp_uv_sock_t *s = socket_userdata ? (wp_uv_sock_t *)(*socket_userdata) : NULL;
    if (!ctx) return WP_ERR_INVALID_STATE;
    if (mask == WP_POLL_NONE || ctx->closing) {
        if (socket_userdata) *socket_userdata = NULL;
        if (s && !s->closing) {
            s->closing = true;
            uv_poll_stop(&s->poll);
            uv_close((uv_handle_t *)&s->poll, uv_on_poll_close);
        }
        return WP_OK;
    }
    if (!s) {
        s = (wp_uv_sock_t *)calloc(1, sizeof(wp_uv_sock_t));
        if (!s) return WP_ERR_OUT_OF_MEMORY;
        if (uv_poll_init_socket(ctx->loop, &s->poll, (uv_os_sock_t)sock) != 0) {
            free(s);
            return WP_ERR_INVALID_STATE;
        }
        s->poll.data = s;
        s->ctx = ctx;
        s->sock = sock;
        s->closing = false;
        ctx->open_handles += 1;
        if (socket_userdata) *socket_userdata = s;
    }
    int uv_events = 0;
    if (mask & WP_POLL_READ) uv_events |= UV_READABLE;
    if (mask & WP_POLL_WRITE) uv_events |= UV_WRITABLE;
#ifdef UV_DISCONNECT
    uv_events |= UV_DISCONNECT;
#endif
    if (uv_poll_start(&s->poll, uv_events, uv_on_poll) != 0) {
        return WP_ERR_INVALID_STATE;
    }
    return WP_OK;
}

static wp_status_t uv_set_timer(void *vctx, int64_t timeout_ms, wp_error_t *err) {
    (void)err;
    wp_uv_reactor_t *ctx = (wp_uv_reactor_t *)vctx;
    if (!ctx) return WP_ERR_INVALID_STATE;
    if (ctx->closing || timeout_ms < 0) {
        uv_timer_stop(&ctx->timer);
        return WP_OK;
    }
    if (uv_timer_start(&ctx->timer, uv_on_timer, (uint64_t)timeout_ms, 0u) != 0) {
        return WP_ERR_INVALID_STATE;
    }
    return WP_OK;
}

static void uv_wakeup(void *vctx) {
    wp_uv_reactor_t *ctx = (wp_uv_reactor_t *)vctx;
    if (ctx && !ctx->closing) {
        (void)uv_async_send(&ctx->wakeup_async);
    }
}

static void free_env_instance_data(napi_env env, void *data, void *hint) {
    (void)env;
    (void)hint;
    free(data);
}

static void send_stream_env_cleanup(send_stream_req_t *sr);

static void uv_reactor_env_cleanup(void *arg) {
    wp_uv_reactor_t *ctx = (wp_uv_reactor_t *)arg;
    if (!ctx || ctx->destroyed) return;
    ctx->closing = true;
    ctx->destroyed = true;

    wp_uv_env_data_t *ed = NULL;
    if (napi_get_instance_data(ctx->env, (void **)&ed) == napi_ok && ed) {
        if (ed->default_reactor == ctx) ed->default_reactor = NULL;
    }

    while (ctx->active_streams) {
        send_stream_req_t *sr = ctx->active_streams;
        send_stream_env_cleanup(sr);
    }

    if (ctx->reactor) {
        wp_reactor_t *r = ctx->reactor;
        ctx->reactor = NULL;
        wp_reactor_destroy(r);
    }

    if (ctx->async_ctx) {
        napi_async_destroy(ctx->env, ctx->async_ctx);
        ctx->async_ctx = NULL;
    }
    if (ctx->async_resource_ref) {
        napi_delete_reference(ctx->env, ctx->async_resource_ref);
        ctx->async_resource_ref = NULL;
    }

    uv_timer_stop(&ctx->timer);
    uv_close((uv_handle_t *)&ctx->timer, uv_on_aux_close);
    uv_close((uv_handle_t *)&ctx->wakeup_async, uv_on_aux_close);
}

static wp_uv_reactor_t *get_or_create_uv_reactor(napi_env env) {
    wp_uv_env_data_t *ed = NULL;
    if (napi_get_instance_data(env, (void **)&ed) != napi_ok || !ed) {
        ed = (wp_uv_env_data_t *)calloc(1, sizeof(wp_uv_env_data_t));
        if (!ed) {
            napi_throw_error(env, NULL, "Out of memory");
            return NULL;
        }
        if (napi_set_instance_data(env, ed, free_env_instance_data, NULL) != napi_ok) {
            free(ed);
            napi_throw_error(env, NULL, "Failed to store instance data");
            return NULL;
        }
    }
    if (ed->default_reactor && !ed->default_reactor->closing) {
        return ed->default_reactor;
    }

    uv_loop_t *loop = NULL;
    if (napi_get_uv_event_loop(env, &loop) != napi_ok || !loop) {
        napi_throw_error(env, NULL, "Failed to get libuv event loop");
        return NULL;
    }

    wp_uv_reactor_t *ctx = (wp_uv_reactor_t *)calloc(1, sizeof(wp_uv_reactor_t));
    if (!ctx) {
        napi_throw_error(env, NULL, "Out of memory");
        return NULL;
    }
    ctx->env = env;
    ctx->loop = loop;
    ctx->open_handles = 2;

    if (uv_timer_init(loop, &ctx->timer) != 0) {
        free(ctx);
        napi_throw_error(env, NULL, "Failed to initialize libuv timer");
        return NULL;
    }
    ctx->timer.data = ctx;

    if (uv_async_init(loop, &ctx->wakeup_async, uv_on_wakeup) != 0) {
        ctx->destroyed = true;
        ctx->open_handles = 1;
        uv_close((uv_handle_t *)&ctx->timer, uv_on_aux_close);
        napi_throw_error(env, NULL, "Failed to initialize libuv async wakeup");
        return NULL;
    }
    ctx->wakeup_async.data = ctx;
    /* Idle reactor must never keep the Node.js event loop alive on exit. */
    uv_unref((uv_handle_t *)&ctx->wakeup_async);

    napi_value res_obj, res_name;
    if (napi_create_object(env, &res_obj) != napi_ok ||
        napi_create_reference(env, res_obj, 1, &ctx->async_resource_ref) != napi_ok ||
        napi_create_string_utf8(env, "wp_uv_reactor", NAPI_AUTO_LENGTH, &res_name) != napi_ok ||
        napi_async_init(env, res_obj, res_name, &ctx->async_ctx) != napi_ok) {
        if (ctx->async_resource_ref) {
            napi_delete_reference(env, ctx->async_resource_ref);
            ctx->async_resource_ref = NULL;
        }
        ctx->destroyed = true;
        uv_close((uv_handle_t *)&ctx->timer, uv_on_aux_close);
        uv_close((uv_handle_t *)&ctx->wakeup_async, uv_on_aux_close);
        napi_throw_error(env, NULL, "Failed to initialize reactor async context");
        return NULL;
    }

    wp_reactor_vtable_t vt;
    wp_reactor_vtable_init(&vt);
    vt.ctx = ctx;
    vt.watch_socket = uv_watch_socket;
    vt.set_timer = uv_set_timer;
    vt.wakeup = uv_wakeup;

    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = wp_reactor_create_external(NULL, &vt, &ctx->reactor, &err);
    if (rc != WP_OK) {
        napi_async_destroy(env, ctx->async_ctx);
        ctx->async_ctx = NULL;
        napi_delete_reference(env, ctx->async_resource_ref);
        ctx->async_resource_ref = NULL;
        ctx->destroyed = true;
        uv_close((uv_handle_t *)&ctx->timer, uv_on_aux_close);
        uv_close((uv_handle_t *)&ctx->wakeup_async, uv_on_aux_close);
        (void)throw_wp_error(env, rc, &err);
        return NULL;
    }
    wp_error_reset(&err);

    if (napi_add_env_cleanup_hook(env, uv_reactor_env_cleanup, ctx) != napi_ok) {
        wp_reactor_destroy(ctx->reactor);
        ctx->reactor = NULL;
        napi_async_destroy(env, ctx->async_ctx);
        ctx->async_ctx = NULL;
        napi_delete_reference(env, ctx->async_resource_ref);
        ctx->async_resource_ref = NULL;
        ctx->destroyed = true;
        uv_close((uv_handle_t *)&ctx->timer, uv_on_aux_close);
        uv_close((uv_handle_t *)&ctx->wakeup_async, uv_on_aux_close);
        napi_throw_error(env, NULL, "Failed to register reactor cleanup hook");
        return NULL;
    }

    ed->default_reactor = ctx;
    return ctx;
}

/* ============================================================================
 * Sync utilities
 * ============================================================================ */

static napi_value js_abi_version(napi_env env, napi_callback_info info) {
    (void)info;
    napi_value out;
    NAPI_CHECK(env, napi_create_uint32(env, wp_abi_version(), &out));
    return out;
}

static napi_value js_version_string(napi_env env, napi_callback_info info) {
    (void)info;
    napi_value out;
    NAPI_CHECK(env, napi_create_string_utf8(env, wp_version_string(), NAPI_AUTO_LENGTH, &out));
    return out;
}

static napi_value js_status_code_name(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    int32_t st = 0;
    NAPI_CHECK(env, napi_get_value_int32(env, argv[0], &st));
    napi_value out;
    NAPI_CHECK(
        env, napi_create_string_utf8(env, wp_status_code_name((wp_status_t)st), NAPI_AUTO_LENGTH, &out)
    );
    return out;
}

static napi_value js_parse_provider(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    wp_cstr_buf_t b;
    if (copy_utf8_arg(env, argv[0], &b) != 0) return NULL;
    wp_provider_type_t p = wp_provider_type_parse(view_from_buf(&b));
    free(b.data);
    napi_value out;
    NAPI_CHECK(env, napi_create_int32(env, (int32_t)p, &out));
    return out;
}

static napi_value js_provider_name(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    int32_t p = 0;
    NAPI_CHECK(env, napi_get_value_int32(env, argv[0], &p));
    napi_value out;
    NAPI_CHECK(
        env,
        napi_create_string_utf8(env, wp_provider_type_name((wp_provider_type_t)p), NAPI_AUTO_LENGTH, &out)
    );
    return out;
}

static napi_value js_cookie_policy_info(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    wp_provider_type_t prov = parse_provider_napi(env, argv[0]);
    bool pending = false;
    napi_is_exception_pending(env, &pending);
    if (pending) return NULL;

    wp_cookie_policy_info_t pol;
    memset(&pol, 0, sizeof(pol));
    pol.struct_size = (uint32_t)sizeof(pol);
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = wp_cookie_policy_get(prov, &pol, &err);
    if (rc != WP_OK) return throw_wp_error(env, rc, &err);
    wp_error_reset(&err);

    napi_value obj, v;
    NAPI_CHECK(env, napi_create_object(env, &obj));
    napi_create_int32(env, (int32_t)pol.provider, &v);
    napi_set_named_property(env, obj, "provider", v);
    napi_create_string_utf8(env, pol.origin.data ? pol.origin.data : "", pol.origin.len, &v);
    napi_set_named_property(env, obj, "origin", v);
    napi_create_string_utf8(env, pol.host.data ? pol.host.data : "", pol.host.len, &v);
    napi_set_named_property(env, obj, "host", v);
    napi_create_string_utf8(
        env, pol.browser_domain.data ? pol.browser_domain.data : "", pol.browser_domain.len, &v
    );
    napi_set_named_property(env, obj, "browserDomain", v);
    napi_create_string_utf8(
        env, pol.required_cookie.data ? pol.required_cookie.data : "", pol.required_cookie.len, &v
    );
    napi_set_named_property(env, obj, "requiredCookie", v);
    napi_get_boolean(env, pol.allow_chunks != 0, &v);
    napi_set_named_property(env, obj, "allowChunks", v);
    return obj;
}

static napi_value js_cookie_policy_validate(napi_env env, napi_callback_info info) {
    size_t argc = 2;
    napi_value argv[2];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    wp_provider_type_t prov = parse_provider_napi(env, argv[0]);
    bool pending = false;
    napi_is_exception_pending(env, &pending);
    if (pending) return NULL;

    napi_kv_pack_t pack;
    if (pack_kv_from_js_object(env, argv[1], &pack) != 0) return NULL;
    wp_kv_list_t list;
    list.items = pack.kvs;
    list.count = pack.count;

    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = wp_cookie_policy_validate(prov, list, &err);
    free_napi_kv_pack(&pack);
    wp_error_reset(&err);

    napi_value out;
    NAPI_CHECK(env, napi_get_boolean(env, rc == WP_OK, &out));
    return out;
}

static napi_value js_parse_retry_after_ms(napi_env env, napi_callback_info info) {
    size_t argc = 2;
    napi_value argv[2];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    wp_cstr_buf_t val;
    if (copy_utf8_arg(env, argv[0], &val) != 0) return NULL;
    int64_t now_sec = -1;
    if (argc >= 2) {
        napi_valuetype t = napi_undefined;
        napi_typeof(env, argv[1], &t);
        if (t == napi_number) napi_get_value_int64(env, argv[1], &now_sec);
    }
    int64_t delay_ms = -1;
    wp_status_t rc = wp_retry_after_parse(view_from_buf(&val), now_sec, &delay_ms);
    free(val.data);
    napi_value out;
    if (rc != WP_OK || delay_ms < 0) {
        NAPI_CHECK(env, napi_get_null(env, &out));
    } else {
        NAPI_CHECK(env, napi_create_int64(env, delay_ms, &out));
    }
    return out;
}

static napi_value js_lz4_compress(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    void *buf_ptr = NULL;
    size_t buf_len = 0;
    NAPI_CHECK(env, napi_get_buffer_info(env, argv[0], &buf_ptr, &buf_len));
    wp_bytes_view_t bv = {(const uint8_t *)buf_ptr, buf_len};
    wp_owned_bytes_t out_bytes;
    memset(&out_bytes, 0, sizeof(out_bytes));
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = wp_lz4_compress(bv, NULL, &out_bytes, &err);
    if (rc != WP_OK) {
        wp_owned_bytes_free(&out_bytes);
        return throw_wp_error(env, rc, &err);
    }
    wp_error_reset(&err);
    napi_value js_buf;
    NAPI_CHECK(env, napi_create_buffer_copy(env, out_bytes.len, out_bytes.data, NULL, &js_buf));
    wp_owned_bytes_free(&out_bytes);
    return js_buf;
}

static napi_value js_lz4_decompress(napi_env env, napi_callback_info info) {
    size_t argc = 2;
    napi_value argv[2];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    void *buf_ptr = NULL;
    size_t buf_len = 0;
    NAPI_CHECK(env, napi_get_buffer_info(env, argv[0], &buf_ptr, &buf_len));
    int64_t max_bytes = 0;
    NAPI_CHECK(env, napi_get_value_int64(env, argv[1], &max_bytes));
    if (max_bytes < 0) {
        napi_throw_range_error(env, NULL, "maxOutputBytes must be non-negative");
        return NULL;
    }
    wp_bytes_view_t bv = {(const uint8_t *)buf_ptr, buf_len};
    wp_owned_bytes_t out_bytes;
    memset(&out_bytes, 0, sizeof(out_bytes));
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = wp_lz4_decompress(bv, (size_t)max_bytes, NULL, &out_bytes, &err);
    if (rc != WP_OK) {
        wp_owned_bytes_free(&out_bytes);
        return throw_wp_error(env, rc, &err);
    }
    wp_error_reset(&err);
    napi_value js_buf;
    NAPI_CHECK(env, napi_create_buffer_copy(env, out_bytes.len, out_bytes.data, NULL, &js_buf));
    wp_owned_bytes_free(&out_bytes);
    return js_buf;
}

static napi_value js_sentinel_fnv1a_utf8(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    wp_cstr_buf_t b;
    if (copy_utf8_arg(env, argv[0], &b) != 0) return NULL;
    char hex[9];
    memset(hex, 0, sizeof(hex));
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = wp_sentinel_fnv1a_utf8(view_from_buf(&b), hex, &err);
    free(b.data);
    if (rc != WP_OK) return throw_wp_error(env, rc, &err);
    wp_error_reset(&err);
    napi_value out;
    NAPI_CHECK(env, napi_create_string_utf8(env, hex, 8, &out));
    return out;
}

/* ============================================================================
 * Pure-CPU C99 Helper Bindings (Audio inspect, Markdown, Details, Models, Query)
 * ============================================================================ */

static napi_value js_audio_validate(napi_env env, napi_callback_info info) {
    size_t argc = 6;
    napi_value argv[6];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    if (argc < 2) {
        napi_throw_type_error(env, NULL, "audioValidate requires provider and audioBytes");
        return NULL;
    }
    wp_provider_type_t prov = parse_provider_napi(env, argv[0]);
    bool pending = false;
    napi_is_exception_pending(env, &pending);
    if (pending) return NULL;
    uint8_t *bytes = NULL;
    size_t bytes_len = 0;
    if (copy_bytes_val(env, argv[1], &bytes, &bytes_len) != 0) {
        napi_throw_type_error(env, NULL, "audioBytes must be a Buffer or Uint8Array");
        return NULL;
    }
    wp_cstr_buf_t filename = {NULL, 0};
    if (argc >= 3) {
        napi_valuetype t = napi_undefined;
        napi_typeof(env, argv[2], &t);
        if (t == napi_string && copy_utf8_arg(env, argv[2], &filename) != 0) {
            free(bytes);
            return NULL;
        }
    }
    int32_t fmt = WP_AUDIO_UNKNOWN;
    uint32_t sample_rate = 0;
    uint32_t channels = 0;
    if (argc >= 4) {
        napi_valuetype t = napi_undefined;
        napi_typeof(env, argv[3], &t);
        if (t == napi_number) napi_get_value_int32(env, argv[3], &fmt);
    }
    if (argc >= 5) {
        napi_valuetype t = napi_undefined;
        napi_typeof(env, argv[4], &t);
        if (t == napi_number) napi_get_value_uint32(env, argv[4], &sample_rate);
    }
    if (argc >= 6) {
        napi_valuetype t = napi_undefined;
        napi_typeof(env, argv[5], &t);
        if (t == napi_number) napi_get_value_uint32(env, argv[5], &channels);
    }

    wp_owned_str_t out_json;
    memset(&out_json, 0, sizeof(out_json));
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = wp_audio_validate_for_provider(
        prov, bytes, bytes_len, view_from_buf(&filename), (wp_audio_format_t)fmt,
        sample_rate, (uint16_t)channels, &out_json, &err
    );
    free(bytes);
    free(filename.data);
    if (rc != WP_OK) {
        wp_owned_str_free(&out_json);
        return throw_wp_error(env, rc, &err);
    }
    wp_error_reset(&err);
    return owned_str_to_js(env, &out_json);
}

static napi_value js_audio_inspect(napi_env env, napi_callback_info info) {
    size_t argc = 5;
    napi_value argv[5];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    if (argc < 1) {
        napi_throw_type_error(env, NULL, "audioInspect requires audioBytes");
        return NULL;
    }
    uint8_t *bytes = NULL;
    size_t bytes_len = 0;
    if (copy_bytes_val(env, argv[0], &bytes, &bytes_len) != 0) {
        napi_throw_type_error(env, NULL, "audioBytes must be a Buffer or Uint8Array");
        return NULL;
    }
    wp_cstr_buf_t filename = {NULL, 0};
    if (argc >= 2) {
        napi_valuetype t = napi_undefined;
        napi_typeof(env, argv[1], &t);
        if (t == napi_string && copy_utf8_arg(env, argv[1], &filename) != 0) {
            free(bytes);
            return NULL;
        }
    }
    int32_t fmt = WP_AUDIO_UNKNOWN;
    uint32_t sample_rate = 0;
    uint32_t channels = 0;
    if (argc >= 3) {
        napi_valuetype t = napi_undefined;
        napi_typeof(env, argv[2], &t);
        if (t == napi_number) napi_get_value_int32(env, argv[2], &fmt);
    }
    if (argc >= 4) {
        napi_valuetype t = napi_undefined;
        napi_typeof(env, argv[3], &t);
        if (t == napi_number) napi_get_value_uint32(env, argv[3], &sample_rate);
    }
    if (argc >= 5) {
        napi_valuetype t = napi_undefined;
        napi_typeof(env, argv[4], &t);
        if (t == napi_number) napi_get_value_uint32(env, argv[4], &channels);
    }

    wp_owned_str_t out_json;
    memset(&out_json, 0, sizeof(out_json));
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = wp_audio_inspect(
        bytes,
        bytes_len,
        view_from_buf(&filename),
        (wp_audio_format_t)fmt,
        sample_rate,
        (uint16_t)channels,
        &out_json,
        &err
    );
    free(bytes);
    free(filename.data);
    if (rc != WP_OK) {
        wp_owned_str_free(&out_json);
        return throw_wp_error(env, rc, &err);
    }
    wp_error_reset(&err);
    return owned_str_to_js(env, &out_json);
}

static napi_value js_markdown_scan_links(napi_env env, napi_callback_info info) {
    size_t argc = 3;
    napi_value argv[3];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    if (argc < 1) {
        napi_throw_type_error(env, NULL, "markdownScanLinks requires markdown string");
        return NULL;
    }
    wp_cstr_buf_t md = {NULL, 0};
    if (copy_utf8_arg(env, argv[0], &md) != 0) return NULL;
    uint32_t max_links = 100u;
    uint32_t max_label_chars = 256u;
    if (argc >= 2) {
        napi_valuetype t = napi_undefined;
        napi_typeof(env, argv[1], &t);
        if (t == napi_number) napi_get_value_uint32(env, argv[1], &max_links);
    }
    if (argc >= 3) {
        napi_valuetype t = napi_undefined;
        napi_typeof(env, argv[2], &t);
        if (t == napi_number) napi_get_value_uint32(env, argv[2], &max_label_chars);
    }
    wp_owned_str_t out_json;
    memset(&out_json, 0, sizeof(out_json));
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = wp_markdown_scan_links(view_from_buf(&md), max_links, max_label_chars, &out_json, &err);
    free(md.data);
    if (rc != WP_OK) {
        wp_owned_str_free(&out_json);
        return throw_wp_error(env, rc, &err);
    }
    wp_error_reset(&err);
    return owned_str_to_js(env, &out_json);
}

static napi_value js_details_extract_sources(napi_env env, napi_callback_info info) {
    size_t argc = 3;
    napi_value argv[3];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    wp_cstr_buf_t ev = {NULL, 0}, text = {NULL, 0};
    if (argc >= 1 && copy_utf8_arg(env, argv[0], &ev) != 0) return NULL;
    if (argc >= 2) {
        napi_valuetype t = napi_undefined;
        napi_typeof(env, argv[1], &t);
        if (t == napi_string && copy_utf8_arg(env, argv[1], &text) != 0) {
            free(ev.data);
            return NULL;
        }
    }
    bool inc_md = true;
    if (argc >= 3) {
        napi_valuetype t = napi_undefined;
        napi_typeof(env, argv[2], &t);
        if (t == napi_boolean) napi_get_value_bool(env, argv[2], &inc_md);
    }
    wp_owned_str_t out_json;
    memset(&out_json, 0, sizeof(out_json));
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = wp_details_extract_sources(
        view_from_buf(&ev), view_from_buf(&text), inc_md ? 1u : 0u, &out_json, &err
    );
    free(ev.data);
    free(text.data);
    if (rc != WP_OK) {
        wp_owned_str_free(&out_json);
        return throw_wp_error(env, rc, &err);
    }
    wp_error_reset(&err);
    return owned_str_to_js(env, &out_json);
}

static napi_value js_details_extract_artifacts(napi_env env, napi_callback_info info) {
    size_t argc = 3;
    napi_value argv[3];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    wp_cstr_buf_t ev = {NULL, 0}, text = {NULL, 0};
    if (argc >= 1 && copy_utf8_arg(env, argv[0], &ev) != 0) return NULL;
    if (argc >= 2) {
        napi_valuetype t = napi_undefined;
        napi_typeof(env, argv[1], &t);
        if (t == napi_string && copy_utf8_arg(env, argv[1], &text) != 0) {
            free(ev.data);
            return NULL;
        }
    }
    bool inc_md = true;
    if (argc >= 3) {
        napi_valuetype t = napi_undefined;
        napi_typeof(env, argv[2], &t);
        if (t == napi_boolean) napi_get_value_bool(env, argv[2], &inc_md);
    }
    wp_owned_str_t out_json;
    memset(&out_json, 0, sizeof(out_json));
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = wp_details_extract_artifacts(
        view_from_buf(&ev), view_from_buf(&text), inc_md ? 1u : 0u, &out_json, &err
    );
    free(ev.data);
    free(text.data);
    if (rc != WP_OK) {
        wp_owned_str_free(&out_json);
        return throw_wp_error(env, rc, &err);
    }
    wp_error_reset(&err);
    return owned_str_to_js(env, &out_json);
}

static napi_value js_details_extract_file_references(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    wp_cstr_buf_t ev = {NULL, 0};
    if (argc >= 1 && copy_utf8_arg(env, argv[0], &ev) != 0) return NULL;
    wp_owned_str_t out_json;
    memset(&out_json, 0, sizeof(out_json));
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = wp_details_extract_file_references(view_from_buf(&ev), &out_json, &err);
    free(ev.data);
    if (rc != WP_OK) {
        wp_owned_str_free(&out_json);
        return throw_wp_error(env, rc, &err);
    }
    wp_error_reset(&err);
    return owned_str_to_js(env, &out_json);
}

static napi_value js_models_search(napi_env env, napi_callback_info info) {
    size_t argc = 4;
    napi_value argv[4];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    if (argc < 2) {
        napi_throw_type_error(env, NULL, "modelsSearch requires catalogJson and query");
        return NULL;
    }
    wp_cstr_buf_t cat = {NULL, 0}, q = {NULL, 0};
    if (copy_utf8_arg(env, argv[0], &cat) != 0) return NULL;
    if (copy_utf8_arg(env, argv[1], &q) != 0) {
        free(cat.data);
        return NULL;
    }
    int32_t mode = WP_MATCH_CONTAINS;
    bool req_single = false;
    if (argc >= 3) {
        napi_valuetype t = napi_undefined;
        napi_typeof(env, argv[2], &t);
        if (t == napi_number) napi_get_value_int32(env, argv[2], &mode);
    }
    if (argc >= 4) {
        napi_valuetype t = napi_undefined;
        napi_typeof(env, argv[3], &t);
        if (t == napi_boolean) napi_get_value_bool(env, argv[3], &req_single);
    }
    wp_owned_str_t out_json;
    memset(&out_json, 0, sizeof(out_json));
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = wp_models_search(
        view_from_buf(&cat),
        view_from_buf(&q),
        (wp_match_mode_t)mode,
        req_single ? 1u : 0u,
        &out_json,
        &err
    );
    free(cat.data);
    free(q.data);
    if (rc != WP_OK) {
        wp_owned_str_free(&out_json);
        return throw_wp_error(env, rc, &err);
    }
    wp_error_reset(&err);
    return owned_str_to_js(env, &out_json);
}

static napi_value js_models_resolve_selection(napi_env env, napi_callback_info info) {
    size_t argc = 4;
    napi_value argv[4];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    wp_cstr_buf_t cat = {NULL, 0}, mod = {NULL, 0}, eff = {NULL, 0}, fallback = {NULL, 0};
    if (argc >= 1) {
        napi_valuetype t = napi_undefined;
        napi_typeof(env, argv[0], &t);
        if (t == napi_string && copy_utf8_arg(env, argv[0], &cat) != 0) return NULL;
    }
    if (argc >= 2) {
        napi_valuetype t = napi_undefined;
        napi_typeof(env, argv[1], &t);
        if (t == napi_string && copy_utf8_arg(env, argv[1], &mod) != 0) {
            free(cat.data);
            return NULL;
        }
    }
    if (argc >= 3) {
        napi_valuetype t = napi_undefined;
        napi_typeof(env, argv[2], &t);
        if (t == napi_string && copy_utf8_arg(env, argv[2], &eff) != 0) {
            free(cat.data);
            free(mod.data);
            return NULL;
        }
    }
    if (argc >= 4) {
        napi_valuetype t = napi_undefined;
        napi_typeof(env, argv[3], &t);
        if (t == napi_string && copy_utf8_arg(env, argv[3], &fallback) != 0) {
            free(cat.data);
            free(mod.data);
            free(eff.data);
            return NULL;
        }
    }
    wp_owned_str_t out_json;
    memset(&out_json, 0, sizeof(out_json));
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = wp_models_resolve_selection(
        view_from_buf(&cat),
        view_from_buf(&mod),
        view_from_buf(&eff),
        view_from_buf(&fallback),
        &out_json,
        &err
    );
    free(cat.data);
    free(mod.data);
    free(eff.data);
    free(fallback.data);
    if (rc != WP_OK) {
        wp_owned_str_free(&out_json);
        return throw_wp_error(env, rc, &err);
    }
    wp_error_reset(&err);
    return owned_str_to_js(env, &out_json);
}

static napi_value js_query_items_json(napi_env env, napi_callback_info info) {
    size_t argc = 5;
    napi_value argv[5];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    if (argc < 2) {
        napi_throw_type_error(env, NULL, "queryItemsJson requires itemsJson and query");
        return NULL;
    }
    wp_cstr_buf_t items = {NULL, 0}, q = {NULL, 0};
    if (copy_utf8_arg(env, argv[0], &items) != 0) return NULL;
    if (copy_utf8_arg(env, argv[1], &q) != 0) {
        free(items.data);
        return NULL;
    }
    int32_t mode = WP_MATCH_CONTAINS;
    bool req_single = false;
    uint32_t limit = 0;
    if (argc >= 3) {
        napi_valuetype t = napi_undefined;
        napi_typeof(env, argv[2], &t);
        if (t == napi_number) napi_get_value_int32(env, argv[2], &mode);
    }
    if (argc >= 4) {
        napi_valuetype t = napi_undefined;
        napi_typeof(env, argv[3], &t);
        if (t == napi_boolean) napi_get_value_bool(env, argv[3], &req_single);
    }
    if (argc >= 5) {
        napi_valuetype t = napi_undefined;
        napi_typeof(env, argv[4], &t);
        if (t == napi_number) napi_get_value_uint32(env, argv[4], &limit);
    }
    wp_owned_str_t out_json;
    memset(&out_json, 0, sizeof(out_json));
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = wp_query_items_json(
        view_from_buf(&items),
        view_from_buf(&q),
        (wp_match_mode_t)mode,
        req_single ? 1u : 0u,
        limit,
        &out_json,
        &err
    );
    free(items.data);
    free(q.data);
    if (rc != WP_OK) {
        wp_owned_str_free(&out_json);
        return throw_wp_error(env, rc, &err);
    }
    wp_error_reset(&err);
    return owned_str_to_js(env, &out_json);
}

/* ============================================================================
 * Native Handles: Runtime, Store, CancelToken, Account, SSE, JSPB, Client
 * ============================================================================ */

typedef struct {
    wp_runtime_t *handle;
} wp_js_runtime_t;

typedef struct {
    wp_store_t *handle;
    napi_ref runtime_ref;
} wp_js_store_t;

typedef struct {
    wp_cancel_token_t *handle;
    send_stream_req_t *stream_req; /* non-owning; cleared before stream_req is freed */
} wp_js_cancel_t;

typedef struct {
    wp_account_t *handle;
    napi_ref runtime_ref;
} wp_js_account_t;

typedef struct {
    wp_sse_decoder_t *handle;
} wp_js_sse_t;

typedef struct {
    wp_jspb_decoder_t *handle;
} wp_js_jspb_t;

typedef struct {
    wp_client_t *handle;
    wp_uv_reactor_t *uvr;
    napi_ref runtime_ref;
    napi_ref account_ref;
} wp_js_client_t;

static void finalize_runtime(napi_env env, void *data, void *hint) {
    (void)env;
    (void)hint;
    wp_js_runtime_t *w = (wp_js_runtime_t *)data;
    if (w) {
        if (w->handle) wp_runtime_destroy(w->handle);
        free(w);
    }
}

static napi_value js_runtime_create(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1], obj;
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    uint32_t workers = 0;
    if (argc >= 1) {
        napi_valuetype t = napi_undefined;
        napi_typeof(env, argv[0], &t);
        if (t == napi_number) napi_get_value_uint32(env, argv[0], &workers);
    }

    wp_runtime_options_t opts;
    wp_runtime_options_init(&opts);
    opts.worker_threads = workers;
    wp_error_t err;
    wp_error_init(&err);
    wp_runtime_t *rt = NULL;
    wp_status_t rc = wp_runtime_create(&opts, &rt, &err);
    if (rc != WP_OK) return throw_wp_error(env, rc, &err);
    wp_error_reset(&err);

    wp_js_runtime_t *w = (wp_js_runtime_t *)calloc(1, sizeof(wp_js_runtime_t));
    if (!w) {
        wp_runtime_destroy(rt);
        napi_throw_error(env, NULL, "Out of memory");
        return NULL;
    }
    w->handle = rt;
    NAPI_CHECK(env, napi_create_external(env, w, finalize_runtime, NULL, &obj));
    return obj;
}

/* --- Store (C99 wp_store_*) --- */

static void finalize_store(napi_env env, void *data, void *hint) {
    (void)hint;
    wp_js_store_t *w = (wp_js_store_t *)data;
    if (w) {
        if (w->handle) wp_store_destroy(w->handle);
        if (w->runtime_ref) napi_delete_reference(env, w->runtime_ref);
        free(w);
    }
}

static napi_value js_store_create_memory(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    wp_runtime_t *rt = NULL;
    napi_ref rt_ref = NULL;
    if (argc >= 1) {
        napi_valuetype t = napi_undefined;
        napi_typeof(env, argv[0], &t);
        if (t == napi_external) {
            wp_js_runtime_t *rw = NULL;
            NAPI_CHECK(env, napi_get_value_external(env, argv[0], (void **)&rw));
            rt = rw ? rw->handle : NULL;
            napi_create_reference(env, argv[0], 1, &rt_ref);
        }
    }
    wp_store_t *st = NULL;
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = wp_store_create_memory(rt, &st, &err);
    if (rc != WP_OK) {
        if (rt_ref) napi_delete_reference(env, rt_ref);
        return throw_wp_error(env, rc, &err);
    }
    wp_error_reset(&err);
    wp_js_store_t *w = (wp_js_store_t *)calloc(1, sizeof(wp_js_store_t));
    if (!w) {
        wp_store_destroy(st);
        if (rt_ref) napi_delete_reference(env, rt_ref);
        napi_throw_error(env, NULL, "Out of memory");
        return NULL;
    }
    w->handle = st;
    w->runtime_ref = rt_ref;
    napi_value out;
    NAPI_CHECK(env, napi_create_external(env, w, finalize_store, NULL, &out));
    return out;
}

static napi_value js_store_create_file(napi_env env, napi_callback_info info) {
    size_t argc = 2;
    napi_value argv[2];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    if (argc < 2) {
        napi_throw_type_error(env, NULL, "storeCreateFile requires runtime and filePath");
        return NULL;
    }
    wp_runtime_t *rt = NULL;
    napi_ref rt_ref = NULL;
    napi_valuetype t0 = napi_undefined;
    napi_typeof(env, argv[0], &t0);
    if (t0 == napi_external) {
        wp_js_runtime_t *rw = NULL;
        NAPI_CHECK(env, napi_get_value_external(env, argv[0], (void **)&rw));
        rt = rw ? rw->handle : NULL;
        napi_create_reference(env, argv[0], 1, &rt_ref);
    }
    wp_cstr_buf_t path = {NULL, 0};
    if (copy_utf8_arg(env, argv[1], &path) != 0) {
        if (rt_ref) napi_delete_reference(env, rt_ref);
        return NULL;
    }
    wp_store_t *st = NULL;
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = wp_store_create_file(rt, view_from_buf(&path), &st, &err);
    free(path.data);
    if (rc != WP_OK) {
        if (rt_ref) napi_delete_reference(env, rt_ref);
        return throw_wp_error(env, rc, &err);
    }
    wp_error_reset(&err);
    wp_js_store_t *w = (wp_js_store_t *)calloc(1, sizeof(wp_js_store_t));
    if (!w) {
        wp_store_destroy(st);
        if (rt_ref) napi_delete_reference(env, rt_ref);
        napi_throw_error(env, NULL, "Out of memory");
        return NULL;
    }
    w->handle = st;
    w->runtime_ref = rt_ref;
    napi_value out;
    NAPI_CHECK(env, napi_create_external(env, w, finalize_store, NULL, &out));
    return out;
}

static napi_value js_store_save(napi_env env, napi_callback_info info) {
    size_t argc = 3;
    napi_value argv[3];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    wp_js_store_t *w = NULL;
    NAPI_CHECK(env, napi_get_value_external(env, argv[0], (void **)&w));
    wp_cstr_buf_t key = {NULL, 0}, payload = {NULL, 0};
    if (copy_utf8_arg(env, argv[1], &key) != 0) return NULL;
    if (copy_utf8_arg(env, argv[2], &payload) != 0) {
        free(key.data);
        return NULL;
    }
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = wp_store_save(w->handle, view_from_buf(&key), view_from_buf(&payload), &err);
    free(key.data);
    free(payload.data);
    if (rc != WP_OK) return throw_wp_error(env, rc, &err);
    wp_error_reset(&err);
    napi_value undef;
    napi_get_undefined(env, &undef);
    return undef;
}

static napi_value js_store_load(napi_env env, napi_callback_info info) {
    size_t argc = 2;
    napi_value argv[2];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    wp_js_store_t *w = NULL;
    NAPI_CHECK(env, napi_get_value_external(env, argv[0], (void **)&w));
    wp_cstr_buf_t key = {NULL, 0};
    if (copy_utf8_arg(env, argv[1], &key) != 0) return NULL;
    wp_owned_str_t out_json;
    memset(&out_json, 0, sizeof(out_json));
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = wp_store_load(w->handle, view_from_buf(&key), &out_json, &err);
    free(key.data);
    if (rc == WP_ERR_REMOTE_NOT_FOUND) {
        wp_owned_str_free(&out_json);
        wp_error_reset(&err);
        napi_value null_val;
        napi_get_null(env, &null_val);
        return null_val;
    }
    if (rc != WP_OK) {
        wp_owned_str_free(&out_json);
        return throw_wp_error(env, rc, &err);
    }
    wp_error_reset(&err);
    return owned_str_to_js(env, &out_json);
}

static napi_value js_store_delete(napi_env env, napi_callback_info info) {
    size_t argc = 2;
    napi_value argv[2];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    wp_js_store_t *w = NULL;
    NAPI_CHECK(env, napi_get_value_external(env, argv[0], (void **)&w));
    wp_cstr_buf_t key = {NULL, 0};
    if (copy_utf8_arg(env, argv[1], &key) != 0) return NULL;
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = wp_store_delete(w->handle, view_from_buf(&key), &err);
    free(key.data);
    if (rc != WP_OK) return throw_wp_error(env, rc, &err);
    wp_error_reset(&err);
    napi_value undef;
    napi_get_undefined(env, &undef);
    return undef;
}

static napi_value js_store_list_keys(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    wp_js_store_t *w = NULL;
    NAPI_CHECK(env, napi_get_value_external(env, argv[0], (void **)&w));
    wp_owned_str_t out_json;
    memset(&out_json, 0, sizeof(out_json));
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = wp_store_list_keys(w->handle, &out_json, &err);
    if (rc != WP_OK) {
        wp_owned_str_free(&out_json);
        return throw_wp_error(env, rc, &err);
    }
    wp_error_reset(&err);
    return owned_str_to_js(env, &out_json);
}

/* --- CancelToken --- */

static void finalize_cancel(napi_env env, void *data, void *hint) {
    (void)env;
    (void)hint;
    wp_js_cancel_t *w = (wp_js_cancel_t *)data;
    if (w) {
        if (w->handle) wp_cancel_token_destroy(w->handle);
        free(w);
    }
}

static napi_value wrap_cancel_handle(napi_env env, wp_cancel_token_t *h) {
    wp_js_cancel_t *w = (wp_js_cancel_t *)calloc(1, sizeof(wp_js_cancel_t));
    if (!w) {
        wp_cancel_token_destroy(h);
        napi_throw_error(env, NULL, "Out of memory");
        return NULL;
    }
    w->handle = h;
    napi_value obj;
    NAPI_CHECK(env, napi_create_external(env, w, finalize_cancel, NULL, &obj));
    return obj;
}

static napi_value js_cancel_create(napi_env env, napi_callback_info info) {
    (void)info;
    wp_cancel_token_t *tok = NULL;
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = wp_cancel_token_create(NULL, &tok, &err);
    if (rc != WP_OK) return throw_wp_error(env, rc, &err);
    wp_error_reset(&err);
    return wrap_cancel_handle(env, tok);
}

static napi_value js_cancel_child(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    wp_js_cancel_t *w = NULL;
    NAPI_CHECK(env, napi_get_value_external(env, argv[0], (void **)&w));
    wp_cancel_token_t *child = NULL;
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = wp_cancel_token_create_child(w->handle, NULL, &child, &err);
    if (rc != WP_OK) return throw_wp_error(env, rc, &err);
    wp_error_reset(&err);
    return wrap_cancel_handle(env, child);
}

static napi_value js_cancel_cancel(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    wp_js_cancel_t *w = NULL;
    NAPI_CHECK(env, napi_get_value_external(env, argv[0], (void **)&w));
    wp_cancel_token_cancel(w->handle);
    napi_value undef;
    napi_get_undefined(env, &undef);
    return undef;
}

static napi_value js_cancel_is_cancelled(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    wp_js_cancel_t *w = NULL;
    NAPI_CHECK(env, napi_get_value_external(env, argv[0], (void **)&w));
    napi_value out;
    NAPI_CHECK(env, napi_get_boolean(env, wp_cancel_token_is_cancelled(w->handle) != 0, &out));
    return out;
}

/* --- Account --- */

static void finalize_account(napi_env env, void *data, void *hint) {
    (void)hint;
    wp_js_account_t *w = (wp_js_account_t *)data;
    if (w) {
        if (w->handle) wp_account_destroy(w->handle);
        if (w->runtime_ref) napi_delete_reference(env, w->runtime_ref);
        free(w);
    }
}

static napi_value js_account_create(napi_env env, napi_callback_info info) {
    size_t argc = 6;
    napi_value argv[6];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    wp_js_runtime_t *rt = NULL;
    NAPI_CHECK(env, napi_get_value_external(env, argv[0], (void **)&rt));
    wp_provider_type_t prov = parse_provider_napi(env, argv[1]);
    bool pending = false;
    napi_is_exception_pending(env, &pending);
    if (pending) return NULL;

    napi_kv_pack_t pack;
    if (pack_kv_from_js_object(env, argv[2], &pack) != 0) return NULL;

    wp_cstr_buf_t id_b = {NULL, 0};
    wp_cstr_buf_t name_b = {NULL, 0};
    if (argc >= 4) {
        napi_valuetype t;
        napi_typeof(env, argv[3], &t);
        if (t == napi_string && copy_utf8_arg(env, argv[3], &id_b) != 0) {
            free_napi_kv_pack(&pack);
            return NULL;
        }
    }
    if (argc >= 5) {
        napi_valuetype t;
        napi_typeof(env, argv[4], &t);
        if (t == napi_string && copy_utf8_arg(env, argv[4], &name_b) != 0) {
            free(id_b.data);
            free_napi_kv_pack(&pack);
            return NULL;
        }
    }
    bool is_active = true;
    if (argc >= 6) {
        napi_valuetype t;
        napi_typeof(env, argv[5], &t);
        if (t == napi_boolean) napi_get_value_bool(env, argv[5], &is_active);
    }

    wp_account_options_t opts;
    wp_account_options_init(&opts);
    opts.provider = prov;
    opts.id = view_from_buf(&id_b);
    opts.name = view_from_buf(&name_b);
    opts.cookies.items = pack.kvs;
    opts.cookies.count = pack.count;
    opts.is_active = is_active ? 1u : 0u;

    wp_account_t *acc = NULL;
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = wp_account_create(rt->handle, &opts, &acc, &err);
    free(id_b.data);
    free(name_b.data);
    free_napi_kv_pack(&pack);
    if (rc != WP_OK) return throw_wp_error(env, rc, &err);
    wp_error_reset(&err);

    wp_js_account_t *w = (wp_js_account_t *)calloc(1, sizeof(wp_js_account_t));
    if (!w) {
        wp_account_destroy(acc);
        napi_throw_error(env, NULL, "Out of memory");
        return NULL;
    }
    w->handle = acc;
    napi_create_reference(env, argv[0], 1, &w->runtime_ref);
    napi_value out;
    NAPI_CHECK(env, napi_create_external(env, w, finalize_account, NULL, &out));
    return out;
}

static napi_value js_account_info(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    wp_js_account_t *w = NULL;
    NAPI_CHECK(env, napi_get_value_external(env, argv[0], (void **)&w));

    wp_str_view_t idv = wp_account_id(w->handle);
    const char *pname = wp_provider_type_name(wp_account_provider(w->handle));
    napi_value obj, v;
    NAPI_CHECK(env, napi_create_object(env, &obj));
    napi_create_string_utf8(env, idv.data ? idv.data : "", idv.len, &v);
    napi_set_named_property(env, obj, "id", v);
    napi_create_string_utf8(env, pname, NAPI_AUTO_LENGTH, &v);
    napi_set_named_property(env, obj, "provider", v);
    return obj;
}

static napi_value js_account_fingerprint(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value arg, result;
    wp_js_account_t *w = NULL;
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, &arg, NULL, NULL));
    NAPI_CHECK(env, napi_get_value_external(env, arg, (void **)&w));
    wp_owned_str_t fp;
    memset(&fp, 0, sizeof(fp));
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = wp_account_session_fingerprint(w->handle, &fp, &err);
    if (rc != WP_OK) {
        wp_owned_str_free(&fp);
        return throw_wp_error(env, rc, &err);
    }
    wp_error_reset(&err);

    napi_status status = napi_create_string_utf8(env, fp.data, fp.len, &result);
    wp_owned_str_free(&fp);
    NAPI_CHECK(env, status);
    return result;
}

/* --- SseDecoder & JspbDecoder --- */

static void finalize_sse(napi_env env, void *data, void *hint) {
    (void)env;
    (void)hint;
    wp_js_sse_t *w = (wp_js_sse_t *)data;
    if (w) {
        if (w->handle) wp_sse_decoder_destroy(w->handle);
        free(w);
    }
}

typedef struct {
    napi_env env;
    napi_value arr;
    uint32_t idx;
    int err;
} js_frame_collect_t;

static int on_js_sse_frame(const wp_sse_frame_t *frame, void *userdata) {
    js_frame_collect_t *c = (js_frame_collect_t *)userdata;
    napi_value item, v;
    if (napi_create_object(c->env, &item) != napi_ok) {
        c->err = 1;
        return 1;
    }
    napi_create_string_utf8(c->env, frame->data.data ? frame->data.data : "", frame->data.len, &v);
    napi_set_named_property(c->env, item, "data", v);
    napi_create_string_utf8(c->env, frame->event.data ? frame->event.data : "", frame->event.len, &v);
    napi_set_named_property(c->env, item, "event", v);
    if (frame->has_id) {
        napi_create_string_utf8(c->env, frame->id.data ? frame->id.data : "", frame->id.len, &v);
    } else {
        napi_get_null(c->env, &v);
    }
    napi_set_named_property(c->env, item, "id", v);
    if (frame->has_retry) {
        napi_create_int64(c->env, frame->retry_ms, &v);
    } else {
        napi_get_null(c->env, &v);
    }
    napi_set_named_property(c->env, item, "retryMs", v);
    napi_set_element(c->env, c->arr, c->idx++, item);
    return 0;
}

static napi_value js_sse_create(napi_env env, napi_callback_info info) {
    size_t argc = 3;
    napi_value argv[3];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    wp_sse_config_t cfg;
    wp_sse_config_init(&cfg);
    if (argc >= 1) {
        napi_valuetype t;
        napi_typeof(env, argv[0], &t);
        if (t == napi_number) {
            int64_t v = 0;
            napi_get_value_int64(env, argv[0], &v);
            if (v > 0) cfg.max_event_bytes = (size_t)v;
        }
    }
    if (argc >= 2) {
        napi_valuetype t;
        napi_typeof(env, argv[1], &t);
        if (t == napi_number) {
            int64_t v = 0;
            napi_get_value_int64(env, argv[1], &v);
            if (v > 0) cfg.max_data_lines = (size_t)v;
        }
    }
    if (argc >= 3) {
        napi_valuetype t;
        napi_typeof(env, argv[2], &t);
        if (t == napi_boolean) {
            bool b = false;
            napi_get_value_bool(env, argv[2], &b);
            cfg.strict_utf8 = b ? 1u : 0u;
        }
    }

    wp_sse_decoder_t *dec = NULL;
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = wp_sse_decoder_create(&cfg, NULL, &dec, &err);
    if (rc != WP_OK) return throw_wp_error(env, rc, &err);
    wp_error_reset(&err);

    wp_js_sse_t *w = (wp_js_sse_t *)calloc(1, sizeof(wp_js_sse_t));
    if (!w) {
        wp_sse_decoder_destroy(dec);
        napi_throw_error(env, NULL, "Out of memory");
        return NULL;
    }
    w->handle = dec;
    napi_value out;
    NAPI_CHECK(env, napi_create_external(env, w, finalize_sse, NULL, &out));
    return out;
}

static napi_value js_sse_feed(napi_env env, napi_callback_info info) {
    size_t argc = 3;
    napi_value argv[3];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    wp_js_sse_t *w = NULL;
    NAPI_CHECK(env, napi_get_value_external(env, argv[0], (void **)&w));
    void *buf_ptr = NULL;
    size_t buf_len = 0;
    NAPI_CHECK(env, napi_get_buffer_info(env, argv[1], &buf_ptr, &buf_len));
    bool final_flag = false;
    if (argc >= 3) napi_get_value_bool(env, argv[2], &final_flag);

    napi_value arr;
    NAPI_CHECK(env, napi_create_array(env, &arr));
    js_frame_collect_t c = {env, arr, 0u, 0};
    wp_bytes_view_t bv = {(const uint8_t *)buf_ptr, buf_len};
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = wp_sse_decoder_feed(w->handle, bv, final_flag ? 1u : 0u, on_js_sse_frame, &c, &err);
    if (rc != WP_OK) return throw_wp_error(env, rc, &err);
    wp_error_reset(&err);
    return arr;
}

static void finalize_jspb(napi_env env, void *data, void *hint) {
    (void)env;
    (void)hint;
    wp_js_jspb_t *w = (wp_js_jspb_t *)data;
    if (w) {
        if (w->handle) wp_jspb_decoder_destroy(w->handle);
        free(w);
    }
}

static int on_js_jspb_frame(wp_str_view_t json_payload, void *userdata) {
    js_frame_collect_t *c = (js_frame_collect_t *)userdata;
    napi_value v;
    if (napi_create_string_utf8(c->env, json_payload.data ? json_payload.data : "", json_payload.len, &v) !=
        napi_ok) {
        c->err = 1;
        return 1;
    }
    napi_set_element(c->env, c->arr, c->idx++, v);
    return 0;
}

static napi_value js_jspb_create(napi_env env, napi_callback_info info) {
    size_t argc = 3;
    napi_value argv[3];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    wp_jspb_config_t cfg;
    wp_jspb_config_init(&cfg);
    wp_cstr_buf_t pref = {NULL, 0};
    if (argc >= 1) {
        napi_valuetype t;
        napi_typeof(env, argv[0], &t);
        if (t == napi_string && copy_utf8_arg(env, argv[0], &pref) != 0) return NULL;
        cfg.prefix = view_from_buf(&pref);
    }
    if (argc >= 2) {
        napi_valuetype t;
        napi_typeof(env, argv[1], &t);
        if (t == napi_number) {
            int64_t v = 0;
            napi_get_value_int64(env, argv[1], &v);
            if (v > 0) cfg.max_frame_units = (size_t)v;
        }
    }
    if (argc >= 3) {
        napi_valuetype t;
        napi_typeof(env, argv[2], &t);
        if (t == napi_boolean) {
            bool b = false;
            napi_get_value_bool(env, argv[2], &b);
            cfg.length_includes_separator = b ? 1u : 0u;
        }
    }

    wp_jspb_decoder_t *dec = NULL;
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = wp_jspb_decoder_create(&cfg, NULL, &dec, &err);
    free(pref.data);
    if (rc != WP_OK) return throw_wp_error(env, rc, &err);
    wp_error_reset(&err);

    wp_js_jspb_t *w = (wp_js_jspb_t *)calloc(1, sizeof(wp_js_jspb_t));
    if (!w) {
        wp_jspb_decoder_destroy(dec);
        napi_throw_error(env, NULL, "Out of memory");
        return NULL;
    }
    w->handle = dec;
    napi_value out;
    NAPI_CHECK(env, napi_create_external(env, w, finalize_jspb, NULL, &out));
    return out;
}

static napi_value js_jspb_feed(napi_env env, napi_callback_info info) {
    size_t argc = 3;
    napi_value argv[3];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    wp_js_jspb_t *w = NULL;
    NAPI_CHECK(env, napi_get_value_external(env, argv[0], (void **)&w));
    void *buf_ptr = NULL;
    size_t buf_len = 0;
    NAPI_CHECK(env, napi_get_buffer_info(env, argv[1], &buf_ptr, &buf_len));
    bool final_flag = false;
    if (argc >= 3) napi_get_value_bool(env, argv[2], &final_flag);

    napi_value arr;
    NAPI_CHECK(env, napi_create_array(env, &arr));
    js_frame_collect_t c = {env, arr, 0u, 0};
    wp_bytes_view_t bv = {(const uint8_t *)buf_ptr, buf_len};
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = wp_jspb_decoder_feed(w->handle, bv, final_flag ? 1u : 0u, on_js_jspb_frame, &c, &err);
    if (rc != WP_OK) return throw_wp_error(env, rc, &err);
    wp_error_reset(&err);
    return arr;
}

/* --- Client (auto-attaches per-napi_env libuv A2 reactor) --- */

static void finalize_client(napi_env env, void *data, void *hint) {
    (void)hint;
    wp_js_client_t *w = (wp_js_client_t *)data;
    if (w) {
        if (w->handle) wp_client_destroy(w->handle);
        if (w->account_ref) napi_delete_reference(env, w->account_ref);
        if (w->runtime_ref) napi_delete_reference(env, w->runtime_ref);
        free(w);
    }
}

static napi_value js_client_create(napi_env env, napi_callback_info info) {
    size_t argc = 8;
    napi_value argv[8];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    wp_js_runtime_t *rt = NULL;
    wp_js_account_t *acc = NULL;
    NAPI_CHECK(env, napi_get_value_external(env, argv[0], (void **)&rt));
    NAPI_CHECK(env, napi_get_value_external(env, argv[1], (void **)&acc));

    wp_cstr_buf_t origin = {NULL, 0};
    wp_cstr_buf_t proxy = {NULL, 0};
    bool allow_private = false;
    bool verify_tls = true;
    uint32_t conn_ms = 0;
    uint32_t read_ms = 0;

    if (argc >= 3) {
        napi_valuetype t;
        napi_typeof(env, argv[2], &t);
        if (t == napi_string && copy_utf8_arg(env, argv[2], &origin) != 0) return NULL;
    }
    if (argc >= 4) {
        napi_valuetype t;
        napi_typeof(env, argv[3], &t);
        if (t == napi_boolean) napi_get_value_bool(env, argv[3], &allow_private);
    }
    if (argc >= 5) {
        napi_valuetype t;
        napi_typeof(env, argv[4], &t);
        if (t == napi_boolean) napi_get_value_bool(env, argv[4], &verify_tls);
    }
    if (argc >= 6) {
        napi_valuetype t;
        napi_typeof(env, argv[5], &t);
        if (t == napi_number) napi_get_value_uint32(env, argv[5], &conn_ms);
    }
    if (argc >= 7) {
        napi_valuetype t;
        napi_typeof(env, argv[6], &t);
        if (t == napi_number) napi_get_value_uint32(env, argv[6], &read_ms);
    }
    if (argc >= 8 && copy_utf8_arg(env, argv[7], &proxy) != 0) {
        free(origin.data);
        napi_throw_type_error(env, NULL, "proxyUrl must be a string");
        return NULL;
    }

    wp_uv_reactor_t *uvr = get_or_create_uv_reactor(env);
    if (!uvr) {
        free(origin.data);
        free(proxy.data);
        return NULL;
    }

    wp_client_options_t opts;
    wp_client_options_init(&opts);
    opts.origin_override = view_from_buf(&origin);
    opts.transport.allow_private_ips = allow_private ? 1u : 0u;
    opts.transport.verify_tls = verify_tls ? 1u : 0u;
    opts.transport.proxy_url = view_from_buf(&proxy);
    if (conn_ms > 0) opts.transport.connect_timeout_ms = conn_ms;
    if (read_ms > 0) opts.transport.read_timeout_ms = read_ms;

    wp_client_t *cli = NULL;
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = wp_client_create(rt->handle, acc->handle, &opts, &cli, &err);
    free(origin.data);
    free(proxy.data);
    if (rc != WP_OK) return throw_wp_error(env, rc, &err);
    wp_error_reset(&err);

    wp_error_init(&err);
    rc = wp_client_attach_reactor(cli, uvr->reactor, &err);
    if (rc != WP_OK) {
        wp_client_destroy(cli);
        return throw_wp_error(env, rc, &err);
    }
    wp_error_reset(&err);

    wp_js_client_t *w = (wp_js_client_t *)calloc(1, sizeof(wp_js_client_t));
    if (!w) {
        wp_client_destroy(cli);
        napi_throw_error(env, NULL, "Out of memory");
        return NULL;
    }
    w->handle = cli;
    w->uvr = uvr;
    napi_create_reference(env, argv[0], 1, &w->runtime_ref);
    napi_create_reference(env, argv[1], 1, &w->account_ref);
    napi_value out;
    NAPI_CHECK(env, napi_create_external(env, w, finalize_client, NULL, &out));
    return out;
}

static napi_value js_client_sync_info(napi_env env, napi_callback_info info) {
    size_t argc = 2;
    napi_value argv[2];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    wp_js_client_t *w = NULL;
    NAPI_CHECK(env, napi_get_value_external(env, argv[0], (void **)&w));

    napi_value obj, v;
    NAPI_CHECK(env, napi_create_object(env, &obj));
    napi_create_int32(env, (int32_t)wp_client_lifecycle_state(w->handle), &v);
    napi_set_named_property(env, obj, "lifecycleState", v);
    napi_create_string_utf8(
        env, wp_provider_type_name(wp_client_provider(w->handle)), NAPI_AUTO_LENGTH, &v
    );
    napi_set_named_property(env, obj, "provider", v);
    if (argc >= 2) {
        int32_t cap = 0;
        napi_get_value_int32(env, argv[1], &cap);
        napi_get_boolean(env, wp_client_has_capability(w->handle, (wp_capability_t)cap) != 0, &v);
        napi_set_named_property(env, obj, "hasCapability", v);
    }
    return obj;
}

/* ============================================================================
 * Direct A2 Async Client Calls (zero threadpool threads!)
 * ============================================================================ */

typedef enum {
    ASYNC_OPEN = 1,
    ASYNC_CLOSE,
    ASYNC_MODELS_LIST,
    ASYNC_CHATS_LIST_PAGE,
    ASYNC_CHATS_GET,
    ASYNC_CHATS_RENAME,
    ASYNC_CHATS_DELETE,
    ASYNC_CHATS_BRANCH,
    ASYNC_PROJECTS_LIST_PAGE,
    ASYNC_AUDIO_LIMITS,
    ASYNC_RESEARCH_CANCEL,
    ASYNC_CHATS_MOVE_TO_PROJECT,
    ASYNC_CHATS_DOWNLOAD_RESOURCE,
    ASYNC_PROJECTS_GET,
    ASYNC_PROJECTS_CREATE,
    ASYNC_PROJECTS_UPDATE,
    ASYNC_PROJECTS_DELETE,
    ASYNC_PROJECTS_ATT_LIST,
    ASYNC_PROJECTS_ATT_UPLOAD,
    ASYNC_PROJECTS_ATT_DELETE,
    ASYNC_ACCOUNT_VERIFY,
    ASYNC_CHATS_PREPARE,
    ASYNC_PROJECTS_LIST_CHATS,
    ASYNC_PROJECTS_OPTIONS,
    ASYNC_RESEARCH_START,
    ASYNC_RESEARCH_APPROVE,
    ASYNC_RESEARCH_POLL
} client_async_op_t;

typedef struct {
    napi_env env;
    wp_uv_reactor_t *uvr;
    napi_deferred deferred;
    napi_ref client_ref;
    napi_ref cancel_ref;
    wp_cstr_buf_t s1;
    wp_cstr_buf_t s2;
    wp_cstr_buf_t s3;
    uint8_t *in_bytes;
    size_t in_bytes_len;
    bool op_counted;
} client_async_req_t;

static void free_client_async_req(client_async_req_t *r) {
    if (!r) return;
    if (r->op_counted) {
        uv_reactor_op_end(r->uvr);
        r->op_counted = false;
    }
    free(r->s1.data);
    free(r->s2.data);
    free(r->s3.data);
    free(r->in_bytes);
    if (r->uvr && !r->uvr->closing) {
        if (r->cancel_ref) napi_delete_reference(r->env, r->cancel_ref);
        if (r->client_ref) napi_delete_reference(r->env, r->client_ref);
    }
    free(r);
}

static void on_client_async_status(wp_status_t status, const wp_error_t *err, void *userdata) {
    client_async_req_t *r = (client_async_req_t *)userdata;
    if (r->uvr && !r->uvr->closing) {
        napi_handle_scope scope = NULL;
        if (napi_open_handle_scope(r->env, &scope) == napi_ok) {
            if (status != WP_OK) {
                napi_reject_deferred(r->env, r->deferred, make_wp_error_obj_const(r->env, status, err));
            } else {
                napi_value undef;
                napi_get_undefined(r->env, &undef);
                napi_resolve_deferred(r->env, r->deferred, undef);
            }
            napi_close_handle_scope(r->env, scope);
        }
    }
    free_client_async_req(r);
}

static void on_client_async_str(
    wp_status_t status,
    wp_str_view_t result,
    const wp_error_t *err,
    void *userdata
) {
    client_async_req_t *r = (client_async_req_t *)userdata;
    if (r->uvr && !r->uvr->closing) {
        napi_handle_scope scope = NULL;
        if (napi_open_handle_scope(r->env, &scope) == napi_ok) {
            if (status != WP_OK) {
                napi_reject_deferred(r->env, r->deferred, make_wp_error_obj_const(r->env, status, err));
            } else {
                napi_value out;
                napi_create_string_utf8(
                    r->env, result.data ? result.data : "", result.len, &out
                );
                napi_resolve_deferred(r->env, r->deferred, out);
            }
            napi_close_handle_scope(r->env, scope);
        }
    }
    free_client_async_req(r);
}

static void on_client_async_bytes(
    wp_status_t status,
    wp_bytes_view_t bytes,
    wp_str_view_t mime_type,
    const wp_error_t *err,
    void *userdata
) {
    client_async_req_t *r = (client_async_req_t *)userdata;
    if (r->uvr && !r->uvr->closing) {
        napi_handle_scope scope = NULL;
        if (napi_open_handle_scope(r->env, &scope) == napi_ok) {
            if (status != WP_OK) {
                napi_reject_deferred(r->env, r->deferred, make_wp_error_obj_const(r->env, status, err));
            } else {
                napi_value obj, buf, mime;
                napi_create_object(r->env, &obj);
                napi_create_buffer_copy(
                    r->env,
                    bytes.len,
                    bytes.data ? (const void *)bytes.data : (const void *)"",
                    NULL,
                    &buf
                );
                napi_create_string_utf8(
                    r->env, mime_type.data ? mime_type.data : "", mime_type.len, &mime
                );
                napi_set_named_property(r->env, obj, "bytes", buf);
                napi_set_named_property(r->env, obj, "mimeType", mime);
                napi_resolve_deferred(r->env, r->deferred, obj);
            }
            napi_close_handle_scope(r->env, scope);
        }
    }
    free_client_async_req(r);
}

static napi_value js_client_async_call(napi_env env, napi_callback_info info) {
    size_t argc = 9;
    napi_value argv[9];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));

    wp_js_client_t *w = NULL;
    NAPI_CHECK(env, napi_get_value_external(env, argv[0], (void **)&w));
    int32_t op_i = 0;
    NAPI_CHECK(env, napi_get_value_int32(env, argv[1], &op_i));
    client_async_op_t op = (client_async_op_t)op_i;

    wp_uv_reactor_t *uvr = (w && w->uvr && !w->uvr->closing) ? w->uvr : get_or_create_uv_reactor(env);
    if (!uvr) return NULL;

    client_async_req_t *r = (client_async_req_t *)calloc(1, sizeof(client_async_req_t));
    if (!r) {
        napi_throw_error(env, NULL, "Out of memory");
        return NULL;
    }
    r->env = env;
    r->uvr = uvr;

    uint32_t u32 = 0;
    uint8_t flag = 0;
    bool has_flag = false;
    wp_cancel_token_t *cancel = NULL;

    if (argc >= 3) {
        napi_valuetype t;
        napi_typeof(env, argv[2], &t);
        if (t == napi_string && copy_utf8_arg(env, argv[2], &r->s1) != 0) {
            free_client_async_req(r);
            return NULL;
        }
    }
    if (argc >= 4) {
        napi_valuetype t;
        napi_typeof(env, argv[3], &t);
        if (t == napi_string && copy_utf8_arg(env, argv[3], &r->s2) != 0) {
            free_client_async_req(r);
            return NULL;
        }
    }
    if (argc >= 5) {
        napi_valuetype t;
        napi_typeof(env, argv[4], &t);
        if (t == napi_number) napi_get_value_uint32(env, argv[4], &u32);
    }
    if (argc >= 6) {
        napi_valuetype t;
        napi_typeof(env, argv[5], &t);
        if (t == napi_boolean) {
            bool b = false;
            napi_get_value_bool(env, argv[5], &b);
            flag = b ? 1u : 0u;
            has_flag = true;
        }
    }
    if (argc >= 7) {
        napi_valuetype t;
        napi_typeof(env, argv[6], &t);
        if (t == napi_string && copy_utf8_arg(env, argv[6], &r->s3) != 0) {
            free_client_async_req(r);
            return NULL;
        }
    }
    if (argc >= 8) {
        bool is_buf = false;
        bool is_ta = false;
        napi_is_buffer(env, argv[7], &is_buf);
        napi_is_typedarray(env, argv[7], &is_ta);
        void *src = NULL;
        size_t slen = 0;
        if (is_buf) {
            napi_get_buffer_info(env, argv[7], &src, &slen);
        } else if (is_ta) {
            napi_typedarray_type tt;
            napi_value ab;
            size_t off = 0;
            napi_get_typedarray_info(env, argv[7], &tt, &slen, &src, &ab, &off);
        }
        if (src && slen > 0) {
            r->in_bytes = (uint8_t *)malloc(slen);
            if (!r->in_bytes) {
                free_client_async_req(r);
                napi_throw_error(env, NULL, "Out of memory");
                return NULL;
            }
            memcpy(r->in_bytes, src, slen);
            r->in_bytes_len = slen;
        }
    }
    if (argc >= 9) {
        napi_valuetype t;
        napi_typeof(env, argv[8], &t);
        if (t == napi_external) {
            wp_js_cancel_t *cw = NULL;
            if (napi_get_value_external(env, argv[8], (void **)&cw) == napi_ok && cw) {
                cancel = cw->handle;
                napi_create_reference(env, argv[8], 1, &r->cancel_ref);
            }
        }
    }

    napi_value promise;
    if (napi_create_promise(env, &r->deferred, &promise) != napi_ok) {
        free_client_async_req(r);
        napi_throw_error(env, NULL, "Could not create request promise");
        return NULL;
    }
    if (napi_create_reference(env, argv[0], 1, &r->client_ref) != napi_ok) {
        napi_reject_deferred(env, r->deferred, make_wp_error_obj_const(env, WP_ERR_INVALID_STATE, NULL));
        free_client_async_req(r);
        return promise;
    }

    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = WP_OK;
    if (op == ASYNC_AUDIO_LIMITS) {
        wp_owned_str_t out_json;
        memset(&out_json, 0, sizeof(out_json));
        rc = wp_audio_limits(w->handle, &out_json, &err);
        if (rc != WP_OK) {
            wp_owned_str_free(&out_json);
            napi_reject_deferred(env, r->deferred, make_wp_error_obj(env, rc, &err));
        } else {
            napi_value out;
            napi_create_string_utf8(env, out_json.data ? out_json.data : "{}", out_json.len, &out);
            wp_owned_str_free(&out_json);
            wp_error_reset(&err);
            napi_resolve_deferred(env, r->deferred, out);
        }
        free_client_async_req(r);
        return promise;
    }

    wp_reactor_t *reactor = uvr->reactor;
    uv_reactor_op_begin(r->uvr);
    r->op_counted = true;
    switch (op) {
        case ASYNC_OPEN:
            rc = wp_client_open_async(w->handle, reactor, on_client_async_status, r, &err);
            break;
        case ASYNC_CLOSE:
            rc = wp_client_close_async(w->handle, reactor, on_client_async_status, r, &err);
            break;
        case ASYNC_MODELS_LIST:
            rc = wp_models_list_async(w->handle, reactor, flag, on_client_async_str, r, &err);
            break;
        case ASYNC_CHATS_LIST_PAGE:
            rc = wp_chats_list_async(
                w->handle, reactor, view_from_buf(&r->s1), u32, on_client_async_str, r, &err
            );
            break;
        case ASYNC_CHATS_GET:
            rc = wp_chats_get_async(
                w->handle, reactor, view_from_buf(&r->s1), on_client_async_str, r, &err
            );
            break;
        case ASYNC_CHATS_RENAME:
            rc = wp_chats_rename_async(
                w->handle,
                reactor,
                view_from_buf(&r->s1),
                view_from_buf(&r->s2),
                on_client_async_status,
                r,
                &err
            );
            break;
        case ASYNC_CHATS_DELETE:
            rc = wp_chats_delete_async(
                w->handle, reactor, view_from_buf(&r->s1), on_client_async_status, r, &err
            );
            break;
        case ASYNC_CHATS_BRANCH:
            rc = wp_chats_branch_async(
                w->handle,
                reactor,
                view_from_buf(&r->s1),
                view_from_buf(&r->s2),
                on_client_async_str,
                r,
                &err
            );
            break;
        case ASYNC_PROJECTS_LIST_PAGE:
            rc = wp_projects_list_async(
                w->handle, reactor, view_from_buf(&r->s1), u32, on_client_async_str, r, &err
            );
            break;
        case ASYNC_RESEARCH_CANCEL:
            rc = wp_research_cancel_async(
                w->handle, reactor, view_from_buf(&r->s1), on_client_async_status, r, &err
            );
            break;
        case ASYNC_CHATS_MOVE_TO_PROJECT:
            rc = wp_chats_move_to_project_async(
                w->handle,
                reactor,
                view_from_buf(&r->s1),
                view_from_buf(&r->s2),
                on_client_async_status,
                r,
                &err
            );
            break;
        case ASYNC_CHATS_DOWNLOAD_RESOURCE:
            rc = wp_chats_download_resource_async(
                w->handle,
                reactor,
                view_from_buf(&r->s1),
                view_from_buf(&r->s2),
                on_client_async_bytes,
                r,
                &err
            );
            break;
        case ASYNC_PROJECTS_GET:
            rc = wp_projects_get_async(
                w->handle, reactor, view_from_buf(&r->s1), on_client_async_str, r, &err
            );
            break;
        case ASYNC_PROJECTS_CREATE:
            if (has_flag) {
                wp_project_create_options_t popts;
                wp_project_create_options_init(&popts);
                popts.memory_share = flag;
                rc = wp_projects_create_with_options_async(
                    w->handle,
                    reactor,
                    view_from_buf(&r->s1),
                    view_from_buf(&r->s2),
                    &popts,
                    on_client_async_str,
                    r,
                    &err
                );
            } else {
                rc = wp_projects_create_async(
                    w->handle,
                    reactor,
                    view_from_buf(&r->s1),
                    view_from_buf(&r->s2),
                    on_client_async_str,
                    r,
                    &err
                );
            }
            break;
        case ASYNC_PROJECTS_UPDATE:
            rc = wp_projects_update_async(
                w->handle,
                reactor,
                view_from_buf(&r->s1),
                view_from_buf(&r->s2),
                view_from_buf(&r->s3),
                on_client_async_str,
                r,
                &err
            );
            break;
        case ASYNC_PROJECTS_DELETE:
            rc = wp_projects_delete_async(
                w->handle, reactor, view_from_buf(&r->s1), on_client_async_status, r, &err
            );
            break;
        case ASYNC_PROJECTS_ATT_LIST:
            rc = wp_projects_attachments_list_async(
                w->handle, reactor, view_from_buf(&r->s1), on_client_async_str, r, &err
            );
            break;
        case ASYNC_PROJECTS_ATT_UPLOAD: {
            wp_bytes_view_t bv = {r->in_bytes, r->in_bytes_len};
            rc = wp_projects_attachments_upload_async(
                w->handle,
                reactor,
                view_from_buf(&r->s1),
                view_from_buf(&r->s2),
                view_from_buf(&r->s3),
                bv,
                on_client_async_str,
                r,
                &err
            );
            break;
        }
        case ASYNC_PROJECTS_ATT_DELETE:
            rc = wp_projects_attachments_delete_async(
                w->handle,
                reactor,
                view_from_buf(&r->s1),
                view_from_buf(&r->s2),
                on_client_async_status,
                r,
                &err
            );
            break;
        case ASYNC_ACCOUNT_VERIFY:
            rc = wp_account_verify_async(w->handle, reactor, on_client_async_str, r, &err);
            break;
        case ASYNC_CHATS_PREPARE:
            rc = wp_chats_prepare_async(
                w->handle, reactor, view_from_buf(&r->s1), on_client_async_str, r, &err
            );
            break;
        case ASYNC_PROJECTS_LIST_CHATS:
            rc = wp_projects_list_chats_async(
                w->handle,
                reactor,
                view_from_buf(&r->s1),
                u32,
                view_from_buf(&r->s2),
                on_client_async_str,
                r,
                &err
            );
            break;
        case ASYNC_PROJECTS_OPTIONS:
            rc = wp_projects_options_async(w->handle, reactor, on_client_async_str, r, &err);
            break;
        case ASYNC_RESEARCH_START:
            rc = wp_research_start_async(
                w->handle,
                reactor,
                view_from_buf(&r->s1),
                view_from_buf(&r->s2),
                view_from_buf(&r->s3),
                cancel,
                on_client_async_str,
                r,
                &err
            );
            break;
        case ASYNC_RESEARCH_APPROVE:
            rc = wp_research_approve_async(
                w->handle,
                reactor,
                view_from_buf(&r->s1),
                view_from_buf(&r->s2),
                cancel,
                on_client_async_str,
                r,
                &err
            );
            break;
        case ASYNC_RESEARCH_POLL:
            rc = wp_research_poll_async(
                w->handle,
                reactor,
                view_from_buf(&r->s1),
                view_from_buf(&r->s2),
                cancel,
                on_client_async_str,
                r,
                &err
            );
            break;
        default:
            rc = WP_ERR_INVALID_ARG;
            break;
    }

    if (rc != WP_OK) {
        napi_reject_deferred(env, r->deferred, make_wp_error_obj(env, rc, &err));
        free_client_async_req(r);
    }
    return promise;
}

/* ============================================================================
 * Attachment Parsing Helper
 * ============================================================================ */

typedef struct {
    wp_cstr_buf_t path;
    wp_cstr_buf_t name;
    wp_cstr_buf_t mime_type;
    uint8_t *data;
    size_t data_len;
} js_attachment_owned_t;

typedef struct {
    js_attachment_owned_t *owned;
    wp_attachment_input_t *inputs;
    size_t count;
} js_attachments_pack_t;

static void free_js_attachments_pack(js_attachments_pack_t *p) {
    if (p->owned) {
        for (size_t i = 0; i < p->count; ++i) {
            free(p->owned[i].path.data);
            free(p->owned[i].name.data);
            free(p->owned[i].mime_type.data);
            free(p->owned[i].data);
        }
        free(p->owned);
    }
    free(p->inputs);
    p->owned = NULL;
    p->inputs = NULL;
    p->count = 0;
}

static int parse_attachments_array(napi_env env, napi_value arr, js_attachments_pack_t *p) {
    memset(p, 0, sizeof(*p));
    bool is_arr = false;
    napi_is_array(env, arr, &is_arr);
    if (!is_arr) return -1;
    uint32_t len = 0;
    napi_get_array_length(env, arr, &len);
    if (len == 0) return 0;

    p->owned = (js_attachment_owned_t *)calloc(len, sizeof(js_attachment_owned_t));
    p->inputs = (wp_attachment_input_t *)calloc(len, sizeof(wp_attachment_input_t));
    if (!p->owned || !p->inputs) {
        free_js_attachments_pack(p);
        return -1;
    }
    p->count = len;

    for (uint32_t i = 0; i < len; ++i) {
        napi_value item;
        if (napi_get_element(env, arr, i, &item) != napi_ok) {
            free_js_attachments_pack(p);
            return -1;
        }
        napi_valuetype it = napi_undefined;
        napi_typeof(env, item, &it);
        if (it == napi_string) {
            if (copy_utf8_arg(env, item, &p->owned[i].path) != 0) {
                free_js_attachments_pack(p);
                return -1;
            }
        } else if (it == napi_object) {
            if (copy_opt_prop_str(env, item, "path", &p->owned[i].path) != 0 ||
                copy_opt_prop_str(env, item, "name", &p->owned[i].name) != 0) {
                free_js_attachments_pack(p);
                return -1;
            }
            if (!p->owned[i].name.data) {
                if (copy_opt_prop_str(env, item, "filename", &p->owned[i].name) != 0) {
                    free_js_attachments_pack(p);
                    return -1;
                }
            }
            if (copy_opt_prop_str(env, item, "mimeType", &p->owned[i].mime_type) != 0) {
                free_js_attachments_pack(p);
                return -1;
            }
            if (!p->owned[i].mime_type.data) {
                if (copy_opt_prop_str(env, item, "mime_type", &p->owned[i].mime_type) != 0) {
                    free_js_attachments_pack(p);
                    return -1;
                }
            }
            bool has_data = false;
            if (napi_has_named_property(env, item, "data", &has_data) == napi_ok && has_data) {
                napi_value dval;
                napi_get_named_property(env, item, "data", &dval);
                napi_valuetype dt = napi_undefined;
                napi_typeof(env, dval, &dt);
                if (dt != napi_undefined && dt != napi_null) {
                    if (copy_bytes_val(env, dval, &p->owned[i].data, &p->owned[i].data_len) != 0) {
                        free_js_attachments_pack(p);
                        return -1;
                    }
                }
            }
        } else {
            free_js_attachments_pack(p);
            return -1;
        }
        p->inputs[i].path = view_from_buf(&p->owned[i].path);
        p->inputs[i].name = view_from_buf(&p->owned[i].name);
        p->inputs[i].mime_type = view_from_buf(&p->owned[i].mime_type);
        p->inputs[i].data = p->owned[i].data;
        p->inputs[i].data_len = p->owned[i].data_len;
    }
    return 0;
}

/* ============================================================================
 * First-Class C99 wp_operation_* N-API Bindings
 * ============================================================================ */

typedef struct wp_js_op_sub {
    uint64_t sub_id;
    napi_env env;
    wp_uv_reactor_t *uvr;
    napi_ref cb_ref;
    bool active;
    int in_callback;
    bool pending_free;
    struct wp_js_op_sub *next;
} wp_js_op_sub_t;

typedef struct {
    wp_operation_t *handle;
    wp_uv_reactor_t *uvr;
    napi_ref client_ref;
    napi_ref cancel_ref;
    wp_js_op_sub_t *subs;
} wp_js_op_t;

static void destroy_op_sub_resources(wp_js_op_sub_t *sub) {
    if (sub->uvr && !sub->uvr->closing && sub->cb_ref) {
        napi_delete_reference(sub->env, sub->cb_ref);
    }
    sub->cb_ref = NULL;
    free(sub);
}

static void on_wp_op_notify(
    wp_operation_t *op,
    wp_operation_state_t state,
    uint64_t latest_seq,
    void *userdata
) {
    (void)op;
    wp_js_op_sub_t *sub = (wp_js_op_sub_t *)userdata;
    if (!sub || !sub->active || !sub->uvr || sub->uvr->closing || !sub->cb_ref) return;
    sub->in_callback += 1;
    napi_handle_scope scope = NULL;
    if (napi_open_handle_scope(sub->env, &scope) == napi_ok) {
        napi_value cb, global, args[2], ret;
        if (napi_get_reference_value(sub->env, sub->cb_ref, &cb) == napi_ok &&
            napi_get_global(sub->env, &global) == napi_ok &&
            napi_create_int32(sub->env, (int32_t)state, &args[0]) == napi_ok &&
            napi_create_double(sub->env, (double)latest_seq, &args[1]) == napi_ok) {
            if (napi_call_function(sub->env, global, cb, 2, args, &ret) != napi_ok) {
                bool pending = false;
                napi_is_exception_pending(sub->env, &pending);
                if (pending) {
                    napi_value exc;
                    napi_get_and_clear_last_exception(sub->env, &exc);
                }
            }
        }
        napi_close_handle_scope(sub->env, scope);
    }
    sub->in_callback -= 1;
    if (sub->pending_free && sub->in_callback == 0) {
        destroy_op_sub_resources(sub);
    }
}

static void dispose_js_op(napi_env env, wp_js_op_t *w) {
    if (!w) return;
    wp_operation_t *op = w->handle;
    w->handle = NULL;
    wp_js_op_sub_t *sub = w->subs;
    w->subs = NULL;
    while (sub) {
        wp_js_op_sub_t *next = sub->next;
        sub->active = false;
        if (op && sub->sub_id != 0) wp_operation_unsubscribe_notify(op, sub->sub_id);
        if (sub->in_callback > 0) {
            sub->pending_free = true;
        } else {
            destroy_op_sub_resources(sub);
        }
        sub = next;
    }
    if (op) wp_operation_destroy(op);
    if (w->cancel_ref) {
        napi_delete_reference(env, w->cancel_ref);
        w->cancel_ref = NULL;
    }
    if (w->client_ref) {
        napi_delete_reference(env, w->client_ref);
        w->client_ref = NULL;
    }
}

static void finalize_op(napi_env env, void *data, void *hint) {
    (void)hint;
    wp_js_op_t *w = (wp_js_op_t *)data;
    if (w) {
        dispose_js_op(env, w);
        free(w);
    }
}

static napi_value js_op_create(napi_env env, napi_callback_info info) {
    size_t argc = 3;
    napi_value argv[3];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    if (argc < 2) {
        napi_throw_type_error(env, NULL, "opCreate requires client and sendOpts");
        return NULL;
    }
    wp_js_client_t *cw = NULL;
    NAPI_CHECK(env, napi_get_value_external(env, argv[0], (void **)&cw));

    wp_cstr_buf_t prompt = {NULL, 0}, chat_id = {NULL, 0}, model = {NULL, 0}, effort = {NULL, 0};
    wp_cstr_buf_t target_msg_id = {NULL, 0}, project_id = {NULL, 0};
    js_attachments_pack_t att;
    memset(&att, 0, sizeof(att));

    int32_t tool = WP_TOOL_NONE;
    uint32_t tool_timeout_ms = 0;
    bool temporary = false;
    int32_t action = WP_ACTION_SEND;
    wp_cancel_token_t *cancel = NULL;
    napi_ref cancel_ref = NULL;

    if (copy_opt_prop_str(env, argv[1], "prompt", &prompt) != 0 ||
        copy_opt_prop_str(env, argv[1], "chatId", &chat_id) != 0 ||
        copy_opt_prop_str(env, argv[1], "model", &model) != 0 ||
        copy_opt_prop_str(env, argv[1], "effort", &effort) != 0 ||
        copy_opt_prop_str(env, argv[1], "targetMessageId", &target_msg_id) != 0 ||
        copy_opt_prop_str(env, argv[1], "projectId", &project_id) != 0 ||
        copy_opt_prop_i32(env, argv[1], "tool", &tool) != 0 ||
        copy_opt_prop_u32(env, argv[1], "toolTimeoutMs", &tool_timeout_ms) != 0 ||
        copy_opt_prop_bool(env, argv[1], "temporary", &temporary) != 0 ||
        copy_opt_prop_i32(env, argv[1], "action", &action) != 0) {
        free(prompt.data);
        free(chat_id.data);
        free(model.data);
        free(effort.data);
        free(target_msg_id.data);
        free(project_id.data);
        napi_throw_type_error(env, NULL, "Invalid sendOpts fields");
        return NULL;
    }

    bool has_att = false;
    if (napi_has_named_property(env, argv[1], "attachments", &has_att) == napi_ok && has_att) {
        napi_value aval;
        napi_get_named_property(env, argv[1], "attachments", &aval);
        napi_valuetype at = napi_undefined;
        napi_typeof(env, aval, &at);
        if (at != napi_undefined && at != napi_null) {
            if (parse_attachments_array(env, aval, &att) != 0) {
                free(prompt.data);
                free(chat_id.data);
                free(model.data);
                free(effort.data);
                free(target_msg_id.data);
                free(project_id.data);
                napi_throw_type_error(env, NULL, "Invalid attachments array");
                return NULL;
            }
        }
    }

    bool has_tok = false;
    if (napi_has_named_property(env, argv[1], "cancelToken", &has_tok) == napi_ok && has_tok) {
        napi_value tval;
        napi_get_named_property(env, argv[1], "cancelToken", &tval);
        napi_valuetype tt = napi_undefined;
        napi_typeof(env, tval, &tt);
        if (tt == napi_external) {
            wp_js_cancel_t *tokw = NULL;
            if (napi_get_value_external(env, tval, (void **)&tokw) == napi_ok && tokw) {
                cancel = tokw->handle;
                napi_create_reference(env, tval, 1, &cancel_ref);
            }
        }
    }

    wp_operation_options_t op_opts;
    wp_operation_options_init(&op_opts);
    op_opts.cancel_token = cancel;
    if (argc >= 3) {
        napi_valuetype t2 = napi_undefined;
        napi_typeof(env, argv[2], &t2);
        if (t2 == napi_object) {
            uint32_t hw = 0, lw = 0;
            bool replay = true;
            if (copy_opt_prop_u32(env, argv[2], "highWatermark", &hw) == 0 && hw > 0) {
                op_opts.high_watermark = hw;
            }
            if (copy_opt_prop_u32(env, argv[2], "lowWatermark", &lw) == 0 && lw > 0) {
                op_opts.low_watermark = lw;
            }
            if (copy_opt_prop_bool(env, argv[2], "replayEnabled", &replay) == 0) {
                op_opts.replay_enabled = replay ? 1u : 0u;
            }
            bool has_op_tok = false;
            if (!cancel &&
                napi_has_named_property(env, argv[2], "cancelToken", &has_op_tok) == napi_ok &&
                has_op_tok) {
                napi_value tval;
                napi_get_named_property(env, argv[2], "cancelToken", &tval);
                napi_valuetype tt = napi_undefined;
                napi_typeof(env, tval, &tt);
                if (tt == napi_external) {
                    wp_js_cancel_t *tokw = NULL;
                    if (napi_get_value_external(env, tval, (void **)&tokw) == napi_ok && tokw) {
                        op_opts.cancel_token = tokw->handle;
                        napi_create_reference(env, tval, 1, &cancel_ref);
                    }
                }
            }
        }
    }

    wp_chat_send_options_t send_opts;
    wp_chat_send_options_init(&send_opts);
    send_opts.prompt = view_from_buf(&prompt);
    send_opts.chat_id = view_from_buf(&chat_id);
    send_opts.model = view_from_buf(&model);
    send_opts.effort = view_from_buf(&effort);
    send_opts.target_message_id = view_from_buf(&target_msg_id);
    send_opts.project_id = view_from_buf(&project_id);
    send_opts.tool = (wp_tool_kind_t)tool;
    send_opts.tool_timeout_ms = tool_timeout_ms;
    send_opts.temporary = temporary ? 1u : 0u;
    send_opts.action = (wp_message_action_t)action;
    send_opts.cancel_token = op_opts.cancel_token;
    send_opts.attachments = att.inputs;
    send_opts.attachment_count = att.count;

    wp_operation_t *op = NULL;
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = wp_operation_create(cw->handle, &send_opts, &op_opts, &op, &err);

    free(prompt.data);
    free(chat_id.data);
    free(model.data);
    free(effort.data);
    free(target_msg_id.data);
    free(project_id.data);
    free_js_attachments_pack(&att);

    if (rc != WP_OK) {
        if (cancel_ref) napi_delete_reference(env, cancel_ref);
        return throw_wp_error(env, rc, &err);
    }
    wp_error_reset(&err);

    wp_js_op_t *w = (wp_js_op_t *)calloc(1, sizeof(wp_js_op_t));
    if (!w) {
        wp_operation_destroy(op);
        if (cancel_ref) napi_delete_reference(env, cancel_ref);
        napi_throw_error(env, NULL, "Out of memory");
        return NULL;
    }
    w->handle = op;
    w->uvr = cw->uvr;
    w->cancel_ref = cancel_ref;
    napi_create_reference(env, argv[0], 1, &w->client_ref);
    napi_value out;
    NAPI_CHECK(env, napi_create_external(env, w, finalize_op, NULL, &out));
    return out;
}

static napi_value js_op_start(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    wp_js_op_t *w = NULL;
    NAPI_CHECK(env, napi_get_value_external(env, argv[0], (void **)&w));
    if (!w || !w->handle || !w->uvr || w->uvr->closing) {
        napi_throw_error(env, NULL, "Operation is closed");
        return NULL;
    }
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = wp_operation_start(w->handle, w->uvr->reactor, &err);
    if (rc != WP_OK) return throw_wp_error(env, rc, &err);
    wp_error_reset(&err);
    napi_value undef;
    napi_get_undefined(env, &undef);
    return undef;
}

static napi_value js_op_register_observer(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    wp_js_op_t *w = NULL;
    NAPI_CHECK(env, napi_get_value_external(env, argv[0], (void **)&w));
    uint64_t obs_id = 0;
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = wp_operation_register_observer(w->handle, &obs_id, &err);
    if (rc != WP_OK) return throw_wp_error(env, rc, &err);
    wp_error_reset(&err);
    napi_value out;
    NAPI_CHECK(env, napi_create_double(env, (double)obs_id, &out));
    return out;
}

static napi_value js_op_unregister_observer(napi_env env, napi_callback_info info) {
    size_t argc = 2;
    napi_value argv[2];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    wp_js_op_t *w = NULL;
    NAPI_CHECK(env, napi_get_value_external(env, argv[0], (void **)&w));
    double obs_d = 0;
    NAPI_CHECK(env, napi_get_value_double(env, argv[1], &obs_d));
    if (w && w->handle) wp_operation_unregister_observer(w->handle, (uint64_t)obs_d);
    napi_value undef;
    napi_get_undefined(env, &undef);
    return undef;
}

static napi_value js_op_poll_events(napi_env env, napi_callback_info info) {
    size_t argc = 3;
    napi_value argv[3];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    wp_js_op_t *w = NULL;
    NAPI_CHECK(env, napi_get_value_external(env, argv[0], (void **)&w));
    double from_d = 0;
    uint32_t max_ev = 64u;
    if (argc >= 2) napi_get_value_double(env, argv[1], &from_d);
    if (argc >= 3) napi_get_value_uint32(env, argv[2], &max_ev);
    wp_owned_str_t json;
    memset(&json, 0, sizeof(json));
    uint64_t next_seq = 0;
    uint8_t eof = 0;
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = wp_operation_poll_events(
        w->handle, (uint64_t)from_d, max_ev, &json, &next_seq, &eof, &err
    );
    if (rc != WP_OK) {
        wp_owned_str_free(&json);
        return throw_wp_error(env, rc, &err);
    }
    wp_error_reset(&err);
    napi_value obj, v;
    NAPI_CHECK(env, napi_create_object(env, &obj));
    napi_create_string_utf8(env, json.data ? json.data : "[]", json.len, &v);
    wp_owned_str_free(&json);
    napi_set_named_property(env, obj, "eventsJson", v);
    napi_create_double(env, (double)next_seq, &v);
    napi_set_named_property(env, obj, "nextSeq", v);
    napi_get_boolean(env, eof != 0, &v);
    napi_set_named_property(env, obj, "eof", v);
    return obj;
}

static napi_value js_op_ack_events(napi_env env, napi_callback_info info) {
    size_t argc = 3;
    napi_value argv[3];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    wp_js_op_t *w = NULL;
    NAPI_CHECK(env, napi_get_value_external(env, argv[0], (void **)&w));
    double obs_d = 0, seq_d = 0;
    NAPI_CHECK(env, napi_get_value_double(env, argv[1], &obs_d));
    NAPI_CHECK(env, napi_get_value_double(env, argv[2], &seq_d));
    if (w && w->handle) {
        (void)wp_operation_ack_events(w->handle, (uint64_t)obs_d, (uint64_t)seq_d);
    }
    napi_value undef;
    napi_get_undefined(env, &undef);
    return undef;
}

static napi_value js_op_subscribe_notify(napi_env env, napi_callback_info info) {
    size_t argc = 2;
    napi_value argv[2];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    wp_js_op_t *w = NULL;
    NAPI_CHECK(env, napi_get_value_external(env, argv[0], (void **)&w));
    if (!w || !w->handle) {
        napi_throw_error(env, NULL, "Operation is closed");
        return NULL;
    }
    wp_js_op_sub_t *sub = (wp_js_op_sub_t *)calloc(1, sizeof(wp_js_op_sub_t));
    if (!sub) {
        napi_throw_error(env, NULL, "Out of memory");
        return NULL;
    }
    sub->env = env;
    sub->uvr = w->uvr;
    sub->active = true;
    if (napi_create_reference(env, argv[1], 1, &sub->cb_ref) != napi_ok) {
        free(sub);
        napi_throw_type_error(env, NULL, "Expected callback function");
        return NULL;
    }
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = wp_operation_subscribe_notify(w->handle, on_wp_op_notify, sub, &sub->sub_id, &err);
    if (rc != WP_OK) {
        destroy_op_sub_resources(sub);
        return throw_wp_error(env, rc, &err);
    }
    wp_error_reset(&err);
    sub->next = w->subs;
    w->subs = sub;
    napi_value out;
    NAPI_CHECK(env, napi_create_double(env, (double)sub->sub_id, &out));
    return out;
}

static napi_value js_op_unsubscribe_notify(napi_env env, napi_callback_info info) {
    size_t argc = 2;
    napi_value argv[2];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    wp_js_op_t *w = NULL;
    NAPI_CHECK(env, napi_get_value_external(env, argv[0], (void **)&w));
    double id_d = 0;
    NAPI_CHECK(env, napi_get_value_double(env, argv[1], &id_d));
    uint64_t target = (uint64_t)id_d;
    if (w) {
        wp_js_op_sub_t **pp = &w->subs;
        while (*pp) {
            if ((*pp)->sub_id == target) {
                wp_js_op_sub_t *sub = *pp;
                *pp = sub->next;
                sub->active = false;
                if (w->handle) wp_operation_unsubscribe_notify(w->handle, target);
                if (sub->in_callback > 0) {
                    sub->pending_free = true;
                } else {
                    destroy_op_sub_resources(sub);
                }
                break;
            }
            pp = &(*pp)->next;
        }
    }
    napi_value undef;
    napi_get_undefined(env, &undef);
    return undef;
}

static napi_value js_op_snapshot_response(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    wp_js_op_t *w = NULL;
    NAPI_CHECK(env, napi_get_value_external(env, argv[0], (void **)&w));
    wp_owned_str_t json;
    memset(&json, 0, sizeof(json));
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = wp_operation_snapshot_response(w->handle, &json, &err);
    if (rc != WP_OK) {
        wp_owned_str_free(&json);
        return throw_wp_error(env, rc, &err);
    }
    wp_error_reset(&err);
    return owned_str_to_js(env, &json);
}

static napi_value js_op_cancel(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    wp_js_op_t *w = NULL;
    NAPI_CHECK(env, napi_get_value_external(env, argv[0], (void **)&w));
    if (w && w->handle) wp_operation_cancel(w->handle);
    napi_value undef;
    napi_get_undefined(env, &undef);
    return undef;
}

static napi_value js_op_state(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    wp_js_op_t *w = NULL;
    NAPI_CHECK(env, napi_get_value_external(env, argv[0], (void **)&w));
    napi_value out;
    NAPI_CHECK(env, napi_create_int32(env, w && w->handle ? (int32_t)wp_operation_state(w->handle) : 0, &out));
    return out;
}

static napi_value js_op_is_done(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    wp_js_op_t *w = NULL;
    NAPI_CHECK(env, napi_get_value_external(env, argv[0], (void **)&w));
    napi_value out;
    NAPI_CHECK(env, napi_get_boolean(env, w && w->handle && wp_operation_is_done(w->handle) != 0, &out));
    return out;
}

static napi_value js_op_error(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    wp_js_op_t *w = NULL;
    NAPI_CHECK(env, napi_get_value_external(env, argv[0], (void **)&w));
    if (!w || !w->handle) {
        napi_value null_val;
        napi_get_null(env, &null_val);
        return null_val;
    }
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t st = wp_operation_error(w->handle, &err);
    if (st == WP_OK && err.status == WP_OK) {
        wp_error_reset(&err);
        napi_value null_val;
        napi_get_null(env, &null_val);
        return null_val;
    }
    return make_wp_error_obj(env, st != WP_OK ? st : err.status, &err);
}

static napi_value js_op_timing(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    wp_js_op_t *w = NULL;
    NAPI_CHECK(env, napi_get_value_external(env, argv[0], (void **)&w));
    wp_timing_snapshot_t t;
    memset(&t, 0, sizeof(t));
    t.struct_size = (uint32_t)sizeof(t);
    if (w && w->handle) (void)wp_operation_timing(w->handle, &t);
    return make_timing_obj(env, &t);
}

static napi_value js_op_destroy(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    wp_js_op_t *w = NULL;
    NAPI_CHECK(env, napi_get_value_external(env, argv[0], (void **)&w));
    dispose_js_op(env, w);
    napi_value undef;
    napi_get_undefined(env, &undef);
    return undef;
}

/* ============================================================================
 * Zero-Thread js_client_send_stream backed by C99 wp_operation_* + libuv A2
 * ============================================================================ */

struct wp_js_send_stream {
    napi_env env;
    wp_uv_reactor_t *uvr;
    wp_operation_t *op;
    uint64_t observer_id;
    uint64_t sub_id;
    uint64_t next_seq;
    uint64_t acked_seq;
    bool iterator;
    bool stopped;
    bool finished;
    bool draining;
    bool timer_initialized;
    bool timer_closing;
    bool uvr_closing;
    napi_ref cb_ref;
    napi_ref client_ref;
    napi_ref cancel_ref;
    napi_deferred deferred;
    wp_js_cancel_t *child;
    uv_timer_t cleanup_timer;
    wp_status_t start_err_status;
    wp_error_t start_err;
    bool has_start_err;
    send_stream_req_t *prev;
    send_stream_req_t *next;
};

static void send_stream_unlink(send_stream_req_t *sr) {
    if (!sr || !sr->uvr) return;
    const bool was_linked = (sr->prev != NULL) || (sr->uvr->active_streams == sr);
    if (!was_linked) return;
    if (sr->prev) {
        sr->prev->next = sr->next;
    } else if (sr->uvr->active_streams == sr) {
        sr->uvr->active_streams = sr->next;
    }
    if (sr->next) sr->next->prev = sr->prev;
    sr->prev = NULL;
    sr->next = NULL;
    uv_reactor_op_end(sr->uvr);
}

static void send_stream_free_resources(send_stream_req_t *sr) {
    if (!sr) return;
    if (sr->child && sr->child->stream_req == sr) {
        sr->child->stream_req = NULL;
    }
    sr->child = NULL;
    if (sr->op) {
        if (sr->sub_id != 0) {
            wp_operation_unsubscribe_notify(sr->op, sr->sub_id);
            sr->sub_id = 0;
        }
        if (sr->observer_id != 0) {
            wp_operation_unregister_observer(sr->op, sr->observer_id);
            sr->observer_id = 0;
        }
        wp_operation_destroy(sr->op);
        sr->op = NULL;
    }
    wp_error_reset(&sr->start_err);
    if (!sr->uvr_closing && sr->uvr && !sr->uvr->closing) {
        if (sr->cb_ref) napi_delete_reference(sr->env, sr->cb_ref);
        if (sr->cancel_ref) napi_delete_reference(sr->env, sr->cancel_ref);
        if (sr->client_ref) napi_delete_reference(sr->env, sr->client_ref);
    }
    sr->cb_ref = NULL;
    sr->cancel_ref = NULL;
    sr->client_ref = NULL;
}

static void on_send_stream_timer_close(uv_handle_t *h) {
    send_stream_req_t *sr = (send_stream_req_t *)h->data;
    free(sr);
}

static void on_send_stream_cleanup_timer(uv_timer_t *h) {
    send_stream_req_t *sr = (send_stream_req_t *)h->data;
    if (!sr) return;
    send_stream_unlink(sr);

    if (!sr->uvr_closing && sr->uvr && !sr->uvr->closing) {
        napi_handle_scope scope = NULL;
        if (napi_open_handle_scope(sr->env, &scope) == napi_ok) {
            if (sr->has_start_err) {
                napi_reject_deferred(
                    sr->env, sr->deferred, make_wp_error_obj(sr->env, sr->start_err_status, &sr->start_err)
                );
            } else if (sr->op) {
                wp_error_t op_err;
                wp_error_init(&op_err);
                wp_status_t st = wp_operation_error(sr->op, &op_err);
                if (sr->stopped && st == WP_OK && op_err.status == WP_OK) {
                    st = WP_ERR_CANCELLED;
                }
                if (st != WP_OK || op_err.status != WP_OK) {
                    napi_reject_deferred(
                        sr->env, sr->deferred, make_wp_error_obj(sr->env, st != WP_OK ? st : op_err.status, &op_err)
                    );
                } else {
                    wp_error_reset(&op_err);
                    wp_timing_snapshot_t t;
                    memset(&t, 0, sizeof(t));
                    t.struct_size = (uint32_t)sizeof(t);
                    (void)wp_operation_timing(sr->op, &t);
                    napi_resolve_deferred(sr->env, sr->deferred, make_timing_obj(sr->env, &t));
                }
            } else {
                napi_reject_deferred(
                    sr->env, sr->deferred, make_wp_error_obj_const(sr->env, WP_ERR_CANCELLED, NULL)
                );
            }
            napi_close_handle_scope(sr->env, scope);
        }
    }

    send_stream_free_resources(sr);
    if (!sr->timer_closing) {
        sr->timer_closing = true;
        uv_timer_stop(&sr->cleanup_timer);
        uv_close((uv_handle_t *)&sr->cleanup_timer, on_send_stream_timer_close);
    }
}

static void send_stream_schedule_finish(send_stream_req_t *sr) {
    if (!sr || sr->finished) return;
    sr->finished = true;
    if (sr->child && sr->child->stream_req == sr) {
        sr->child->stream_req = NULL;
    }
    if (sr->op && sr->sub_id != 0) {
        wp_operation_unsubscribe_notify(sr->op, sr->sub_id);
        sr->sub_id = 0;
    }
    if (sr->timer_initialized && !sr->timer_closing) {
        (void)uv_timer_start(&sr->cleanup_timer, on_send_stream_cleanup_timer, 0u, 0u);
    }
}

static void send_stream_env_cleanup(send_stream_req_t *sr) {
    sr->uvr_closing = true;
    sr->finished = true;
    send_stream_unlink(sr);
    send_stream_free_resources(sr);
    if (sr->timer_initialized && !sr->timer_closing) {
        sr->timer_closing = true;
        uv_timer_stop(&sr->cleanup_timer);
        uv_close((uv_handle_t *)&sr->cleanup_timer, on_send_stream_timer_close);
    } else if (!sr->timer_initialized) {
        free(sr);
    }
}

static void copy_json_prop_alias(
    napi_env env,
    napi_value src,
    const char *src_key,
    napi_value dst,
    const char *dst_key
) {
    napi_value v;
    if (napi_get_named_property(env, src, src_key, &v) == napi_ok) {
        napi_set_named_property(env, dst, dst_key, v);
    }
}

static void send_stream_drain(send_stream_req_t *sr) {
    if (!sr || sr->finished || sr->draining || sr->uvr_closing || !sr->uvr || sr->uvr->closing) return;
    if (!sr->op) return;
    sr->draining = true;

    napi_handle_scope scope = NULL;
    if (napi_open_handle_scope(sr->env, &scope) == napi_ok) {
        napi_value global, json_obj, parse_fn, js_cb;
        bool have_js =
            napi_get_global(sr->env, &global) == napi_ok &&
            napi_get_named_property(sr->env, global, "JSON", &json_obj) == napi_ok &&
            napi_get_named_property(sr->env, json_obj, "parse", &parse_fn) == napi_ok &&
            napi_get_reference_value(sr->env, sr->cb_ref, &js_cb) == napi_ok;

        uint8_t eof = 0;
        while (!sr->stopped && !sr->finished && have_js) {
            wp_owned_str_t ev_json;
            memset(&ev_json, 0, sizeof(ev_json));
            uint64_t next_seq = sr->next_seq;
            eof = 0;
            wp_error_t err;
            wp_error_init(&err);
            wp_status_t rc = wp_operation_poll_events(
                sr->op, sr->next_seq, 64u, &ev_json, &next_seq, &eof, &err
            );
            wp_error_reset(&err);
            if (rc != WP_OK) {
                wp_owned_str_free(&ev_json);
                eof = 1;
                break;
            }
            if (ev_json.data && ev_json.len > 2u) {
                napi_value jstr, arr;
                if (napi_create_string_utf8(sr->env, ev_json.data, ev_json.len, &jstr) == napi_ok &&
                    napi_call_function(sr->env, json_obj, parse_fn, 1, &jstr, &arr) == napi_ok) {
                    uint32_t len = 0;
                    napi_get_array_length(sr->env, arr, &len);
                    for (uint32_t i = 0; i < len; ++i) {
                        napi_value raw_ev, ev_obj, ret;
                        if (napi_get_element(sr->env, arr, i, &raw_ev) != napi_ok) break;
                        if (napi_create_object(sr->env, &ev_obj) != napi_ok) break;
                        copy_json_prop_alias(sr->env, raw_ev, "kind", ev_obj, "kind");
                        copy_json_prop_alias(
                            sr->env, raw_ev, "operation_state", ev_obj, "operationState"
                        );
                        copy_json_prop_alias(
                            sr->env, raw_ev, "research_status", ev_obj, "researchStatus"
                        );
                        copy_json_prop_alias(sr->env, raw_ev, "part_id", ev_obj, "partId");
                        copy_json_prop_alias(sr->env, raw_ev, "text", ev_obj, "text");
                        copy_json_prop_alias(sr->env, raw_ev, "metadata_json", ev_obj, "metadataJson");

                        if (napi_call_function(sr->env, global, js_cb, 1, &ev_obj, &ret) != napi_ok) {
                            bool pending = false;
                            napi_is_exception_pending(sr->env, &pending);
                            if (pending) {
                                napi_value exc;
                                napi_get_and_clear_last_exception(sr->env, &exc);
                            }
                            sr->stopped = true;
                            wp_operation_cancel(sr->op);
                            break;
                        }
                        napi_valuetype rt = napi_undefined;
                        napi_typeof(sr->env, ret, &rt);
                        if (rt == napi_boolean) {
                            bool cont = true;
                            napi_get_value_bool(sr->env, ret, &cont);
                            if (!cont) {
                                sr->stopped = true;
                                wp_operation_cancel(sr->op);
                                break;
                            }
                        }
                    }
                }
            }
            wp_owned_str_free(&ev_json);
            bool no_progress = (next_seq == sr->next_seq);
            sr->next_seq = next_seq;
            if (!sr->iterator && sr->observer_id != 0 && !no_progress) {
                (void)wp_operation_ack_events(sr->op, sr->observer_id, sr->next_seq);
            }
            if (eof || no_progress) break;
        }

        if ((eof || sr->stopped) && wp_operation_is_done(sr->op) != 0) {
            send_stream_schedule_finish(sr);
        }
        napi_close_handle_scope(sr->env, scope);
    }

    sr->draining = false;
}

static void on_send_stream_notify(
    wp_operation_t *op,
    wp_operation_state_t state,
    uint64_t latest_seq,
    void *userdata
) {
    (void)op;
    (void)state;
    (void)latest_seq;
    send_stream_req_t *sr = (send_stream_req_t *)userdata;
    send_stream_drain(sr);
}

static napi_value js_stream_ack(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value arg, undef;
    wp_js_cancel_t *child = NULL;
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, &arg, NULL, NULL));
    NAPI_CHECK(env, napi_get_value_external(env, arg, (void **)&child));
    if (child && child->stream_req && child->stream_req->op && child->stream_req->observer_id != 0) {
        send_stream_req_t *sr = child->stream_req;
        sr->acked_seq += STREAM_ACK_BATCH;
        (void)wp_operation_ack_events(sr->op, sr->observer_id, sr->acked_seq);
    }
    napi_get_undefined(env, &undef);
    return undef;
}

static napi_value js_client_send_stream(napi_env env, napi_callback_info info) {
    size_t argc = 15;
    napi_value argv[15];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));

    if (argc < 9) {
        napi_throw_type_error(env, NULL, "Expected normalized stream arguments");
        return NULL;
    }
    wp_js_client_t *w = NULL;
    wp_js_cancel_t *cw = NULL;
    int32_t tool = 0;
    bool temporary = false;
    int32_t action = WP_ACTION_SEND;
    uint32_t tool_timeout_ms = 0;
    NAPI_CHECK(env, napi_get_value_external(env, argv[0], (void **)&w));
    NAPI_CHECK(env, napi_get_value_int32(env, argv[6], &tool));
    NAPI_CHECK(env, napi_get_value_bool(env, argv[7], &temporary));
    NAPI_CHECK(env, napi_get_value_external(env, argv[8], (void **)&cw));
    if (argc >= 10) {
        napi_valuetype t;
        napi_typeof(env, argv[9], &t);
        if (t == napi_number) napi_get_value_int32(env, argv[9], &action);
    }
    if (argc >= 12) {
        napi_valuetype t;
        napi_typeof(env, argv[11], &t);
        if (t == napi_number) napi_get_value_uint32(env, argv[11], &tool_timeout_ms);
    }
    bool iterator = false;
    if (argc >= 15) napi_get_value_bool(env, argv[14], &iterator);

    wp_uv_reactor_t *uvr = (w && w->uvr && !w->uvr->closing) ? w->uvr : get_or_create_uv_reactor(env);
    if (!uvr) return NULL;

    wp_cstr_buf_t prompt = {NULL, 0}, chat_id = {NULL, 0}, model = {NULL, 0}, effort = {NULL, 0};
    wp_cstr_buf_t target_msg_id = {NULL, 0}, project_id = {NULL, 0};
    js_attachments_pack_t att;
    memset(&att, 0, sizeof(att));

    if (copy_utf8_arg(env, argv[1], &prompt) != 0 ||
        copy_utf8_arg(env, argv[3], &chat_id) != 0 ||
        copy_utf8_arg(env, argv[4], &model) != 0 ||
        copy_utf8_arg(env, argv[5], &effort) != 0 ||
        (argc >= 11 && copy_utf8_arg(env, argv[10], &target_msg_id) != 0) ||
        (argc >= 13 && copy_utf8_arg(env, argv[12], &project_id) != 0)) {
        free(prompt.data);
        free(chat_id.data);
        free(model.data);
        free(effort.data);
        free(target_msg_id.data);
        free(project_id.data);
        return NULL;
    }
    if (argc >= 14) {
        napi_valuetype t = napi_undefined;
        napi_typeof(env, argv[13], &t);
        if (t != napi_undefined && t != napi_null) {
            if (parse_attachments_array(env, argv[13], &att) != 0) {
                free(prompt.data);
                free(chat_id.data);
                free(model.data);
                free(effort.data);
                free(target_msg_id.data);
                free(project_id.data);
                napi_throw_type_error(env, NULL, "Invalid attachments argument");
                return NULL;
            }
        }
    }

    wp_chat_send_options_t send_opts;
    wp_chat_send_options_init(&send_opts);
    send_opts.prompt = view_from_buf(&prompt);
    send_opts.chat_id = view_from_buf(&chat_id);
    send_opts.model = view_from_buf(&model);
    send_opts.effort = view_from_buf(&effort);
    send_opts.tool = (wp_tool_kind_t)tool;
    send_opts.tool_timeout_ms = tool_timeout_ms;
    send_opts.temporary = temporary ? 1u : 0u;
    send_opts.cancel_token = cw->handle;
    send_opts.action = (wp_message_action_t)action;
    send_opts.target_message_id = view_from_buf(&target_msg_id);
    send_opts.attachments = att.inputs;
    send_opts.attachment_count = att.count;
    send_opts.project_id = view_from_buf(&project_id);

    wp_operation_options_t op_opts;
    wp_operation_options_init(&op_opts);
    op_opts.high_watermark = STREAM_WINDOW;
    op_opts.low_watermark = STREAM_WINDOW - STREAM_ACK_BATCH;
    op_opts.replay_enabled = 1u;
    op_opts.cancel_token = cw->handle;

    send_stream_req_t *sr = (send_stream_req_t *)calloc(1, sizeof(send_stream_req_t));
    if (!sr) {
        free(prompt.data);
        free(chat_id.data);
        free(model.data);
        free(effort.data);
        free(target_msg_id.data);
        free(project_id.data);
        free_js_attachments_pack(&att);
        napi_throw_error(env, NULL, "Out of memory");
        return NULL;
    }
    sr->env = env;
    sr->uvr = uvr;
    sr->iterator = iterator;
    sr->child = cw;
    wp_error_init(&sr->start_err);

    napi_value promise;
    if (napi_create_promise(env, &sr->deferred, &promise) != napi_ok ||
        uv_timer_init(uvr->loop, &sr->cleanup_timer) != 0) {
        free(prompt.data);
        free(chat_id.data);
        free(model.data);
        free(effort.data);
        free(target_msg_id.data);
        free(project_id.data);
        free_js_attachments_pack(&att);
        free(sr);
        napi_throw_error(env, NULL, "Could not prepare stream operation");
        return NULL;
    }
    sr->timer_initialized = true;
    sr->cleanup_timer.data = sr;

    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = wp_operation_create(w->handle, &send_opts, &op_opts, &sr->op, &err);

    free(prompt.data);
    free(chat_id.data);
    free(model.data);
    free(effort.data);
    free(target_msg_id.data);
    free(project_id.data);
    free_js_attachments_pack(&att);

    if (rc != WP_OK) {
        napi_reject_deferred(env, sr->deferred, make_wp_error_obj(env, rc, &err));
        sr->timer_closing = true;
        uv_close((uv_handle_t *)&sr->cleanup_timer, on_send_stream_timer_close);
        return promise;
    }

    if (napi_create_reference(env, argv[0], 1, &sr->client_ref) != napi_ok ||
        napi_create_reference(env, argv[2], 1, &sr->cb_ref) != napi_ok ||
        napi_create_reference(env, argv[8], 1, &sr->cancel_ref) != napi_ok) {
        wp_error_reset(&err);
        napi_reject_deferred(
            env, sr->deferred, make_wp_error_obj_const(env, WP_ERR_INVALID_STATE, NULL)
        );
        send_stream_free_resources(sr);
        sr->timer_closing = true;
        uv_close((uv_handle_t *)&sr->cleanup_timer, on_send_stream_timer_close);
        return promise;
    }

    /* Link into reactor active stream list for safe teardown and keep loop alive. */
    sr->next = uvr->active_streams;
    if (uvr->active_streams) uvr->active_streams->prev = sr;
    uvr->active_streams = sr;
    uv_reactor_op_begin(uvr);

    rc = wp_operation_register_observer(sr->op, &sr->observer_id, &err);
    if (rc == WP_OK) {
        rc = wp_operation_subscribe_notify(sr->op, on_send_stream_notify, sr, &sr->sub_id, &err);
    }
    if (rc == WP_OK) {
        cw->stream_req = sr;
        rc = wp_operation_start(sr->op, uvr->reactor, &err);
    }
    if (rc != WP_OK) {
        sr->has_start_err = true;
        sr->start_err_status = rc;
        sr->start_err = err;
        memset(&err, 0, sizeof(err));
        send_stream_schedule_finish(sr);
        return promise;
    }
    wp_error_reset(&err);
    /* Drain immediately in case events/completion happened synchronously inside start(). */
    send_stream_drain(sr);
    return promise;
}

/* ============================================================================
 * Audio Transcription & Live AudioStream (direct A2, zero threadpool/TSFN)
 * ============================================================================ */

static napi_value transcription_event_to_js(napi_env env, const wp_transcription_event_t *ev) {
    napi_value obj, v;
    napi_create_object(env, &obj);
    napi_create_int32(env, (int32_t)ev->kind, &v);
    napi_set_named_property(env, obj, "kind", v);
    napi_create_string_utf8(env, ev->text.data ? ev->text.data : "", ev->text.len, &v);
    napi_set_named_property(env, obj, "text", v);
    napi_create_string_utf8(
        env, ev->utterance_id.data ? ev->utterance_id.data : "", ev->utterance_id.len, &v
    );
    napi_set_named_property(env, obj, "utteranceId", v);
    napi_create_string_utf8(env, ev->language.data ? ev->language.data : "", ev->language.len, &v);
    napi_set_named_property(env, obj, "language", v);
    napi_create_string_utf8(
        env, ev->error_message.data ? ev->error_message.data : "", ev->error_message.len, &v
    );
    napi_set_named_property(env, obj, "errorMessage", v);
    napi_get_boolean(env, ev->is_final != 0, &v);
    napi_set_named_property(env, obj, "isFinal", v);
    if (ev->revision >= 0) {
        napi_create_int64(env, ev->revision, &v);
        napi_set_named_property(env, obj, "revision", v);
    } else {
        napi_get_null(env, &v);
        napi_set_named_property(env, obj, "revision", v);
    }
    if (ev->audio_start_ms >= 0) {
        napi_create_int64(env, ev->audio_start_ms, &v);
        napi_set_named_property(env, obj, "audioStartMs", v);
    } else {
        napi_get_null(env, &v);
        napi_set_named_property(env, obj, "audioStartMs", v);
    }
    if (ev->audio_duration_ms >= 0) {
        napi_create_int64(env, ev->audio_duration_ms, &v);
        napi_set_named_property(env, obj, "audioDurationMs", v);
    } else {
        napi_get_null(env, &v);
        napi_set_named_property(env, obj, "audioDurationMs", v);
    }
    if (ev->session_expires_at_ms >= 0) {
        napi_create_int64(env, ev->session_expires_at_ms, &v);
        napi_set_named_property(env, obj, "sessionExpiresAtMs", v);
    } else {
        napi_get_null(env, &v);
        napi_set_named_property(env, obj, "sessionExpiresAtMs", v);
    }
    return obj;
}

static void parse_audio_cfg_obj(
    napi_env env,
    napi_value val,
    wp_audio_config_t *cfg,
    wp_cstr_buf_t *lang_buf
) {
    wp_audio_config_init(cfg);
    lang_buf->data = NULL;
    lang_buf->len = 0;
    napi_valuetype t = napi_undefined;
    napi_typeof(env, val, &t);
    if (t != napi_object) return;
    int32_t fmt = 0;
    uint32_t u = 0;
    if (copy_opt_prop_i32(env, val, "format", &fmt) == 0 && fmt != 0) {
        cfg->format = (wp_audio_format_t)fmt;
    }
    if (copy_opt_prop_u32(env, val, "sampleRateHz", &u) == 0 && u > 0) cfg->sample_rate_hz = u;
    u = 0;
    if (copy_opt_prop_u32(env, val, "channels", &u) == 0 && u > 0) cfg->channels = (uint16_t)u;
    u = 0;
    if (copy_opt_prop_u32(env, val, "bitsPerSample", &u) == 0 && u > 0) {
        cfg->bits_per_sample = (uint16_t)u;
    }
    u = 0;
    if (copy_opt_prop_u32(env, val, "timeoutMs", &u) == 0 && u > 0) cfg->timeout_ms = u;
    if (copy_opt_prop_str(env, val, "languageHint", lang_buf) == 0 && lang_buf->data) {
        cfg->language_hint = view_from_buf(lang_buf);
    }
}

typedef struct {
    napi_env env;
    wp_uv_reactor_t *uvr;
    napi_deferred deferred;
    napi_ref client_ref;
    napi_ref cancel_ref;
    napi_ref on_event_ref;
    uint8_t *audio_bytes;
    wp_cstr_buf_t lang_buf;
} audio_tx_req_t;

static void free_audio_tx_req(audio_tx_req_t *r) {
    if (!r) return;
    free(r->audio_bytes);
    free(r->lang_buf.data);
    if (r->uvr && !r->uvr->closing) {
        if (r->on_event_ref) napi_delete_reference(r->env, r->on_event_ref);
        if (r->cancel_ref) napi_delete_reference(r->env, r->cancel_ref);
        if (r->client_ref) napi_delete_reference(r->env, r->client_ref);
    }
    free(r);
}

static void on_audio_tx_event_direct(const wp_transcription_event_t *ev, void *userdata) {
    audio_tx_req_t *r = (audio_tx_req_t *)userdata;
    if (!ev || !r || !r->uvr || r->uvr->closing || !r->on_event_ref) return;
    napi_handle_scope scope = NULL;
    if (napi_open_handle_scope(r->env, &scope) == napi_ok) {
        napi_value global, cb, obj, ret;
        if (napi_get_global(r->env, &global) == napi_ok &&
            napi_get_reference_value(r->env, r->on_event_ref, &cb) == napi_ok) {
            obj = transcription_event_to_js(r->env, ev);
            if (napi_call_function(r->env, global, cb, 1, &obj, &ret) != napi_ok) {
                bool pending = false;
                napi_is_exception_pending(r->env, &pending);
                if (pending) {
                    napi_value exc;
                    napi_get_and_clear_last_exception(r->env, &exc);
                }
            }
        }
        napi_close_handle_scope(r->env, scope);
    }
}

static void on_audio_tx_done(
    wp_status_t status,
    wp_str_view_t result,
    const wp_error_t *err,
    void *userdata
) {
    audio_tx_req_t *r = (audio_tx_req_t *)userdata;
    if (r->uvr && !r->uvr->closing) {
        napi_handle_scope scope = NULL;
        if (napi_open_handle_scope(r->env, &scope) == napi_ok) {
            if (status != WP_OK) {
                napi_reject_deferred(r->env, r->deferred, make_wp_error_obj_const(r->env, status, err));
            } else {
                napi_value out;
                napi_create_string_utf8(
                    r->env, result.data ? result.data : "{}", result.len, &out
                );
                napi_resolve_deferred(r->env, r->deferred, out);
            }
            napi_close_handle_scope(r->env, scope);
        }
    }
    free_audio_tx_req(r);
}

static napi_value js_audio_transcribe_impl(napi_env env, napi_callback_info info, int streaming) {
    size_t argc = streaming ? 6 : 4;
    napi_value argv[6];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    wp_js_client_t *w = NULL;
    NAPI_CHECK(env, napi_get_value_external(env, argv[0], (void **)&w));

    wp_uv_reactor_t *uvr = (w && w->uvr && !w->uvr->closing) ? w->uvr : get_or_create_uv_reactor(env);
    if (!uvr) return NULL;

    audio_tx_req_t *r = (audio_tx_req_t *)calloc(1, sizeof(audio_tx_req_t));
    if (!r) {
        napi_throw_error(env, NULL, "Out of memory");
        return NULL;
    }
    r->env = env;
    r->uvr = uvr;

    size_t audio_len = 0;
    if (copy_bytes_val(env, argv[1], &r->audio_bytes, &audio_len) != 0) {
        free_audio_tx_req(r);
        napi_throw_type_error(env, NULL, "audioBytes must be a Buffer or Uint8Array");
        return NULL;
    }
    wp_audio_config_t cfg;
    if (argc >= 3) {
        parse_audio_cfg_obj(env, argv[2], &cfg, &r->lang_buf);
    } else {
        wp_audio_config_init(&cfg);
    }

    wp_cancel_token_t *cancel = NULL;
    size_t cancel_idx = streaming ? 4u : 3u;
    if (argc > cancel_idx) {
        napi_valuetype ct = napi_undefined;
        napi_typeof(env, argv[cancel_idx], &ct);
        if (ct == napi_external) {
            wp_js_cancel_t *cw = NULL;
            if (napi_get_value_external(env, argv[cancel_idx], (void **)&cw) == napi_ok && cw) {
                cancel = cw->handle;
                napi_create_reference(env, argv[cancel_idx], 1, &r->cancel_ref);
            }
        }
    }
    if (streaming && argc >= 4) {
        napi_valuetype ft = napi_undefined;
        napi_typeof(env, argv[3], &ft);
        if (ft == napi_function) {
            napi_create_reference(env, argv[3], 1, &r->on_event_ref);
        }
    }
    napi_create_reference(env, argv[0], 1, &r->client_ref);

    napi_value promise;
    NAPI_CHECK(env, napi_create_promise(env, &r->deferred, &promise));

    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc;
    if (streaming) {
        rc = wp_audio_transcribe_stream_async(
            w->handle,
            uvr->reactor,
            r->audio_bytes,
            audio_len,
            &cfg,
            r->on_event_ref ? on_audio_tx_event_direct : NULL,
            r,
            cancel,
            on_audio_tx_done,
            r,
            &err
        );
    } else {
        rc = wp_audio_transcribe_async(
            w->handle,
            uvr->reactor,
            r->audio_bytes,
            audio_len,
            &cfg,
            cancel,
            on_audio_tx_done,
            r,
            &err
        );
    }
    if (rc != WP_OK) {
        napi_reject_deferred(env, r->deferred, make_wp_error_obj(env, rc, &err));
        free_audio_tx_req(r);
    }
    return promise;
}

static napi_value js_audio_transcribe(napi_env env, napi_callback_info info) {
    return js_audio_transcribe_impl(env, info, 0);
}

static napi_value js_audio_transcribe_stream(napi_env env, napi_callback_info info) {
    return js_audio_transcribe_impl(env, info, 1);
}

/* Live AudioStream */

typedef struct {
    wp_audio_stream_t *handle;
    napi_env env;
    wp_uv_reactor_t *uvr;
    napi_ref client_ref;
    napi_ref cancel_ref;
    napi_ref on_event_ref;
    bool disposed;
} wp_js_audio_stream_t;

static void finalize_audio_stream(napi_env env, void *data, void *hint) {
    (void)hint;
    wp_js_audio_stream_t *as = (wp_js_audio_stream_t *)data;
    if (!as) return;
    as->disposed = true;
    if (as->handle) {
        wp_audio_stream_destroy(as->handle);
        as->handle = NULL;
    }
    if (as->uvr && !as->uvr->closing) {
        if (as->on_event_ref) napi_delete_reference(env, as->on_event_ref);
        if (as->cancel_ref) napi_delete_reference(env, as->cancel_ref);
        if (as->client_ref) napi_delete_reference(env, as->client_ref);
    }
    as->on_event_ref = NULL;
    as->cancel_ref = NULL;
    as->client_ref = NULL;
    free(as);
}

static void on_live_audio_event_direct(const wp_transcription_event_t *ev, void *userdata) {
    wp_js_audio_stream_t *as = (wp_js_audio_stream_t *)userdata;
    if (!ev || !as || as->disposed || !as->uvr || as->uvr->closing || !as->on_event_ref) return;
    napi_handle_scope scope = NULL;
    if (napi_open_handle_scope(as->env, &scope) == napi_ok) {
        napi_value global, cb, obj, ret;
        if (napi_get_global(as->env, &global) == napi_ok &&
            napi_get_reference_value(as->env, as->on_event_ref, &cb) == napi_ok) {
            obj = transcription_event_to_js(as->env, ev);
            if (napi_call_function(as->env, global, cb, 1, &obj, &ret) != napi_ok) {
                bool pending = false;
                napi_is_exception_pending(as->env, &pending);
                if (pending) {
                    napi_value exc;
                    napi_get_and_clear_last_exception(as->env, &exc);
                }
            }
        }
        napi_close_handle_scope(as->env, scope);
    }
}

typedef struct {
    wp_js_audio_stream_t *as;
    wp_cstr_buf_t lang_buf;
    napi_deferred deferred;
} open_audio_req_t;

static void on_audio_open_done(
    wp_status_t status,
    wp_audio_stream_t *stream,
    const wp_error_t *err,
    void *userdata
) {
    open_audio_req_t *r = (open_audio_req_t *)userdata;
    wp_js_audio_stream_t *as = r->as;
    free(r->lang_buf.data);

    if (as->uvr && !as->uvr->closing) {
        napi_handle_scope scope = NULL;
        if (napi_open_handle_scope(as->env, &scope) == napi_ok) {
            if (status != WP_OK || !stream) {
                if (stream) wp_audio_stream_destroy(stream);
                napi_reject_deferred(
                    as->env, r->deferred, make_wp_error_obj_const(as->env, status != WP_OK ? status : WP_ERR_TRANSCRIPTION, err)
                );
                finalize_audio_stream(as->env, as, NULL);
            } else {
                as->handle = stream;
                napi_value ext;
                if (napi_create_external(as->env, as, finalize_audio_stream, NULL, &ext) != napi_ok) {
                    finalize_audio_stream(as->env, as, NULL);
                    napi_reject_deferred(
                        as->env, r->deferred, make_wp_error_obj_const(as->env, WP_ERR_INVALID_STATE, NULL)
                    );
                } else {
                    napi_resolve_deferred(as->env, r->deferred, ext);
                }
            }
            napi_close_handle_scope(as->env, scope);
        } else {
            if (stream) wp_audio_stream_destroy(stream);
            finalize_audio_stream(as->env, as, NULL);
        }
    } else {
        if (stream) wp_audio_stream_destroy(stream);
        finalize_audio_stream(as->env, as, NULL);
    }
    free(r);
}

static napi_value js_audio_open_stream(napi_env env, napi_callback_info info) {
    size_t argc = 4;
    napi_value argv[4];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    wp_js_client_t *w = NULL;
    NAPI_CHECK(env, napi_get_value_external(env, argv[0], (void **)&w));

    wp_uv_reactor_t *uvr = (w && w->uvr && !w->uvr->closing) ? w->uvr : get_or_create_uv_reactor(env);
    if (!uvr) return NULL;

    wp_js_audio_stream_t *as = (wp_js_audio_stream_t *)calloc(1, sizeof(wp_js_audio_stream_t));
    open_audio_req_t *r = (open_audio_req_t *)calloc(1, sizeof(open_audio_req_t));
    if (!as || !r) {
        free(as);
        free(r);
        napi_throw_error(env, NULL, "Out of memory");
        return NULL;
    }
    as->env = env;
    as->uvr = uvr;
    r->as = as;

    wp_audio_config_t cfg;
    parse_audio_cfg_obj(env, argv[1], &cfg, &r->lang_buf);
    napi_create_reference(env, argv[0], 1, &as->client_ref);
    if (argc >= 3) {
        napi_valuetype ft = napi_undefined;
        napi_typeof(env, argv[2], &ft);
        if (ft == napi_function) {
            napi_create_reference(env, argv[2], 1, &as->on_event_ref);
        }
    }
    wp_cancel_token_t *cancel = NULL;
    if (argc >= 4) {
        napi_valuetype ct = napi_undefined;
        napi_typeof(env, argv[3], &ct);
        if (ct == napi_external) {
            wp_js_cancel_t *cw = NULL;
            if (napi_get_value_external(env, argv[3], (void **)&cw) == napi_ok && cw) {
                cancel = cw->handle;
                napi_create_reference(env, argv[3], 1, &as->cancel_ref);
            }
        }
    }

    napi_value promise;
    NAPI_CHECK(env, napi_create_promise(env, &r->deferred, &promise));

    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = wp_audio_open_stream_async(
        w->handle,
        uvr->reactor,
        &cfg,
        as->on_event_ref ? on_live_audio_event_direct : NULL,
        as,
        cancel,
        on_audio_open_done,
        r,
        &err
    );
    if (rc != WP_OK) {
        napi_reject_deferred(env, r->deferred, make_wp_error_obj(env, rc, &err));
        free(r->lang_buf.data);
        finalize_audio_stream(env, as, NULL);
        free(r);
    }
    return promise;
}

typedef struct {
    napi_env env;
    wp_uv_reactor_t *uvr;
    napi_ref stream_ref;
    napi_deferred deferred;
    uint8_t *bytes;
} audio_stream_op_req_t;

static void free_audio_stream_op_req(audio_stream_op_req_t *r) {
    if (!r) return;
    free(r->bytes);
    if (r->uvr && !r->uvr->closing && r->stream_ref) {
        napi_delete_reference(r->env, r->stream_ref);
    }
    free(r);
}

static void on_audio_stream_status_done(wp_status_t status, const wp_error_t *err, void *userdata) {
    audio_stream_op_req_t *r = (audio_stream_op_req_t *)userdata;
    if (r->uvr && !r->uvr->closing) {
        napi_handle_scope scope = NULL;
        if (napi_open_handle_scope(r->env, &scope) == napi_ok) {
            if (status != WP_OK) {
                napi_reject_deferred(r->env, r->deferred, make_wp_error_obj_const(r->env, status, err));
            } else {
                napi_value undef;
                napi_get_undefined(r->env, &undef);
                napi_resolve_deferred(r->env, r->deferred, undef);
            }
            napi_close_handle_scope(r->env, scope);
        }
    }
    free_audio_stream_op_req(r);
}

static void on_audio_stream_finish_done(
    wp_status_t status,
    wp_str_view_t result,
    const wp_error_t *err,
    void *userdata
) {
    audio_stream_op_req_t *r = (audio_stream_op_req_t *)userdata;
    if (r->uvr && !r->uvr->closing) {
        napi_handle_scope scope = NULL;
        if (napi_open_handle_scope(r->env, &scope) == napi_ok) {
            if (status != WP_OK) {
                napi_reject_deferred(r->env, r->deferred, make_wp_error_obj_const(r->env, status, err));
            } else {
                napi_value out;
                napi_create_string_utf8(
                    r->env, result.data ? result.data : "{}", result.len, &out
                );
                napi_resolve_deferred(r->env, r->deferred, out);
            }
            napi_close_handle_scope(r->env, scope);
        }
    }
    free_audio_stream_op_req(r);
}

static napi_value js_audio_stream_push(napi_env env, napi_callback_info info) {
    size_t argc = 2;
    napi_value argv[2];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    wp_js_audio_stream_t *as = NULL;
    NAPI_CHECK(env, napi_get_value_external(env, argv[0], (void **)&as));

    audio_stream_op_req_t *r = (audio_stream_op_req_t *)calloc(1, sizeof(audio_stream_op_req_t));
    if (!r) {
        napi_throw_error(env, NULL, "Out of memory");
        return NULL;
    }
    r->env = env;
    r->uvr = as ? as->uvr : NULL;
    size_t len = 0;
    if (argc < 2 || copy_bytes_val(env, argv[1], &r->bytes, &len) != 0) {
        free_audio_stream_op_req(r);
        napi_throw_type_error(env, NULL, "chunk must be a Buffer or Uint8Array");
        return NULL;
    }
    napi_value promise;
    NAPI_CHECK(env, napi_create_promise(env, &r->deferred, &promise));
    napi_create_reference(env, argv[0], 1, &r->stream_ref);

    if (!as || !as->handle || !as->uvr || as->uvr->closing) {
        napi_reject_deferred(
            env, r->deferred, make_wp_error_obj_const(env, WP_ERR_INVALID_STATE, NULL)
        );
        free_audio_stream_op_req(r);
        return promise;
    }
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = wp_audio_stream_push_async(
        as->handle, as->uvr->reactor, r->bytes, len, on_audio_stream_status_done, r, &err
    );
    if (rc != WP_OK) {
        napi_reject_deferred(env, r->deferred, make_wp_error_obj(env, rc, &err));
        free_audio_stream_op_req(r);
    }
    return promise;
}

static napi_value js_audio_stream_finish(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    wp_js_audio_stream_t *as = NULL;
    NAPI_CHECK(env, napi_get_value_external(env, argv[0], (void **)&as));

    audio_stream_op_req_t *r = (audio_stream_op_req_t *)calloc(1, sizeof(audio_stream_op_req_t));
    if (!r) {
        napi_throw_error(env, NULL, "Out of memory");
        return NULL;
    }
    r->env = env;
    r->uvr = as ? as->uvr : NULL;
    napi_value promise;
    NAPI_CHECK(env, napi_create_promise(env, &r->deferred, &promise));
    napi_create_reference(env, argv[0], 1, &r->stream_ref);

    if (!as || !as->handle || !as->uvr || as->uvr->closing) {
        napi_reject_deferred(
            env, r->deferred, make_wp_error_obj_const(env, WP_ERR_INVALID_STATE, NULL)
        );
        free_audio_stream_op_req(r);
        return promise;
    }
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = wp_audio_stream_finish_async(
        as->handle, as->uvr->reactor, on_audio_stream_finish_done, r, &err
    );
    if (rc != WP_OK) {
        napi_reject_deferred(env, r->deferred, make_wp_error_obj(env, rc, &err));
        free_audio_stream_op_req(r);
    }
    return promise;
}

static napi_value js_audio_stream_cancel(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    wp_js_audio_stream_t *as = NULL;
    NAPI_CHECK(env, napi_get_value_external(env, argv[0], (void **)&as));

    audio_stream_op_req_t *r = (audio_stream_op_req_t *)calloc(1, sizeof(audio_stream_op_req_t));
    if (!r) {
        napi_throw_error(env, NULL, "Out of memory");
        return NULL;
    }
    r->env = env;
    r->uvr = as ? as->uvr : NULL;
    napi_value promise;
    NAPI_CHECK(env, napi_create_promise(env, &r->deferred, &promise));
    napi_create_reference(env, argv[0], 1, &r->stream_ref);

    if (!as || !as->handle || !as->uvr || as->uvr->closing) {
        napi_reject_deferred(
            env, r->deferred, make_wp_error_obj_const(env, WP_ERR_INVALID_STATE, NULL)
        );
        free_audio_stream_op_req(r);
        return promise;
    }
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = wp_audio_stream_cancel_async(
        as->handle, as->uvr->reactor, on_audio_stream_status_done, r, &err
    );
    if (rc != WP_OK) {
        napi_reject_deferred(env, r->deferred, make_wp_error_obj(env, rc, &err));
        free_audio_stream_op_req(r);
    }
    return promise;
}

/* ============================================================================
 * SentinelRuntime
 * ============================================================================ */

typedef struct {
    wp_sentinel_runtime_t *handle;
} wp_js_sentinel_t;

static void finalize_sentinel(napi_env env, void *data, void *hint) {
    (void)env;
    (void)hint;
    wp_js_sentinel_t *w = (wp_js_sentinel_t *)data;
    if (w) {
        if (w->handle) wp_sentinel_runtime_destroy(w->handle);
        free(w);
    }
}

static napi_value js_sentinel_create(napi_env env, napi_callback_info info) {
    (void)info;
    wp_sentinel_runtime_t *rt = NULL;
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = wp_sentinel_runtime_create(&rt, &err);
    if (rc != WP_OK) return throw_wp_error(env, rc, &err);
    wp_error_reset(&err);
    wp_js_sentinel_t *w = (wp_js_sentinel_t *)calloc(1, sizeof(wp_js_sentinel_t));
    if (!w) {
        wp_sentinel_runtime_destroy(rt);
        napi_throw_error(env, NULL, "Out of memory");
        return NULL;
    }
    w->handle = rt;
    napi_value out;
    NAPI_CHECK(env, napi_create_external(env, w, finalize_sentinel, NULL, &out));
    return out;
}

static napi_value js_sentinel_build_req_token(napi_env env, napi_callback_info info) {
    size_t argc = 4;
    napi_value argv[4];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    wp_js_sentinel_t *w = NULL;
    NAPI_CHECK(env, napi_get_value_external(env, argv[0], (void **)&w));
    wp_cstr_buf_t persona = {NULL, 0}, flow = {NULL, 0}, ua = {NULL, 0};
    if ((argc >= 2 && copy_utf8_arg(env, argv[1], &persona) != 0) ||
        (argc >= 3 && copy_utf8_arg(env, argv[2], &flow) != 0) ||
        (argc >= 4 && copy_utf8_arg(env, argv[3], &ua) != 0)) {
        free(persona.data);
        free(flow.data);
        free(ua.data);
        napi_throw_type_error(env, NULL, "Expected string arguments");
        return NULL;
    }
    wp_owned_str_t out;
    memset(&out, 0, sizeof(out));
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = wp_sentinel_runtime_build_requirement_token(
        w->handle, view_from_buf(&persona), view_from_buf(&flow), view_from_buf(&ua), &out, &err
    );
    free(persona.data);
    free(flow.data);
    free(ua.data);
    if (rc != WP_OK) {
        wp_owned_str_free(&out);
        return throw_wp_error(env, rc, &err);
    }
    wp_error_reset(&err);
    return owned_str_to_js(env, &out);
}

static napi_value js_sentinel_solve_challenge(napi_env env, napi_callback_info info) {
    size_t argc = 4;
    napi_value argv[4];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    wp_js_sentinel_t *w = NULL;
    NAPI_CHECK(env, napi_get_value_external(env, argv[0], (void **)&w));
    wp_cstr_buf_t req = {NULL, 0}, ua = {NULL, 0}, cached = {NULL, 0};
    if ((argc >= 2 && copy_utf8_arg(env, argv[1], &req) != 0) ||
        (argc >= 3 && copy_utf8_arg(env, argv[2], &ua) != 0) ||
        (argc >= 4 && copy_utf8_arg(env, argv[3], &cached) != 0)) {
        free(req.data);
        free(ua.data);
        free(cached.data);
        napi_throw_type_error(env, NULL, "Expected string arguments");
        return NULL;
    }
    wp_owned_str_t out;
    memset(&out, 0, sizeof(out));
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = wp_sentinel_runtime_solve_challenge(
        w->handle, view_from_buf(&req), view_from_buf(&ua), view_from_buf(&cached), &out, &err
    );
    free(req.data);
    free(ua.data);
    free(cached.data);
    if (rc != WP_OK) {
        wp_owned_str_free(&out);
        return throw_wp_error(env, rc, &err);
    }
    wp_error_reset(&err);
    napi_value js_out;
    napi_create_string_utf8(env, out.data ? out.data : "{}", out.len, &js_out);
    wp_owned_str_free(&out);
    return js_out;
}

static napi_value js_sentinel_clear(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value arg;
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, &arg, NULL, NULL));
    wp_js_sentinel_t *w = NULL;
    NAPI_CHECK(env, napi_get_value_external(env, arg, (void **)&w));
    wp_sentinel_runtime_clear(w->handle);
    napi_value undef;
    napi_get_undefined(env, &undef);
    return undef;
}

static napi_value init_module(napi_env env, napi_value exports) {
    const uint32_t loaded = wp_abi_version();
    if (!wp_abi_is_compatible(loaded)) {
        napi_throw_error(env, "WP_ERR_ABI_MISMATCH", "Incompatible WebAI Provider core ABI");
        return NULL;
    }
    napi_property_descriptor props[] = {
        {"abiVersion", NULL, js_abi_version, NULL, NULL, NULL, napi_default, NULL},
        {"versionString", NULL, js_version_string, NULL, NULL, NULL, napi_default, NULL},
        {"statusCodeName", NULL, js_status_code_name, NULL, NULL, NULL, napi_default, NULL},
        {"parseProvider", NULL, js_parse_provider, NULL, NULL, NULL, napi_default, NULL},
        {"providerName", NULL, js_provider_name, NULL, NULL, NULL, napi_default, NULL},
        {"cookiePolicyInfo", NULL, js_cookie_policy_info, NULL, NULL, NULL, napi_default, NULL},
        {"cookiePolicyValidate", NULL, js_cookie_policy_validate, NULL, NULL, NULL, napi_default, NULL},
        {"parseRetryAfterMs", NULL, js_parse_retry_after_ms, NULL, NULL, NULL, napi_default, NULL},
        {"lz4Compress", NULL, js_lz4_compress, NULL, NULL, NULL, napi_default, NULL},
        {"lz4Decompress", NULL, js_lz4_decompress, NULL, NULL, NULL, napi_default, NULL},
        {"sentinelFnv1aUtf8", NULL, js_sentinel_fnv1a_utf8, NULL, NULL, NULL, napi_default, NULL},
        {"audioInspect", NULL, js_audio_inspect, NULL, NULL, NULL, napi_default, NULL},
        {"audioValidate", NULL, js_audio_validate, NULL, NULL, NULL, napi_default, NULL},
        {"markdownScanLinks", NULL, js_markdown_scan_links, NULL, NULL, NULL, napi_default, NULL},
        {"detailsExtractSources", NULL, js_details_extract_sources, NULL, NULL, NULL, napi_default, NULL},
        {"detailsExtractArtifacts", NULL, js_details_extract_artifacts, NULL, NULL, NULL, napi_default, NULL},
        {"detailsExtractFileReferences", NULL, js_details_extract_file_references, NULL, NULL, NULL, napi_default, NULL},
        {"modelsSearch", NULL, js_models_search, NULL, NULL, NULL, napi_default, NULL},
        {"modelsResolveSelection", NULL, js_models_resolve_selection, NULL, NULL, NULL, napi_default, NULL},
        {"queryItemsJson", NULL, js_query_items_json, NULL, NULL, NULL, napi_default, NULL},
        {"runtimeCreate", NULL, js_runtime_create, NULL, NULL, NULL, napi_default, NULL},
        {"storeCreateMemory", NULL, js_store_create_memory, NULL, NULL, NULL, napi_default, NULL},
        {"storeCreateFile", NULL, js_store_create_file, NULL, NULL, NULL, napi_default, NULL},
        {"storeSave", NULL, js_store_save, NULL, NULL, NULL, napi_default, NULL},
        {"storeLoad", NULL, js_store_load, NULL, NULL, NULL, napi_default, NULL},
        {"storeDelete", NULL, js_store_delete, NULL, NULL, NULL, napi_default, NULL},
        {"storeListKeys", NULL, js_store_list_keys, NULL, NULL, NULL, napi_default, NULL},
        {"cancelCreate", NULL, js_cancel_create, NULL, NULL, NULL, napi_default, NULL},
        {"cancelChild", NULL, js_cancel_child, NULL, NULL, NULL, napi_default, NULL},
        {"cancelTrigger", NULL, js_cancel_cancel, NULL, NULL, NULL, napi_default, NULL},
        {"cancelIsCancelled", NULL, js_cancel_is_cancelled, NULL, NULL, NULL, napi_default, NULL},
        {"accountCreate", NULL, js_account_create, NULL, NULL, NULL, napi_default, NULL},
        {"accountFingerprint", NULL, js_account_fingerprint, NULL, NULL, NULL, napi_default, NULL},
        {"accountInfo", NULL, js_account_info, NULL, NULL, NULL, napi_default, NULL},
        {"sseCreate", NULL, js_sse_create, NULL, NULL, NULL, napi_default, NULL},
        {"sseFeed", NULL, js_sse_feed, NULL, NULL, NULL, napi_default, NULL},
        {"jspbCreate", NULL, js_jspb_create, NULL, NULL, NULL, napi_default, NULL},
        {"jspbFeed", NULL, js_jspb_feed, NULL, NULL, NULL, napi_default, NULL},
        {"clientCreate", NULL, js_client_create, NULL, NULL, NULL, napi_default, NULL},
        {"clientSyncInfo", NULL, js_client_sync_info, NULL, NULL, NULL, napi_default, NULL},
        {"clientAsyncCall", NULL, js_client_async_call, NULL, NULL, NULL, napi_default, NULL},
        {"streamAckBatch", NULL, js_stream_ack, NULL, NULL, NULL, napi_default, NULL},
        {"clientSendStream", NULL, js_client_send_stream, NULL, NULL, NULL, napi_default, NULL},
        {"opCreate", NULL, js_op_create, NULL, NULL, NULL, napi_default, NULL},
        {"opStart", NULL, js_op_start, NULL, NULL, NULL, napi_default, NULL},
        {"opRegisterObserver", NULL, js_op_register_observer, NULL, NULL, NULL, napi_default, NULL},
        {"opUnregisterObserver", NULL, js_op_unregister_observer, NULL, NULL, NULL, napi_default, NULL},
        {"opPollEvents", NULL, js_op_poll_events, NULL, NULL, NULL, napi_default, NULL},
        {"opAckEvents", NULL, js_op_ack_events, NULL, NULL, NULL, napi_default, NULL},
        {"opSubscribeNotify", NULL, js_op_subscribe_notify, NULL, NULL, NULL, napi_default, NULL},
        {"opUnsubscribeNotify", NULL, js_op_unsubscribe_notify, NULL, NULL, NULL, napi_default, NULL},
        {"opSnapshotResponse", NULL, js_op_snapshot_response, NULL, NULL, NULL, napi_default, NULL},
        {"opCancel", NULL, js_op_cancel, NULL, NULL, NULL, napi_default, NULL},
        {"opState", NULL, js_op_state, NULL, NULL, NULL, napi_default, NULL},
        {"opIsDone", NULL, js_op_is_done, NULL, NULL, NULL, napi_default, NULL},
        {"opError", NULL, js_op_error, NULL, NULL, NULL, napi_default, NULL},
        {"opTiming", NULL, js_op_timing, NULL, NULL, NULL, napi_default, NULL},
        {"opDestroy", NULL, js_op_destroy, NULL, NULL, NULL, napi_default, NULL},
        {"audioOpenStream", NULL, js_audio_open_stream, NULL, NULL, NULL, napi_default, NULL},
        {"audioStreamPush", NULL, js_audio_stream_push, NULL, NULL, NULL, napi_default, NULL},
        {"audioStreamFinish", NULL, js_audio_stream_finish, NULL, NULL, NULL, napi_default, NULL},
        {"audioStreamCancel", NULL, js_audio_stream_cancel, NULL, NULL, NULL, napi_default, NULL},
        {"audioTranscribe", NULL, js_audio_transcribe, NULL, NULL, NULL, napi_default, NULL},
        {"audioTranscribeStream", NULL, js_audio_transcribe_stream, NULL, NULL, NULL, napi_default, NULL},
        {"sentinelCreate", NULL, js_sentinel_create, NULL, NULL, NULL, napi_default, NULL},
        {"sentinelBuildRequirementToken", NULL, js_sentinel_build_req_token, NULL, NULL, NULL, napi_default, NULL},
        {"sentinelSolveChallenge", NULL, js_sentinel_solve_challenge, NULL, NULL, NULL, napi_default, NULL},
        {"sentinelClear", NULL, js_sentinel_clear, NULL, NULL, NULL, napi_default, NULL},
    };
    NAPI_CHECK(
        env, napi_define_properties(env, exports, sizeof(props) / sizeof(props[0]), props)
    );
    napi_value ack_size;
    NAPI_CHECK(env, napi_create_uint32(env, STREAM_ACK_BATCH, &ack_size));
    NAPI_CHECK(env, napi_set_named_property(env, exports, "streamAckSize", ack_size));
    return exports;
}

NAPI_MODULE(NODE_GYP_MODULE_NAME, init_module)
