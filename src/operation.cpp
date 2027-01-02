#include "operation.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <limits>
#include <utility>

#include "async/reactor.hpp"
#include "error.hpp"
#include "handles.hpp"
#include "json/json.hpp"
#include "webaiprovider/details.h"

namespace wp::core {

namespace {

std::string sv_to_str(wp_str_view_t v) {
    return (v.data != nullptr && v.len > 0) ? std::string(v.data, v.len) : std::string();
}

bool is_terminal_op_state(wp_operation_state_t st) noexcept {
    return st == WP_OP_COMPLETED || st == WP_OP_FAILED || st == WP_OP_CANCELLED;
}

// Events are appended in sequence order and pruned only from the front.
std::vector<StoredStreamEvent> event_batch(
    const std::deque<StoredStreamEvent> &events, uint64_t after, uint32_t limit
) {
    const auto first = std::upper_bound(
        events.begin(), events.end(), after,
        [](uint64_t seq, const StoredStreamEvent &event) { return seq < event.seq; }
    );
    const size_t available = static_cast<size_t>(events.end() - first);
    const size_t count = std::min<size_t>(available, limit == 0 ? 256u : limit);
    return {first, first + static_cast<std::ptrdiff_t>(count)};
}

void write_events_array_json(const std::vector<StoredStreamEvent> &rows, json::JsonBuilder &jb) {
    auto *arr = jb.make_root_arr();
    for (const auto &ev : rows) {
        auto *obj = jb.new_obj();
        jb.obj_add_val(obj, "seq", yyjson_mut_uint(jb.doc(), ev.seq));
        jb.obj_add_i64(obj, "kind", static_cast<int64_t>(ev.kind));
        jb.obj_add_i64(obj, "operation_state", static_cast<int64_t>(ev.operation_state));
        if (ev.part_id.empty()) {
            jb.obj_add_null(obj, "part_id");
        } else {
            jb.obj_add_str(obj, "part_id", ev.part_id);
        }
        if (ev.text.empty()) {
            jb.obj_add_null(obj, "text");
        } else {
            jb.obj_add_str(obj, "text", ev.text);
        }
        if (ev.metadata_json.empty()) {
            jb.obj_add_null(obj, "metadata_json");
        } else {
            jb.obj_add_str(obj, "metadata_json", ev.metadata_json);
        }
        jb.obj_add_i64(obj, "research_status", static_cast<int64_t>(ev.research_status));
        jb.arr_append(arr, obj);
    }
}

void copy_json_array_into_builder(
    json::JsonBuilder &jb,
    yyjson_mut_val *obj,
    const char *key,
    std::string_view json_str
) {
    if (json_str.empty()) {
        jb.obj_add_val(obj, key, yyjson_mut_arr(jb.doc()));
        return;
    }
    auto parsed = json::JsonDoc::parse(json_str, nullptr);
    if (parsed && parsed->root() != nullptr && yyjson_is_arr(parsed->root())) {
        yyjson_mut_val *copied = yyjson_val_mut_copy(jb.doc(), parsed->root());
        if (copied != nullptr) {
            jb.obj_add_val(obj, key, copied);
            return;
        }
    }
    jb.obj_add_val(obj, key, yyjson_mut_arr(jb.doc()));
}

void build_c_send_options(
    const OwnedSendOptions &src,
    wp_cancel_token_t *cancel,
    std::vector<wp_attachment_input_t> &out_atts,
    wp_chat_send_options_t &out_opts
) {
    out_atts.clear();
    out_atts.reserve(src.attachments.size());
    for (const auto &a : src.attachments) {
        wp_attachment_input_t item{};
        item.path = wp_str_view_t{a.path.empty() ? nullptr : a.path.data(), a.path.size()};
        item.name = wp_str_view_t{a.name.empty() ? nullptr : a.name.data(), a.name.size()};
        item.mime_type =
            wp_str_view_t{a.mime_type.empty() ? nullptr : a.mime_type.data(), a.mime_type.size()};
        item.data = a.data.empty() ? nullptr : a.data.data();
        item.data_len = a.data.size();
        out_atts.push_back(item);
    }

    wp_chat_send_options_init(&out_opts);
    out_opts.chat_id = wp_str_view_t{src.chat_id.data(), src.chat_id.size()};
    out_opts.prompt = wp_str_view_t{src.prompt.data(), src.prompt.size()};
    out_opts.model = wp_str_view_t{src.model.data(), src.model.size()};
    out_opts.effort = wp_str_view_t{src.effort.data(), src.effort.size()};
    out_opts.tool = src.tool;
    out_opts.tool_timeout_ms = src.tool_timeout_ms;
    out_opts.temporary = src.temporary;
    out_opts.cancel_token = cancel;
    out_opts.action = src.action;
    out_opts.target_message_id = wp_str_view_t{
        src.target_message_id.data(), src.target_message_id.size()
    };
    out_opts.attachments = out_atts.empty() ? nullptr : out_atts.data();
    out_opts.attachment_count = out_atts.size();
    out_opts.project_id = wp_str_view_t{src.project_id.data(), src.project_id.size()};
}

int operation_stream_event_cb(const wp_stream_event_t *ev, void *ud) {
    auto *eng = static_cast<OperationEngine *>(ud);
    uint8_t pause_unused = 0;
    wp_status_t prc = eng->push_event(ev, &pause_unused, nullptr);
    return (prc == WP_OK) ? 0 : 1;
}

wp_capability_t required_send_capability(const OwnedSendOptions &opts) noexcept {
    if (opts.tool == WP_TOOL_WEB_SEARCH) return WP_CAP_WEB_SEARCH;
    if (opts.tool == WP_TOOL_IMAGE_GENERATION) return WP_CAP_IMAGE_GENERATION;
    if (opts.tool == WP_TOOL_DEEP_RESEARCH) return WP_CAP_DEEP_RESEARCH;
    return WP_CAP_CHAT;
}

async::Task<void> run_operation_async(
    std::shared_ptr<OperationEngine> self,
    wp_client_t *client,
    OwnedSendOptions snapshot_opts,
    std::shared_ptr<transport::BackpressureController> bp,
    std::shared_ptr<concurrency::CancelTokenState> op_cancel
) {
    std::vector<wp_attachment_input_t> c_atts;
    wp_cancel_token local_cancel{std::move(op_cancel), Allocator::system()};
    wp_chat_send_options_t c_opts{};
    build_c_send_options(snapshot_opts, &local_cancel, c_atts, c_opts);

    wp_error_t call_err;
    wp_error_init(&call_err);
    wp_timing_snapshot_t timing{};
    timing.struct_size = sizeof(timing);

    wp_status_t rc = WP_ERR_INVALID_STATE;
    if (client != nullptr && client->engine) {
        rc = co_await client->engine->send_stream_async(
            &c_opts, operation_stream_event_cb, bp.get(), self.get(), &timing, &call_err
        );
    } else {
        set_error(&call_err, WP_ERR_INVALID_STATE, "Client engine is unavailable");
    }
    self->finish(rc, rc == WP_OK ? nullptr : &call_err, &timing);
    wp_error_reset(&call_err);
    co_return;
}

}  // namespace

wp_status_t OwnedSendOptions::assign_from_c(const wp_chat_send_options_t &src, wp_error_t *err) {
    if (src.struct_size != sizeof(wp_chat_send_options_t)) {
        return set_error(err, WP_ERR_ABI_MISMATCH, "wp_chat_send_options_t struct_size mismatch");
    }
    if (src.attachment_count > 0 && src.attachments == nullptr) {
        return set_error(err, WP_ERR_INVALID_ARG, "attachments array must not be null");
    }

    chat_id = sv_to_str(src.chat_id);
    prompt = sv_to_str(src.prompt);
    model = sv_to_str(src.model);
    effort = sv_to_str(src.effort);
    tool = src.tool;
    tool_timeout_ms = src.tool_timeout_ms;
    temporary = src.temporary;
    action = src.action;
    target_message_id = sv_to_str(src.target_message_id);
    project_id = sv_to_str(src.project_id);
    send_cancel = src.cancel_token ? src.cancel_token->state : nullptr;

    attachments.clear();
    attachments.reserve(src.attachment_count);
    for (size_t i = 0; i < src.attachment_count; ++i) {
        const wp_attachment_input_t &in = src.attachments[i];
        OwnedAttachment att;
        att.path = sv_to_str(in.path);
        att.name = sv_to_str(in.name);
        att.mime_type = sv_to_str(in.mime_type);
        if (in.data_len > 0) {
            if (in.data == nullptr) {
                return set_error(err, WP_ERR_INVALID_ARG, "Attachment data pointer must not be null");
            }
            att.data.assign(in.data, in.data + in.data_len);
        }
        attachments.push_back(std::move(att));
    }
    return WP_OK;
}

wp_status_t OperationEngine::create(
    wp_client_t *client,
    const wp_chat_send_options_t *send_opts,
    const wp_operation_options_t *op_opts,
    std::shared_ptr<OperationEngine> &out,
    wp_error_t *err
) {
    wp_operation_options_t effective_op{};
    wp_operation_options_init(&effective_op);
    if (op_opts != nullptr) {
        if (op_opts->struct_size < sizeof(wp_operation_options_t)) {
            return set_error(err, WP_ERR_ABI_MISMATCH, "wp_operation_options_t struct_size mismatch");
        }
        effective_op = *op_opts;
    }

    OwnedSendOptions owned_send;
    if (send_opts != nullptr) {
        wp_status_t src_rc = owned_send.assign_from_c(*send_opts, err);
        if (src_rc != WP_OK) return src_rc;
    }

    std::shared_ptr<concurrency::CancelTokenState> parent_cancel;
    if (effective_op.cancel_token != nullptr && effective_op.cancel_token->state) {
        parent_cancel = effective_op.cancel_token->state;
    } else if (owned_send.send_cancel) {
        parent_cancel = owned_send.send_cancel;
    }

    auto op_cancel =
        parent_cancel ? parent_cancel->create_child() : concurrency::CancelTokenState::create();

    uint32_t hi = effective_op.high_watermark > 0 ? effective_op.high_watermark : 64u;
    uint32_t lo = std::min(effective_op.low_watermark, hi);

    out = std::shared_ptr<OperationEngine>(new OperationEngine(
        client,
        std::move(owned_send),
        hi,
        lo,
        effective_op.replay_enabled != 0,
        std::move(op_cancel)
    ));
    out->install_cancel_hook();
    return WP_OK;
}

OperationEngine::OperationEngine(
    wp_client_t *client,
    OwnedSendOptions send_opts,
    uint32_t high_watermark,
    uint32_t low_watermark,
    bool replay_enabled,
    std::shared_ptr<concurrency::CancelTokenState> op_cancel
)
    : client_(client),
      high_watermark_(high_watermark),
      low_watermark_(low_watermark),
      replay_enabled_(replay_enabled),
      send_opts_(std::move(send_opts)),
      op_cancel_(std::move(op_cancel)) {
    timing_.struct_size = sizeof(wp_timing_snapshot_t);
    if (op_cancel_ && op_cancel_->is_cancelled()) {
        state_ = WP_OP_CANCELLED;
        record_error_locked(error_, WP_ERR_CANCELLED, nullptr, "Operation cancelled");
        has_error_ = true;
    }
}

OperationEngine::~OperationEngine() {
    if (op_cancel_ && cancel_sub_id_ != 0) {
        op_cancel_->unsubscribe(cancel_sub_id_);
        cancel_sub_id_ = 0;
    }
}

void OperationEngine::install_cancel_hook() {
    if (!op_cancel_) return;
    std::weak_ptr<OperationEngine> weak = weak_from_this();
    cancel_sub_id_ = op_cancel_->subscribe([weak]() {
        if (auto self = weak.lock()) {
            self->cancel();
        }
    });
}

void OperationEngine::set_owner_handle(wp_operation_t *op) {
    std::lock_guard<std::mutex> lock(mu_);
    owner_handle_ = op;
}

void OperationEngine::clear_owner_handle() {
    std::unique_lock<std::mutex> lock(mu_);
    owner_handle_ = nullptr;
    subscribers_.clear();
    wait_for_notify(lock, 0);
}

void OperationEngine::attach_backpressure(std::shared_ptr<transport::BackpressureController> bp) {
    std::lock_guard<std::mutex> lock(mu_);
    bp_ = std::move(bp);
    if (bp_ && backpressure_paused_) {
        bp_->request_pause();
    }
}

wp_status_t OperationEngine::set_send_options(
    const wp_chat_send_options_t *send_opts,
    wp_error_t *err
) {
    if (send_opts == nullptr) {
        return set_error(err, WP_ERR_INVALID_ARG, "send_opts must not be null");
    }
    OwnedSendOptions updated;
    wp_status_t rc = updated.assign_from_c(*send_opts, err);
    if (rc != WP_OK) return rc;

    std::lock_guard<std::mutex> lock(mu_);
    if (state_ != WP_OP_PENDING && state_ != WP_OP_PREPARING) {
        return set_error(
            err, WP_ERR_INVALID_STATE, "Send options cannot be modified after operation has started"
        );
    }
    send_opts_ = std::move(updated);
    return WP_OK;
}

wp_status_t OperationEngine::begin_prepare(wp_error_t *err) {
    wp_operation_t *handle = nullptr;
    wp_operation_state_t st = WP_OP_PREPARING;
    uint64_t seq = 0;
    std::vector<NotifySub> subs;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (state_ == WP_OP_CANCELLED) {
            return set_error(err, WP_ERR_CANCELLED, "Operation already cancelled", {}, 0, -1, WP_TRISTATE_FALSE);
        }
        if (state_ != WP_OP_PENDING) {
            return set_error(
                err, WP_ERR_INVALID_STATE, "Operation prepare already claimed or started"
            );
        }
        state_ = WP_OP_PREPARING;
        cv_.notify_all();
        collect_subscribers_locked(handle, st, seq, subs);
    }
    dispatch_subscribers(handle, st, seq, subs);
    return WP_OK;
}

wp_status_t OperationEngine::fail_prepare(
    wp_status_t status,
    wp_str_view_t message,
    wp_error_t *err
) {
    if (status == WP_OK) {
        return set_error(err, WP_ERR_INVALID_ARG, "fail_prepare requires a non-OK error status");
    }
    wp_operation_t *handle = nullptr;
    wp_operation_state_t st = WP_OP_FAILED;
    uint64_t seq = 0;
    std::vector<NotifySub> subs;
    std::shared_ptr<transport::BackpressureController> bp;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (is_terminal_op_state(state_)) {
            return set_error(err, WP_ERR_INVALID_STATE, "Operation is already in terminal state");
        }
        if (state_ != WP_OP_PENDING && state_ != WP_OP_PREPARING) {
            return set_error(err, WP_ERR_INVALID_STATE, "Operation has already left prepare stage");
        }
        state_ = (status == WP_ERR_CANCELLED) ? WP_OP_CANCELLED : WP_OP_FAILED;
        std::string_view msg = (message.data && message.len > 0)
                                   ? std::string_view(message.data, message.len)
                                   : std::string_view("Operation preparation failed");
        record_error_locked(error_, status, nullptr, msg);
        error_.message_submitted = WP_TRISTATE_FALSE;
        has_error_ = true;
        bp = bp_;
        backpressure_paused_ = false;
        cv_.notify_all();
        collect_subscribers_locked(handle, st, seq, subs);
    }
    if (bp) bp->request_resume();
    dispatch_subscribers(handle, st, seq, subs);
    return WP_OK;
}

wp_status_t OperationEngine::start(wp_reactor_t *reactor, wp_error_t *err) {
    wp_reactor_t *eff_reactor = reactor;
    if (eff_reactor == nullptr && client_ != nullptr) {
        std::lock_guard<std::mutex> clk(client_->mu);
        eff_reactor = client_->reactor;
    }

    if (client_ != nullptr && eff_reactor != nullptr) {
        if (!eff_reactor->impl) {
            return set_error(err, WP_ERR_INVALID_ARG, "Invalid reactor handle");
        }
        OwnedSendOptions snapshot_opts;
        std::shared_ptr<transport::BackpressureController> bp;
        std::shared_ptr<concurrency::CancelTokenState> op_cancel;
        wp_operation_t *handle = nullptr;
        wp_operation_state_t st = WP_OP_SENDING;
        uint64_t seq = 0;
        std::vector<NotifySub> subs;

        {
            std::lock_guard<std::mutex> lock(mu_);
            if (state_ == WP_OP_CANCELLED) {
                return set_error(err, WP_ERR_CANCELLED, "Operation cancelled", {}, 0, -1, WP_TRISTATE_FALSE);
            }
            if (state_ != WP_OP_PENDING && state_ != WP_OP_PREPARING) {
                return set_error(err, WP_ERR_INVALID_STATE, "Operation has already started");
            }
            {
                std::lock_guard<std::mutex> clk(client_->mu);
                const char *pname = wp_provider_type_name(client_->provider);
                if (client_->lifecycle.state() != WP_LIFECYCLE_OPEN || !client_->engine) {
                    return set_error(
                        err,
                        WP_ERR_INVALID_STATE,
                        "Provider client must be open before starting operation",
                        pname
                    );
                }
                wp_capability_t req_cap = required_send_capability(send_opts_);
                if ((client_->capabilities & WP_CAP_BIT(req_cap)) == 0) {
                    return set_error(
                        err,
                        WP_ERR_FEATURE_UNAVAILABLE,
                        "Requested capability is not supported by this provider",
                        pname,
                        0,
                        -1,
                        WP_TRISTATE_FALSE,
                        req_cap,
                        true
                    );
                }
            }

            snapshot_opts = send_opts_;
            op_cancel = op_cancel_;
            bp = std::make_shared<transport::BackpressureController>();
            bp_ = bp;
            if (backpressure_paused_) {
                bp->request_pause();
            }
            state_ = WP_OP_SENDING;
            cv_.notify_all();
            collect_subscribers_locked(handle, st, seq, subs);
        }

        dispatch_subscribers(handle, st, seq, subs);
        async::spawn_task(
            *eff_reactor->impl,
            run_operation_async(
                shared_from_this(), client_, std::move(snapshot_opts), std::move(bp), std::move(op_cancel)
            ),
            [](std::exception_ptr) {}
        );
        return WP_OK;
    }

    wp_operation_t *handle = nullptr;
    wp_operation_state_t st = WP_OP_SENDING;
    uint64_t seq = 0;
    std::vector<NotifySub> subs;
    bool did_transition = false;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (state_ == WP_OP_CANCELLED) {
            return set_error(err, WP_ERR_CANCELLED, "Operation cancelled", {}, 0, -1, WP_TRISTATE_FALSE);
        }
        if (state_ == WP_OP_PENDING || state_ == WP_OP_PREPARING) {
            state_ = WP_OP_SENDING;
            did_transition = true;
            cv_.notify_all();
            collect_subscribers_locked(handle, st, seq, subs);
        }
    }
    if (did_transition) {
        dispatch_subscribers(handle, st, seq, subs);
    }
    return WP_OK;
}

wp_status_t OperationEngine::run_blocking(wp_error_t *err) {
    wp_client_t *client = nullptr;
    OwnedSendOptions snapshot_opts;
    wp_operation_t *handle = nullptr;
    wp_operation_state_t st = WP_OP_SENDING;
    uint64_t seq = 0;
    std::vector<NotifySub> subs;

    {
        std::lock_guard<std::mutex> lock(mu_);
        if (client_ == nullptr) {
            return set_error(err, WP_ERR_INVALID_STATE, "wp_operation_run_blocking requires a non-null wp_client");
        }
        if (state_ == WP_OP_CANCELLED) {
            return set_error(err, WP_ERR_CANCELLED, "Operation cancelled before sending", {}, 0, -1, WP_TRISTATE_FALSE);
        }
        if (state_ != WP_OP_PENDING && state_ != WP_OP_PREPARING) {
            return set_error(err, WP_ERR_INVALID_STATE, "Operation has already started");
        }
        client = client_;
        snapshot_opts = send_opts_;
        state_ = WP_OP_SENDING;
        cv_.notify_all();
        collect_subscribers_locked(handle, st, seq, subs);
    }
    dispatch_subscribers(handle, st, seq, subs);

    std::vector<wp_attachment_input_t> c_atts;
    wp_cancel_token local_cancel{op_cancel_, Allocator::system()};
    wp_chat_send_options_t c_opts{};
    build_c_send_options(snapshot_opts, &local_cancel, c_atts, c_opts);

    wp_error_t call_err;
    wp_error_init(&call_err);
    wp_timing_snapshot_t timing{};
    timing.struct_size = sizeof(timing);

    wp_status_t rc = wp_chats_send_stream(
        client, &c_opts, operation_stream_event_cb, this, &timing, &call_err
    );
    finish(rc, rc == WP_OK ? nullptr : &call_err, &timing);
    if (rc != WP_OK) {
        copy_error(err);
    }
    wp_error_reset(&call_err);
    return rc;
}

wp_status_t OperationEngine::push_event(
    const wp_stream_event_t *event,
    uint8_t *out_should_pause,
    wp_error_t *err
) {
    if (out_should_pause != nullptr) *out_should_pause = 0;
    if (event == nullptr) {
        return set_error(err, WP_ERR_INVALID_ARG, "event must not be null");
    }
    if (event->struct_size != sizeof(wp_stream_event_t)) {
        return set_error(err, WP_ERR_ABI_MISMATCH, "wp_stream_event_t struct_size mismatch");
    }

    wp_operation_t *handle = nullptr;
    wp_operation_state_t notify_st = WP_OP_STREAMING;
    uint64_t notify_seq = 0;
    std::vector<NotifySub> subs;
    std::shared_ptr<transport::BackpressureController> bp_to_resume;
    bool paused_now = false;

    {
        std::lock_guard<std::mutex> lock(mu_);
        if (state_ == WP_OP_CANCELLED) {
            return set_error(err, WP_ERR_CANCELLED, "Operation cancelled");
        }
        if (is_terminal_op_state(state_)) {
            return set_error(err, WP_ERR_INVALID_STATE, "Operation has already finished");
        }
        if (state_ == WP_OP_PENDING || state_ == WP_OP_PREPARING || state_ == WP_OP_SENDING) {
            state_ = WP_OP_STREAMING;
        }

        StoredStreamEvent stored;
        stored.seq = next_seq_++;
        stored.kind = event->kind;
        stored.operation_state =
            (event->kind == WP_EVENT_STATUS_TERMINAL && is_terminal_op_state(event->operation_state))
                ? event->operation_state
                : state_;
        stored.part_id = sv_to_str(event->part_id);
        stored.text = sv_to_str(event->text);
        stored.metadata_json = sv_to_str(event->metadata_json);
        stored.research_status = event->research_status;

        update_assembly_locked(stored);
        events_.push_back(std::move(stored));
        recompute_backpressure_locked(/*allow_pause=*/true, bp_to_resume, paused_now);
        prune_events_if_unbuffered_locked();

        cv_.notify_all();
        collect_subscribers_locked(handle, notify_st, notify_seq, subs);
    }

    if (bp_to_resume) bp_to_resume->request_resume();
    if (out_should_pause != nullptr) *out_should_pause = paused_now ? 1 : 0;
    dispatch_subscribers(handle, notify_st, notify_seq, subs);
    return WP_OK;
}

void OperationEngine::finish(
    wp_status_t final_status,
    const wp_error_t *final_err,
    const wp_timing_snapshot_t *timing
) {
    wp_operation_t *handle = nullptr;
    wp_operation_state_t notify_st = WP_OP_COMPLETED;
    uint64_t notify_seq = 0;
    std::vector<NotifySub> subs;
    std::shared_ptr<transport::BackpressureController> bp;

    {
        std::lock_guard<std::mutex> lock(mu_);
        if (timing != nullptr && timing->struct_size == sizeof(wp_timing_snapshot_t)) {
            timing_ = *timing;
        }
        if (is_terminal_op_state(state_)) {
            return;
        }
        if (final_status == WP_OK) {
            state_ = WP_OP_COMPLETED;
        } else if (final_status == WP_ERR_CANCELLED) {
            state_ = WP_OP_CANCELLED;
            record_error_locked(error_, WP_ERR_CANCELLED, final_err, "Operation cancelled");
            has_error_ = true;
        } else {
            state_ = WP_OP_FAILED;
            record_error_locked(error_, final_status, final_err, "Operation failed");
            has_error_ = true;
        }
        bp = bp_;
        backpressure_paused_ = false;
        cv_.notify_all();
        collect_subscribers_locked(handle, notify_st, notify_seq, subs);
    }
    if (bp) bp->request_resume();
    dispatch_subscribers(handle, notify_st, notify_seq, subs);
}

void OperationEngine::cancel() {
    if (op_cancel_ && !op_cancel_->is_cancelled()) {
        op_cancel_->cancel();
    }

    wp_operation_t *handle = nullptr;
    wp_operation_state_t notify_st = WP_OP_CANCELLED;
    uint64_t notify_seq = 0;
    std::vector<NotifySub> subs;
    std::shared_ptr<transport::BackpressureController> bp;
    bool did_transition = false;

    {
        std::lock_guard<std::mutex> lock(mu_);
        if (!is_terminal_op_state(state_)) {
            state_ = WP_OP_CANCELLED;
            if (!has_error_) {
                record_error_locked(error_, WP_ERR_CANCELLED, nullptr, "Operation cancelled");
                has_error_ = true;
            }
            bp = bp_;
            backpressure_paused_ = false;
            did_transition = true;
            cv_.notify_all();
            collect_subscribers_locked(handle, notify_st, notify_seq, subs);
        }
    }
    if (bp) bp->request_resume();
    if (did_transition) {
        dispatch_subscribers(handle, notify_st, notify_seq, subs);
    }
}

wp_operation_state_t OperationEngine::state() const {
    std::lock_guard<std::mutex> lock(mu_);
    return state_;
}

bool OperationEngine::is_done() const {
    std::lock_guard<std::mutex> lock(mu_);
    return is_terminal_op_state(state_);
}

wp_status_t OperationEngine::copy_error(wp_error_t *out_err) const {
    std::lock_guard<std::mutex> lock(mu_);
    if (!has_error_ || error_.status == WP_OK) {
        wp_error_reset(out_err);
        return WP_OK;
    }
    if (out_err != nullptr) {
        set_error(
            out_err,
            error_.status,
            error_.message,
            error_.provider,
            error_.http_status,
            error_.retry_after_ms,
            error_.message_submitted,
            static_cast<wp_capability_t>(error_.capability),
            error_.fatal != 0
        );
    }
    return error_.status;
}

wp_status_t OperationEngine::copy_timing(wp_timing_snapshot_t *out_timing) const {
    if (out_timing == nullptr) return WP_ERR_INVALID_ARG;
    std::lock_guard<std::mutex> lock(mu_);
    *out_timing = timing_;
    out_timing->struct_size = sizeof(wp_timing_snapshot_t);
    return WP_OK;
}

wp_status_t OperationEngine::register_observer(uint64_t *out_observer_id, wp_error_t *err) {
    if (out_observer_id == nullptr) {
        return set_error(err, WP_ERR_INVALID_ARG, "out_observer_id must not be null");
    }
    std::lock_guard<std::mutex> lock(mu_);
    uint64_t id = next_observer_id_++;
    observers_[id] = 0;
    *out_observer_id = id;
    return WP_OK;
}

void OperationEngine::unregister_observer(uint64_t observer_id) {
    std::shared_ptr<transport::BackpressureController> bp_to_resume;
    bool paused_now = false;
    {
        std::lock_guard<std::mutex> lock(mu_);
        observers_.erase(observer_id);
        recompute_backpressure_locked(/*allow_pause=*/false, bp_to_resume, paused_now);
        prune_events_if_unbuffered_locked();
    }
    if (bp_to_resume) bp_to_resume->request_resume();
}

wp_status_t OperationEngine::poll_events(
    uint64_t from_seq,
    uint32_t max_events,
    wp_owned_str_t *out_events_json,
    uint64_t *out_next_seq,
    uint8_t *out_eof,
    wp_error_t *err
) {
    if (out_events_json == nullptr) {
        return set_error(err, WP_ERR_INVALID_ARG, "out_events_json must not be null");
    }
    wp_owned_str_free(out_events_json);
    if (out_next_seq != nullptr) *out_next_seq = from_seq;
    if (out_eof != nullptr) *out_eof = 0;

    std::vector<StoredStreamEvent> batch;
    uint64_t next_seq = from_seq;
    bool eof = false;

    {
        std::lock_guard<std::mutex> lock(mu_);
        batch = event_batch(events_, from_seq, max_events);
        if (!batch.empty()) next_seq = batch.back().seq;
        const uint64_t latest = next_seq_ - 1;
        eof = is_terminal_op_state(state_) && (next_seq >= latest);
    }

    json::JsonBuilder jb;
    write_events_array_json(batch, jb);
    auto dumped = jb.dump();
    if (!dumped) {
        return set_error(err, WP_ERR_OUT_OF_MEMORY, "Failed to serialize operation events");
    }
    wp_status_t rc = Allocator::system().make_owned_str(*dumped, out_events_json, err);
    if (rc != WP_OK) return rc;

    if (out_next_seq != nullptr) *out_next_seq = next_seq;
    if (out_eof != nullptr) *out_eof = eof ? 1 : 0;
    return WP_OK;
}

wp_status_t OperationEngine::wait_events(
    uint64_t from_seq,
    uint32_t max_events,
    int64_t timeout_ms,
    wp_cancel_token_t *waiter_cancel,
    wp_owned_str_t *out_events_json,
    uint64_t *out_next_seq,
    uint8_t *out_eof,
    wp_error_t *err
) {
    if (out_events_json == nullptr) {
        return set_error(err, WP_ERR_INVALID_ARG, "out_events_json must not be null");
    }
    wp_owned_str_free(out_events_json);
    if (out_next_seq != nullptr) *out_next_seq = from_seq;
    if (out_eof != nullptr) *out_eof = 0;

    if (waiter_cancel != nullptr && wp_cancel_token_is_cancelled(waiter_cancel) != 0) {
        return set_error(err, WP_ERR_CANCELLED, "Event waiter cancelled");
    }

    uint64_t waiter_sub = 0;
    struct WaiterSubGuard {
        std::shared_ptr<concurrency::CancelTokenState> token;
        uint64_t id = 0;
        ~WaiterSubGuard() {
            if (token && id != 0) token->unsubscribe(id);
        }
    } sub_guard;

    if (waiter_cancel != nullptr && waiter_cancel->state) {
        sub_guard.token = waiter_cancel->state;
        std::weak_ptr<OperationEngine> weak = weak_from_this();
        waiter_sub = sub_guard.token->subscribe([weak]() {
            if (auto self = weak.lock()) {
                std::lock_guard<std::mutex> lock(self->mu_);
                self->cv_.notify_all();
            }
        });
        sub_guard.id = waiter_sub;
    }

    std::vector<StoredStreamEvent> batch;
    uint64_t next_seq = from_seq;
    bool eof = false;
    bool cancelled = false;

    {
        std::unique_lock<std::mutex> lock(mu_);
        auto has_data_or_done = [&]() {
            const uint64_t latest = next_seq_ - 1;
            return latest > from_seq ||
                   is_terminal_op_state(state_) ||
                   (sub_guard.token && sub_guard.token->is_cancelled());
        };

        if (!has_data_or_done() && timeout_ms != 0) {
            if (timeout_ms < 0) {
                cv_.wait(lock, has_data_or_done);
            } else {
                const auto deadline =
                    std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
                cv_.wait_until(lock, deadline, has_data_or_done);
            }
        }

        batch = event_batch(events_, from_seq, max_events);
        if (!batch.empty()) next_seq = batch.back().seq;
        const uint64_t latest = next_seq_ - 1;
        eof = is_terminal_op_state(state_) && (next_seq >= latest);
        cancelled = sub_guard.token && sub_guard.token->is_cancelled() && batch.empty() && !eof;
    }

    if (cancelled) {
        return set_error(err, WP_ERR_CANCELLED, "Event waiter cancelled");
    }

    json::JsonBuilder jb;
    write_events_array_json(batch, jb);
    auto dumped = jb.dump();
    if (!dumped) {
        return set_error(err, WP_ERR_OUT_OF_MEMORY, "Failed to serialize operation events");
    }
    wp_status_t rc = Allocator::system().make_owned_str(*dumped, out_events_json, err);
    if (rc != WP_OK) return rc;

    if (out_next_seq != nullptr) *out_next_seq = next_seq;
    if (out_eof != nullptr) *out_eof = eof ? 1 : 0;
    return WP_OK;
}

wp_status_t OperationEngine::ack_events(uint64_t observer_id, uint64_t acked_seq) {
    std::shared_ptr<transport::BackpressureController> bp_to_resume;
    bool paused_now = false;
    {
        std::lock_guard<std::mutex> lock(mu_);
        auto it = observers_.find(observer_id);
        if (it == observers_.end()) {
            return WP_ERR_INVALID_ARG;
        }
        if (acked_seq > it->second) {
            it->second = acked_seq;
        }
        recompute_backpressure_locked(/*allow_pause=*/false, bp_to_resume, paused_now);
        prune_events_if_unbuffered_locked();
    }
    if (bp_to_resume) bp_to_resume->request_resume();
    return WP_OK;
}

wp_status_t OperationEngine::wait_stage(
    wp_operation_state_t target_state,
    int64_t timeout_ms,
    wp_cancel_token_t *waiter_cancel,
    wp_operation_state_t *out_state,
    wp_error_t *err
) {
    if (waiter_cancel != nullptr && wp_cancel_token_is_cancelled(waiter_cancel) != 0) {
        if (out_state != nullptr) *out_state = state();
        return set_error(err, WP_ERR_CANCELLED, "Stage waiter cancelled");
    }

    uint64_t waiter_sub = 0;
    struct WaiterSubGuard {
        std::shared_ptr<concurrency::CancelTokenState> token;
        uint64_t id = 0;
        ~WaiterSubGuard() {
            if (token && id != 0) token->unsubscribe(id);
        }
    } sub_guard;

    if (waiter_cancel != nullptr && waiter_cancel->state) {
        sub_guard.token = waiter_cancel->state;
        std::weak_ptr<OperationEngine> weak = weak_from_this();
        waiter_sub = sub_guard.token->subscribe([weak]() {
            if (auto self = weak.lock()) {
                std::lock_guard<std::mutex> lock(self->mu_);
                self->cv_.notify_all();
            }
        });
        sub_guard.id = waiter_sub;
    }

    std::unique_lock<std::mutex> lock(mu_);
    auto pred = [&]() {
        return state_ >= target_state ||
               is_terminal_op_state(state_) ||
               (sub_guard.token && sub_guard.token->is_cancelled());
    };

    if (timeout_ms < 0) {
        cv_.wait(lock, pred);
    } else {
        auto deadline =
            std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        cv_.wait_until(lock, deadline, pred);
    }

    const wp_operation_state_t cur = state_;
    if (out_state != nullptr) *out_state = cur;

    if (sub_guard.token && sub_guard.token->is_cancelled() &&
        cur < target_state && !is_terminal_op_state(cur)) {
        return set_error(err, WP_ERR_CANCELLED, "Stage waiter cancelled");
    }
    if (cur < target_state && !is_terminal_op_state(cur)) {
        return set_error(err, WP_ERR_TIMEOUT, "Timed out waiting for operation stage");
    }
    return WP_OK;
}

wp_status_t OperationEngine::subscribe_notify(
    wp_operation_notify_cb cb,
    void *userdata,
    uint64_t *out_sub_id,
    wp_error_t *err
) {
    if (cb == nullptr || out_sub_id == nullptr) {
        return set_error(err, WP_ERR_INVALID_ARG, "cb and out_sub_id must not be null");
    }
    std::lock_guard<std::mutex> lock(mu_);
    uint64_t id = next_sub_id_++;
    subscribers_.push_back(NotifySub{id, cb, userdata});
    *out_sub_id = id;
    return WP_OK;
}

void OperationEngine::unsubscribe_notify(uint64_t sub_id) {
    std::unique_lock<std::mutex> lock(mu_);
    subscribers_.erase(
        std::remove_if(
            subscribers_.begin(), subscribers_.end(),
            [sub_id](const NotifySub &s) { return s.id == sub_id; }
        ),
        subscribers_.end()
    );
    wait_for_notify(lock, sub_id);
}

void OperationEngine::wait_for_notify(std::unique_lock<std::mutex> &lock, uint64_t id) {
    // A reentrant callback cannot wait for its own stack to unwind.
    notify_cv_.wait(lock, [this, id]() {
        for (auto *call = active_notify_; call; call = call->next) {
            if ((id == 0 || id == call->id) && call->thread != std::this_thread::get_id()) {
                return false;
            }
        }
        return true;
    });
}

wp_status_t OperationEngine::snapshot_response(
    wp_owned_str_t *out_response_json,
    wp_error_t *err
) const {
    if (out_response_json == nullptr) {
        return set_error(err, WP_ERR_INVALID_ARG, "out_response_json must not be null");
    }
    wp_owned_str_free(out_response_json);

    wp_operation_state_t st_snap = WP_OP_PENDING;
    std::vector<AssembledPart> parts_snap;
    std::vector<StoredStreamEvent> events_snap;
    std::string conv_id;
    std::string msg_id;
    wp_research_status_t res_status = WP_RESEARCH_PLANNING;
    std::string res_plan_id;
    wp_timing_snapshot_t timing_snap{};

    {
        std::lock_guard<std::mutex> lock(mu_);
        st_snap = state_;
        parts_snap = parts_;
        events_snap.assign(events_.begin(), events_.end());
        conv_id = conversation_id_;
        msg_id = message_id_;
        res_status = research_status_;
        res_plan_id = research_plan_id_;
        timing_snap = timing_;
    }

    std::string thinking_text;
    std::string output_text;
    for (const auto &p : parts_snap) {
        if (p.channel == "thinking") {
            thinking_text.append(p.text);
        } else {
            output_text.append(p.text);
        }
    }

    json::JsonBuilder ev_jb;
    write_events_array_json(events_snap, ev_jb);
    auto ev_dump = ev_jb.dump();
    std::string events_str = ev_dump ? *ev_dump : std::string("[]");

    wp_owned_str_t src_owned{}, art_owned{}, file_owned{};
    wp_error_t local_err;
    wp_error_init(&local_err);

    wp_str_view_t ev_view{events_str.data(), events_str.size()};
    wp_str_view_t txt_view{output_text.data(), output_text.size()};

    (void)wp_details_extract_sources(ev_view, txt_view, 1, &src_owned, &local_err);
    wp_error_reset(&local_err);
    (void)wp_details_extract_artifacts(ev_view, txt_view, 1, &art_owned, &local_err);
    wp_error_reset(&local_err);
    (void)wp_details_extract_file_references(ev_view, &file_owned, &local_err);
    wp_error_reset(&local_err);

    std::string src_str = sv_to_str(wp_str_view_t{src_owned.data, src_owned.len});
    std::string art_str = sv_to_str(wp_str_view_t{art_owned.data, art_owned.len});
    std::string file_str = sv_to_str(wp_str_view_t{file_owned.data, file_owned.len});
    wp_owned_str_free(&src_owned);
    wp_owned_str_free(&art_owned);
    wp_owned_str_free(&file_owned);

    json::JsonBuilder jb;
    auto *root = jb.make_root_obj();
    jb.obj_add_i64(root, "state", static_cast<int64_t>(st_snap));
    jb.obj_add_bool(root, "done", is_terminal_op_state(st_snap));
    jb.obj_add_str(root, "text", output_text);
    jb.obj_add_str(root, "thinking", thinking_text);

    if (conv_id.empty()) jb.obj_add_null(root, "conversation_id");
    else jb.obj_add_str(root, "conversation_id", conv_id);

    if (msg_id.empty()) jb.obj_add_null(root, "message_id");
    else jb.obj_add_str(root, "message_id", msg_id);

    jb.obj_add_i64(root, "research_status", static_cast<int64_t>(res_status));
    if (res_plan_id.empty()) jb.obj_add_null(root, "research_plan_id");
    else jb.obj_add_str(root, "research_plan_id", res_plan_id);

    auto *parts_arr = yyjson_mut_arr(jb.doc());
    for (const auto &p : parts_snap) {
        auto *pobj = jb.new_obj();
        jb.obj_add_str(pobj, "id", p.id);
        jb.obj_add_str(pobj, "channel", p.channel);
        jb.obj_add_str(pobj, "text", p.text);
        jb.obj_add_bool(pobj, "finalized", p.finalized);
        jb.arr_append(parts_arr, pobj);
    }
    jb.obj_add_val(root, "parts", parts_arr);

    copy_json_array_into_builder(jb, root, "sources", src_str);
    copy_json_array_into_builder(jb, root, "artifacts", art_str);
    copy_json_array_into_builder(jb, root, "file_references", file_str);

    auto *t_obj = jb.new_obj();
    jb.obj_add_val(t_obj, "dns_ms", yyjson_mut_real(jb.doc(), timing_snap.dns_ms));
    jb.obj_add_val(t_obj, "tcp_connect_ms", yyjson_mut_real(jb.doc(), timing_snap.tcp_connect_ms));
    jb.obj_add_val(t_obj, "tls_connect_ms", yyjson_mut_real(jb.doc(), timing_snap.tls_connect_ms));
    jb.obj_add_val(t_obj, "ready_ms", yyjson_mut_real(jb.doc(), timing_snap.ready_ms));
    jb.obj_add_val(t_obj, "first_byte_ms", yyjson_mut_real(jb.doc(), timing_snap.first_byte_ms));
    jb.obj_add_val(t_obj, "response_wait_ms", yyjson_mut_real(jb.doc(), timing_snap.response_wait_ms));
    jb.obj_add_val(t_obj, "total_ms", yyjson_mut_real(jb.doc(), timing_snap.total_ms));
    jb.obj_add_val(t_obj, "connections_reused", yyjson_mut_uint(jb.doc(), timing_snap.connections_reused));
    jb.obj_add_val(t_obj, "connections_opened", yyjson_mut_uint(jb.doc(), timing_snap.connections_opened));
    jb.obj_add_val(root, "timing", t_obj);

    auto dumped = jb.dump();
    if (!dumped) {
        return set_error(err, WP_ERR_OUT_OF_MEMORY, "Failed to serialize operation snapshot");
    }
    return Allocator::system().make_owned_str(*dumped, out_response_json, err);
}

void OperationEngine::update_assembly_locked(const StoredStreamEvent &ev) {
    if (!ev.metadata_json.empty()) {
        auto meta = json::JsonDoc::parse(ev.metadata_json, nullptr);
        if (meta && meta->root() != nullptr && yyjson_is_obj(meta->root())) {
            yyjson_val *root = meta->root();
            if (auto cid = json::JsonDoc::as_str(yyjson_obj_get(root, "conversation_id"));
                cid && !cid->empty()) {
                conversation_id_.assign(*cid);
            }
            if (auto mid = json::JsonDoc::as_str(yyjson_obj_get(root, "message_id"));
                mid && !mid->empty()) {
                message_id_.assign(*mid);
            }
            if (auto pid = json::JsonDoc::as_str(yyjson_obj_get(root, "plan_id"));
                pid && !pid->empty()) {
                research_plan_id_.assign(*pid);
            } else if (auto rpid = json::JsonDoc::as_str(yyjson_obj_get(root, "research_plan_id"));
                       rpid && !rpid->empty()) {
                research_plan_id_.assign(*rpid);
            }
        }
    }

    auto find_or_add_part = [&](const std::string &channel, const std::string &id) -> AssembledPart & {
        if (!id.empty()) {
            for (auto &p : parts_) {
                if (p.channel == channel && p.id == id) return p;
            }
            parts_.push_back(AssembledPart{id, channel, {}, false});
            return parts_.back();
        }
        for (auto it = parts_.rbegin(); it != parts_.rend(); ++it) {
            if (it->channel == channel && !it->finalized) return *it;
        }
        std::string synth = channel + "-" + std::to_string(parts_.size());
        parts_.push_back(AssembledPart{std::move(synth), channel, {}, false});
        return parts_.back();
    };

    switch (ev.kind) {
        case WP_EVENT_THINKING_BEGIN:
            (void)find_or_add_part("thinking", ev.part_id);
            break;
        case WP_EVENT_THINKING_DELTA:
            find_or_add_part("thinking", ev.part_id).text.append(ev.text);
            break;
        case WP_EVENT_THINKING_REPLACE:
            find_or_add_part("thinking", ev.part_id).text = ev.text;
            break;
        case WP_EVENT_THINKING_END:
            find_or_add_part("thinking", ev.part_id).finalized = true;
            break;
        case WP_EVENT_OUTPUT_BEGIN:
            (void)find_or_add_part("output", ev.part_id);
            break;
        case WP_EVENT_OUTPUT_DELTA:
            find_or_add_part("output", ev.part_id).text.append(ev.text);
            break;
        case WP_EVENT_OUTPUT_REPLACE:
            find_or_add_part("output", ev.part_id).text = ev.text;
            break;
        case WP_EVENT_OUTPUT_END:
            find_or_add_part("output", ev.part_id).finalized = true;
            break;
        case WP_EVENT_RESEARCH_PLAN_READY:
        case WP_EVENT_RESEARCH_PROGRESS:
            research_status_ = ev.research_status;
            break;
        case WP_EVENT_RESPONSE_PARTS_RESOLVED: {
            if (!ev.metadata_json.empty()) {
                auto meta = json::JsonDoc::parse(ev.metadata_json, nullptr);
                if (meta && meta->root() != nullptr && yyjson_is_obj(meta->root())) {
                    yyjson_val *parr = yyjson_obj_get(meta->root(), "parts");
                    if (parr != nullptr && yyjson_is_arr(parr)) {
                        parts_.clear();
                        size_t idx = 0, max = 0;
                        yyjson_val *el = nullptr;
                        yyjson_arr_foreach(parr, idx, max, el) {
                            if (!yyjson_is_obj(el)) continue;
                            auto pid = json::JsonDoc::as_str(yyjson_obj_get(el, "id")).value_or("");
                            auto ch = json::JsonDoc::as_str(yyjson_obj_get(el, "channel")).value_or("output");
                            auto txt = json::JsonDoc::as_str(yyjson_obj_get(el, "text")).value_or("");
                            parts_.push_back(AssembledPart{
                                std::string(pid), std::string(ch), std::string(txt), true
                            });
                        }
                    }
                }
            }
            break;
        }
        default:
            break;
    }
}

void OperationEngine::recompute_backpressure_locked(
    bool allow_pause,
    std::shared_ptr<transport::BackpressureController> &bp_to_resume,
    bool &out_paused_now
) {
    out_paused_now = backpressure_paused_;
    if (observers_.empty() || is_terminal_op_state(state_)) {
        if (backpressure_paused_) {
            backpressure_paused_ = false;
            out_paused_now = false;
            bp_to_resume = bp_;
        }
        return;
    }

    uint64_t min_acked = std::numeric_limits<uint64_t>::max();
    for (const auto &[id, acked] : observers_) {
        (void)id;
        if (acked < min_acked) min_acked = acked;
    }
    const uint64_t latest = next_seq_ - 1;
    const uint64_t pending = (latest > min_acked) ? (latest - min_acked) : 0;

    if (!backpressure_paused_ && allow_pause && pending >= high_watermark_) {
        backpressure_paused_ = true;
        out_paused_now = true;
        if (bp_) bp_->request_pause();
    } else if (backpressure_paused_ && pending <= low_watermark_) {
        backpressure_paused_ = false;
        out_paused_now = false;
        bp_to_resume = bp_;
    }
}

void OperationEngine::prune_events_if_unbuffered_locked() {
    if (replay_enabled_ || observers_.empty()) return;
    uint64_t min_acked = std::numeric_limits<uint64_t>::max();
    for (const auto &[id, acked] : observers_) {
        (void)id;
        if (acked < min_acked) min_acked = acked;
    }
    while (!events_.empty() && events_.front().seq <= min_acked) {
        events_.pop_front();
    }
}

void OperationEngine::collect_subscribers_locked(
    wp_operation_t *&out_handle,
    wp_operation_state_t &out_state,
    uint64_t &out_seq,
    std::vector<NotifySub> &out_subs
) const {
    out_handle = owner_handle_;
    out_state = state_;
    out_seq = next_seq_ - 1;
    out_subs = subscribers_;
}

void OperationEngine::dispatch_subscribers(
    wp_operation_t *handle,
    wp_operation_state_t st,
    uint64_t seq,
    const std::vector<NotifySub> &subs
) const {
    if (handle == nullptr || subs.empty()) return;
    const auto keep_alive = shared_from_this();
    for (const auto &s : subs) {
        // Recheck the snapshot before borrowing userdata. A previous callback
        // may have removed another subscriber or destroyed the owner.
        std::unique_lock<std::mutex> lock(mu_);
        if (!owner_handle_) return;
        const auto current = std::lower_bound(
            subscribers_.begin(), subscribers_.end(), s.id,
            [](const NotifySub &sub, uint64_t id) { return sub.id < id; }
        );
        if (current == subscribers_.end() || current->id != s.id) continue;
        ActiveNotify call{s.id, std::this_thread::get_id(), active_notify_};
        active_notify_ = &call;
        lock.unlock();
        struct NotifyGuard {
            const OperationEngine *self;
            ActiveNotify *call;
            ~NotifyGuard() {
                std::lock_guard<std::mutex> guard(self->mu_);
                auto **link = &self->active_notify_;
                while (*link != call) link = &(*link)->next;
                *link = call->next;
                self->notify_cv_.notify_all();
            }
        } guard{this, &call};
        s.cb(handle, st, seq, s.userdata);
    }
}

void OperationEngine::record_error_locked(
    OwnedErrorSnapshot &dst,
    wp_status_t status,
    const wp_error_t *src,
    std::string_view fallback_msg
) {
    dst.status = status;
    if (src != nullptr && src->struct_size == sizeof(wp_error_t)) {
        dst.http_status = src->http_status;
        dst.retry_after_ms = src->retry_after_ms;
        dst.message_submitted = src->message_submitted;
        dst.capability = src->capability;
        dst.fatal = src->fatal;
        dst.code = src->code[0] ? std::string(src->code) : std::string(wp_status_code_name(status));
        dst.provider = src->provider[0] ? std::string(src->provider) : std::string();
        dst.message = (src->message && src->message_len > 0)
                          ? std::string(src->message, src->message_len)
                          : std::string(fallback_msg);
    } else {
        dst.http_status = 0;
        dst.retry_after_ms = -1;
        dst.message_submitted = WP_TRISTATE_UNKNOWN;
        dst.capability = 0;
        dst.fatal = (status == WP_ERR_CANCELLED) ? 0 : 1;
        dst.code = wp_status_code_name(status);
        dst.provider.clear();
        dst.message = std::string(fallback_msg);
    }
}

}  // namespace wp::core

extern "C" {

void wp_operation_options_init(wp_operation_options_t *opts) {
    if (opts == nullptr) return;
    std::memset(opts, 0, sizeof(*opts));
    opts->struct_size = sizeof(wp_operation_options_t);
    opts->high_watermark = 64u;
    opts->low_watermark = 16u;
    opts->replay_enabled = 1u;
}

wp_status_t wp_operation_create(
    wp_client_t *client,
    const wp_chat_send_options_t *send_opts,
    const wp_operation_options_t *op_opts,
    wp_operation_t **out_op,
    wp_error_t *err
) {
    if (out_op == nullptr) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "out_op must not be null");
    }
    *out_op = nullptr;

    std::shared_ptr<wp::core::OperationEngine> eng;
    wp_status_t rc = wp::core::OperationEngine::create(client, send_opts, op_opts, eng, err);
    if (rc != WP_OK) return rc;

    wp::core::Allocator alloc = wp::core::Allocator::system();
    void *raw = alloc.allocate(sizeof(wp_operation_t));
    if (raw == nullptr) {
        return wp::core::set_error(err, WP_ERR_OUT_OF_MEMORY, "Failed to allocate wp_operation_t");
    }
    try {
        *out_op = new (raw) wp_operation{alloc, std::move(eng)};
        (*out_op)->engine->set_owner_handle(*out_op);
    } catch (...) {
        alloc.deallocate(raw);
        return wp::core::set_error(err, WP_ERR_OUT_OF_MEMORY, "Failed to construct wp_operation_t");
    }
    return WP_OK;
}

wp_status_t wp_operation_set_send_options(
    wp_operation_t *op,
    const wp_chat_send_options_t *send_opts,
    wp_error_t *err
) {
    if (op == nullptr || !op->engine) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "Invalid operation handle");
    }
    return op->engine->set_send_options(send_opts, err);
}

wp_status_t wp_operation_begin_prepare(wp_operation_t *op, wp_error_t *err) {
    if (op == nullptr || !op->engine) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "Invalid operation handle");
    }
    return op->engine->begin_prepare(err);
}

wp_status_t wp_operation_fail_prepare(
    wp_operation_t *op,
    wp_status_t status,
    wp_str_view_t message,
    wp_error_t *err
) {
    if (op == nullptr || !op->engine) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "Invalid operation handle");
    }
    return op->engine->fail_prepare(status, message, err);
}

wp_status_t wp_operation_start(
    wp_operation_t *op,
    wp_reactor_t *reactor,
    wp_error_t *err
) {
    if (op == nullptr || !op->engine) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "Invalid operation handle");
    }
    const auto engine = op->engine;
    return engine->start(reactor, err);
}

wp_status_t wp_operation_run_blocking(wp_operation_t *op, wp_error_t *err) {
    if (op == nullptr || !op->engine) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "Invalid operation handle");
    }
    const auto engine = op->engine;
    return engine->run_blocking(err);
}

wp_status_t wp_operation_push_event(
    wp_operation_t *op,
    const wp_stream_event_t *event,
    uint8_t *out_should_pause,
    wp_error_t *err
) {
    if (op == nullptr || !op->engine) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "Invalid operation handle");
    }
    return op->engine->push_event(event, out_should_pause, err);
}

void wp_operation_finish(
    wp_operation_t *op,
    wp_status_t final_status,
    const wp_error_t *final_err,
    const wp_timing_snapshot_t *timing
) {
    if (op == nullptr || !op->engine) return;
    op->engine->finish(final_status, final_err, timing);
}

void wp_operation_cancel(wp_operation_t *op) {
    if (op == nullptr || !op->engine) return;
    op->engine->cancel();
}

wp_operation_state_t wp_operation_state(const wp_operation_t *op) {
    if (op == nullptr || !op->engine) return WP_OP_FAILED;
    return op->engine->state();
}

uint8_t wp_operation_is_done(const wp_operation_t *op) {
    if (op == nullptr || !op->engine) return 1;
    return op->engine->is_done() ? 1 : 0;
}

wp_status_t wp_operation_error(const wp_operation_t *op, wp_error_t *out_err) {
    if (op == nullptr || !op->engine) return WP_ERR_INVALID_ARG;
    return op->engine->copy_error(out_err);
}

wp_status_t wp_operation_timing(const wp_operation_t *op, wp_timing_snapshot_t *out_timing) {
    if (op == nullptr || !op->engine) return WP_ERR_INVALID_ARG;
    return op->engine->copy_timing(out_timing);
}

wp_status_t wp_operation_register_observer(
    wp_operation_t *op,
    uint64_t *out_observer_id,
    wp_error_t *err
) {
    if (op == nullptr || !op->engine) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "Invalid operation handle");
    }
    return op->engine->register_observer(out_observer_id, err);
}

void wp_operation_unregister_observer(wp_operation_t *op, uint64_t observer_id) {
    if (op == nullptr || !op->engine) return;
    op->engine->unregister_observer(observer_id);
}

wp_status_t wp_operation_poll_events(
    wp_operation_t *op,
    uint64_t from_seq,
    uint32_t max_events,
    wp_owned_str_t *out_events_json,
    uint64_t *out_next_seq,
    uint8_t *out_eof,
    wp_error_t *err
) {
    if (op == nullptr || !op->engine) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "Invalid operation handle");
    }
    return op->engine->poll_events(
        from_seq, max_events, out_events_json, out_next_seq, out_eof, err
    );
}

wp_status_t wp_operation_wait_events(
    wp_operation_t *op,
    uint64_t from_seq,
    uint32_t max_events,
    int64_t timeout_ms,
    wp_cancel_token_t *waiter_cancel,
    wp_owned_str_t *out_events_json,
    uint64_t *out_next_seq,
    uint8_t *out_eof,
    wp_error_t *err
) {
    if (op == nullptr || !op->engine) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "Invalid operation handle");
    }
    return op->engine->wait_events(
        from_seq, max_events, timeout_ms, waiter_cancel, out_events_json, out_next_seq, out_eof, err
    );
}

wp_status_t wp_operation_ack_events(
    wp_operation_t *op,
    uint64_t observer_id,
    uint64_t acked_seq
) {
    if (op == nullptr || !op->engine) return WP_ERR_INVALID_ARG;
    return op->engine->ack_events(observer_id, acked_seq);
}

wp_status_t wp_operation_wait_stage(
    wp_operation_t *op,
    wp_operation_state_t target_state,
    int64_t timeout_ms,
    wp_cancel_token_t *waiter_cancel,
    wp_operation_state_t *out_state,
    wp_error_t *err
) {
    if (op == nullptr || !op->engine) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "Invalid operation handle");
    }
    return op->engine->wait_stage(target_state, timeout_ms, waiter_cancel, out_state, err);
}

wp_status_t wp_operation_subscribe_notify(
    wp_operation_t *op,
    wp_operation_notify_cb cb,
    void *userdata,
    uint64_t *out_sub_id,
    wp_error_t *err
) {
    if (op == nullptr || !op->engine) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "Invalid operation handle");
    }
    return op->engine->subscribe_notify(cb, userdata, out_sub_id, err);
}

void wp_operation_unsubscribe_notify(wp_operation_t *op, uint64_t sub_id) {
    if (op == nullptr || !op->engine) return;
    op->engine->unsubscribe_notify(sub_id);
}

wp_status_t wp_operation_snapshot_response(
    const wp_operation_t *op,
    wp_owned_str_t *out_response_json,
    wp_error_t *err
) {
    if (op == nullptr || !op->engine) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "Invalid operation handle");
    }
    return op->engine->snapshot_response(out_response_json, err);
}

void wp_operation_destroy(wp_operation_t *op) {
    if (op == nullptr) return;
    if (op->engine) {
        op->engine->clear_owner_handle();
    }
    wp::core::Allocator alloc = op->allocator;
    op->~wp_operation();
    alloc.deallocate(op);
}

}  // extern "C"
