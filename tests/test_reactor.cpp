#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <openssl/evp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <functional>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "async/dns_resolver.hpp"
#include "async/reactor.hpp"
#include "async/task.hpp"
#include "transport/curl_transport.hpp"
#include "transport/curl_websocket.hpp"
#include "webaiprovider/webaiprovider.h"

namespace {

using SteadyClock = std::chrono::steady_clock;

wp_str_view_t sv(const std::string &s) { return wp_str_view_t{s.data(), s.size()}; }
wp_str_view_t csv(const char *s) { return wp_str_view_t{s, std::strlen(s)}; }

class PollReactorHost {
public:
    PollReactorHost() {
        assert(::pipe(wake_fds_) == 0);
        ::fcntl(wake_fds_[0], F_SETFL, O_NONBLOCK);
        ::fcntl(wake_fds_[1], F_SETFL, O_NONBLOCK);

        wp_reactor_vtable_t vt{};
        wp_reactor_vtable_init(&vt);
        vt.ctx = this;
        vt.watch_socket = &PollReactorHost::cb_watch_socket;
        vt.set_timer = &PollReactorHost::cb_set_timer;
        vt.wakeup = &PollReactorHost::cb_wakeup;

        wp_error_t err{};
        wp_error_init(&err);
        assert(wp_reactor_create_external(nullptr, &vt, &reactor_, &err) == WP_OK);
    }

    ~PollReactorHost() {
        if (reactor_ != nullptr) {
            wp_reactor_destroy(reactor_);
            reactor_ = nullptr;
        }
        ::close(wake_fds_[0]);
        ::close(wake_fds_[1]);
    }

    [[nodiscard]] wp_reactor_t *c_handle() const noexcept { return reactor_; }
    [[nodiscard]] wp::core::async::Reactor &cpp_reactor() const noexcept {
        return *reactor_->impl;
    }

    void pump_until(
        const std::function<bool()> &done,
        std::chrono::milliseconds max_wait = std::chrono::seconds(8)
    ) {
        const auto deadline = SteadyClock::now() + max_wait;
        wp_error_t err{};
        wp_error_init(&err);

        // Drain any tasks already posted before entering poll.
        assert(wp_reactor_drain_wakeups(reactor_, &err) == WP_OK);

        while (!done()) {
            assert(SteadyClock::now() < deadline);

            int timeout_ms = 25;
            if (timer_deadline_.has_value()) {
                auto now = SteadyClock::now();
                if (*timer_deadline_ <= now) {
                    timeout_ms = 0;
                } else {
                    auto rem =
                        std::chrono::ceil<std::chrono::milliseconds>(*timer_deadline_ - now)
                            .count();
                    timeout_ms = static_cast<int>(std::min<int64_t>(timeout_ms, rem));
                }
            }

            std::vector<struct pollfd> pfds;
            std::vector<wp_socket_t> sock_order;
            pfds.push_back(pollfd{wake_fds_[0], POLLIN, 0});
            for (const auto &[s, mask] : watches_) {
                short ev = 0;
                if (mask & WP_POLL_READ) ev |= POLLIN;
                if (mask & WP_POLL_WRITE) ev |= POLLOUT;
                if (ev != 0) {
                    pfds.push_back(pollfd{static_cast<int>(s), ev, 0});
                    sock_order.push_back(s);
                }
            }

            int rc = ::poll(pfds.data(), pfds.size(), timeout_ms);
            assert(rc >= 0 || errno == EINTR);

            if (pfds[0].revents & POLLIN) {
                char buf[64];
                while (::read(wake_fds_[0], buf, sizeof(buf)) > 0) {}
                assert(wp_reactor_drain_wakeups(reactor_, &err) == WP_OK);
            }

            if (timer_deadline_.has_value() && SteadyClock::now() >= *timer_deadline_) {
                timer_deadline_.reset();
                assert(wp_reactor_on_timer(reactor_, &err) == WP_OK);
            }

            std::vector<std::pair<wp_socket_t, uint32_t>> ready_sockets;
            for (size_t i = 0; i < sock_order.size(); ++i) {
                short rev = pfds[i + 1].revents;
                if (rev == 0) continue;
                uint32_t mask = 0;
                if (rev & (POLLIN | POLLHUP)) mask |= WP_POLL_READ;
                if (rev & POLLOUT) mask |= WP_POLL_WRITE;
                if (rev & (POLLERR | POLLNVAL)) mask |= WP_POLL_ERROR;
                ready_sockets.emplace_back(sock_order[i], mask);
            }
            for (const auto &[s, m] : ready_sockets) {
                assert(wp_reactor_on_socket(reactor_, s, m, &err) == WP_OK);
            }
        }
        wp_error_reset(&err);
    }

private:
    static wp_status_t cb_watch_socket(
        void *ctx,
        wp_socket_t sock,
        uint32_t events_mask,
        void **,
        wp_error_t *
    ) {
        auto *self = static_cast<PollReactorHost *>(ctx);
        if (events_mask == WP_POLL_NONE) {
            self->watches_.erase(sock);
        } else {
            self->watches_[sock] = events_mask;
        }
        return WP_OK;
    }

    static wp_status_t cb_set_timer(void *ctx, int64_t timeout_ms, wp_error_t *) {
        auto *self = static_cast<PollReactorHost *>(ctx);
        if (timeout_ms < 0) {
            self->timer_deadline_.reset();
        } else {
            self->timer_deadline_ =
                SteadyClock::now() + std::chrono::milliseconds(timeout_ms);
        }
        return WP_OK;
    }

    static void cb_wakeup(void *ctx) {
        auto *self = static_cast<PollReactorHost *>(ctx);
        char c = 1;
        ssize_t r = ::write(self->wake_fds_[1], &c, 1);
        (void)r;
    }

    int wake_fds_[2]{-1, -1};
    wp_reactor_t *reactor_ = nullptr;
    std::unordered_map<wp_socket_t, uint32_t> watches_;
    std::optional<SteadyClock::time_point> timer_deadline_;
};

std::string b64_encode(const uint8_t *data, size_t len) {
    std::string out(((len + 2) / 3) * 4 + 1, '\0');
    int n = EVP_EncodeBlock(reinterpret_cast<unsigned char *>(out.data()), data, static_cast<int>(len));
    out.resize(n > 0 ? static_cast<size_t>(n) : 0);
    return out;
}

std::string compute_ws_accept(const std::string &key) {
    static constexpr const char *kMagic = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    std::string combined = key + kMagic;
    uint8_t digest[EVP_MAX_MD_SIZE]{};
    unsigned int dlen = 0;
    EVP_Digest(combined.data(), combined.size(), digest, &dlen, EVP_sha1(), nullptr);
    return b64_encode(digest, dlen);
}

class AsyncLoopbackHttpServer {
public:
    struct RouteReply {
        std::string body;
        std::chrono::milliseconds delay{0};
    };

    explicit AsyncLoopbackHttpServer(std::function<RouteReply(const std::string &path)> on_req)
        : on_req_(std::move(on_req)) {
        listen_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
        assert(listen_fd_ >= 0);
        int yes = 1;
        ::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
        ::fcntl(listen_fd_, F_SETFL, O_NONBLOCK);

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        assert(::bind(listen_fd_, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) == 0);
        assert(::listen(listen_fd_, 128) == 0);

        socklen_t len = sizeof(addr);
        assert(::getsockname(listen_fd_, reinterpret_cast<sockaddr *>(&addr), &len) == 0);
        port_ = ntohs(addr.sin_port);

        assert(::pipe(wake_fds_) == 0);
        ::fcntl(wake_fds_[0], F_SETFL, O_NONBLOCK);
        ::fcntl(wake_fds_[1], F_SETFL, O_NONBLOCK);

        thread_ = std::thread([this]() { serve(); });
    }

    ~AsyncLoopbackHttpServer() {
        stop_ = true;
        char c = 1;
        ssize_t r = ::write(wake_fds_[1], &c, 1);
        (void)r;
        if (thread_.joinable()) thread_.join();
        if (listen_fd_ >= 0) ::close(listen_fd_);
        ::close(wake_fds_[0]);
        ::close(wake_fds_[1]);
    }

    [[nodiscard]] std::string origin() const {
        return "http://127.0.0.1:" + std::to_string(port_);
    }

private:
    struct Conn {
        int fd = -1;
        std::string rx;
        std::string tx;
        size_t tx_off = 0;
        bool parsed = false;
        SteadyClock::time_point ready_at{};
    };

    void serve() {
        std::vector<Conn> conns;
        while (!stop_) {
            std::vector<struct pollfd> pfds;
            pfds.push_back(pollfd{wake_fds_[0], POLLIN, 0});
            pfds.push_back(pollfd{listen_fd_, POLLIN, 0});
            const auto now = SteadyClock::now();
            for (const auto &c : conns) {
                short ev = 0;
                if (!c.parsed) {
                    ev |= POLLIN;
                } else if (now >= c.ready_at && c.tx_off < c.tx.size()) {
                    ev |= POLLOUT;
                }
                pfds.push_back(pollfd{c.fd, ev, 0});
            }
            ::poll(pfds.data(), pfds.size(), 10);
            if (stop_) break;

            if (pfds[1].revents & POLLIN) {
                for (;;) {
                    int cfd = ::accept(listen_fd_, nullptr, nullptr);
                    if (cfd < 0) break;
                    ::fcntl(cfd, F_SETFL, O_NONBLOCK);
                    conns.push_back(Conn{cfd, {}, {}, 0, false, {}});
                }
            }

            const auto tnow = SteadyClock::now();
            for (size_t i = 0; i < conns.size();) {
                auto &c = conns[i];
                bool close_conn = false;
                if (i + 2 < pfds.size()) {
                    if (!c.parsed && (pfds[i + 2].revents & (POLLIN | POLLHUP | POLLERR))) {
                        char tmp[2048];
                        for (;;) {
                            ssize_t n = ::recv(c.fd, tmp, sizeof(tmp), 0);
                            if (n > 0) {
                                c.rx.append(tmp, static_cast<size_t>(n));
                            } else if (n == 0) {
                                close_conn = true;
                                break;
                            } else {
                                break;
                            }
                        }
                        auto hdr_end = c.rx.find("\r\n\r\n");
                        if (hdr_end != std::string::npos) {
                            c.parsed = true;
                            auto sp1 = c.rx.find(' ');
                            auto sp2 = (sp1 != std::string::npos) ? c.rx.find(' ', sp1 + 1) : std::string::npos;
                            std::string path =
                                (sp1 != std::string::npos && sp2 != std::string::npos)
                                    ? c.rx.substr(sp1 + 1, sp2 - sp1 - 1)
                                    : "/";
                            RouteReply rep = on_req_(path);
                            c.ready_at = SteadyClock::now() + rep.delay;
                            c.tx = "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\n"
                                   "Content-Length: " +
                                   std::to_string(rep.body.size()) +
                                   "\r\nConnection: close\r\n\r\n" + rep.body;
                        }
                    }
                    if (!close_conn && c.parsed && tnow >= c.ready_at && c.tx_off < c.tx.size()) {
                        while (c.tx_off < c.tx.size()) {
                            ssize_t n = ::send(
                                c.fd, c.tx.data() + c.tx_off, c.tx.size() - c.tx_off, MSG_NOSIGNAL
                            );
                            if (n > 0) {
                                c.tx_off += static_cast<size_t>(n);
                            } else {
                                if (errno != EAGAIN && errno != EWOULDBLOCK) close_conn = true;
                                break;
                            }
                        }
                        if (c.tx_off >= c.tx.size()) {
                            close_conn = true;
                        }
                    }
                }
                if (close_conn) {
                    ::close(c.fd);
                    conns.erase(conns.begin() + static_cast<std::ptrdiff_t>(i));
                } else {
                    ++i;
                }
            }
        }
        for (auto &c : conns) ::close(c.fd);
    }

    std::function<RouteReply(const std::string &path)> on_req_;
    int listen_fd_ = -1;
    int wake_fds_[2]{-1, -1};
    uint16_t port_ = 0;
    std::atomic<bool> stop_{false};
    std::thread thread_;
};

void test_external_and_shared_64_concurrent() {
    AsyncLoopbackHttpServer srv([](const std::string &path) {
        return AsyncLoopbackHttpServer::RouteReply{"pong:" + path, std::chrono::milliseconds(0)};
    });

    wp_error_t err{};
    wp_error_init(&err);
    wp_runtime_t *rt = nullptr;
    assert(wp_runtime_create(nullptr, &rt, &err) == WP_OK);

    wp_transport_config_t cfg{};
    wp_transport_config_init(&cfg);
    cfg.allow_private_ips = 1;
    cfg.verify_tls = 0;

    wp_transport_t *tp = nullptr;
    assert(wp_transport_create(rt, sv(srv.origin()), &cfg, nullptr, &tp, &err) == WP_OK);

    constexpr int N = 64;

    // 1. External poll() reactor (0 background threads)
    {
        PollReactorHost host;
        std::vector<wp_http_response_t> resps(N);
        std::vector<wp_error_t> errs(N);
        std::vector<std::string> paths(N);
        std::vector<wp_http_request_t> reqs(N);
        int completed = 0;

        for (int i = 0; i < N; ++i) {
            paths[i] = "/item-" + std::to_string(i);
            wp_http_request_init(&reqs[i]);
            reqs[i].method = csv("GET");
            reqs[i].url = sv(paths[i]);
            wp_error_init(&errs[i]);
            resps[i].struct_size = sizeof(wp_http_response_t);

            auto task = wp::core::transport::transport_send_async(
                tp, &reqs[i], nullptr, &resps[i], nullptr, &errs[i]
            );
            wp::core::async::spawn_task(
                host.cpp_reactor(),
                std::move(task),
                [&, i](std::optional<wp_status_t> st, std::exception_ptr) {
                    assert(st.has_value() && *st == WP_OK);
                    std::string body(
                        reinterpret_cast<const char *>(resps[i].body.data), resps[i].body.len
                    );
                    assert(body == "pong:" + paths[i]);
                    ++completed;
                }
            );
        }

        host.pump_until([&]() { return completed == N; });
        for (int i = 0; i < N; ++i) {
            wp_http_response_free(&resps[i]);
            wp_error_reset(&errs[i]);
        }
    }

    // 2. Single shared reactor (1 thread total for 64 concurrent transfers)
    {
        wp_reactor_t *shared = nullptr;
        assert(wp_reactor_create_shared(rt, &shared, &err) == WP_OK);
        std::vector<wp_http_response_t> resps(N);
        std::vector<wp_error_t> errs(N);
        std::vector<std::string> paths(N);
        std::vector<wp_http_request_t> reqs(N);
        std::atomic<int> completed{0};

        for (int i = 0; i < N; ++i) {
            paths[i] = "/shared-" + std::to_string(i);
            wp_http_request_init(&reqs[i]);
            reqs[i].method = csv("GET");
            reqs[i].url = sv(paths[i]);
            wp_error_init(&errs[i]);
            resps[i].struct_size = sizeof(wp_http_response_t);

            auto task = wp::core::transport::transport_send_async(
                tp, &reqs[i], nullptr, &resps[i], nullptr, &errs[i]
            );
            wp::core::async::spawn_task(
                *shared->impl,
                std::move(task),
                [&, i](std::optional<wp_status_t> st, std::exception_ptr) {
                    assert(st.has_value() && *st == WP_OK);
                    std::string body(
                        reinterpret_cast<const char *>(resps[i].body.data), resps[i].body.len
                    );
                    assert(body == "pong:" + paths[i]);
                    completed.fetch_add(1, std::memory_order_release);
                }
            );
        }

        const auto deadline = SteadyClock::now() + std::chrono::seconds(8);
        while (completed.load(std::memory_order_acquire) < N && SteadyClock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        assert(completed.load(std::memory_order_acquire) == N);

        wp_reactor_destroy(shared);
        for (int i = 0; i < N; ++i) {
            wp_http_response_free(&resps[i]);
            wp_error_reset(&errs[i]);
        }
    }

    wp_transport_destroy(tp);
    wp_runtime_destroy(rt);
    wp_error_reset(&err);
}

void test_true_tcp_backpressure_curl_pause() {
    std::string large_payload(256 * 1024, '\0');
    for (size_t i = 0; i < large_payload.size(); ++i) {
        large_payload[i] = static_cast<char>('A' + (i % 26));
    }

    AsyncLoopbackHttpServer srv([&](const std::string &) {
        return AsyncLoopbackHttpServer::RouteReply{large_payload, std::chrono::milliseconds(0)};
    });

    wp_error_t err{};
    wp_error_init(&err);
    wp_runtime_t *rt = nullptr;
    assert(wp_runtime_create(nullptr, &rt, &err) == WP_OK);

    wp_transport_config_t cfg{};
    wp_transport_config_init(&cfg);
    cfg.allow_private_ips = 1;
    cfg.verify_tls = 0;

    wp_transport_t *tp = nullptr;
    assert(wp_transport_create(rt, sv(srv.origin()), &cfg, nullptr, &tp, &err) == WP_OK);

    PollReactorHost host;
    wp::core::transport::BackpressureController bp;
    struct StreamSink {
        std::string captured;
        size_t chunks = 0;
        wp::core::transport::BackpressureController *bp = nullptr;
    } sink{std::string{}, 0, &bp};

    auto on_chunk = [](wp_bytes_view_t chunk, void *ud) -> int {
        auto *s = static_cast<StreamSink *>(ud);
        s->captured.append(reinterpret_cast<const char *>(chunk.data), chunk.len);
        if (++s->chunks == 1) {
            s->bp->request_pause();
        }
        return 0;
    };

    wp_http_request_t req{};
    wp_http_request_init(&req);
    req.method = csv("GET");
    req.url = csv("/big");

    bool done = false;
    wp_status_t final_rc = WP_ERR_INVALID_STATE;
    wp::core::async::spawn_task(
        host.cpp_reactor(),
        wp::core::transport::transport_stream_async(
            tp, &req, nullptr, nullptr, on_chunk, &bp, &sink, nullptr, &err
        ),
        [&](std::optional<wp_status_t> st, std::exception_ptr) {
            final_rc = st.value_or(WP_ERR_PROVIDER);
            done = true;
        }
    );

    // Wait until paused after 1st chunk
    host.pump_until([&]() { return done || sink.chunks >= 1; });
    assert(!done);
    const size_t paused_bytes = sink.captured.size();
    assert(paused_bytes > 0 && paused_bytes < large_payload.size());

    // Pump reactor for 40ms while paused: zero additional chunks may arrive!
    auto pause_end = SteadyClock::now() + std::chrono::milliseconds(40);
    host.pump_until([&]() { return SteadyClock::now() >= pause_end; });
    assert(!done);
    assert(sink.captured.size() == paused_bytes);

    // Resume from an off-loop thread (simulating slow async consumer acking)
    std::thread unpauser([&]() { bp.request_resume(); });
    host.pump_until([&]() { return done; });
    unpauser.join();

    assert(final_rc == WP_OK);
    assert(sink.captured == large_payload);

    wp_transport_destroy(tp);
    wp_runtime_destroy(rt);
    wp_error_reset(&err);
}

void test_midflight_cancellation_and_uaf_safety() {
    AsyncLoopbackHttpServer srv([](const std::string &path) {
        if (path.starts_with("/slow")) {
            return AsyncLoopbackHttpServer::RouteReply{"too-late", std::chrono::milliseconds(600)};
        }
        return AsyncLoopbackHttpServer::RouteReply{"fast-ok", std::chrono::milliseconds(0)};
    });

    wp_error_t err{};
    wp_error_init(&err);
    wp_runtime_t *rt = nullptr;
    assert(wp_runtime_create(nullptr, &rt, &err) == WP_OK);

    wp_transport_config_t cfg{};
    wp_transport_config_init(&cfg);
    cfg.allow_private_ips = 1;
    cfg.verify_tls = 0;

    wp_transport_t *tp = nullptr;
    assert(wp_transport_create(rt, sv(srv.origin()), &cfg, nullptr, &tp, &err) == WP_OK);

    PollReactorHost host;
    constexpr int K = 8;
    std::vector<wp_cancel_token_t *> tokens(K, nullptr);
    std::vector<wp_http_response_t> fast_resps(K), slow_resps(K);
    std::vector<wp_error_t> fast_errs(K), slow_errs(K);
    std::vector<wp_http_request_t> fast_reqs(K), slow_reqs(K);
    int fast_done = 0, slow_done = 0;

    for (int i = 0; i < K; ++i) {
        assert(wp_cancel_token_create(nullptr, &tokens[i], &err) == WP_OK);
        wp_http_request_init(&fast_reqs[i]);
        fast_reqs[i].method = csv("GET");
        fast_reqs[i].url = csv("/fast");
        wp_error_init(&fast_errs[i]);
        fast_resps[i].struct_size = sizeof(wp_http_response_t);
        wp::core::async::spawn_task(
            host.cpp_reactor(),
            wp::core::transport::transport_send_async(
                tp, &fast_reqs[i], nullptr, &fast_resps[i], nullptr, &fast_errs[i]
            ),
            [&](std::optional<wp_status_t> st, std::exception_ptr) {
                assert(st.has_value() && *st == WP_OK);
                ++fast_done;
            }
        );

        wp_http_request_init(&slow_reqs[i]);
        slow_reqs[i].method = csv("GET");
        slow_reqs[i].url = csv("/slow");
        wp_error_init(&slow_errs[i]);
        slow_resps[i].struct_size = sizeof(wp_http_response_t);
        wp::core::async::spawn_task(
            host.cpp_reactor(),
            wp::core::transport::transport_send_async(
                tp, &slow_reqs[i], tokens[i], &slow_resps[i], nullptr, &slow_errs[i]
            ),
            [&](std::optional<wp_status_t> st, std::exception_ptr) {
                assert(st.has_value() && *st == WP_ERR_CANCELLED);
                ++slow_done;
            }
        );
    }

    host.pump_until([&]() { return fast_done == K; });
    assert(slow_done == 0);

    // Cancel all slow transfers from another thread (exercises wakeup + UAF guards).
    std::thread canceller([&]() {
        for (int i = 0; i < K; ++i) {
            wp_cancel_token_cancel(tokens[i]);
        }
    });
    host.pump_until([&]() { return slow_done == K; });
    canceller.join();

    for (int i = 0; i < K; ++i) {
        wp_cancel_token_destroy(tokens[i]);
        wp_http_response_free(&fast_resps[i]);
        wp_http_response_free(&slow_resps[i]);
        wp_error_reset(&fast_errs[i]);
        wp_error_reset(&slow_errs[i]);
    }
    wp_transport_destroy(tp);
    wp_runtime_destroy(rt);
    wp_error_reset(&err);
}

wp::core::async::Task<void> run_dns_checks(wp::core::async::Reactor &r) {
    // 1. SSRF rejection on IP literal
    auto r1 = co_await wp::core::async::resolve_host_async(
        r, "127.0.0.1", 443, false, false, nullptr
    );
    assert(r1.status == WP_ERR_INVALID_ARG);

    // 2. Private IP allowed explicitly
    auto r2 = co_await wp::core::async::resolve_host_async(
        r, "127.0.0.1", 443, false, true, nullptr
    );
    assert(r2.status == WP_OK && r2.ips.size() == 1 && r2.ips[0] == "127.0.0.1");

    // 3. Real non-blocking hostname resolution + cache hit
    auto r3 = co_await wp::core::async::resolve_host_async(
        r, "localhost", 80, false, true, nullptr
    );
    assert(r3.status == WP_OK && !r3.ips.empty());
    auto r3_cached = co_await wp::core::async::resolve_host_async(
        r, "localhost", 80, false, true, nullptr
    );
    assert(r3_cached.status == WP_OK && r3_cached.ips == r3.ips);

    // 4. Negative caching
    auto r4 = co_await wp::core::async::resolve_host_async(
        r, "definitely-nonexistent-host.invalid", 443, false, false, nullptr
    );
    assert(r4.status == WP_ERR_PROVIDER);
    auto r4_cached = co_await wp::core::async::resolve_host_async(
        r, "definitely-nonexistent-host.invalid", 443, false, false, nullptr
    );
    assert(r4_cached.status == WP_ERR_PROVIDER);

    // 5. Cancellation guard
    auto ctok = wp::core::concurrency::CancelTokenState::create();
    ctok->cancel();
    auto r5 = co_await wp::core::async::resolve_host_async(
        r, "example.invalid", 443, false, false, ctok
    );
    assert(r5.status == WP_ERR_CANCELLED);
    co_return;
}

void test_nonblocking_dns_and_ssrf() {
    PollReactorHost host;

    bool done = false;
    wp::core::async::spawn_task(
        host.cpp_reactor(),
        run_dns_checks(host.cpp_reactor()),
        [&](std::exception_ptr ex) {
            assert(!ex);
            done = true;
        }
    );

    host.pump_until([&]() { return done; });
}

wp::core::async::Task<void> run_ws_echo_check(
    std::string ws_url,
    wp_transport_config_t cfg,
    wp_error_t *err
) {
    wp_ws_t *ws = nullptr;
    wp_status_t c_rc = co_await wp::core::transport::ws_connect_async(
        std::move(ws_url), {}, cfg, nullptr, &ws, err
    );
    assert(c_rc == WP_OK && ws != nullptr);

    std::string hello = "hello-a2";
    std::vector<uint8_t> txt(hello.begin(), hello.end());
    assert((co_await wp::core::transport::ws_send_async(
               ws, std::move(txt), WP_WS_TEXT, nullptr, err
           )) == WP_OK);

    wp_owned_bytes_t r1{};
    uint32_t f1 = 0;
    assert((co_await wp::core::transport::ws_recv_async(
               ws, 3000, nullptr, &r1, &f1, err
           )) == WP_OK);
    assert((f1 & WP_WS_TEXT) != 0);
    assert(std::string(reinterpret_cast<const char *>(r1.data), r1.len) == "hello-a2");
    wp_owned_bytes_free(&r1);

    std::vector<uint8_t> bin{1, 2, 3, 4};
    assert((co_await wp::core::transport::ws_send_async(
               ws, std::move(bin), WP_WS_BINARY, nullptr, err
           )) == WP_OK);

    wp_owned_bytes_t r2{};
    uint32_t f2 = 0;
    assert((co_await wp::core::transport::ws_recv_async(
               ws, 3000, nullptr, &r2, &f2, err
           )) == WP_OK);
    assert((f2 & WP_WS_BINARY) != 0);
    assert(r2.len == 4 && r2.data[0] == 1 && r2.data[3] == 4);
    wp_owned_bytes_free(&r2);

    wp_ws_destroy(ws);
    co_return;
}

void test_nonblocking_websocket_on_external_reactor() {
    int lfd = ::socket(AF_INET, SOCK_STREAM, 0);
    assert(lfd >= 0);
    int yes = 1;
    ::setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    assert(::bind(lfd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) == 0);
    assert(::listen(lfd, 4) == 0);
    socklen_t len = sizeof(addr);
    assert(::getsockname(lfd, reinterpret_cast<sockaddr *>(&addr), &len) == 0);
    uint16_t port = ntohs(addr.sin_port);

    std::thread ws_srv([lfd]() {
        int cfd = ::accept(lfd, nullptr, nullptr);
        assert(cfd >= 0);

        std::string req;
        char buf[1024];
        while (req.find("\r\n\r\n") == std::string::npos) {
            ssize_t n = ::recv(cfd, buf, sizeof(buf), 0);
            assert(n > 0);
            req.append(buf, static_cast<size_t>(n));
        }

        std::string key;
        auto pos = req.find("Sec-WebSocket-Key:");
        if (pos == std::string::npos) pos = req.find("sec-websocket-key:");
        assert(pos != std::string::npos);
        pos += std::strlen("Sec-WebSocket-Key:");
        while (pos < req.size() && (req[pos] == ' ' || req[pos] == '\t')) ++pos;
        auto eol = req.find("\r\n", pos);
        key = req.substr(pos, eol - pos);

        std::string hs = "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\n"
                         "Connection: Upgrade\r\nSec-WebSocket-Accept: " +
                         compute_ws_accept(key) + "\r\n\r\n";
        ssize_t w = ::send(cfd, hs.data(), hs.size(), MSG_NOSIGNAL);
        assert(w == static_cast<ssize_t>(hs.size()));

        // Echo 2 frames (client masked -> server unmasked)
        std::vector<uint8_t> rx;
        for (int f = 0; f < 2; ++f) {
            while (rx.size() < 2) {
                ssize_t n = ::recv(cfd, buf, sizeof(buf), 0);
                assert(n > 0);
                rx.insert(rx.end(), buf, buf + n);
            }
            uint8_t op = rx[0] & 0x0Fu;
            bool masked = (rx[1] & 0x80u) != 0;
            size_t plen = rx[1] & 0x7Fu;
            size_t hdr = 2 + (masked ? 4 : 0);
            while (rx.size() < hdr + plen) {
                ssize_t n = ::recv(cfd, buf, sizeof(buf), 0);
                assert(n > 0);
                rx.insert(rx.end(), buf, buf + n);
            }
            std::vector<uint8_t> out;
            out.push_back(static_cast<uint8_t>(0x80u | op));
            out.push_back(static_cast<uint8_t>(plen));
            for (size_t i = 0; i < plen; ++i) {
                uint8_t b = rx[hdr + i];
                if (masked) b ^= rx[2 + (i % 4)];
                out.push_back(b);
            }
            rx.erase(rx.begin(), rx.begin() + static_cast<std::ptrdiff_t>(hdr + plen));
            ssize_t sw = ::send(cfd, out.data(), out.size(), MSG_NOSIGNAL);
            assert(sw == static_cast<ssize_t>(out.size()));
        }
        ::close(cfd);
        ::close(lfd);
    });

    PollReactorHost host;
    wp_transport_config_t cfg{};
    wp_transport_config_init(&cfg);
    cfg.allow_private_ips = 1;
    cfg.verify_tls = 0;

    wp_error_t err{};
    wp_error_init(&err);
    std::string ws_url = "ws://127.0.0.1:" + std::to_string(port) + "/stream";
    bool done = false;

    wp::core::async::spawn_task(
        host.cpp_reactor(),
        run_ws_echo_check(ws_url, cfg, &err),
        [&](std::exception_ptr ex) {
            assert(!ex);
            done = true;
        }
    );

    host.pump_until([&]() { return done; });
    ws_srv.join();
    wp_error_reset(&err);
}

void test_shared_reactor_idle_sleep_and_wakeup() {
    wp_error_t err{};
    wp_error_init(&err);
    wp_runtime_t *rt = nullptr;
    assert(wp_runtime_create(nullptr, &rt, &err) == WP_OK);
    wp_reactor_t *shared = nullptr;
    assert(wp_reactor_create_shared(rt, &shared, &err) == WP_OK);

    // 1. Sleep while completely idle and ensure negligible CPU burn.
    struct timespec cpu0{};
    struct timespec cpu1{};
    assert(::clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &cpu0) == 0);
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    assert(::clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &cpu1) == 0);
    const double cpu_ms =
        static_cast<double>(cpu1.tv_sec - cpu0.tv_sec) * 1000.0 +
        static_cast<double>(cpu1.tv_nsec - cpu0.tv_nsec) / 1e6;
    assert(cpu_ms < 25.0);

    // 2. Wake promptly from CV sleep on post().
    std::mutex mu;
    std::condition_variable cv;
    bool ran = false;
    const auto t_post = std::chrono::steady_clock::now();
    shared->impl->post([&]() {
        std::lock_guard<std::mutex> lk(mu);
        ran = true;
        cv.notify_one();
    });
    {
        std::unique_lock<std::mutex> lk(mu);
        assert(cv.wait_for(lk, std::chrono::milliseconds(200), [&]() { return ran; }));
    }
    assert(std::chrono::steady_clock::now() - t_post < std::chrono::milliseconds(100));

    // 3. Software timer fires on time with zero active transfers/sockets.
    bool timer_done = false;
    const auto t_timer = std::chrono::steady_clock::now();
    auto timer_task = [](wp::core::async::Reactor *r) -> wp::core::async::Task<bool> {
        co_return co_await r->sleep_for(std::chrono::milliseconds(30), nullptr);
    };
    wp::core::async::spawn_task(
        *shared->impl,
        timer_task(shared->impl.get()),
        [&](std::optional<bool> ok, std::exception_ptr ex) {
            assert(!ex && ok.has_value() && *ok);
            std::lock_guard<std::mutex> lk(mu);
            timer_done = true;
            cv.notify_one();
        }
    );
    {
        std::unique_lock<std::mutex> lk(mu);
        assert(cv.wait_for(lk, std::chrono::milliseconds(300), [&]() { return timer_done; }));
    }
    assert(std::chrono::steady_clock::now() - t_timer >= std::chrono::milliseconds(25));

    wp_reactor_destroy(shared);
    wp_runtime_destroy(rt);
    wp_error_reset(&err);
}

}  // namespace

int main() {
    test_external_and_shared_64_concurrent();
    test_true_tcp_backpressure_curl_pause();
    test_midflight_cancellation_and_uaf_safety();
    test_nonblocking_dns_and_ssrf();
    test_nonblocking_websocket_on_external_reactor();
    test_shared_reactor_idle_sleep_and_wakeup();
    std::cout << "All A2 reactor tests passed.\n";
    return 0;
}
