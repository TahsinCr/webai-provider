#ifndef WEBAIPROVIDER_CORE_CONCURRENCY_SINGLE_FLIGHT_HPP
#define WEBAIPROVIDER_CORE_CONCURRENCY_SINGLE_FLIGHT_HPP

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
            if (it != flights_.end()) {
                std::lock_guard<std::mutex> flock(it->second->mu);
                if (it->second->active_waiters != 0) {
                    flight = it->second;
                    ++flight->active_waiters;
                }
            }
            if (!flight) {
                flight = std::make_shared<InFlight>();
                flights_.insert_or_assign(key, flight);
                is_leader = true;
            }
        }

        uint64_t sub_id = 0;
        if (waiter_cancel) {
            std::weak_ptr<InFlight> weak_flight = flight;
            sub_id = waiter_cancel->subscribe([weak_flight]() {
                if (auto f = weak_flight.lock()) {
                    bool last;
                    {
                        std::lock_guard<std::mutex> lock(f->mu);
                        if (f->done) return;
                        last = --f->active_waiters == 0;
                    }
                    if (last) f->shared_cancel->cancel();
                    f->cv.notify_all();
                }
            });
        }

        if (is_leader) run_leader(key, flight, std::forward<Fn>(fn));
        return await_flight(flight, waiter_cancel, sub_id, !is_leader);
    }

    [[nodiscard]] size_t in_flight_count() const {
        std::lock_guard<std::mutex> lock(mu_);
        return flights_.size();
    }

private:
    struct InFlight {
        std::mutex mu;
        std::condition_variable cv;
        std::shared_ptr<CancelTokenState> shared_cancel = CancelTokenState::create();
        size_t active_waiters = 1;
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

        if (flight->cancelled || (waiter_cancel && waiter_cancel->is_cancelled())) {
            return FlightResult{FlightOutcome::CANCELLED, shared, std::nullopt};
        }
        if (flight->failed || !flight->value.has_value()) {
            return FlightResult{FlightOutcome::FAILED, shared, std::nullopt};
        }
        if (--flight->active_waiters == 0) {
            return FlightResult{FlightOutcome::COMPLETED, shared, std::move(flight->value)};
        }
        return FlightResult{FlightOutcome::COMPLETED, shared, flight->value};
    }

    mutable std::mutex mu_;
    std::unordered_map<Key, std::shared_ptr<InFlight>> flights_;
};

}  // namespace wp::core::concurrency

#endif  // WEBAIPROVIDER_CORE_CONCURRENCY_SINGLE_FLIGHT_HPP
