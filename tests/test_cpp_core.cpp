#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "concurrency/bounded_cache.hpp"
#include "concurrency/cancel_token.hpp"
#include "concurrency/keyed_limiter.hpp"
#include "concurrency/latest_coordinator.hpp"
#include "concurrency/pipeline.hpp"
#include "concurrency/single_flight.hpp"
#include "cookie_policy.hpp"
#include "frames/jspb_decoder.hpp"
#include "frames/sse_decoder.hpp"
#include "json/json.hpp"
#include "state_machine.hpp"
#include "timing.hpp"
#include "webaiprovider/webaiprovider.hpp"

namespace {

std::string read_fixture_file(const std::string &rel) {
    std::string full = std::string(WP_FIXTURES_DIR) + "/" + rel;
    std::ifstream in(full, std::ios::binary);
    assert(in.is_open());
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

std::string sv_to_str(wp_str_view_t sv) {
    if (!sv.data || sv.len == 0) {
        return {};
    }
    return std::string(sv.data, sv.len);
}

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

    auto cli_res = wp::ChatGPTWebAIProvider::create(rt, acc, &cli_opts);
    assert(cli_res.has_value());
    auto cli = std::move(cli_res).value();
    assert(cli.lifecycle_state() == WP_LIFECYCLE_CREATED);
    assert(cli.has_capability(WP_CAP_DEEP_RESEARCH));
    assert(cli.open().has_value());
    assert(mock_calls == 1);
    assert(cli.lifecycle_state() == WP_LIFECYCLE_OPEN);
    assert(cli.audio().limits_json().value().find("chatgpt") != std::string::npos);
    assert(cli.close().has_value());
    assert(cli.lifecycle_state() == WP_LIFECYCLE_CLOSED);

    // Generic WebAIProvider + concrete provider mismatch guard
    auto gen_res = wp::WebAIProvider<>::create(rt, acc, &cli_opts);
    assert(gen_res.has_value());
    auto mismatch = wp::ClaudeWebAIProvider::create(rt, acc, &cli_opts);
    assert(!mismatch.has_value() && mismatch.error().status == WP_ERR_INVALID_ARG);
}

template <typename P>
concept CanBranch = requires(wp::Chat<P> c) { c.branch("m1"); };
template <typename P>
concept CanMoveTo = requires(wp::Chat<P> c) { c.move_to("p1"); };
template <typename P>
concept HasMemoryShareCreate = requires(wp::ProjectsCollection<P> ps) {
    ps.create("n", "i", false);
};
template <typename P>
concept HasNotebooks = requires(wp::WebAIProvider<P> p) { p.notebooks(); };
template <typename P>
concept HasResearch = requires(wp::WebAIProvider<P> p) { p.research(); };

static_assert(CanBranch<wp::ChatGPT>);
static_assert(!CanBranch<wp::Claude>);
static_assert(CanBranch<wp::Gemini>);
static_assert(!CanBranch<wp::Grok>);
static_assert(CanBranch<wp::GenericProvider>);

static_assert(CanMoveTo<wp::ChatGPT>);
static_assert(CanMoveTo<wp::Claude>);
static_assert(!CanMoveTo<wp::Gemini>);
static_assert(CanMoveTo<wp::Grok>);

static_assert(HasMemoryShareCreate<wp::ChatGPT>);
static_assert(!HasMemoryShareCreate<wp::Claude>);
static_assert(!HasMemoryShareCreate<wp::Gemini>);
static_assert(!HasMemoryShareCreate<wp::Grok>);

static_assert(!HasNotebooks<wp::ChatGPT>);
static_assert(HasNotebooks<wp::Gemini>);
static_assert(HasResearch<wp::ChatGPT>);
static_assert(!HasResearch<wp::Claude>);
static_assert(HasResearch<wp::Gemini>);
static_assert(!HasResearch<wp::Grok>);

void test_event_bus() {
    wp::EventBus bus(wp::ErrorPolicy::Isolate);
    int all_hits = 0;
    int chat_hits = 0;
    int once_hits = 0;
    int err_hits = 0;
    bus.set_error_handler([&](const wp::EventEnvelope &, std::exception_ptr) { ++err_hits; });

    wp::ScopedSubscription scoped(bus.subscribe("*", [&](const wp::EventEnvelope &) { ++all_hits; }));
    auto sub_chat = bus.subscribe("chat.*", [&](const wp::EventEnvelope &) { ++chat_hits; });
    auto sub_throw = bus.subscribe("chat.renamed", [&](const wp::EventEnvelope &) {
        throw std::runtime_error("isolated boom");
    });
    auto sub_once = bus.once("chat.renamed", [&](const wp::EventEnvelope &) { ++once_hits; });
    assert(bus.subscriber_count() == 4);

    // Reentrant subscribe/unsubscribe during publish must not deadlock.
    auto sub_reentrant = bus.subscribe("reentrant.test", [&](const wp::EventEnvelope &) {
        auto tmp = bus.subscribe("other", [](const wp::EventEnvelope &) {});
        tmp.unsubscribe();
    });

    auto env = bus.make_envelope("chat.renamed", "chatgpt", "acc-1", "chat-1", "op-1");
    assert(env.sequence >= 1 && env.timestamp_ms > 0);
    assert(bus.publish(env) == 4);
    assert(all_hits == 1 && chat_hits == 1 && once_hits == 1 && err_hits == 1);
    assert(!sub_once.active());

    assert(bus.publish(bus.make_envelope("chat.deleted", "chatgpt")) == 2);
    assert(all_hits == 2 && chat_hits == 2 && once_hits == 1);

    assert(bus.publish(bus.make_envelope("reentrant.test", "chatgpt")) == 2);
    sub_reentrant.unsubscribe();
    sub_throw.unsubscribe();
    sub_chat.unsubscribe();
    scoped.reset();
    assert(bus.subscriber_count() == 0);

    // Concurrent publish/subscribe stress under ASan
    std::atomic<int> mt_hits{0};
    auto s1 = bus.subscribe("mt.*", [&](const wp::EventEnvelope &) { mt_hits.fetch_add(1); });
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([&]() {
            for (int i = 0; i < 20; ++i) {
                auto tmp = bus.subscribe("mt.ping", [](const wp::EventEnvelope &) {});
                bus.publish(bus.make_envelope("mt.ping", "grok"));
                tmp.unsubscribe();
            }
        });
    }
    for (auto &th : threads) th.join();
    assert(mt_hits.load() == 80);
    s1.unsubscribe();

    bus.clear();
    bus.close();
    assert(bus.is_closed());
    assert(bus.publish(bus.make_envelope("chat.renamed", "chatgpt")) == 0);

    wp::EventBus raise_bus(wp::ErrorPolicy::Raise);
    (void)raise_bus.subscribe("boom", [](const wp::EventEnvelope &) {
        throw std::runtime_error("propagated");
    });
    bool threw = false;
    try {
        raise_bus.publish(raise_bus.make_envelope("boom", "grok"));
    } catch (const std::runtime_error &) {
        threw = true;
    }
    assert(threw);
}

void test_static_models_and_sdk_helpers() {
    static_assert(wp::ChatGPTModels::GPT_6_2_THINKING.id == "gpt-6-2-thinking");
    static_assert(wp::GPT62ThinkingEfforts::HIGH.id == "extended");
    static_assert(wp::ClaudeModels::SONNET_5.default_effort_id == "medium:auto");
    static_assert(wp::GeminiModels::HELIUM.efforts.size() == 3);
    static_assert(wp::GrokModels::GROK_3.id == "fast");

    assert(wp::ChatGPTModels::all().size() == 21);
    assert(wp::ClaudeModels::all().size() == 16);
    assert(wp::ClaudeModels::find("claude-sonnet-5-6").has_value());
    assert(wp::ClaudeModels::find("claude-opus-4-5-20251101").has_value());
    assert(wp::ClaudeModels::find("claude-opus-4-1-20250805-claude-ai").has_value());
    assert(wp::GeminiModels::all().size() == 3);
    assert(wp::GrokModels::all().size() == 4);

    assert(wp::ChatGPTModels::find("gpt-6-2-thinking", WP_MATCH_EXACT, true).value().has_value());
    assert(!wp::ChatGPTModels::find("gpt-6", WP_MATCH_CONTAINS, true).has_value());
    assert(wp::ClaudeModels::search("opus").size() == 8);

    auto rt = wp::Runtime::create().value();
    auto mem_store = wp::CredentialStore::memory(rt).value();
    assert(mem_store.save("acc-1", R"({"ok":true})").has_value());
    assert(mem_store.load("acc-1").value().find("ok") != std::string::npos);
    assert(mem_store.list_keys().value().size() == 1);
    assert(mem_store.remove("acc-1").has_value());
    assert(mem_store.list_keys().value().empty());

    const std::filesystem::path store_path =
        std::filesystem::temp_directory_path() /
        ("wp_cpp_store_" +
         std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".json");
    std::error_code ec;
    std::filesystem::remove(store_path, ec);
    {
        auto fstore = wp::CredentialStore::file(rt, store_path.string()).value();
        assert(fstore.save("acc-file", R"({"provider":"grok"})").has_value());
        assert(fstore.load("acc-file").value().find("grok") != std::string::npos);
    }
    std::filesystem::remove(store_path, ec);

    auto links = wp::Details::scan_markdown_links("See [Docs](https://example.com) and `skip`").value();
    assert(links.size() == 1 && links[0].url == "https://example.com");

    // 44-byte WAV header + 4 bytes (2 PCM16 mono samples @ 16kHz)
    std::vector<std::uint8_t> wav(48, 0);
    std::memcpy(wav.data(), "RIFF", 4);
    wav[4] = 40;
    std::memcpy(wav.data() + 8, "WAVEfmt ", 8);
    wav[16] = 16;  // PCM chunk size
    wav[20] = 1;   // PCM format
    wav[22] = 1;   // 1 channel
    wav[24] = 0x80; wav[25] = 0x3E;  // 16000 Hz
    wav[28] = 0x00; wav[29] = 0x7D;  // byte rate 32000
    wav[32] = 2;   // block align
    wav[34] = 16;  // bits per sample
    std::memcpy(wav.data() + 36, "data", 4);
    wav[40] = 4;   // 4 bytes PCM data
    auto insp = wp::Audio::inspect(wav, "sample.wav").value();
    assert(insp.format == "wav");
    assert(insp.sample_rate_hz == 16000);
    assert(insp.channels == 1);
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

    // Non-strict SSE UTF-8 replaces invalid sequences with U+FFFD (\xEF\xBF\xBD)
    {
        wp::core::frames::SseDecoder lenient_sse(1024, 64, false);
        std::vector<wp::core::frames::SseEvent> events;
        const std::string bad_seq = "data: a\xFF\xFE" "b\n\n";
        assert(
            lenient_sse.feed(
                reinterpret_cast<const uint8_t *>(bad_seq.data()),
                bad_seq.size(),
                true,
                [&](const wp::core::frames::SseEvent &ev) {
                    events.push_back(ev);
                    return 0;
                },
                &err
            ) == WP_OK
        );
        assert(events.size() == 1);
        assert(events[0].data == "a\xEF\xBF\xBD\xEF\xBF\xBD" "b");
    }

    // SSE payload exceeding max_event_bytes returns WP_ERR_FRAME_DECODE
    {
        wp::core::frames::SseDecoder tiny_sse(8, 8, false);
        const std::string big = "data: 1234567890\n\n";
        assert(
            tiny_sse.feed(
                reinterpret_cast<const uint8_t *>(big.data()),
                big.size(),
                true,
                [](const wp::core::frames::SseEvent &) { return 0; },
                &err
            ) == WP_ERR_FRAME_DECODE
        );
    }

    // JSPB length_includes_separator=true with astral emoji + oversized rejection + surrogate split
    {
        wp::core::frames::JspbDecoder sep_jspb(")]}'", 1024, true);
        std::vector<std::string> sep_frames;
        // "\n[[\"test\",\"Merhaba dünya! 🚀\"]]" is 29 UTF-16 code units (rocket = 2 units)
        const std::string payload = "[[\"test\",\"Merhaba d\xC3\xBCnya! \xF0\x9F\x9A\x80\"]]";
        const std::string wire = ")]}'\n\n31\n" + payload + "\n";
        assert(
            sep_jspb.feed(
                reinterpret_cast<const uint8_t *>(wire.data()),
                wire.size(),
                true,
                [&](std::string_view f) {
                    sep_frames.emplace_back(f);
                    return 0;
                },
                &err
            ) == WP_OK
        );
        assert(sep_frames.size() == 1);
        assert(sep_frames[0] == "\n" + payload);

        wp::core::frames::JspbDecoder surr_jspb("", 1024, false);
        const std::string split_surr = "2\n\"\xF0\x9F\x9A\x80\"";  // ends inside surrogate pair!
        assert(
            surr_jspb.feed(
                reinterpret_cast<const uint8_t *>(split_surr.data()),
                split_surr.size(),
                true,
                [](std::string_view) { return 0; },
                &err
            ) == WP_ERR_FRAME_DECODE
        );

        wp::core::frames::JspbDecoder small_jspb("", 8, false);
        const std::string big_len = "32\n[]";
        assert(
            small_jspb.feed(
                reinterpret_cast<const uint8_t *>(big_len.data()),
                big_len.size(),
                true,
                [](std::string_view) { return 0; },
                &err
            ) == WP_ERR_FRAME_DECODE
        );
    }

    wp_error_reset(&err);
}

void test_contract_fixtures() {
    using wp::core::json::JsonDoc;
    wp_error_t err;
    wp_error_init(&err);

    // 1. SSE contract fixtures (specified chunks AND byte-by-byte)
    {
        auto doc = JsonDoc::parse(read_fixture_file("frames/sse_contract.json"), &err);
        assert(doc.has_value());
        yyjson_val *cases = yyjson_obj_get(doc->root(), "cases");
        assert(cases && yyjson_is_arr(cases));
        size_t idx = 0, max = 0;
        yyjson_val *item = nullptr;
        yyjson_arr_foreach(cases, idx, max, item) {
            yyjson_val *chunks_arr = yyjson_obj_get(item, "chunks");
            yyjson_val *expected_arr = yyjson_obj_get(item, "expected");
            assert(chunks_arr && expected_arr);

            std::vector<std::string> chunks;
            std::string combined;
            size_t c_idx = 0, c_max = 0;
            yyjson_val *c_val = nullptr;
            yyjson_arr_foreach(chunks_arr, c_idx, c_max, c_val) {
                auto sv = JsonDoc::as_str(c_val);
                assert(sv.has_value());
                chunks.emplace_back(*sv);
                combined.append(*sv);
            }

            auto verify_events = [&](const std::vector<wp::core::frames::SseEvent> &actual) {
                assert(actual.size() == yyjson_arr_size(expected_arr));
                for (size_t i = 0; i < actual.size(); ++i) {
                    yyjson_val *exp = yyjson_arr_get(expected_arr, i);
                    assert(actual[i].event == *JsonDoc::as_str(yyjson_obj_get(exp, "event")));
                    assert(actual[i].data == *JsonDoc::as_str(yyjson_obj_get(exp, "data")));
                    yyjson_val *exp_id = yyjson_obj_get(exp, "id");
                    if (yyjson_is_null(exp_id)) {
                        assert(!actual[i].id.has_value());
                    } else {
                        assert(actual[i].id == *JsonDoc::as_str(exp_id));
                    }
                    yyjson_val *exp_retry = yyjson_obj_get(exp, "retry");
                    if (yyjson_is_null(exp_retry)) {
                        assert(!actual[i].retry_ms.has_value());
                    } else {
                        assert(actual[i].retry_ms == JsonDoc::as_i64(exp_retry));
                    }
                }
            };

            wp::core::frames::SseDecoder dec_chunks;
            std::vector<wp::core::frames::SseEvent> ev_chunks;
            for (size_t i = 0; i < chunks.size(); ++i) {
                assert(
                    dec_chunks.feed(
                        reinterpret_cast<const uint8_t *>(chunks[i].data()),
                        chunks[i].size(),
                        i + 1 == chunks.size(),
                        [&](const wp::core::frames::SseEvent &ev) {
                            ev_chunks.push_back(ev);
                            return 0;
                        },
                        &err
                    ) == WP_OK
                );
            }
            verify_events(ev_chunks);

            wp::core::frames::SseDecoder dec_bytes;
            std::vector<wp::core::frames::SseEvent> ev_bytes;
            for (size_t i = 0; i < combined.size(); ++i) {
                auto b = static_cast<uint8_t>(combined[i]);
                assert(
                    dec_bytes.feed(
                        &b,
                        1,
                        i + 1 == combined.size(),
                        [&](const wp::core::frames::SseEvent &ev) {
                            ev_bytes.push_back(ev);
                            return 0;
                        },
                        &err
                    ) == WP_OK
                );
            }
            verify_events(ev_bytes);
        }
    }

    // 2. JSPB contract fixtures (specified chunks AND byte-by-byte)
    {
        auto doc = JsonDoc::parse(read_fixture_file("frames/jspb_contract.json"), &err);
        assert(doc.has_value());
        yyjson_val *cases = yyjson_obj_get(doc->root(), "cases");
        assert(cases && yyjson_is_arr(cases));
        size_t idx = 0, max = 0;
        yyjson_val *item = nullptr;
        yyjson_arr_foreach(cases, idx, max, item) {
            std::string prefix(*JsonDoc::as_str(yyjson_obj_get(item, "prefix")));
            yyjson_val *chunks_arr = yyjson_obj_get(item, "chunks");
            yyjson_val *expected_arr = yyjson_obj_get(item, "expected");
            assert(chunks_arr && expected_arr);

            std::vector<std::string> chunks;
            std::string combined;
            size_t c_idx = 0, c_max = 0;
            yyjson_val *c_val = nullptr;
            yyjson_arr_foreach(chunks_arr, c_idx, c_max, c_val) {
                auto sv = JsonDoc::as_str(c_val);
                assert(sv.has_value());
                chunks.emplace_back(*sv);
                combined.append(*sv);
            }

            auto verify_frames = [&](const std::vector<std::string> &actual) {
                assert(actual.size() == yyjson_arr_size(expected_arr));
                for (size_t i = 0; i < actual.size(); ++i) {
                    assert(actual[i] == *JsonDoc::as_str(yyjson_arr_get(expected_arr, i)));
                }
            };

            wp::core::frames::JspbDecoder dec_chunks(prefix);
            std::vector<std::string> fr_chunks;
            for (size_t i = 0; i < chunks.size(); ++i) {
                assert(
                    dec_chunks.feed(
                        reinterpret_cast<const uint8_t *>(chunks[i].data()),
                        chunks[i].size(),
                        i + 1 == chunks.size(),
                        [&](std::string_view f) {
                            fr_chunks.emplace_back(f);
                            return 0;
                        },
                        &err
                    ) == WP_OK
                );
            }
            verify_frames(fr_chunks);

            wp::core::frames::JspbDecoder dec_bytes(prefix);
            std::vector<std::string> fr_bytes;
            for (size_t i = 0; i < combined.size(); ++i) {
                auto b = static_cast<uint8_t>(combined[i]);
                assert(
                    dec_bytes.feed(
                        &b,
                        1,
                        i + 1 == combined.size(),
                        [&](std::string_view f) {
                            fr_bytes.emplace_back(f);
                            return 0;
                        },
                        &err
                    ) == WP_OK
                );
            }
            verify_frames(fr_bytes);
        }
    }

    // 3. Cookie policy & SHA-256 fingerprint contract fixtures
    {
        auto doc = JsonDoc::parse(read_fixture_file("auth/cookie_policy_contract.json"), &err);
        assert(doc.has_value());
        yyjson_val *policies = yyjson_obj_get(doc->root(), "policies");
        assert(policies && yyjson_is_arr(policies));

        auto read_cookie_map = [](yyjson_val *obj) {
            std::map<std::string, std::string> out;
            size_t k_idx = 0, k_max = 0;
            yyjson_val *k = nullptr, *v = nullptr;
            yyjson_obj_foreach(obj, k_idx, k_max, k, v) {
                out.emplace(*JsonDoc::as_str(k), *JsonDoc::as_str(v));
            }
            return out;
        };

        size_t idx = 0, max = 0;
        yyjson_val *entry = nullptr;
        yyjson_arr_foreach(policies, idx, max, entry) {
            std::string pname(*JsonDoc::as_str(yyjson_obj_get(entry, "provider")));
            wp_provider_type_t provider = wp_provider_type_parse(wp_str_view_t{pname.data(), pname.size()});
            assert(provider != WP_PROVIDER_UNKNOWN);

            wp_cookie_policy_info_t info{};
            info.struct_size = sizeof(info);
            assert(wp_cookie_policy_get(provider, &info, &err) == WP_OK);
            assert(sv_to_str(info.origin) == *JsonDoc::as_str(yyjson_obj_get(entry, "origin")));
            assert(sv_to_str(info.host) == *JsonDoc::as_str(yyjson_obj_get(entry, "host")));
            assert(sv_to_str(info.required_cookie) == *JsonDoc::as_str(yyjson_obj_get(entry, "required_cookie")));
            assert(static_cast<bool>(info.allow_chunks) == *JsonDoc::as_bool(yyjson_obj_get(entry, "allow_chunks")));
            yyjson_val *bdom = yyjson_obj_get(entry, "browser_domain");
            if (yyjson_is_null(bdom)) {
                assert(info.browser_domain.len == 0);
            } else {
                assert(sv_to_str(info.browser_domain) == *JsonDoc::as_str(bdom));
            }

            auto valid_map = read_cookie_map(yyjson_obj_get(entry, "valid_cookies"));
            auto invalid_map = read_cookie_map(yyjson_obj_get(entry, "invalid_cookies"));

            std::vector<wp_kv_t> valid_kv;
            for (const auto &[k, v] : valid_map) {
                valid_kv.push_back(wp_kv_t{
                    wp_str_view_t{k.data(), k.size()},
                    wp_str_view_t{v.data(), v.size()},
                });
            }
            assert(wp_cookie_policy_validate(provider, wp_kv_list_t{valid_kv.data(), valid_kv.size()}, &err) == WP_OK);

            std::vector<wp_kv_t> invalid_kv;
            for (const auto &[k, v] : invalid_map) {
                invalid_kv.push_back(wp_kv_t{
                    wp_str_view_t{k.data(), k.size()},
                    wp_str_view_t{v.data(), v.size()},
                });
            }
            assert(wp_cookie_policy_validate(provider, wp_kv_list_t{invalid_kv.data(), invalid_kv.size()}, &err) != WP_OK);

            auto fp = wp::core::compute_session_fingerprint(provider, valid_map);
            assert(fp.has_value());
            assert(*fp == *JsonDoc::as_str(yyjson_obj_get(entry, "expected_fingerprint_sha256")));
        }
    }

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
    test_contract_fixtures();
    test_timing_and_cookie_fingerprints();
    test_event_bus();
    test_static_models_and_sdk_helpers();
    std::cout << "All C++20 core tests passed." << std::endl;
    return 0;
}
