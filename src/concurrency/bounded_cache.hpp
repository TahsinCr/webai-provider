#ifndef WEBAIPROVIDER_CORE_CONCURRENCY_BOUNDED_CACHE_HPP
#define WEBAIPROVIDER_CORE_CONCURRENCY_BOUNDED_CACHE_HPP

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <list>
#include <mutex>
#include <optional>
#include <unordered_map>

namespace wp::core::concurrency {

template <typename Key, typename Value>
class BoundedCache {
public:
    using Clock = std::chrono::steady_clock;

    explicit BoundedCache(
        size_t max_entries = 128,
        size_t max_bytes = 64 * 1024,
        std::chrono::milliseconds ttl = std::chrono::seconds(300)
    )
        : max_entries_(max_entries == 0 ? 1 : max_entries),
          max_bytes_(max_bytes == 0 ? 1 : max_bytes),
          ttl_(ttl) {}

    std::optional<Value> get(const Key &key, Clock::time_point now = Clock::now()) {
        std::lock_guard<std::mutex> lock(mu_);
        auto it = index_.find(key);
        if (it == index_.end()) {
            return std::nullopt;
        }
        if (ttl_.count() > 0 && now >= it->second->expires_at) {
            erase_it(it);
            return std::nullopt;
        }
        order_.splice(order_.begin(), order_, it->second);
        return it->second->value;
    }

    void put(
        const Key &key,
        Value value,
        size_t size_bytes,
        Clock::time_point now = Clock::now()
    ) {
        if (size_bytes > max_bytes_) {
            invalidate(key);
            return;
        }
        std::lock_guard<std::mutex> lock(mu_);
        if (ttl_.count() > 0 && now >= next_expiry_) prune_expired_locked(now);
        const auto expiry = ttl_.count() > 0 ? now + ttl_ : Clock::time_point::max();
        next_expiry_ = std::min(next_expiry_, expiry);

        auto it = index_.find(key);
        if (it != index_.end()) {
            total_bytes_ -= it->second->size_bytes;
            it->second->value = std::move(value);
            it->second->size_bytes = size_bytes;
            it->second->expires_at = expiry;
            order_.splice(order_.begin(), order_, it->second);
        } else {
            order_.push_front(Entry{key, std::move(value), size_bytes, expiry});
            index_.emplace(order_.front().key, order_.begin());
        }

        while (order_.size() > max_entries_ || total_bytes_ > max_bytes_ - size_bytes) {
            const Key &victim = order_.back().key;
            total_bytes_ -= order_.back().size_bytes;
            index_.erase(victim);
            order_.pop_back();
        }
        total_bytes_ += size_bytes;
    }

    void invalidate(const Key &key) {
        std::lock_guard<std::mutex> lock(mu_);
        auto it = index_.find(key);
        if (it != index_.end()) {
            erase_it(it);
        }
    }

    void clear() {
        std::lock_guard<std::mutex> lock(mu_);
        order_.clear();
        index_.clear();
        total_bytes_ = 0;
        next_expiry_ = Clock::time_point::max();
    }

    [[nodiscard]] size_t size() const {
        std::lock_guard<std::mutex> lock(mu_);
        return order_.size();
    }

    [[nodiscard]] size_t bytes() const {
        std::lock_guard<std::mutex> lock(mu_);
        return total_bytes_;
    }

private:
    struct Entry {
        Key key;
        Value value;
        size_t size_bytes;
        Clock::time_point expires_at;
    };

    using ListIt = typename std::list<Entry>::iterator;

    void erase_it(typename std::unordered_map<Key, ListIt>::iterator it) {
        total_bytes_ -= it->second->size_bytes;
        order_.erase(it->second);
        index_.erase(it);
    }

    void prune_expired_locked(Clock::time_point now) {
        next_expiry_ = Clock::time_point::max();
        for (auto it = order_.begin(); it != order_.end();) {
            if (now >= it->expires_at) {
                total_bytes_ -= it->size_bytes;
                index_.erase(it->key);
                it = order_.erase(it);
            } else {
                next_expiry_ = std::min(next_expiry_, it->expires_at);
                ++it;
            }
        }
    }

    size_t max_entries_;
    size_t max_bytes_;
    std::chrono::milliseconds ttl_;
    mutable std::mutex mu_;
    std::list<Entry> order_;
    std::unordered_map<Key, ListIt> index_;
    size_t total_bytes_ = 0;
    // A stale lower bound after eviction can only trigger an early sweep.
    Clock::time_point next_expiry_ = Clock::time_point::max();
};

}  // namespace wp::core::concurrency

#endif  // WEBAIPROVIDER_CORE_CONCURRENCY_BOUNDED_CACHE_HPP
