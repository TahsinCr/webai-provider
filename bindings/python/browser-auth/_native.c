#define PY_SSIZE_T_CLEAN
#include <Python.h>

#include <stdint.h>
#include <string.h>

#include "webaiprovider/webaiprovider.h"
#include "webaiprovider/browser_auth.h"

static PyObject *g_ba_error = NULL;

static wp_str_view_t str_view_from_c(const char *s, Py_ssize_t n) {
    wp_str_view_t v;
    v.data = (n > 0) ? s : NULL;
    v.len = (n > 0) ? (size_t)n : 0u;
    return v;
}

static PyObject *py_from_owned_str(const wp_owned_str_t *owned) {
    return PyUnicode_FromStringAndSize(
        (owned->data && owned->len > 0) ? owned->data : "",
        (Py_ssize_t)owned->len
    );
}

static PyObject *raise_ba_error(wp_status_t fallback_status, wp_error_t *err) {
    wp_status_t st = (err && err->status != WP_OK) ? err->status : fallback_status;
    const char *code_c = (err && err->code[0] != '\0') ? err->code : wp_status_code_name(st);
    const char *msg_c = (err && err->message && err->message_len > 0) ? err->message : code_c;
    Py_ssize_t msg_len =
        (err && err->message && err->message_len > 0) ? (Py_ssize_t)err->message_len : (Py_ssize_t)strlen(msg_c);

    PyObject *msg_obj = PyUnicode_FromStringAndSize(msg_c, msg_len);
    if (!msg_obj) {
        if (err) wp_error_reset(err);
        return NULL;
    }
    PyObject *exc = PyObject_CallOneArg(g_ba_error, msg_obj);
    if (!exc) {
        Py_DECREF(msg_obj);
        if (err) wp_error_reset(err);
        return NULL;
    }
    PyObject *st_obj = PyLong_FromLong((long)st);
    PyObject *code_obj = PyUnicode_FromString(code_c);
    if (st_obj) PyObject_SetAttrString(exc, "status", st_obj);
    if (code_obj) PyObject_SetAttrString(exc, "code", code_obj);
    PyObject_SetAttrString(exc, "message", msg_obj);
    Py_XDECREF(st_obj);
    Py_XDECREF(code_obj);
    Py_DECREF(msg_obj);
    if (err) wp_error_reset(err);
    PyErr_SetObject(g_ba_error, exc);
    Py_DECREF(exc);
    return NULL;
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

static PyObject *cookies_to_py_list(const wp_browser_cookie_list_t *list) {
    PyObject *out = PyList_New((Py_ssize_t)list->count);
    if (!out) return NULL;
    for (size_t i = 0; i < list->count; ++i) {
        const wp_browser_cookie_entry_t *c = &list->items[i];
        PyObject *d = PyDict_New();
        if (!d) {
            Py_DECREF(out);
            return NULL;
        }
        PyObject *n = py_from_owned_str(&c->name);
        PyObject *v = py_from_owned_str(&c->value);
        PyObject *dom = py_from_owned_str(&c->domain);
        PyObject *p = py_from_owned_str(&c->path);
        PyObject *exp = PyLong_FromLongLong((long long)c->expires_unix);
        PyObject *sec = PyBool_FromLong((long)c->secure);
        if (!n || !v || !dom || !p || !exp || !sec) {
            Py_XDECREF(n);
            Py_XDECREF(v);
            Py_XDECREF(dom);
            Py_XDECREF(p);
            Py_XDECREF(exp);
            Py_XDECREF(sec);
            Py_DECREF(d);
            Py_DECREF(out);
            return NULL;
        }
        PyDict_SetItemString(d, "name", n);
        PyDict_SetItemString(d, "value", v);
        PyDict_SetItemString(d, "domain", dom);
        PyDict_SetItemString(d, "path", p);
        PyDict_SetItemString(d, "expires_unix", exp);
        PyDict_SetItemString(d, "secure", sec);
        Py_DECREF(n);
        Py_DECREF(v);
        Py_DECREF(dom);
        Py_DECREF(p);
        Py_DECREF(exp);
        Py_DECREF(sec);
        PyList_SET_ITEM(out, (Py_ssize_t)i, d);
    }
    return out;
}

static PyObject *py_abi_version(PyObject *self, PyObject *args) {
    (void)self;
    (void)args;
    return PyLong_FromUnsignedLong((unsigned long)wp_browser_auth_abi_version());
}

static PyObject *py_list_profiles(PyObject *self, PyObject *args, PyObject *kwds) {
    static char *kwlist[] = {"browser_selector", NULL};
    const char *sel = "";
    Py_ssize_t sel_len = 0;
    if (!PyArg_ParseTupleAndKeywords(args, kwds, "|s#", kwlist, &sel, &sel_len)) return NULL;

    wp_browser_profile_list_t plist;
    memset(&plist, 0, sizeof(plist));
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = WP_OK;
    wp_str_view_t sview = str_view_from_c(sel, sel_len);
    Py_BEGIN_ALLOW_THREADS
    rc = wp_browser_list_profiles(sview, NULL, &plist, &err);
    Py_END_ALLOW_THREADS

    if (rc != WP_OK) {
        wp_browser_profile_list_free(&plist);
        return raise_ba_error(rc, &err);
    }
    wp_error_reset(&err);

    PyObject *out = PyList_New((Py_ssize_t)plist.count);
    if (!out) {
        wp_browser_profile_list_free(&plist);
        return NULL;
    }
    for (size_t i = 0; i < plist.count; ++i) {
        const wp_browser_profile_t *p = &plist.items[i];
        PyObject *fam = py_from_owned_str(&p->family);
        PyObject *br = py_from_owned_str(&p->browser);
        PyObject *id = py_from_owned_str(&p->id);
        PyObject *nm = py_from_owned_str(&p->name);
        PyObject *cp = py_from_owned_str(&p->cookies_path);
        PyObject *kf = py_from_owned_str(&p->key_file_path);
        PyObject *d = Py_BuildValue(
            "{s:N,s:N,s:N,s:N,s:N,s:N}",
            "family", fam,
            "browser", br,
            "id", id,
            "name", nm,
            "cookies_path", cp,
            "key_file_path", kf
        );
        if (!d) {
            Py_DECREF(out);
            wp_browser_profile_list_free(&plist);
            return NULL;
        }
        PyList_SET_ITEM(out, (Py_ssize_t)i, d);
    }
    wp_browser_profile_list_free(&plist);
    return out;
}

static PyObject *py_extract_cookies(PyObject *self, PyObject *args, PyObject *kwds) {
    static char *kwlist[] = {"provider", "browser_selector", "profile_id", NULL};
    PyObject *prov_obj = NULL;
    const char *sel = "";
    Py_ssize_t sel_len = 0;
    const char *pid = "";
    Py_ssize_t pid_len = 0;
    if (!PyArg_ParseTupleAndKeywords(
            args, kwds, "O|s#s#", kwlist, &prov_obj, &sel, &sel_len, &pid, &pid_len)) {
        return NULL;
    }
    wp_provider_type_t prov = parse_provider_arg(prov_obj);
    if (PyErr_Occurred()) return NULL;

    wp_browser_cookie_list_t clist;
    memset(&clist, 0, sizeof(clist));
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = WP_OK;
    wp_str_view_t sview = str_view_from_c(sel, sel_len);
    wp_str_view_t pview = str_view_from_c(pid, pid_len);
    Py_BEGIN_ALLOW_THREADS
    rc = wp_browser_extract_cookies(prov, sview, pview, NULL, &clist, &err);
    Py_END_ALLOW_THREADS

    if (rc != WP_OK) {
        wp_browser_cookie_list_free(&clist);
        return raise_ba_error(rc, &err);
    }
    wp_error_reset(&err);
    PyObject *out = cookies_to_py_list(&clist);
    wp_browser_cookie_list_free(&clist);
    return out;
}

static PyObject *py_extract_cookies_from_profile(PyObject *self, PyObject *args, PyObject *kwds) {
    static char *kwlist[] = {"provider", "family", "cookies_path", "key_file_path", NULL};
    PyObject *prov_obj = NULL;
    const char *fam = NULL;
    Py_ssize_t fam_len = 0;
    const char *cp = NULL;
    Py_ssize_t cp_len = 0;
    const char *kf = "";
    Py_ssize_t kf_len = 0;
    if (!PyArg_ParseTupleAndKeywords(
            args, kwds, "Os#s#|s#", kwlist, &prov_obj, &fam, &fam_len, &cp, &cp_len, &kf, &kf_len)) {
        return NULL;
    }
    wp_provider_type_t prov = parse_provider_arg(prov_obj);
    if (PyErr_Occurred()) return NULL;

    wp_browser_cookie_list_t clist;
    memset(&clist, 0, sizeof(clist));
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = WP_OK;
    wp_str_view_t fview = str_view_from_c(fam, fam_len);
    wp_str_view_t cview = str_view_from_c(cp, cp_len);
    wp_str_view_t kview = str_view_from_c(kf, kf_len);
    Py_BEGIN_ALLOW_THREADS
    rc = wp_browser_extract_cookies_from_profile(prov, fview, cview, kview, NULL, &clist, &err);
    Py_END_ALLOW_THREADS

    if (rc != WP_OK) {
        wp_browser_cookie_list_free(&clist);
        return raise_ba_error(rc, &err);
    }
    wp_error_reset(&err);
    PyObject *out = cookies_to_py_list(&clist);
    wp_browser_cookie_list_free(&clist);
    return out;
}

static PyObject *py_cdp_extract_cookies(PyObject *self, PyObject *args, PyObject *kwds) {
    static char *kwlist[] = {"provider", "cdp_http_url", "timeout_ms", NULL};
    PyObject *prov_obj = NULL;
    const char *url = NULL;
    Py_ssize_t url_len = 0;
    unsigned int timeout_ms = 5000u;
    if (!PyArg_ParseTupleAndKeywords(
            args, kwds, "Os#|I", kwlist, &prov_obj, &url, &url_len, &timeout_ms)) {
        return NULL;
    }
    wp_provider_type_t prov = parse_provider_arg(prov_obj);
    if (PyErr_Occurred()) return NULL;

    wp_browser_cookie_list_t clist;
    memset(&clist, 0, sizeof(clist));
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = WP_OK;
    wp_str_view_t uview = str_view_from_c(url, url_len);
    Py_BEGIN_ALLOW_THREADS
    wp_runtime_t *rt = NULL;
    rc = wp_runtime_create(NULL, &rt, &err);
    if (rc == WP_OK) {
        rc = wp_browser_cdp_extract_cookies(
            rt, prov, uview, (uint32_t)timeout_ms, NULL, NULL, &clist, &err
        );
        wp_runtime_destroy(rt);
    }
    Py_END_ALLOW_THREADS

    if (rc != WP_OK) {
        wp_browser_cookie_list_free(&clist);
        return raise_ba_error(rc, &err);
    }
    wp_error_reset(&err);
    PyObject *out = cookies_to_py_list(&clist);
    wp_browser_cookie_list_free(&clist);
    return out;
}

static PyObject *py_login_interactive(PyObject *self, PyObject *args, PyObject *kwds) {
    (void)self;
    static char *kwlist[] = {
        "provider", "browser_selector", "profile_id", "timeout_ms", "headless", NULL
    };
    PyObject *prov_obj = NULL;
    const char *sel = "";
    Py_ssize_t sel_len = 0;
    const char *pid = "";
    Py_ssize_t pid_len = 0;
    unsigned int timeout_ms = 120000u;
    int headless = 0;
    if (!PyArg_ParseTupleAndKeywords(
            args, kwds, "O|s#s#Ip", kwlist, &prov_obj, &sel, &sel_len, &pid, &pid_len, &timeout_ms,
            &headless)) {
        return NULL;
    }
    wp_provider_type_t prov = parse_provider_arg(prov_obj);
    if (PyErr_Occurred()) return NULL;

    wp_browser_cookie_list_t clist;
    memset(&clist, 0, sizeof(clist));
    wp_error_t err;
    wp_error_init(&err);
    wp_status_t rc = WP_OK;
    wp_str_view_t sview = str_view_from_c(sel, sel_len);
    wp_str_view_t pview = str_view_from_c(pid, pid_len);

    Py_BEGIN_ALLOW_THREADS
    wp_runtime_t *rt = NULL;
    rc = wp_runtime_create(NULL, &rt, &err);
    if (rc == WP_OK) {
        rc = wp_browser_login_interactive(
            rt, prov, sview, pview, (uint32_t)timeout_ms, headless ? 1 : 0, NULL, NULL, &clist,
            &err
        );
        wp_runtime_destroy(rt);
    }
    Py_END_ALLOW_THREADS

    if (rc != WP_OK) {
        wp_browser_cookie_list_free(&clist);
        return raise_ba_error(rc, &err);
    }
    wp_error_reset(&err);
    PyObject *out = cookies_to_py_list(&clist);
    wp_browser_cookie_list_free(&clist);
    return out;
}

static PyMethodDef ba_methods[] = {
    {"abi_version", py_abi_version, METH_NOARGS, "Return browser_auth C ABI version"},
    {"list_profiles", (PyCFunction)py_list_profiles, METH_VARARGS | METH_KEYWORDS, "List desktop browser profiles"},
    {"extract_cookies", (PyCFunction)py_extract_cookies, METH_VARARGS | METH_KEYWORDS, "Extract provider cookies from a discovered browser profile"},
    {"extract_cookies_from_profile", (PyCFunction)py_extract_cookies_from_profile, METH_VARARGS | METH_KEYWORDS, "Extract provider cookies from an explicit profile database"},
    {"cdp_extract_cookies", (PyCFunction)py_cdp_extract_cookies, METH_VARARGS | METH_KEYWORDS, "Extract provider cookies over local Chrome DevTools Protocol"},
    {"login_interactive", (PyCFunction)py_login_interactive, METH_VARARGS | METH_KEYWORDS, "Launch browser for interactive provider login via CDP"},
    {NULL, NULL, 0, NULL}
};

static struct PyModuleDef ba_module = {
    PyModuleDef_HEAD_INIT,
    .m_name = "_native",
    .m_doc = "C99 CPython bridge over libwebaiprovider_browser_auth",
    .m_size = -1,
    .m_methods = ba_methods,
};

PyMODINIT_FUNC PyInit__native(void) {
    PyObject *mod = PyModule_Create(&ba_module);
    if (!mod) return NULL;
    if (!g_ba_error) {
        g_ba_error = PyErr_NewException(
            "webaiprovider_browser_auth._native.BrowserAuthError", PyExc_Exception, NULL
        );
        if (!g_ba_error) {
            Py_DECREF(mod);
            return NULL;
        }
    }
    Py_INCREF(g_ba_error);
    if (PyModule_AddObject(mod, "BrowserAuthError", g_ba_error) < 0) {
        Py_DECREF(g_ba_error);
        Py_DECREF(mod);
        return NULL;
    }
    return mod;
}
