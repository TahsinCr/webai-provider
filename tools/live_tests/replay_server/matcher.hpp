#ifndef WP_REPLAY_MATCHER_HPP
#define WP_REPLAY_MATCHER_HPP

#include <cstdint>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace wp::replay {

struct ReplayChunk {
    uint32_t delay_ms = 0;
    std::string data;
};

struct ReplayWsFrame {
    bool inbound = false;  // server -> client
    uint32_t flags = 0;
    uint32_t delay_ms = 0;
    std::string data;
};

struct TapeEntry {
    uint64_t seq = 0;
    std::string scenario;
    std::string kind;  // "http" | "http_stream" | "ws_session"
    std::string method;
    std::string path;  // path + query
    std::string base_path;
    uint32_t status = 200;
    std::vector<std::pair<std::string, std::string>> headers;
    std::string body;
    std::vector<ReplayChunk> chunks;
    std::vector<ReplayWsFrame> ws_frames;
    bool consumed = false;
};

class TapeMatcher {
public:
    bool load_jsonl(const std::filesystem::path &path, std::string &err);
    void reset();

    [[nodiscard]] size_t size() const noexcept { return entries_.size(); }
    std::optional<TapeEntry> match_http(const std::string &method, const std::string &path_and_query);
    std::optional<TapeEntry> match_ws(const std::string &path_and_query);

private:
    static std::string strip_query(const std::string &p);

    std::mutex mu_;
    std::vector<TapeEntry> entries_;
};

}  // namespace wp::replay

#endif  // WP_REPLAY_MATCHER_HPP
