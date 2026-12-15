#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#include "core/concurrency/bounded_cache.hpp"
#include "core/concurrency/cancel_token.hpp"
#include "core/concurrency/keyed_limiter.hpp"
#include "core/concurrency/latest_coordinator.hpp"
#include "core/concurrency/pipeline.hpp"
#include "core/concurrency/single_flight.hpp"
#include "core/cookie_policy.hpp"
#include "core/frames/jspb_decoder.hpp"
#include "core/frames/sse_decoder.hpp"
#include "core/state_machine.hpp"
#include "core/timing.hpp"
#include "webaiprovider/webaiprovider.hpp"

namespace {

void test_cpp_raii_wrapper() {
    auto rt_res = wp::Runtime::create();
    assert(rt_res.has_value());
    auto rt = std::move(rt_res).value();

    auto acc_res = wp::Account::from_cookies(
        rt,
        WP_PROVIDER_CHATGPT,
        {
            {"__Secure-next-auth.session-token.0", "part0"},
            {"__Secure-next-auth.session-token.1", "part1"},
            {"cf_clearance", "noise-token"},
        },
        "acc-custom",
        "Work"
    );
    assert(acc_res.has_value());
    auto acc = std::move(acc_res).value();
    assert(acc.id() == "acc-custom");

    auto fp_res = acc.session_fingerprint();
    assert(fp_res.has_value());
    assert(fp_res.value() == "ed4e9138542512f3860c8b8a4e8fee46cb4c62335ed4cee4239f846945cd4218");

    int mock_calls = 0;
    wp_transport_vtable_t vtable{};
    vtable.struct_size = sizeof(vtable);
    vtable.ctx = &mock_calls;
    vtable.request_buffered = [](
                                  void *ctx,
                                  const wp_http_request_t *,
                                  wp_http_response_t *out_resp,
                                  wp_error_t *
                              ) -> wp_status_t {
        *static_cast<int *>(ctx) += 1;
        static constexpr const char kBody[] = R"({"accessToken":"tok-cpp"})";
        auto *buf = static_cast<uint8_t *>(std::malloc(sizeof(kBody)));
        assert(buf != nullptr);
        std::memcpy(buf, kBody, sizeof(kBody));
        out_resp->status_code = 200;
        out_resp->body.data = buf;
        out_resp->body.len = sizeof(kBody) - 1;
        out_resp->body.alloc_ctx_ = nullptr;
        out_resp->body.free_fn_ = [](void *, void *p) { std::free(p); };
        out_resp->headers.items = nullptr;
        out_resp->headers.count = 0;
        return WP_OK;
    };

    wp_client_options_t cli_opts{};
    wp_client_options_init(&cli_opts);
    cli_opts.custom_transport = &vtable;

    auto cli_res = wp::Client::create(rt, acc, &cli_opts);
    assert(cli_res.has_value());
    auto cli = std::move(cli_res).value();
    assert(cli.lifecycle_state() == WP_LIFECYCLE_CREATED);
    assert(cli.has_capability(WP_CAP_DEEP_RESEARCH));
    assert(cli.open().has_value());
    assert(mock_calls == 1);
    assert(cli.lifecycle_state() == WP_LIFECYCLE_OPEN);
    assert(cli.audio().limits().value().find("chatgpt") != std::string::npos);
    assert(cli.close().has_value());
    assert(cli.lifecycle_state() == WP_LIFECYCLE_CLOSED);
}

void test_state_machines() {
    auto life = wp::core::make_lifecycle_machine();
    assert(life.state() == WP_LIFECYCLE_CREATED);
    assert(!life.transition(WP_LIFECYCLE_OPEN));
    assert(life.transition(WP_LIFECYCLE_OPENING));
    assert(life.transition(WP_LIFECYCLE_OPEN_FAILED));
    assert(life.transition(WP_LIFECYCLE_OPENING));
    assert(life.transition(WP_LIFECYCLE_OPEN));
    assert(life.transition(WP_LIFECYCLE_CLOSING));
    assert(life.transition(WP_LIFECYCLE_CLOSED));
    assert(life.is_terminal());
    assert(!life.transition(WP_LIFECYCLE_CLOSING));

    auto op = wp::core::make_operation_machine();
    assert(op.transition(WP_OP_PREPARING));
    assert(op.transition(WP_OP_SENDING));
    assert(op.transition(WP_OP_STREAMING));
    assert(op.transition(WP_OP_COMPLETED));
    assert(op.is_terminal());
}

void test_single_flight_and_partial_waiter_cancellation() {
    using wp::core::concurrency::CancelTokenState;
    using wp::core::concurrency::FlightOutcome;
    using wp::core::concurrency::SingleFlight;

    SingleFlight<std::string, int> sf;
    std::atomic<int> executions{0};

    std::atomic<bool> inside_flight{false};
    std::atomic<bool> allow_finish{false};
    std::atomic<bool> shared_saw_cancel{false};

    auto w1_cancel = CancelTokenState::create();
    auto w2_cancel = CancelTokenState::create();

    SingleFlight<std::string, int>::FlightResult r1;
    SingleFlight<std::string, int>::FlightResult r2;

    std::thread t1([&]() {
        r1 = sf.execute("key-a", w1_cancel, [&](const std::shared_ptr<CancelTokenState> &sc) {
            executions.fetch_add(1);
            inside_flight.store(true);
            while (!allow_finish.load()) {
                if (sc->is_cancelled()) {
                    shared_saw_cancel.store(true);
                    return std::optional<int>{};
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            return std::optional<int>{42};
        });
    });

    while (!inside_flight.load()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    std::thread t2([&]() {
        r2 = sf.execute("key-a", w2_cancel, [&](const std::shared_ptr<CancelTokenState> &) {
            executions.fetch_add(1);
            return std::optional<int>{999};
        });
    });

    std::this_thread::sleep_for(std::chrono::milliseconds(15));
    // Cancel only waiter 1; shared execution MUST continue for waiter 2.
    w1_cancel->cancel();
    std::this_thread::sleep_for(std::chrono::milliseconds(15));
    assert(!shared_saw_cancel.load());

    allow_finish.store(true);
    t1.join();
    t2.join();

    assert(executions.load() == 1);
    assert(r1.outcome == FlightOutcome::CANCELLED);
    assert(r2.outcome == FlightOutcome::COMPLETED);
    assert(r2.shared);
    assert(r2.value == 42);
    assert(sf.in_flight_count() == 0);

    // Cancelling ALL waiters must propagate cancellation into the shared flight.
    auto only_cancel = CancelTokenState::create();
    auto cancelled = sf.execute("key-solo", only_cancel, [&](const auto &shared) {
        only_cancel->cancel();
        assert(shared->is_cancelled());
        // A new caller must not join the cancelled flight while its leader unwinds.
        auto retry = sf.execute("key-solo", nullptr, [](const auto &) { return 7; });
        assert(!retry.shared && retry.value == 7);
        return std::optional<int>{};
    });
    assert(cancelled.outcome == FlightOutcome::CANCELLED);
    assert(sf.in_flight_count() == 0);
}

void test_latest_coordinator_limiter_cache_and_pipeline() {
    using namespace wp::core::concurrency;

    LatestTaskCoordinator<std::string> coord;
    auto l1 = coord.start("chat-1");
    assert(!l1.token->is_cancelled());
    auto l2 = coord.start("chat-1");
    assert(l1.token->is_cancelled());
    assert(!l2.token->is_cancelled());
    assert(!coord.is_current("chat-1", l1.generation));
    assert(coord.is_current("chat-1", l2.generation));
    coord.finish("chat-1", l2.generation);
    assert(coord.active_count() == 0);

    KeyedConcurrencyLimiter<std::string> limiter(2);
    std::atomic<int> concurrent{0};
    std::atomic<int> peak{0};
    std::vector<std::thread> workers;
    for (int i = 0; i < 6; ++i) {
        workers.emplace_back([&]() {
            auto permit = limiter.acquire("acc-1");
            assert(permit.acquired());
            int cur = concurrent.fetch_add(1) + 1;
            int prev = peak.load();
            while (cur > prev && !peak.compare_exchange_weak(prev, cur)) {}
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            concurrent.fetch_sub(1);
        });
    }
    for (auto &w : workers) w.join();
    assert(peak.load() <= 2);
    assert(limiter.tracked_keys() == 0);

    BoundedCache<std::string, std::string> cache(2, 10, std::chrono::milliseconds(100));
    auto t0 = BoundedCache<std::string, std::string>::Clock::now();
    cache.put("a", "1234", 4, t0);
    cache.put("b", "5678", 4, t0);
    assert(cache.get("a", t0) == "1234");
    cache.put("c", "90", 4, t0);  // total 12 > 10 bytes -> evicts LRU ("b")
    assert(!cache.get("b", t0).has_value());
    assert(cache.get("a", t0) == "1234");
    assert(cache.get("c", t0) == "90");
    cache.put("c", "new", 3, t0 + std::chrono::milliseconds(50));
    assert(cache.get("a", t0 + std::chrono::milliseconds(99)));
    cache.put("d", "fresh", 5, t0 + std::chrono::milliseconds(100));
    assert(cache.size() == 2 && cache.bytes() == 8);
    assert(cache.get("c", t0 + std::chrono::milliseconds(149)) == "new");
    assert(!cache.get("c", t0 + std::chrono::milliseconds(150)));

    BoundedCache<int, int> large(2, SIZE_MAX);
    large.put(1, 1, SIZE_MAX);
    large.put(2, 2, 1);
    assert(large.bytes() == 1 && !large.get(1));

    struct Ctx {
        int steps = 0;
    };
    Pipeline<Ctx> pipe;
    pipe.add_stage([](Ctx &c, wp_error_t *) {
        c.steps += 1;
        return WP_OK;
    });
    pipe.add_stage([](Ctx &c, wp_error_t *err) {
        c.steps += 10;
        return wp::core::set_error(err, WP_ERR_PROMPT_TOO_LONG, "Too long", "chatgpt");
    });
    pipe.add_stage([](Ctx &c, wp_error_t *) {
        c.steps += 100;
        return WP_OK;
    });

    Ctx ctx;
    wp_error_t err;
    wp_error_init(&err);
    assert(pipe.run(ctx, nullptr, &err) == WP_ERR_PROMPT_TOO_LONG);
    assert(ctx.steps == 11);
    assert(std::strcmp(err.code, "prompt_too_long") == 0);
    wp_error_reset(&err);
}

void test_frame_decoder_edge_cases() {
    wp_error_t err;
    wp_error_init(&err);

    // An effectively unlimited size must not wrap when adding framing overhead.
    wp::core::frames::SseDecoder large_sse(SIZE_MAX, 8, true);
    wp::core::frames::JspbDecoder large_jspb("", SIZE_MAX, false);
    const uint8_t line[] = "data: ok";
    const uint8_t part[] = "30\n12345678901234567890";
    assert(large_sse.feed(line, sizeof(line) - 1, true, {}, &err) == WP_OK);
    assert(large_jspb.feed(part, sizeof(part) - 1, false, {}, &err) == WP_OK);

    // SSE invalid UTF-8 strict failure & payload bound
    wp::core::frames::SseDecoder strict_sse(10, 8, true);
    const std::string bad_utf8 = "data: \xFF\xFE\n\n";
    assert(
        strict_sse.feed(
            reinterpret_cast<const uint8_t *>(bad_utf8.data()),
            bad_utf8.size(),
            true,
            [](const wp::core::frames::SseEvent &) { return 0; },
            &err
        ) == WP_ERR_FRAME_DECODE
    );
    assert(std::strcmp(err.code, "frame_decode_error") == 0);

    // JSPB split 4-byte astral emoji across byte boundaries + exact UTF-16 count
    wp::core::frames::JspbDecoder jspb(")]}'", 1024, false);
    std::vector<std::string> frames;
    const std::string raw = ")]}'\n4\n[\"\xF0\x9F\x9A\x80";  // [" + 2-unit emoji? Wait: '['(1)+'\"'(1)+rocket(2) = 4 units!
    for (size_t i = 0; i < raw.size(); ++i) {
        auto b = static_cast<uint8_t>(raw[i]);
        assert(
            jspb.feed(
                &b,
                1,
                i + 1 == raw.size(),
                [&](std::string_view payload) {
                    frames.emplace_back(payload);
                    return 0;
                },
                &err
            ) == WP_OK
        );
    }
    assert(frames.size() == 1);
    assert(frames[0] == "[\"\xF0\x9F\x9A\x80");

    // Incomplete trailing JSPB frame on final=true must fail
    wp::core::frames::JspbDecoder incomplete("", 1024, false);
    const std::string trunc = "10\n[\"abc\"";
    assert(
        incomplete.feed(
            reinterpret_cast<const uint8_t *>(trunc.data()),
            trunc.size(),
            true,
            [](std::string_view) { return 0; },
            &err
        ) == WP_ERR_FRAME_DECODE
    );

    wp_error_reset(&err);
}

void test_timing_and_cookie_fingerprints() {
    wp::core::SendTiming timing("gemini");
    timing.record_ns("transport_dns_ms", 2'500'000);
    timing.increment("transport_connection_reused");
    auto snap = timing.snapshot();
    assert(snap.dns_ms >= 2.49 && snap.dns_ms <= 2.51);
    assert(snap.connections_reused == 1);
    assert(snap.total_ms >= 0.0);

    const struct {
        wp_provider_type_t provider;
        std::map<std::string, std::string> cookies;
        const char *expected;
    } kVectors[] = {
        {
            WP_PROVIDER_CHATGPT,
            {{"__Secure-next-auth.session-token.0", "part0"},
             {"__Secure-next-auth.session-token.1", "part1"},
             {"cf_clearance", "noise-token"}},
            "ed4e9138542512f3860c8b8a4e8fee46cb4c62335ed4cee4239f846945cd4218",
        },
        {
            WP_PROVIDER_CLAUDE,
            {{"sessionKey", "sk-ant-sid01-abc"}, {"__cf_bm", "cf-noise"}},
            "2b2dcd5700af6976ed0f89a8ca62c1885aaf3b62d6604f33ea7605a2055a4e25",
        },
        {
            WP_PROVIDER_GEMINI,
            {{"__Secure-1PSID", "psid-val"}, {"SID", "sid-val"}},
            "13bd7debaa641c4a1654b4c5352357ad53dca20f8abe7b226f1a7f1512359166",
        },
        {
            WP_PROVIDER_GROK,
            {{"sso", "sso-token"}, {"sso-rw", "rw-token"}},
            "f71150d0d50966a76f944d06581c88e37e1e41dbae9fab856f0d42e79d435ee2",
        },
    };

    for (const auto &v : kVectors) {
        auto fp = wp::core::compute_session_fingerprint(v.provider, v.cookies);
        assert(fp.has_value());
        assert(*fp == v.expected);
    }
}

}  // namespace

int main() {
    test_cpp_raii_wrapper();
    test_state_machines();
    test_single_flight_and_partial_waiter_cancellation();
    test_latest_coordinator_limiter_cache_and_pipeline();
    test_frame_decoder_edge_cases();
    test_timing_and_cookie_fingerprints();
    std::cout << "All C++20 core tests passed." << std::endl;
    return 0;
}
