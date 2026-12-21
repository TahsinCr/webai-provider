#ifndef WP_LIVE_PACING_HPP
#define WP_LIVE_PACING_HPP

#include <atomic>
#include <chrono>
#include <string>
#include <thread>

namespace wp::live {

class PacingGate {
public:
    explicit PacingGate(
        uint32_t min_interval_ms = 150,
        size_t max_actions = 96,
        std::atomic<bool> *interrupted = nullptr
    )
        : interval_(std::chrono::milliseconds(min_interval_ms)),
          max_actions_(max_actions),
          interrupted_(interrupted) {}

    bool tick(const std::string &label, std::string &err) {
        if (interrupted_ && interrupted_->load(std::memory_order_acquire)) {
            err = "Interrupted by Ctrl+C before " + label;
            return false;
        }
        if (actions_ >= max_actions_) {
            err = "Action budget exceeded (" + std::to_string(max_actions_) + ") before " + label;
            return false;
        }
        auto now = std::chrono::steady_clock::now();
        if (has_last_) {
            auto elapsed = now - last_;
            if (elapsed < interval_) {
                std::this_thread::sleep_for(interval_ - elapsed);
            }
        }
        last_ = std::chrono::steady_clock::now();
        has_last_ = true;
        ++actions_;
        return true;
    }

    void backoff_on_rate_limit(uint32_t retry_after_ms = 0) {
        auto doubled = interval_ * 2;
        if (retry_after_ms > 0) {
            auto ra = std::chrono::milliseconds(retry_after_ms);
            if (ra > doubled) doubled = ra;
        }
        if (doubled > std::chrono::seconds(5)) doubled = std::chrono::seconds(5);
        interval_ = doubled;
    }

    [[nodiscard]] size_t actions_used() const noexcept { return actions_; }

private:
    std::chrono::milliseconds interval_;
    size_t max_actions_;
    std::atomic<bool> *interrupted_;
    std::chrono::steady_clock::time_point last_{};
    bool has_last_ = false;
    size_t actions_ = 0;
};

}  // namespace wp::live

#endif  // WP_LIVE_PACING_HPP
