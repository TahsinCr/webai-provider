#ifndef WEBAIPROVIDER_CORE_OPERATION_HPP
#define WEBAIPROVIDER_CORE_OPERATION_HPP

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "concurrency/cancel_token.hpp"
#include "memory.hpp"
#include "transport/curl_transport.hpp"
#include "webaiprovider/operation.h"
#include "webaiprovider/webaiprovider.h"

namespace wp::core {

struct OwnedAttachment {
    std::string path;
    std::string name;
    std::string mime_type;
    std::vector<uint8_t> data;
};

struct OwnedSendOptions {
    std::string chat_id;
    std::string prompt;
    std::string model;
    std::string effort;
    wp_tool_kind_t tool = WP_TOOL_NONE;
    uint32_t tool_timeout_ms = 0;
    uint8_t temporary = 0;
    wp_message_action_t action = WP_ACTION_SEND;
    std::string target_message_id;
    std::vector<OwnedAttachment> attachments;
    std::string project_id;
    std::shared_ptr<concurrency::CancelTokenState> send_cancel;

    wp_status_t assign_from_c(const wp_chat_send_options_t &src, wp_error_t *err);
};

struct StoredStreamEvent {
    uint64_t seq = 0;
    wp_stream_event_kind_t kind = WP_EVENT_OUTPUT_DELTA;
    wp_operation_state_t operation_state = WP_OP_STREAMING;
    std::string part_id;
    std::string text;
    std::string metadata_json;
    wp_research_status_t research_status = WP_RESEARCH_PLANNING;
};

struct AssembledPart {
    std::string id;
    std::string channel;  // "thinking" or "output"
    std::string text;
    bool finalized = false;
};

struct OwnedErrorSnapshot {
    wp_status_t status = WP_OK;
    uint32_t http_status = 0;
    int64_t retry_after_ms = -1;
    wp_tristate_t message_submitted = WP_TRISTATE_UNKNOWN;
    uint32_t capability = 0;
    uint8_t fatal = 1;
    std::string code;
    std::string provider;
    std::string message;
};

class OperationEngine : public std::enable_shared_from_this<OperationEngine> {
public:
    static wp_status_t create(
        wp_client_t *client,
        const wp_chat_send_options_t *send_opts,
        const wp_operation_options_t *op_opts,
        std::shared_ptr<OperationEngine> &out,
        wp_error_t *err
    );

    ~OperationEngine();

    OperationEngine(const OperationEngine &) = delete;
    OperationEngine &operator=(const OperationEngine &) = delete;

    void set_owner_handle(wp_operation_t *op);
    void clear_owner_handle();

    void attach_backpressure(std::shared_ptr<transport::BackpressureController> bp);

    wp_status_t set_send_options(const wp_chat_send_options_t *send_opts, wp_error_t *err);
    wp_status_t begin_prepare(wp_error_t *err);
    wp_status_t fail_prepare(wp_status_t status, wp_str_view_t message, wp_error_t *err);
    wp_status_t start(wp_reactor_t *reactor, wp_error_t *err);
    wp_status_t run_blocking(wp_error_t *err);

    wp_status_t push_event(
        const wp_stream_event_t *event,
        uint8_t *out_should_pause,
        wp_error_t *err
    );
    void finish(
        wp_status_t final_status,
        const wp_error_t *final_err,
        const wp_timing_snapshot_t *timing
    );
    void cancel();

    [[nodiscard]] wp_operation_state_t state() const;
    [[nodiscard]] bool is_done() const;
    wp_status_t copy_error(wp_error_t *out_err) const;
    wp_status_t copy_timing(wp_timing_snapshot_t *out_timing) const;

    wp_status_t register_observer(uint64_t *out_observer_id, wp_error_t *err);
    void unregister_observer(uint64_t observer_id);

    wp_status_t poll_events(
        uint64_t from_seq,
        uint32_t max_events,
        wp_owned_str_t *out_events_json,
        uint64_t *out_next_seq,
        uint8_t *out_eof,
        wp_error_t *err
    );
    wp_status_t wait_events(
        uint64_t from_seq,
        uint32_t max_events,
        int64_t timeout_ms,
        wp_cancel_token_t *waiter_cancel,
        wp_owned_str_t *out_events_json,
        uint64_t *out_next_seq,
        uint8_t *out_eof,
        wp_error_t *err
    );
    wp_status_t ack_events(uint64_t observer_id, uint64_t acked_seq);

    wp_status_t wait_stage(
        wp_operation_state_t target_state,
        int64_t timeout_ms,
        wp_cancel_token_t *waiter_cancel,
        wp_operation_state_t *out_state,
        wp_error_t *err
    );

    wp_status_t subscribe_notify(
        wp_operation_notify_cb cb,
        void *userdata,
        uint64_t *out_sub_id,
        wp_error_t *err
    );
    void unsubscribe_notify(uint64_t sub_id);

    wp_status_t snapshot_response(wp_owned_str_t *out_response_json, wp_error_t *err) const;

private:
    struct NotifySub {
        uint64_t id = 0;
        wp_operation_notify_cb cb = nullptr;
        void *userdata = nullptr;
    };

    OperationEngine(
        wp_client_t *client,
        OwnedSendOptions send_opts,
        uint32_t high_watermark,
        uint32_t low_watermark,
        bool replay_enabled,
        std::shared_ptr<concurrency::CancelTokenState> op_cancel
    );

    void install_cancel_hook();
    void update_assembly_locked(const StoredStreamEvent &ev);
    void recompute_backpressure_locked(
        bool allow_pause,
        std::shared_ptr<transport::BackpressureController> &bp_to_resume,
        bool &out_paused_now
    );
    void prune_events_if_unbuffered_locked();
    void collect_subscribers_locked(
        wp_operation_t *&out_handle,
        wp_operation_state_t &out_state,
        uint64_t &out_seq,
        std::vector<NotifySub> &out_subs
    ) const;
    void dispatch_subscribers(
        wp_operation_t *handle,
        wp_operation_state_t st,
        uint64_t seq,
        const std::vector<NotifySub> &subs
    ) const;
    static void record_error_locked(
        OwnedErrorSnapshot &dst,
        wp_status_t status,
        const wp_error_t *src,
        std::string_view fallback_msg
    );

    wp_client_t *client_ = nullptr;
    uint32_t high_watermark_ = 64;
    uint32_t low_watermark_ = 16;
    bool replay_enabled_ = true;

    mutable std::mutex mu_;
    std::condition_variable cv_;

    wp_operation_t *owner_handle_ = nullptr;
    wp_operation_state_t state_ = WP_OP_PENDING;
    OwnedSendOptions send_opts_;
    std::shared_ptr<concurrency::CancelTokenState> op_cancel_;
    uint64_t cancel_sub_id_ = 0;
    std::shared_ptr<transport::BackpressureController> bp_;
    bool backpressure_paused_ = false;

    uint64_t next_seq_ = 1;
    std::deque<StoredStreamEvent> events_;
    std::unordered_map<uint64_t, uint64_t> observers_;
    uint64_t next_observer_id_ = 1;

    uint64_t next_sub_id_ = 1;
    std::vector<NotifySub> subscribers_;
    struct ActiveNotify {
        uint64_t id;
        std::thread::id thread;
        ActiveNotify *next;
    };
    mutable ActiveNotify *active_notify_ = nullptr;
    void wait_for_notify(std::unique_lock<std::mutex> &lock, uint64_t id);
    mutable std::condition_variable notify_cv_;

    std::vector<AssembledPart> parts_;
    std::string conversation_id_;
    std::string message_id_;
    wp_research_status_t research_status_ = WP_RESEARCH_PLANNING;
    std::string research_plan_id_;

    OwnedErrorSnapshot error_;
    bool has_error_ = false;
    wp_timing_snapshot_t timing_{};
};

}  // namespace wp::core

struct wp_operation {
    wp::core::Allocator allocator;
    std::shared_ptr<wp::core::OperationEngine> engine;
};

#endif  // WEBAIPROVIDER_CORE_OPERATION_HPP
