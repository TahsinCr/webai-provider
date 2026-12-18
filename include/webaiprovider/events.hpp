#ifndef WEBAIPROVIDER_EVENTS_HPP
#define WEBAIPROVIDER_EVENTS_HPP

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace wp {

enum class ErrorPolicy {
    Isolate = 0,
    Raise = 1,
};

struct EventEnvelope {
    std::string event;
    std::string source;
    std::string correlation_id;
    std::string account_id;
    std::string resource_id;
    std::uint64_t sequence = 0;
    std::string payload_json;
    std::int64_t timestamp_ms = 0;
    std::map<std::string, std::string> metadata;
};

struct EventFilter {
    std::string event;
    std::string source;
    std::string resource_id;
    std::function<bool(const EventEnvelope &)> predicate;

    [[nodiscard]] bool matches(const EventEnvelope &envelope) const {
        if (!event.empty() && event != "*") {
            if (event.back() == '*') {
                std::string_view prefix(event.data(), event.size() - 1);
                if (!std::string_view(envelope.event).starts_with(prefix)) {
                    return false;
                }
            } else if (envelope.event != event) {
                return false;
            }
        }
        if (!source.empty() && envelope.source != source) {
            return false;
        }
        if (!resource_id.empty() && envelope.resource_id != resource_id) {
            return false;
        }
        if (predicate && !predicate(envelope)) {
            return false;
        }
        return true;
    }
};

namespace detail {

struct EventSubscriberEntry {
    std::uint64_t id = 0;
    bool once = false;
    EventFilter filter;
    std::function<void(const EventEnvelope &)> handler;
};

struct EventBusState {
    explicit EventBusState(ErrorPolicy p) : policy(p) {}

    ErrorPolicy policy = ErrorPolicy::Isolate;
    mutable std::mutex mu;
    bool closed = false;
    std::uint64_t next_id = 1;
    std::atomic<std::uint64_t> next_sequence{1};
    std::vector<EventSubscriberEntry> subscribers;
    std::function<void(const EventEnvelope &, std::exception_ptr)> error_handler;

    bool remove_subscriber(std::uint64_t sub_id) noexcept {
        std::lock_guard<std::mutex> lock(mu);
        for (auto it = subscribers.begin(); it != subscribers.end(); ++it) {
            if (it->id == sub_id) {
                subscribers.erase(it);
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] bool has_subscriber(std::uint64_t sub_id) const noexcept {
        std::lock_guard<std::mutex> lock(mu);
        if (closed) {
            return false;
        }
        for (const auto &entry : subscribers) {
            if (entry.id == sub_id) {
                return true;
            }
        }
        return false;
    }
};

}  // namespace detail

class Subscription {
public:
    Subscription() = default;
    Subscription(std::weak_ptr<detail::EventBusState> state, std::uint64_t sub_id) noexcept
        : state_(std::move(state)), id_(sub_id) {}

    void unsubscribe() noexcept {
        if (id_ == 0) {
            return;
        }
        if (auto st = state_.lock()) {
            st->remove_subscriber(id_);
        }
    }

    [[nodiscard]] bool active() const noexcept {
        if (id_ == 0) {
            return false;
        }
        auto st = state_.lock();
        return st != nullptr && st->has_subscriber(id_);
    }

    [[nodiscard]] std::uint64_t id() const noexcept { return id_; }

private:
    std::weak_ptr<detail::EventBusState> state_;
    std::uint64_t id_ = 0;
};

class ScopedSubscription {
public:
    ScopedSubscription() = default;
    explicit ScopedSubscription(Subscription sub) noexcept : sub_(std::move(sub)) {}
    ~ScopedSubscription() { reset(); }

    ScopedSubscription(const ScopedSubscription &) = delete;
    ScopedSubscription &operator=(const ScopedSubscription &) = delete;

    ScopedSubscription(ScopedSubscription &&other) noexcept
        : sub_(std::exchange(other.sub_, Subscription{})) {}

    ScopedSubscription &operator=(ScopedSubscription &&other) noexcept {
        if (this != &other) {
            reset();
            sub_ = std::exchange(other.sub_, Subscription{});
        }
        return *this;
    }

    void reset() noexcept {
        sub_.unsubscribe();
        sub_ = Subscription{};
    }

    [[nodiscard]] bool active() const noexcept { return sub_.active(); }
    [[nodiscard]] std::uint64_t id() const noexcept { return sub_.id(); }
    [[nodiscard]] const Subscription &get() const noexcept { return sub_; }

private:
    Subscription sub_;
};

class EventBus {
public:
    using Handler = std::function<void(const EventEnvelope &)>;
    using ErrorHandler = std::function<void(const EventEnvelope &, std::exception_ptr)>;

    explicit EventBus(ErrorPolicy policy = ErrorPolicy::Isolate)
        : state_(std::make_shared<detail::EventBusState>(policy)) {}

    EventBus(const EventBus &) = delete;
    EventBus &operator=(const EventBus &) = delete;
    EventBus(EventBus &&) noexcept = default;
    EventBus &operator=(EventBus &&) noexcept = default;
    ~EventBus() = default;

    Subscription subscribe(Handler handler, EventFilter filter = {}) {
        return add_subscription(std::move(handler), std::move(filter), false);
    }

    Subscription subscribe(std::string_view event_pattern, Handler handler) {
        EventFilter filter;
        filter.event.assign(event_pattern);
        return add_subscription(std::move(handler), std::move(filter), false);
    }

    Subscription once(Handler handler, EventFilter filter = {}) {
        return add_subscription(std::move(handler), std::move(filter), true);
    }

    Subscription once(std::string_view event_pattern, Handler handler) {
        EventFilter filter;
        filter.event.assign(event_pattern);
        return add_subscription(std::move(handler), std::move(filter), true);
    }

    std::size_t publish(const EventEnvelope &envelope) {
        if (!state_) {
            return 0;
        }
        std::vector<Handler> matched;
        ErrorHandler on_error;
        ErrorPolicy policy = ErrorPolicy::Isolate;
        {
            std::lock_guard<std::mutex> lock(state_->mu);
            if (state_->closed) {
                return 0;
            }
            policy = state_->policy;
            on_error = state_->error_handler;

            std::vector<detail::EventSubscriberEntry> remaining;
            remaining.reserve(state_->subscribers.size());
            for (auto &entry : state_->subscribers) {
                if (!entry.handler) {
                    continue;
                }
                bool hit = false;
                if (entry.filter.matches(envelope)) {
                    hit = true;
                    matched.push_back(entry.handler);
                }
                if (!(hit && entry.once)) {
                    remaining.push_back(std::move(entry));
                }
            }
            state_->subscribers = std::move(remaining);
        }

        std::size_t delivered = 0;
        for (const auto &fn : matched) {
            try {
                fn(envelope);
                ++delivered;
            } catch (...) {
                if (policy == ErrorPolicy::Raise) {
                    throw;
                }
                ++delivered;
                if (on_error) {
                    try {
                        on_error(envelope, std::current_exception());
                    } catch (...) {
                    }
                }
            }
        }
        return delivered;
    }

    EventEnvelope make_envelope(
        std::string event,
        std::string source = {},
        std::string account_id = {},
        std::string resource_id = {},
        std::string correlation_id = {},
        std::string payload_json = {}
    ) {
        EventEnvelope env;
        env.event = std::move(event);
        env.source = std::move(source);
        env.account_id = std::move(account_id);
        env.resource_id = std::move(resource_id);
        env.correlation_id = std::move(correlation_id);
        env.payload_json = std::move(payload_json);
        env.sequence = state_ ? state_->next_sequence.fetch_add(1, std::memory_order_relaxed) : 0;
        auto now = std::chrono::time_point_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now()
        );
        env.timestamp_ms = now.time_since_epoch().count();
        return env;
    }

    void set_error_handler(ErrorHandler handler) {
        if (!state_) {
            return;
        }
        std::lock_guard<std::mutex> lock(state_->mu);
        state_->error_handler = std::move(handler);
    }

    void clear() {
        if (!state_) {
            return;
        }
        std::lock_guard<std::mutex> lock(state_->mu);
        state_->subscribers.clear();
    }

    void close() {
        if (!state_) {
            return;
        }
        std::lock_guard<std::mutex> lock(state_->mu);
        state_->closed = true;
        state_->subscribers.clear();
        state_->error_handler = nullptr;
    }

    [[nodiscard]] bool is_closed() const {
        if (!state_) {
            return true;
        }
        std::lock_guard<std::mutex> lock(state_->mu);
        return state_->closed;
    }

    [[nodiscard]] std::size_t subscriber_count() const {
        if (!state_) {
            return 0;
        }
        std::lock_guard<std::mutex> lock(state_->mu);
        return state_->subscribers.size();
    }

private:
    Subscription add_subscription(Handler handler, EventFilter filter, bool once_flag) {
        if (!state_ || !handler) {
            return Subscription{};
        }
        std::lock_guard<std::mutex> lock(state_->mu);
        if (state_->closed) {
            return Subscription{};
        }
        std::uint64_t sub_id = state_->next_id++;
        detail::EventSubscriberEntry entry;
        entry.id = sub_id;
        entry.once = once_flag;
        entry.filter = std::move(filter);
        entry.handler = std::move(handler);
        state_->subscribers.push_back(std::move(entry));
        return Subscription(state_, sub_id);
    }

    std::shared_ptr<detail::EventBusState> state_;
};

}  // namespace wp

#endif /* WEBAIPROVIDER_EVENTS_HPP */
