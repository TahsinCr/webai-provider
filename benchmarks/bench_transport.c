#include "bench_common.h"

#include <string.h>

typedef struct bench_transport_mock {
    const uint8_t *payload;
    size_t payload_len;
    size_t stream_chunk_size;
    size_t stream_chunks;
    uint32_t status_code;
} bench_transport_mock_t;

static wp_status_t mock_tr_buffered(
    void *ctx,
    const wp_http_request_t *req,
    wp_http_response_t *out_resp,
    wp_error_t *err
) {
    bench_transport_mock_t *m = (bench_transport_mock_t *)ctx;
    uint8_t *copy = (uint8_t *)malloc(m->payload_len);
    (void)req;
    (void)err;
    if (copy == NULL) {
        return WP_ERR_OUT_OF_MEMORY;
    }
    memcpy(copy, m->payload, m->payload_len);
    out_resp->status_code = m->status_code ? m->status_code : 200u;
    out_resp->body.data = copy;
    out_resp->body.len = m->payload_len;
    out_resp->body.alloc_ctx_ = NULL;
    out_resp->body.free_fn_ = bench_free_heap_buf;
    out_resp->headers.items = NULL;
    out_resp->headers.count = 0;
    return WP_OK;
}

static wp_status_t mock_tr_stream(
    void *ctx,
    const wp_http_request_t *req,
    wp_http_chunk_cb on_chunk,
    void *chunk_userdata,
    uint32_t *out_status_code,
    wp_error_t *err
) {
    bench_transport_mock_t *m = (bench_transport_mock_t *)ctx;
    size_t i;
    (void)req;
    (void)err;
    *out_status_code = 200u;
    for (i = 0; i < m->stream_chunks; ++i) {
        wp_bytes_view_t v = {m->payload, m->stream_chunk_size};
        if (on_chunk(v, chunk_userdata) != 0) {
            return WP_ERR_CANCELLED;
        }
    }
    return WP_OK;
}

static int run_transport_buffered(bench_context_t *ctx, size_t size, int verify_only) {
    uint8_t *buf = (uint8_t *)malloc(size);
    bench_transport_mock_t mock;
    wp_transport_vtable_t vtable;
    wp_transport_config_t cfg;
    wp_runtime_options_t rt_opts;
    wp_runtime_t *rt = NULL;
    wp_transport_t *tr = NULL;
    wp_http_request_t req;
    wp_http_response_t resp;
    wp_error_t err;

    WP_CHECK(buf != NULL, "malloc transport payload failed");
    memset(buf, 'B', size);
    ctx->bytes_per_iter = size;

    memset(&mock, 0, sizeof(mock));
    mock.payload = buf;
    mock.payload_len = size;
    mock.status_code = 200u;

    memset(&vtable, 0, sizeof(vtable));
    vtable.struct_size = (uint32_t)sizeof(vtable);
    vtable.ctx = &mock;
    vtable.request_buffered = mock_tr_buffered;

    wp_error_init(&err);
    wp_runtime_options_init(&rt_opts);
    rt_opts.allocator = &ctx->alloc;
    WP_CHECK(wp_runtime_create(&rt_opts, &rt, &err) == WP_OK, "runtime create failed");

    wp_transport_config_init(&cfg);
    cfg.max_response_bytes = size + 4096u;
    WP_CHECK(wp_transport_create(rt, bench_sv("https://chatgpt.com"), &cfg, &vtable, &tr, &err) == WP_OK,
             "transport create failed");

    wp_http_request_init(&req);
    req.method = bench_sv("GET");
    req.url = bench_sv("/fixture");
    req.check_status = 1;
    memset(&resp, 0, sizeof(resp));
    WP_CHECK(wp_transport_send(tr, &req, NULL, &resp, NULL, &err) == WP_OK, "transport send failed");
    WP_CHECK(resp.status_code == 200u && resp.body.len == size, "buffered size mismatch");
    wp_http_response_free(&resp);

    if (verify_only) {
        wp_http_request_t bad_req;
        wp_http_response_t bad_resp;
        wp_transport_config_t tiny_cfg;
        wp_transport_t *tiny_tr = NULL;
        wp_kv_t forged_host[1] = {{bench_sv("Host"), bench_sv("evil.example.com")}};

        wp_http_request_init(&bad_req);
        bad_req.method = bench_sv("GET");
        bad_req.url = bench_sv("https://evil.example.com/leak");
        memset(&bad_resp, 0, sizeof(bad_resp));
        WP_CHECK(wp_transport_send(tr, &bad_req, NULL, &bad_resp, NULL, &err) != WP_OK,
                 "cross-origin URL must be rejected");
        wp_http_response_free(&bad_resp);

        bad_req.url = bench_sv("/backend-api/../secret");
        memset(&bad_resp, 0, sizeof(bad_resp));
        WP_CHECK(wp_transport_send(tr, &bad_req, NULL, &bad_resp, NULL, &err) != WP_OK,
                 "path traversal URL must be rejected");
        wp_http_response_free(&bad_resp);

        bad_req.url = bench_sv("//evil.example.com/path");
        memset(&bad_resp, 0, sizeof(bad_resp));
        WP_CHECK(wp_transport_send(tr, &bad_req, NULL, &bad_resp, NULL, &err) != WP_OK,
                 "protocol-relative URL must be rejected");
        wp_http_response_free(&bad_resp);

        bad_req.url = bench_sv("/fixture");
        bad_req.headers = (wp_kv_list_t){forged_host, 1};
        memset(&bad_resp, 0, sizeof(bad_resp));
        WP_CHECK(wp_transport_send(tr, &bad_req, NULL, &bad_resp, NULL, &err) != WP_OK,
                 "forged Host header must be rejected");
        wp_http_response_free(&bad_resp);

        wp_transport_config_init(&tiny_cfg);
        tiny_cfg.max_response_bytes = 64u;
        WP_CHECK(
            wp_transport_create(rt, bench_sv("https://chatgpt.com"), &tiny_cfg, &vtable, &tiny_tr, &err) == WP_OK,
            "tiny transport create failed"
        );
        memset(&bad_resp, 0, sizeof(bad_resp));
        WP_CHECK(wp_transport_send(tiny_tr, &req, NULL, &bad_resp, NULL, &err) == WP_ERR_PROVIDER,
                 "oversized response must return WP_ERR_PROVIDER");
        wp_http_response_free(&bad_resp);
        wp_transport_destroy(tiny_tr);
    }

    wp_transport_destroy(tr);
    wp_runtime_destroy(rt);
    wp_error_reset(&err);
    free(buf);
    return 0;
}

static int bench_transport_16k(bench_context_t *ctx, int verify_only) {
    return run_transport_buffered(ctx, 16u * 1024u, verify_only);
}

static int bench_transport_8m(bench_context_t *ctx, int verify_only) {
    return run_transport_buffered(ctx, 8u * 1024u * 1024u, verify_only);
}

static int on_stream_chunk_sum(wp_bytes_view_t chunk, void *userdata) {
    size_t *total = (size_t *)userdata;
    *total += chunk.len;
    return 0;
}

static int bench_transport_stream_4000(bench_context_t *ctx, int verify_only) {
    uint8_t chunk[64];
    bench_transport_mock_t mock;
    wp_transport_vtable_t vtable;
    wp_runtime_options_t rt_opts;
    wp_runtime_t *rt = NULL;
    wp_transport_t *tr = NULL;
    wp_http_request_t req;
    wp_error_t err;
    size_t total_received = 0;
    (void)verify_only;

    memset(chunk, 'S', sizeof(chunk));
    ctx->bytes_per_iter = 4000u * sizeof(chunk);

    memset(&mock, 0, sizeof(mock));
    mock.payload = chunk;
    mock.stream_chunk_size = sizeof(chunk);
    mock.stream_chunks = 4000u;

    memset(&vtable, 0, sizeof(vtable));
    vtable.struct_size = (uint32_t)sizeof(vtable);
    vtable.ctx = &mock;
    vtable.request_stream = mock_tr_stream;

    wp_error_init(&err);
    wp_runtime_options_init(&rt_opts);
    rt_opts.allocator = &ctx->alloc;
    WP_CHECK(wp_runtime_create(&rt_opts, &rt, &err) == WP_OK, "runtime create failed");
    WP_CHECK(wp_transport_create(rt, bench_sv("https://claude.ai"), NULL, &vtable, &tr, &err) == WP_OK,
             "transport create failed");

    wp_http_request_init(&req);
    req.method = bench_sv("POST");
    req.url = bench_sv("/fixture");
    req.check_status = 1;
    WP_CHECK(wp_transport_stream(tr, &req, NULL, NULL, on_stream_chunk_sum, &total_received, NULL, &err) == WP_OK,
             "transport stream failed");
    WP_CHECK(total_received == ctx->bytes_per_iter, "stream byte sum mismatch");

    wp_transport_destroy(tr);
    wp_runtime_destroy(rt);
    wp_error_reset(&err);
    return 0;
}

static const bench_case_t kTransportCases[] = {
    {"transport.buffer.16k", "transport", 3, 50, 3, bench_transport_16k},
    {"transport.buffer.8m", "transport", 1, 12, 2, bench_transport_8m},
    {"transport.stream.4000chunks", "transport", 2, 25, 2, bench_transport_stream_4000}
};

const bench_case_t *bench_transport_cases(size_t *out_count) {
    *out_count = sizeof(kTransportCases) / sizeof(kTransportCases[0]);
    return kTransportCases;
}
