#define PY_SSIZE_T_CLEAN
#include <Python.h>

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "webaiprovider/webaiprovider.h"

static PyObject *g_core_error = NULL;

static wp_str_view_t str_view_from_c(const char *s, Py_ssize_t n) {
    wp_str_view_t v;
    v.data = (n > 0) ? s : NULL;
    v.len = (n > 0) ? (size_t)n : 0u;
    return v;
}

static wp_bytes_view_t bytes_view_from_pybuf(const Py_buffer *view) {
    wp_bytes_view_t v;
    v.data = (view->len > 0) ? (const uint8_t *)view->buf : NULL;
    v.len = (view->len > 0) ? (size_t)view->len : 0u;
    return v;
}

static PyObject *py_from_owned_str(wp_owned_str_t *owned) {
    PyObject *out = PyUnicode_FromStringAndSize(
        (owned->data && owned->len > 0) ? owned->data : "",
        (Py_ssize_t)owned->len
    );
    wp_owned_str_free(owned);
    return out;
}

static PyObject *py_from_str_view(wp_str_view_t view) {
    return PyUnicode_FromStringAndSize(
        (view.data && view.len > 0) ? view.data : "",
        (Py_ssize_t)view.len
    );
}

static PyObject *raise_wp_error(wp_status_t fallback_status, wp_error_t *err) {
    wp_status_t st = (err && err->status != WP_OK) ? err->status : fallback_status;
    const char *code_c = (err && err->code[0] != '\0') ? err->code : wp_status_code_name(st);
    const char *prov_c = (err && err->provider[0] != '\0') ? err->provider : "";
    const char *msg_c = (err && err->message && err->message_len > 0) ? err->message : code_c;
    Py_ssize_t msg_len =
        (err && err->message && err->message_len > 0) ? (Py_ssize_t)err->message_len : (Py_ssize_t)strlen(msg_c);

    PyObject *msg_obj = PyUnicode_FromStringAndSize(msg_c, msg_len);
    if (!msg_obj) {
        if (err) wp_error_reset(err);
        return NULL;
    }

    PyObject *exc = PyObject_CallOneArg(g_core_error, msg_obj);
    if (!exc) {
        Py_DECREF(msg_obj);
        if (err) wp_error_reset(err);
        return NULL;
    }

    PyObject *st_obj = PyLong_FromLong((long)st);
    PyObject *code_obj = PyUnicode_FromString(code_c);
    PyObject *prov_obj = PyUnicode_FromString(prov_c);
    PyObject *http_obj = PyLong_FromUnsignedLong((unsigned long)(err ? err->http_status : 0u));
    PyObject *retry_obj = PyLong_FromLongLong((long long)(err ? err->retry_after_ms : -1));
    PyObject *cap_obj = PyLong_FromUnsignedLong((unsigned long)(err ? err->capability : 0u));
    PyObject *fatal_obj = PyBool_FromLong((long)(err ? err->fatal : 0));
    PyObject *sub_obj = Py_None;
    if (err && err->message_submitted == WP_TRISTATE_TRUE) {
        sub_obj = Py_True;
    } else if (err && err->message_submitted == WP_TRISTATE_FALSE) {
        sub_obj = Py_False;
    }
    Py_INCREF(sub_obj);

    if (st_obj) PyObject_SetAttrString(exc, "status", st_obj);
    if (code_obj) PyObject_SetAttrString(exc, "code", code_obj);
    if (prov_obj) PyObject_SetAttrString(exc, "provider", prov_obj);
    if (http_obj) PyObject_SetAttrString(exc, "http_status", http_obj);
    if (retry_obj) PyObject_SetAttrString(exc, "retry_after_ms", retry_obj);
    PyObject_SetAttrString(exc, "message_submitted", sub_obj);
    if (cap_obj) PyObject_SetAttrString(exc, "capability", cap_obj);
    if (fatal_obj) PyObject_SetAttrString(exc, "fatal", fatal_obj);
    PyObject_SetAttrString(exc, "message", msg_obj);

    Py_XDECREF(st_obj);
    Py_XDECREF(code_obj);
    Py_XDECREF(prov_obj);
    Py_XDECREF(http_obj);
    Py_XDECREF(retry_obj);
    Py_DECREF(sub_obj);
    Py_XDECREF(cap_obj);
    Py_XDECREF(fatal_obj);
    Py_DECREF(msg_obj);

    if (err) wp_error_reset(err);
    PyErr_SetObject(g_core_error, exc);
    Py_DECREF(exc);
    return NULL;
}

/* --- Module utility functions --- */

static PyObject *py_abi_version(PyObject *self, PyObject *args) {
    (void)self;
    (void)args;
    return PyLong_FromUnsignedLong((unsigned long)wp_abi_version());
}

static PyObject *py_version_string(PyObject *self, PyObject *args) {
    (void)self;
    (void)args;
    return PyUnicode_FromString(wp_version_string());
}

static PyObject *py_status_code_name(PyObject *self, PyObject *args) {
    (void)self;
    int status = 0;
    if (!PyArg_ParseTuple(args, "i", &status)) return NULL;
    return PyUnicode_FromString(wp_status_code_name((wp_status_t)status));
}

static PyObject *py_parse_provider(PyObject *self, PyObject *args) {
    (void)self;
    const char *name = NULL;
    Py_ssize_t len = 0;
    if (!PyArg_ParseTuple(args, "s#", &name, &len)) return NULL;
    return PyLong_FromLong((long)wp_provider_type_parse(str_view_from_c(name, len)));
}

static PyObject *py_provider_name(PyObject *self, PyObject *args) {
    (void)self;
    int provider = 0;
    if (!PyArg_ParseTuple(args, "i", &provider)) return NULL;
    return PyUnicode_FromString(wp_provider_type_name((wp_provider_type_t)provider));
}

static wp_provider_type_t parse_provider_arg(PyObject *obj) {
    if (PyLong_Check(obj)) {
        long val = PyLong_AsLong(obj);
        if (val == -1 && PyErr_Occurred()) return WP_PROVIDER_UNKNOWN;
        return (wp_provider_type_t)val;
    }
    if (PyUnicode_Check(obj)) {
        Py_ssize_t len = 0;
        const char *s = PyUnicode_AsUTF8AndSize(obj, &len);
        if (!s) return WP_PROVIDER_UNKNOWN;
        return wp_provider_type_parse(str_view_from_c(s, len));
    }
    PyErr_SetString(PyExc_TypeError, "provider must be a string or integer enum value");
    return WP_PROVIDER_UNKNOWN;
}

static PyObject *py_cookie_policy_info(PyObject *self, PyObject *args) {
    (void)self;
    PyObject *prov_obj = NULL;
    if (!PyArg_ParseTuple(args, "O", &prov_obj)) return NULL;
    wp_provider_type_t prov = parse_provider_arg(prov_obj);
    if (PyErr_Occurred()) return NULL;

    wp_cookie_policy_info_t info;
    memset(&info, 0, sizeof(info));
    info.struct_size = (uint32_t)sizeof(info);
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = wp_cookie_policy_get(prov, &info, &err);
    if (rc != WP_OK) return raise_wp_error(rc, &err);
    wp_error_reset(&err);

    PyObject *dict = PyDict_New();
    if (!dict) return NULL;
    PyObject *p_int = PyLong_FromLong((long)info.provider);
    PyObject *origin = py_from_str_view(info.origin);
    PyObject *host = py_from_str_view(info.host);
    PyObject *bdom = py_from_str_view(info.browser_domain);
    PyObject *reqc = py_from_str_view(info.required_cookie);
    PyObject *achk = PyBool_FromLong((long)info.allow_chunks);
    if (!p_int || !origin || !host || !bdom || !reqc || !achk) {
        Py_XDECREF(p_int);
        Py_XDECREF(origin);
        Py_XDECREF(host);
        Py_XDECREF(bdom);
        Py_XDECREF(reqc);
        Py_XDECREF(achk);
        Py_DECREF(dict);
        return NULL;
    }
    PyDict_SetItemString(dict, "provider", p_int);
    PyDict_SetItemString(dict, "origin", origin);
    PyDict_SetItemString(dict, "host", host);
    PyDict_SetItemString(dict, "browser_domain", bdom);
    PyDict_SetItemString(dict, "required_cookie", reqc);
    PyDict_SetItemString(dict, "allow_chunks", achk);
    Py_DECREF(p_int);
    Py_DECREF(origin);
    Py_DECREF(host);
    Py_DECREF(bdom);
    Py_DECREF(reqc);
    Py_DECREF(achk);
    return dict;
}

typedef struct kv_pack {
    wp_kv_t *kvs;
    PyObject **refs;
    size_t count;
} kv_pack_t;

static void kv_pack_free(kv_pack_t *pack) {
    if (pack->refs) {
        for (size_t i = 0; i < pack->count * 2u; ++i) {
            Py_XDECREF(pack->refs[i]);
        }
        free(pack->refs);
        pack->refs = NULL;
    }
    if (pack->kvs) {
        free(pack->kvs);
        pack->kvs = NULL;
    }
    pack->count = 0;
}

static int kv_pack_from_mapping(PyObject *mapping, kv_pack_t *pack) {
    memset(pack, 0, sizeof(*pack));
    if (!mapping || mapping == Py_None) return 0;

    PyObject *items = PyMapping_Items(mapping);
    if (!items) return -1;
    PyObject *seq = PySequence_Fast(items, "cookies items must be a sequence");
    Py_DECREF(items);
    if (!seq) return -1;

    Py_ssize_t n = PySequence_Fast_GET_SIZE(seq);
    if (n == 0) {
        Py_DECREF(seq);
        return 0;
    }

    pack->kvs = (wp_kv_t *)calloc((size_t)n, sizeof(wp_kv_t));
    pack->refs = (PyObject **)calloc((size_t)n * 2u, sizeof(PyObject *));
    if (!pack->kvs || !pack->refs) {
        Py_DECREF(seq);
        kv_pack_free(pack);
        PyErr_NoMemory();
        return -1;
    }

    PyObject **arr = PySequence_Fast_ITEMS(seq);
    for (Py_ssize_t i = 0; i < n; ++i) {
        PyObject *pair = arr[i];
        if (!PyTuple_Check(pair) || PyTuple_GET_SIZE(pair) != 2) {
            Py_DECREF(seq);
            kv_pack_free(pack);
            PyErr_SetString(PyExc_TypeError, "Cookie mapping item must be a (key, value) pair");
            return -1;
        }
        PyObject *k_str = PyObject_Str(PyTuple_GET_ITEM(pair, 0));
        PyObject *v_str = PyObject_Str(PyTuple_GET_ITEM(pair, 1));
        if (!k_str || !v_str) {
            Py_XDECREF(k_str);
            Py_XDECREF(v_str);
            Py_DECREF(seq);
            kv_pack_free(pack);
            return -1;
        }
        pack->refs[pack->count * 2u] = k_str;
        pack->refs[pack->count * 2u + 1u] = v_str;
        Py_ssize_t kl = 0;
        Py_ssize_t vl = 0;
        const char *ks = PyUnicode_AsUTF8AndSize(k_str, &kl);
        const char *vs = PyUnicode_AsUTF8AndSize(v_str, &vl);
        if (!ks || !vs) {
            pack->count += 1u;
            Py_DECREF(seq);
            kv_pack_free(pack);
            return -1;
        }
        pack->kvs[pack->count].key = str_view_from_c(ks, kl);
        pack->kvs[pack->count].value = str_view_from_c(vs, vl);
        pack->count += 1u;
    }
    Py_DECREF(seq);
    return 0;
}

static PyObject *py_cookie_policy_validate(PyObject *self, PyObject *args) {
    (void)self;
    PyObject *prov_obj = NULL;
    PyObject *cookies_obj = NULL;
    if (!PyArg_ParseTuple(args, "OO", &prov_obj, &cookies_obj)) return NULL;
    wp_provider_type_t prov = parse_provider_arg(prov_obj);
    if (PyErr_Occurred()) return NULL;

    kv_pack_t pack;
    if (kv_pack_from_mapping(cookies_obj, &pack) < 0) return NULL;
    wp_kv_list_t list;
    list.items = pack.kvs;
    list.count = pack.count;

    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = wp_cookie_policy_validate(prov, list, &err);
    kv_pack_free(&pack);
    wp_error_reset(&err);
    return PyBool_FromLong(rc == WP_OK ? 1L : 0L);
}

static PyObject *py_parse_retry_after_ms(PyObject *self, PyObject *args) {
    (void)self;
    const char *val = NULL;
    Py_ssize_t val_len = 0;
    long long now_unix_sec = -1;
    if (!PyArg_ParseTuple(args, "s#|L", &val, &val_len, &now_unix_sec)) return NULL;

    int64_t delay_ms = -1;
    wp_status_t rc =
        wp_retry_after_parse(str_view_from_c(val, val_len), (int64_t)now_unix_sec, &delay_ms);
    if (rc != WP_OK || delay_ms < 0) Py_RETURN_NONE;
    return PyLong_FromLongLong((long long)delay_ms);
}

static PyObject *py_lz4_compress(PyObject *self, PyObject *args) {
    (void)self;
    Py_buffer src;
    if (!PyArg_ParseTuple(args, "y*", &src)) return NULL;

    wp_owned_bytes_t out;
    memset(&out, 0, sizeof(out));
    wp_error_t err;
    wp_error_init(&err);

    wp_status_t rc = WP_OK;
    wp_bytes_view_t bv = bytes_view_from_pybuf(&src);
    Py_BEGIN_ALLOW_THREADS
    rc = wp_lz4_compress(bv, NULL, &out, &err);
    Py_END_ALLOW_THREADS
    PyBuffer_Release(&src);

    if (rc != WP_OK) {
        wp_owned_bytes_free(&out);
        return raise_wp_error(rc, &err);
    }
    wp_error_reset(&err);

    PyObject *res = PyBytes_FromStringAndSize(
        (out.data && out.len > 0) ? (const char *)out.data : "",
        (Py_ssize_t)out.len
    );
    wp_owned_bytes_free(&out);
    return res;
}

static PyObject *py_lz4_decompress(PyObject *self, PyObject *args) {
    (void)self;
    Py_buffer src;
    Py_ssize_t max_bytes = 0;
    if (!PyArg_ParseTuple(args, "y*n", &src, &max_bytes)) return NULL;
    if (max_bytes < 0) {
        PyBuffer_Release(&src);
        PyErr_SetString(PyExc_ValueError, "max_output_bytes must be non-negative");
        return NULL;
    }

    wp_owned_bytes_t out;
    memset(&out, 0, sizeof(out));
    wp_error_t err;
    wp_error_init(&err);

    wp_status_t rc = WP_OK;
    wp_bytes_view_t bv = bytes_view_from_pybuf(&src);
    Py_BEGIN_ALLOW_THREADS
    rc = wp_lz4_decompress(bv, (size_t)max_bytes, NULL, &out, &err);
    Py_END_ALLOW_THREADS
    PyBuffer_Release(&src);

    if (rc != WP_OK) {
        wp_owned_bytes_free(&out);
        return raise_wp_error(rc, &err);
    }
    wp_error_reset(&err);

    PyObject *res = PyBytes_FromStringAndSize(
        (out.data && out.len > 0) ? (const char *)out.data : "",
        (Py_ssize_t)out.len
    );
    wp_owned_bytes_free(&out);
    return res;
}

static PyObject *py_sentinel_fnv1a_utf8(PyObject *self, PyObject *args) {
    (void)self;
    const char *text = NULL;
    Py_ssize_t len = 0;
    if (!PyArg_ParseTuple(args, "s#", &text, &len)) return NULL;

    char hex[9];
    memset(hex, 0, sizeof(hex));
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = wp_sentinel_fnv1a_utf8(str_view_from_c(text, len), hex, &err);
    if (rc != WP_OK) return raise_wp_error(rc, &err);
    wp_error_reset(&err);
    return PyUnicode_FromStringAndSize(hex, 8);
}

/* --- SseDecoder type --- */

typedef struct {
    PyObject_HEAD
    wp_sse_decoder_t *handle;
} PySseDecoderObject;

typedef struct {
    PyObject *list;
    int oom;
} sse_collect_ctx_t;

static int on_py_sse_frame(const wp_sse_frame_t *frame, void *userdata) {
    sse_collect_ctx_t *ctx = (sse_collect_ctx_t *)userdata;
    PyObject *data = py_from_str_view(frame->data);
    PyObject *event = py_from_str_view(frame->event);
    PyObject *id_obj = NULL;
    if (frame->has_id) {
        id_obj = py_from_str_view(frame->id);
    } else {
        Py_INCREF(Py_None);
        id_obj = Py_None;
    }
    PyObject *retry_obj = NULL;
    if (frame->has_retry) {
        retry_obj = PyLong_FromLongLong((long long)frame->retry_ms);
    } else {
        Py_INCREF(Py_None);
        retry_obj = Py_None;
    }

    if (!data || !event || !id_obj || !retry_obj) {
        Py_XDECREF(data);
        Py_XDECREF(event);
        Py_XDECREF(id_obj);
        Py_XDECREF(retry_obj);
        ctx->oom = 1;
        return 1;
    }

    PyObject *tup = PyTuple_New(4);
    if (!tup) {
        Py_DECREF(data);
        Py_DECREF(event);
        Py_DECREF(id_obj);
        Py_DECREF(retry_obj);
        ctx->oom = 1;
        return 1;
    }
    PyTuple_SET_ITEM(tup, 0, data);
    PyTuple_SET_ITEM(tup, 1, event);
    PyTuple_SET_ITEM(tup, 2, id_obj);
    PyTuple_SET_ITEM(tup, 3, retry_obj);

    if (PyList_Append(ctx->list, tup) < 0) {
        Py_DECREF(tup);
        ctx->oom = 1;
        return 1;
    }
    Py_DECREF(tup);
    return 0;
}

static void PySseDecoder_dealloc(PySseDecoderObject *self) {
    if (self->handle) {
        wp_sse_decoder_destroy(self->handle);
        self->handle = NULL;
    }
    Py_TYPE(self)->tp_free((PyObject *)self);
}

static int PySseDecoder_init(PySseDecoderObject *self, PyObject *args, PyObject *kwds) {
    static char *kwlist[] = {"max_event_bytes", "max_data_lines", "strict_utf8", NULL};
    Py_ssize_t max_event_bytes = 2000000;
    Py_ssize_t max_data_lines = 65536;
    int strict_utf8 = 0;
    if (!PyArg_ParseTupleAndKeywords(
            args, kwds, "|nnp", kwlist, &max_event_bytes, &max_data_lines, &strict_utf8)) {
        return -1;
    }
    if (max_event_bytes <= 0 || max_data_lines <= 0) {
        PyErr_SetString(PyExc_ValueError, "SSE frame limits must be positive");
        return -1;
    }
    if (self->handle) {
        wp_sse_decoder_destroy(self->handle);
        self->handle = NULL;
    }
    wp_sse_config_t cfg;
    wp_sse_config_init(&cfg);
    cfg.max_event_bytes = (size_t)max_event_bytes;
    cfg.max_data_lines = (size_t)max_data_lines;
    cfg.strict_utf8 = strict_utf8 ? 1u : 0u;

    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = wp_sse_decoder_create(&cfg, NULL, &self->handle, &err);
    if (rc != WP_OK) {
        raise_wp_error(rc, &err);
        return -1;
    }
    wp_error_reset(&err);
    return 0;
}

static PyObject *PySseDecoder_feed(PySseDecoderObject *self, PyObject *args, PyObject *kwds) {
    static char *kwlist[] = {"chunk", "final", NULL};
    Py_buffer chunk;
    int final_flag = 0;
    if (!PyArg_ParseTupleAndKeywords(args, kwds, "y*|p", kwlist, &chunk, &final_flag)) {
        return NULL;
    }
    PyObject *list = PyList_New(0);
    if (!list) {
        PyBuffer_Release(&chunk);
        return NULL;
    }
    sse_collect_ctx_t ctx;
    ctx.list = list;
    ctx.oom = 0;

    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = wp_sse_decoder_feed(
        self->handle,
        bytes_view_from_pybuf(&chunk),
        final_flag ? 1u : 0u,
        on_py_sse_frame,
        &ctx,
        &err
    );
    PyBuffer_Release(&chunk);

    if (ctx.oom) {
        wp_error_reset(&err);
        Py_DECREF(list);
        return NULL;
    }
    if (rc != WP_OK) {
        Py_DECREF(list);
        return raise_wp_error(rc, &err);
    }
    wp_error_reset(&err);
    return list;
}

static PyMethodDef PySseDecoder_methods[] = {
    {"feed", (PyCFunction)PySseDecoder_feed, METH_VARARGS | METH_KEYWORDS, "Feed bytes into the SSE decoder"},
    {NULL, NULL, 0, NULL}
};

static PyTypeObject PySseDecoderType = {
    PyVarObject_HEAD_INIT(NULL, 0)
    .tp_name = "webaiprovider._core.SseDecoder",
    .tp_basicsize = sizeof(PySseDecoderObject),
    .tp_itemsize = 0,
    .tp_dealloc = (destructor)PySseDecoder_dealloc,
    .tp_flags = Py_TPFLAGS_DEFAULT,
    .tp_doc = "Native bounded SSE decoder",
    .tp_methods = PySseDecoder_methods,
    .tp_init = (initproc)PySseDecoder_init,
    .tp_new = PyType_GenericNew,
};

/* --- JspbDecoder type --- */

typedef struct {
    PyObject_HEAD
    wp_jspb_decoder_t *handle;
} PyJspbDecoderObject;

static int on_py_jspb_frame(wp_str_view_t json_payload, void *userdata) {
    sse_collect_ctx_t *ctx = (sse_collect_ctx_t *)userdata;
    PyObject *s = py_from_str_view(json_payload);
    if (!s) {
        ctx->oom = 1;
        return 1;
    }
    if (PyList_Append(ctx->list, s) < 0) {
        Py_DECREF(s);
        ctx->oom = 1;
        return 1;
    }
    Py_DECREF(s);
    return 0;
}

static void PyJspbDecoder_dealloc(PyJspbDecoderObject *self) {
    if (self->handle) {
        wp_jspb_decoder_destroy(self->handle);
        self->handle = NULL;
    }
    Py_TYPE(self)->tp_free((PyObject *)self);
}

static int PyJspbDecoder_init(PyJspbDecoderObject *self, PyObject *args, PyObject *kwds) {
    static char *kwlist[] = {"prefix", "max_frame_units", "length_includes_separator", NULL};
    const char *prefix = "";
    Py_ssize_t prefix_len = 0;
    Py_ssize_t max_frame_units = 8 * 1024 * 1024;
    int len_incl_sep = 0;
    if (!PyArg_ParseTupleAndKeywords(
            args, kwds, "|s#np", kwlist, &prefix, &prefix_len, &max_frame_units, &len_incl_sep)) {
        return -1;
    }
    if (max_frame_units <= 0) {
        PyErr_SetString(PyExc_ValueError, "max_frame_units must be positive");
        return -1;
    }
    if (self->handle) {
        wp_jspb_decoder_destroy(self->handle);
        self->handle = NULL;
    }
    wp_jspb_config_t cfg;
    wp_jspb_config_init(&cfg);
    cfg.prefix = str_view_from_c(prefix, prefix_len);
    cfg.max_frame_units = (size_t)max_frame_units;
    cfg.length_includes_separator = len_incl_sep ? 1u : 0u;

    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = wp_jspb_decoder_create(&cfg, NULL, &self->handle, &err);
    if (rc != WP_OK) {
        raise_wp_error(rc, &err);
        return -1;
    }
    wp_error_reset(&err);
    return 0;
}

static PyObject *PyJspbDecoder_feed(PyJspbDecoderObject *self, PyObject *args, PyObject *kwds) {
    static char *kwlist[] = {"chunk", "final", NULL};
    Py_buffer chunk;
    int final_flag = 0;
    if (!PyArg_ParseTupleAndKeywords(args, kwds, "y*|p", kwlist, &chunk, &final_flag)) {
        return NULL;
    }
    PyObject *list = PyList_New(0);
    if (!list) {
        PyBuffer_Release(&chunk);
        return NULL;
    }
    sse_collect_ctx_t ctx;
    ctx.list = list;
    ctx.oom = 0;

    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = wp_jspb_decoder_feed(
        self->handle,
        bytes_view_from_pybuf(&chunk),
        final_flag ? 1u : 0u,
        on_py_jspb_frame,
        &ctx,
        &err
    );
    PyBuffer_Release(&chunk);

    if (ctx.oom) {
        wp_error_reset(&err);
        Py_DECREF(list);
        return NULL;
    }
    if (rc != WP_OK) {
        Py_DECREF(list);
        return raise_wp_error(rc, &err);
    }
    wp_error_reset(&err);
    return list;
}

static PyMethodDef PyJspbDecoder_methods[] = {
    {"feed", (PyCFunction)PyJspbDecoder_feed, METH_VARARGS | METH_KEYWORDS, "Feed bytes into the JSPB decoder"},
    {NULL, NULL, 0, NULL}
};

static PyTypeObject PyJspbDecoderType = {
    PyVarObject_HEAD_INIT(NULL, 0)
    .tp_name = "webaiprovider._core.JspbDecoder",
    .tp_basicsize = sizeof(PyJspbDecoderObject),
    .tp_itemsize = 0,
    .tp_dealloc = (destructor)PyJspbDecoder_dealloc,
    .tp_flags = Py_TPFLAGS_DEFAULT,
    .tp_doc = "Native bounded UTF-16-counted JSPB decoder",
    .tp_methods = PyJspbDecoder_methods,
    .tp_init = (initproc)PyJspbDecoder_init,
    .tp_new = PyType_GenericNew,
};

/* --- CancelToken type --- */

typedef struct {
    PyObject_HEAD
    wp_cancel_token_t *handle;
} PyCancelTokenObject;

static PyTypeObject PyCancelTokenType;

static void PyCancelToken_dealloc(PyCancelTokenObject *self) {
    if (self->handle) {
        wp_cancel_token_destroy(self->handle);
        self->handle = NULL;
    }
    Py_TYPE(self)->tp_free((PyObject *)self);
}

static int PyCancelToken_init(PyCancelTokenObject *self, PyObject *args, PyObject *kwds) {
    (void)kwds;
    if (PyTuple_GET_SIZE(args) != 0) {
        PyErr_SetString(PyExc_TypeError, "CancelToken() takes no arguments");
        return -1;
    }
    if (self->handle) {
        wp_cancel_token_destroy(self->handle);
        self->handle = NULL;
    }
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = wp_cancel_token_create(NULL, &self->handle, &err);
    if (rc != WP_OK) {
        raise_wp_error(rc, &err);
        return -1;
    }
    wp_error_reset(&err);
    return 0;
}

static PyObject *PyCancelToken_child(PyCancelTokenObject *self, PyObject *args) {
    (void)args;
    PyCancelTokenObject *child =
        (PyCancelTokenObject *)PyCancelTokenType.tp_alloc(&PyCancelTokenType, 0);
    if (!child) return NULL;
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = wp_cancel_token_create_child(self->handle, NULL, &child->handle, &err);
    if (rc != WP_OK) {
        Py_DECREF(child);
        return raise_wp_error(rc, &err);
    }
    wp_error_reset(&err);
    return (PyObject *)child;
}

static PyObject *PyCancelToken_cancel(PyCancelTokenObject *self, PyObject *args) {
    (void)args;
    wp_cancel_token_cancel(self->handle);
    Py_RETURN_NONE;
}

static PyObject *PyCancelToken_is_cancelled(PyCancelTokenObject *self, PyObject *args) {
    (void)args;
    return PyBool_FromLong((long)wp_cancel_token_is_cancelled(self->handle));
}

static PyMethodDef PyCancelToken_methods[] = {
    {"child", (PyCFunction)PyCancelToken_child, METH_NOARGS, "Create child cancellation token"},
    {"cancel", (PyCFunction)PyCancelToken_cancel, METH_NOARGS, "Trigger cancellation"},
    {"is_cancelled", (PyCFunction)PyCancelToken_is_cancelled, METH_NOARGS, "Check cancellation state"},
    {NULL, NULL, 0, NULL}
};

static PyTypeObject PyCancelTokenType = {
    PyVarObject_HEAD_INIT(NULL, 0)
    .tp_name = "webaiprovider._core.CancelToken",
    .tp_basicsize = sizeof(PyCancelTokenObject),
    .tp_itemsize = 0,
    .tp_dealloc = (destructor)PyCancelToken_dealloc,
    .tp_flags = Py_TPFLAGS_DEFAULT,
    .tp_doc = "Native hierarchical cancel token",
    .tp_methods = PyCancelToken_methods,
    .tp_init = (initproc)PyCancelToken_init,
    .tp_new = PyType_GenericNew,
};

/* --- Runtime type --- */

typedef struct {
    PyObject_HEAD
    wp_runtime_t *handle;
} PyRuntimeObject;

static PyTypeObject PyRuntimeType;

static void PyRuntime_dealloc(PyRuntimeObject *self) {
    if (self->handle) {
        wp_runtime_destroy(self->handle);
        self->handle = NULL;
    }
    Py_TYPE(self)->tp_free((PyObject *)self);
}

static int PyRuntime_init(PyRuntimeObject *self, PyObject *args, PyObject *kwds) {
    static char *kwlist[] = {"worker_threads", NULL};
    unsigned int worker_threads = 0;
    if (!PyArg_ParseTupleAndKeywords(args, kwds, "|I", kwlist, &worker_threads)) return -1;
    if (self->handle) {
        wp_runtime_destroy(self->handle);
        self->handle = NULL;
    }
    wp_runtime_options_t opts;
    wp_runtime_options_init(&opts);
    opts.worker_threads = (uint32_t)worker_threads;
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = wp_runtime_create(&opts, &self->handle, &err);
    if (rc != WP_OK) {
        raise_wp_error(rc, &err);
        return -1;
    }
    wp_error_reset(&err);
    return 0;
}

static PyTypeObject PyRuntimeType = {
    PyVarObject_HEAD_INIT(NULL, 0)
    .tp_name = "webaiprovider._core.Runtime",
    .tp_basicsize = sizeof(PyRuntimeObject),
    .tp_itemsize = 0,
    .tp_dealloc = (destructor)PyRuntime_dealloc,
    .tp_flags = Py_TPFLAGS_DEFAULT,
    .tp_doc = "Native engine runtime",
    .tp_init = (initproc)PyRuntime_init,
    .tp_new = PyType_GenericNew,
};

/* --- Account type --- */

typedef struct {
    PyObject_HEAD
    PyObject *runtime_ref;
    wp_account_t *handle;
} PyAccountObject;

static PyTypeObject PyAccountType;

static void PyAccount_dealloc(PyAccountObject *self) {
    if (self->handle) {
        wp_account_destroy(self->handle);
        self->handle = NULL;
    }
    Py_CLEAR(self->runtime_ref);
    Py_TYPE(self)->tp_free((PyObject *)self);
}

static int PyAccount_init(PyAccountObject *self, PyObject *args, PyObject *kwds) {
    static char *kwlist[] = {"runtime", "provider", "cookies", "id", "name", "is_active", NULL};
    PyObject *rt_obj = NULL;
    PyObject *prov_obj = NULL;
    PyObject *cookies_obj = NULL;
    const char *id_s = "";
    Py_ssize_t id_len = 0;
    const char *name_s = "";
    Py_ssize_t name_len = 0;
    int is_active = 1;
    if (!PyArg_ParseTupleAndKeywords(
            args,
            kwds,
            "O!OO|s#s#p",
            kwlist,
            &PyRuntimeType,
            &rt_obj,
            &prov_obj,
            &cookies_obj,
            &id_s,
            &id_len,
            &name_s,
            &name_len,
            &is_active)) {
        return -1;
    }

    wp_provider_type_t prov = parse_provider_arg(prov_obj);
    if (PyErr_Occurred()) return -1;

    kv_pack_t pack;
    if (kv_pack_from_mapping(cookies_obj, &pack) < 0) return -1;

    if (self->handle) {
        wp_account_destroy(self->handle);
        self->handle = NULL;
    }
    Py_CLEAR(self->runtime_ref);

    wp_account_options_t opts;
    wp_account_options_init(&opts);
    opts.provider = prov;
    opts.id = str_view_from_c(id_s, id_len);
    opts.name = str_view_from_c(name_s, name_len);
    opts.cookies.items = pack.kvs;
    opts.cookies.count = pack.count;
    opts.is_active = is_active ? 1u : 0u;

    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc =
        wp_account_create(((PyRuntimeObject *)rt_obj)->handle, &opts, &self->handle, &err);
    kv_pack_free(&pack);
    if (rc != WP_OK) {
        raise_wp_error(rc, &err);
        return -1;
    }
    wp_error_reset(&err);
    Py_INCREF(rt_obj);
    self->runtime_ref = rt_obj;
    return 0;
}

static PyObject *PyAccount_get_id(PyAccountObject *self, void *closure) {
    (void)closure;
    return py_from_str_view(wp_account_id(self->handle));
}

static PyObject *PyAccount_get_provider(PyAccountObject *self, void *closure) {
    (void)closure;
    return PyUnicode_FromString(wp_provider_type_name(wp_account_provider(self->handle)));
}

static PyObject *PyAccount_session_fingerprint(PyAccountObject *self, PyObject *args) {
    (void)args;
    wp_owned_str_t out;
    memset(&out, 0, sizeof(out));
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = wp_account_session_fingerprint(self->handle, &out, &err);
    if (rc != WP_OK) {
        wp_owned_str_free(&out);
        return raise_wp_error(rc, &err);
    }
    wp_error_reset(&err);
    return py_from_owned_str(&out);
}

static PyGetSetDef PyAccount_getset[] = {
    {"id", (getter)PyAccount_get_id, NULL, "Account ID", NULL},
    {"provider", (getter)PyAccount_get_provider, NULL, "Provider name", NULL},
    {NULL, NULL, NULL, NULL, NULL}
};

static PyMethodDef PyAccount_methods[] = {
    {"session_fingerprint", (PyCFunction)PyAccount_session_fingerprint, METH_NOARGS, "Compute session SHA-256 fingerprint"},
    {NULL, NULL, 0, NULL}
};

static PyTypeObject PyAccountType = {
    PyVarObject_HEAD_INIT(NULL, 0)
    .tp_name = "webaiprovider._core.Account",
    .tp_basicsize = sizeof(PyAccountObject),
    .tp_itemsize = 0,
    .tp_dealloc = (destructor)PyAccount_dealloc,
    .tp_flags = Py_TPFLAGS_DEFAULT,
    .tp_doc = "Native validated account credentials",
    .tp_methods = PyAccount_methods,
    .tp_getset = PyAccount_getset,
    .tp_init = (initproc)PyAccount_init,
    .tp_new = PyType_GenericNew,
};

/* --- Client type --- */

typedef struct {
    PyObject_HEAD
    PyObject *runtime_ref;
    PyObject *account_ref;
    wp_client_t *handle;
} PyClientObject;

static void PyClient_dealloc(PyClientObject *self) {
    if (self->handle) {
        Py_BEGIN_ALLOW_THREADS
        wp_client_destroy(self->handle);
        Py_END_ALLOW_THREADS
        self->handle = NULL;
    }
    Py_CLEAR(self->account_ref);
    Py_CLEAR(self->runtime_ref);
    Py_TYPE(self)->tp_free((PyObject *)self);
}

static int PyClient_init(PyClientObject *self, PyObject *args, PyObject *kwds) {
    static char *kwlist[] = {
        "runtime",
        "account",
        "origin_override",
        "allow_private_ips",
        "verify_tls",
        "proxy_url",
        "connect_timeout_ms",
        "read_timeout_ms",
        NULL
    };
    PyObject *rt_obj = NULL;
    PyObject *acc_obj = NULL;
    const char *origin = "";
    Py_ssize_t origin_len = 0;
    int allow_private = 0;
    int verify_tls = 1;
    const char *proxy_url = "";
    Py_ssize_t proxy_len = 0;
    unsigned int connect_timeout_ms = 0;
    unsigned int read_timeout_ms = 0;
    if (!PyArg_ParseTupleAndKeywords(
            args,
            kwds,
            "O!O!|s#pps#II",
            kwlist,
            &PyRuntimeType,
            &rt_obj,
            &PyAccountType,
            &acc_obj,
            &origin,
            &origin_len,
            &allow_private,
            &verify_tls,
            &proxy_url,
            &proxy_len,
            &connect_timeout_ms,
            &read_timeout_ms)) {
        return -1;
    }

    if (self->handle) {
        Py_BEGIN_ALLOW_THREADS
        wp_client_destroy(self->handle);
        Py_END_ALLOW_THREADS
        self->handle = NULL;
    }
    Py_CLEAR(self->account_ref);
    Py_CLEAR(self->runtime_ref);

    wp_client_options_t opts;
    wp_client_options_init(&opts);
    opts.origin_override = str_view_from_c(origin, origin_len);
    opts.transport.allow_private_ips = allow_private ? 1u : 0u;
    opts.transport.verify_tls = verify_tls ? 1u : 0u;
    opts.transport.proxy_url = str_view_from_c(proxy_url, proxy_len);
    if (connect_timeout_ms > 0) opts.transport.connect_timeout_ms = (uint32_t)connect_timeout_ms;
    if (read_timeout_ms > 0) opts.transport.read_timeout_ms = (uint32_t)read_timeout_ms;

    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = wp_client_create(
        ((PyRuntimeObject *)rt_obj)->handle,
        ((PyAccountObject *)acc_obj)->handle,
        &opts,
        &self->handle,
        &err
    );
    if (rc != WP_OK) {
        raise_wp_error(rc, &err);
        return -1;
    }
    wp_error_reset(&err);
    Py_INCREF(rt_obj);
    Py_INCREF(acc_obj);
    self->runtime_ref = rt_obj;
    self->account_ref = acc_obj;
    return 0;
}

static PyObject *PyClient_open(PyClientObject *self, PyObject *args) {
    (void)args;
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = WP_OK;
    Py_BEGIN_ALLOW_THREADS
    rc = wp_client_open(self->handle, &err);
    Py_END_ALLOW_THREADS
    if (rc != WP_OK) return raise_wp_error(rc, &err);
    wp_error_reset(&err);
    Py_RETURN_NONE;
}

static PyObject *PyClient_close(PyClientObject *self, PyObject *args) {
    (void)args;
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = WP_OK;
    Py_BEGIN_ALLOW_THREADS
    rc = wp_client_close(self->handle, &err);
    Py_END_ALLOW_THREADS
    if (rc != WP_OK) return raise_wp_error(rc, &err);
    wp_error_reset(&err);
    Py_RETURN_NONE;
}

static PyObject *PyClient_lifecycle_state(PyClientObject *self, PyObject *args) {
    (void)args;
    return PyLong_FromLong((long)wp_client_lifecycle_state(self->handle));
}

static PyObject *PyClient_provider(PyClientObject *self, PyObject *args) {
    (void)args;
    return PyUnicode_FromString(wp_provider_type_name(wp_client_provider(self->handle)));
}

static PyObject *PyClient_has_capability(PyClientObject *self, PyObject *args) {
    int cap = 0;
    if (!PyArg_ParseTuple(args, "i", &cap)) return NULL;
    return PyBool_FromLong((long)wp_client_has_capability(self->handle, (wp_capability_t)cap));
}

static PyObject *PyClient_models_list(PyClientObject *self, PyObject *args, PyObject *kwds) {
    static char *kwlist[] = {"force_refresh", NULL};
    int force_refresh = 0;
    if (!PyArg_ParseTupleAndKeywords(args, kwds, "|p", kwlist, &force_refresh)) return NULL;

    wp_owned_str_t out;
    memset(&out, 0, sizeof(out));
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = WP_OK;
    Py_BEGIN_ALLOW_THREADS
    rc = wp_models_list(self->handle, force_refresh ? 1u : 0u, &out, &err);
    Py_END_ALLOW_THREADS
    if (rc != WP_OK) {
        wp_owned_str_free(&out);
        return raise_wp_error(rc, &err);
    }
    wp_error_reset(&err);
    return py_from_owned_str(&out);
}

static PyObject *PyClient_chats_list_page(PyClientObject *self, PyObject *args, PyObject *kwds) {
    static char *kwlist[] = {"cursor", "limit", NULL};
    const char *cursor = "";
    Py_ssize_t cursor_len = 0;
    unsigned int limit = 50;
    if (!PyArg_ParseTupleAndKeywords(args, kwds, "|s#I", kwlist, &cursor, &cursor_len, &limit)) {
        return NULL;
    }

    wp_owned_str_t out;
    memset(&out, 0, sizeof(out));
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = WP_OK;
    wp_str_view_t cview = str_view_from_c(cursor, cursor_len);
    Py_BEGIN_ALLOW_THREADS
    rc = wp_chats_list_page(self->handle, cview, (uint32_t)limit, &out, &err);
    Py_END_ALLOW_THREADS
    if (rc != WP_OK) {
        wp_owned_str_free(&out);
        return raise_wp_error(rc, &err);
    }
    wp_error_reset(&err);
    return py_from_owned_str(&out);
}

static PyObject *PyClient_chats_get(PyClientObject *self, PyObject *args) {
    const char *cid = NULL;
    Py_ssize_t cid_len = 0;
    if (!PyArg_ParseTuple(args, "s#", &cid, &cid_len)) return NULL;

    wp_owned_str_t out;
    memset(&out, 0, sizeof(out));
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = WP_OK;
    wp_str_view_t cview = str_view_from_c(cid, cid_len);
    Py_BEGIN_ALLOW_THREADS
    rc = wp_chats_get(self->handle, cview, &out, &err);
    Py_END_ALLOW_THREADS
    if (rc != WP_OK) {
        wp_owned_str_free(&out);
        return raise_wp_error(rc, &err);
    }
    wp_error_reset(&err);
    return py_from_owned_str(&out);
}

static PyObject *PyClient_chats_rename(PyClientObject *self, PyObject *args) {
    const char *cid = NULL;
    Py_ssize_t cid_len = 0;
    const char *title = NULL;
    Py_ssize_t title_len = 0;
    if (!PyArg_ParseTuple(args, "s#s#", &cid, &cid_len, &title, &title_len)) return NULL;

    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = WP_OK;
    wp_str_view_t cview = str_view_from_c(cid, cid_len);
    wp_str_view_t tview = str_view_from_c(title, title_len);
    Py_BEGIN_ALLOW_THREADS
    rc = wp_chats_rename(self->handle, cview, tview, &err);
    Py_END_ALLOW_THREADS
    if (rc != WP_OK) return raise_wp_error(rc, &err);
    wp_error_reset(&err);
    Py_RETURN_NONE;
}

static PyObject *PyClient_chats_delete(PyClientObject *self, PyObject *args) {
    const char *cid = NULL;
    Py_ssize_t cid_len = 0;
    if (!PyArg_ParseTuple(args, "s#", &cid, &cid_len)) return NULL;

    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = WP_OK;
    wp_str_view_t cview = str_view_from_c(cid, cid_len);
    Py_BEGIN_ALLOW_THREADS
    rc = wp_chats_delete(self->handle, cview, &err);
    Py_END_ALLOW_THREADS
    if (rc != WP_OK) return raise_wp_error(rc, &err);
    wp_error_reset(&err);
    Py_RETURN_NONE;
}

static PyObject *PyClient_chats_branch(PyClientObject *self, PyObject *args) {
    const char *cid = NULL;
    Py_ssize_t cid_len = 0;
    const char *mid = NULL;
    Py_ssize_t mid_len = 0;
    if (!PyArg_ParseTuple(args, "s#s#", &cid, &cid_len, &mid, &mid_len)) return NULL;

    wp_owned_str_t out;
    memset(&out, 0, sizeof(out));
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = WP_OK;
    wp_str_view_t cview = str_view_from_c(cid, cid_len);
    wp_str_view_t mview = str_view_from_c(mid, mid_len);
    Py_BEGIN_ALLOW_THREADS
    rc = wp_chats_branch(self->handle, cview, mview, &out, &err);
    Py_END_ALLOW_THREADS
    if (rc != WP_OK) {
        wp_owned_str_free(&out);
        return raise_wp_error(rc, &err);
    }
    wp_error_reset(&err);
    return py_from_owned_str(&out);
}

static PyObject *PyClient_projects_list_page(PyClientObject *self, PyObject *args, PyObject *kwds) {
    static char *kwlist[] = {"cursor", "limit", NULL};
    const char *cursor = "";
    Py_ssize_t cursor_len = 0;
    unsigned int limit = 50;
    if (!PyArg_ParseTupleAndKeywords(args, kwds, "|s#I", kwlist, &cursor, &cursor_len, &limit)) {
        return NULL;
    }

    wp_owned_str_t out;
    memset(&out, 0, sizeof(out));
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = WP_OK;
    wp_str_view_t cview = str_view_from_c(cursor, cursor_len);
    Py_BEGIN_ALLOW_THREADS
    rc = wp_projects_list_page(self->handle, cview, (uint32_t)limit, &out, &err);
    Py_END_ALLOW_THREADS
    if (rc != WP_OK) {
        wp_owned_str_free(&out);
        return raise_wp_error(rc, &err);
    }
    wp_error_reset(&err);
    return py_from_owned_str(&out);
}

static PyObject *PyClient_audio_limits(PyClientObject *self, PyObject *args) {
    (void)args;
    wp_owned_str_t out;
    memset(&out, 0, sizeof(out));
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = WP_OK;
    Py_BEGIN_ALLOW_THREADS
    rc = wp_audio_limits(self->handle, &out, &err);
    Py_END_ALLOW_THREADS
    if (rc != WP_OK) {
        wp_owned_str_free(&out);
        return raise_wp_error(rc, &err);
    }
    wp_error_reset(&err);
    return py_from_owned_str(&out);
}

static PyObject *PyClient_research_cancel(PyClientObject *self, PyObject *args) {
    const char *sid = NULL;
    Py_ssize_t sid_len = 0;
    if (!PyArg_ParseTuple(args, "s#", &sid, &sid_len)) return NULL;

    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = WP_OK;
    wp_str_view_t sview = str_view_from_c(sid, sid_len);
    Py_BEGIN_ALLOW_THREADS
    rc = wp_research_cancel(self->handle, sview, &err);
    Py_END_ALLOW_THREADS
    if (rc != WP_OK) return raise_wp_error(rc, &err);
    wp_error_reset(&err);
    Py_RETURN_NONE;
}

static PyObject *py_from_owned_bytes(wp_owned_bytes_t *owned) {
    PyObject *out = PyBytes_FromStringAndSize(
        (owned->data && owned->len > 0) ? (const char *)owned->data : "",
        (Py_ssize_t)owned->len
    );
    wp_owned_bytes_free(owned);
    return out;
}

static wp_cancel_token_t *parse_optional_cancel_token(PyObject *cancel_obj) {
    if (!cancel_obj || cancel_obj == Py_None) return NULL;
    if (!PyObject_TypeCheck(cancel_obj, &PyCancelTokenType)) {
        PyErr_SetString(PyExc_TypeError, "cancel_token must be a CancelToken or None");
        return NULL;
    }
    return ((PyCancelTokenObject *)cancel_obj)->handle;
}

static int parse_audio_format_arg(PyObject *obj, wp_audio_format_t *out_fmt) {
    if (!obj || obj == Py_None) {
        *out_fmt = WP_AUDIO_PCM16;
        return 0;
    }
    if (PyLong_Check(obj)) {
        long val = PyLong_AsLong(obj);
        if (val == -1 && PyErr_Occurred()) return -1;
        *out_fmt = (wp_audio_format_t)val;
        return 0;
    }
    if (PyUnicode_Check(obj)) {
        const char *s = PyUnicode_AsUTF8(obj);
        if (!s) return -1;
        if (strcmp(s, "pcm16") == 0) *out_fmt = WP_AUDIO_PCM16;
        else if (strcmp(s, "wav") == 0) *out_fmt = WP_AUDIO_WAV;
        else if (strcmp(s, "opus") == 0) *out_fmt = WP_AUDIO_OPUS;
        else if (strcmp(s, "webm_opus") == 0 || strcmp(s, "webm") == 0) *out_fmt = WP_AUDIO_WEBM_OPUS;
        else if (strcmp(s, "ogg_vorbis") == 0 || strcmp(s, "ogg") == 0) *out_fmt = WP_AUDIO_OGG_VORBIS;
        else if (strcmp(s, "mp4_aac") == 0 || strcmp(s, "mp4") == 0) *out_fmt = WP_AUDIO_MP4_AAC;
        else *out_fmt = WP_AUDIO_UNKNOWN;
        return 0;
    }
    PyErr_SetString(PyExc_TypeError, "format must be an audio format string or integer");
    return -1;
}

static PyObject *PyClient_capabilities(PyClientObject *self, PyObject *args) {
    (void)args;
    return PyLong_FromUnsignedLongLong((unsigned long long)wp_client_capabilities(self->handle));
}

static PyObject *PyClient_account_verify(PyClientObject *self, PyObject *args) {
    (void)args;
    wp_owned_str_t out;
    memset(&out, 0, sizeof(out));
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = WP_OK;
    Py_BEGIN_ALLOW_THREADS
    rc = wp_account_verify(self->handle, &out, &err);
    Py_END_ALLOW_THREADS
    if (rc != WP_OK) {
        wp_owned_str_free(&out);
        return raise_wp_error(rc, &err);
    }
    wp_error_reset(&err);
    return py_from_owned_str(&out);
}

static PyObject *PyClient_chats_prepare(PyClientObject *self, PyObject *args) {
    const char *cid = NULL;
    Py_ssize_t cid_len = 0;
    if (!PyArg_ParseTuple(args, "s#", &cid, &cid_len)) return NULL;

    wp_owned_str_t out;
    memset(&out, 0, sizeof(out));
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = WP_OK;
    wp_str_view_t cview = str_view_from_c(cid, cid_len);
    Py_BEGIN_ALLOW_THREADS
    rc = wp_chats_prepare(self->handle, cview, &out, &err);
    Py_END_ALLOW_THREADS
    if (rc != WP_OK) {
        wp_owned_str_free(&out);
        return raise_wp_error(rc, &err);
    }
    wp_error_reset(&err);
    return py_from_owned_str(&out);
}

static PyObject *PyClient_chats_move_to_project(PyClientObject *self, PyObject *args, PyObject *kwds) {
    static char *kwlist[] = {"chat_id", "project_id", NULL};
    const char *cid = NULL;
    Py_ssize_t cid_len = 0;
    const char *pid = "";
    Py_ssize_t pid_len = 0;
    if (!PyArg_ParseTupleAndKeywords(args, kwds, "s#|s#", kwlist, &cid, &cid_len, &pid, &pid_len)) {
        return NULL;
    }

    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = WP_OK;
    wp_str_view_t cview = str_view_from_c(cid, cid_len);
    wp_str_view_t pview = str_view_from_c(pid, pid_len);
    Py_BEGIN_ALLOW_THREADS
    rc = wp_chats_move_to_project(self->handle, cview, pview, &err);
    Py_END_ALLOW_THREADS
    if (rc != WP_OK) return raise_wp_error(rc, &err);
    wp_error_reset(&err);
    Py_RETURN_NONE;
}

static PyObject *PyClient_chats_download_resource(PyClientObject *self, PyObject *args) {
    const char *cid = "";
    Py_ssize_t cid_len = 0;
    const char *uri = NULL;
    Py_ssize_t uri_len = 0;
    if (!PyArg_ParseTuple(args, "s#s#", &cid, &cid_len, &uri, &uri_len)) return NULL;

    wp_owned_bytes_t data;
    memset(&data, 0, sizeof(data));
    wp_owned_str_t mime;
    memset(&mime, 0, sizeof(mime));
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = WP_OK;
    wp_str_view_t cview = str_view_from_c(cid, cid_len);
    wp_str_view_t uview = str_view_from_c(uri, uri_len);
    Py_BEGIN_ALLOW_THREADS
    rc = wp_chats_download_resource(self->handle, cview, uview, &data, &mime, &err);
    Py_END_ALLOW_THREADS
    if (rc != WP_OK) {
        wp_owned_bytes_free(&data);
        wp_owned_str_free(&mime);
        return raise_wp_error(rc, &err);
    }
    wp_error_reset(&err);
    PyObject *bobj = py_from_owned_bytes(&data);
    PyObject *mobj = py_from_owned_str(&mime);
    if (!bobj || !mobj) {
        Py_XDECREF(bobj);
        Py_XDECREF(mobj);
        return NULL;
    }
    return Py_BuildValue("(NN)", bobj, mobj);
}

static PyObject *PyClient_projects_get(PyClientObject *self, PyObject *args) {
    const char *pid = NULL;
    Py_ssize_t pid_len = 0;
    if (!PyArg_ParseTuple(args, "s#", &pid, &pid_len)) return NULL;

    wp_owned_str_t out;
    memset(&out, 0, sizeof(out));
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = WP_OK;
    wp_str_view_t pview = str_view_from_c(pid, pid_len);
    Py_BEGIN_ALLOW_THREADS
    rc = wp_projects_get(self->handle, pview, &out, &err);
    Py_END_ALLOW_THREADS
    if (rc != WP_OK) {
        wp_owned_str_free(&out);
        return raise_wp_error(rc, &err);
    }
    wp_error_reset(&err);
    return py_from_owned_str(&out);
}

static PyObject *PyClient_projects_list_chats(PyClientObject *self, PyObject *args, PyObject *kwds) {
    static char *kwlist[] = {"project_id", "limit", "cursor", NULL};
    const char *pid = NULL;
    Py_ssize_t pid_len = 0;
    unsigned int limit = 50;
    const char *cursor = "";
    Py_ssize_t cursor_len = 0;
    if (!PyArg_ParseTupleAndKeywords(
            args, kwds, "s#|Is#", kwlist, &pid, &pid_len, &limit, &cursor, &cursor_len)) {
        return NULL;
    }

    wp_owned_str_t out;
    memset(&out, 0, sizeof(out));
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = WP_OK;
    wp_str_view_t pview = str_view_from_c(pid, pid_len);
    wp_str_view_t cview = str_view_from_c(cursor, cursor_len);
    Py_BEGIN_ALLOW_THREADS
    rc = wp_projects_list_chats(self->handle, pview, (uint32_t)limit, cview, &out, &err);
    Py_END_ALLOW_THREADS
    if (rc != WP_OK) {
        wp_owned_str_free(&out);
        return raise_wp_error(rc, &err);
    }
    wp_error_reset(&err);
    return py_from_owned_str(&out);
}

static PyObject *PyClient_projects_options(PyClientObject *self, PyObject *args) {
    (void)args;
    wp_owned_str_t out;
    memset(&out, 0, sizeof(out));
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = WP_OK;
    Py_BEGIN_ALLOW_THREADS
    rc = wp_projects_options(self->handle, &out, &err);
    Py_END_ALLOW_THREADS
    if (rc != WP_OK) {
        wp_owned_str_free(&out);
        return raise_wp_error(rc, &err);
    }
    wp_error_reset(&err);
    return py_from_owned_str(&out);
}

static PyObject *PyClient_projects_create(PyClientObject *self, PyObject *args, PyObject *kwds) {
    static char *kwlist[] = {"name", "instructions", NULL};
    const char *name = NULL;
    Py_ssize_t name_len = 0;
    const char *instr = "";
    Py_ssize_t instr_len = 0;
    if (!PyArg_ParseTupleAndKeywords(args, kwds, "s#|s#", kwlist, &name, &name_len, &instr, &instr_len)) {
        return NULL;
    }

    wp_owned_str_t out;
    memset(&out, 0, sizeof(out));
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = WP_OK;
    wp_str_view_t nview = str_view_from_c(name, name_len);
    wp_str_view_t iview = str_view_from_c(instr, instr_len);
    Py_BEGIN_ALLOW_THREADS
    rc = wp_projects_create(self->handle, nview, iview, &out, &err);
    Py_END_ALLOW_THREADS
    if (rc != WP_OK) {
        wp_owned_str_free(&out);
        return raise_wp_error(rc, &err);
    }
    wp_error_reset(&err);
    return py_from_owned_str(&out);
}

static PyObject *PyClient_projects_update(PyClientObject *self, PyObject *args, PyObject *kwds) {
    static char *kwlist[] = {"project_id", "name", "instructions", NULL};
    const char *pid = NULL;
    Py_ssize_t pid_len = 0;
    const char *name = "";
    Py_ssize_t name_len = 0;
    const char *instr = "";
    Py_ssize_t instr_len = 0;
    if (!PyArg_ParseTupleAndKeywords(
            args, kwds, "s#|s#s#", kwlist, &pid, &pid_len, &name, &name_len, &instr, &instr_len)) {
        return NULL;
    }

    wp_owned_str_t out;
    memset(&out, 0, sizeof(out));
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = WP_OK;
    wp_str_view_t pview = str_view_from_c(pid, pid_len);
    wp_str_view_t nview = str_view_from_c(name, name_len);
    wp_str_view_t iview = str_view_from_c(instr, instr_len);
    Py_BEGIN_ALLOW_THREADS
    rc = wp_projects_update(self->handle, pview, nview, iview, &out, &err);
    Py_END_ALLOW_THREADS
    if (rc != WP_OK) {
        wp_owned_str_free(&out);
        return raise_wp_error(rc, &err);
    }
    wp_error_reset(&err);
    return py_from_owned_str(&out);
}

static PyObject *PyClient_projects_delete(PyClientObject *self, PyObject *args) {
    const char *pid = NULL;
    Py_ssize_t pid_len = 0;
    if (!PyArg_ParseTuple(args, "s#", &pid, &pid_len)) return NULL;

    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = WP_OK;
    wp_str_view_t pview = str_view_from_c(pid, pid_len);
    Py_BEGIN_ALLOW_THREADS
    rc = wp_projects_delete(self->handle, pview, &err);
    Py_END_ALLOW_THREADS
    if (rc != WP_OK) return raise_wp_error(rc, &err);
    wp_error_reset(&err);
    Py_RETURN_NONE;
}

static PyObject *PyClient_projects_attachments_list(PyClientObject *self, PyObject *args) {
    const char *pid = NULL;
    Py_ssize_t pid_len = 0;
    if (!PyArg_ParseTuple(args, "s#", &pid, &pid_len)) return NULL;

    wp_owned_str_t out;
    memset(&out, 0, sizeof(out));
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = WP_OK;
    wp_str_view_t pview = str_view_from_c(pid, pid_len);
    Py_BEGIN_ALLOW_THREADS
    rc = wp_projects_attachments_list(self->handle, pview, &out, &err);
    Py_END_ALLOW_THREADS
    if (rc != WP_OK) {
        wp_owned_str_free(&out);
        return raise_wp_error(rc, &err);
    }
    wp_error_reset(&err);
    return py_from_owned_str(&out);
}

static PyObject *PyClient_projects_attachments_upload(PyClientObject *self, PyObject *args, PyObject *kwds) {
    static char *kwlist[] = {"project_id", "filename", "data", "mime_type", NULL};
    const char *pid = NULL;
    Py_ssize_t pid_len = 0;
    const char *filename = NULL;
    Py_ssize_t fname_len = 0;
    Py_buffer data_view;
    memset(&data_view, 0, sizeof(data_view));
    const char *mime = "";
    Py_ssize_t mime_len = 0;
    if (!PyArg_ParseTupleAndKeywords(
            args, kwds, "s#s#y*|s#", kwlist, &pid, &pid_len, &filename, &fname_len, &data_view, &mime,
            &mime_len)) {
        return NULL;
    }

    wp_owned_str_t out;
    memset(&out, 0, sizeof(out));
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = WP_OK;
    wp_str_view_t pview = str_view_from_c(pid, pid_len);
    wp_str_view_t fview = str_view_from_c(filename, fname_len);
    wp_str_view_t mview = str_view_from_c(mime, mime_len);
    wp_bytes_view_t dview = bytes_view_from_pybuf(&data_view);
    Py_BEGIN_ALLOW_THREADS
    rc = wp_projects_attachments_upload(self->handle, pview, fview, mview, dview, &out, &err);
    Py_END_ALLOW_THREADS
    PyBuffer_Release(&data_view);
    if (rc != WP_OK) {
        wp_owned_str_free(&out);
        return raise_wp_error(rc, &err);
    }
    wp_error_reset(&err);
    return py_from_owned_str(&out);
}

static PyObject *PyClient_projects_attachments_delete(PyClientObject *self, PyObject *args) {
    const char *pid = NULL;
    Py_ssize_t pid_len = 0;
    const char *aid = NULL;
    Py_ssize_t aid_len = 0;
    if (!PyArg_ParseTuple(args, "s#s#", &pid, &pid_len, &aid, &aid_len)) return NULL;

    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = WP_OK;
    wp_str_view_t pview = str_view_from_c(pid, pid_len);
    wp_str_view_t aview = str_view_from_c(aid, aid_len);
    Py_BEGIN_ALLOW_THREADS
    rc = wp_projects_attachments_delete(self->handle, pview, aview, &err);
    Py_END_ALLOW_THREADS
    if (rc != WP_OK) return raise_wp_error(rc, &err);
    wp_error_reset(&err);
    Py_RETURN_NONE;
}

static PyObject *PyClient_research_start(PyClientObject *self, PyObject *args, PyObject *kwds) {
    static char *kwlist[] = {"prompt", "chat_id", "model_id", "cancel_token", NULL};
    const char *prompt = NULL;
    Py_ssize_t prompt_len = 0;
    const char *cid = "";
    Py_ssize_t cid_len = 0;
    const char *mid = "";
    Py_ssize_t mid_len = 0;
    PyObject *cancel_obj = Py_None;
    if (!PyArg_ParseTupleAndKeywords(
            args, kwds, "s#|s#s#O", kwlist, &prompt, &prompt_len, &cid, &cid_len, &mid, &mid_len,
            &cancel_obj)) {
        return NULL;
    }
    wp_cancel_token_t *ctok = parse_optional_cancel_token(cancel_obj);
    if (PyErr_Occurred()) return NULL;

    wp_owned_str_t out;
    memset(&out, 0, sizeof(out));
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = WP_OK;
    wp_str_view_t pview = str_view_from_c(prompt, prompt_len);
    wp_str_view_t cview = str_view_from_c(cid, cid_len);
    wp_str_view_t mview = str_view_from_c(mid, mid_len);
    Py_BEGIN_ALLOW_THREADS
    rc = wp_research_start(self->handle, pview, cview, mview, ctok, &out, &err);
    Py_END_ALLOW_THREADS
    if (rc != WP_OK) {
        wp_owned_str_free(&out);
        return raise_wp_error(rc, &err);
    }
    wp_error_reset(&err);
    return py_from_owned_str(&out);
}

static PyObject *PyClient_research_approve(PyClientObject *self, PyObject *args, PyObject *kwds) {
    static char *kwlist[] = {"session_id", "chat_id", "cancel_token", NULL};
    const char *sid = NULL;
    Py_ssize_t sid_len = 0;
    const char *cid = "";
    Py_ssize_t cid_len = 0;
    PyObject *cancel_obj = Py_None;
    if (!PyArg_ParseTupleAndKeywords(
            args, kwds, "s#|s#O", kwlist, &sid, &sid_len, &cid, &cid_len, &cancel_obj)) {
        return NULL;
    }
    wp_cancel_token_t *ctok = parse_optional_cancel_token(cancel_obj);
    if (PyErr_Occurred()) return NULL;

    wp_owned_str_t out;
    memset(&out, 0, sizeof(out));
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = WP_OK;
    wp_str_view_t sview = str_view_from_c(sid, sid_len);
    wp_str_view_t cview = str_view_from_c(cid, cid_len);
    Py_BEGIN_ALLOW_THREADS
    rc = wp_research_approve(self->handle, sview, cview, ctok, &out, &err);
    Py_END_ALLOW_THREADS
    if (rc != WP_OK) {
        wp_owned_str_free(&out);
        return raise_wp_error(rc, &err);
    }
    wp_error_reset(&err);
    return py_from_owned_str(&out);
}

static PyObject *PyClient_research_poll(PyClientObject *self, PyObject *args, PyObject *kwds) {
    static char *kwlist[] = {"session_id", "chat_id", "cancel_token", NULL};
    const char *sid = NULL;
    Py_ssize_t sid_len = 0;
    const char *cid = "";
    Py_ssize_t cid_len = 0;
    PyObject *cancel_obj = Py_None;
    if (!PyArg_ParseTupleAndKeywords(
            args, kwds, "s#|s#O", kwlist, &sid, &sid_len, &cid, &cid_len, &cancel_obj)) {
        return NULL;
    }
    wp_cancel_token_t *ctok = parse_optional_cancel_token(cancel_obj);
    if (PyErr_Occurred()) return NULL;

    wp_owned_str_t out;
    memset(&out, 0, sizeof(out));
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = WP_OK;
    wp_str_view_t sview = str_view_from_c(sid, sid_len);
    wp_str_view_t cview = str_view_from_c(cid, cid_len);
    Py_BEGIN_ALLOW_THREADS
    rc = wp_research_poll(self->handle, sview, cview, ctok, &out, &err);
    Py_END_ALLOW_THREADS
    if (rc != WP_OK) {
        wp_owned_str_free(&out);
        return raise_wp_error(rc, &err);
    }
    wp_error_reset(&err);
    return py_from_owned_str(&out);
}

/* --- AudioStream type --- */

typedef struct {
    PyObject *cb;
    int has_py_err;
} audio_cb_ctx_t;

typedef struct {
    PyObject_HEAD
    PyObject *client_ref;
    audio_cb_ctx_t ctx;
    wp_audio_stream_t *handle;
} PyAudioStreamObject;

static void on_py_audio_event(const wp_transcription_event_t *ev, void *userdata) {
    audio_cb_ctx_t *ctx = (audio_cb_ctx_t *)userdata;
    if (!ctx || !ctx->cb || ctx->cb == Py_None || ctx->has_py_err) return;

    PyGILState_STATE gstate = PyGILState_Ensure();
    PyObject *dict = PyDict_New();
    if (!dict) {
        ctx->has_py_err = 1;
        PyGILState_Release(gstate);
        return;
    }

    PyObject *kind = PyLong_FromLong((long)ev->kind);
    PyObject *text = py_from_str_view(ev->text);
    PyObject *uid = py_from_str_view(ev->utterance_id);
    PyObject *lang = py_from_str_view(ev->language);
    PyObject *errmsg = py_from_str_view(ev->error_message);
    PyObject *isfinal = PyBool_FromLong((long)ev->is_final);
    if (!kind || !text || !uid || !lang || !errmsg || !isfinal) {
        Py_XDECREF(kind);
        Py_XDECREF(text);
        Py_XDECREF(uid);
        Py_XDECREF(lang);
        Py_XDECREF(errmsg);
        Py_XDECREF(isfinal);
        Py_DECREF(dict);
        ctx->has_py_err = 1;
        PyGILState_Release(gstate);
        return;
    }

    PyDict_SetItemString(dict, "kind", kind);
    PyDict_SetItemString(dict, "text", text);
    PyDict_SetItemString(dict, "utterance_id", uid);
    PyDict_SetItemString(dict, "language", lang);
    PyDict_SetItemString(dict, "error_message", errmsg);
    PyDict_SetItemString(dict, "is_final", isfinal);
    Py_DECREF(kind);
    Py_DECREF(text);
    Py_DECREF(uid);
    Py_DECREF(lang);
    Py_DECREF(errmsg);
    Py_DECREF(isfinal);

    PyObject *res = PyObject_CallOneArg(ctx->cb, dict);
    Py_DECREF(dict);
    if (!res) {
        ctx->has_py_err = 1;
        PyGILState_Release(gstate);
        return;
    }
    Py_DECREF(res);
    PyGILState_Release(gstate);
}

static void PyAudioStream_dealloc(PyAudioStreamObject *self) {
    if (self->handle) {
        wp_audio_stream_t *h = self->handle;
        self->handle = NULL;
        Py_BEGIN_ALLOW_THREADS
        wp_audio_stream_destroy(h);
        Py_END_ALLOW_THREADS
    }
    Py_CLEAR(self->ctx.cb);
    Py_CLEAR(self->client_ref);
    Py_TYPE(self)->tp_free((PyObject *)self);
}

static PyObject *PyAudioStream_push(PyAudioStreamObject *self, PyObject *args) {
    if (!self->handle) {
        PyErr_SetString(PyExc_RuntimeError, "AudioStream is closed");
        return NULL;
    }
    Py_buffer data_view;
    memset(&data_view, 0, sizeof(data_view));
    if (!PyArg_ParseTuple(args, "y*", &data_view)) return NULL;

    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = WP_OK;
    const uint8_t *ptr = (data_view.len > 0) ? (const uint8_t *)data_view.buf : NULL;
    size_t len = (data_view.len > 0) ? (size_t)data_view.len : 0u;
    self->ctx.has_py_err = 0;
    Py_BEGIN_ALLOW_THREADS
    rc = wp_audio_stream_push(self->handle, ptr, len, &err);
    Py_END_ALLOW_THREADS
    PyBuffer_Release(&data_view);

    if (self->ctx.has_py_err || PyErr_Occurred()) {
        wp_error_reset(&err);
        return NULL;
    }
    if (rc != WP_OK) return raise_wp_error(rc, &err);
    wp_error_reset(&err);
    Py_RETURN_NONE;
}

static PyObject *PyAudioStream_finish(PyAudioStreamObject *self, PyObject *args) {
    (void)args;
    if (!self->handle) {
        PyErr_SetString(PyExc_RuntimeError, "AudioStream is closed");
        return NULL;
    }
    wp_owned_str_t out;
    memset(&out, 0, sizeof(out));
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = WP_OK;
    self->ctx.has_py_err = 0;
    Py_BEGIN_ALLOW_THREADS
    rc = wp_audio_stream_finish(self->handle, &out, &err);
    Py_END_ALLOW_THREADS

    if (self->ctx.has_py_err || PyErr_Occurred()) {
        wp_owned_str_free(&out);
        wp_error_reset(&err);
        return NULL;
    }
    if (rc != WP_OK) {
        wp_owned_str_free(&out);
        return raise_wp_error(rc, &err);
    }
    wp_error_reset(&err);
    return py_from_owned_str(&out);
}

static PyObject *PyAudioStream_cancel(PyAudioStreamObject *self, PyObject *args) {
    (void)args;
    if (!self->handle) Py_RETURN_NONE;
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = WP_OK;
    Py_BEGIN_ALLOW_THREADS
    rc = wp_audio_stream_cancel(self->handle, &err);
    Py_END_ALLOW_THREADS
    if (rc != WP_OK) return raise_wp_error(rc, &err);
    wp_error_reset(&err);
    Py_RETURN_NONE;
}

static PyObject *PyAudioStream_close(PyAudioStreamObject *self, PyObject *args) {
    (void)args;
    if (self->handle) {
        wp_audio_stream_t *h = self->handle;
        self->handle = NULL;
        Py_BEGIN_ALLOW_THREADS
        wp_audio_stream_destroy(h);
        Py_END_ALLOW_THREADS
    }
    Py_CLEAR(self->ctx.cb);
    Py_CLEAR(self->client_ref);
    Py_RETURN_NONE;
}

static PyMethodDef PyAudioStream_methods[] = {
    {"push", (PyCFunction)PyAudioStream_push, METH_VARARGS, "Push audio chunk into stream"},
    {"finish", (PyCFunction)PyAudioStream_finish, METH_NOARGS, "Finish audio stream and return result JSON"},
    {"cancel", (PyCFunction)PyAudioStream_cancel, METH_NOARGS, "Cancel active audio stream"},
    {"close", (PyCFunction)PyAudioStream_close, METH_NOARGS, "Close and release native audio stream"},
    {NULL, NULL, 0, NULL}
};

static PyTypeObject PyAudioStreamType = {
    PyVarObject_HEAD_INIT(NULL, 0)
    .tp_name = "webaiprovider._core.AudioStream",
    .tp_basicsize = sizeof(PyAudioStreamObject),
    .tp_itemsize = 0,
    .tp_dealloc = (destructor)PyAudioStream_dealloc,
    .tp_flags = Py_TPFLAGS_DEFAULT,
    .tp_doc = "Native streaming audio transcription session",
    .tp_methods = PyAudioStream_methods,
    .tp_new = PyType_GenericNew,
};

static PyObject *PyClient_audio_open_stream(PyClientObject *self, PyObject *args, PyObject *kwds) {
    static char *kwlist[] = {
        "on_event", "format", "sample_rate", "channels", "bits_per_sample", "language", "cancel_token", NULL
    };
    PyObject *cb = Py_None;
    PyObject *fmt_obj = Py_None;
    unsigned int sample_rate = 16000u;
    unsigned int channels = 1u;
    unsigned int bits_per_sample = 16u;
    const char *lang = "";
    Py_ssize_t lang_len = 0;
    PyObject *cancel_obj = Py_None;
    if (!PyArg_ParseTupleAndKeywords(
            args, kwds, "|OOIIIs#O", kwlist, &cb, &fmt_obj, &sample_rate, &channels, &bits_per_sample,
            &lang, &lang_len, &cancel_obj)) {
        return NULL;
    }
    if (cb != Py_None && !PyCallable_Check(cb)) {
        PyErr_SetString(PyExc_TypeError, "on_event must be callable or None");
        return NULL;
    }
    wp_audio_format_t fmt = WP_AUDIO_PCM16;
    if (parse_audio_format_arg(fmt_obj, &fmt) < 0) return NULL;
    wp_cancel_token_t *ctok = parse_optional_cancel_token(cancel_obj);
    if (PyErr_Occurred()) return NULL;

    PyAudioStreamObject *stream_obj = PyObject_New(PyAudioStreamObject, &PyAudioStreamType);
    if (!stream_obj) return NULL;
    stream_obj->client_ref = NULL;
    stream_obj->ctx.cb = NULL;
    stream_obj->ctx.has_py_err = 0;
    stream_obj->handle = NULL;
    if (cb != Py_None) {
        Py_INCREF(cb);
        stream_obj->ctx.cb = cb;
    }
    Py_INCREF((PyObject *)self);
    stream_obj->client_ref = (PyObject *)self;

    wp_audio_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.format = fmt;
    cfg.sample_rate_hz = (uint32_t)sample_rate;
    cfg.channels = (uint16_t)channels;
    cfg.bits_per_sample = (uint16_t)bits_per_sample;
    cfg.language_hint = str_view_from_c(lang, lang_len);

    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = WP_OK;
    wp_audio_event_fn fn = (cb != Py_None) ? on_py_audio_event : NULL;
    Py_BEGIN_ALLOW_THREADS
    rc = wp_audio_open_stream(
        self->handle, &cfg, fn, &stream_obj->ctx, ctok, &stream_obj->handle, &err
    );
    Py_END_ALLOW_THREADS

    if (stream_obj->ctx.has_py_err || PyErr_Occurred()) {
        wp_error_reset(&err);
        Py_DECREF(stream_obj);
        return NULL;
    }
    if (rc != WP_OK) {
        Py_DECREF(stream_obj);
        return raise_wp_error(rc, &err);
    }
    wp_error_reset(&err);
    return (PyObject *)stream_obj;
}

static PyObject *PyClient_audio_transcribe(PyClientObject *self, PyObject *args, PyObject *kwds) {
    static char *kwlist[] = {
        "audio", "format", "sample_rate", "channels", "bits_per_sample", "language", "cancel_token", NULL
    };
    Py_buffer data_view;
    memset(&data_view, 0, sizeof(data_view));
    PyObject *fmt_obj = Py_None;
    unsigned int sample_rate = 16000u;
    unsigned int channels = 1u;
    unsigned int bits_per_sample = 16u;
    const char *lang = "";
    Py_ssize_t lang_len = 0;
    PyObject *cancel_obj = Py_None;
    if (!PyArg_ParseTupleAndKeywords(
            args, kwds, "y*|OIIIs#O", kwlist, &data_view, &fmt_obj, &sample_rate, &channels,
            &bits_per_sample, &lang, &lang_len, &cancel_obj)) {
        return NULL;
    }
    wp_audio_format_t fmt = WP_AUDIO_PCM16;
    if (parse_audio_format_arg(fmt_obj, &fmt) < 0) {
        PyBuffer_Release(&data_view);
        return NULL;
    }
    wp_cancel_token_t *ctok = parse_optional_cancel_token(cancel_obj);
    if (PyErr_Occurred()) {
        PyBuffer_Release(&data_view);
        return NULL;
    }

    wp_audio_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.format = fmt;
    cfg.sample_rate_hz = (uint32_t)sample_rate;
    cfg.channels = (uint16_t)channels;
    cfg.bits_per_sample = (uint16_t)bits_per_sample;
    cfg.language_hint = str_view_from_c(lang, lang_len);

    wp_owned_str_t out;
    memset(&out, 0, sizeof(out));
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = WP_OK;
    const uint8_t *ptr = (data_view.len > 0) ? (const uint8_t *)data_view.buf : NULL;
    size_t len = (data_view.len > 0) ? (size_t)data_view.len : 0u;
    Py_BEGIN_ALLOW_THREADS
    rc = wp_audio_transcribe(self->handle, ptr, len, &cfg, ctok, &out, &err);
    Py_END_ALLOW_THREADS
    PyBuffer_Release(&data_view);
    if (rc != WP_OK) {
        wp_owned_str_free(&out);
        return raise_wp_error(rc, &err);
    }
    wp_error_reset(&err);
    return py_from_owned_str(&out);
}

static PyObject *PyClient_audio_transcribe_stream(PyClientObject *self, PyObject *args, PyObject *kwds) {
    static char *kwlist[] = {
        "audio", "on_event", "format", "sample_rate", "channels", "bits_per_sample", "language", "cancel_token", NULL
    };
    Py_buffer data_view;
    memset(&data_view, 0, sizeof(data_view));
    PyObject *cb = Py_None;
    PyObject *fmt_obj = Py_None;
    unsigned int sample_rate = 16000u;
    unsigned int channels = 1u;
    unsigned int bits_per_sample = 16u;
    const char *lang = "";
    Py_ssize_t lang_len = 0;
    PyObject *cancel_obj = Py_None;
    if (!PyArg_ParseTupleAndKeywords(
            args, kwds, "y*O|OIIIs#O", kwlist, &data_view, &cb, &fmt_obj, &sample_rate, &channels,
            &bits_per_sample, &lang, &lang_len, &cancel_obj)) {
        return NULL;
    }
    if (cb != Py_None && !PyCallable_Check(cb)) {
        PyBuffer_Release(&data_view);
        PyErr_SetString(PyExc_TypeError, "on_event must be callable or None");
        return NULL;
    }
    wp_audio_format_t fmt = WP_AUDIO_PCM16;
    if (parse_audio_format_arg(fmt_obj, &fmt) < 0) {
        PyBuffer_Release(&data_view);
        return NULL;
    }
    wp_cancel_token_t *ctok = parse_optional_cancel_token(cancel_obj);
    if (PyErr_Occurred()) {
        PyBuffer_Release(&data_view);
        return NULL;
    }

    wp_audio_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.format = fmt;
    cfg.sample_rate_hz = (uint32_t)sample_rate;
    cfg.channels = (uint16_t)channels;
    cfg.bits_per_sample = (uint16_t)bits_per_sample;
    cfg.language_hint = str_view_from_c(lang, lang_len);

    audio_cb_ctx_t actx;
    actx.cb = (cb != Py_None) ? cb : NULL;
    actx.has_py_err = 0;

    wp_owned_str_t out;
    memset(&out, 0, sizeof(out));
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = WP_OK;
    const uint8_t *ptr = (data_view.len > 0) ? (const uint8_t *)data_view.buf : NULL;
    size_t len = (data_view.len > 0) ? (size_t)data_view.len : 0u;
    wp_audio_event_fn fn = (cb != Py_None) ? on_py_audio_event : NULL;
    Py_BEGIN_ALLOW_THREADS
    rc = wp_audio_transcribe_stream(self->handle, ptr, len, &cfg, fn, &actx, ctok, &out, &err);
    Py_END_ALLOW_THREADS
    PyBuffer_Release(&data_view);

    if (actx.has_py_err || PyErr_Occurred()) {
        wp_owned_str_free(&out);
        wp_error_reset(&err);
        return NULL;
    }
    if (rc != WP_OK) {
        wp_owned_str_free(&out);
        return raise_wp_error(rc, &err);
    }
    wp_error_reset(&err);
    return py_from_owned_str(&out);
}

/* --- SentinelRuntime type --- */

typedef struct {
    PyObject_HEAD
    wp_sentinel_runtime_t *handle;
} PySentinelRuntimeObject;

static void PySentinelRuntime_dealloc(PySentinelRuntimeObject *self) {
    if (self->handle) {
        wp_sentinel_runtime_destroy(self->handle);
        self->handle = NULL;
    }
    Py_TYPE(self)->tp_free((PyObject *)self);
}

static int PySentinelRuntime_init(PySentinelRuntimeObject *self, PyObject *args, PyObject *kwds) {
    (void)kwds;
    if (!PyArg_ParseTuple(args, "")) return -1;
    if (self->handle) {
        wp_sentinel_runtime_destroy(self->handle);
        self->handle = NULL;
    }
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = wp_sentinel_runtime_create(&self->handle, &err);
    if (rc != WP_OK) {
        raise_wp_error(rc, &err);
        return -1;
    }
    wp_error_reset(&err);
    return 0;
}

static PyObject *PySentinelRuntime_build_requirement_token(
    PySentinelRuntimeObject *self, PyObject *args, PyObject *kwds
) {
    static char *kwlist[] = {"persona", "flow", "user_agent", NULL};
    const char *persona = "chatgpt-freeaccount";
    Py_ssize_t persona_len = 19;
    const char *flow = "chat_requirements";
    Py_ssize_t flow_len = 17;
    const char *ua = "";
    Py_ssize_t ua_len = 0;
    if (!PyArg_ParseTupleAndKeywords(
            args, kwds, "|s#s#s#", kwlist, &persona, &persona_len, &flow, &flow_len, &ua, &ua_len)) {
        return NULL;
    }
    wp_owned_str_t out;
    memset(&out, 0, sizeof(out));
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = WP_OK;
    wp_str_view_t pv = str_view_from_c(persona, persona_len);
    wp_str_view_t fv = str_view_from_c(flow, flow_len);
    wp_str_view_t uv = str_view_from_c(ua, ua_len);
    Py_BEGIN_ALLOW_THREADS
    rc = wp_sentinel_runtime_build_requirement_token(self->handle, pv, fv, uv, &out, &err);
    Py_END_ALLOW_THREADS
    if (rc != WP_OK) {
        wp_owned_str_free(&out);
        return raise_wp_error(rc, &err);
    }
    wp_error_reset(&err);
    return py_from_owned_str(&out);
}

static PyObject *PySentinelRuntime_solve_challenge(
    PySentinelRuntimeObject *self, PyObject *args, PyObject *kwds
) {
    static char *kwlist[] = {"req_json", "user_agent", "cached_token", NULL};
    const char *rj = NULL;
    Py_ssize_t rj_len = 0;
    const char *ua = "";
    Py_ssize_t ua_len = 0;
    const char *ct = "";
    Py_ssize_t ct_len = 0;
    if (!PyArg_ParseTupleAndKeywords(
            args, kwds, "s#|s#s#", kwlist, &rj, &rj_len, &ua, &ua_len, &ct, &ct_len)) {
        return NULL;
    }
    wp_owned_str_t out;
    memset(&out, 0, sizeof(out));
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = WP_OK;
    wp_str_view_t rv = str_view_from_c(rj, rj_len);
    wp_str_view_t uv = str_view_from_c(ua, ua_len);
    wp_str_view_t cv = str_view_from_c(ct, ct_len);
    Py_BEGIN_ALLOW_THREADS
    rc = wp_sentinel_runtime_solve_challenge(self->handle, rv, uv, cv, &out, &err);
    Py_END_ALLOW_THREADS
    if (rc != WP_OK) {
        wp_owned_str_free(&out);
        return raise_wp_error(rc, &err);
    }
    wp_error_reset(&err);
    return py_from_owned_str(&out);
}

static PyObject *PySentinelRuntime_clear(PySentinelRuntimeObject *self, PyObject *args) {
    (void)args;
    wp_status_t rc = wp_sentinel_runtime_clear(self->handle);
    if (rc != WP_OK) return raise_wp_error(rc, NULL);
    Py_RETURN_NONE;
}

static PyMethodDef PySentinelRuntime_methods[] = {
    {
        "build_requirement_token",
        (PyCFunction)PySentinelRuntime_build_requirement_token,
        METH_VARARGS | METH_KEYWORDS,
        "Build ChatGPT Sentinel requirements token",
    },
    {
        "solve_challenge",
        (PyCFunction)PySentinelRuntime_solve_challenge,
        METH_VARARGS | METH_KEYWORDS,
        "Solve ChatGPT Sentinel challenge bundle",
    },
    {"clear", (PyCFunction)PySentinelRuntime_clear, METH_NOARGS, "Clear cached Sentinel SDK spec"},
    {NULL, NULL, 0, NULL}
};

static PyTypeObject PySentinelRuntimeType = {
    PyVarObject_HEAD_INIT(NULL, 0)
    .tp_name = "webaiprovider._core.SentinelRuntime",
    .tp_basicsize = sizeof(PySentinelRuntimeObject),
    .tp_itemsize = 0,
    .tp_dealloc = (destructor)PySentinelRuntime_dealloc,
    .tp_flags = Py_TPFLAGS_DEFAULT,
    .tp_doc = "Native ChatGPT Sentinel VM and PoW runtime",
    .tp_methods = PySentinelRuntime_methods,
    .tp_init = (initproc)PySentinelRuntime_init,
    .tp_new = PyType_GenericNew,
};

typedef struct {
    PyObject *cb;
    int has_py_err;
} stream_cb_ctx_t;

static int on_py_stream_event(const wp_stream_event_t *ev, void *userdata) {
    stream_cb_ctx_t *ctx = (stream_cb_ctx_t *)userdata;
    if (ctx->has_py_err) return 1;

    PyGILState_STATE gstate = PyGILState_Ensure();
    PyObject *dict = PyDict_New();
    if (!dict) {
        ctx->has_py_err = 1;
        PyGILState_Release(gstate);
        return 1;
    }

    PyObject *kind = PyLong_FromLong((long)ev->kind);
    PyObject *opst = PyLong_FromLong((long)ev->operation_state);
    PyObject *pid = py_from_str_view(ev->part_id);
    PyObject *txt = py_from_str_view(ev->text);
    PyObject *meta = py_from_str_view(ev->metadata_json);
    PyObject *rst = PyLong_FromLong((long)ev->research_status);
    if (!kind || !opst || !pid || !txt || !meta || !rst) {
        Py_XDECREF(kind);
        Py_XDECREF(opst);
        Py_XDECREF(pid);
        Py_XDECREF(txt);
        Py_XDECREF(meta);
        Py_XDECREF(rst);
        Py_DECREF(dict);
        ctx->has_py_err = 1;
        PyGILState_Release(gstate);
        return 1;
    }

    PyDict_SetItemString(dict, "kind", kind);
    PyDict_SetItemString(dict, "operation_state", opst);
    PyDict_SetItemString(dict, "part_id", pid);
    PyDict_SetItemString(dict, "text", txt);
    PyDict_SetItemString(dict, "metadata_json", meta);
    PyDict_SetItemString(dict, "research_status", rst);
    Py_DECREF(kind);
    Py_DECREF(opst);
    Py_DECREF(pid);
    Py_DECREF(txt);
    Py_DECREF(meta);
    Py_DECREF(rst);

    PyObject *res = PyObject_CallOneArg(ctx->cb, dict);
    Py_DECREF(dict);
    if (!res) {
        ctx->has_py_err = 1;
        PyGILState_Release(gstate);
        return 1;
    }
    int cont = PyObject_IsTrue(res);
    Py_DECREF(res);
    if (cont < 0) {
        ctx->has_py_err = 1;
        PyGILState_Release(gstate);
        return 1;
    }
    PyGILState_Release(gstate);
    return cont ? 0 : 1;
}

typedef struct {
    PyObject *path_obj;
    PyObject *name_obj;
    PyObject *mime_obj;
    Py_buffer buf;
    int has_buf;
} py_attachment_pin_t;

static void release_attachment_pins(py_attachment_pin_t *pins, Py_ssize_t count) {
    if (!pins) return;
    for (Py_ssize_t i = 0; i < count; ++i) {
        if (pins[i].has_buf) PyBuffer_Release(&pins[i].buf);
        Py_XDECREF(pins[i].path_obj);
        Py_XDECREF(pins[i].name_obj);
        Py_XDECREF(pins[i].mime_obj);
    }
    free(pins);
}

static int parse_attachment_str_attr(
    PyObject *item,
    const char *dict_key,
    PyObject **out_utf8,
    wp_str_view_t *out_view
) {
    PyObject *val = PyMapping_Check(item) ? PyMapping_GetItemString(item, dict_key) : NULL;
    if (!val) {
        PyErr_Clear();
        val = PyObject_GetAttrString(item, dict_key);
        if (!val) {
            PyErr_Clear();
            return 0;
        }
    }
    if (val == Py_None) {
        Py_DECREF(val);
        return 0;
    }
    PyObject *str_obj = PyUnicode_Check(val) ? val : PyObject_Str(val);
    if (str_obj != val) Py_DECREF(val);
    if (!str_obj) return -1;
    PyObject *utf8 = PyUnicode_AsUTF8String(str_obj);
    Py_DECREF(str_obj);
    if (!utf8) return -1;
    char *buf = NULL;
    Py_ssize_t len = 0;
    if (PyBytes_AsStringAndSize(utf8, &buf, &len) < 0) {
        Py_DECREF(utf8);
        return -1;
    }
    *out_utf8 = utf8;
    *out_view = str_view_from_c(buf, len);
    return 0;
}

static PyObject *PyClient_chats_send_stream(PyClientObject *self, PyObject *args, PyObject *kwds) {
    static char *kwlist[] = {
        "prompt",
        "on_event",
        "chat_id",
        "model",
        "effort",
        "tool",
        "temporary",
        "cancel_token",
        "action",
        "target_message_id",
        "tool_timeout_ms",
        "project_id",
        "attachments",
        NULL
    };
    const char *prompt = NULL;
    Py_ssize_t prompt_len = 0;
    PyObject *cb = NULL;
    const char *chat_id = "";
    Py_ssize_t chat_id_len = 0;
    const char *model = "";
    Py_ssize_t model_len = 0;
    const char *effort = "";
    Py_ssize_t effort_len = 0;
    int tool = 0;
    int temporary = 0;
    PyObject *cancel_obj = Py_None;
    int action = 0;
    const char *target_message_id = "";
    Py_ssize_t target_message_id_len = 0;
    unsigned int tool_timeout_ms = 0;
    const char *project_id = "";
    Py_ssize_t project_id_len = 0;
    PyObject *attachments_obj = Py_None;

    if (!PyArg_ParseTupleAndKeywords(
            args,
            kwds,
            "s#O|s#s#s#ipOis#Is#O",
            kwlist,
            &prompt,
            &prompt_len,
            &cb,
            &chat_id,
            &chat_id_len,
            &model,
            &model_len,
            &effort,
            &effort_len,
            &tool,
            &temporary,
            &cancel_obj,
            &action,
            &target_message_id,
            &target_message_id_len,
            &tool_timeout_ms,
            &project_id,
            &project_id_len,
            &attachments_obj)) {
        return NULL;
    }
    if (!PyCallable_Check(cb)) {
        PyErr_SetString(PyExc_TypeError, "on_event must be callable");
        return NULL;
    }
    wp_cancel_token_t *ctok = parse_optional_cancel_token(cancel_obj);
    if (PyErr_Occurred()) return NULL;

    wp_attachment_input_t *att_arr = NULL;
    py_attachment_pin_t *att_pins = NULL;
    Py_ssize_t att_count = 0;
    if (attachments_obj && attachments_obj != Py_None) {
        PyObject *seq = PySequence_Fast(attachments_obj, "attachments must be a sequence");
        if (!seq) return NULL;
        att_count = PySequence_Fast_GET_SIZE(seq);
        if (att_count > 0) {
            att_arr = (wp_attachment_input_t *)calloc((size_t)att_count, sizeof(wp_attachment_input_t));
            att_pins = (py_attachment_pin_t *)calloc((size_t)att_count, sizeof(py_attachment_pin_t));
            if (!att_arr || !att_pins) {
                free(att_arr);
                free(att_pins);
                Py_DECREF(seq);
                return PyErr_NoMemory();
            }
            PyObject **items = PySequence_Fast_ITEMS(seq);
            for (Py_ssize_t i = 0; i < att_count; ++i) {
                PyObject *item = items[i];
                if (PyUnicode_Check(item)) {
                    PyObject *utf8 = PyUnicode_AsUTF8String(item);
                    if (!utf8) {
                        free(att_arr);
                        release_attachment_pins(att_pins, i);
                        Py_DECREF(seq);
                        return NULL;
                    }
                    char *pbuf = NULL;
                    Py_ssize_t plen = 0;
                    if (PyBytes_AsStringAndSize(utf8, &pbuf, &plen) < 0) {
                        Py_DECREF(utf8);
                        free(att_arr);
                        release_attachment_pins(att_pins, i);
                        Py_DECREF(seq);
                        return NULL;
                    }
                    att_pins[i].path_obj = utf8;
                    att_arr[i].path = str_view_from_c(pbuf, plen);
                } else {
                    if (parse_attachment_str_attr(item, "path", &att_pins[i].path_obj, &att_arr[i].path) < 0 ||
                        parse_attachment_str_attr(item, "name", &att_pins[i].name_obj, &att_arr[i].name) < 0 ||
                        parse_attachment_str_attr(item, "mime_type", &att_pins[i].mime_obj, &att_arr[i].mime_type) < 0) {
                        free(att_arr);
                        release_attachment_pins(att_pins, i + 1);
                        Py_DECREF(seq);
                        return NULL;
                    }
                    if (!att_pins[i].name_obj) {
                        if (parse_attachment_str_attr(item, "filename", &att_pins[i].name_obj, &att_arr[i].name) < 0) {
                            free(att_arr);
                            release_attachment_pins(att_pins, i + 1);
                            Py_DECREF(seq);
                            return NULL;
                        }
                    }
                    PyObject *data_obj = PyMapping_Check(item) ? PyMapping_GetItemString(item, "data") : NULL;
                    if (!data_obj) {
                        PyErr_Clear();
                        data_obj = PyObject_GetAttrString(item, "data");
                        if (!data_obj) PyErr_Clear();
                    }
                    if (data_obj && data_obj != Py_None) {
                        if (PyObject_GetBuffer(data_obj, &att_pins[i].buf, PyBUF_SIMPLE) < 0) {
                            Py_DECREF(data_obj);
                            free(att_arr);
                            release_attachment_pins(att_pins, i + 1);
                            Py_DECREF(seq);
                            return NULL;
                        }
                        att_pins[i].has_buf = 1;
                        att_arr[i].data = (att_pins[i].buf.len > 0) ? (const uint8_t *)att_pins[i].buf.buf : NULL;
                        att_arr[i].data_len = (att_pins[i].buf.len > 0) ? (size_t)att_pins[i].buf.len : 0u;
                    }
                    Py_XDECREF(data_obj);
                }
            }
        }
        Py_DECREF(seq);
    }

    wp_chat_send_options_t opts;
    wp_chat_send_options_init(&opts);
    opts.chat_id = str_view_from_c(chat_id, chat_id_len);
    opts.prompt = str_view_from_c(prompt, prompt_len);
    opts.model = str_view_from_c(model, model_len);
    opts.effort = str_view_from_c(effort, effort_len);
    opts.tool = (wp_tool_kind_t)tool;
    opts.tool_timeout_ms = (uint32_t)tool_timeout_ms;
    opts.temporary = temporary ? 1u : 0u;
    opts.cancel_token = ctok;
    opts.action = (wp_message_action_t)action;
    opts.target_message_id = str_view_from_c(target_message_id, target_message_id_len);
    opts.attachments = att_arr;
    opts.attachment_count = (size_t)att_count;
    opts.project_id = str_view_from_c(project_id, project_id_len);

    wp_timing_snapshot_t timing;
    memset(&timing, 0, sizeof(timing));
    timing.struct_size = (uint32_t)sizeof(timing);

    wp_error_t err;
    wp_error_init(&err);

    stream_cb_ctx_t ctx;
    ctx.cb = cb;
    ctx.has_py_err = 0;

    wp_status_t rc = WP_OK;
    Py_BEGIN_ALLOW_THREADS
    rc = wp_chats_send_stream(
        self->handle, &opts, on_py_stream_event, &ctx, &timing, &err
    );
    Py_END_ALLOW_THREADS

    free(att_arr);
    release_attachment_pins(att_pins, att_count);

    if (ctx.has_py_err || PyErr_Occurred()) {
        wp_error_reset(&err);
        return NULL;
    }
    if (rc != WP_OK) {
        return raise_wp_error(rc, &err);
    }
    wp_error_reset(&err);

    return Py_BuildValue(
        "{s:d,s:d,s:d,s:d,s:d,s:d,s:d,s:K,s:K}",
        "dns_ms", timing.dns_ms,
        "tcp_connect_ms", timing.tcp_connect_ms,
        "tls_connect_ms", timing.tls_connect_ms,
        "ready_ms", timing.ready_ms,
        "first_byte_ms", timing.first_byte_ms,
        "response_wait_ms", timing.response_wait_ms,
        "total_ms", timing.total_ms,
        "connections_reused", (unsigned long long)timing.connections_reused,
        "connections_opened", (unsigned long long)timing.connections_opened
    );
}

static PyMethodDef PyClient_methods[] = {
    {"open", (PyCFunction)PyClient_open, METH_NOARGS, "Open and verify session"},
    {"close", (PyCFunction)PyClient_close, METH_NOARGS, "Close client"},
    {"lifecycle_state", (PyCFunction)PyClient_lifecycle_state, METH_NOARGS, "Current lifecycle state"},
    {"provider", (PyCFunction)PyClient_provider, METH_NOARGS, "Provider canonical name"},
    {"capabilities", (PyCFunction)PyClient_capabilities, METH_NOARGS, "Capability bitmask"},
    {"has_capability", (PyCFunction)PyClient_has_capability, METH_VARARGS, "Check capability flag"},
    {"account_verify", (PyCFunction)PyClient_account_verify, METH_NOARGS, "Verify account and return JSON"},
    {"models_list", (PyCFunction)PyClient_models_list, METH_VARARGS | METH_KEYWORDS, "Fetch model catalog JSON"},
    {"chats_prepare", (PyCFunction)PyClient_chats_prepare, METH_VARARGS, "Prepare chat and return JSON"},
    {"chats_list_page", (PyCFunction)PyClient_chats_list_page, METH_VARARGS | METH_KEYWORDS, "List conversations JSON"},
    {"chats_get", (PyCFunction)PyClient_chats_get, METH_VARARGS, "Get conversation JSON"},
    {"chats_rename", (PyCFunction)PyClient_chats_rename, METH_VARARGS, "Rename conversation"},
    {"chats_delete", (PyCFunction)PyClient_chats_delete, METH_VARARGS, "Delete conversation"},
    {"chats_branch", (PyCFunction)PyClient_chats_branch, METH_VARARGS, "Branch conversation"},
    {"chats_move_to_project", (PyCFunction)PyClient_chats_move_to_project, METH_VARARGS | METH_KEYWORDS, "Move chat to project or detach"},
    {"chats_download_resource", (PyCFunction)PyClient_chats_download_resource, METH_VARARGS, "Download chat resource bytes and MIME type"},
    {"projects_list_page", (PyCFunction)PyClient_projects_list_page, METH_VARARGS | METH_KEYWORDS, "List projects JSON"},
    {"projects_get", (PyCFunction)PyClient_projects_get, METH_VARARGS, "Get project JSON"},
    {"projects_list_chats", (PyCFunction)PyClient_projects_list_chats, METH_VARARGS | METH_KEYWORDS, "List chats in project JSON"},
    {"projects_options", (PyCFunction)PyClient_projects_options, METH_NOARGS, "Get project options JSON"},
    {"projects_create", (PyCFunction)PyClient_projects_create, METH_VARARGS | METH_KEYWORDS, "Create project JSON"},
    {"projects_update", (PyCFunction)PyClient_projects_update, METH_VARARGS | METH_KEYWORDS, "Update project JSON"},
    {"projects_delete", (PyCFunction)PyClient_projects_delete, METH_VARARGS, "Delete project"},
    {"projects_attachments_list", (PyCFunction)PyClient_projects_attachments_list, METH_VARARGS, "List project attachments JSON"},
    {"projects_attachments_upload", (PyCFunction)PyClient_projects_attachments_upload, METH_VARARGS | METH_KEYWORDS, "Upload project attachment JSON"},
    {"projects_attachments_delete", (PyCFunction)PyClient_projects_attachments_delete, METH_VARARGS, "Delete project attachment"},
    {"audio_limits", (PyCFunction)PyClient_audio_limits, METH_NOARGS, "Get audio limits JSON"},
    {"audio_open_stream", (PyCFunction)PyClient_audio_open_stream, METH_VARARGS | METH_KEYWORDS, "Open live transcription stream"},
    {"audio_transcribe", (PyCFunction)PyClient_audio_transcribe, METH_VARARGS | METH_KEYWORDS, "Transcribe audio bytes"},
    {"audio_transcribe_stream", (PyCFunction)PyClient_audio_transcribe_stream, METH_VARARGS | METH_KEYWORDS, "Transcribe audio bytes with event callbacks"},
    {"research_start", (PyCFunction)PyClient_research_start, METH_VARARGS | METH_KEYWORDS, "Start deep research session"},
    {"research_approve", (PyCFunction)PyClient_research_approve, METH_VARARGS | METH_KEYWORDS, "Approve deep research plan"},
    {"research_poll", (PyCFunction)PyClient_research_poll, METH_VARARGS | METH_KEYWORDS, "Poll deep research session"},
    {"research_cancel", (PyCFunction)PyClient_research_cancel, METH_VARARGS, "Cancel deep research"},
    {"chats_send_stream", (PyCFunction)PyClient_chats_send_stream, METH_VARARGS | METH_KEYWORDS, "Stream response events"},
    {NULL, NULL, 0, NULL}
};

static PyTypeObject PyClientType = {
    PyVarObject_HEAD_INIT(NULL, 0)
    .tp_name = "webaiprovider._core.Client",
    .tp_basicsize = sizeof(PyClientObject),
    .tp_itemsize = 0,
    .tp_dealloc = (destructor)PyClient_dealloc,
    .tp_flags = Py_TPFLAGS_DEFAULT,
    .tp_doc = "Native provider client",
    .tp_methods = PyClient_methods,
    .tp_init = (initproc)PyClient_init,
    .tp_new = PyType_GenericNew,
};

static PyMethodDef core_methods[] = {
    {"abi_version", py_abi_version, METH_NOARGS, "Return packed ABI version"},
    {"version_string", py_version_string, METH_NOARGS, "Return native core version string"},
    {"status_code_name", py_status_code_name, METH_VARARGS, "Return snake_case status code name"},
    {"parse_provider", py_parse_provider, METH_VARARGS, "Parse provider name into wp_provider_type_t"},
    {"provider_name", py_provider_name, METH_VARARGS, "Return canonical provider name"},
    {"cookie_policy_info", py_cookie_policy_info, METH_VARARGS, "Get cookie policy metadata"},
    {"cookie_policy_validate", py_cookie_policy_validate, METH_VARARGS, "Validate provider cookies"},
    {"parse_retry_after_ms", py_parse_retry_after_ms, METH_VARARGS, "Parse Retry-After header into milliseconds"},
    {"lz4_compress", py_lz4_compress, METH_VARARGS, "Compress bytes with bounded LZ4"},
    {"lz4_decompress", py_lz4_decompress, METH_VARARGS, "Decompress bounded LZ4 payload"},
    {"sentinel_fnv1a_utf8", py_sentinel_fnv1a_utf8, METH_VARARGS, "Compute Sentinel FNV-1a avalanche hash"},
    {NULL, NULL, 0, NULL}
};

static struct PyModuleDef core_module = {
    PyModuleDef_HEAD_INIT,
    .m_name = "_core",
    .m_doc = "C99 CPython bridge over libwebaiprovider",
    .m_size = -1,
    .m_methods = core_methods,
};

static int add_constants(PyObject *mod) {
    const struct {
        const char *name;
        long value;
    } kConsts[] = {
        {"WP_OK", WP_OK},
        {"WP_ERR_INVALID_ARG", WP_ERR_INVALID_ARG},
        {"WP_ERR_OUT_OF_MEMORY", WP_ERR_OUT_OF_MEMORY},
        {"WP_ERR_BUFFER_TOO_SMALL", WP_ERR_BUFFER_TOO_SMALL},
        {"WP_ERR_ABI_MISMATCH", WP_ERR_ABI_MISMATCH},
        {"WP_ERR_INVALID_STATE", WP_ERR_INVALID_STATE},
        {"WP_ERR_CONFIGURATION", WP_ERR_CONFIGURATION},
        {"WP_ERR_CANCELLED", WP_ERR_CANCELLED},
        {"WP_ERR_UNSUPPORTED_OPERATION", WP_ERR_UNSUPPORTED_OPERATION},
        {"WP_ERR_AMBIGUOUS_MATCH", WP_ERR_AMBIGUOUS_MATCH},
        {"WP_ERR_PROVIDER", WP_ERR_PROVIDER},
        {"WP_ERR_REQUEST_NOT_SENT", WP_ERR_REQUEST_NOT_SENT},
        {"WP_ERR_STREAM", WP_ERR_STREAM},
        {"WP_ERR_FRAME_DECODE", WP_ERR_FRAME_DECODE},
        {"WP_ERR_REMOTE_NOT_FOUND", WP_ERR_REMOTE_NOT_FOUND},
        {"WP_ERR_COMPATIBILITY", WP_ERR_COMPATIBILITY},
        {"WP_ERR_AUTH", WP_ERR_AUTH},
        {"WP_ERR_ACCOUNT_PAUSED", WP_ERR_ACCOUNT_PAUSED},
        {"WP_ERR_FEATURE_UNAVAILABLE", WP_ERR_FEATURE_UNAVAILABLE},
        {"WP_ERR_RATE_LIMITED", WP_ERR_RATE_LIMITED},
        {"WP_ERR_CHAT_RATE_LIMIT", WP_ERR_CHAT_RATE_LIMIT},
        {"WP_ERR_PROMPT_TOO_LONG", WP_ERR_PROMPT_TOO_LONG},
        {"WP_ERR_CONTENT", WP_ERR_CONTENT},
        {"WP_ERR_AUDIO_VALIDATION", WP_ERR_AUDIO_VALIDATION},
        {"WP_ERR_TRANSCRIPTION", WP_ERR_TRANSCRIPTION},
        {"WP_PROVIDER_UNKNOWN", WP_PROVIDER_UNKNOWN},
        {"WP_PROVIDER_CHATGPT", WP_PROVIDER_CHATGPT},
        {"WP_PROVIDER_CLAUDE", WP_PROVIDER_CLAUDE},
        {"WP_PROVIDER_GEMINI", WP_PROVIDER_GEMINI},
        {"WP_PROVIDER_GROK", WP_PROVIDER_GROK},
        {"WP_CAP_NONE", WP_CAP_NONE},
        {"WP_CAP_CHAT", WP_CAP_CHAT},
        {"WP_CAP_TEMPORARY", WP_CAP_TEMPORARY},
        {"WP_CAP_HISTORY", WP_CAP_HISTORY},
        {"WP_CAP_RENAME", WP_CAP_RENAME},
        {"WP_CAP_DELETE", WP_CAP_DELETE},
        {"WP_CAP_AUTH", WP_CAP_AUTH},
        {"WP_CAP_ATTACHMENTS", WP_CAP_ATTACHMENTS},
        {"WP_CAP_RESOURCES", WP_CAP_RESOURCES},
        {"WP_CAP_PROJECTS", WP_CAP_PROJECTS},
        {"WP_CAP_PROJECT_CREATE", WP_CAP_PROJECT_CREATE},
        {"WP_CAP_PROJECT_UPDATE", WP_CAP_PROJECT_UPDATE},
        {"WP_CAP_PROJECT_DELETE", WP_CAP_PROJECT_DELETE},
        {"WP_CAP_PROJECT_MEMBERSHIP", WP_CAP_PROJECT_MEMBERSHIP},
        {"WP_CAP_MODELS", WP_CAP_MODELS},
        {"WP_CAP_EFFORT", WP_CAP_EFFORT},
        {"WP_CAP_MESSAGE_EDIT", WP_CAP_MESSAGE_EDIT},
        {"WP_CAP_MESSAGE_RETRY", WP_CAP_MESSAGE_RETRY},
        {"WP_CAP_CHAT_BRANCH", WP_CAP_CHAT_BRANCH},
        {"WP_CAP_WEB_SEARCH", WP_CAP_WEB_SEARCH},
        {"WP_CAP_IMAGE_GENERATION", WP_CAP_IMAGE_GENERATION},
        {"WP_CAP_DEEP_RESEARCH", WP_CAP_DEEP_RESEARCH},
        {"WP_CAP_TRANSCRIBE", WP_CAP_TRANSCRIBE},
        {"WP_LIFECYCLE_CREATED", WP_LIFECYCLE_CREATED},
        {"WP_LIFECYCLE_OPENING", WP_LIFECYCLE_OPENING},
        {"WP_LIFECYCLE_OPEN", WP_LIFECYCLE_OPEN},
        {"WP_LIFECYCLE_OPEN_FAILED", WP_LIFECYCLE_OPEN_FAILED},
        {"WP_LIFECYCLE_CLOSING", WP_LIFECYCLE_CLOSING},
        {"WP_LIFECYCLE_CLOSED", WP_LIFECYCLE_CLOSED},
        {"WP_LIFECYCLE_CLOSE_FAILED", WP_LIFECYCLE_CLOSE_FAILED},
        {"WP_OP_PENDING", WP_OP_PENDING},
        {"WP_OP_PREPARING", WP_OP_PREPARING},
        {"WP_OP_SENDING", WP_OP_SENDING},
        {"WP_OP_STREAMING", WP_OP_STREAMING},
        {"WP_OP_COMPLETED", WP_OP_COMPLETED},
        {"WP_OP_FAILED", WP_OP_FAILED},
        {"WP_OP_CANCELLED", WP_OP_CANCELLED},
        {"WP_EVENT_THINKING_BEGIN", WP_EVENT_THINKING_BEGIN},
        {"WP_EVENT_THINKING_DELTA", WP_EVENT_THINKING_DELTA},
        {"WP_EVENT_THINKING_REPLACE", WP_EVENT_THINKING_REPLACE},
        {"WP_EVENT_THINKING_END", WP_EVENT_THINKING_END},
        {"WP_EVENT_OUTPUT_BEGIN", WP_EVENT_OUTPUT_BEGIN},
        {"WP_EVENT_OUTPUT_DELTA", WP_EVENT_OUTPUT_DELTA},
        {"WP_EVENT_OUTPUT_REPLACE", WP_EVENT_OUTPUT_REPLACE},
        {"WP_EVENT_OUTPUT_END", WP_EVENT_OUTPUT_END},
        {"WP_EVENT_GENERATION_END", WP_EVENT_GENERATION_END},
        {"WP_EVENT_VERIFICATION_BEGIN", WP_EVENT_VERIFICATION_BEGIN},
        {"WP_EVENT_RESPONSE_PARTS_RESOLVED", WP_EVENT_RESPONSE_PARTS_RESOLVED},
        {"WP_EVENT_SOURCE_DISCOVERED", WP_EVENT_SOURCE_DISCOVERED},
        {"WP_EVENT_ARTIFACT_DISCOVERED", WP_EVENT_ARTIFACT_DISCOVERED},
        {"WP_EVENT_RESEARCH_PLAN_READY", WP_EVENT_RESEARCH_PLAN_READY},
        {"WP_EVENT_RESEARCH_PROGRESS", WP_EVENT_RESEARCH_PROGRESS},
        {"WP_EVENT_TOOL_EVENT", WP_EVENT_TOOL_EVENT},
        {"WP_EVENT_STATUS_TERMINAL", WP_EVENT_STATUS_TERMINAL},
        {"WP_RESEARCH_PLANNING", WP_RESEARCH_PLANNING},
        {"WP_RESEARCH_WAITING_FOR_APPROVAL", WP_RESEARCH_WAITING_FOR_APPROVAL},
        {"WP_RESEARCH_RUNNING", WP_RESEARCH_RUNNING},
        {"WP_RESEARCH_PAUSED", WP_RESEARCH_PAUSED},
        {"WP_RESEARCH_COMPLETED", WP_RESEARCH_COMPLETED},
        {"WP_RESEARCH_CANCELLED", WP_RESEARCH_CANCELLED},
        {"WP_RESEARCH_FAILED", WP_RESEARCH_FAILED},
        {"WP_TOOL_NONE", WP_TOOL_NONE},
        {"WP_TOOL_WEB_SEARCH", WP_TOOL_WEB_SEARCH},
        {"WP_TOOL_IMAGE_GENERATION", WP_TOOL_IMAGE_GENERATION},
        {"WP_TOOL_DEEP_RESEARCH", WP_TOOL_DEEP_RESEARCH},
        {"WP_ACTION_SEND", WP_ACTION_SEND},
        {"WP_ACTION_EDIT", WP_ACTION_EDIT},
        {"WP_ACTION_RETRY", WP_ACTION_RETRY},
        {"WP_AUDIO_UNKNOWN", WP_AUDIO_UNKNOWN},
        {"WP_AUDIO_PCM16", WP_AUDIO_PCM16},
        {"WP_AUDIO_WAV", WP_AUDIO_WAV},
        {"WP_AUDIO_OPUS", WP_AUDIO_OPUS},
        {"WP_AUDIO_WEBM_OPUS", WP_AUDIO_WEBM_OPUS},
        {"WP_AUDIO_OGG_VORBIS", WP_AUDIO_OGG_VORBIS},
        {"WP_AUDIO_MP4_AAC", WP_AUDIO_MP4_AAC},
        {"WP_TRANSCRIBE_SESSION_STARTED", WP_TRANSCRIBE_SESSION_STARTED},
        {"WP_TRANSCRIBE_SPEECH_STARTED", WP_TRANSCRIBE_SPEECH_STARTED},
        {"WP_TRANSCRIBE_SPEECH_STOPPED", WP_TRANSCRIBE_SPEECH_STOPPED},
        {"WP_TRANSCRIBE_PARTIAL", WP_TRANSCRIBE_PARTIAL},
        {"WP_TRANSCRIBE_FINAL", WP_TRANSCRIBE_FINAL},
        {"WP_TRANSCRIBE_DONE", WP_TRANSCRIBE_DONE},
        {"WP_TRANSCRIBE_WARNING", WP_TRANSCRIBE_WARNING},
        {"WP_TRANSCRIBE_ERROR", WP_TRANSCRIBE_ERROR},
    };
    for (size_t i = 0; i < sizeof(kConsts) / sizeof(kConsts[0]); ++i) {
        if (PyModule_AddIntConstant(mod, kConsts[i].name, kConsts[i].value) < 0) return -1;
    }
    return 0;
}

PyMODINIT_FUNC PyInit__core(void) {
    if (PyType_Ready(&PySseDecoderType) < 0) return NULL;
    if (PyType_Ready(&PyJspbDecoderType) < 0) return NULL;
    if (PyType_Ready(&PyCancelTokenType) < 0) return NULL;
    if (PyType_Ready(&PyRuntimeType) < 0) return NULL;
    if (PyType_Ready(&PyAccountType) < 0) return NULL;
    if (PyType_Ready(&PyAudioStreamType) < 0) return NULL;
    if (PyType_Ready(&PySentinelRuntimeType) < 0) return NULL;
    if (PyType_Ready(&PyClientType) < 0) return NULL;

    PyObject *mod = PyModule_Create(&core_module);
    if (!mod) return NULL;

    if (!g_core_error) {
        g_core_error = PyErr_NewException("webaiprovider._core.CoreError", PyExc_Exception, NULL);
        if (!g_core_error) {
            Py_DECREF(mod);
            return NULL;
        }
    }
    Py_INCREF(g_core_error);
    if (PyModule_AddObject(mod, "CoreError", g_core_error) < 0) {
        Py_DECREF(g_core_error);
        Py_DECREF(mod);
        return NULL;
    }

    struct {
        const char *name;
        PyTypeObject *type;
    } types[] = {
        {"SseDecoder", &PySseDecoderType},
        {"JspbDecoder", &PyJspbDecoderType},
        {"CancelToken", &PyCancelTokenType},
        {"Runtime", &PyRuntimeType},
        {"Account", &PyAccountType},
        {"AudioStream", &PyAudioStreamType},
        {"SentinelRuntime", &PySentinelRuntimeType},
        {"Client", &PyClientType},
    };
    for (size_t i = 0; i < sizeof(types) / sizeof(types[0]); ++i) {
        Py_INCREF((PyObject *)types[i].type);
        if (PyModule_AddObject(mod, types[i].name, (PyObject *)types[i].type) < 0) {
            Py_DECREF((PyObject *)types[i].type);
            Py_DECREF(mod);
            return NULL;
        }
    }

    if (add_constants(mod) < 0) {
        Py_DECREF(mod);
        return NULL;
    }
    return mod;
}
