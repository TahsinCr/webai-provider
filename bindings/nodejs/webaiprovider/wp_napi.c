#include <node_api.h>

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "webaiprovider/webaiprovider.h"

#define NAPI_CHECK(env, expr)                                                       \
    do {                                                                            \
        if ((expr) != napi_ok) {                                                    \
            napi_throw_error((env), NULL, "N-API call failed: " #expr);             \
            return NULL;                                                            \
        }                                                                           \
    } while (0)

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
    v.data = (b->data && b->len > 0) ? b->data : NULL;
    v.len = b->len;
    return v;
}

static napi_value make_wp_error_obj(napi_env env, wp_status_t fallback_status, wp_error_t *err) {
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

    if (err) wp_error_reset(err);
    return err_obj;
}

static napi_value throw_wp_error(napi_env env, wp_status_t fallback_status, wp_error_t *err) {
    napi_value e = make_wp_error_obj(env, fallback_status, err);
    napi_throw(env, e);
    return NULL;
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

/* --- Sync utilities --- */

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
    NAPI_CHECK(env, napi_create_string_utf8(env, wp_status_code_name((wp_status_t)st), NAPI_AUTO_LENGTH, &out));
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
    NAPI_CHECK(env, napi_create_string_utf8(env, wp_provider_type_name((wp_provider_type_t)p), NAPI_AUTO_LENGTH, &out));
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

/* --- Native Object Handles (Runtime, CancelToken, Account, SseDecoder, JspbDecoder, Client) --- */

typedef struct {
    wp_runtime_t *handle;
} wp_js_runtime_t;

typedef struct {
    wp_cancel_token_t *handle;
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
    napi_ref runtime_ref;
    napi_ref account_ref;
} wp_js_client_t;

static napi_ref g_cancel_ctor_ref = NULL;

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
    (void)g_cancel_ctor_ref;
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
    if (napi_create_string_utf8(c->env, json_payload.data ? json_payload.data : "", json_payload.len, &v) != napi_ok) {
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

/* --- Client + Libuv Async Work --- */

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

    wp_js_client_t *w = (wp_js_client_t *)calloc(1, sizeof(wp_js_client_t));
    w->handle = cli;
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
    ASYNC_PROJECTS_ATT_DELETE
} client_async_op_t;

typedef struct {
    client_async_op_t op;
    wp_client_t *client;
    napi_ref client_ref;
    wp_cstr_buf_t s1;
    wp_cstr_buf_t s2;
    wp_cstr_buf_t s3;
    uint8_t *in_bytes;
    size_t in_bytes_len;
    uint32_t u32;
    uint8_t flag;
    int returns_str;
    int returns_download;
    wp_owned_str_t out_str;
    wp_owned_bytes_t out_bytes;
    wp_status_t status;
    wp_error_t err;
    napi_deferred deferred;
    napi_async_work work;
} client_async_req_t;

static void exec_client_async(napi_env env, void *data) {
    (void)env;
    client_async_req_t *r = (client_async_req_t *)data;
    switch (r->op) {
        case ASYNC_OPEN:
            r->status = wp_client_open(r->client, &r->err);
            break;
        case ASYNC_CLOSE:
            r->status = wp_client_close(r->client, &r->err);
            break;
        case ASYNC_MODELS_LIST:
            r->status = wp_models_list(r->client, r->flag, &r->out_str, &r->err);
            break;
        case ASYNC_CHATS_LIST_PAGE:
            r->status = wp_chats_list_page(r->client, view_from_buf(&r->s1), r->u32, &r->out_str, &r->err);
            break;
        case ASYNC_CHATS_GET:
            r->status = wp_chats_get(r->client, view_from_buf(&r->s1), &r->out_str, &r->err);
            break;
        case ASYNC_CHATS_RENAME:
            r->status = wp_chats_rename(
                r->client, view_from_buf(&r->s1), view_from_buf(&r->s2), &r->err
            );
            break;
        case ASYNC_CHATS_DELETE:
            r->status = wp_chats_delete(r->client, view_from_buf(&r->s1), &r->err);
            break;
        case ASYNC_CHATS_BRANCH:
            r->status = wp_chats_branch(
                r->client, view_from_buf(&r->s1), view_from_buf(&r->s2), &r->out_str, &r->err
            );
            break;
        case ASYNC_PROJECTS_LIST_PAGE:
            r->status = wp_projects_list_page(
                r->client, view_from_buf(&r->s1), r->u32, &r->out_str, &r->err
            );
            break;
        case ASYNC_AUDIO_LIMITS:
            r->status = wp_audio_limits(r->client, &r->out_str, &r->err);
            break;
        case ASYNC_RESEARCH_CANCEL:
            r->status = wp_research_cancel(r->client, view_from_buf(&r->s1), &r->err);
            break;
        case ASYNC_CHATS_MOVE_TO_PROJECT:
            r->status = wp_chats_move_to_project(
                r->client, view_from_buf(&r->s1), view_from_buf(&r->s2), &r->err
            );
            break;
        case ASYNC_CHATS_DOWNLOAD_RESOURCE:
            r->status = wp_chats_download_resource(
                r->client,
                view_from_buf(&r->s1),
                view_from_buf(&r->s2),
                &r->out_bytes,
                &r->out_str,
                &r->err
            );
            break;
        case ASYNC_PROJECTS_GET:
            r->status = wp_projects_get(r->client, view_from_buf(&r->s1), &r->out_str, &r->err);
            break;
        case ASYNC_PROJECTS_CREATE:
            r->status = wp_projects_create(
                r->client, view_from_buf(&r->s1), view_from_buf(&r->s2), &r->out_str, &r->err
            );
            break;
        case ASYNC_PROJECTS_UPDATE:
            r->status = wp_projects_update(
                r->client,
                view_from_buf(&r->s1),
                view_from_buf(&r->s2),
                view_from_buf(&r->s3),
                &r->out_str,
                &r->err
            );
            break;
        case ASYNC_PROJECTS_DELETE:
            r->status = wp_projects_delete(r->client, view_from_buf(&r->s1), &r->err);
            break;
        case ASYNC_PROJECTS_ATT_LIST:
            r->status = wp_projects_attachments_list(
                r->client, view_from_buf(&r->s1), &r->out_str, &r->err
            );
            break;
        case ASYNC_PROJECTS_ATT_UPLOAD: {
            wp_bytes_view_t bv = {r->in_bytes, r->in_bytes_len};
            r->status = wp_projects_attachments_upload(
                r->client,
                view_from_buf(&r->s1),
                view_from_buf(&r->s2),
                view_from_buf(&r->s3),
                bv,
                &r->out_str,
                &r->err
            );
            break;
        }
        case ASYNC_PROJECTS_ATT_DELETE:
            r->status = wp_projects_attachments_delete(
                r->client, view_from_buf(&r->s1), view_from_buf(&r->s2), &r->err
            );
            break;
    }
}

static void done_client_async(napi_env env, napi_status st, void *data) {
    client_async_req_t *r = (client_async_req_t *)data;
    if (st != napi_ok) r->status = st == napi_cancelled ? WP_ERR_CANCELLED : WP_ERR_INVALID_STATE;
    if (r->status != WP_OK) {
        wp_owned_str_free(&r->out_str);
        wp_owned_bytes_free(&r->out_bytes);
        napi_reject_deferred(env, r->deferred, make_wp_error_obj(env, r->status, &r->err));
    } else if (r->returns_download) {
        napi_value obj, buf, mime;
        napi_create_object(env, &obj);
        void *copied = NULL;
        napi_create_buffer_copy(
            env,
            r->out_bytes.len,
            r->out_bytes.data ? (const void *)r->out_bytes.data : (const void *)"",
            &copied,
            &buf
        );
        napi_create_string_utf8(
            env, r->out_str.data ? r->out_str.data : "", r->out_str.len, &mime
        );
        napi_set_named_property(env, obj, "bytes", buf);
        napi_set_named_property(env, obj, "mimeType", mime);
        wp_owned_bytes_free(&r->out_bytes);
        wp_owned_str_free(&r->out_str);
        wp_error_reset(&r->err);
        napi_resolve_deferred(env, r->deferred, obj);
    } else if (r->returns_str) {
        napi_value out;
        napi_create_string_utf8(
            env, r->out_str.data ? r->out_str.data : "", r->out_str.len, &out
        );
        wp_owned_str_free(&r->out_str);
        wp_error_reset(&r->err);
        napi_resolve_deferred(env, r->deferred, out);
    } else {
        wp_error_reset(&r->err);
        napi_value undef;
        napi_get_undefined(env, &undef);
        napi_resolve_deferred(env, r->deferred, undef);
    }
    free(r->s1.data);
    free(r->s2.data);
    free(r->s3.data);
    free(r->in_bytes);
    if (r->client_ref) napi_delete_reference(env, r->client_ref);
    if (r->work) napi_delete_async_work(env, r->work);
    free(r);
}

static napi_value js_client_async_call(napi_env env, napi_callback_info info) {
    size_t argc = 8;
    napi_value argv[8];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));

    wp_js_client_t *w = NULL;
    NAPI_CHECK(env, napi_get_value_external(env, argv[0], (void **)&w));
    int32_t op_i = 0;
    NAPI_CHECK(env, napi_get_value_int32(env, argv[1], &op_i));

    client_async_req_t *r = (client_async_req_t *)calloc(1, sizeof(client_async_req_t));
    if (!r) {
        napi_throw_error(env, NULL, "Out of memory");
        return NULL;
    }
    r->op = (client_async_op_t)op_i;
    r->client = w->handle;
    wp_error_init(&r->err);
    r->returns_download = (r->op == ASYNC_CHATS_DOWNLOAD_RESOURCE);
    r->returns_str = (r->op == ASYNC_MODELS_LIST || r->op == ASYNC_CHATS_LIST_PAGE ||
                      r->op == ASYNC_CHATS_GET || r->op == ASYNC_CHATS_BRANCH ||
                      r->op == ASYNC_PROJECTS_LIST_PAGE || r->op == ASYNC_AUDIO_LIMITS ||
                      r->op == ASYNC_PROJECTS_GET || r->op == ASYNC_PROJECTS_CREATE ||
                      r->op == ASYNC_PROJECTS_UPDATE || r->op == ASYNC_PROJECTS_ATT_LIST ||
                      r->op == ASYNC_PROJECTS_ATT_UPLOAD);

    if (argc >= 3) {
        napi_valuetype t;
        napi_typeof(env, argv[2], &t);
        if (t == napi_string && copy_utf8_arg(env, argv[2], &r->s1) != 0) {
            free(r);
            return NULL;
        }
    }
    if (argc >= 4) {
        napi_valuetype t;
        napi_typeof(env, argv[3], &t);
        if (t == napi_string && copy_utf8_arg(env, argv[3], &r->s2) != 0) {
            free(r->s1.data);
            free(r);
            return NULL;
        }
    }
    if (argc >= 5) {
        napi_valuetype t;
        napi_typeof(env, argv[4], &t);
        if (t == napi_number) napi_get_value_uint32(env, argv[4], &r->u32);
    }
    if (argc >= 6) {
        napi_valuetype t;
        napi_typeof(env, argv[5], &t);
        if (t == napi_boolean) {
            bool b = false;
            napi_get_value_bool(env, argv[5], &b);
            r->flag = b ? 1u : 0u;
        }
    }
    if (argc >= 7) {
        napi_valuetype t;
        napi_typeof(env, argv[6], &t);
        if (t == napi_string && copy_utf8_arg(env, argv[6], &r->s3) != 0) {
            free(r->s1.data);
            free(r->s2.data);
            free(r);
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
                free(r->s1.data);
                free(r->s2.data);
                free(r->s3.data);
                free(r);
                napi_throw_error(env, NULL, "Out of memory");
                return NULL;
            }
            memcpy(r->in_bytes, src, slen);
            r->in_bytes_len = slen;
        }
    }

    napi_value promise, res_name;
    if (napi_create_promise(env, &r->deferred, &promise) != napi_ok) {
        free(r->s1.data);
        free(r->s2.data);
        free(r->s3.data);
        free(r->in_bytes);
        free(r);
        napi_throw_error(env, NULL, "Could not create request promise");
        return NULL;
    }
    if (napi_create_reference(env, argv[0], 1, &r->client_ref) != napi_ok ||
        napi_create_string_utf8(env, "wp_client_async", NAPI_AUTO_LENGTH, &res_name) != napi_ok ||
        napi_create_async_work(env, NULL, res_name, exec_client_async, done_client_async, r, &r->work) != napi_ok ||
        napi_queue_async_work(env, r->work) != napi_ok) {
        done_client_async(env, napi_generic_failure, r);
    }
    return promise;
}

/* --- Streaming via Threadsafe Function --- */

typedef struct {
    wp_stream_event_kind_t kind;
    wp_operation_state_t operation_state;
    wp_research_status_t research_status;
    size_t part_id_len;
    size_t text_len;
    size_t meta_len;
    char data[];
} stream_msg_t;

typedef struct {
    wp_client_t *client;
    wp_cancel_token_t *cancel;
    napi_ref client_ref;
    napi_ref cancel_ref;
    wp_cstr_buf_t prompt;
    wp_cstr_buf_t chat_id;
    wp_cstr_buf_t model;
    wp_cstr_buf_t effort;
    wp_cstr_buf_t target_message_id;
    wp_tool_kind_t tool;
    wp_message_action_t action;
    uint8_t temporary;
    wp_timing_snapshot_t timing;
    wp_status_t status;
    wp_error_t err;
    napi_deferred deferred;
    napi_async_work work;
    napi_threadsafe_function tsfn;
    bool stopped;
    int pending_callbacks;
} stream_req_t;

static void free_stream_request(napi_env env, stream_req_t *sr) {
    free(sr->prompt.data);
    free(sr->chat_id.data);
    free(sr->model.data);
    free(sr->effort.data);
    free(sr->target_message_id.data);
    if (sr->cancel_ref) napi_delete_reference(env, sr->cancel_ref);
    if (sr->client_ref) napi_delete_reference(env, sr->client_ref);
    if (sr->work) napi_delete_async_work(env, sr->work);
    free(sr);
}

static void maybe_finish_stream(napi_env env, stream_req_t *sr) {
    sr->pending_callbacks -= 1;
    if (sr->pending_callbacks > 0) return;

    if (sr->stopped && sr->status == WP_OK) sr->status = WP_ERR_CANCELLED;
    if (sr->status != WP_OK) {
        napi_reject_deferred(env, sr->deferred, make_wp_error_obj(env, sr->status, &sr->err));
    } else {
        wp_error_reset(&sr->err);
        napi_value obj, v;
        napi_create_object(env, &obj);
        napi_create_double(env, sr->timing.dns_ms, &v);
        napi_set_named_property(env, obj, "dnsMs", v);
        napi_create_double(env, sr->timing.tcp_connect_ms, &v);
        napi_set_named_property(env, obj, "tcpConnectMs", v);
        napi_create_double(env, sr->timing.tls_connect_ms, &v);
        napi_set_named_property(env, obj, "tlsConnectMs", v);
        napi_create_double(env, sr->timing.ready_ms, &v);
        napi_set_named_property(env, obj, "readyMs", v);
        napi_create_double(env, sr->timing.first_byte_ms, &v);
        napi_set_named_property(env, obj, "firstByteMs", v);
        napi_create_double(env, sr->timing.response_wait_ms, &v);
        napi_set_named_property(env, obj, "responseWaitMs", v);
        napi_create_double(env, sr->timing.total_ms, &v);
        napi_set_named_property(env, obj, "totalMs", v);
        napi_create_int64(env, (int64_t)sr->timing.connections_reused, &v);
        napi_set_named_property(env, obj, "connectionsReused", v);
        napi_create_int64(env, (int64_t)sr->timing.connections_opened, &v);
        napi_set_named_property(env, obj, "connectionsOpened", v);
        napi_resolve_deferred(env, sr->deferred, obj);
    }

    free_stream_request(env, sr);
}

static void tsfn_finalize(napi_env env, void *finalize_data, void *finalize_hint) {
    (void)finalize_hint;
    stream_req_t *sr = (stream_req_t *)finalize_data;
    maybe_finish_stream(env, sr);
}

static void tsfn_call_js(napi_env env, napi_value js_cb, void *context, void *data) {
    stream_req_t *sr = (stream_req_t *)context;
    stream_msg_t *msg = (stream_msg_t *)data;
    if (!msg) return;

    if (env != NULL && js_cb != NULL && !sr->stopped) {
        napi_value global, obj, v, ret;
        napi_get_global(env, &global);
        napi_create_object(env, &obj);
        napi_create_int32(env, (int32_t)msg->kind, &v);
        napi_set_named_property(env, obj, "kind", v);
        napi_create_int32(env, (int32_t)msg->operation_state, &v);
        napi_set_named_property(env, obj, "operationState", v);
        napi_create_int32(env, (int32_t)msg->research_status, &v);
        napi_set_named_property(env, obj, "researchStatus", v);
        napi_create_string_utf8(env, msg->data, msg->part_id_len, &v);
        napi_set_named_property(env, obj, "partId", v);
        napi_create_string_utf8(env, msg->data + msg->part_id_len, msg->text_len, &v);
        napi_set_named_property(env, obj, "text", v);
        napi_create_string_utf8(env, msg->data + msg->part_id_len + msg->text_len, msg->meta_len, &v);
        napi_set_named_property(env, obj, "metadataJson", v);

        if (napi_call_function(env, global, js_cb, 1, &obj, &ret) != napi_ok) {
            sr->stopped = true;
        } else {
            napi_valuetype rt = napi_undefined;
            napi_typeof(env, ret, &rt);
            if (rt == napi_boolean) {
                bool b = true;
                napi_get_value_bool(env, ret, &b);
                if (!b) sr->stopped = true;
            }
        }
        if (sr->stopped) wp_cancel_token_cancel(sr->cancel);
    }

    free(msg);
}

static int on_worker_stream_event(const wp_stream_event_t *ev, void *userdata) {
    stream_req_t *sr = (stream_req_t *)userdata;
    if (wp_cancel_token_is_cancelled(sr->cancel)) return 1;

    size_t size = sizeof(stream_msg_t);
    if (ev->part_id.len > SIZE_MAX - size) return 1;
    size += ev->part_id.len;
    if (ev->text.len > SIZE_MAX - size) return 1;
    size += ev->text.len;
    if (ev->metadata_json.len > SIZE_MAX - size) return 1;
    size += ev->metadata_json.len;
    stream_msg_t *msg = (stream_msg_t *)malloc(size);
    if (!msg) return 1;
    msg->kind = ev->kind;
    msg->operation_state = ev->operation_state;
    msg->research_status = ev->research_status;
    msg->part_id_len = ev->part_id.len;
    msg->text_len = ev->text.len;
    msg->meta_len = ev->metadata_json.len;
    char *dst = msg->data;
    if (msg->part_id_len) memcpy(dst, ev->part_id.data, msg->part_id_len);
    dst += msg->part_id_len;
    if (msg->text_len) memcpy(dst, ev->text.data, msg->text_len);
    if (msg->meta_len) memcpy(dst + msg->text_len, ev->metadata_json.data, msg->meta_len);

    if (napi_call_threadsafe_function(sr->tsfn, msg, napi_tsfn_blocking) != napi_ok) {
        free(msg);
        return 1;
    }
    return 0;
}

static void exec_stream_async(napi_env env, void *data) {
    (void)env;
    stream_req_t *sr = (stream_req_t *)data;
    wp_chat_send_options_t opts;
    wp_chat_send_options_init(&opts);
    opts.prompt = view_from_buf(&sr->prompt);
    opts.chat_id = view_from_buf(&sr->chat_id);
    opts.model = view_from_buf(&sr->model);
    opts.effort = view_from_buf(&sr->effort);
    opts.tool = sr->tool;
    opts.temporary = sr->temporary;
    opts.cancel_token = sr->cancel;
    opts.action = sr->action;
    opts.target_message_id = view_from_buf(&sr->target_message_id);

    sr->status = wp_chats_send_stream(
        sr->client, &opts, on_worker_stream_event, sr, &sr->timing, &sr->err
    );
    napi_release_threadsafe_function(sr->tsfn, napi_tsfn_release);
}

static void done_stream_async(napi_env env, napi_status st, void *data) {
    stream_req_t *sr = (stream_req_t *)data;
    if (st == napi_cancelled) {
        // Cancellation before execution skips the worker's release.
        sr->status = WP_ERR_CANCELLED;
        napi_release_threadsafe_function(sr->tsfn, napi_tsfn_abort);
    }
    maybe_finish_stream(env, sr);
}

static napi_value js_client_send_stream(napi_env env, napi_callback_info info) {
    size_t argc = 11;
    napi_value argv[11];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));

    if (argc < 9) {
        napi_throw_type_error(env, NULL, "Expected normalized stream arguments");
        return NULL;
    }
    wp_js_client_t *w = NULL;
    wp_js_cancel_t *cw = NULL;
    int32_t tool;
    bool temporary;
    int32_t action = WP_ACTION_SEND;
    NAPI_CHECK(env, napi_get_value_external(env, argv[0], (void **)&w));
    NAPI_CHECK(env, napi_get_value_int32(env, argv[6], &tool));
    NAPI_CHECK(env, napi_get_value_bool(env, argv[7], &temporary));
    NAPI_CHECK(env, napi_get_value_external(env, argv[8], (void **)&cw));
    if (argc >= 10) {
        napi_valuetype t;
        napi_typeof(env, argv[9], &t);
        if (t == napi_number) napi_get_value_int32(env, argv[9], &action);
    }

    stream_req_t *sr = (stream_req_t *)calloc(1, sizeof(stream_req_t));
    if (!sr) {
        napi_throw_error(env, NULL, "Out of memory");
        return NULL;
    }
    sr->client = w->handle;
    sr->cancel = cw->handle;
    sr->tool = (wp_tool_kind_t)tool;
    sr->action = (wp_message_action_t)action;
    sr->temporary = temporary;
    sr->timing.struct_size = (uint32_t)sizeof(sr->timing);
    wp_error_init(&sr->err);
    napi_value promise, res_name;
    if (copy_utf8_arg(env, argv[1], &sr->prompt) != 0 ||
        copy_utf8_arg(env, argv[3], &sr->chat_id) != 0 ||
        copy_utf8_arg(env, argv[4], &sr->model) != 0 ||
        copy_utf8_arg(env, argv[5], &sr->effort) != 0 ||
        (argc >= 11 && copy_utf8_arg(env, argv[10], &sr->target_message_id) != 0) ||
        napi_create_promise(env, &sr->deferred, &promise) != napi_ok) {
        free_stream_request(env, sr);
        napi_throw_error(env, NULL, "Could not prepare stream arguments");
        return NULL;
    }

    sr->pending_callbacks = 1;
    if (napi_create_reference(env, argv[0], 1, &sr->client_ref) != napi_ok ||
        napi_create_reference(env, argv[8], 1, &sr->cancel_ref) != napi_ok ||
        napi_create_string_utf8(env, "wp_chats_send_stream", NAPI_AUTO_LENGTH, &res_name) != napi_ok ||
        napi_create_async_work(env, NULL, res_name, exec_stream_async, done_stream_async, sr, &sr->work) != napi_ok ||
        napi_create_threadsafe_function(
            env, argv[2], NULL, res_name, 64, 1, sr, tsfn_finalize, sr, tsfn_call_js, &sr->tsfn
        ) != napi_ok) {
        sr->status = WP_ERR_INVALID_STATE;
        maybe_finish_stream(env, sr);
    } else {
        sr->pending_callbacks++;
        if (napi_queue_async_work(env, sr->work) != napi_ok) {
            sr->status = WP_ERR_INVALID_STATE;
            napi_release_threadsafe_function(sr->tsfn, napi_tsfn_abort);
            maybe_finish_stream(env, sr);
        }
    }
    return promise;
}

static napi_value init_module(napi_env env, napi_value exports) {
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
        {"runtimeCreate", NULL, js_runtime_create, NULL, NULL, NULL, napi_default, NULL},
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
        {"clientSendStream", NULL, js_client_send_stream, NULL, NULL, NULL, napi_default, NULL},
    };
    NAPI_CHECK(
        env, napi_define_properties(env, exports, sizeof(props) / sizeof(props[0]), props)
    );
    return exports;
}

NAPI_MODULE(NODE_GYP_MODULE_NAME, init_module)
