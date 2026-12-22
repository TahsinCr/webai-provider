#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

#include "../common/credentials.hpp"
#include "../common/fs_util.hpp"
#include "../common/report.hpp"
#include "scenarios.hpp"

namespace {

std::atomic<bool> g_interrupted{false};

void handle_sigint(int) {
    g_interrupted.store(true, std::memory_order_release);
}

void print_help() {
    std::printf(
        "wp_live_tests — Native C++ Stage 1 live provider test & VCR recorder\n"
        "\n"
        "USAGE:\n"
        "  wp_live_tests [OPTIONS]\n"
        "\n"
        "OPTIONS:\n"
        "  --provider <name>      chatgpt|claude|gemini|grok (repeatable; default: all 4)\n"
        "  --account <alias>      Account alias in .config/credentials.json\n"
        "  --scenario <name>      models|chats|messages|projects|audio (repeatable)\n"
        "  --browser <name>       Explicit browser for default-browser auto-import\n"
        "  --all-models           Include full model catalog flag\n"
        "  --no-record            Disable ./data/recordings/<provider>.tape.jsonl recording\n"
        "  --recover              Clean pending ./data/live/cleanup-*.json entries only\n"
        "  --deep-research        Enable opt-in deep research scenario\n"
        "  --probe-audio-limits   Enable opt-in ChatGPT 4 MiB / 30s / TTL audio limit probe\n"
        "  -h, --help             Show this help\n"
    );
}

}  // namespace

int main(int argc, char **argv) {
    std::signal(SIGINT, handle_sigint);

    wp::live::LiveRunnerOptions opts;
    opts.repo_root = wp::live::find_repo_root();
    opts.recordings_dir = opts.repo_root / "data/recordings";
    opts.journal_dir = opts.repo_root / "data/live";
    opts.report_file = opts.repo_root / "data/live/report.json";
    if (const char *b = std::getenv("WEBAI_LIVE_BROWSER")) opts.browser_name = b;
    if (const char *dr = std::getenv("WEBAI_LIVE_DEEP_RESEARCH")) {
        opts.deep_research = (std::string(dr) == "1");
    }

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "-h" || arg == "--help") {
            print_help();
            return 0;
        } else if (arg == "--provider" && i + 1 < argc) {
            opts.providers.emplace_back(argv[++i]);
        } else if (arg == "--account" && i + 1 < argc) {
            opts.account_alias = argv[++i];
        } else if (arg == "--scenario" && i + 1 < argc) {
            opts.scenarios.emplace_back(argv[++i]);
        } else if (arg == "--browser" && i + 1 < argc) {
            opts.browser_name = argv[++i];
        } else if (arg == "--all-models") {
            opts.all_models = true;
        } else if (arg == "--no-record") {
            opts.record_tapes = false;
        } else if (arg == "--recover") {
            opts.recover_only = true;
        } else if (arg == "--deep-research") {
            opts.deep_research = true;
        } else if (arg == "--probe-audio-limits") {
            opts.probe_audio_limits = true;
        } else {
            std::fprintf(stderr, "Unknown argument: %s (try --help)\n", arg.c_str());
            return 2;
        }
    }

    if (opts.providers.empty()) {
        opts.providers = {"chatgpt", "claude", "gemini", "grok"};
    }

    std::string derr;
    if (!wp::live::ensure_private_dir(opts.journal_dir, derr) ||
        !wp::live::ensure_private_dir(opts.recordings_dir, derr)) {
        std::fprintf(stderr, "error: %s\n", derr.c_str());
        return 1;
    }

    wp::live::CredentialStore creds(opts.repo_root);
    wp::live::LiveReport report;
    std::string run_id = wp::live::make_run_id();

    for (const auto &prov : opts.providers) {
        if (wp::live::parse_provider_name(prov) == WP_PROVIDER_UNKNOWN) {
            std::fprintf(stderr, "Unknown provider: %s\n", prov.c_str());
            return 2;
        }
    }

    std::atomic<bool> any_blocked{false};
    std::atomic<bool> any_failed{false};
    if (opts.providers.size() == 1) {
        auto out = wp::live::run_provider_live(opts.providers[0], opts, creds, report, g_interrupted);
        if (out.blocked_by_journal) any_blocked.store(true);
        if (out.had_failure) any_failed.store(true);
    } else {
        std::vector<std::thread> workers;
        workers.reserve(opts.providers.size());
        for (const auto &prov : opts.providers) {
            workers.emplace_back([&, prov]() {
                if (g_interrupted.load(std::memory_order_acquire)) return;
                auto out = wp::live::run_provider_live(prov, opts, creds, report, g_interrupted);
                if (out.blocked_by_journal) any_blocked.store(true);
                if (out.had_failure) any_failed.store(true);
            });
        }
        for (auto &t : workers) t.join();
    }

    report.print_summary();
    std::string rerr;
    if (!report.write_json(opts.report_file, run_id, rerr)) {
        std::fprintf(stderr, "warning: %s\n", rerr.c_str());
    }
    if (g_interrupted.load(std::memory_order_acquire)) return 130;
    if (any_failed || report.total_failed() > 0) return 1;
    if (any_blocked || report.total_cleanup_remaining() > 0) return 2;
    return 0;
}
