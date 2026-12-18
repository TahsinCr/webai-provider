#ifndef WEBAIPROVIDER_CORE_ASYNC_TASK_HPP
#define WEBAIPROVIDER_CORE_ASYNC_TASK_HPP

#include <concepts>
#include <coroutine>
#include <exception>
#include <memory>
#include <optional>
#include <type_traits>
#include <utility>

namespace wp::core::async {

class Reactor;

struct ReactorPromiseBase {
    Reactor *reactor = nullptr;
};

template <typename T = void>
class Task;

namespace detail {

struct FinalAwaiter {
    std::coroutine_handle<> continuation;

    bool await_ready() const noexcept { return false; }

    std::coroutine_handle<> await_suspend(std::coroutine_handle<>) const noexcept {
        return continuation ? continuation : std::noop_coroutine();
    }

    void await_resume() const noexcept {}
};

template <typename T>
struct TaskPromiseBase : ReactorPromiseBase {
    std::coroutine_handle<> continuation = std::noop_coroutine();
    std::exception_ptr exception;

    std::suspend_always initial_suspend() const noexcept { return {}; }

    auto final_suspend() const noexcept {
        return FinalAwaiter{continuation};
    }

    void unhandled_exception() noexcept {
        exception = std::current_exception();
    }
};

}  // namespace detail

template <typename T>
class [[nodiscard]] Task {
public:
    struct promise_type : detail::TaskPromiseBase<T> {
        std::optional<T> value;

        Task get_return_object() noexcept {
            return Task{std::coroutine_handle<promise_type>::from_promise(*this)};
        }

        template <typename U>
            requires std::convertible_to<U &&, T>
        void return_value(U &&v) noexcept(std::is_nothrow_constructible_v<T, U &&>) {
            value.emplace(std::forward<U>(v));
        }
    };

    using handle_type = std::coroutine_handle<promise_type>;

    Task() noexcept = default;
    explicit Task(handle_type h) noexcept : handle_(h) {}

    Task(Task &&other) noexcept : handle_(std::exchange(other.handle_, nullptr)) {}
    Task &operator=(Task &&other) noexcept {
        if (this != &other) {
            if (handle_) handle_.destroy();
            handle_ = std::exchange(other.handle_, nullptr);
        }
        return *this;
    }

    Task(const Task &) = delete;
    Task &operator=(const Task &) = delete;

    ~Task() {
        if (handle_) {
            handle_.destroy();
        }
    }

    [[nodiscard]] bool valid() const noexcept { return static_cast<bool>(handle_); }

    handle_type release() noexcept { return std::exchange(handle_, nullptr); }

    struct Awaiter {
        handle_type child;

        bool await_ready() const noexcept { return !child || child.done(); }

        template <typename ParentPromise>
            requires std::derived_from<ParentPromise, ReactorPromiseBase>
        std::coroutine_handle<> await_suspend(std::coroutine_handle<ParentPromise> parent) noexcept {
            child.promise().continuation = parent;
            if (parent.promise().reactor != nullptr) {
                child.promise().reactor = parent.promise().reactor;
            }
            return child;
        }

        std::coroutine_handle<> await_suspend(std::coroutine_handle<> parent) noexcept {
            child.promise().continuation = parent;
            return child;
        }

        T await_resume() {
            auto &p = child.promise();
            if (p.exception) {
                std::rethrow_exception(p.exception);
            }
            return std::move(*p.value);
        }
    };

    Awaiter operator co_await() && noexcept { return Awaiter{handle_}; }

private:
    handle_type handle_ = nullptr;
};

template <>
class [[nodiscard]] Task<void> {
public:
    struct promise_type : detail::TaskPromiseBase<void> {
        Task get_return_object() noexcept {
            return Task{std::coroutine_handle<promise_type>::from_promise(*this)};
        }

        void return_void() noexcept {}
    };

    using handle_type = std::coroutine_handle<promise_type>;

    Task() noexcept = default;
    explicit Task(handle_type h) noexcept : handle_(h) {}

    Task(Task &&other) noexcept : handle_(std::exchange(other.handle_, nullptr)) {}
    Task &operator=(Task &&other) noexcept {
        if (this != &other) {
            if (handle_) handle_.destroy();
            handle_ = std::exchange(other.handle_, nullptr);
        }
        return *this;
    }

    Task(const Task &) = delete;
    Task &operator=(const Task &) = delete;

    ~Task() {
        if (handle_) {
            handle_.destroy();
        }
    }

    [[nodiscard]] bool valid() const noexcept { return static_cast<bool>(handle_); }

    handle_type release() noexcept { return std::exchange(handle_, nullptr); }

    struct Awaiter {
        handle_type child;

        bool await_ready() const noexcept { return !child || child.done(); }

        template <typename ParentPromise>
            requires std::derived_from<ParentPromise, ReactorPromiseBase>
        std::coroutine_handle<> await_suspend(std::coroutine_handle<ParentPromise> parent) noexcept {
            child.promise().continuation = parent;
            if (parent.promise().reactor != nullptr) {
                child.promise().reactor = parent.promise().reactor;
            }
            return child;
        }

        std::coroutine_handle<> await_suspend(std::coroutine_handle<> parent) noexcept {
            child.promise().continuation = parent;
            return child;
        }

        void await_resume() {
            auto &p = child.promise();
            if (p.exception) {
                std::rethrow_exception(p.exception);
            }
        }
    };

    Awaiter operator co_await() && noexcept { return Awaiter{handle_}; }

private:
    handle_type handle_ = nullptr;
};

struct CurrentReactorAwaiter {
    Reactor *reactor = nullptr;

    bool await_ready() const noexcept { return false; }

    template <typename ParentPromise>
        requires std::derived_from<ParentPromise, ReactorPromiseBase>
    bool await_suspend(std::coroutine_handle<ParentPromise> parent) noexcept {
        reactor = parent.promise().reactor;
        return false;  // Do not suspend, resume caller immediately.
    }

    Reactor *await_resume() const noexcept { return reactor; }
};

inline CurrentReactorAwaiter current_reactor() noexcept { return {}; }

namespace detail {

struct DetachedRunner {
    struct promise_type : ReactorPromiseBase {
        DetachedRunner get_return_object() noexcept {
            return DetachedRunner{std::coroutine_handle<promise_type>::from_promise(*this)};
        }
        std::suspend_always initial_suspend() const noexcept { return {}; }
        std::suspend_never final_suspend() const noexcept { return {}; }
        void return_void() noexcept {}
        void unhandled_exception() noexcept { std::terminate(); }
    };

    std::coroutine_handle<promise_type> handle = nullptr;
};

template <typename T, typename Fn>
DetachedRunner make_detached_runner(Reactor *reactor, Task<T> task, Fn on_done) {
    (void)reactor;
    if constexpr (std::is_void_v<T>) {
        std::exception_ptr ex;
        try {
            co_await std::move(task);
        } catch (...) {
            ex = std::current_exception();
        }
        on_done(std::move(ex));
    } else {
        std::optional<T> res;
        std::exception_ptr ex;
        try {
            res.emplace(co_await std::move(task));
        } catch (...) {
            ex = std::current_exception();
        }
        on_done(std::move(res), std::move(ex));
    }
}

struct BlockingRunner {
    struct promise_type : ReactorPromiseBase {
        BlockingRunner get_return_object() noexcept {
            return BlockingRunner{std::coroutine_handle<promise_type>::from_promise(*this)};
        }
        std::suspend_always initial_suspend() const noexcept { return {}; }
        std::suspend_always final_suspend() const noexcept { return {}; }
        void return_void() noexcept {}
        void unhandled_exception() noexcept { std::terminate(); }
    };

    std::coroutine_handle<promise_type> handle = nullptr;

    BlockingRunner() noexcept = default;
    explicit BlockingRunner(std::coroutine_handle<promise_type> h) noexcept : handle(h) {}
    BlockingRunner(const BlockingRunner &) = delete;
    BlockingRunner &operator=(const BlockingRunner &) = delete;
    ~BlockingRunner() {
        if (handle) handle.destroy();
    }
};

template <typename T>
BlockingRunner make_blocking_runner(
    Task<T> task,
    std::optional<T> *out_val,
    std::exception_ptr *out_ex,
    bool *out_done
) {
    try {
        out_val->emplace(co_await std::move(task));
    } catch (...) {
        *out_ex = std::current_exception();
    }
    *out_done = true;
}

inline BlockingRunner make_blocking_runner_void(
    Task<void> task,
    std::exception_ptr *out_ex,
    bool *out_done
) {
    try {
        co_await std::move(task);
    } catch (...) {
        *out_ex = std::current_exception();
    }
    *out_done = true;
}

}  // namespace detail

}  // namespace wp::core::async

#endif  // WEBAIPROVIDER_CORE_ASYNC_TASK_HPP
