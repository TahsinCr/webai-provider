#include "core/timing.hpp"

#include <algorithm>

namespace wp::core {

void SendTiming::record_ns(const std::string &name, std::int64_t elapsed_ns) {
    double ms = static_cast<double>(std::max<std::int64_t>(0, elapsed_ns)) / 1'000'000.0;
    std::lock_guard<std::mutex> lock(mu_);
    durations_ms_[name] = ms;
}

void SendTiming::increment(const std::string &name) {
    std::lock_guard<std::mutex> lock(mu_);
    counts_[name] += 1;
}

double SendTiming::elapsed_total_ms() const noexcept {
    auto delta = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - started_);
    return static_cast<double>(std::max<std::int64_t>(0, delta.count())) / 1'000'000.0;
}

wp_timing_snapshot_t SendTiming::snapshot() const {
    wp_timing_snapshot_t out{};
    out.struct_size = sizeof(wp_timing_snapshot_t);
    std::lock_guard<std::mutex> lock(mu_);
    auto get_d = [&](const char *k) -> double {
        auto it = durations_ms_.find(k);
        return it != durations_ms_.end() ? it->second : 0.0;
    };
    auto get_c = [&](const char *k) -> std::uint64_t {
        auto it = counts_.find(k);
        return it != counts_.end() ? it->second : 0;
    };
    out.dns_ms = get_d("transport_dns_ms");
    out.tcp_connect_ms = get_d("transport_to_tcp_connected_ms");
    out.tls_connect_ms = get_d("transport_to_tls_connected_ms");
    out.ready_ms = get_d("transport_ready_ms");
    out.first_byte_ms = get_d("transport_first_byte_ms");
    out.response_wait_ms = get_d("transport_response_wait_ms");
    out.total_ms = elapsed_total_ms();
    out.connections_reused = get_c("transport_connection_reused");
    out.connections_opened = get_c("transport_connection_opened");
    return out;
}

}  // namespace wp::core
