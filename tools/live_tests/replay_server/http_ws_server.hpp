#ifndef WP_REPLAY_HTTP_WS_SERVER_HPP
#define WP_REPLAY_HTTP_WS_SERVER_HPP

#include <atomic>
#include <cstdint>
#include <string>
#include <thread>

#include "matcher.hpp"

namespace wp::replay {

class ReplayServer {
public:
    ReplayServer(TapeMatcher &matcher, bool fault_mode);
    ~ReplayServer();

    ReplayServer(const ReplayServer &) = delete;
    ReplayServer &operator=(const ReplayServer &) = delete;

    bool start(uint16_t port, std::string &err);
    void stop();
    [[nodiscard]] uint16_t port() const noexcept { return port_; }

private:
    void accept_loop();
    void handle_client(int fd);
    void handle_ws(int fd, const std::string &path, const std::string &sec_ws_key);
    void handle_fault_route(int fd, const std::string &method, const std::string &path);

    TapeMatcher &matcher_;
    bool fault_mode_;
    int listen_fd_ = -1;
    uint16_t port_ = 0;
    std::atomic<bool> stop_{false};
    std::thread accept_thread_;
};

}  // namespace wp::replay

#endif  // WP_REPLAY_HTTP_WS_SERVER_HPP
