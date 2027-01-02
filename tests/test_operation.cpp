#include <atomic>
#include <cassert>
#include <chrono>
#include <cstring>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#include "json/json.hpp"
#include "operation.hpp"
#include "webaiprovider/webaiprovider.h"

namespace {

using wp::core::json::JsonDoc;

wp_str_view_t sv(const char *s) { return wp_str_view_t{s, std::strlen(s)}; }

void test_lazy_prepare_start_and_set_send_options() {
    wp_error_t err{};
    wp_error_init(&err);

    wp_chat_send_options_t sopts{};
    wp_chat_send_options_init(&sopts);
    sopts.prompt = sv("Initial prompt");

    wp_operation_options_t oopts{};
    wp_operation_options_init(&oopts);

    wp_operation_t *op = nullptr;
    assert(wp_operation_create(nullptr, &sopts, &oopts, &op, &err) == WP_OK);
    assert(wp_operation_state(op) == WP_OP_PENDING);
    assert(wp_operation_is_done(op) == 0);

    // Prepare claim CAS: first succeeds, second fails.
    assert(wp_operation_begin_prepare(op, &err) == WP_OK);
    assert(wp_operation_state(op) == WP_OP_PREPARING);
    assert(wp_operation_begin_prepare(op, &err) == WP_ERR_INVALID_STATE);
    wp_error_reset(&err);

    // Hooks can rewrite send options in PREPARING state.
    sopts.prompt = sv("Hooked prompt");
    assert(wp_operation_set_send_options(op, &sopts, &err) == WP_OK);

    // Start transitions to SENDING and is idempotent thereafter.
    assert(wp_operation_start(op, nullptr, &err) == WP_OK);
    assert(wp_operation_state(op) == WP_OP_SENDING);
    assert(wp_operation_start(op, nullptr, &err) == WP_OK);

    // Options frozen after start.
    assert(wp_operation_set_send_options(op, &sopts, &err) == WP_ERR_INVALID_STATE);
    wp_error_reset(&err);

    wp_operation_destroy(op);

    // fail_prepare propagates FAILED terminal without running producer.
    assert(wp_operation_create(nullptr, &sopts, &oopts, &op, &err) == WP_OK);
    assert(wp_operation_begin_prepare(op, &err) == WP_OK);
    assert(wp_operation_fail_prepare(op, WP_ERR_CONFIGURATION, sv("bad hook"), &err) == WP_OK);
    assert(wp_operation_state(op) == WP_OP_FAILED);
    assert(wp_operation_is_done(op) == 1);
    assert(wp_operation_error(op, &err) == WP_ERR_CONFIGURATION);
    assert(std::string(err.message, err.message_len) == "bad hook");
    wp_error_reset(&err);
    wp_operation_destroy(op);
}

void test_observers_replay_and_backpressure() {
    wp_error_t err{};
    wp_error_init(&err);

    wp_chat_send_options_t sopts{};
    wp_chat_send_options_init(&sopts);
    sopts.prompt = sv("Hello");

    wp_operation_options_t oopts{};
    wp_operation_options_init(&oopts);
    oopts.high_watermark = 4;
    oopts.low_watermark = 1;
    oopts.replay_enabled = 1;

    wp_operation_t *op = nullptr;
    assert(wp_operation_create(nullptr, &sopts, &oopts, &op, &err) == WP_OK);

    auto bp = std::make_shared<wp::core::transport::BackpressureController>();
    op->engine->attach_backpressure(bp);

    assert(wp_operation_start(op, nullptr, &err) == WP_OK);

    uint64_t obs1 = 0, obs2 = 0;
    assert(wp_operation_register_observer(op, &obs1, &err) == WP_OK);
    assert(wp_operation_register_observer(op, &obs2, &err) == WP_OK);

    for (int i = 1; i <= 5; ++i) {
        wp_stream_event_t ev{};
        ev.struct_size = sizeof(ev);
        ev.kind = WP_EVENT_OUTPUT_DELTA;
        std::string txt = "tok-" + std::to_string(i);
        ev.text = wp_str_view_t{txt.data(), txt.size()};
        uint8_t pause = 0;
        assert(wp_operation_push_event(op, &ev, &pause, &err) == WP_OK);
        if (i < 4) {
            assert(pause == 0);
        } else {
            assert(pause == 1);
        }
    }
    assert(bp->should_pause() == true);

    // obs1 reads & acks all 5; obs2 is slow, so backpressure stays paused!
    {
        wp_owned_str_t batch{};
        uint64_t next = 0;
        uint8_t eof = 0;
        assert(wp_operation_poll_events(op, 0, 10, &batch, &next, &eof, &err) == WP_OK);
        assert(next == 5 && eof == 0);
        auto doc = JsonDoc::parse(std::string_view(batch.data, batch.len), nullptr);
        assert(doc && yyjson_arr_size(doc->root()) == 5);
        wp_owned_str_free(&batch);
        assert(wp_operation_ack_events(op, obs1, next) == WP_OK);
        assert(bp->should_pause() == true);
    }

    // Unregistering slow obs2 releases backpressure WITHOUT cancelling the shared operation!
    wp_operation_unregister_observer(op, obs2);
    assert(bp->should_pause() == false);
    assert(wp_operation_is_done(op) == 0);

    // A late observer obs3 still gets full replay history from seq 0.
    uint64_t obs3 = 0;
    assert(wp_operation_register_observer(op, &obs3, &err) == WP_OK);
    wp_operation_finish(op, WP_OK, nullptr, nullptr);

    {
        wp_owned_str_t batch{};
        uint64_t next = 0;
        uint8_t eof = 0;
        assert(wp_operation_poll_events(op, 0, 2, &batch, &next, &eof, &err) == WP_OK);
        assert(next == 2 && eof == 0);
        wp_owned_str_free(&batch);

        assert(wp_operation_poll_events(op, next, 10, &batch, &next, &eof, &err) == WP_OK);
        assert(next == 5 && eof == 1);
        assert(wp_operation_wait_events(op, 4, 1, 0, nullptr, &batch, &next, &eof, &err) == WP_OK);
        assert(next == 5 && eof == 1 && std::strstr(batch.data, "tok-5"));
        assert(wp_operation_poll_events(op, UINT64_MAX, 0, &batch, &next, &eof, &err) == WP_OK);
        assert(next == UINT64_MAX && eof == 1 && std::strcmp(batch.data, "[]") == 0);
        wp_owned_str_free(&batch);
    }

    wp_operation_unregister_observer(op, obs1);
    wp_operation_unregister_observer(op, obs3);
    wp_operation_destroy(op);
    wp_error_reset(&err);
}

void test_wait_stage_isolation_and_reentrant_notify() {
    wp_error_t err{};
    wp_error_init(&err);

    wp_chat_send_options_t sopts{};
    wp_chat_send_options_init(&sopts);
    sopts.prompt = sv("Stage test");

    wp_operation_t *op = nullptr;
    assert(wp_operation_create(nullptr, &sopts, nullptr, &op, &err) == WP_OK);

    // Waiter timeout must NOT cancel operation.
    wp_operation_state_t observed = WP_OP_PENDING;
    assert(wp_operation_wait_stage(op, WP_OP_STREAMING, 15, nullptr, &observed, &err) == WP_ERR_TIMEOUT);
    assert(observed == WP_OP_PENDING);
    assert(wp_operation_is_done(op) == 0);
    wp_error_reset(&err);

    // Waiter cancellation must NOT cancel operation.
    wp_cancel_token_t *wcancel = nullptr;
    assert(wp_cancel_token_create(nullptr, &wcancel, &err) == WP_OK);
    std::thread wc([&]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
        wp_cancel_token_cancel(wcancel);
    });
    assert(wp_operation_wait_stage(op, WP_OP_COMPLETED, 2000, wcancel, &observed, &err) == WP_ERR_CANCELLED);
    wc.join();
    wp_cancel_token_destroy(wcancel);
    wp_error_reset(&err);
    assert(wp_operation_state(op) == WP_OP_PENDING);

    // Reentrant subscriber calling poll_events + unsubscribe inside callback.
    struct NotifyCtx {
        uint64_t sub_id = 0;
        uint64_t later_id = 0;
        std::atomic<int> calls{0};
    } nctx;

    assert(wp_operation_subscribe_notify(
               op,
               [](wp_operation_t *h, wp_operation_state_t st, uint64_t latest, void *ud) {
                   auto *c = static_cast<NotifyCtx *>(ud);
                   ++c->calls;
                   if (st == WP_OP_SENDING) wp_operation_unsubscribe_notify(h, c->later_id);
                   if (st == WP_OP_STREAMING) {
                       wp_owned_str_t evs{};
                       uint64_t nxt = 0;
                       uint8_t eof = 0;
                       wp_error_t lerr{};
                       wp_error_init(&lerr);
                       assert(wp_operation_poll_events(h, 0, 16, &evs, &nxt, &eof, &lerr) == WP_OK);
                       assert(nxt == latest);
                       wp_owned_str_free(&evs);
                       wp_error_reset(&lerr);
                       wp_operation_unsubscribe_notify(h, c->sub_id);
                   }
               },
               &nctx,
               &nctx.sub_id,
               &err
           ) == WP_OK);

    // The first callback removes this entry while it is still in the dispatch snapshot.
    assert(wp_operation_subscribe_notify(
               op,
               [](wp_operation_t *, wp_operation_state_t, uint64_t, void *) {
                   assert(false && "callback invoked after unsubscribe");
               },
               nullptr, &nctx.later_id, &err
           ) == WP_OK);
    assert(wp_operation_start(op, nullptr, &err) == WP_OK);
    wp_stream_event_t ev{};
    ev.struct_size = sizeof(ev);
    ev.kind = WP_EVENT_OUTPUT_DELTA;
    ev.text = sv("hi");
    assert(wp_operation_push_event(op, &ev, nullptr, &err) == WP_OK);
    wp_operation_finish(op, WP_OK, nullptr, nullptr);

    // Calls: SENDING (1) + STREAMING (2), unsubscribed inside STREAMING so COMPLETED isn't delivered.
    assert(nctx.calls.load() == 2);
    assert(wp_operation_state(op) == WP_OP_COMPLETED);
    wp_operation_destroy(op);
    wp_error_reset(&err);
}

void test_snapshot_response_and_midflight_destroy() {
    wp_error_t err{};
    wp_error_init(&err);

    wp_chat_send_options_t sopts{};
    wp_chat_send_options_init(&sopts);
    sopts.prompt = sv("Assemble snapshot");

    wp_operation_t *op = nullptr;
    assert(wp_operation_create(nullptr, &sopts, nullptr, &op, &err) == WP_OK);
    assert(wp_operation_start(op, nullptr, &err) == WP_OK);

    auto push = [&](wp_stream_event_kind_t k, const char *pid, const char *txt, const char *meta,
                    wp_research_status_t rstat = WP_RESEARCH_PLANNING) {
        wp_stream_event_t ev{};
        ev.struct_size = sizeof(ev);
        ev.kind = k;
        ev.part_id = pid ? sv(pid) : wp_str_view_t{nullptr, 0};
        ev.text = txt ? sv(txt) : wp_str_view_t{nullptr, 0};
        ev.metadata_json = meta ? sv(meta) : wp_str_view_t{nullptr, 0};
        ev.research_status = rstat;
        assert(wp_operation_push_event(op, &ev, nullptr, &err) == WP_OK);
    };

    push(WP_EVENT_THINKING_DELTA, "t1", "plan...", R"({"conversation_id":"c-10","message_id":"m-20"})");
    push(WP_EVENT_THINKING_END, "t1", nullptr, nullptr);
    push(WP_EVENT_OUTPUT_DELTA, "o1", "Hello ", nullptr);
    push(WP_EVENT_OUTPUT_DELTA, "o1", "World [Doc](https://docs.example.com/a)", nullptr);
    push(WP_EVENT_OUTPUT_REPLACE, "o1",
         "Final answer [Doc](https://docs.example.com/a) and [F](sandbox:/mnt/data/out.csv)", nullptr);
    push(WP_EVENT_SOURCE_DISCOVERED, nullptr, nullptr,
         R"({"citations":[{"url":"https://cited.example.com/p","title":"Cited","cited":true}]})");
    push(WP_EVENT_RESEARCH_PLAN_READY, nullptr, nullptr, R"({"plan_id":"plan-9"})",
         WP_RESEARCH_WAITING_FOR_APPROVAL);

    wp_timing_snapshot_t tm{};
    tm.struct_size = sizeof(tm);
    tm.total_ms = 42.5;
    wp_operation_finish(op, WP_OK, nullptr, &tm);

    wp_owned_str_t snap{};
    assert(wp_operation_snapshot_response(op, &snap, &err) == WP_OK);
    auto doc = JsonDoc::parse(std::string_view(snap.data, snap.len), nullptr);
    assert(doc);
    yyjson_val *r = doc->root();
    assert(JsonDoc::as_str(yyjson_obj_get(r, "thinking")) == "plan...");
    assert(JsonDoc::as_str(yyjson_obj_get(r, "conversation_id")) == "c-10");
    assert(JsonDoc::as_str(yyjson_obj_get(r, "message_id")) == "m-20");
    assert(JsonDoc::as_str(yyjson_obj_get(r, "research_plan_id")) == "plan-9");
    assert(JsonDoc::as_i64(yyjson_obj_get(r, "research_status")) == WP_RESEARCH_WAITING_FOR_APPROVAL);
    assert(yyjson_arr_size(yyjson_obj_get(r, "sources")) == 2);
    assert(yyjson_arr_size(yyjson_obj_get(r, "artifacts")) == 1);
    wp_owned_str_free(&snap);
    wp_operation_destroy(op);

    // Mid-flight cancel/destroy safety under ASan+LSan
    assert(wp_operation_create(nullptr, &sopts, nullptr, &op, &err) == WP_OK);
    assert(wp_operation_start(op, nullptr, &err) == WP_OK);
    auto held = op->engine;  // Simulate background producer retaining shared_ptr<OperationEngine>
    wp_operation_destroy(op);
    held->cancel();
    assert(held->state() == WP_OP_CANCELLED);

    wp_error_reset(&err);
}

void test_wait_events_wakes_immediately_and_honors_cancel() {
    wp_error_t err{};
    wp_error_init(&err);

    wp_chat_send_options_t sopts{};
    wp_chat_send_options_init(&sopts);
    sopts.prompt = sv("wait events");

    wp_operation_t *op = nullptr;
    assert(wp_operation_create(nullptr, &sopts, nullptr, &op, &err) == WP_OK);
    assert(wp_operation_start(op, nullptr, &err) == WP_OK);

    std::thread producer([&]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
        wp_stream_event_t ev{};
        ev.struct_size = sizeof(ev);
        ev.kind = WP_EVENT_OUTPUT_DELTA;
        ev.text = sv("wake");
        wp_error_t perr{};
        wp_error_init(&perr);
        assert(wp_operation_push_event(op, &ev, nullptr, &perr) == WP_OK);
        wp_error_reset(&perr);
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
        wp_operation_finish(op, WP_OK, nullptr, nullptr);
    });

    wp_owned_str_t batch{};
    uint64_t next = 0;
    uint8_t eof = 0;
    assert(wp_operation_wait_events(op, 0, 16, 2000, nullptr, &batch, &next, &eof, &err) == WP_OK);
    assert(next == 1);
    assert(std::string_view(batch.data, batch.len).find("wake") != std::string_view::npos);
    wp_owned_str_free(&batch);

    // Next wait returns EOF immediately once producer calls finish().
    assert(wp_operation_wait_events(op, next, 16, 2000, nullptr, &batch, &next, &eof, &err) == WP_OK);
    assert(eof == 1);
    wp_owned_str_free(&batch);
    producer.join();

    // Cancelled waiter on open operation returns WP_ERR_CANCELLED without cancelling op.
    wp_operation_destroy(op);
    assert(wp_operation_create(nullptr, &sopts, nullptr, &op, &err) == WP_OK);
    assert(wp_operation_start(op, nullptr, &err) == WP_OK);
    wp_cancel_token_t *wcancel = nullptr;
    assert(wp_cancel_token_create(nullptr, &wcancel, &err) == WP_OK);
    std::thread wc([&]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
        wp_cancel_token_cancel(wcancel);
    });
    assert(wp_operation_wait_events(op, 0, 16, 2000, wcancel, &batch, &next, &eof, &err) == WP_ERR_CANCELLED);
    assert(wp_operation_state(op) == WP_OP_SENDING);
    wc.join();
    wp_cancel_token_destroy(wcancel);
    wp_operation_destroy(op);
    wp_error_reset(&err);
}

}  // namespace

int main() {
    test_lazy_prepare_start_and_set_send_options();
    test_observers_replay_and_backpressure();
    test_wait_stage_isolation_and_reentrant_notify();
    test_snapshot_response_and_midflight_destroy();
    test_wait_events_wakes_immediately_and_honors_cancel();
    std::cout << "All OperationEngine tests passed.\n";
    return 0;
}
