#ifndef WEBAIPROVIDER_CORE_CONCURRENCY_CANCEL_TOKEN_HPP
#define WEBAIPROVIDER_CORE_CONCURRENCY_CANCEL_TOKEN_HPP

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

#include "core/memory.hpp"

namespace wp::core::concurrency {

class CancelTokenState : public std::enable_shared_from_this<CancelTokenState> {
public:
    CancelTokenState() = default;
    ~CancelTokenState();

    CancelTokenState(const CancelTokenState &) = delete;
    CancelTokenState &operator=(const CancelTokenState &) = delete;

    static std::shared_ptr<CancelTokenState> create();
    std::shared_ptr<CancelTokenState> create_child() const;

    void cancel() noexcept;
    [[nodiscard]] bool is_cancelled() const noexcept {
        return cancelled_.load(std::memory_order_acquire);
    }

    uint64_t subscribe(std::function<void()> cb);
    void unsubscribe(uint64_t id) noexcept;

private:
    mutable std::mutex mu_;
    std::atomic<bool> cancelled_{false};
    mutable uint64_t next_id_ = 1;
    mutable std::vector<std::pair<uint64_t, std::function<void()>>> callbacks_;

    // Track parent subscription so destroying a child token cleans up cleanly.
    std::shared_ptr<const CancelTokenState> parent_;
    uint64_t parent_sub_id_ = 0;

    uint64_t subscribe_impl(std::function<void()> cb) const;
    void unsubscribe_impl(uint64_t id) const noexcept;
};

}  // namespace wp::core::concurrency

struct wp_cancel_token {
    std::shared_ptr<wp::core::concurrency::CancelTokenState> state;
    wp::core::Allocator allocator;
};

#endif  // WEBAIPROVIDER_CORE_CONCURRENCY_CANCEL_TOKEN_HPP
