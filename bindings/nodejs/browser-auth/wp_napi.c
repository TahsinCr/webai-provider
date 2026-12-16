#include <node_api.h>

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "webaiprovider/webaiprovider.h"
#include "webaiprovider/browser_auth.h"

#define NAPI_CHECK(env, expr)                                           \
    do {                                                                \
        if ((expr) != napi_ok) {                                        \
            napi_throw_error((env), NULL, "N-API call failed: " #expr); \
            return NULL;                                                \
        }                                                               \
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
    const char *msg_c = (err && err->message && err->message_len > 0) ? err->message : code_c;

    napi_value msg_val, code_val, err_obj, v;
    napi_create_string_utf8(env, msg_c, NAPI_AUTO_LENGTH, &msg_val);
    napi_create_string_utf8(env, code_c, NAPI_AUTO_LENGTH, &code_val);
    napi_create_error(env, code_val, msg_val, &err_obj);
    napi_create_int32(env, (int32_t)st, &v);
    napi_set_named_property(env, err_obj, "wpStatus", v);
    napi_set_named_property(env, err_obj, "wpCode", code_val);
    if (err) wp_error_reset(err);
    return err_obj;
}

static wp_provider_type_t parse_provider_napi(napi_env env, napi_value val) {
    napi_valuetype t = napi_undefined;
    napi_typeof(env, val, &t);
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
    napi_throw_type_error(env, NULL, "provider must be string or number");
    return WP_PROVIDER_UNKNOWN;
}

static napi_value profiles_to_js(napi_env env, const wp_browser_profile_list_t *list) {
    napi_value arr;
    napi_create_array_with_length(env, list->count, &arr);
    for (size_t i = 0; i < list->count; ++i) {
        napi_value obj, v;
        napi_create_object(env, &obj);
        const wp_browser_profile_t *p = &list->items[i];
        napi_create_string_utf8(env, p->family.data ? p->family.data : "", p->family.len, &v);
        napi_set_named_property(env, obj, "family", v);
        napi_create_string_utf8(env, p->browser.data ? p->browser.data : "", p->browser.len, &v);
        napi_set_named_property(env, obj, "browser", v);
        napi_create_string_utf8(env, p->id.data ? p->id.data : "", p->id.len, &v);
        napi_set_named_property(env, obj, "id", v);
        napi_create_string_utf8(env, p->name.data ? p->name.data : "", p->name.len, &v);
        napi_set_named_property(env, obj, "name", v);
        napi_create_string_utf8(env, p->cookies_path.data ? p->cookies_path.data : "", p->cookies_path.len, &v);
        napi_set_named_property(env, obj, "cookiesPath", v);
        napi_create_string_utf8(env, p->key_file_path.data ? p->key_file_path.data : "", p->key_file_path.len, &v);
        napi_set_named_property(env, obj, "keyFilePath", v);
        napi_set_element(env, arr, (uint32_t)i, obj);
    }
    return arr;
}

static napi_value cookies_to_js(napi_env env, const wp_browser_cookie_list_t *list) {
    napi_value arr;
    napi_create_array_with_length(env, list->count, &arr);
    for (size_t i = 0; i < list->count; ++i) {
        napi_value obj, v;
        napi_create_object(env, &obj);
        const wp_browser_cookie_entry_t *c = &list->items[i];
        napi_create_string_utf8(env, c->name.data ? c->name.data : "", c->name.len, &v);
        napi_set_named_property(env, obj, "name", v);
        napi_create_string_utf8(env, c->value.data ? c->value.data : "", c->value.len, &v);
        napi_set_named_property(env, obj, "value", v);
        napi_create_string_utf8(env, c->domain.data ? c->domain.data : "", c->domain.len, &v);
        napi_set_named_property(env, obj, "domain", v);
        napi_create_string_utf8(env, c->path.data ? c->path.data : "", c->path.len, &v);
        napi_set_named_property(env, obj, "path", v);
        napi_create_int64(env, c->expires_unix, &v);
        napi_set_named_property(env, obj, "expiresUnix", v);
        napi_get_boolean(env, c->secure != 0, &v);
        napi_set_named_property(env, obj, "secure", v);
        napi_set_element(env, arr, (uint32_t)i, obj);
    }
    return arr;
}

typedef enum {
    OP_LIST_PROFILES = 1,
    OP_EXTRACT_COOKIES = 2,
    OP_EXTRACT_FROM_PROFILE = 3,
    OP_CDP_EXTRACT = 4,
    OP_LOGIN_INTERACTIVE = 5
} ba_op_t;

typedef struct {
    ba_op_t op;
    wp_provider_type_t provider;
    wp_cstr_buf_t s1;
    wp_cstr_buf_t s2;
    wp_cstr_buf_t s3;
    uint32_t timeout_ms;
    int headless;
    wp_browser_profile_list_t profiles;
    wp_browser_cookie_list_t cookies;
    wp_status_t status;
    wp_error_t err;
    napi_deferred deferred;
    napi_async_work work;
} ba_req_t;

static void exec_ba(napi_env env, void *data) {
    (void)env;
    ba_req_t *r = (ba_req_t *)data;
    switch (r->op) {
        case OP_LIST_PROFILES:
            r->status = wp_browser_list_profiles(view_from_buf(&r->s1), NULL, &r->profiles, &r->err);
            break;
        case OP_EXTRACT_COOKIES:
            r->status = wp_browser_extract_cookies(
                r->provider, view_from_buf(&r->s1), view_from_buf(&r->s2), NULL, &r->cookies, &r->err
            );
            break;
        case OP_EXTRACT_FROM_PROFILE:
            r->status = wp_browser_extract_cookies_from_profile(
                r->provider,
                view_from_buf(&r->s1),
                view_from_buf(&r->s2),
                view_from_buf(&r->s3),
                NULL,
                &r->cookies,
                &r->err
            );
            break;
        case OP_CDP_EXTRACT: {
            wp_runtime_t *rt = NULL;
            r->status = wp_runtime_create(NULL, &rt, &r->err);
            if (r->status == WP_OK) {
                r->status = wp_browser_cdp_extract_cookies(
                    rt,
                    r->provider,
                    view_from_buf(&r->s1),
                    r->timeout_ms,
                    NULL,
                    NULL,
                    &r->cookies,
                    &r->err
                );
                wp_runtime_destroy(rt);
            }
            break;
        }
        case OP_LOGIN_INTERACTIVE: {
            wp_runtime_t *rt = NULL;
            r->status = wp_runtime_create(NULL, &rt, &r->err);
            if (r->status == WP_OK) {
                r->status = wp_browser_login_interactive(
                    rt,
                    r->provider,
                    view_from_buf(&r->s1),
                    view_from_buf(&r->s2),
                    r->timeout_ms,
                    r->headless,
                    NULL,
                    NULL,
                    &r->cookies,
                    &r->err
                );
                wp_runtime_destroy(rt);
            }
            break;
        }
    }
}

static void done_ba(napi_env env, napi_status st, void *data) {
    (void)st;
    ba_req_t *r = (ba_req_t *)data;
    if (r->status != WP_OK) {
        napi_reject_deferred(env, r->deferred, make_wp_error_obj(env, r->status, &r->err));
    } else if (r->op == OP_LIST_PROFILES) {
        wp_error_reset(&r->err);
        napi_resolve_deferred(env, r->deferred, profiles_to_js(env, &r->profiles));
    } else {
        wp_error_reset(&r->err);
        napi_resolve_deferred(env, r->deferred, cookies_to_js(env, &r->cookies));
    }
    wp_browser_profile_list_free(&r->profiles);
    wp_browser_cookie_list_free(&r->cookies);
    free(r->s1.data);
    free(r->s2.data);
    free(r->s3.data);
    napi_delete_async_work(env, r->work);
    free(r);
}

static napi_value js_abi_version(napi_env env, napi_callback_info info) {
    (void)info;
    napi_value v;
    NAPI_CHECK(env, napi_create_uint32(env, wp_browser_auth_abi_version(), &v));
    return v;
}

static napi_value queue_ba_async_ex(
    napi_env env,
    ba_op_t op,
    wp_provider_type_t provider,
    napi_value v1,
    napi_value v2,
    napi_value v3,
    uint32_t timeout_ms,
    int headless
) {
    ba_req_t *r = (ba_req_t *)calloc(1, sizeof(ba_req_t));
    if (!r) {
        napi_throw_error(env, NULL, "Out of memory");
        return NULL;
    }
    r->op = op;
    r->provider = provider;
    r->timeout_ms = timeout_ms;
    r->headless = headless;
    wp_error_init(&r->err);

    if (v1) {
        napi_valuetype t;
        napi_typeof(env, v1, &t);
        if (t == napi_string && copy_utf8_arg(env, v1, &r->s1) != 0) {
            free(r);
            return NULL;
        }
    }
    if (v2) {
        napi_valuetype t;
        napi_typeof(env, v2, &t);
        if (t == napi_string && copy_utf8_arg(env, v2, &r->s2) != 0) {
            free(r->s1.data);
            free(r);
            return NULL;
        }
    }
    if (v3) {
        napi_valuetype t;
        napi_typeof(env, v3, &t);
        if (t == napi_string && copy_utf8_arg(env, v3, &r->s3) != 0) {
            free(r->s1.data);
            free(r->s2.data);
            free(r);
            return NULL;
        }
    }

    napi_value promise, res_name;
    NAPI_CHECK(env, napi_create_promise(env, &r->deferred, &promise));
    napi_create_string_utf8(env, "wp_browser_auth", NAPI_AUTO_LENGTH, &res_name);
    napi_create_async_work(env, NULL, res_name, exec_ba, done_ba, r, &r->work);
    napi_queue_async_work(env, r->work);
    return promise;
}

static napi_value queue_ba_async(
    napi_env env,
    ba_op_t op,
    wp_provider_type_t provider,
    napi_value v1,
    napi_value v2,
    napi_value v3,
    uint32_t timeout_ms
) {
    return queue_ba_async_ex(env, op, provider, v1, v2, v3, timeout_ms, 0);
}

static napi_value js_list_profiles(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    return queue_ba_async(
        env, OP_LIST_PROFILES, WP_PROVIDER_UNKNOWN, argc >= 1 ? argv[0] : NULL, NULL, NULL, 0u
    );
}

static napi_value js_extract_cookies(napi_env env, napi_callback_info info) {
    size_t argc = 3;
    napi_value argv[3];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    wp_provider_type_t prov = parse_provider_napi(env, argv[0]);
    bool pending = false;
    napi_is_exception_pending(env, &pending);
    if (pending) return NULL;
    return queue_ba_async(
        env,
        OP_EXTRACT_COOKIES,
        prov,
        argc >= 2 ? argv[1] : NULL,
        argc >= 3 ? argv[2] : NULL,
        NULL,
        0u
    );
}

static napi_value js_extract_from_profile(napi_env env, napi_callback_info info) {
    size_t argc = 4;
    napi_value argv[4];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    wp_provider_type_t prov = parse_provider_napi(env, argv[0]);
    bool pending = false;
    napi_is_exception_pending(env, &pending);
    if (pending) return NULL;
    return queue_ba_async(
        env,
        OP_EXTRACT_FROM_PROFILE,
        prov,
        argc >= 2 ? argv[1] : NULL,
        argc >= 3 ? argv[2] : NULL,
        argc >= 4 ? argv[3] : NULL,
        0u
    );
}

static napi_value js_cdp_extract(napi_env env, napi_callback_info info) {
    size_t argc = 3;
    napi_value argv[3];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    wp_provider_type_t prov = parse_provider_napi(env, argv[0]);
    bool pending = false;
    napi_is_exception_pending(env, &pending);
    if (pending) return NULL;
    uint32_t timeout_ms = 5000u;
    if (argc >= 3) {
        napi_valuetype t;
        napi_typeof(env, argv[2], &t);
        if (t == napi_number) napi_get_value_uint32(env, argv[2], &timeout_ms);
    }
    return queue_ba_async(env, OP_CDP_EXTRACT, prov, argv[1], NULL, NULL, timeout_ms);
}

static napi_value js_login_interactive(napi_env env, napi_callback_info info) {
    size_t argc = 5;
    napi_value argv[5];
    NAPI_CHECK(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    wp_provider_type_t prov = parse_provider_napi(env, argv[0]);
    bool pending = false;
    napi_is_exception_pending(env, &pending);
    if (pending) return NULL;
    uint32_t timeout_ms = 120000u;
    int headless = 0;
    if (argc >= 4) {
        napi_valuetype t;
        napi_typeof(env, argv[3], &t);
        if (t == napi_number) napi_get_value_uint32(env, argv[3], &timeout_ms);
    }
    if (argc >= 5) {
        napi_valuetype t;
        napi_typeof(env, argv[4], &t);
        if (t == napi_boolean) {
            bool b = false;
            napi_get_value_bool(env, argv[4], &b);
            headless = b ? 1 : 0;
        }
    }
    return queue_ba_async_ex(
        env,
        OP_LOGIN_INTERACTIVE,
        prov,
        argc >= 2 ? argv[1] : NULL,
        argc >= 3 ? argv[2] : NULL,
        NULL,
        timeout_ms,
        headless
    );
}

static napi_value init_module(napi_env env, napi_value exports) {
    napi_property_descriptor props[] = {
        {"abiVersion", NULL, js_abi_version, NULL, NULL, NULL, napi_default, NULL},
        {"listProfiles", NULL, js_list_profiles, NULL, NULL, NULL, napi_default, NULL},
        {"extractCookies", NULL, js_extract_cookies, NULL, NULL, NULL, napi_default, NULL},
        {"extractCookiesFromProfile", NULL, js_extract_from_profile, NULL, NULL, NULL, napi_default, NULL},
        {"cdpExtractCookies", NULL, js_cdp_extract, NULL, NULL, NULL, napi_default, NULL},
        {"loginInteractive", NULL, js_login_interactive, NULL, NULL, NULL, napi_default, NULL},
    };
    NAPI_CHECK(
        env, napi_define_properties(env, exports, sizeof(props) / sizeof(props[0]), props)
    );
    return exports;
}

NAPI_MODULE(NODE_GYP_MODULE_NAME, init_module)
