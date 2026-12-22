#ifndef WP_LIVE_SCENARIOS_HPP
#define WP_LIVE_SCENARIOS_HPP

#include <atomic>
#include <filesystem>
#include <string>
#include <vector>

#include "../common/credentials.hpp"
#include "../common/journal.hpp"
#include "../common/report.hpp"
#include "pacing.hpp"

namespace wp::live {

struct LiveRunnerOptions {
    std::filesystem::path repo_root;
    std::filesystem::path recordings_dir;
    std::filesystem::path journal_dir;
    std::filesystem::path report_file;
    std::vector<std::string> providers;
    std::string account_alias;
    std::vector<std::string> scenarios;  // empty = all
    std::string browser_name;
    bool all_models = false;
    bool recover_only = false;
    bool record_tapes = true;
    bool deep_research = false;
    bool probe_audio_limits = false;
    uint32_t min_interval_ms = 150;
    size_t max_actions = 96;
};

struct ProviderRunOutcome {
    bool blocked_by_journal = false;
    bool had_failure = false;
    size_t cleanup_remaining = 0;
    uint64_t tape_records = 0;
    uint64_t tape_bytes = 0;
};

ProviderRunOutcome run_provider_live(
    const std::string &provider,
    const LiveRunnerOptions &opts,
    CredentialStore &creds,
    LiveReport &report,
    std::atomic<bool> &interrupted
);

}  // namespace wp::live

#endif  // WP_LIVE_SCENARIOS_HPP
