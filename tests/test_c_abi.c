#include "webaiprovider/webaiprovider.h"
#include "webaiprovider/browser_auth.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct custom_alloc_stats {
    size_t allocations;
    size_t frees;
} custom_alloc_stats_t;

static void *test_alloc(void *ctx, size_t size) {
    custom_alloc_stats_t *stats = (custom_alloc_stats_t *)ctx;
    stats->allocations += 1;
    return malloc(size);
}

static void *test_realloc(void *ctx, void *ptr, size_t size) {
    (void)ctx;
    return realloc(ptr, size);
}

static void test_free(void *ctx, void *ptr) {
    custom_alloc_stats_t *stats = (custom_alloc_stats_t *)ctx;
    if (ptr != NULL) {
        stats->frees += 1;
    }
    free(ptr);
}

typedef struct sse_collect {
    int count;
    char last_data[256];
    char last_event[64];
    char last_id[64];
    int64_t retry_ms;
    int has_retry;
} sse_collect_t;

static int on_sse_frame(const wp_sse_frame_t *frame, void *userdata) {
    sse_collect_t *col = (sse_collect_t *)userdata;
    col->count += 1;
    memset(col->last_data, 0, sizeof(col->last_data));
    memset(col->last_event, 0, sizeof(col->last_event));
    memset(col->last_id, 0, sizeof(col->last_id));
    if (frame->data.len < sizeof(col->last_data) && frame->data.data != NULL) {
        memcpy(col->last_data, frame->data.data, frame->data.len);
    }
    if (frame->event.len < sizeof(col->last_event) && frame->event.data != NULL) {
        memcpy(col->last_event, frame->event.data, frame->event.len);
    }
    if (frame->has_id && frame->id.len < sizeof(col->last_id) && frame->id.data != NULL) {
        memcpy(col->last_id, frame->id.data, frame->id.len);
    }
    col->has_retry = (int)frame->has_retry;
    col->retry_ms = frame->retry_ms;
    return 0;
}

typedef struct jspb_collect {
    int count;
    char payloads[4][128];
} jspb_collect_t;

static int on_jspb_frame(wp_str_view_t json_payload, void *userdata) {
    jspb_collect_t *col = (jspb_collect_t *)userdata;
    assert(col->count < 4);
    assert(json_payload.len < 128);
    memcpy(col->payloads[col->count], json_payload.data, json_payload.len);
    col->payloads[col->count][json_payload.len] = '\0';
    col->count += 1;
    return 0;
}

static wp_str_view_t sv(const char *s) {
    wp_str_view_t out;
    out.data = s;
    out.len = strlen(s);
    return out;
}

static void test_abi_and_allocator(void) {
    assert(wp_abi_version() == WP_ABI_VERSION);
    assert(wp_abi_is_compatible(WP_ABI_VERSION + 0x100u));
    assert(!wp_abi_is_compatible(2u << 16));
    assert(!wp_abi_is_compatible(4u << 16));
    assert(strcmp(wp_version_string(), WP_VERSION_STRING) == 0);
    assert(strcmp(wp_status_code_name(WP_ERR_RATE_LIMITED), "rate_limited") == 0);
    assert(strcmp(wp_status_code_name(WP_ERR_CHAT_RATE_LIMIT), "chat_rate_limit") == 0);
    assert(strcmp(wp_status_code_name(WP_ERR_PROMPT_TOO_LONG), "prompt_too_long") == 0);
    assert(strcmp(wp_status_code_name(WP_ERR_TIMEOUT), "timeout") == 0);

    wp_reactor_vtable_t rvt;
    wp_reactor_vtable_init(&rvt);
    assert(rvt.struct_size == sizeof(wp_reactor_vtable_t));

    wp_operation_options_t oopts;
    wp_operation_options_init(&oopts);
    assert(oopts.struct_size == sizeof(wp_operation_options_t));
    assert(oopts.high_watermark == 64u);
    assert(oopts.low_watermark == 16u);

    wp_project_create_options_t popts;
    wp_project_create_options_init(&popts);
    assert(popts.struct_size == sizeof(wp_project_create_options_t));
    assert(popts.memory_share == 1u);
    assert(oopts.replay_enabled == 1u);

    custom_alloc_stats_t stats = {0, 0};
    wp_allocator_t alloc = {
        (uint32_t)sizeof(wp_allocator_t),
        &stats,
        test_alloc,
        test_realloc,
        test_free
    };

    wp_runtime_options_t bad_opts;
    wp_runtime_options_init(&bad_opts);
    bad_opts.struct_size = 1u;

    wp_error_t err;
    wp_error_init(&err);
    wp_runtime_t *rt = NULL;
    assert(wp_runtime_create(&bad_opts, &rt, &err) == WP_ERR_ABI_MISMATCH);
    assert(rt == NULL);
    assert(err.status == WP_ERR_ABI_MISMATCH);
    assert(strcmp(err.code, "abi_mismatch") == 0);
    wp_error_reset(&err);

    struct { wp_runtime_options_t base; uint64_t tail; } extended = {0};
    wp_runtime_options_init(&extended.base);
    extended.base.struct_size = sizeof(extended);
    extended.tail = UINT64_MAX;
    assert(wp_runtime_create(&extended.base, &rt, &err) == WP_OK);
    wp_runtime_destroy(rt);
    assert(extended.tail == UINT64_MAX);

    struct { wp_operation_options_t base; uint64_t tail; } op_options = {0};
    wp_operation_options_init(&op_options.base);
    wp_operation_t *op = NULL;
    op_options.base.struct_size = sizeof(op_options);
    assert(wp_operation_create(NULL, NULL, &op_options.base, &op, &err) == WP_OK);
    wp_operation_destroy(op);
    op_options.base.struct_size = sizeof(op_options.base) - 1;
    assert(wp_operation_create(NULL, NULL, &op_options.base, &op, &err) == WP_ERR_ABI_MISMATCH);
    assert(op == NULL);
    wp_error_reset(&err);

    struct { wp_sse_config_t base; uint64_t tail; } sse_options = {0};
    wp_sse_config_init(&sse_options.base);
    sse_options.base.struct_size = sizeof(sse_options);
    wp_sse_decoder_t *sse = NULL;
    assert(wp_sse_decoder_create(&sse_options.base, NULL, &sse, &err) == WP_OK);
    wp_sse_decoder_destroy(sse);

    struct { wp_jspb_config_t base; uint64_t tail; } jspb_options = {0};
    wp_jspb_config_init(&jspb_options.base);
    jspb_options.base.struct_size = sizeof(jspb_options);
    wp_jspb_decoder_t *jspb = NULL;
    assert(wp_jspb_decoder_create(&jspb_options.base, NULL, &jspb, &err) == WP_OK);
    wp_jspb_decoder_destroy(jspb);

    wp_runtime_options_t opts;
    wp_runtime_options_init(&opts);
    opts.allocator = &alloc;
    assert(wp_runtime_create(&opts, &rt, &err) == WP_OK);
    assert(rt != NULL);
    assert(stats.allocations == 1);

    wp_cancel_token_t *parent = NULL;
    wp_cancel_token_t *child = NULL;
    assert(wp_cancel_token_create(&alloc, &parent, &err) == WP_OK);
    assert(wp_cancel_token_create_child(parent, &alloc, &child, &err) == WP_OK);
    assert(wp_cancel_token_is_cancelled(parent) == 0);
    assert(wp_cancel_token_is_cancelled(child) == 0);
    wp_cancel_token_t *leaf = NULL;
    assert(wp_cancel_token_create_child(child, &alloc, &leaf, &err) == WP_OK);
    wp_cancel_token_destroy(child);
    wp_cancel_token_cancel(parent);
    assert(wp_cancel_token_is_cancelled(parent) == 1);
    assert(wp_cancel_token_is_cancelled(leaf) == 1);
    wp_cancel_token_destroy(leaf);
    wp_cancel_token_destroy(parent);

    wp_runtime_destroy(rt);
    assert(stats.allocations == stats.frees);
    wp_error_reset(&err);
}

static void c99_free_buf(void *ctx, void *ptr) {
    (void)ctx;
    free(ptr);
}

static wp_status_t c99_mock_buffered(
    void *ctx,
    const wp_http_request_t *req,
    wp_http_response_t *out_resp,
    wp_error_t *err
) {
    int *calls = (int *)ctx;
    const char *body = "{\"SNlM0e\":\"tok-c99\",\"cfb2h\":\"bl-1\",\"FdrFJe\":\"0\"}";
    size_t blen = strlen(body);
    char *copy = (char *)malloc(blen + 1);
    (void)req;
    (void)err;
    assert(copy != NULL);
    memcpy(copy, body, blen + 1);
    *calls += 1;
    out_resp->status_code = 200;
    out_resp->body.data = (uint8_t *)copy;
    out_resp->body.len = blen;
    out_resp->body.alloc_ctx_ = NULL;
    out_resp->body.free_fn_ = c99_free_buf;
    out_resp->headers.items = NULL;
    out_resp->headers.count = 0;
    return WP_OK;
}

static void test_account_client_and_capabilities(void) {
    wp_error_t err;
    wp_error_init(&err);

    wp_runtime_t *rt = NULL;
    assert(wp_runtime_create(NULL, &rt, &err) == WP_OK);

    assert(wp_provider_type_parse(sv("ChatGPT")) == WP_PROVIDER_CHATGPT);
    assert(wp_provider_type_parse(sv("CLAUDE")) == WP_PROVIDER_CLAUDE);
    assert(wp_provider_type_parse(sv("GeMiNi")) == WP_PROVIDER_GEMINI);
    assert(wp_provider_type_parse(sv("grok")) == WP_PROVIDER_GROK);
    assert(strcmp(wp_provider_type_name(WP_PROVIDER_GEMINI), "gemini") == 0);

    wp_cookie_policy_info_t info;
    memset(&info, 0, sizeof(info));
    info.struct_size = (uint32_t)sizeof(info);
    assert(wp_cookie_policy_get(WP_PROVIDER_GEMINI, &info, &err) == WP_OK);
    assert(info.allow_chunks == 0);
    assert(strncmp(info.origin.data, "https://gemini.google.com", info.origin.len) == 0);
    assert(strncmp(info.browser_domain.data, "google.com", info.browser_domain.len) == 0);

    wp_kv_t cookies[2] = {
        {sv("__Secure-1PSID"), sv("psid-val")},
        {sv("SID"), sv("sid-val")}
    };
    wp_kv_list_t list = {cookies, 2};
    assert(wp_cookie_policy_validate(WP_PROVIDER_GEMINI, list, &err) == WP_OK);

    wp_account_options_t acc_opts;
    wp_account_options_init(&acc_opts);
    acc_opts.provider = WP_PROVIDER_GEMINI;
    acc_opts.name = sv("main-gemini");
    acc_opts.cookies = list;

    wp_account_t *acc = NULL;
    assert(wp_account_create(rt, &acc_opts, &acc, &err) == WP_OK);
    assert(acc != NULL);
    assert(wp_account_id(acc).len == 36);

    wp_owned_str_t fp = {NULL, 0, NULL, NULL};
    assert(wp_account_session_fingerprint(acc, &fp, &err) == WP_OK);
    assert(strcmp(
        fp.data,
        "13bd7debaa641c4a1654b4c5352357ad53dca20f8abe7b226f1a7f1512359166"
    ) == 0);
    wp_owned_str_free(&fp);

    int mock_calls = 0;
    wp_transport_vtable_t vtable;
    memset(&vtable, 0, sizeof(vtable));
    vtable.struct_size = (uint32_t)sizeof(vtable);
    vtable.ctx = &mock_calls;
    vtable.request_buffered = c99_mock_buffered;

    wp_client_options_t cli_opts;
    wp_client_options_init(&cli_opts);
    cli_opts.custom_transport = &vtable;
    cli_opts.origin_override = (wp_str_view_t){"http://127.0.0.1:18080", 22};

    wp_client_t *client = NULL;
    assert(wp_client_create(rt, acc, &cli_opts, &client, &err) == WP_OK);
    assert(wp_client_lifecycle_state(client) == WP_LIFECYCLE_CREATED);
    assert(wp_client_has_capability(client, WP_CAP_DEEP_RESEARCH) == 1);
    assert(wp_client_has_capability(client, WP_CAP_PROJECT_MEMBERSHIP) == 0);

    wp_owned_str_t json_out = {NULL, 0, NULL, NULL};
    assert(wp_models_list(client, 0, &json_out, &err) == WP_ERR_INVALID_STATE);

    assert(wp_client_open(client, &err) == WP_OK);
    assert(mock_calls == 1);
    assert(wp_client_lifecycle_state(client) == WP_LIFECYCLE_OPEN);
    assert(wp_models_list(client, 0, &json_out, &err) == WP_OK);
    assert(json_out.data != NULL && strstr(json_out.data, "gemini-2.5-flash") != NULL);
    wp_owned_str_free(&json_out);
    assert(wp_audio_limits(client, &json_out, &err) == WP_OK);
    assert(json_out.data != NULL && strstr(json_out.data, "gemini") != NULL);
    wp_owned_str_free(&json_out);
    assert(wp_client_close(client, &err) == WP_OK);
    assert(wp_client_lifecycle_state(client) == WP_LIFECYCLE_CLOSED);

    wp_client_destroy(client);
    wp_account_destroy(acc);
    wp_runtime_destroy(rt);
    wp_error_reset(&err);
}

static void test_frames_and_sentinel(void) {
    wp_error_t err;
    wp_error_init(&err);

    wp_sse_decoder_t *sse = NULL;
    assert(wp_sse_decoder_create(NULL, NULL, &sse, &err) == WP_OK);

    sse_collect_t col;
    memset(&col, 0, sizeof(col));

    const char *c1 = "\xEF\xBB\xBF: comment\r";
    const char *c2 = "\nevent: delta\r\nid: evt-1\r\nretry: 1500\r\ndata: line 1\r";
    const char *c3 = "\ndata:line 2\n\n";
    wp_bytes_view_t v1 = {(const uint8_t *)c1, strlen(c1)};
    wp_bytes_view_t v2 = {(const uint8_t *)c2, strlen(c2)};
    wp_bytes_view_t v3 = {(const uint8_t *)c3, strlen(c3)};
    assert(wp_sse_decoder_feed(sse, v1, 0, on_sse_frame, &col, &err) == WP_OK);
    assert(wp_sse_decoder_feed(sse, v2, 0, on_sse_frame, &col, &err) == WP_OK);
    assert(wp_sse_decoder_feed(sse, v3, 1, on_sse_frame, &col, &err) == WP_OK);
    assert(col.count == 1);
    assert(strcmp(col.last_event, "delta") == 0);
    assert(strcmp(col.last_id, "evt-1") == 0);
    assert(col.has_retry == 1 && col.retry_ms == 1500);
    assert(strcmp(col.last_data, "line 1\nline 2") == 0);
    wp_sse_decoder_destroy(sse);

    wp_jspb_config_t jcfg;
    wp_jspb_config_init(&jcfg);
    jcfg.prefix = sv(")]}'");
    wp_jspb_decoder_t *jspb = NULL;
    assert(wp_jspb_decoder_create(&jcfg, NULL, &jspb, &err) == WP_OK);

    jspb_collect_t jcol;
    memset(&jcol, 0, sizeof(jcol));
    const char *jc1 = ")]}'\n  5\n[\"a\"";
    const char *jc2 = "]\n10\n[\"hi ";
    const char *jc3 = "\xF0\x9F\x9A\x80!\"]";
    wp_bytes_view_t jv1 = {(const uint8_t *)jc1, strlen(jc1)};
    wp_bytes_view_t jv2 = {(const uint8_t *)jc2, strlen(jc2)};
    wp_bytes_view_t jv3 = {(const uint8_t *)jc3, strlen(jc3)};
    assert(wp_jspb_decoder_feed(jspb, jv1, 0, on_jspb_frame, &jcol, &err) == WP_OK);
    assert(wp_jspb_decoder_feed(jspb, jv2, 0, on_jspb_frame, &jcol, &err) == WP_OK);
    assert(wp_jspb_decoder_feed(jspb, jv3, 1, on_jspb_frame, &jcol, &err) == WP_OK);
    assert(jcol.count == 2);
    assert(strcmp(jcol.payloads[0], "[\"a\"]") == 0);
    assert(strcmp(jcol.payloads[1], "[\"hi \xF0\x9F\x9A\x80!\"]") == 0);
    wp_jspb_decoder_destroy(jspb);

    char hex[9];
    assert(wp_sentinel_fnv1a_utf8(sv("seed-\xF0\x9F\x9A\x80"), hex, &err) == WP_OK);
    assert(strcmp(hex, "91c6ee9b") == 0);

    int64_t delay_ms = -1;
    assert(wp_retry_after_parse(sv("3.5"), -1, &delay_ms) == WP_OK);
    assert(delay_ms == 3500);
    assert(wp_retry_after_parse(sv("bad-header"), 0, &delay_ms) == WP_ERR_INVALID_ARG);

    const char *raw_lz = "WebAIProvider-LZ4-Native-Payload-WebAIProvider-LZ4-Native-Payload";
    wp_bytes_view_t raw_view = {(const uint8_t *)raw_lz, strlen(raw_lz)};
    wp_owned_bytes_t compressed = {NULL, 0, NULL, NULL};
    wp_owned_bytes_t plain = {NULL, 0, NULL, NULL};
    assert(wp_lz4_compress(raw_view, NULL, &compressed, &err) == WP_OK);
    assert(wp_lz4_decompress((wp_bytes_view_t){compressed.data, compressed.len}, 1024, NULL, &plain, &err) == WP_OK);
    assert(plain.len == strlen(raw_lz));
    assert(memcmp(plain.data, raw_lz, plain.len) == 0);
    wp_owned_bytes_free(&compressed);
    wp_owned_bytes_free(&plain);

    wp_error_reset(&err);
}

static int sv_contains(wp_str_view_t v, const char *needle) {
    size_t nlen = strlen(needle);
    if (v.data == NULL || v.len < nlen) {
        return 0;
    }
    for (size_t i = 0; i + nlen <= v.len; ++i) {
        if (memcmp(v.data + i, needle, nlen) == 0) {
            return 1;
        }
    }
    return 0;
}

static int sv_eq(wp_str_view_t v, const char *lit) {
    size_t llen = strlen(lit);
    return v.data != NULL && v.len == llen && memcmp(v.data, lit, llen) == 0;
}

typedef struct c99_gpt_mock {
    int buffered_calls;
    int stream_calls;
    int fail_open_401;
    int stream_429;
} c99_gpt_mock_t;

static wp_status_t c99_gpt_buffered(
    void *ctx,
    const wp_http_request_t *req,
    wp_http_response_t *out_resp,
    wp_error_t *err
) {
    c99_gpt_mock_t *mock = (c99_gpt_mock_t *)ctx;
    mock->buffered_calls += 1;
    const char *body = "{}";
    uint32_t status = 200;

    if (sv_eq(req->method, "GET") && sv_contains(req->url, "/api/auth/session")) {
        if (mock->fail_open_401) {
            status = 401;
            body = "{\"error\":\"unauthorized\"}";
        } else {
            body = "{\"accessToken\":\"tok-c99-gpt\"}";
        }
    } else if (sv_eq(req->method, "GET") && sv_contains(req->url, "/backend-api/models")) {
        body = "{\"models\":[{\"slug\":\"gpt-5\",\"title\":\"GPT-5\"}]}";
    } else if (sv_eq(req->method, "GET") && sv_contains(req->url, "/backend-api/conversations")) {
        body = "{\"items\":[{\"id\":\"c99-1\",\"title\":\"C99 Chat\"}]}";
    } else if (sv_eq(req->method, "POST") && sv_contains(req->url, "/backend-api/sentinel/chat-requirements/prepare")) {
        body = "{\"prepare_token\":\"prep-c99\",\"proofofwork\":{\"required\":false},\"turnstile\":{\"required\":false}}";
    } else if (sv_eq(req->method, "GET") && sv_contains(req->url, "/backend-api/conversation/c99-1")) {
        body = "{\"conversation_id\":\"c99-1\",\"title\":\"C99 Chat\"}";
    } else if (sv_eq(req->method, "PATCH") && sv_contains(req->url, "/backend-api/conversation/c99-1")) {
        body = "{\"success\":true}";
    } else if (sv_eq(req->method, "DELETE") && sv_contains(req->url, "/backend-api/conversation/c99-1")) {
        body = "{\"success\":true}";
    } else if (sv_contains(req->url, "/backend-api/gizmos/snorlax/sidebar")) {
        body = "{\"items\":[{\"id\":\"proj-c99\",\"title\":\"Project C99\"}]}";
    } else if (sv_contains(req->url, "/backend-api/gizmos/proj-c99/conversations")) {
        body = "{\"items\":[{\"id\":\"c99-1\",\"title\":\"Project Chat\"}]}";
    } else {
        (void)err;
    }

    size_t blen = strlen(body);
    char *copy = (char *)malloc(blen + 1);
    assert(copy != NULL);
    memcpy(copy, body, blen + 1);

    out_resp->status_code = status;
    out_resp->body.data = (uint8_t *)copy;
    out_resp->body.len = blen;
    out_resp->body.alloc_ctx_ = NULL;
    out_resp->body.free_fn_ = c99_free_buf;
    out_resp->headers.items = NULL;
    out_resp->headers.count = 0;
    return WP_OK;
}

static wp_status_t c99_gpt_stream(
    void *ctx,
    const wp_http_request_t *req,
    wp_http_chunk_cb on_chunk,
    void *chunk_userdata,
    uint32_t *out_status_code,
    wp_error_t *err
) {
    c99_gpt_mock_t *mock = (c99_gpt_mock_t *)ctx;
    mock->stream_calls += 1;
    (void)req;

    if (mock->stream_429) {
        *out_status_code = 429;
        wp_error_reset(err);
        err->status = WP_ERR_RATE_LIMITED;
        err->http_status = 429;
        err->retry_after_ms = 9000;
        return WP_ERR_RATE_LIMITED;
    }

    *out_status_code = 200;
    const char *c1 =
        "data: {\"conversation_id\":\"c99-1\",\"message\":{\"id\":\"m-1\",\"author\":{\"role\":\"assistant\"},\"recipient\":\"all\",\"content\":{\"content_type\":\"text\",\"parts\":[\"Hello \"]}}}\n\n";
    const char *c2 =
        "data: {\"conversation_id\":\"c99-1\",\"message\":{\"id\":\"m-1\",\"author\":{\"role\":\"assistant\"},\"recipient\":\"all\",\"content\":{\"content_type\":\"text\",\"parts\":[\"Hello C99!\"]}}}\n\n"
        "data: [DONE]\n\n";

    wp_bytes_view_t b1 = {(const uint8_t *)c1, strlen(c1)};
    wp_bytes_view_t b2 = {(const uint8_t *)c2, strlen(c2)};
    if (on_chunk(b1, chunk_userdata) != 0) {
        return WP_ERR_CANCELLED;
    }
    if (on_chunk(b2, chunk_userdata) != 0) {
        return WP_ERR_CANCELLED;
    }
    return WP_OK;
}

typedef struct c99_stream_capture {
    char text[256];
    size_t text_len;
    int delta_events;
    int completed;
    int abort_after_first;
} c99_stream_capture_t;

static int c99_on_stream_event(const wp_stream_event_t *ev, void *userdata) {
    c99_stream_capture_t *cap = (c99_stream_capture_t *)userdata;
    if (ev->kind == WP_EVENT_OUTPUT_DELTA && ev->text.data != NULL && ev->text.len > 0) {
        assert(cap->text_len + ev->text.len < sizeof(cap->text));
        memcpy(cap->text + cap->text_len, ev->text.data, ev->text.len);
        cap->text_len += ev->text.len;
        cap->text[cap->text_len] = '\0';
        cap->delta_events += 1;
        if (cap->abort_after_first) {
            return 1;
        }
    }
    if (ev->kind == WP_EVENT_STATUS_TERMINAL && ev->operation_state == WP_OP_COMPLETED) {
        cap->completed = 1;
    }
    return 0;
}

static void test_abi_mismatch_enums_and_errors(void) {
    wp_error_t err;
    wp_error_init(&err);

    assert(strcmp(wp_capability_name(WP_CAP_CHAT), "chat") == 0);
    assert(strcmp(wp_capability_name(WP_CAP_DEEP_RESEARCH), "deep_research") == 0);
    assert(strcmp(wp_lifecycle_state_name(WP_LIFECYCLE_CREATED), "CREATED") == 0);
    assert(strcmp(wp_lifecycle_state_name(WP_LIFECYCLE_OPEN), "OPEN") == 0);
    assert(strcmp(wp_lifecycle_state_name(WP_LIFECYCLE_CLOSED), "CLOSED") == 0);

    wp_runtime_t *rt = NULL;
    assert(wp_runtime_create(NULL, &rt, &err) == WP_OK);

    wp_account_options_t bad_acc;
    wp_account_options_init(&bad_acc);
    bad_acc.struct_size = 1u;
    wp_account_t *acc = NULL;
    assert(wp_account_create(rt, &bad_acc, &acc, &err) == WP_ERR_ABI_MISMATCH);
    assert(acc == NULL);

    wp_kv_t cookies[2] = {
        {sv("__Secure-next-auth.session-token"), sv("tok")},
        {sv("oai-did"), sv("did-1")}
    };
    wp_account_options_t good_acc;
    wp_account_options_init(&good_acc);
    good_acc.provider = WP_PROVIDER_CHATGPT;
    good_acc.name = sv("c99-gpt-acc");
    good_acc.cookies.items = cookies;
    good_acc.cookies.count = 2;
    assert(wp_account_create(rt, &good_acc, &acc, &err) == WP_OK);
    assert(wp_account_provider(acc) == WP_PROVIDER_CHATGPT);
    assert(sv_eq(wp_account_name(acc), "c99-gpt-acc"));

    wp_client_options_t bad_cli;
    wp_client_options_init(&bad_cli);
    bad_cli.struct_size = 1u;
    wp_client_t *cli = NULL;
    assert(wp_client_create(rt, acc, &bad_cli, &cli, &err) == WP_ERR_ABI_MISMATCH);
    assert(cli == NULL);

    wp_sse_decoder_t *sse = NULL;
    wp_sse_config_t bad_sse;
    wp_sse_config_init(&bad_sse);
    bad_sse.struct_size = 1u;
    assert(wp_sse_decoder_create(&bad_sse, NULL, &sse, &err) == WP_ERR_ABI_MISMATCH);

    wp_jspb_decoder_t *jspb = NULL;
    wp_jspb_config_t bad_jspb;
    wp_jspb_config_init(&bad_jspb);
    bad_jspb.struct_size = 1u;
    assert(wp_jspb_decoder_create(&bad_jspb, NULL, &jspb, &err) == WP_ERR_ABI_MISMATCH);

    wp_account_destroy(acc);
    wp_runtime_destroy(rt);
    wp_error_reset(&err);
}

static void test_c99_chatgpt_streaming_resources_and_leaks(void) {
    custom_alloc_stats_t stats = {0, 0};
    wp_allocator_t alloc = {
        (uint32_t)sizeof(wp_allocator_t),
        &stats,
        test_alloc,
        test_realloc,
        test_free
    };
    wp_error_t err;
    wp_error_init(&err);

    wp_runtime_options_t rt_opts;
    wp_runtime_options_init(&rt_opts);
    rt_opts.allocator = &alloc;
    wp_runtime_t *rt = NULL;
    assert(wp_runtime_create(&rt_opts, &rt, &err) == WP_OK);

    wp_kv_t cookies[2] = {
        {sv("__Secure-next-auth.session-token"), sv("tok-s")},
        {sv("oai-did"), sv("did-s")}
    };
    wp_account_options_t acc_opts;
    wp_account_options_init(&acc_opts);
    acc_opts.provider = WP_PROVIDER_CHATGPT;
    acc_opts.name = sv("stream-acc");
    acc_opts.cookies.items = cookies;
    acc_opts.cookies.count = 2;
    wp_account_t *acc = NULL;
    assert(wp_account_create(rt, &acc_opts, &acc, &err) == WP_OK);

    c99_gpt_mock_t mock = {0, 0, 1, 0};
    wp_transport_vtable_t vtable;
    memset(&vtable, 0, sizeof(vtable));
    vtable.struct_size = (uint32_t)sizeof(vtable);
    vtable.ctx = &mock;
    vtable.request_buffered = c99_gpt_buffered;
    vtable.request_stream = c99_gpt_stream;

    wp_client_options_t cli_opts;
    wp_client_options_init(&cli_opts);
    cli_opts.custom_transport = &vtable;
    cli_opts.origin_override = (wp_str_view_t){"http://127.0.0.1:18080", 22};

    wp_client_t *cli = NULL;
    assert(wp_client_create(rt, acc, &cli_opts, &cli, &err) == WP_OK);
    assert(wp_client_provider(cli) == WP_PROVIDER_CHATGPT);
    assert((wp_client_capabilities(cli) & WP_CAP_BIT(WP_CAP_CHAT)) != 0);
    assert(wp_client_open(cli, &err) == WP_ERR_ACCOUNT_PAUSED);
    assert(err.http_status == 401);
    assert(wp_client_lifecycle_state(cli) == WP_LIFECYCLE_OPEN_FAILED);
    wp_client_destroy(cli);
    cli = NULL;

    mock.fail_open_401 = 0;
    assert(wp_client_create(rt, acc, &cli_opts, &cli, &err) == WP_OK);
    assert(wp_client_open(cli, &err) == WP_OK);

    wp_owned_str_t out = {NULL, 0, NULL, NULL};
    assert(wp_chats_list_page(cli, sv(""), 20, &out, &err) == WP_OK);
    assert(out.data != NULL && strstr(out.data, "c99-1") != NULL);
    wp_owned_str_free(&out);

    assert(wp_chats_get(cli, sv("c99-1"), &out, &err) == WP_OK);
    assert(out.data != NULL && strstr(out.data, "C99 Chat") != NULL);
    wp_owned_str_free(&out);

    assert(wp_chats_rename(cli, sv("c99-1"), sv("Renamed C99"), &err) == WP_OK);
    assert(wp_chats_branch(cli, sv("c99-1"), sv("m-1"), &out, &err) == WP_OK);
    assert(out.data != NULL && strstr(out.data, "m-1") != NULL);
    wp_owned_str_free(&out);

    assert(wp_projects_list_page(cli, sv(""), 10, &out, &err) == WP_OK);
    assert(out.data != NULL && strstr(out.data, "proj-c99") != NULL);
    wp_owned_str_free(&out);

    assert(wp_chats_delete(cli, sv("c99-1"), &err) == WP_OK);

    wp_audio_stream_t *astream = NULL;
    assert(wp_audio_open_stream(cli, NULL, NULL, NULL, NULL, NULL, &err) == WP_ERR_INVALID_ARG);
    assert(astream == NULL);
    wp_audio_stream_destroy(astream);

    assert(wp_account_verify(cli, &out, &err) == WP_OK);
    assert(out.data != NULL && strstr(out.data, "tok-c99-gpt") != NULL);
    wp_owned_str_free(&out);

    assert(wp_chats_prepare(cli, sv("c99-1"), &out, &err) == WP_OK);
    assert(out.data != NULL && strstr(out.data, "c99-1") != NULL);
    wp_owned_str_free(&out);

    assert(wp_projects_list_chats(cli, sv("proj-c99"), 10, sv(""), &out, &err) == WP_OK);
    assert(out.data != NULL && strstr(out.data, "Project Chat") != NULL);
    wp_owned_str_free(&out);

    assert(wp_projects_options(cli, &out, &err) == WP_OK);
    assert(out.data != NULL && strstr(out.data, "instructions") != NULL);
    wp_owned_str_free(&out);

    wp_sentinel_runtime_t *srt = NULL;
    assert(wp_sentinel_runtime_create(&srt, &err) == WP_OK);
    assert(wp_sentinel_runtime_build_requirement_token(srt, sv("free"), sv("send"), sv("Mozilla/5.0"), &out, &err) == WP_OK);
    assert(out.data != NULL && strncmp(out.data, "gAAAAAC", 7) == 0);
    wp_owned_str_free(&out);
    assert(wp_sentinel_runtime_clear(srt) == WP_OK);
    wp_sentinel_runtime_destroy(srt);

    wp_chat_send_options_t send_opts;
    wp_chat_send_options_init(&send_opts);
    send_opts.prompt = sv("Hello from C99");

    c99_stream_capture_t cap;
    memset(&cap, 0, sizeof(cap));
    wp_timing_snapshot_t timing;
    memset(&timing, 0, sizeof(timing));
    assert(wp_chats_send_stream(cli, &send_opts, c99_on_stream_event, &cap, &timing, &err) == WP_OK);
    assert(strcmp(cap.text, "Hello C99!") == 0);
    assert(cap.completed == 1);
    assert(timing.total_ms >= 0.0);

    // Callback early abort -> WP_ERR_CANCELLED
    memset(&cap, 0, sizeof(cap));
    cap.abort_after_first = 1;
    assert(wp_chats_send_stream(cli, &send_opts, c99_on_stream_event, &cap, NULL, &err) == WP_ERR_CANCELLED);
    assert(cap.delta_events == 1);

    // Pre-cancelled cancel token -> WP_ERR_CANCELLED without touching transport
    int before_stream_calls = mock.stream_calls;
    wp_cancel_token_t *tok = NULL;
    assert(wp_cancel_token_create(&alloc, &tok, &err) == WP_OK);
    wp_cancel_token_cancel(tok);
    send_opts.cancel_token = tok;
    memset(&cap, 0, sizeof(cap));
    assert(wp_chats_send_stream(cli, &send_opts, c99_on_stream_event, &cap, NULL, &err) == WP_ERR_CANCELLED);
    assert(mock.stream_calls == before_stream_calls);
    wp_cancel_token_destroy(tok);
    send_opts.cancel_token = NULL;

    // Rate limit status propagation
    mock.stream_429 = 1;
    assert(wp_chats_send_stream(cli, &send_opts, c99_on_stream_event, &cap, NULL, &err) == WP_ERR_RATE_LIMITED);
    assert(err.retry_after_ms == 9000);

    assert(wp_client_close(cli, &err) == WP_OK);
    wp_client_destroy(cli);
    wp_account_destroy(acc);
    wp_runtime_destroy(rt);
    wp_error_reset(&err);
    assert(stats.allocations == stats.frees);
}

static void test_c99_sentinel_pow(void) {
    wp_error_t err;
    wp_error_init(&err);

    wp_sentinel_pow_result_t pow_res;
    memset(&pow_res, 0, sizeof(pow_res));
    pow_res.struct_size = (uint32_t)sizeof(pow_res);
    const uint8_t pfx[] = "{\"p\":\"";
    const uint8_t mid[] = "\",\"n\":";
    const uint8_t sfx[] = "}";
    assert(wp_sentinel_solve_pow(
        sv("seed-c99"),
        (wp_bytes_view_t){pfx, sizeof(pfx) - 1},
        (wp_bytes_view_t){mid, sizeof(mid) - 1},
        (wp_bytes_view_t){sfx, sizeof(sfx) - 1},
        sv("0"),
        100000u,
        0,
        &pow_res,
        &err
    ) == WP_OK);
    assert(pow_res.solved == 1);
    assert(pow_res.token.data != NULL && pow_res.token.len > 0);
    wp_sentinel_pow_result_free(&pow_res);
    wp_error_reset(&err);
}

static void noop_async_status_cb(wp_status_t status, const wp_error_t *err, void *userdata) {
    (void)status;
    (void)err;
    (void)userdata;
}

static void noop_async_str_cb(
    wp_status_t status,
    wp_str_view_t result,
    const wp_error_t *err,
    void *userdata
) {
    (void)status;
    (void)result;
    (void)err;
    (void)userdata;
}

static void test_c99_async_abi_guards(void) {
    wp_error_t err;
    wp_error_init(&err);

    wp_runtime_t *rt = NULL;
    assert(wp_runtime_create(NULL, &rt, &err) == WP_OK);

    wp_kv_t cookies[1] = {{sv("sso"), sv("sso-val")}};
    wp_account_options_t acc_opts;
    wp_account_options_init(&acc_opts);
    acc_opts.provider = WP_PROVIDER_GROK;
    acc_opts.name = sv("c99-async-guard");
    acc_opts.cookies.items = cookies;
    acc_opts.cookies.count = 1;

    wp_account_t *acc = NULL;
    assert(wp_account_create(rt, &acc_opts, &acc, &err) == WP_OK);

    wp_client_t *cli = NULL;
    assert(wp_client_create(rt, acc, NULL, &cli, &err) == WP_OK);
    assert(wp_client_reactor(cli) == NULL);

    /* Without an attached or explicit reactor, async entrypoints reject with WP_ERR_INVALID_ARG. */
    assert(wp_client_open_async(cli, NULL, noop_async_status_cb, NULL, &err) == WP_ERR_INVALID_ARG);
    wp_error_reset(&err);

    assert(
        wp_chats_list_async(cli, NULL, sv(""), 0, noop_async_str_cb, NULL, &err) ==
        WP_ERR_INVALID_ARG
    );
    wp_error_reset(&err);

    assert(wp_models_list_async(cli, NULL, 0, noop_async_str_cb, NULL, &err) == WP_ERR_INVALID_ARG);
    wp_error_reset(&err);

    assert(wp_client_open_async(cli, NULL, NULL, NULL, &err) == WP_ERR_INVALID_ARG);
    wp_error_reset(&err);

    wp_reactor_t *reactor = NULL;
    assert(wp_reactor_create_shared(rt, &reactor, &err) == WP_OK);
    assert(reactor != NULL);

    assert(wp_client_attach_reactor(cli, reactor, &err) == WP_OK);
    assert(wp_client_reactor(cli) == reactor);

    /* Null client and not-yet-open state guards do not dispatch background work. */
    assert(wp_client_open_async(NULL, reactor, noop_async_status_cb, NULL, &err) == WP_ERR_INVALID_ARG);
    wp_error_reset(&err);

    assert(
        wp_chats_list_async(cli, NULL, sv(""), 0, noop_async_str_cb, NULL, &err) ==
        WP_ERR_INVALID_STATE
    );
    wp_error_reset(&err);

    assert(wp_models_list_async(cli, NULL, 0, noop_async_str_cb, NULL, &err) == WP_ERR_INVALID_STATE);
    wp_error_reset(&err);

    assert(
        wp_research_cancel_async(NULL, reactor, sv("s1"), noop_async_status_cb, NULL, &err) ==
        WP_ERR_INVALID_ARG
    );
    wp_error_reset(&err);

    assert(
        wp_research_cancel_async(cli, reactor, sv("s1"), noop_async_status_cb, NULL, &err) ==
        WP_ERR_INVALID_STATE
    );
    wp_error_reset(&err);

    assert(wp_client_attach_reactor(cli, NULL, &err) == WP_OK);
    assert(wp_client_reactor(cli) == NULL);

    assert(wp_client_open_async(cli, NULL, noop_async_status_cb, NULL, &err) == WP_ERR_INVALID_ARG);
    wp_error_reset(&err);

    wp_reactor_destroy(reactor);
    wp_client_destroy(cli);
    wp_account_destroy(acc);
    wp_runtime_destroy(rt);
    wp_error_reset(&err);
}

int main(int argc, char **argv) {
    test_abi_and_allocator();
    if (argc == 2 && strcmp(argv[1], "--abi-only") == 0) {
        puts("Core ABI and allocator tests passed.");
        return 0;
    }
    test_account_client_and_capabilities();
    test_frames_and_sentinel();
    test_abi_mismatch_enums_and_errors();
    test_c99_chatgpt_streaming_resources_and_leaks();
    test_c99_sentinel_pow();
    test_c99_async_abi_guards();
    puts("All pure C99 ABI tests passed.");
    return 0;
}
