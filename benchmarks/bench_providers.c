#include "bench_common.h"

#include <string.h>

typedef struct provider_mock_state {
    wp_provider_type_t provider;
    const char *stream_payload;
    size_t stream_len;
    int force_429;
} provider_mock_state_t;

static wp_status_t provider_mock_buffered(
    void *ctx,
    const wp_http_request_t *req,
    wp_http_response_t *out_resp,
    wp_error_t *err
) {
    const provider_mock_state_t *m = (const provider_mock_state_t *)ctx;
    const char *body = "{}";
    size_t blen;
    uint8_t *copy;
    (void)err;
    if (m->provider == WP_PROVIDER_CHATGPT) {
        if (bench_sv_contains(req->url, "/api/auth/session")) {
            body = "{\"accessToken\":\"tok-bench\"}";
        } else if (bench_sv_contains(req->url, "/backend-api/models")) {
            body = "{\"models\":[{\"slug\":\"gpt-5\"}]}";
        } else if (bench_sv_contains(req->url, "/backend-api/sentinel/chat-requirements/prepare")) {
            body = "{\"prepare_token\":\"prep-bench\",\"proofofwork\":{\"required\":false},\"turnstile\":{\"required\":false}}";
        }
    } else if (m->provider == WP_PROVIDER_CLAUDE) {
        if (bench_sv_contains(req->url, "/api/bootstrap")) {
            body =
                "{\"account\":{\"memberships\":[{\"organization\":{\"uuid\":\"11111111-1111-1111-1111-111111111111\",\"capabilities\":[\"chat\"]}}]}}";
        } else if (bench_sv_contains(req->url, "/model_selector/chat")) {
            body = "{\"models\":[{\"id\":\"claude-sonnet-4-6\"}]}";
        } else if (bench_sv_contains(req->url, "/chat_conversations")) {
            body = "{\"uuid\":\"cl-bench-1\"}";
        }
    } else if (m->provider == WP_PROVIDER_GEMINI) {
        if (bench_sv_contains(req->url, "/app")) {
            body = "\"SNlM0e\":\"tok-gem\",\"cfb2h\":\"bl-gem\",\"FdrFJe\":\"0\"";
        }
    } else if (m->provider == WP_PROVIDER_GROK) {
        if (bench_sv_contains(req->url, "/rest/user-settings")) {
            body = "{}";
        }
    }
    blen = strlen(body);
    copy = (uint8_t *)malloc(blen + 1u);
    if (copy == NULL) {
        return WP_ERR_OUT_OF_MEMORY;
    }
    memcpy(copy, body, blen + 1u);
    out_resp->status_code = 200u;
    out_resp->body.data = copy;
    out_resp->body.len = blen;
    out_resp->body.alloc_ctx_ = NULL;
    out_resp->body.free_fn_ = bench_free_heap_buf;
    out_resp->headers.items = NULL;
    out_resp->headers.count = 0;
    return WP_OK;
}

static wp_status_t provider_mock_stream(
    void *ctx,
    const wp_http_request_t *req,
    wp_http_chunk_cb on_chunk,
    void *chunk_userdata,
    uint32_t *out_status_code,
    wp_error_t *err
) {
    const provider_mock_state_t *m = (const provider_mock_state_t *)ctx;
    size_t pos = 0;
    (void)req;
    if (m->force_429) {
        *out_status_code = 429u;
        wp_error_reset(err);
        err->status = WP_ERR_RATE_LIMITED;
        err->http_status = 429u;
        err->retry_after_ms = 4500;
        return WP_ERR_RATE_LIMITED;
    }
    *out_status_code = 200u;
    while (pos < m->stream_len) {
        size_t take = (m->stream_len - pos) > 256u ? 256u : (m->stream_len - pos);
        if (on_chunk((wp_bytes_view_t){(const uint8_t *)(m->stream_payload + pos), take}, chunk_userdata) != 0) {
            return WP_ERR_CANCELLED;
        }
        pos += take;
    }
    return WP_OK;
}

typedef struct provider_stream_acc {
    size_t total_text_bytes;
    size_t delta_count;
    int completed;
    size_t abort_after_deltas;
} provider_stream_acc_t;

static int on_provider_stream_ev(const wp_stream_event_t *ev, void *userdata) {
    provider_stream_acc_t *acc = (provider_stream_acc_t *)userdata;
    if (ev->kind == WP_EVENT_OUTPUT_DELTA) {
        acc->delta_count += 1;
        acc->total_text_bytes += ev->text.len;
        if (acc->abort_after_deltas > 0 && acc->delta_count >= acc->abort_after_deltas) {
            return 1;
        }
    } else if (ev->kind == WP_EVENT_STATUS_TERMINAL && ev->operation_state == WP_OP_COMPLETED) {
        acc->completed = 1;
    }
    return 0;
}

static void build_chatgpt_stream(bench_str_builder_t *sb, size_t turns) {
    size_t i;
    const char *head =
        "data: {\"conversation_id\":\"conv-bench\",\"message\":{\"id\":\"m1\",\"author\":{\"role\":\"assistant\"},\"recipient\":\"all\",\"content\":{\"content_type\":\"text\",\"parts\":[\"";
    char *text_buf = (char *)malloc(turns + 1u);
    memset(text_buf, 'a', turns);
    bench_sb_append(sb, "data: {\"conversation_id\":\"conv-bench\"}\n\n");
    for (i = 1; i <= turns; ++i) {
        bench_sb_append(sb, head);
        bench_sb_append_n(sb, text_buf, i);
        bench_sb_append(sb, "\"]}}}\n\n");
    }
    bench_sb_append(sb, "data: [DONE]\n\n");
    free(text_buf);
}

static void build_claude_stream(bench_str_builder_t *sb, size_t turns) {
    size_t i;
    bench_sb_append(
        sb,
        "event: message_start\ndata: {\"type\":\"message_start\",\"message\":{\"uuid\":\"cl-m1\",\"model\":\"claude-sonnet-4-6\"}}\n\n"
    );
    bench_sb_append(
        sb,
        "event: content_block_start\ndata: {\"type\":\"content_block_start\",\"index\":0,\"content_block\":{\"type\":\"text\",\"text\":\"\"}}\n\n"
    );
    for (i = 0; i < turns; ++i) {
        bench_sb_append(
            sb,
            "event: content_block_delta\ndata: {\"type\":\"content_block_delta\",\"index\":0,\"delta\":{\"type\":\"text_delta\",\"text\":\"a\"}}\n\n"
        );
    }
    bench_sb_append(sb, "event: content_block_stop\ndata: {\"type\":\"content_block_stop\",\"index\":0}\n\n");
    bench_sb_append(sb, "event: message_stop\ndata: {\"type\":\"message_stop\"}\n\n");
}

static void build_gemini_stream(bench_str_builder_t *sb, size_t turns) {
    size_t i;
    char *text_buf = (char *)malloc(turns + 1u);
    bench_str_builder_t inner;
    memset(text_buf, 'a', turns);
    memset(&inner, 0, sizeof(inner));
    bench_sb_append(sb, ")]}'\n\n");
    for (i = 1; i <= turns; ++i) {
        char hdr[32];
        inner.len = 0;
        bench_sb_append(&inner, "[[\"wrb.fr\",null,\"[null,[\\\"c_b\\\",\\\"r_b\\\",\\\"rc_b\\\"],null,null,[[\\\"rc_b\\\",[\\\"");
        bench_sb_append_n(&inner, text_buf, i);
        bench_sb_append(&inner, "\\\"],null,null,null,null,null,null,[");
        bench_sb_append(&inner, i == turns ? "2" : "1");
        bench_sb_append(
            &inner,
            "]]],null,null,null,null,null,null,null,null,null,null,null,null,null,null,null,null,null,null,null,null,"
        );
        bench_sb_append(&inner, i == turns ? "\\\"done\\\"" : "null");
        bench_sb_append(&inner, "]\"]]");
        snprintf(hdr, sizeof(hdr), "%zu\n", inner.len + 1u);
        bench_sb_append(sb, hdr);
        bench_sb_append_n(sb, inner.data, inner.len);
        bench_sb_append(sb, "\n");
    }
    free(inner.data);
    free(text_buf);
}

static void build_grok_stream(bench_str_builder_t *sb, size_t turns) {
    size_t i;
    char *full = (char *)malloc(turns + 1u);
    memset(full, 'a', turns);
    full[turns] = '\0';
    bench_sb_append(
        sb,
        "{\"result\":{\"conversation\":{\"conversationId\":\"grk-b\"},\"response\":{\"responseId\":\"r-1\",\"token\":\"a\",\"isThinking\":false}}}\n"
    );
    for (i = 1; i < turns; ++i) {
        bench_sb_append(sb, "{\"result\":{\"response\":{\"token\":\"a\",\"isThinking\":false}}}\n");
    }
    bench_sb_append(sb, "{\"result\":{\"response\":{\"modelResponse\":{\"responseId\":\"r-1\",\"partial\":false,\"message\":\"");
    bench_sb_append_n(sb, full, turns);
    bench_sb_append(sb, "\"}}}}\n");
    free(full);
}

static int run_provider_bench(
    bench_context_t *ctx,
    wp_provider_type_t provider,
    size_t turns,
    int verify_only
) {
    bench_str_builder_t sb = {NULL, 0, 0};
    provider_mock_state_t mock;
    wp_transport_vtable_t vtable;
    wp_runtime_options_t rt_opts;
    wp_runtime_t *rt = NULL;
    wp_account_options_t acc_opts;
    wp_account_t *acc = NULL;
    wp_client_options_t cli_opts;
    wp_client_t *cli = NULL;
    wp_error_t err;
    wp_kv_t cookies[2];
    size_t cookie_count = 0;

    if (provider == WP_PROVIDER_CHATGPT) {
        build_chatgpt_stream(&sb, turns);
        cookies[0].key = bench_sv("__Secure-next-auth.session-token");
        cookies[0].value = bench_sv("s");
        cookies[1].key = bench_sv("oai-did");
        cookies[1].value = bench_sv("d");
        cookie_count = 2;
    } else if (provider == WP_PROVIDER_CLAUDE) {
        build_claude_stream(&sb, turns);
        cookies[0].key = bench_sv("sessionKey");
        cookies[0].value = bench_sv("sk-ant-sid01-b");
        cookie_count = 1;
    } else if (provider == WP_PROVIDER_GEMINI) {
        build_gemini_stream(&sb, turns);
        cookies[0].key = bench_sv("__Secure-1PSID");
        cookies[0].value = bench_sv("p");
        cookies[1].key = bench_sv("SID");
        cookies[1].value = bench_sv("s");
        cookie_count = 2;
    } else {
        build_grok_stream(&sb, turns);
        cookies[0].key = bench_sv("sso");
        cookies[0].value = bench_sv("v");
        cookies[1].key = bench_sv("sso-rw");
        cookies[1].value = bench_sv("w");
        cookie_count = 2;
    }

    ctx->bytes_per_iter = sb.len;
    memset(&mock, 0, sizeof(mock));
    mock.provider = provider;
    mock.stream_payload = sb.data;
    mock.stream_len = sb.len;

    memset(&vtable, 0, sizeof(vtable));
    vtable.struct_size = (uint32_t)sizeof(vtable);
    vtable.ctx = &mock;
    vtable.request_buffered = provider_mock_buffered;
    vtable.request_stream = provider_mock_stream;

    wp_error_init(&err);
    wp_runtime_options_init(&rt_opts);
    rt_opts.allocator = &ctx->alloc;
    WP_CHECK(wp_runtime_create(&rt_opts, &rt, &err) == WP_OK, "runtime create failed");

    wp_account_options_init(&acc_opts);
    acc_opts.provider = provider;
    acc_opts.name = bench_sv("bench");
    acc_opts.cookies = (wp_kv_list_t){cookies, cookie_count};
    WP_CHECK(wp_account_create(rt, &acc_opts, &acc, &err) == WP_OK, "account create failed");

    wp_client_options_init(&cli_opts);
    cli_opts.custom_transport = &vtable;
    WP_CHECK(wp_client_create(rt, acc, &cli_opts, &cli, &err) == WP_OK, "client create failed");
    WP_CHECK(wp_client_open(cli, &err) == WP_OK, "client open failed");

    {
        wp_chat_send_options_t send_opts;
        provider_stream_acc_t acc_st;
        wp_timing_snapshot_t timing;
        wp_chat_send_options_init(&send_opts);
        send_opts.prompt = bench_sv("Benchmark stream");
        memset(&acc_st, 0, sizeof(acc_st));
        memset(&timing, 0, sizeof(timing));
        WP_CHECK(wp_chats_send_stream(cli, &send_opts, on_provider_stream_ev, &acc_st, &timing, &err) == WP_OK,
                 "provider stream failed");
        WP_CHECK(acc_st.completed == 1, "expected terminal WP_OP_COMPLETED");
        WP_CHECK(acc_st.total_text_bytes == turns, "expected exact accumulated text length");
        WP_CHECK(timing.total_ms >= 0.0, "expected valid timing snapshot");

        if (verify_only) {
            memset(&acc_st, 0, sizeof(acc_st));
            acc_st.abort_after_deltas = 5u;
            WP_CHECK(wp_chats_send_stream(cli, &send_opts, on_provider_stream_ev, &acc_st, NULL, &err) == WP_ERR_CANCELLED,
                     "callback abort must return WP_ERR_CANCELLED");
            WP_CHECK(acc_st.delta_count == 5u, "callback abort must stop immediately");

            mock.force_429 = 1;
            memset(&acc_st, 0, sizeof(acc_st));
            WP_CHECK(wp_chats_send_stream(cli, &send_opts, on_provider_stream_ev, &acc_st, NULL, &err) == WP_ERR_RATE_LIMITED,
                     "429 must map to WP_ERR_RATE_LIMITED");
            WP_CHECK(err.retry_after_ms == 4500, "retry_after_ms must propagate");
            mock.force_429 = 0;
        }
    }

    WP_CHECK(wp_client_close(cli, &err) == WP_OK, "client close failed");
    wp_client_destroy(cli);
    wp_account_destroy(acc);
    wp_runtime_destroy(rt);
    wp_error_reset(&err);
    free(sb.data);
    return 0;
}

static int bench_provider_chatgpt_500(bench_context_t *ctx, int verify_only) {
    return run_provider_bench(ctx, WP_PROVIDER_CHATGPT, 500u, verify_only);
}

static int bench_provider_claude_1000(bench_context_t *ctx, int verify_only) {
    return run_provider_bench(ctx, WP_PROVIDER_CLAUDE, 1000u, verify_only);
}

static int bench_provider_gemini_400(bench_context_t *ctx, int verify_only) {
    return run_provider_bench(ctx, WP_PROVIDER_GEMINI, 400u, verify_only);
}

static int bench_provider_grok_1000(bench_context_t *ctx, int verify_only) {
    return run_provider_bench(ctx, WP_PROVIDER_GROK, 1000u, verify_only);
}

static int bench_models_cached_read_1000(bench_context_t *ctx, int verify_only) {
    provider_mock_state_t mock;
    wp_transport_vtable_t vtable;
    wp_runtime_options_t rt_opts;
    wp_runtime_t *rt = NULL;
    wp_account_options_t acc_opts;
    wp_account_t *acc = NULL;
    wp_client_options_t cli_opts;
    wp_client_t *cli = NULL;
    wp_kv_t cookies[2] = {
        {bench_sv("__Secure-next-auth.session-token"), bench_sv("s")},
        {bench_sv("oai-did"), bench_sv("d")}
    };
    wp_error_t err;
    int i;
    (void)verify_only;

    memset(&mock, 0, sizeof(mock));
    mock.provider = WP_PROVIDER_CHATGPT;
    memset(&vtable, 0, sizeof(vtable));
    vtable.struct_size = (uint32_t)sizeof(vtable);
    vtable.ctx = &mock;
    vtable.request_buffered = provider_mock_buffered;

    wp_error_init(&err);
    wp_runtime_options_init(&rt_opts);
    rt_opts.allocator = &ctx->alloc;
    WP_CHECK(wp_runtime_create(&rt_opts, &rt, &err) == WP_OK, "runtime create failed");

    wp_account_options_init(&acc_opts);
    acc_opts.provider = WP_PROVIDER_CHATGPT;
    acc_opts.name = bench_sv("cache-bench");
    acc_opts.cookies = (wp_kv_list_t){cookies, 2};
    WP_CHECK(wp_account_create(rt, &acc_opts, &acc, &err) == WP_OK, "account create failed");

    wp_client_options_init(&cli_opts);
    cli_opts.custom_transport = &vtable;
    WP_CHECK(wp_client_create(rt, acc, &cli_opts, &cli, &err) == WP_OK, "client create failed");
    WP_CHECK(wp_client_open(cli, &err) == WP_OK, "client open failed");

    for (i = 0; i < 1000; ++i) {
        wp_owned_str_t out = {NULL, 0, NULL, NULL};
        WP_CHECK(wp_models_list(cli, 0, &out, &err) == WP_OK, "models list failed");
        WP_CHECK(out.data != NULL && strstr(out.data, "gpt-5") != NULL, "expected cached gpt-5 model");
        wp_owned_str_free(&out);
    }

    WP_CHECK(wp_client_close(cli, &err) == WP_OK, "client close failed");
    wp_client_destroy(cli);
    wp_account_destroy(acc);
    wp_runtime_destroy(rt);
    wp_error_reset(&err);
    return 0;
}

static const bench_case_t kProviderCases[] = {
    {"providers.chatgpt.stream_500", "providers", 2, 20, 2, bench_provider_chatgpt_500},
    {"providers.claude.stream_1000", "providers", 2, 20, 2, bench_provider_claude_1000},
    {"providers.gemini.stream_400", "providers", 2, 20, 2, bench_provider_gemini_400},
    {"providers.grok.stream_1000", "providers", 2, 20, 2, bench_provider_grok_1000},
    {"providers.models.cached_1000", "providers", 2, 30, 2, bench_models_cached_read_1000}
};

const bench_case_t *bench_provider_cases(size_t *out_count) {
    *out_count = sizeof(kProviderCases) / sizeof(kProviderCases[0]);
    return kProviderCases;
}
