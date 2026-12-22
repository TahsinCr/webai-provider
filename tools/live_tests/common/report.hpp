#ifndef WP_LIVE_COMMON_REPORT_HPP
#define WP_LIVE_COMMON_REPORT_HPP

#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

namespace wp::live {

enum class ResultStatus {
    Passed,
    Partial,
    Skipped,
    Unsupported,
    RateLimited,
    Failed,
};

inline const char *result_status_tag(ResultStatus s) noexcept {
    switch (s) {
        case ResultStatus::Passed: return "PASS";
        case ResultStatus::Partial: return "PART";
        case ResultStatus::Skipped: return "SKIP";
        case ResultStatus::Unsupported: return "UNSP";
        case ResultStatus::RateLimited: return "RATE";
        case ResultStatus::Failed: return "FAIL";
    }
    return "FAIL";
}

inline const char *result_status_str(ResultStatus s) noexcept {
    switch (s) {
        case ResultStatus::Passed: return "passed";
        case ResultStatus::Partial: return "partial";
        case ResultStatus::Skipped: return "skipped";
        case ResultStatus::Unsupported: return "unsupported";
        case ResultStatus::RateLimited: return "rate_limited";
        case ResultStatus::Failed: return "failed";
    }
    return "failed";
}

struct ScenarioResult {
    std::string stage;     // "live" | "parity"
    std::string binding;   // "core" | "c" | "python" | "rust" | "node"
    std::string api_mode;  // "sync" | "async"
    std::string provider;
    std::string scenario;
    std::string name;
    ResultStatus status = ResultStatus::Passed;
    uint64_t elapsed_ms = 0;
    std::string note;
};

struct ProviderSummary {
    std::string provider;
    size_t passed = 0;
    size_t partial = 0;
    size_t skipped = 0;
    size_t unsupported = 0;
    size_t rate_limited = 0;
    size_t failed = 0;
    size_t cleanup_remaining = 0;
    uint64_t tape_records = 0;
    uint64_t tape_bytes = 0;
};

class LiveReport {
public:
    void push(ScenarioResult rec);
    void set_provider_tape(const std::string &provider, uint64_t records, uint64_t bytes, size_t cleanup_left);
    void print_summary() const;
    bool write_json(const std::filesystem::path &path, const std::string &run_id, std::string &err) const;

    [[nodiscard]] size_t total_failed() const noexcept;
    [[nodiscard]] size_t total_cleanup_remaining() const noexcept;

private:
    mutable std::mutex mu_;
    std::vector<ScenarioResult> results_;
    std::vector<ProviderSummary> summaries_;
};

}  // namespace wp::live

#endif  // WP_LIVE_COMMON_REPORT_HPP
