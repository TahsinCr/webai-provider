#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <thread>

#include "http_ws_server.hpp"
#include "matcher.hpp"

namespace {

std::atomic<bool> g_stop{false};

void on_signal(int) {
    g_stop.store(true, std::memory_order_release);
}

}  // namespace

int main(int argc, char **argv) {
    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);

    std::string tape_path;
    uint16_t port = 0;
    bool fault_mode = true;

    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--tape" && i + 1 < argc) {
            tape_path = argv[++i];
        } else if (a == "--port" && i + 1 < argc) {
            port = static_cast<uint16_t>(std::atoi(argv[++i]));
        } else if (a == "--no-faults") {
            fault_mode = false;
        } else if (a == "-h" || a == "--help") {
            std::printf("Usage: wp_replay_server [--tape <file.tape.jsonl>] [--port 0] [--no-faults]\n");
            return 0;
        } else {
            std::fprintf(stderr, "Unknown arg: %s\n", a.c_str());
            return 2;
        }
    }

    wp::replay::TapeMatcher matcher;
    if (!tape_path.empty() && std::filesystem::exists(tape_path)) {
        std::string err;
        if (!matcher.load_jsonl(tape_path, err)) {
            std::fprintf(stderr, "error: %s\n", err.c_str());
            return 1;
        }
    }

    wp::replay::ReplayServer server(matcher, fault_mode);
    std::string serr;
    if (!server.start(port, serr)) {
        std::fprintf(stderr, "error: %s\n", serr.c_str());
        return 1;
    }

    // Print bound port on line 1 so run_live_tests.sh captures it immediately.
    std::printf("%u\n", static_cast<unsigned>(server.port()));
    std::fflush(stdout);

    while (!g_stop.load(std::memory_order_acquire)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    server.stop();
    return 0;
}
