#ifndef WEBAIPROVIDER_CORE_CONCURRENCY_KEYED_LIMITER_HPP
#define WEBAIPROVIDER_CORE_CONCURRENCY_KEYED_LIMITER_HPP

#include <condition_variable>
#include <cstddef>
#include <memory>
#include <mutex>
#include <unordered_map>

#include "core/concurrency/cancel_token.hpp"

namespace wp::core::concurrency {

template <typename Key>
class KeyedConcurrencyLimiter {
public:
    explicit KeyedConcurrencyLimiter(size_t max_per_key)
        : max_per_key_(max_per_key == 0 ? 1 : max_per_key) {}

    class Permit {
    public:
        Permit() = default;
        ~Permit() { release(); }

        Permit(const Permit &) = delete;
        Permit &operator=(const Permit &) = delete;

        Permit(Permit &&other) noexcept
            : owner_(other.owner_), key_(std::move(other.key_)), active_(other.active_) {
            other.owner_ = nullptr;
            other.active_ = false;
        }
        Permit &operator=(Permit &&other) noexcept {
            if (this != &other) {
                release();
                owner_ = other.owner_;
                key_ = std::move(other.key_);
                active_ = other.active_;
                other.owner_ = nullptr;
                other.active_ = false;
            }
            return *this;
        }

        [[nodiscard]] bool acquired() const noexcept { return active_; }
        explicit operator bool() const noexcept { return active_; }

        void release() noexcept {
            if (active_ && owner_ != nullptr) {
                owner_->release_slot(key_);
                owner_ = nullptr;
                active_ = false;
            }
        }

    private:
        friend class KeyedConcurrencyLimiter;
        Permit(KeyedConcurrencyLimiter *owner, Key key)
            : owner_(owner), key_(std::move(key)), active_(true) {}

        KeyedConcurrencyLimiter *owner_ = nullptr;
        Key key_{};
        bool active_ = false;
    };

    Permit acquire(const Key &key, const std::shared_ptr<CancelTokenState> &cancel = nullptr) {
        if (cancel && cancel->is_cancelled()) {
            return Permit{};
        }

        std::shared_ptr<Bucket> bucket;
        {
            std::lock_guard<std::mutex> lock(mu_);
            auto &slot = buckets_[key];
            if (!slot) {
                slot = std::make_shared<Bucket>();
            }
            bucket = slot;
            ++bucket->waiters;
        }

        uint64_t sub_id = 0;
        if (cancel) {
            std::weak_ptr<Bucket> weak_bucket = bucket;
            sub_id = cancel->subscribe([weak_bucket]() {
                if (auto b = weak_bucket.lock()) {
                    b->cv.notify_all();
                }
            });
        }
        struct Unsub {
            std::shared_ptr<CancelTokenState> tok;
            uint64_t id;
            ~Unsub() {
                if (tok && id != 0) tok->unsubscribe(id);
            }
        } unsub{cancel, sub_id};

        std::unique_lock<std::mutex> lock(mu_);
        bucket->cv.wait(lock, [&]() {
            return bucket->active < max_per_key_ || (cancel && cancel->is_cancelled());
        });
        --bucket->waiters;
        if (cancel && cancel->is_cancelled()) {
            maybe_prune_locked(key, bucket);
            return Permit{};
        }
        ++bucket->active;
        return Permit(this, key);
    }

    [[nodiscard]] size_t tracked_keys() const {
        std::lock_guard<std::mutex> lock(mu_);
        return buckets_.size();
    }

private:
    struct Bucket {
        std::condition_variable cv;
        size_t active = 0;
        size_t waiters = 0;
    };

    void release_slot(const Key &key) noexcept {
        std::shared_ptr<Bucket> bucket;
        {
            std::lock_guard<std::mutex> lock(mu_);
            auto it = buckets_.find(key);
            if (it == buckets_.end()) return;
            bucket = it->second;
            if (bucket->active > 0) {
                --bucket->active;
            }
            maybe_prune_locked(key, bucket);
        }
        if (bucket) {
            bucket->cv.notify_one();
        }
    }

    void maybe_prune_locked(const Key &key, const std::shared_ptr<Bucket> &bucket) {
        if (bucket->active == 0 && bucket->waiters == 0) {
            auto it = buckets_.find(key);
            if (it != buckets_.end() && it->second.get() == bucket.get()) {
                buckets_.erase(it);
            }
        }
    }

    size_t max_per_key_;
    mutable std::mutex mu_;
    std::unordered_map<Key, std::shared_ptr<Bucket>> buckets_;
};

}  // namespace wp::core::concurrency

#endif  // WEBAIPROVIDER_CORE_CONCURRENCY_KEYED_LIMITER_HPP
