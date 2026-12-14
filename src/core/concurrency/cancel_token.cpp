#include "core/concurrency/cancel_token.hpp"

#include "core/error.hpp"
#include "webaiprovider/webaiprovider.h"

namespace wp::core::concurrency {

CancelTokenState::~CancelTokenState() {
    if (parent_sub_id_ != 0) {
        if (auto parent = parent_weak_.lock()) {
            parent->unsubscribe_impl(parent_sub_id_);
        }
    }
}

std::shared_ptr<CancelTokenState> CancelTokenState::create() {
    return std::make_shared<CancelTokenState>();
}

std::shared_ptr<CancelTokenState> CancelTokenState::create_child() const {
    auto child = std::make_shared<CancelTokenState>();
    std::weak_ptr<CancelTokenState> child_weak = child;
    uint64_t sub_id = subscribe_impl([child_weak]() {
        if (auto c = child_weak.lock()) {
            c->cancel();
        }
    });
    if (sub_id != 0) {
        child->parent_weak_ = weak_from_this();
        child->parent_sub_id_ = sub_id;
    }
    return child;
}

void CancelTokenState::cancel() noexcept {
    std::vector<std::pair<uint64_t, std::function<void()>>> pending;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (cancelled_.exchange(true, std::memory_order_acq_rel)) {
            return;
        }
        pending.swap(callbacks_);
    }
    for (auto &entry : pending) {
        if (entry.second) {
            try {
                entry.second();
            } catch (...) {
            }
        }
    }
}

uint64_t CancelTokenState::subscribe(std::function<void()> cb) {
    return subscribe_impl(std::move(cb));
}

void CancelTokenState::unsubscribe(uint64_t id) noexcept {
    unsubscribe_impl(id);
}

uint64_t CancelTokenState::subscribe_impl(std::function<void()> cb) const {
    bool already_cancelled = false;
    uint64_t assigned_id = 0;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (cancelled_.load(std::memory_order_acquire)) {
            already_cancelled = true;
        } else {
            // mu_ is mutable on const because child creation registers a listener.
            auto *self = const_cast<CancelTokenState *>(this);
            assigned_id = self->next_id_++;
            self->callbacks_.emplace_back(assigned_id, cb);
        }
    }
    if (already_cancelled && cb) {
        try {
            cb();
        } catch (...) {
        }
        return 0;
    }
    return assigned_id;
}

void CancelTokenState::unsubscribe_impl(uint64_t id) const noexcept {
    if (id == 0) return;
    std::lock_guard<std::mutex> lock(mu_);
    auto *self = const_cast<CancelTokenState *>(this);
    auto &vec = self->callbacks_;
    for (size_t i = 0; i < vec.size(); ++i) {
        if (vec[i].first == id) {
            vec[i] = std::move(vec.back());
            vec.pop_back();
            return;
        }
    }
}

}  // namespace wp::core::concurrency

extern "C" {

wp_status_t wp_cancel_token_create(
    const wp_allocator_t *allocator,
    wp_cancel_token_t **out_token,
    wp_error_t *err
) {
    if (out_token == nullptr) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "out_token must not be null");
    }
    *out_token = nullptr;
    wp::core::Allocator alloc;
    if (!wp::core::Allocator::from_c(allocator, alloc, err)) {
        return WP_ERR_ABI_MISMATCH;
    }
    void *raw = alloc.allocate(sizeof(wp_cancel_token_t));
    if (raw == nullptr) {
        return wp::core::set_error(err, WP_ERR_OUT_OF_MEMORY, "Failed to allocate cancel token");
    }
    try {
        *out_token = new (raw) wp_cancel_token{
            wp::core::concurrency::CancelTokenState::create(),
            alloc,
        };
    } catch (...) {
        alloc.deallocate(raw);
        return wp::core::set_error(err, WP_ERR_OUT_OF_MEMORY, "Failed to construct cancel token");
    }
    return WP_OK;
}

wp_status_t wp_cancel_token_create_child(
    const wp_cancel_token_t *parent,
    const wp_allocator_t *allocator,
    wp_cancel_token_t **out_child,
    wp_error_t *err
) {
    if (parent == nullptr || out_child == nullptr) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "parent and out_child must not be null");
    }
    *out_child = nullptr;
    wp::core::Allocator alloc;
    if (!wp::core::Allocator::from_c(allocator, alloc, err)) {
        return WP_ERR_ABI_MISMATCH;
    }
    void *raw = alloc.allocate(sizeof(wp_cancel_token_t));
    if (raw == nullptr) {
        return wp::core::set_error(err, WP_ERR_OUT_OF_MEMORY, "Failed to allocate child cancel token");
    }
    try {
        *out_child = new (raw) wp_cancel_token{
            parent->state->create_child(),
            alloc,
        };
    } catch (...) {
        alloc.deallocate(raw);
        return wp::core::set_error(err, WP_ERR_OUT_OF_MEMORY, "Failed to construct child cancel token");
    }
    return WP_OK;
}

void wp_cancel_token_cancel(wp_cancel_token_t *token) {
    if (token == nullptr || !token->state) return;
    token->state->cancel();
}

uint8_t wp_cancel_token_is_cancelled(const wp_cancel_token_t *token) {
    if (token == nullptr || !token->state) return 0;
    return token->state->is_cancelled() ? 1 : 0;
}

void wp_cancel_token_destroy(wp_cancel_token_t *token) {
    if (token == nullptr) return;
    wp::core::Allocator alloc = token->allocator;
    token->~wp_cancel_token();
    alloc.deallocate(token);
}

}  // extern "C"
