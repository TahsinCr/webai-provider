#include "async/reactor.hpp"

#include <algorithm>
#include <condition_variable>
#include <cstring>
#include <utility>

#include "error.hpp"
#include "handles.hpp"
#include "transport/curl_transport.hpp"

namespace wp::core::async {

namespace {

uint32_t curl_what_to_wp_events(int what) noexcept {
    switch (what) {
        case CURL_POLL_IN:
            return WP_POLL_READ;
        case CURL_POLL_OUT:
            return WP_POLL_WRITE;
        case CURL_POLL_INOUT:
            return WP_POLL_READ | WP_POLL_WRITE;
        default:
            return WP_POLL_NONE;
    }
}

int wp_events_to_curl_cselect(uint32_t mask) noexcept {
    int cselect = 0;
    if (mask & WP_POLL_READ) cselect |= CURL_CSELECT_IN;
    if (mask & WP_POLL_WRITE) cselect |= CURL_CSELECT_OUT;
    if (mask & WP_POLL_ERROR) cselect |= CURL_CSELECT_ERR;
    return cselect;
}

struct EasyAwaitState {
    bool settled = false;
    CURLcode result = CURLE_OK;
    CURL *easy = nullptr;
    Reactor *reactor = nullptr;
    std::shared_ptr<EasyHandleRef> ref;
    std::shared_ptr<concurrency::CancelTokenState> cancel;
    uint64_t cancel_sub_id = 0;
    std::coroutine_handle<> waiter;
};

struct SocketAwaitState {
    bool settled = false;
    uint32_t ready_mask = 0;
    wp_socket_t sock = WP_INVALID_SOCKET;
    uint64_t timer_id = 0;
    Reactor *reactor = nullptr;
    std::shared_ptr<concurrency::CancelTokenState> cancel;
    uint64_t cancel_sub_id = 0;
    std::coroutine_handle<> waiter;
};

struct SleepAwaitState {
    bool settled = false;
    bool completed = false;
    uint64_t timer_id = 0;
    Reactor *reactor = nullptr;
    std::shared_ptr<concurrency::CancelTokenState> cancel;
    uint64_t cancel_sub_id = 0;
    std::coroutine_handle<> waiter;
};

struct CpuAwaitState {
    bool settled = false;
    bool completed = false;
    std::coroutine_handle<> waiter;
    std::shared_ptr<concurrency::CancelTokenState> cancel;
    uint64_t cancel_sub_id = 0;
};

class CpuWorkerPool {
public:
    static CpuWorkerPool &instance() {
        static CpuWorkerPool pool;
        return pool;
    }

    ~CpuWorkerPool() {
        {
            std::lock_guard<std::mutex> lock(mu_);
            stopping_ = true;
        }
        cv_.notify_all();
        for (auto &t : threads_) {
            if (t.joinable()) t.join();
        }
    }

    void enqueue(std::function<void()> fn) {
        {
            std::lock_guard<std::mutex> lock(mu_);
            if (stopping_) return;
            tasks_.push_back(std::move(fn));
            if (threads_.size() < 2) {
                threads_.emplace_back([this]() { run(); });
            }
        }
        cv_.notify_one();
    }

private:
    CpuWorkerPool() = default;

    void run() {
        for (;;) {
            std::function<void()> job;
            {
                std::unique_lock<std::mutex> lock(mu_);
                cv_.wait(lock, [this]() { return stopping_ || !tasks_.empty(); });
                if (stopping_ && tasks_.empty()) break;
                job = std::move(tasks_.front());
                tasks_.pop_front();
            }
            if (job) job();
        }
    }

    std::mutex mu_;
    std::condition_variable cv_;
    bool stopping_ = false;
    std::deque<std::function<void()>> tasks_;
    std::vector<std::thread> threads_;
};

}  // namespace

void ReactorInbox::post(std::function<void()> fn) {
    bool wake_vtable = false;
    CURLM *wake_multi = nullptr;
    wp_reactor_vtable_t vt{};
    {
        std::lock_guard<std::mutex> lock(mu);
        if (!alive) return;
        queue.push_back(std::move(fn));
        if (has_vtable && vtable.wakeup != nullptr) {
            wake_vtable = true;
            vt = vtable;
        } else if (multi != nullptr) {
            wake_multi = multi;
        }
    }
    if (wake_vtable) {
        vt.wakeup(vt.ctx);
    } else if (wake_multi != nullptr) {
        cv.notify_one();
#if LIBCURL_VERSION_NUM >= 0x074400
        curl_multi_wakeup(wake_multi);
#endif
    }
}

wp_status_t Reactor::create_external(
    const wp_reactor_vtable_t &vtable,
    std::unique_ptr<Reactor> &out,
    wp_error_t *err
) {
    wp::core::transport::ensure_curl_global_init();
    if (vtable.watch_socket == nullptr || vtable.set_timer == nullptr) {
        return set_error(
            err, WP_ERR_INVALID_ARG, "wp_reactor_vtable_t requires watch_socket and set_timer"
        );
    }
    CURLM *multi = curl_multi_init();
    if (multi == nullptr) {
        return set_error(err, WP_ERR_OUT_OF_MEMORY, "Failed to create curl multi handle");
    }
    out = std::unique_ptr<Reactor>(new Reactor(Mode::External, multi, true, vtable));
    return WP_OK;
}

wp_status_t Reactor::create_shared(
    std::unique_ptr<Reactor> &out,
    wp_error_t *err
) {
    wp::core::transport::ensure_curl_global_init();
    CURLM *multi = curl_multi_init();
    if (multi == nullptr) {
        return set_error(err, WP_ERR_OUT_OF_MEMORY, "Failed to create curl multi handle");
    }
    out = std::unique_ptr<Reactor>(new Reactor(Mode::Shared, multi, true, wp_reactor_vtable_t{}));
    out->shared_thread_ = std::thread([r = out.get()]() { r->shared_thread_main(); });
    return WP_OK;
}

Reactor::Reactor(CURLM *borrowed_multi)
    : mode_(Mode::Blocking),
      multi_(borrowed_multi ? borrowed_multi : curl_multi_init()),
      owns_multi_(borrowed_multi == nullptr),
      inbox_(std::make_shared<ReactorInbox>()) {
    wp::core::transport::ensure_curl_global_init();
    inbox_->multi = multi_;
}

Reactor::Reactor(Mode mode, CURLM *multi, bool owns_multi, wp_reactor_vtable_t vtable)
    : mode_(mode),
      multi_(multi),
      owns_multi_(owns_multi),
      vtable_(vtable),
      has_vtable_(mode == Mode::External),
      inbox_(std::make_shared<ReactorInbox>()) {
    if (mode == Mode::External) {
        inbox_->has_vtable = true;
        inbox_->vtable = vtable_;
        curl_multi_setopt(multi_, CURLMOPT_SOCKETFUNCTION, &Reactor::curl_socket_cb);
        curl_multi_setopt(multi_, CURLMOPT_SOCKETDATA, this);
        curl_multi_setopt(multi_, CURLMOPT_TIMERFUNCTION, &Reactor::curl_timer_cb);
        curl_multi_setopt(multi_, CURLMOPT_TIMERDATA, this);
    } else if (mode == Mode::Shared) {
        inbox_->multi = multi_;
    }
}

Reactor::~Reactor() {
    if (mode_ == Mode::Shared) {
        stopping_.store(true, std::memory_order_release);
        {
            std::lock_guard<std::mutex> lock(inbox_->mu);
            inbox_->stopping = true;
        }
        inbox_->cv.notify_all();
#if LIBCURL_VERSION_NUM >= 0x074400
        if (multi_ != nullptr) {
            curl_multi_wakeup(multi_);
        }
#endif
        if (shared_thread_.joinable()) {
            shared_thread_.join();
        }
    }

    {
        std::lock_guard<std::mutex> lock(inbox_->mu);
        inbox_->alive = false;
        inbox_->multi = nullptr;
        inbox_->has_vtable = false;
        inbox_->queue.clear();
    }

    clear_pending_on_shutdown();

    if (mode_ == Mode::External && multi_ != nullptr) {
        curl_multi_setopt(multi_, CURLMOPT_SOCKETFUNCTION, nullptr);
        curl_multi_setopt(multi_, CURLMOPT_SOCKETDATA, nullptr);
        curl_multi_setopt(multi_, CURLMOPT_TIMERFUNCTION, nullptr);
        curl_multi_setopt(multi_, CURLMOPT_TIMERDATA, nullptr);
        if (has_vtable_ && vtable_.destroy_ctx != nullptr) {
            vtable_.destroy_ctx(vtable_.ctx);
        }
    }

    if (owns_multi_ && multi_ != nullptr) {
        curl_multi_cleanup(multi_);
        multi_ = nullptr;
    }
}

void Reactor::clear_pending_on_shutdown() {
    auto transfers = std::move(active_transfers_);
    active_transfers_.clear();
    for (auto &[easy, active] : transfers) {
        if (multi_ != nullptr && easy != nullptr) {
            curl_multi_remove_handle(multi_, easy);
        }
        if (active.ref) {
            active.ref->active.store(false, std::memory_order_release);
            active.ref->reactor = nullptr;
        }
        if (active.on_done) {
            active.on_done(CURLE_ABORTED_BY_CALLBACK);
        }
    }

    auto raw = std::move(raw_sockets_);
    raw_sockets_.clear();
    for (auto &[sock, w] : raw) {
        if (mode_ == Mode::External && has_vtable_) {
            (void)vtable_.watch_socket(vtable_.ctx, sock, WP_POLL_NONE, &w.socket_userdata, nullptr);
        }
        if (w.on_read) w.on_read(WP_POLL_NONE);
        if (w.on_write) w.on_write(WP_POLL_NONE);
    }

    if (mode_ == Mode::External && has_vtable_) {
        for (auto &[sock, entry] : curl_sockets_) {
            if (entry.mask != WP_POLL_NONE) {
                (void)vtable_.watch_socket(vtable_.ctx, sock, WP_POLL_NONE, &entry.userdata, nullptr);
            }
        }
        (void)vtable_.set_timer(vtable_.ctx, -1, nullptr);
    }
    curl_sockets_.clear();

    if (owns_multi_ && multi_ != nullptr) {
        for (CURL *kept : kept_easies_) {
            if (kept != nullptr) {
                curl_multi_remove_handle(multi_, kept);
            }
        }
        kept_easies_.clear();
    }

    auto timers = std::move(sw_timers_);
    sw_timers_.clear();
    for (auto &t : timers) {
        if (t.on_fire) t.on_fire();
    }
}

void Reactor::post(std::function<void()> fn) {
    inbox_->post(std::move(fn));
}

int Reactor::curl_socket_cb(CURL *, curl_socket_t s, int what, void *userp, void *) {
    return static_cast<Reactor *>(userp)->handle_curl_socket(s, what);
}

int Reactor::curl_timer_cb(CURLM *, long timeout_ms, void *userp) {
    return static_cast<Reactor *>(userp)->handle_curl_timer(timeout_ms);
}

int Reactor::handle_curl_socket(curl_socket_t s, int what) {
    const wp_socket_t wsock = static_cast<wp_socket_t>(s);
    if (what == CURL_POLL_REMOVE) {
        auto it = curl_sockets_.find(wsock);
        if (it != curl_sockets_.end()) {
            void *ud = it->second.userdata;
            curl_sockets_.erase(it);
            wp_error_t local{};
            wp_error_init(&local);
            (void)vtable_.watch_socket(vtable_.ctx, wsock, WP_POLL_NONE, &ud, &local);
            wp_error_reset(&local);
        }
        return 0;
    }

    uint32_t mask = curl_what_to_wp_events(what);
    auto &entry = curl_sockets_[wsock];
    if (entry.mask != mask) {
        entry.mask = mask;
        wp_error_t local{};
        wp_error_init(&local);
        wp_status_t rc = vtable_.watch_socket(vtable_.ctx, wsock, mask, &entry.userdata, &local);
        wp_error_reset(&local);
        if (rc != WP_OK) return -1;
    }
    return 0;
}

int Reactor::handle_curl_timer(long timeout_ms) {
    if (timeout_ms < 0) {
        has_curl_deadline_ = false;
        curl_deadline_ = {};
    } else {
        has_curl_deadline_ = true;
        curl_deadline_ = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    }
    return 0;
}

void Reactor::sync_external_timer() {
    if (mode_ != Mode::External || !has_vtable_) return;

    bool have_deadline = has_curl_deadline_;
    std::chrono::steady_clock::time_point earliest = curl_deadline_;
    for (const auto &t : sw_timers_) {
        if (!have_deadline || t.deadline < earliest) {
            earliest = t.deadline;
            have_deadline = true;
        }
    }

    int64_t next_ms = -1;
    if (have_deadline) {
        auto now = std::chrono::steady_clock::now();
        if (earliest <= now) {
            next_ms = 0;
        } else {
            next_ms = std::chrono::ceil<std::chrono::milliseconds>(earliest - now).count();
        }
    }

    if (!last_armed_valid_ || last_armed_ms_ != next_ms || next_ms == 0) {
        last_armed_valid_ = true;
        last_armed_ms_ = next_ms;
        wp_error_t local{};
        wp_error_init(&local);
        (void)vtable_.set_timer(vtable_.ctx, next_ms, &local);
        wp_error_reset(&local);
    }
}

void Reactor::drain_posted() {
    std::vector<std::function<void()>> work;
    {
        std::lock_guard<std::mutex> lock(inbox_->mu);
        work.swap(inbox_->queue);
    }
    for (auto &fn : work) {
        if (fn) fn();
    }
}

void Reactor::drain_curl_completions() {
    if (multi_ == nullptr) return;
    int msgs_left = 0;
    while (CURLMsg *msg = curl_multi_info_read(multi_, &msgs_left)) {
        if (msg->msg != CURLMSG_DONE) continue;
        CURL *easy = msg->easy_handle;
        CURLcode result = msg->data.result;
        auto it = active_transfers_.find(easy);
        if (it == active_transfers_.end()) {
            curl_multi_remove_handle(multi_, easy);
            continue;
        }
        ActiveEasy active = std::move(it->second);
        active_transfers_.erase(it);
        if (active.keep_attached_on_ok && result == CURLE_OK) {
            kept_easies_.insert(easy);
        } else {
            curl_multi_remove_handle(multi_, easy);
        }
        if (active.ref) {
            active.ref->active.store(false, std::memory_order_release);
            active.ref->reactor = nullptr;
        }
        if (active.on_done) {
            active.on_done(result);
        }
    }
}

void Reactor::fire_due_timers() {
    if (sw_timers_.empty()) return;
    const auto now = std::chrono::steady_clock::now();
    std::vector<SoftwareTimer> ready;
    auto it = sw_timers_.begin();
    while (it != sw_timers_.end()) {
        if (it->deadline <= now) {
            ready.push_back(std::move(*it));
            it = sw_timers_.erase(it);
        } else {
            ++it;
        }
    }
    for (auto &t : ready) {
        if (t.on_fire) t.on_fire();
    }
}

wp_status_t Reactor::on_socket(wp_socket_t sock, uint32_t events_mask, wp_error_t *err) {
    if (mode_ != Mode::External) {
        return set_error(err, WP_ERR_INVALID_STATE, "wp_reactor_on_socket requires an external reactor");
    }

    const bool had_raw = raw_sockets_.contains(sock);
    if (had_raw) {
        dispatch_raw_socket(sock, events_mask);
    }

    if (!had_raw || curl_sockets_.contains(sock)) {
        int running = 0;
        CURLMcode mc = curl_multi_socket_action(
            multi_,
            static_cast<curl_socket_t>(sock),
            wp_events_to_curl_cselect(events_mask),
            &running
        );
        if (mc != CURLM_OK) {
            return set_error(err, WP_ERR_PROVIDER, curl_multi_strerror(mc));
        }
        drain_curl_completions();
    }

    drain_posted();
    fire_due_timers();
    drain_curl_completions();
    sync_external_timer();
    return WP_OK;
}

wp_status_t Reactor::on_timer(wp_error_t *err) {
    if (mode_ != Mode::External) {
        return set_error(err, WP_ERR_INVALID_STATE, "wp_reactor_on_timer requires an external reactor");
    }

    last_armed_valid_ = false;
    fire_due_timers();

    int running = 0;
    CURLMcode mc = curl_multi_socket_action(multi_, CURL_SOCKET_TIMEOUT, 0, &running);
    if (mc != CURLM_OK) {
        return set_error(err, WP_ERR_PROVIDER, curl_multi_strerror(mc));
    }
    drain_curl_completions();
    drain_posted();
    fire_due_timers();
    drain_curl_completions();
    sync_external_timer();
    return WP_OK;
}

wp_status_t Reactor::drain_wakeups(wp_error_t *err) {
    if (mode_ != Mode::External) {
        return set_error(err, WP_ERR_INVALID_STATE, "wp_reactor_drain_wakeups requires an external reactor");
    }

    drain_posted();
    fire_due_timers();
    drain_curl_completions();
    sync_external_timer();
    return WP_OK;
}

uint64_t Reactor::add_sw_timer(
    std::chrono::steady_clock::time_point deadline,
    std::function<void()> on_fire
) {
    uint64_t id = next_timer_id_++;
    sw_timers_.push_back(SoftwareTimer{id, deadline, std::move(on_fire)});
    if (mode_ == Mode::External) {
        sync_external_timer();
    }
    return id;
}

void Reactor::cancel_sw_timer(uint64_t timer_id) {
    if (timer_id == 0) return;
    for (auto it = sw_timers_.begin(); it != sw_timers_.end(); ++it) {
        if (it->id == timer_id) {
            sw_timers_.erase(it);
            break;
        }
    }
    if (mode_ == Mode::External) {
        sync_external_timer();
    }
}

void Reactor::set_raw_socket(
    wp_socket_t sock,
    uint32_t events_mask,
    std::function<void(uint32_t)> on_ready
) {
    auto &slot = raw_sockets_[sock];
    slot.sock = sock;
    if (events_mask & WP_POLL_READ) {
        slot.on_read = on_ready;
    }
    if (events_mask & WP_POLL_WRITE) {
        slot.on_write = std::move(on_ready);
    }
    const uint32_t mask = slot.combined_mask();
    if (mode_ == Mode::External && has_vtable_) {
        wp_error_t local{};
        wp_error_init(&local);
        (void)vtable_.watch_socket(vtable_.ctx, sock, mask, &slot.socket_userdata, &local);
        wp_error_reset(&local);
    }
}

void Reactor::remove_raw_socket(wp_socket_t sock, uint32_t events_mask) {
    auto it = raw_sockets_.find(sock);
    if (it == raw_sockets_.end()) return;
    if (events_mask & WP_POLL_READ) it->second.on_read = nullptr;
    if (events_mask & WP_POLL_WRITE) it->second.on_write = nullptr;
    const uint32_t rem_mask = it->second.combined_mask();
    void *ud = it->second.socket_userdata;
    if (rem_mask == WP_POLL_NONE) {
        raw_sockets_.erase(it);
    }
    if (mode_ == Mode::External && has_vtable_) {
        wp_error_t local{};
        wp_error_init(&local);
        (void)vtable_.watch_socket(vtable_.ctx, sock, rem_mask, &ud, &local);
        wp_error_reset(&local);
        if (rem_mask != WP_POLL_NONE) {
            if (auto after = raw_sockets_.find(sock); after != raw_sockets_.end()) {
                after->second.socket_userdata = ud;
            }
        }
    }
}

void Reactor::dispatch_raw_socket(wp_socket_t sock, uint32_t ready) {
    auto it = raw_sockets_.find(sock);
    if (it == raw_sockets_.end()) return;
    std::function<void(uint32_t)> rcb;
    std::function<void(uint32_t)> wcb;
    const bool is_err = (ready & WP_POLL_ERROR) != 0;
    if ((ready & WP_POLL_READ) != 0 || is_err) {
        rcb = std::move(it->second.on_read);
        it->second.on_read = nullptr;
    }
    if ((ready & WP_POLL_WRITE) != 0 || is_err) {
        wcb = std::move(it->second.on_write);
        it->second.on_write = nullptr;
    }
    const uint32_t rem_mask = it->second.combined_mask();
    void *ud = it->second.socket_userdata;
    if (rem_mask == WP_POLL_NONE) {
        raw_sockets_.erase(it);
    }
    if (mode_ == Mode::External && has_vtable_) {
        wp_error_t local{};
        wp_error_init(&local);
        (void)vtable_.watch_socket(vtable_.ctx, sock, rem_mask, &ud, &local);
        wp_error_reset(&local);
        if (rem_mask != WP_POLL_NONE) {
            if (auto after = raw_sockets_.find(sock); after != raw_sockets_.end()) {
                after->second.socket_userdata = ud;
            }
        }
    }
    if (rcb) rcb(ready);
    if (wcb) wcb(ready);
}

void Reactor::kick_after_unpause(CURL *) {
    if (mode_ == Mode::External) {
        int running = 0;
        curl_multi_socket_action(multi_, CURL_SOCKET_TIMEOUT, 0, &running);
        drain_curl_completions();
        sync_external_timer();
    } else if (mode_ == Mode::Shared) {
#if LIBCURL_VERSION_NUM >= 0x074400
        if (multi_ != nullptr) curl_multi_wakeup(multi_);
#endif
    }
}

void Reactor::pump_until_done(const bool &done_flag) {
    std::vector<struct curl_waitfd> extra_fds;
    while (!done_flag) {
        drain_posted();
        if (done_flag) break;

        if (!active_transfers_.empty()) {
            int running = 0;
            CURLMcode mc = curl_multi_perform(multi_, &running);
            if (mc != CURLM_OK) {
                clear_pending_on_shutdown();
                break;
            }
            drain_curl_completions();
            if (done_flag) break;
        }

        fire_due_timers();
        if (done_flag) break;

        {
            std::lock_guard<std::mutex> lock(inbox_->mu);
            if (!inbox_->queue.empty()) continue;
        }

        int wait_ms = 50;
        if (!active_transfers_.empty()) {
            long curl_ms = -1;
            if (curl_multi_timeout(multi_, &curl_ms) == CURLM_OK && curl_ms >= 0) {
                wait_ms = static_cast<int>(std::min<long>(curl_ms, 50));
            }
        }
        if (!sw_timers_.empty()) {
            auto now = std::chrono::steady_clock::now();
            auto earliest = sw_timers_.front().deadline;
            for (const auto &t : sw_timers_) {
                if (t.deadline < earliest) earliest = t.deadline;
            }
            if (earliest <= now) {
                wait_ms = 0;
            } else {
                auto ms = std::chrono::ceil<std::chrono::milliseconds>(earliest - now).count();
                wait_ms = static_cast<int>(std::min<int64_t>(wait_ms, ms));
            }
        }

        if (wait_ms > 0 || !raw_sockets_.empty()) {
            extra_fds.clear();
            extra_fds.reserve(raw_sockets_.size());
            for (const auto &[sock, w] : raw_sockets_) {
                const uint32_t m = w.combined_mask();
                struct curl_waitfd wf{};
                wf.fd = static_cast<curl_socket_t>(sock);
                if (m & WP_POLL_READ) wf.events |= CURL_WAIT_POLLIN;
                if (m & WP_POLL_WRITE) wf.events |= CURL_WAIT_POLLOUT;
                wf.events |= CURL_WAIT_POLLPRI;
                extra_fds.push_back(wf);
            }
#if LIBCURL_VERSION_NUM >= 0x074200
            curl_multi_poll(
                multi_,
                extra_fds.empty() ? nullptr : extra_fds.data(),
                static_cast<unsigned int>(extra_fds.size()),
                wait_ms,
                nullptr
            );
#else
            int numfds = 0;
            curl_multi_wait(
                multi_,
                extra_fds.empty() ? nullptr : extra_fds.data(),
                static_cast<unsigned int>(extra_fds.size()),
                wait_ms,
                &numfds
            );
            if (numfds == 0 && wait_ms > 0) {
                std::this_thread::sleep_for(std::chrono::milliseconds(std::min(wait_ms, 5)));
            }
#endif
            for (const auto &wf : extra_fds) {
                if (wf.revents == 0) continue;
                wp_socket_t wsock = static_cast<wp_socket_t>(wf.fd);
                uint32_t ready = WP_POLL_NONE;
                if (wf.revents & CURL_WAIT_POLLIN) ready |= WP_POLL_READ;
                if (wf.revents & CURL_WAIT_POLLOUT) ready |= WP_POLL_WRITE;
                if (wf.revents & CURL_WAIT_POLLPRI) ready |= WP_POLL_ERROR;
                if (ready == WP_POLL_NONE) ready = WP_POLL_ERROR;
                dispatch_raw_socket(wsock, ready);
            }
        }
    }
}

void Reactor::shared_thread_main() {
    std::vector<struct curl_waitfd> extra_fds;
    while (!stopping_.load(std::memory_order_acquire)) {
        drain_posted();
        if (stopping_.load(std::memory_order_acquire)) break;

        if (!active_transfers_.empty()) {
            int running = 0;
            if (curl_multi_perform(multi_, &running) == CURLM_OK) {
                drain_curl_completions();
            }
        }

        fire_due_timers();
        if (stopping_.load(std::memory_order_acquire)) break;

        if (active_transfers_.empty() && raw_sockets_.empty()) {
            std::unique_lock<std::mutex> lock(inbox_->mu);
            if (!inbox_->queue.empty() || inbox_->stopping ||
                stopping_.load(std::memory_order_acquire)) {
                continue;
            }
            if (sw_timers_.empty()) {
                inbox_->cv.wait(lock, [&]() {
                    return !inbox_->queue.empty() || inbox_->stopping ||
                           stopping_.load(std::memory_order_acquire);
                });
            } else {
                auto earliest = sw_timers_.front().deadline;
                for (const auto &t : sw_timers_) {
                    if (t.deadline < earliest) earliest = t.deadline;
                }
                if (earliest <= std::chrono::steady_clock::now()) continue;
                inbox_->cv.wait_until(lock, earliest, [&]() {
                    return !inbox_->queue.empty() || inbox_->stopping ||
                           stopping_.load(std::memory_order_acquire);
                });
            }
            continue;
        }

        {
            std::lock_guard<std::mutex> lock(inbox_->mu);
            if (!inbox_->queue.empty()) continue;
        }

        int wait_ms = 250;
        if (!active_transfers_.empty()) {
            long curl_ms = -1;
            if (curl_multi_timeout(multi_, &curl_ms) == CURLM_OK && curl_ms >= 0) {
                wait_ms = static_cast<int>(std::min<long>(curl_ms, 250));
            }
        }
        if (!sw_timers_.empty()) {
            auto now = std::chrono::steady_clock::now();
            auto earliest = sw_timers_.front().deadline;
            for (const auto &t : sw_timers_) {
                if (t.deadline < earliest) earliest = t.deadline;
            }
            if (earliest <= now) {
                wait_ms = 0;
            } else {
                auto ms = std::chrono::ceil<std::chrono::milliseconds>(earliest - now).count();
                wait_ms = static_cast<int>(std::min<int64_t>(wait_ms, ms));
            }
        }

        extra_fds.clear();
        extra_fds.reserve(raw_sockets_.size());
        for (const auto &[sock, w] : raw_sockets_) {
            const uint32_t m = w.combined_mask();
            struct curl_waitfd wf{};
            wf.fd = static_cast<curl_socket_t>(sock);
            if (m & WP_POLL_READ) wf.events |= CURL_WAIT_POLLIN;
            if (m & WP_POLL_WRITE) wf.events |= CURL_WAIT_POLLOUT;
            wf.events |= CURL_WAIT_POLLPRI;
            extra_fds.push_back(wf);
        }

#if LIBCURL_VERSION_NUM >= 0x074200
        curl_multi_poll(
            multi_,
            extra_fds.empty() ? nullptr : extra_fds.data(),
            static_cast<unsigned int>(extra_fds.size()),
            wait_ms,
            nullptr
        );
#else
        int numfds = 0;
        curl_multi_wait(
            multi_,
            extra_fds.empty() ? nullptr : extra_fds.data(),
            static_cast<unsigned int>(extra_fds.size()),
            wait_ms,
            &numfds
        );
        if (numfds == 0 && wait_ms > 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(std::min(wait_ms, 5)));
        }
#endif
        for (const auto &wf : extra_fds) {
            if (wf.revents == 0) continue;
            wp_socket_t wsock = static_cast<wp_socket_t>(wf.fd);
            uint32_t ready = WP_POLL_NONE;
            if (wf.revents & CURL_WAIT_POLLIN) ready |= WP_POLL_READ;
            if (wf.revents & CURL_WAIT_POLLOUT) ready |= WP_POLL_WRITE;
            if (wf.revents & CURL_WAIT_POLLPRI) ready |= WP_POLL_ERROR;
            if (ready == WP_POLL_NONE) ready = WP_POLL_ERROR;
            dispatch_raw_socket(wsock, ready);
        }
    }
}

Task<CURLcode> Reactor::perform_easy(
    CURL *easy,
    std::shared_ptr<concurrency::CancelTokenState> cancel,
    std::shared_ptr<EasyHandleRef> prealloc_ref,
    bool keep_attached_on_ok
) {
    if (cancel && cancel->is_cancelled()) {
        co_return CURLE_ABORTED_BY_CALLBACK;
    }

    auto state = std::make_shared<EasyAwaitState>();
    state->easy = easy;
    state->reactor = this;
    state->cancel = std::move(cancel);
    state->ref = prealloc_ref ? std::move(prealloc_ref) : std::make_shared<EasyHandleRef>();
    state->ref->easy = easy;
    state->ref->reactor = this;

    struct Awaiter {
        std::shared_ptr<EasyAwaitState> st;
        bool keep_attached_on_ok;

        bool await_ready() const noexcept { return false; }

        bool await_suspend(std::coroutine_handle<> h) {
            Reactor *r = st->reactor;
            st->waiter = h;

            if (st->cancel && st->cancel->is_cancelled()) {
                st->settled = true;
                st->result = CURLE_ABORTED_BY_CALLBACK;
                return false;
            }

            auto ref = st->ref;
            ActiveEasy ae;
            ae.ref = ref;
            ae.keep_attached_on_ok = keep_attached_on_ok;
            ae.on_done = [st = st](CURLcode rc) {
                if (st->cancel && st->cancel_sub_id != 0) {
                    st->cancel->unsubscribe(st->cancel_sub_id);
                    st->cancel_sub_id = 0;
                }
                if (st->settled) return;
                st->settled = true;
                st->result = rc;
                if (st->waiter) {
                    auto w = std::exchange(st->waiter, nullptr);
                    w.resume();
                }
            };

            r->active_transfers_[st->easy] = std::move(ae);
            if (curl_multi_add_handle(r->multi_, st->easy) != CURLM_OK) {
                r->active_transfers_.erase(st->easy);
                st->settled = true;
                st->result = CURLE_FAILED_INIT;
                return false;
            }
            ref->active.store(true, std::memory_order_release);

            if (st->cancel) {
                std::weak_ptr<ReactorInbox> inbox_weak = r->inbox();
                st->cancel_sub_id = st->cancel->subscribe([inbox_weak, st = st]() {
                    auto inbox = inbox_weak.lock();
                    if (!inbox) return;
                    inbox->post([st]() {
                        if (st->settled) return;
                        st->settled = true;
                        st->result = CURLE_ABORTED_BY_CALLBACK;
                        Reactor *reactor = st->reactor;
                        auto it = reactor->active_transfers_.find(st->easy);
                        if (it != reactor->active_transfers_.end()) {
                            reactor->active_transfers_.erase(it);
                            curl_multi_remove_handle(reactor->multi_, st->easy);
                        }
                        if (st->ref) {
                            st->ref->active.store(false, std::memory_order_release);
                            st->ref->reactor = nullptr;
                        }
                        if (st->waiter) {
                            auto w = std::exchange(st->waiter, nullptr);
                            w.resume();
                        }
                    });
                });

                if (st->cancel->is_cancelled() && !st->settled) {
                    st->cancel->unsubscribe(st->cancel_sub_id);
                    st->cancel_sub_id = 0;
                    st->settled = true;
                    st->result = CURLE_ABORTED_BY_CALLBACK;
                    r->active_transfers_.erase(st->easy);
                    curl_multi_remove_handle(r->multi_, st->easy);
                    ref->active.store(false, std::memory_order_release);
                    ref->reactor = nullptr;
                    return false;
                }
            }

            if (r->mode_ == Mode::External) {
                r->sync_external_timer();
            }
            return true;
        }

        CURLcode await_resume() const noexcept { return st->result; }
    };

    co_return co_await Awaiter{std::move(state), keep_attached_on_ok};
}

void Reactor::release_kept_easy(CURL *easy, bool cleanup_easy) {
    if (easy == nullptr) return;
    if (mode_ == Mode::Shared && shared_thread_.joinable() &&
        std::this_thread::get_id() != shared_thread_.get_id()) {
        struct SyncDone {
            std::mutex mu;
            std::condition_variable cv;
            bool done = false;
        };
        auto sync = std::make_shared<SyncDone>();
        bool alive = false;
        {
            std::lock_guard<std::mutex> lock(inbox_->mu);
            alive = inbox_->alive;
            if (alive) {
                inbox_->queue.push_back([this, easy, cleanup_easy, sync]() {
                    kept_easies_.erase(easy);
                    if (multi_ != nullptr) {
                        curl_multi_remove_handle(multi_, easy);
                    }
                    if (cleanup_easy) {
                        curl_easy_cleanup(easy);
                    }
                    std::lock_guard<std::mutex> slock(sync->mu);
                    sync->done = true;
                    sync->cv.notify_one();
                });
            }
        }
        if (alive) {
            inbox_->cv.notify_one();
#if LIBCURL_VERSION_NUM >= 0x074400
            if (multi_ != nullptr) curl_multi_wakeup(multi_);
#endif
            std::unique_lock<std::mutex> slock(sync->mu);
            sync->cv.wait(slock, [&]() { return sync->done; });
            return;
        }
    }

    kept_easies_.erase(easy);
    if (multi_ != nullptr) {
        curl_multi_remove_handle(multi_, easy);
    }
    if (cleanup_easy) {
        curl_easy_cleanup(easy);
    }
}

Task<uint32_t> Reactor::wait_socket(
    wp_socket_t sock,
    uint32_t events_mask,
    std::chrono::steady_clock::time_point deadline,
    std::shared_ptr<concurrency::CancelTokenState> cancel
) {
    if (sock == WP_INVALID_SOCKET || (cancel && cancel->is_cancelled())) {
        co_return 0u;
    }

    auto state = std::make_shared<SocketAwaitState>();
    state->sock = sock;
    state->reactor = this;
    state->cancel = std::move(cancel);

    struct Awaiter {
        std::shared_ptr<SocketAwaitState> st;
        uint32_t events_mask;
        std::chrono::steady_clock::time_point deadline;

        bool await_ready() const noexcept { return false; }

        bool await_suspend(std::coroutine_handle<> h) {
            Reactor *r = st->reactor;
            st->waiter = h;

            if (st->cancel && st->cancel->is_cancelled()) {
                st->settled = true;
                return false;
            }
            if (deadline <= std::chrono::steady_clock::now()) {
                st->settled = true;
                return false;
            }

            const uint32_t mask = events_mask;
            auto cleanup_others = [st = st, r, mask]() {
                if (st->timer_id != 0) {
                    r->cancel_sw_timer(st->timer_id);
                    st->timer_id = 0;
                }
                if (st->cancel && st->cancel_sub_id != 0) {
                    st->cancel->unsubscribe(st->cancel_sub_id);
                    st->cancel_sub_id = 0;
                }
                r->remove_raw_socket(st->sock, mask);
            };

            r->set_raw_socket(st->sock, events_mask, [st = st, cleanup_others](uint32_t ready) {
                if (st->settled) return;
                st->settled = true;
                st->ready_mask = ready;
                cleanup_others();
                if (st->waiter) {
                    auto w = std::exchange(st->waiter, nullptr);
                    w.resume();
                }
            });

            st->timer_id = r->add_sw_timer(deadline, [st = st, cleanup_others]() {
                if (st->settled) return;
                st->settled = true;
                st->ready_mask = 0;
                st->timer_id = 0;
                cleanup_others();
                if (st->waiter) {
                    auto w = std::exchange(st->waiter, nullptr);
                    w.resume();
                }
            });

            if (st->cancel) {
                std::weak_ptr<ReactorInbox> inbox_weak = r->inbox();
                st->cancel_sub_id = st->cancel->subscribe([inbox_weak, st = st, cleanup_others]() {
                    auto inbox = inbox_weak.lock();
                    if (!inbox) return;
                    inbox->post([st, cleanup_others]() {
                        if (st->settled) return;
                        st->settled = true;
                        st->ready_mask = 0;
                        cleanup_others();
                        if (st->waiter) {
                            auto w = std::exchange(st->waiter, nullptr);
                            w.resume();
                        }
                    });
                });

                if (st->cancel->is_cancelled() && !st->settled) {
                    st->settled = true;
                    cleanup_others();
                    return false;
                }
            }
            return true;
        }

        uint32_t await_resume() const noexcept { return st->ready_mask; }
    };

    co_return co_await Awaiter{std::move(state), events_mask, deadline};
}

Task<bool> Reactor::sleep_for(
    std::chrono::milliseconds delay,
    std::shared_ptr<concurrency::CancelTokenState> cancel
) {
    if (cancel && cancel->is_cancelled()) {
        co_return false;
    }
    if (delay.count() <= 0) {
        co_return true;
    }

    auto state = std::make_shared<SleepAwaitState>();
    state->reactor = this;
    state->cancel = std::move(cancel);

    struct Awaiter {
        std::shared_ptr<SleepAwaitState> st;
        std::chrono::milliseconds delay;

        bool await_ready() const noexcept { return false; }

        bool await_suspend(std::coroutine_handle<> h) {
            Reactor *r = st->reactor;
            st->waiter = h;

            if (st->cancel && st->cancel->is_cancelled()) {
                st->settled = true;
                return false;
            }

            const auto deadline = std::chrono::steady_clock::now() + delay;
            st->timer_id = r->add_sw_timer(deadline, [st = st]() {
                if (st->settled) return;
                st->settled = true;
                st->completed = true;
                st->timer_id = 0;
                if (st->cancel && st->cancel_sub_id != 0) {
                    st->cancel->unsubscribe(st->cancel_sub_id);
                    st->cancel_sub_id = 0;
                }
                if (st->waiter) {
                    auto w = std::exchange(st->waiter, nullptr);
                    w.resume();
                }
            });

            if (st->cancel) {
                std::weak_ptr<ReactorInbox> inbox_weak = r->inbox();
                st->cancel_sub_id = st->cancel->subscribe([inbox_weak, st = st]() {
                    auto inbox = inbox_weak.lock();
                    if (!inbox) return;
                    inbox->post([st]() {
                        if (st->settled) return;
                        st->settled = true;
                        st->completed = false;
                        if (st->timer_id != 0) {
                            st->reactor->cancel_sw_timer(st->timer_id);
                            st->timer_id = 0;
                        }
                        if (st->waiter) {
                            auto w = std::exchange(st->waiter, nullptr);
                            w.resume();
                        }
                    });
                });
                if (st->cancel->is_cancelled() && !st->settled) {
                    st->settled = true;
                    st->completed = false;
                    r->cancel_sw_timer(st->timer_id);
                    st->timer_id = 0;
                    st->cancel->unsubscribe(st->cancel_sub_id);
                    st->cancel_sub_id = 0;
                    return false;
                }
            }
            return true;
        }

        bool await_resume() const noexcept { return st->completed; }
    };

    co_return co_await Awaiter{std::move(state), delay};
}

Task<bool> Reactor::offload_cpu_raw(
    std::function<void()> work,
    std::shared_ptr<concurrency::CancelTokenState> cancel
) {
    if (cancel && cancel->is_cancelled()) {
        co_return false;
    }
    if (is_blocking()) {
        if (work) work();
        co_return true;
    }

    auto state = std::make_shared<CpuAwaitState>();
    state->cancel = std::move(cancel);

    struct Awaiter {
        Reactor *r;
        std::function<void()> work;
        std::shared_ptr<CpuAwaitState> st;

        bool await_ready() const noexcept { return false; }

        bool await_suspend(std::coroutine_handle<> h) {
            st->waiter = h;
            if (st->cancel && st->cancel->is_cancelled()) {
                st->settled = true;
                return false;
            }
            std::weak_ptr<ReactorInbox> inbox_weak = r->inbox();
            if (st->cancel) {
                st->cancel_sub_id = st->cancel->subscribe([inbox_weak, st = st]() {
                    auto inbox = inbox_weak.lock();
                    if (!inbox) return;
                    inbox->post([st]() {
                        if (st->settled) return;
                        st->settled = true;
                        st->completed = false;
                        if (st->waiter) {
                            auto w = std::exchange(st->waiter, nullptr);
                            w.resume();
                        }
                    });
                });
            }

            CpuWorkerPool::instance().enqueue([inbox_weak, work = std::move(work), st = st]() {
                if (st->cancel && st->cancel->is_cancelled()) return;
                if (work) work();
                auto inbox = inbox_weak.lock();
                if (!inbox) return;
                inbox->post([st]() {
                    if (st->cancel && st->cancel_sub_id != 0) {
                        st->cancel->unsubscribe(st->cancel_sub_id);
                        st->cancel_sub_id = 0;
                    }
                    if (st->settled) return;
                    st->settled = true;
                    st->completed = true;
                    if (st->waiter) {
                        auto w = std::exchange(st->waiter, nullptr);
                        w.resume();
                    }
                });
            });

            if (st->cancel && st->cancel->is_cancelled() && !st->settled) {
                st->settled = true;
                st->completed = false;
                if (st->cancel_sub_id != 0) {
                    st->cancel->unsubscribe(st->cancel_sub_id);
                    st->cancel_sub_id = 0;
                }
                return false;
            }
            return true;
        }

        bool await_resume() const noexcept { return st->completed; }
    };

    co_return co_await Awaiter{this, std::move(work), std::move(state)};
}

}  // namespace wp::core::async

extern "C" {

void wp_reactor_vtable_init(wp_reactor_vtable_t *vtable) {
    if (vtable == nullptr) return;
    std::memset(vtable, 0, sizeof(*vtable));
    vtable->struct_size = sizeof(wp_reactor_vtable_t);
}

wp_status_t wp_reactor_create_external(
    wp_runtime_t *runtime,
    const wp_reactor_vtable_t *vtable,
    wp_reactor_t **out_reactor,
    wp_error_t *err
) {
    if (out_reactor == nullptr || vtable == nullptr) {
        return wp::core::set_error(
            err, WP_ERR_INVALID_ARG, "vtable and out_reactor must not be null"
        );
    }
    *out_reactor = nullptr;
    if (vtable->struct_size != sizeof(wp_reactor_vtable_t)) {
        return wp::core::set_error(
            err, WP_ERR_ABI_MISMATCH, "wp_reactor_vtable_t struct_size mismatch"
        );
    }
    wp::core::Allocator alloc =
        runtime ? runtime->allocator : wp::core::Allocator::system();

    std::unique_ptr<wp::core::async::Reactor> impl;
    wp_status_t rc = wp::core::async::Reactor::create_external(*vtable, impl, err);
    if (rc != WP_OK) return rc;

    void *raw = alloc.allocate(sizeof(wp_reactor_t));
    if (raw == nullptr) {
        return wp::core::set_error(err, WP_ERR_OUT_OF_MEMORY, "Failed to allocate wp_reactor_t");
    }
    try {
        *out_reactor = new (raw) wp_reactor{alloc, std::move(impl)};
    } catch (...) {
        alloc.deallocate(raw);
        return wp::core::set_error(err, WP_ERR_OUT_OF_MEMORY, "Failed to construct wp_reactor_t");
    }
    return WP_OK;
}

wp_status_t wp_reactor_create_shared(
    wp_runtime_t *runtime,
    wp_reactor_t **out_reactor,
    wp_error_t *err
) {
    if (out_reactor == nullptr) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "out_reactor must not be null");
    }
    *out_reactor = nullptr;
    wp::core::Allocator alloc =
        runtime ? runtime->allocator : wp::core::Allocator::system();

    std::unique_ptr<wp::core::async::Reactor> impl;
    wp_status_t rc = wp::core::async::Reactor::create_shared(impl, err);
    if (rc != WP_OK) return rc;

    void *raw = alloc.allocate(sizeof(wp_reactor_t));
    if (raw == nullptr) {
        return wp::core::set_error(err, WP_ERR_OUT_OF_MEMORY, "Failed to allocate wp_reactor_t");
    }
    try {
        *out_reactor = new (raw) wp_reactor{alloc, std::move(impl)};
    } catch (...) {
        alloc.deallocate(raw);
        return wp::core::set_error(err, WP_ERR_OUT_OF_MEMORY, "Failed to construct wp_reactor_t");
    }
    return WP_OK;
}

wp_status_t wp_reactor_on_socket(
    wp_reactor_t *reactor,
    wp_socket_t sock,
    uint32_t events_mask,
    wp_error_t *err
) {
    if (reactor == nullptr || !reactor->impl) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "Invalid reactor handle");
    }
    return reactor->impl->on_socket(sock, events_mask, err);
}

wp_status_t wp_reactor_on_timer(wp_reactor_t *reactor, wp_error_t *err) {
    if (reactor == nullptr || !reactor->impl) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "Invalid reactor handle");
    }
    return reactor->impl->on_timer(err);
}

wp_status_t wp_reactor_drain_wakeups(wp_reactor_t *reactor, wp_error_t *err) {
    if (reactor == nullptr || !reactor->impl) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "Invalid reactor handle");
    }
    return reactor->impl->drain_wakeups(err);
}

void wp_reactor_destroy(wp_reactor_t *reactor) {
    if (reactor == nullptr) return;
    wp::core::Allocator alloc = reactor->allocator;
    reactor->~wp_reactor();
    alloc.deallocate(reactor);
}

}  // extern "C"
