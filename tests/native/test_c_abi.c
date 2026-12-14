#include "webaiprovider/webaiprovider.h"
#include "webaiprovider_addons/browser_auth.h"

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
    assert(wp_abi_version() == ((1u << 16) | (0u << 8) | 0u));
    assert(strcmp(wp_version_string(), WP_VERSION_STRING) == 0);
    assert(strcmp(wp_status_code_name(WP_ERR_RATE_LIMITED), "rate_limited") == 0);
    assert(strcmp(wp_status_code_name(WP_ERR_CHAT_RATE_LIMIT), "chat_rate_limit") == 0);
    assert(strcmp(wp_status_code_name(WP_ERR_PROMPT_TOO_LONG), "prompt_too_long") == 0);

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
    wp_cancel_token_cancel(parent);
    assert(wp_cancel_token_is_cancelled(parent) == 1);
    assert(wp_cancel_token_is_cancelled(child) == 1);
    wp_cancel_token_destroy(child);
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

int main(void) {
    test_abi_and_allocator();
    test_account_client_and_capabilities();
    test_frames_and_sentinel();
    puts("All pure C99 ABI tests passed.");
    return 0;
}
