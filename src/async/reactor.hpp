#ifndef WEBAIPROVIDER_CORE_ASYNC_REACTOR_HPP
#define WEBAIPROVIDER_CORE_ASYNC_REACTOR_HPP

#include <curl/curl.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "async/task.hpp"
#include "concurrency/cancel_token.hpp"
#include "memory.hpp"
#include "webaiprovider/reactor.h"

namespace wp::core::async {

class Reactor;

struct EasyHandleRef {
    std::atomic<bool> active{false};
    CURL *easy = nullptr;
    Reactor *reactor = nullptr;
};

struct RawSocketWait {
    wp_socket_t sock = WP_INVALID_SOCKET;
    void *socket_userdata = nullptr;
    std::function<void(uint32_t ready_mask)> on_read;
    std::function<void(uint32_t ready_mask)> on_write;

    [[nodiscard]] uint32_t combined_mask() const noexcept {
        uint32_t m = WP_POLL_NONE;
        if (on_read) m |= WP_POLL_READ;
        if (on_write) m |= WP_POLL_WRITE;
        return m;
    }
};

struct SoftwareTimer {
    uint64_t id = 0;
    std::chrono::steady_clock::time_point deadline;
    std::function<void()> on_fire;
};

struct ReactorInbox {
    std::mutex mu;
    std::condition_variable cv;
    bool alive = true;
    bool stopping = false;
    CURLM *multi = nullptr;
    bool has_vtable = false;
    wp_reactor_vtable_t vtable{};
    std::vector<std::function<void()>> queue;

    void post(std::function<void()> fn);
};

class Reactor {
public:
    enum class Mode {
        External,
        Shared,
        Blocking
    };

    static wp_status_t create_external(
        const wp_reactor_vtable_t &vtable,
        std::unique_ptr<Reactor> &out,
        wp_error_t *err
    );

    static wp_status_t create_shared(
        std::unique_ptr<Reactor> &out,
        wp_error_t *err
    );

    // Caller-thread synchronous pump (0 background threads).
    explicit Reactor(CURLM *borrowed_multi = nullptr);
    ~Reactor();

    Reactor(const Reactor &) = delete;
    Reactor &operator=(const Reactor &) = delete;

    [[nodiscard]] Mode mode() const noexcept { return mode_; }
    [[nodiscard]] bool is_blocking() const noexcept { return mode_ == Mode::Blocking; }

    void post(std::function<void()> fn);
    [[nodiscard]] std::shared_ptr<ReactorInbox> inbox() const noexcept { return inbox_; }

    // Host event-loop hooks for Mode::External.
    wp_status_t on_socket(wp_socket_t sock, uint32_t events_mask, wp_error_t *err);
    wp_status_t on_timer(wp_error_t *err);
    wp_status_t drain_wakeups(wp_error_t *err);

    // Synchronous caller-thread driver for Mode::Blocking.
    void pump_until_done(const bool &done_flag);

    // Coroutine primitives executed inside Reactor context.
    Task<CURLcode> perform_easy(
        CURL *easy,
        std::shared_ptr<concurrency::CancelTokenState> cancel,
        std::shared_ptr<EasyHandleRef> prealloc_ref = nullptr,
        bool keep_attached_on_ok = false
    );

    void release_kept_easy(CURL *easy, bool cleanup_easy);

    Task<uint32_t> wait_socket(
        wp_socket_t sock,
        uint32_t events_mask,
        std::chrono::steady_clock::time_point deadline,
        std::shared_ptr<concurrency::CancelTokenState> cancel
    );

    Task<bool> sleep_for(
        std::chrono::milliseconds delay,
        std::shared_ptr<concurrency::CancelTokenState> cancel
    );

    void kick_after_unpause(CURL *easy);

    Task<bool> offload_cpu_raw(
        std::function<void()> work,
        std::shared_ptr<concurrency::CancelTokenState> cancel
    );

private:
    struct ActiveEasy {
        std::function<void(CURLcode)> on_done;
        std::shared_ptr<EasyHandleRef> ref;
        bool keep_attached_on_ok = false;
    };

    struct SocketEntry {
        void *userdata = nullptr;
        uint32_t mask = WP_POLL_NONE;
    };

    Reactor(Mode mode, CURLM *multi, bool owns_multi, wp_reactor_vtable_t vtable);

    static int curl_socket_cb(CURL *easy, curl_socket_t s, int what, void *userp, void *socketp);
    static int curl_timer_cb(CURLM *multi, long timeout_ms, void *userp);

    int handle_curl_socket(curl_socket_t s, int what);
    int handle_curl_timer(long timeout_ms);
    void sync_external_timer();

    void drain_posted();
    void drain_curl_completions();
    void fire_due_timers();
    void clear_pending_on_shutdown();

    uint64_t add_sw_timer(
        std::chrono::steady_clock::time_point deadline,
        std::function<void()> on_fire
    );
    void cancel_sw_timer(uint64_t timer_id);

    void set_raw_socket(
        wp_socket_t sock,
        uint32_t events_mask,
        std::function<void(uint32_t)> on_ready
    );
    void remove_raw_socket(
        wp_socket_t sock,
        uint32_t events_mask = (WP_POLL_READ | WP_POLL_WRITE)
    );
    void dispatch_raw_socket(wp_socket_t sock, uint32_t ready);

    void shared_thread_main();

    Mode mode_;
    CURLM *multi_ = nullptr;
    bool owns_multi_ = false;
    wp_reactor_vtable_t vtable_{};
    bool has_vtable_ = false;

    std::shared_ptr<ReactorInbox> inbox_;

    std::unordered_map<CURL *, ActiveEasy> active_transfers_;
    std::unordered_set<CURL *> kept_easies_;
    std::unordered_map<wp_socket_t, SocketEntry> curl_sockets_;
    std::unordered_map<wp_socket_t, RawSocketWait> raw_sockets_;
    std::vector<SoftwareTimer> sw_timers_;
    uint64_t next_timer_id_ = 1;

    bool has_curl_deadline_ = false;
    std::chrono::steady_clock::time_point curl_deadline_{};
    bool last_armed_valid_ = false;
    int64_t last_armed_ms_ = -1;

    std::atomic<bool> stopping_{false};
    std::thread shared_thread_;
};

// Free helper launching Task<T> onto Reactor without leaking unstarted coroutines.
template <typename T, typename Fn>
void spawn_task(Reactor &reactor, Task<T> task, Fn &&on_done) {
    auto runner = detail::make_detached_runner(
        &reactor,
        std::move(task),
        std::forward<Fn>(on_done)
    );
    runner.handle.promise().reactor = &reactor;
    struct Guard {
        std::coroutine_handle<detail::DetachedRunner::promise_type> h = nullptr;
        Guard() = default;
        explicit Guard(std::coroutine_handle<detail::DetachedRunner::promise_type> handle)
            : h(handle) {}
        Guard(const Guard &) = delete;
        Guard &operator=(const Guard &) = delete;
        ~Guard() {
            if (h) h.destroy();
        }
    };
    auto g = std::make_shared<Guard>(runner.handle);
    reactor.post([g]() {
        if (g->h) {
            auto h = std::exchange(g->h, nullptr);
            h.resume();
        }
    });
}

template <typename Fn>
void spawn_task(Reactor &reactor, Task<void> task, Fn &&on_done) {
    auto runner = detail::make_detached_runner<void>(
        &reactor,
        std::move(task),
        std::forward<Fn>(on_done)
    );
    runner.handle.promise().reactor = &reactor;
    struct Guard {
        std::coroutine_handle<detail::DetachedRunner::promise_type> h = nullptr;
        Guard() = default;
        explicit Guard(std::coroutine_handle<detail::DetachedRunner::promise_type> handle)
            : h(handle) {}
        Guard(const Guard &) = delete;
        Guard &operator=(const Guard &) = delete;
        ~Guard() {
            if (h) h.destroy();
        }
    };
    auto g = std::make_shared<Guard>(runner.handle);
    reactor.post([g]() {
        if (g->h) {
            auto h = std::exchange(g->h, nullptr);
            h.resume();
        }
    });
}

// Synchronous caller-thread driver (0 background threads).
template <typename T>
T drive_blocking(Task<T> task, CURLM *optional_multi = nullptr) {
    Reactor reactor(optional_multi);
    std::optional<T> val;
    std::exception_ptr ex;
    bool done = false;
    auto runner = detail::make_blocking_runner<T>(std::move(task), &val, &ex, &done);
    runner.handle.promise().reactor = &reactor;
    runner.handle.resume();
    if (!done) {
        reactor.pump_until_done(done);
    }
    if (ex) {
        std::rethrow_exception(ex);
    }
    return std::move(*val);
}

inline void drive_blocking(Task<void> task, CURLM *optional_multi = nullptr) {
    Reactor reactor(optional_multi);
    std::exception_ptr ex;
    bool done = false;
    auto runner = detail::make_blocking_runner_void(std::move(task), &ex, &done);
    runner.handle.promise().reactor = &reactor;
    runner.handle.resume();
    if (!done) {
        reactor.pump_until_done(done);
    }
    if (ex) {
        std::rethrow_exception(ex);
    }
}

template <typename Fn>
auto offload_cpu(
    Reactor &reactor,
    Fn fn,
    std::shared_ptr<concurrency::CancelTokenState> cancel = nullptr
) -> Task<std::invoke_result_t<Fn>> {
    using R = std::invoke_result_t<Fn>;
    if constexpr (std::is_void_v<R>) {
        auto f = std::make_shared<Fn>(std::move(fn));
        (void)co_await reactor.offload_cpu_raw([f]() { (*f)(); }, std::move(cancel));
        co_return;
    } else {
        struct Box {
            Fn fn;
            std::optional<R> result;
            explicit Box(Fn f) : fn(std::move(f)) {}
        };
        auto box = std::make_shared<Box>(std::move(fn));
        bool ok = co_await reactor.offload_cpu_raw(
            [box]() { box->result.emplace(box->fn()); }, std::move(cancel)
        );
        if (!ok && !box->result.has_value()) {
            box->result.emplace();
        }
        co_return std::move(*box->result);
    }
}

}  // namespace wp::core::async

struct wp_reactor {
    wp::core::Allocator allocator;
    std::unique_ptr<wp::core::async::Reactor> impl;
};

#endif  // WEBAIPROVIDER_CORE_ASYNC_REACTOR_HPP
