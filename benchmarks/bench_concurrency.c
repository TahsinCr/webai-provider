#include "bench_common.h"

#include <string.h>

#if defined(_WIN32)
#include <process.h>
#endif

typedef struct worker_mock_state {
    const char *claude_sse;
    size_t claude_len;
} worker_mock_state_t;

static wp_status_t worker_buffered(
    void *ctx,
    const wp_http_request_t *req,
    wp_http_response_t *out_resp,
    wp_error_t *err
) {
    const char *body = "{}";
    size_t blen;
    uint8_t *copy;
    (void)ctx;
    (void)err;
    if (bench_sv_contains(req->url, "/api/bootstrap")) {
        body =
            "{\"account\":{\"memberships\":[{\"organization\":{\"uuid\":\"11111111-1111-1111-1111-111111111111\",\"capabilities\":[\"chat\"]}}]}}";
    } else if (bench_sv_contains(req->url, "/chat_conversations")) {
        body = "{\"uuid\":\"cl-conc-1\"}";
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

static wp_status_t worker_stream(
    void *ctx,
    const wp_http_request_t *req,
    wp_http_chunk_cb on_chunk,
    void *chunk_userdata,
    uint32_t *out_status_code,
    wp_error_t *err
) {
    const worker_mock_state_t *m = (const worker_mock_state_t *)ctx;
    size_t pos = 0;
    (void)req;
    (void)err;
    *out_status_code = 200u;
    while (pos < m->claude_len) {
        size_t take = (m->claude_len - pos) > 256u ? 256u : (m->claude_len - pos);
        if (on_chunk((wp_bytes_view_t){(const uint8_t *)(m->claude_sse + pos), take}, chunk_userdata) != 0) {
            return WP_ERR_CANCELLED;
        }
        pos += take;
    }
    return WP_OK;
}

typedef struct worker_acc {
    size_t text_bytes;
    int completed;
} worker_acc_t;

static int on_worker_ev(const wp_stream_event_t *ev, void *userdata) {
    worker_acc_t *acc = (worker_acc_t *)userdata;
    if (ev->kind == WP_EVENT_OUTPUT_DELTA) {
        acc->text_bytes += ev->text.len;
    } else if (ev->kind == WP_EVENT_STATUS_TERMINAL && ev->operation_state == WP_OP_COMPLETED) {
        acc->completed = 1;
    }
    return 0;
}

static void build_claude_turns(bench_str_builder_t *sb, int turns) {
    int i;
    bench_sb_append(
        sb,
        "event: message_start\ndata: {\"type\":\"message_start\",\"message\":{\"uuid\":\"cl-c1\",\"model\":\"claude-sonnet-4-6\"}}\n\n"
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

typedef struct worker_arg {
    wp_runtime_t *rt;
    const char *claude_sse;
    size_t claude_len;
    int turns;
    int loops;
    int failed;
} worker_arg_t;

static void *concurrent_worker_run(void *raw) {
    worker_arg_t *arg = (worker_arg_t *)raw;
    worker_mock_state_t mock;
    wp_transport_vtable_t vtable;
    wp_account_options_t acc_opts;
    wp_account_t *acc = NULL;
    wp_client_options_t cli_opts;
    wp_client_t *cli = NULL;
    wp_kv_t cookies[1] = {{bench_sv("sessionKey"), bench_sv("sk-ant-sid01-thread")}};
    wp_error_t err;
    int i;

    mock.claude_sse = arg->claude_sse;
    mock.claude_len = arg->claude_len;

    memset(&vtable, 0, sizeof(vtable));
    vtable.struct_size = (uint32_t)sizeof(vtable);
    vtable.ctx = &mock;
    vtable.request_buffered = worker_buffered;
    vtable.request_stream = worker_stream;

    wp_error_init(&err);
    wp_account_options_init(&acc_opts);
    acc_opts.provider = WP_PROVIDER_CLAUDE;
    acc_opts.name = bench_sv("worker");
    acc_opts.cookies = (wp_kv_list_t){cookies, 1};

    if (wp_account_create(arg->rt, &acc_opts, &acc, &err) != WP_OK) {
        arg->failed = 1;
        wp_error_reset(&err);
        return NULL;
    }
    wp_client_options_init(&cli_opts);
    cli_opts.custom_transport = &vtable;
    if (wp_client_create(arg->rt, acc, &cli_opts, &cli, &err) != WP_OK || wp_client_open(cli, &err) != WP_OK) {
        arg->failed = 1;
        wp_client_destroy(cli);
        wp_account_destroy(acc);
        wp_error_reset(&err);
        return NULL;
    }

    for (i = 0; i < arg->loops; ++i) {
        wp_chat_send_options_t opts;
        worker_acc_t st;
        wp_chat_send_options_init(&opts);
        opts.prompt = bench_sv("Parallel stream");
        memset(&st, 0, sizeof(st));
        if (wp_chats_send_stream(cli, &opts, on_worker_ev, &st, NULL, &err) != WP_OK || !st.completed ||
            st.text_bytes != (size_t)arg->turns) {
            arg->failed = 1;
            break;
        }
    }

    wp_client_close(cli, &err);
    wp_client_destroy(cli);
    wp_account_destroy(acc);
    wp_error_reset(&err);
    return NULL;
}

#if defined(_WIN32)
static unsigned __stdcall win_worker_entry(void *raw) {
    concurrent_worker_run(raw);
    return 0;
}
#endif

static int bench_concurrency_parallel_4threads(bench_context_t *ctx, int verify_only) {
    const int n_threads = 4;
    const int turns = 100;
    const int per_thread_loops = 10;
    bench_str_builder_t sb = {NULL, 0, 0};
    wp_runtime_options_t rt_opts;
    wp_runtime_t *rt = NULL;
    wp_error_t err;
    worker_arg_t args[4];
    int i;

    build_claude_turns(&sb, turns);
    ctx->bytes_per_iter = sb.len * (size_t)(n_threads * per_thread_loops);

    wp_error_init(&err);
    wp_runtime_options_init(&rt_opts);
    rt_opts.allocator = &ctx->alloc;
    WP_CHECK(wp_runtime_create(&rt_opts, &rt, &err) == WP_OK, "shared runtime create failed");

    for (i = 0; i < n_threads; ++i) {
        args[i].rt = rt;
        args[i].claude_sse = sb.data;
        args[i].claude_len = sb.len;
        args[i].turns = turns;
        args[i].loops = per_thread_loops;
        args[i].failed = 0;
    }

#if defined(_WIN32)
    {
        HANDLE handles[4];
        for (i = 0; i < n_threads; ++i) {
            handles[i] = (HANDLE)_beginthreadex(NULL, 0, win_worker_entry, &args[i], 0, NULL);
            WP_CHECK(handles[i] != NULL, "beginthreadex failed");
        }
        WaitForMultipleObjects((DWORD)n_threads, handles, TRUE, INFINITE);
        for (i = 0; i < n_threads; ++i) {
            CloseHandle(handles[i]);
        }
    }
#else
    {
        pthread_t threads[4];
        for (i = 0; i < n_threads; ++i) {
            WP_CHECK(pthread_create(&threads[i], NULL, concurrent_worker_run, &args[i]) == 0,
                     "pthread_create failed");
        }
        for (i = 0; i < n_threads; ++i) {
            pthread_join(threads[i], NULL);
        }
    }
#endif

    for (i = 0; i < n_threads; ++i) {
        WP_CHECK(args[i].failed == 0, "worker thread reported invariant failure");
    }

    if (verify_only) {
        wp_cancel_token_t *parent = NULL;
        wp_cancel_token_t *children[128];
        int k;
        WP_CHECK(wp_cancel_token_create(&ctx->alloc, &parent, &err) == WP_OK, "parent token failed");
        for (k = 0; k < 128; ++k) {
            WP_CHECK(wp_cancel_token_create_child(parent, &ctx->alloc, &children[k], &err) == WP_OK,
                     "child token failed");
        }
        wp_cancel_token_cancel(parent);
        for (k = 0; k < 128; ++k) {
            WP_CHECK(wp_cancel_token_is_cancelled(children[k]) == 1, "child must observe parent cancel");
            wp_cancel_token_destroy(children[k]);
        }
        wp_cancel_token_destroy(parent);
    }

    wp_runtime_destroy(rt);
    wp_error_reset(&err);
    free(sb.data);
    return 0;
}

static const bench_case_t kConcurrencyCases[] = {
    {"concurrency.parallel_4threads", "concurrency", 1, 10, 2, bench_concurrency_parallel_4threads}
};

const bench_case_t *bench_concurrency_cases(size_t *out_count) {
    *out_count = sizeof(kConcurrencyCases) / sizeof(kConcurrencyCases[0]);
    return kConcurrencyCases;
}
