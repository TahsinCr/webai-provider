#ifndef WEBAIPROVIDER_CORE_CONCURRENCY_SINGLE_FLIGHT_HPP
#define WEBAIPROVIDER_CORE_CONCURRENCY_SINGLE_FLIGHT_HPP

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <memory>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <utility>

#include "core/concurrency/cancel_token.hpp"

namespace wp::core::concurrency {

enum class FlightOutcome {
    COMPLETED = 0,
    CANCELLED = 1,
    FAILED = 2,
};

template <typename Key, typename Value>
class SingleFlight {
public:
    struct FlightResult {
        FlightOutcome outcome = FlightOutcome::COMPLETED;
        bool shared = false;
        std::optional<Value> value;
    };

    template <typename Fn>
    FlightResult execute(
        const Key &key,
        const std::shared_ptr<CancelTokenState> &waiter_cancel,
        Fn &&fn
    ) {
        if (waiter_cancel && waiter_cancel->is_cancelled()) {
            return FlightResult{FlightOutcome::CANCELLED, false, std::nullopt};
        }

        std::shared_ptr<InFlight> flight;
        bool is_leader = false;
        {
            std::lock_guard<std::mutex> lock(mu_);
            auto it = flights_.find(key);
            if (it == flights_.end()) {
                flight = std::make_shared<InFlight>();
                flight->shared_cancel = CancelTokenState::create();
                flight->active_waiters = 1;
                flights_.emplace(key, flight);
                is_leader = true;
            } else {
                flight = it->second;
                std::lock_guard<std::mutex> flock(flight->mu);
                ++flight->active_waiters;
            }
        }

        auto waiter_cancelled = std::make_shared<std::atomic<bool>>(false);
        uint64_t sub_id = 0;
        if (waiter_cancel) {
            std::weak_ptr<InFlight> weak_flight = flight;
            sub_id = waiter_cancel->subscribe([weak_flight, waiter_cancelled]() {
                if (waiter_cancelled->exchange(true, std::memory_order_acq_rel)) {
                    return;
                }
                if (auto f = weak_flight.lock()) {
                    bool cancel_shared = false;
                    {
                        std::lock_guard<std::mutex> flock(f->mu);
                        if (f->active_waiters > 0) {
                            --f->active_waiters;
                            if (!f->done && f->active_waiters == 0) {
                                cancel_shared = true;
                            }
                        }
                    }
                    if (cancel_shared) {
                        f->shared_cancel->cancel();
                    }
                    f->cv.notify_all();
                }
            });
        }

        if (is_leader) {
            run_leader(key, flight, std::forward<Fn>(fn));
            return await_flight(flight, waiter_cancel, waiter_cancelled, sub_id, /*shared=*/false);
        }
        return await_flight(flight, waiter_cancel, waiter_cancelled, sub_id, /*shared=*/true);
    }

    [[nodiscard]] size_t in_flight_count() const {
        std::lock_guard<std::mutex> lock(mu_);
        return flights_.size();
    }

private:
    struct InFlight {
        std::mutex mu;
        std::condition_variable cv;
        std::shared_ptr<CancelTokenState> shared_cancel;
        size_t active_waiters = 0;
        bool done = false;
        bool failed = false;
        bool cancelled = false;
        std::optional<Value> value;
    };

    template <typename Fn>
    void run_leader(
        const Key &key,
        const std::shared_ptr<InFlight> &flight,
        Fn &&fn
    ) {
        std::optional<Value> result;
        bool failed = false;
        bool cancelled = false;
        try {
            if (flight->shared_cancel->is_cancelled()) {
                cancelled = true;
            } else {
                result = fn(flight->shared_cancel);
                if (flight->shared_cancel->is_cancelled()) {
                    cancelled = true;
                } else if (!result.has_value()) {
                    failed = true;
                }
            }
        } catch (...) {
            failed = true;
        }

        {
            std::lock_guard<std::mutex> lock(mu_);
            auto it = flights_.find(key);
            if (it != flights_.end() && it->second.get() == flight.get()) {
                flights_.erase(it);
            }
        }
        {
            std::lock_guard<std::mutex> flock(flight->mu);
            flight->value = std::move(result);
            flight->failed = failed;
            flight->cancelled = cancelled;
            flight->done = true;
        }
        flight->cv.notify_all();
    }

    static FlightResult await_flight(
        const std::shared_ptr<InFlight> &flight,
        const std::shared_ptr<CancelTokenState> &waiter_cancel,
        const std::shared_ptr<std::atomic<bool>> &waiter_cancelled,
        uint64_t sub_id,
        bool shared
    ) {
        struct Unsub {
            std::shared_ptr<CancelTokenState> tok;
            uint64_t id;
            ~Unsub() {
                if (tok && id != 0) tok->unsubscribe(id);
            }
        } guard{waiter_cancel, sub_id};

        std::unique_lock<std::mutex> flock(flight->mu);
        flight->cv.wait(flock, [&]() {
            return flight->done || (waiter_cancel && waiter_cancel->is_cancelled());
        });

        bool caller_cancelled =
            waiter_cancelled->load(std::memory_order_acquire) ||
            (waiter_cancel && waiter_cancel->is_cancelled());
        if (caller_cancelled) {
            bool cancel_shared = false;
            if (!waiter_cancelled->exchange(true, std::memory_order_acq_rel)) {
                if (flight->active_waiters > 0) {
                    --flight->active_waiters;
                    if (!flight->done && flight->active_waiters == 0) {
                        cancel_shared = true;
                    }
                }
            }
            flock.unlock();
            if (cancel_shared) {
                flight->shared_cancel->cancel();
            }
            return FlightResult{FlightOutcome::CANCELLED, shared, std::nullopt};
        }

        if (flight->active_waiters > 0) {
            --flight->active_waiters;
        }
        if (flight->cancelled) {
            return FlightResult{FlightOutcome::CANCELLED, shared, std::nullopt};
        }
        if (flight->failed || !flight->value.has_value()) {
            return FlightResult{FlightOutcome::FAILED, shared, std::nullopt};
        }
        return FlightResult{FlightOutcome::COMPLETED, shared, flight->value};
    }

    mutable std::mutex mu_;
    std::unordered_map<Key, std::shared_ptr<InFlight>> flights_;
};

}  // namespace wp::core::concurrency

#endif  // WEBAIPROVIDER_CORE_CONCURRENCY_SINGLE_FLIGHT_HPP
