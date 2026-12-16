#ifndef WEBAIPROVIDER_CORE_TIMING_HPP
#define WEBAIPROVIDER_CORE_TIMING_HPP

#include <chrono>
#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>

#include "webaiprovider/types.h"

namespace wp::core {

class SendTiming {
public:
    using Clock = std::chrono::steady_clock;

    explicit SendTiming(std::string provider_id = "unknown")
        : provider_id_(std::move(provider_id)), started_(Clock::now()) {}

    void record_ns(const std::string &name, std::int64_t elapsed_ns);
    void increment(const std::string &name);
    [[nodiscard]] double elapsed_total_ms() const noexcept;
    [[nodiscard]] wp_timing_snapshot_t snapshot() const;

    [[nodiscard]] const std::string &provider_id() const noexcept { return provider_id_; }

private:
    std::string provider_id_;
    Clock::time_point started_;
    mutable std::mutex mu_;
    std::unordered_map<std::string, double> durations_ms_;
    std::unordered_map<std::string, std::uint64_t> counts_;
};

}  // namespace wp::core

#endif  // WEBAIPROVIDER_CORE_TIMING_HPP
