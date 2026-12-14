#ifndef WEBAIPROVIDER_CORE_CONCURRENCY_LATEST_COORDINATOR_HPP
#define WEBAIPROVIDER_CORE_CONCURRENCY_LATEST_COORDINATOR_HPP

#include <cstdint>
#include <memory>
#include <mutex>
#include <unordered_map>

#include "core/concurrency/cancel_token.hpp"

namespace wp::core::concurrency {

template <typename Key>
class LatestTaskCoordinator {
public:
    struct Lease {
        uint64_t generation = 0;
        std::shared_ptr<CancelTokenState> token;
    };

    Lease start(const Key &key) {
        std::shared_ptr<CancelTokenState> superseded;
        Lease lease;
        {
            std::lock_guard<std::mutex> lock(mu_);
            uint64_t next_gen = ++next_generation_;
            auto it = active_.find(key);
            if (it != active_.end()) {
                superseded = std::move(it->second.token);
                it->second.generation = next_gen;
                lease.token = CancelTokenState::create();
                it->second.token = lease.token;
            } else {
                lease.token = CancelTokenState::create();
                active_.emplace(key, Lease{next_gen, lease.token});
            }
            lease.generation = next_gen;
        }
        if (superseded) {
            superseded->cancel();
        }
        return lease;
    }

    [[nodiscard]] bool is_current(const Key &key, uint64_t generation) const {
        std::lock_guard<std::mutex> lock(mu_);
        auto it = active_.find(key);
        return it != active_.end() && it->second.generation == generation;
    }

    void finish(const Key &key, uint64_t generation) {
        std::lock_guard<std::mutex> lock(mu_);
        auto it = active_.find(key);
        if (it != active_.end() && it->second.generation == generation) {
            active_.erase(it);
        }
    }

    void cancel_key(const Key &key) {
        std::shared_ptr<CancelTokenState> tok;
        {
            std::lock_guard<std::mutex> lock(mu_);
            auto it = active_.find(key);
            if (it != active_.end()) {
                tok = std::move(it->second.token);
                active_.erase(it);
            }
        }
        if (tok) {
            tok->cancel();
        }
    }

    [[nodiscard]] size_t active_count() const {
        std::lock_guard<std::mutex> lock(mu_);
        return active_.size();
    }

private:
    mutable std::mutex mu_;
    uint64_t next_generation_ = 0;
    std::unordered_map<Key, Lease> active_;
};

}  // namespace wp::core::concurrency

#endif  // WEBAIPROVIDER_CORE_CONCURRENCY_LATEST_COORDINATOR_HPP
