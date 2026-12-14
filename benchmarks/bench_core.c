#include "bench_common.h"

#include <string.h>

typedef struct frame_count_state {
    size_t count;
    char last_head[64];
    size_t last_len;
} frame_count_state_t;

static int on_bench_sse_frame(const wp_sse_frame_t *frame, void *userdata) {
    frame_count_state_t *st = (frame_count_state_t *)userdata;
    st->count += 1;
    st->last_len = frame->data.len;
    if (frame->data.len < sizeof(st->last_head) && frame->data.data != NULL) {
        memcpy(st->last_head, frame->data.data, frame->data.len);
        st->last_head[frame->data.len] = '\0';
    }
    return 0;
}

static int on_bench_jspb_frame(wp_str_view_t json_payload, void *userdata) {
    frame_count_state_t *st = (frame_count_state_t *)userdata;
    st->count += 1;
    st->last_len = json_payload.len;
    if (json_payload.len < sizeof(st->last_head) && json_payload.data != NULL) {
        memcpy(st->last_head, json_payload.data, json_payload.len);
        st->last_head[json_payload.len] = '\0';
    }
    return 0;
}

static int bench_frames_sse_split_2000(bench_context_t *ctx, int verify_only) {
    const char *unit =
        "\xEF\xBB\xBF: keepalive\r\nevent: delta\r\nid: 42\r\ndata: {\"delta\":\"hello\"}\r\n\r\n";
    size_t unit_len = strlen(unit);
    size_t n_frames = 2000u;
    size_t total_len = unit_len * n_frames;
    uint8_t *buf = (uint8_t *)malloc(total_len);
    size_t i;
    size_t pos = 0;
    wp_error_t err;
    wp_sse_decoder_t *dec = NULL;
    frame_count_state_t state;

    WP_CHECK(buf != NULL, "malloc sse payload failed");
    for (i = 0; i < n_frames; ++i) {
        memcpy(buf + i * unit_len, unit, unit_len);
    }
    ctx->bytes_per_iter = total_len;

    wp_error_init(&err);
    WP_CHECK(wp_sse_decoder_create(NULL, &ctx->alloc, &dec, &err) == WP_OK, "sse create failed");
    memset(&state, 0, sizeof(state));

    while (pos < total_len) {
        size_t chunk = (total_len - pos) > 11u ? 11u : (total_len - pos);
        int final_flag = (pos + chunk == total_len) ? 1 : 0;
        wp_bytes_view_t view = {buf + pos, chunk};
        WP_CHECK(
            wp_sse_decoder_feed(dec, view, (uint8_t)final_flag, on_bench_sse_frame, &state, &err) == WP_OK,
            "sse feed failed"
        );
        pos += chunk;
    }
    WP_CHECK(state.count == n_frames, "expected 2000 SSE frames");
    WP_CHECK(strcmp(state.last_head, "{\"delta\":\"hello\"}") == 0, "SSE payload mismatch");

    if (verify_only) {
        wp_sse_config_t cfg;
        wp_sse_decoder_t *small_dec = NULL;
        uint8_t big_line[256];
        wp_status_t overflow_rc;
        wp_sse_config_init(&cfg);
        cfg.max_event_bytes = 64u;
        memcpy(big_line, "data: ", 6u);
        memset(big_line + 6u, 'x', sizeof(big_line) - 8u);
        big_line[sizeof(big_line) - 2u] = '\n';
        big_line[sizeof(big_line) - 1u] = '\n';
        WP_CHECK(wp_sse_decoder_create(&cfg, &ctx->alloc, &small_dec, &err) == WP_OK,
                 "bounded sse create failed");
        overflow_rc = wp_sse_decoder_feed(
            small_dec, (wp_bytes_view_t){big_line, sizeof(big_line)}, 1, on_bench_sse_frame, &state, &err
        );
        WP_CHECK(overflow_rc == WP_ERR_FRAME_DECODE || overflow_rc == WP_ERR_BUFFER_TOO_SMALL,
                 "bounded SSE decoder must fail on oversized event");
        wp_sse_decoder_destroy(small_dec);
    }

    wp_sse_decoder_destroy(dec);
    wp_error_reset(&err);
    free(buf);
    return 0;
}

static int run_jspb_bench(
    bench_context_t *ctx,
    const char *payload_json,
    size_t utf16_len,
    int verify_only
) {
    char header[32];
    int hlen = snprintf(header, sizeof(header), "%zu\n", utf16_len);
    size_t plen = strlen(payload_json);
    size_t unit_len = (size_t)hlen + plen + 1u;
    size_t n_frames = 2000u;
    const char *prefix = ")]}'\n\n";
    size_t pfx_len = strlen(prefix);
    size_t total_len = pfx_len + unit_len * n_frames;
    uint8_t *buf = (uint8_t *)malloc(total_len);
    size_t i;
    size_t pos = 0;
    wp_error_t err;
    wp_jspb_config_t cfg;
    wp_jspb_decoder_t *dec = NULL;
    frame_count_state_t state;
    const char *actual_json;

    WP_CHECK(buf != NULL, "malloc jspb payload failed");
    memcpy(buf, prefix, pfx_len);
    for (i = 0; i < n_frames; ++i) {
        size_t off = pfx_len + i * unit_len;
        memcpy(buf + off, header, (size_t)hlen);
        memcpy(buf + off + (size_t)hlen, payload_json, plen);
        buf[off + (size_t)hlen + plen] = '\n';
    }
    ctx->bytes_per_iter = total_len;

    wp_error_init(&err);
    wp_jspb_config_init(&cfg);
    cfg.prefix = bench_sv(prefix);
    cfg.length_includes_separator = 1;
    WP_CHECK(wp_jspb_decoder_create(&cfg, &ctx->alloc, &dec, &err) == WP_OK, "jspb create failed");
    memset(&state, 0, sizeof(state));

    while (pos < total_len) {
        size_t chunk = (total_len - pos) > 13u ? 13u : (total_len - pos);
        int final_flag = (pos + chunk == total_len) ? 1 : 0;
        wp_bytes_view_t view = {buf + pos, chunk};
        WP_CHECK(
            wp_jspb_decoder_feed(dec, view, (uint8_t)final_flag, on_bench_jspb_frame, &state, &err) == WP_OK,
            "jspb feed failed"
        );
        pos += chunk;
    }
    WP_CHECK(state.count == n_frames, "expected 2000 JSPB frames");
    actual_json = (state.last_head[0] == '\n') ? (state.last_head + 1) : state.last_head;
    WP_CHECK(strcmp(actual_json, payload_json) == 0, "JSPB payload mismatch");

    if (verify_only) {
        wp_jspb_decoder_t *bad_dec = NULL;
        const char *bad_payload = ")]}'\n\n999999999\n[]";
        wp_jspb_config_t small_cfg;
        wp_status_t brc;
        wp_jspb_config_init(&small_cfg);
        small_cfg.prefix = bench_sv(prefix);
        small_cfg.max_frame_units = 64u;
        WP_CHECK(wp_jspb_decoder_create(&small_cfg, &ctx->alloc, &bad_dec, &err) == WP_OK,
                 "bounded jspb create failed");
        brc = wp_jspb_decoder_feed(
            bad_dec,
            (wp_bytes_view_t){(const uint8_t *)bad_payload, strlen(bad_payload)},
            1,
            on_bench_jspb_frame,
            &state,
            &err
        );
        WP_CHECK(brc == WP_ERR_FRAME_DECODE || brc == WP_ERR_BUFFER_TOO_SMALL,
                 "bounded JSPB decoder must reject oversized frame length");
        wp_jspb_decoder_destroy(bad_dec);
    }

    wp_jspb_decoder_destroy(dec);
    wp_error_reset(&err);
    free(buf);
    return 0;
}

static int bench_frames_jspb_ascii_2000(bench_context_t *ctx, int verify_only) {
    const char *p = "[[\"fixture\",\"ASCII payload\"]]";
    return run_jspb_bench(ctx, p, strlen(p) + 1u, verify_only);
}

static int bench_frames_jspb_utf16_2000(bench_context_t *ctx, int verify_only) {
    /* 4-byte UTF-8 emoji equals 2 UTF-16 code units (-2 byte offset). */
    const char *p = "[[\"fixture\",\"Merhaba \xF0\x9F\x9A\x80\"]]";
    return run_jspb_bench(ctx, p, strlen(p) - 2u + 1u, verify_only);
}

static int bench_compression_lz4_64k(bench_context_t *ctx, int verify_only) {
    const size_t raw_size = 64u * 1024u;
    uint8_t *raw = (uint8_t *)malloc(raw_size);
    const char *pattern = "{\"role\":\"assistant\",\"content\":\"stream chunk payload data 0123456789\"}";
    size_t plen = strlen(pattern);
    size_t pos = 0;
    wp_error_t err;
    wp_owned_bytes_t comp = {NULL, 0, NULL, NULL};
    wp_owned_bytes_t decomp = {NULL, 0, NULL, NULL};

    WP_CHECK(raw != NULL, "malloc 64k buffer failed");
    while (pos < raw_size) {
        size_t take = (raw_size - pos) < plen ? (raw_size - pos) : plen;
        memcpy(raw + pos, pattern, take);
        pos += take;
    }
    ctx->bytes_per_iter = raw_size;

    wp_error_init(&err);
    WP_CHECK(wp_lz4_compress((wp_bytes_view_t){raw, raw_size}, &ctx->alloc, &comp, &err) == WP_OK,
             "lz4 compress failed");
    WP_CHECK(comp.len > 0 && comp.len < raw_size, "expected compressible JSON payload");
    WP_CHECK(
        wp_lz4_decompress((wp_bytes_view_t){comp.data, comp.len}, raw_size + 1024u, &ctx->alloc, &decomp, &err) == WP_OK,
        "lz4 decompress failed"
    );
    WP_CHECK(decomp.len == raw_size && memcmp(decomp.data, raw, raw_size) == 0, "lz4 roundtrip mismatch");

    if (verify_only) {
        wp_owned_bytes_t too_small = {NULL, 0, NULL, NULL};
        wp_status_t brc = wp_lz4_decompress(
            (wp_bytes_view_t){comp.data, comp.len}, 64u, &ctx->alloc, &too_small, &err
        );
        WP_CHECK(brc == WP_ERR_CONTENT || brc == WP_ERR_BUFFER_TOO_SMALL,
                 "lz4 decompress must enforce max_output_bytes limit");
        wp_owned_bytes_free(&too_small);
    }

    wp_owned_bytes_free(&comp);
    wp_owned_bytes_free(&decomp);
    wp_error_reset(&err);
    free(raw);
    return 0;
}

static int bench_sentinel_fnv1a_1000(bench_context_t *ctx, int verify_only) {
    const char *sample = "seed-\xF0\x9F\x9A\x80";
    char hex[9];
    wp_error_t err;
    int i;
    (void)verify_only;

    ctx->bytes_per_iter = strlen(sample) * 1000u;
    wp_error_init(&err);
    for (i = 0; i < 1000; ++i) {
        WP_CHECK(wp_sentinel_fnv1a_utf8(bench_sv(sample), hex, &err) == WP_OK, "fnv1a failed");
        WP_CHECK(strcmp(hex, "91c6ee9b") == 0, "fnv1a golden hash mismatch");
    }
    wp_error_reset(&err);
    return 0;
}

static int bench_sentinel_pow_diff00(bench_context_t *ctx, int verify_only) {
    wp_error_t err;
    wp_sentinel_pow_result_t res;
    const uint8_t pfx[] = "{\"p\":\"";
    const uint8_t mid[] = "\",\"n\":";
    const uint8_t sfx[] = "}";
    (void)verify_only;
    (void)ctx;

    wp_error_init(&err);
    memset(&res, 0, sizeof(res));
    res.struct_size = (uint32_t)sizeof(res);
    WP_CHECK(
        wp_sentinel_solve_pow(
            bench_sv("bench-seed-42"),
            (wp_bytes_view_t){pfx, sizeof(pfx) - 1u},
            (wp_bytes_view_t){mid, sizeof(mid) - 1u},
            (wp_bytes_view_t){sfx, sizeof(sfx) - 1u},
            bench_sv("00"),
            500000u,
            0,
            &res,
            &err
        ) == WP_OK,
        "solve_pow failed"
    );
    WP_CHECK(res.solved == 1, "expected difficulty 00 solved within 500k attempts");
    WP_CHECK(res.token.data != NULL && res.token.len > 0, "expected non-empty PoW token");
    wp_sentinel_pow_result_free(&res);
    wp_error_reset(&err);
    return 0;
}

static int bench_auth_policy_and_fingerprint(bench_context_t *ctx, int verify_only) {
    wp_error_t err;
    wp_runtime_options_t rt_opts;
    wp_runtime_t *rt = NULL;
    wp_kv_t gem_cookies[2] = {
        {bench_sv("__Secure-1PSID"), bench_sv("psid-val")},
        {bench_sv("SID"), bench_sv("sid-val")}
    };
    wp_kv_t gpt_cookies[2] = {
        {bench_sv("__Secure-next-auth.session-token"), bench_sv("tok-gpt")},
        {bench_sv("oai-did"), bench_sv("did-gpt")}
    };
    wp_kv_t cl_cookies[1] = {{bench_sv("sessionKey"), bench_sv("sk-ant-sid01-abc")}};
    wp_kv_t grk_cookies[2] = {
        {bench_sv("sso"), bench_sv("sso-val")},
        {bench_sv("sso-rw"), bench_sv("rw-val")}
    };
    wp_account_options_t acc_opts;
    wp_account_t *acc = NULL;
    wp_owned_str_t fp = {NULL, 0, NULL, NULL};
    int i;

    wp_error_init(&err);
    wp_runtime_options_init(&rt_opts);
    rt_opts.allocator = &ctx->alloc;
    WP_CHECK(wp_runtime_create(&rt_opts, &rt, &err) == WP_OK, "runtime create failed");

    for (i = 0; i < 100; ++i) {
        WP_CHECK(wp_cookie_policy_validate(WP_PROVIDER_GEMINI, (wp_kv_list_t){gem_cookies, 2}, &err) == WP_OK,
                 "gemini policy failed");
        WP_CHECK(wp_cookie_policy_validate(WP_PROVIDER_CHATGPT, (wp_kv_list_t){gpt_cookies, 2}, &err) == WP_OK,
                 "chatgpt policy failed");
        WP_CHECK(wp_cookie_policy_validate(WP_PROVIDER_CLAUDE, (wp_kv_list_t){cl_cookies, 1}, &err) == WP_OK,
                 "claude policy failed");
        WP_CHECK(wp_cookie_policy_validate(WP_PROVIDER_GROK, (wp_kv_list_t){grk_cookies, 2}, &err) == WP_OK,
                 "grok policy failed");
    }

    wp_account_options_init(&acc_opts);
    acc_opts.provider = WP_PROVIDER_GEMINI;
    acc_opts.name = bench_sv("bench-gemini");
    acc_opts.cookies = (wp_kv_list_t){gem_cookies, 2};
    WP_CHECK(wp_account_create(rt, &acc_opts, &acc, &err) == WP_OK, "account create failed");
    WP_CHECK(wp_account_session_fingerprint(acc, &fp, &err) == WP_OK, "fingerprint failed");
    WP_CHECK(
        strcmp(fp.data, "13bd7debaa641c4a1654b4c5352357ad53dca20f8abe7b226f1a7f1512359166") == 0,
        "golden SHA-256 fingerprint mismatch"
    );
    wp_owned_str_free(&fp);

    if (verify_only) {
        wp_kv_t bad_empty[1] = {{bench_sv("SID"), bench_sv("only-sid")}};
        wp_kv_t bad_crlf[1] = {{bench_sv("sessionKey"), bench_sv("bad\r\ninjected")}};
        WP_CHECK(wp_cookie_policy_validate(WP_PROVIDER_GEMINI, (wp_kv_list_t){bad_empty, 1}, &err) != WP_OK,
                 "missing required cookie must fail");
        WP_CHECK(wp_cookie_policy_validate(WP_PROVIDER_CLAUDE, (wp_kv_list_t){bad_crlf, 1}, &err) != WP_OK,
                 "CRLF header injection in cookie must fail");
    }

    wp_account_destroy(acc);
    wp_runtime_destroy(rt);
    wp_error_reset(&err);
    return 0;
}

static const bench_case_t kCoreCases[] = {
    {"frames.sse.split_2000", "frames", 2, 25, 2, bench_frames_sse_split_2000},
    {"frames.jspb.ascii_2000", "frames", 2, 25, 2, bench_frames_jspb_ascii_2000},
    {"frames.jspb.utf16_emoji_2000", "frames", 2, 25, 2, bench_frames_jspb_utf16_2000},
    {"compression.lz4.64k_roundtrip", "compression", 3, 40, 3, bench_compression_lz4_64k},
    {"sentinel.fnv1a_utf8_1000", "sentinel", 3, 50, 3, bench_sentinel_fnv1a_1000},
    {"sentinel.solve_pow.diff00", "sentinel", 1, 15, 2, bench_sentinel_pow_diff00},
    {"auth.policy_and_fingerprint", "auth", 2, 30, 2, bench_auth_policy_and_fingerprint}
};

const bench_case_t *bench_core_cases(size_t *out_count) {
    *out_count = sizeof(kCoreCases) / sizeof(kCoreCases[0]);
    return kCoreCases;
}
