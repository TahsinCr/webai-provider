#include "async/dns_resolver.hpp"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <coroutine>
#include <deque>
#include <list>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <utility>

#ifdef _WIN32
#  include <winsock2.h>
#  include <ws2tcpip.h>
#else
#  include <arpa/inet.h>
#  include <netdb.h>
#  include <sys/socket.h>
#endif

#include "error.hpp"
#include "transport/network_policy.hpp"

namespace wp::core::async {

namespace {

using SteadyClock = std::chrono::steady_clock;
constexpr auto kPositiveTtl = std::chrono::seconds(60);
constexpr auto kNegativeTtl = std::chrono::seconds(5);
constexpr size_t kMaxCacheEntries = 64;
constexpr size_t kMaxWorkerThreads = 2;

std::string strip_brackets_and_zone(std::string_view addr) {
    if (addr.size() >= 2 && addr.front() == '[' && addr.back() == ']') {
        addr.remove_prefix(1);
        addr.remove_suffix(1);
    }
    size_t pct = addr.find('%');
    if (pct != std::string_view::npos) {
        addr = addr.substr(0, pct);
    }
    return std::string(addr);
}

std::string make_key(std::string_view clean_host, std::uint16_t port, bool ipv6) {
    return wp::core::transport::lowercase_ascii(clean_host) + ":" + std::to_string(port) +
           (ipv6 ? ":6" : ":4");
}

DnsResolveResult perform_getaddrinfo_raw(
    const std::string &clean_host,
    std::uint16_t port,
    bool effective_ipv6
) {
    DnsResolveResult res_out;
    struct addrinfo hints{};
    hints.ai_family = effective_ipv6 ? AF_UNSPEC : AF_INET;
    hints.ai_socktype = SOCK_STREAM;
#ifdef AI_ADDRCONFIG
    if (effective_ipv6) {
        hints.ai_flags = AI_ADDRCONFIG;
    }
#endif

    struct addrinfo *res = nullptr;
    std::string port_str = std::to_string(port);
    int gai_rc = getaddrinfo(clean_host.c_str(), port_str.c_str(), &hints, &res);
    if (gai_rc != 0 || res == nullptr) {
        if (res != nullptr) freeaddrinfo(res);
        res_out.status = WP_ERR_PROVIDER;
        res_out.error_message = "Provider host resolution failed";
        return res_out;
    }

    std::vector<std::string> v4s;
    std::vector<std::string> v6s;
    char buf[INET6_ADDRSTRLEN]{};
    for (struct addrinfo *cur = res; cur != nullptr; cur = cur->ai_next) {
        if (cur->ai_family == AF_INET) {
            auto *sa = reinterpret_cast<struct sockaddr_in *>(cur->ai_addr);
            if (inet_ntop(AF_INET, &sa->sin_addr, buf, sizeof(buf)) != nullptr) {
                if (std::find(v4s.begin(), v4s.end(), buf) == v4s.end()) {
                    v4s.emplace_back(buf);
                }
            }
        } else if (cur->ai_family == AF_INET6) {
            auto *sa6 = reinterpret_cast<struct sockaddr_in6 *>(cur->ai_addr);
            if (inet_ntop(AF_INET6, &sa6->sin6_addr, buf, sizeof(buf)) != nullptr) {
                if (std::find(v6s.begin(), v6s.end(), buf) == v6s.end()) {
                    v6s.emplace_back(buf);
                }
            }
        }
    }
    freeaddrinfo(res);

    res_out.ips.reserve(v4s.size() + v6s.size());
    for (auto &ip : v4s) res_out.ips.push_back(std::move(ip));
    for (auto &ip : v6s) res_out.ips.push_back(std::move(ip));

    if (res_out.ips.empty()) {
        res_out.status = WP_ERR_PROVIDER;
        res_out.error_message = "Provider host resolution failed";
    }
    return res_out;
}

DnsResolveResult validate_ips_ssrf(
    const DnsResolveResult &raw,
    std::string_view clean_host,
    bool allow_private_ips
) {
    if (raw.status != WP_OK) return raw;
    for (const std::string &ip : raw.ips) {
        wp_error_t local{};
        wp_error_init(&local);
        wp_status_t rc = wp::core::transport::validate_ip_address(
            ip, clean_host, allow_private_ips, &local
        );
        if (rc != WP_OK) {
            DnsResolveResult out;
            out.status = rc;
            out.error_message =
                local.message ? std::string(local.message, local.message_len)
                              : "Prohibited destination network address";
            wp_error_reset(&local);
            return out;
        }
        wp_error_reset(&local);
    }
    return raw;
}

struct CachedDns {
    DnsResolveResult result;
    SteadyClock::time_point expires_at;
};

struct InflightCall {
    struct Waiter {
        uint64_t id = 0;
        std::function<void(const DnsResolveResult &)> cb;
    };
    std::mutex mu;
    bool done = false;
    DnsResolveResult result;
    uint64_t next_id = 1;
    std::vector<Waiter> waiters;
};

class DnsService {
public:
    static DnsService &instance() {
        static DnsService svc;
        return svc;
    }

    ~DnsService() {
        {
            std::lock_guard<std::mutex> lock(pool_mu_);
            pool_stopping_ = true;
        }
        pool_cv_.notify_all();
        for (auto &t : pool_threads_) {
            if (t.joinable()) t.join();
        }
    }

    bool lookup_cached(const std::string &key, DnsResolveResult &out) {
        std::lock_guard<std::mutex> lock(cache_mu_);
        auto it = cache_map_.find(key);
        if (it == cache_map_.end()) return false;
        const auto now = SteadyClock::now();
        if (it->second->entry.expires_at <= now) {
            cache_lru_.erase(it->second);
            cache_map_.erase(it);
            return false;
        }
        cache_lru_.splice(cache_lru_.begin(), cache_lru_, it->second);
        out = it->second->entry.result;
        return true;
    }

    void put_cached(const std::string &key, const DnsResolveResult &res) {
        std::lock_guard<std::mutex> lock(cache_mu_);
        const auto ttl = (res.status == WP_OK) ? kPositiveTtl : kNegativeTtl;
        CachedDns entry{res, SteadyClock::now() + ttl};
        auto it = cache_map_.find(key);
        if (it != cache_map_.end()) {
            it->second->entry = std::move(entry);
            cache_lru_.splice(cache_lru_.begin(), cache_lru_, it->second);
            return;
        }
        while (cache_lru_.size() >= kMaxCacheEntries) {
            cache_map_.erase(cache_lru_.back().key);
            cache_lru_.pop_back();
        }
        cache_lru_.push_front(CacheNode{key, std::move(entry)});
        cache_map_[key] = cache_lru_.begin();
    }

    void invalidate(std::string_view hostname, std::uint16_t port) {
        if (hostname.empty()) return;
        std::string clean = strip_brackets_and_zone(hostname);
        std::lock_guard<std::mutex> lock(cache_mu_);
        for (bool v6 : {true, false}) {
            std::string key = make_key(clean, port, v6);
            auto it = cache_map_.find(key);
            if (it != cache_map_.end()) {
                cache_lru_.erase(it->second);
                cache_map_.erase(it);
            }
        }
    }

    std::shared_ptr<InflightCall> join_or_start(
        const std::string &key,
        const std::string &clean_host,
        std::uint16_t port,
        bool effective_ipv6
    ) {
        std::shared_ptr<InflightCall> call;
        bool is_leader = false;
        {
            std::lock_guard<std::mutex> lock(inflight_mu_);
            auto it = inflight_.find(key);
            if (it != inflight_.end()) {
                call = it->second;
            } else {
                call = std::make_shared<InflightCall>();
                inflight_[key] = call;
                is_leader = true;
            }
        }

        if (is_leader) {
            enqueue_worker([this, key, clean_host, port, effective_ipv6, call]() {
                DnsResolveResult raw = perform_getaddrinfo_raw(clean_host, port, effective_ipv6);
                put_cached(key, raw);

                {
                    std::lock_guard<std::mutex> lock(inflight_mu_);
                    auto it = inflight_.find(key);
                    if (it != inflight_.end() && it->second == call) {
                        inflight_.erase(it);
                    }
                }

                std::vector<InflightCall::Waiter> waiters;
                {
                    std::lock_guard<std::mutex> wlock(call->mu);
                    call->result = raw;
                    call->done = true;
                    waiters.swap(call->waiters);
                }
                for (auto &w : waiters) {
                    if (w.cb) w.cb(raw);
                }
            });
        }

        return call;
    }

private:
    struct CacheNode {
        std::string key;
        CachedDns entry;
    };

    DnsService() = default;

    void enqueue_worker(std::function<void()> fn) {
        {
            std::lock_guard<std::mutex> lock(pool_mu_);
            if (pool_stopping_) return;
            pool_tasks_.push_back(std::move(fn));
            if (pool_threads_.size() < kMaxWorkerThreads) {
                pool_threads_.emplace_back([this]() { worker_main(); });
            }
        }
        pool_cv_.notify_one();
    }

    void worker_main() {
        for (;;) {
            std::function<void()> job;
            {
                std::unique_lock<std::mutex> lock(pool_mu_);
                pool_cv_.wait(lock, [this]() {
                    return pool_stopping_ || !pool_tasks_.empty();
                });
                if (pool_stopping_ && pool_tasks_.empty()) break;
                job = std::move(pool_tasks_.front());
                pool_tasks_.pop_front();
            }
            if (job) job();
        }
    }

    std::mutex cache_mu_;
    std::list<CacheNode> cache_lru_;
    std::unordered_map<std::string, std::list<CacheNode>::iterator> cache_map_;

    std::mutex inflight_mu_;
    std::unordered_map<std::string, std::shared_ptr<InflightCall>> inflight_;

    std::mutex pool_mu_;
    std::condition_variable pool_cv_;
    bool pool_stopping_ = false;
    std::deque<std::function<void()>> pool_tasks_;
    std::vector<std::thread> pool_threads_;
};

}  // namespace

wp_status_t resolve_host_sync(
    std::string_view hostname,
    std::uint16_t port,
    bool use_ipv6,
    bool allow_private_ips,
    std::vector<std::string> &out_ips,
    wp_error_t *err
) {
    out_ips.clear();
    std::string clean_host = strip_brackets_and_zone(hostname);
    if (clean_host.empty()) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "Host must not be empty");
    }

    if (wp::core::transport::is_ip_literal(clean_host)) {
        wp_status_t rc = wp::core::transport::validate_ip_address(
            clean_host, clean_host, allow_private_ips, err
        );
        if (rc == WP_OK) out_ips.push_back(clean_host);
        return rc;
    }

    const bool is_local =
        (wp::core::transport::lowercase_ascii(clean_host) == "localhost");
    const bool effective_ipv6 =
        use_ipv6 && (is_local || wp::core::transport::has_ipv6_connectivity());
    const std::string key = make_key(clean_host, port, effective_ipv6);

    DnsResolveResult raw;
    if (!DnsService::instance().lookup_cached(key, raw)) {
        raw = perform_getaddrinfo_raw(clean_host, port, effective_ipv6);
        DnsService::instance().put_cached(key, raw);
    }

    DnsResolveResult checked = validate_ips_ssrf(raw, clean_host, allow_private_ips);
    if (checked.status != WP_OK) {
        return wp::core::set_error(err, checked.status, checked.error_message);
    }
    out_ips = std::move(checked.ips);
    return WP_OK;
}

Task<DnsResolveResult> resolve_host_async(
    Reactor &reactor,
    std::string hostname,
    std::uint16_t port,
    bool use_ipv6,
    bool allow_private_ips,
    std::shared_ptr<concurrency::CancelTokenState> cancel
) {
    if (cancel && cancel->is_cancelled()) {
        co_return DnsResolveResult{WP_ERR_CANCELLED, "DNS resolution cancelled", {}};
    }

    std::string clean_host = strip_brackets_and_zone(hostname);
    if (clean_host.empty()) {
        co_return DnsResolveResult{WP_ERR_INVALID_ARG, "Host must not be empty", {}};
    }

    if (wp::core::transport::is_ip_literal(clean_host)) {
        co_return validate_ips_ssrf(
            DnsResolveResult{WP_OK, {}, {clean_host}}, clean_host, allow_private_ips
        );
    }

    const bool is_local =
        (wp::core::transport::lowercase_ascii(clean_host) == "localhost");
    const bool effective_ipv6 =
        use_ipv6 && (is_local || wp::core::transport::has_ipv6_connectivity());
    const std::string key = make_key(clean_host, port, effective_ipv6);

    DnsResolveResult cached;
    if (DnsService::instance().lookup_cached(key, cached)) {
        co_return validate_ips_ssrf(cached, clean_host, allow_private_ips);
    }

    if (reactor.is_blocking()) {
        DnsResolveResult raw = perform_getaddrinfo_raw(clean_host, port, effective_ipv6);
        DnsService::instance().put_cached(key, raw);
        co_return validate_ips_ssrf(raw, clean_host, allow_private_ips);
    }

    struct Pending {
        bool settled = false;
        DnsResolveResult result;
        std::coroutine_handle<> waiter;
        std::shared_ptr<InflightCall> call;
        uint64_t call_waiter_id = 0;
        std::shared_ptr<concurrency::CancelTokenState> cancel;
        uint64_t cancel_sub_id = 0;
    };

    auto pending = std::make_shared<Pending>();
    pending->cancel = std::move(cancel);

    struct Awaiter {
        Reactor *reactor;
        std::string key;
        std::string clean_host;
        std::uint16_t port;
        bool effective_ipv6;
        bool allow_private_ips;
        std::shared_ptr<Pending> st;

        bool await_ready() const noexcept { return false; }

        bool await_suspend(std::coroutine_handle<> h) {
            st->waiter = h;
            if (st->cancel && st->cancel->is_cancelled()) {
                st->settled = true;
                st->result = DnsResolveResult{WP_ERR_CANCELLED, "DNS resolution cancelled", {}};
                return false;
            }

            std::weak_ptr<ReactorInbox> inbox_weak = reactor->inbox();
            if (st->cancel) {
                st->cancel_sub_id = st->cancel->subscribe([inbox_weak, st = st]() {
                    auto inbox = inbox_weak.lock();
                    if (!inbox) return;
                    inbox->post([st]() {
                        if (st->settled) return;
                        st->settled = true;
                        st->result =
                            DnsResolveResult{WP_ERR_CANCELLED, "DNS resolution cancelled", {}};
                        if (st->call && st->call_waiter_id != 0) {
                            std::lock_guard<std::mutex> lock(st->call->mu);
                            auto &vec = st->call->waiters;
                            vec.erase(
                                std::remove_if(
                                    vec.begin(), vec.end(),
                                    [id = st->call_waiter_id](const InflightCall::Waiter &w) {
                                        return w.id == id;
                                    }
                                ),
                                vec.end()
                            );
                            st->call_waiter_id = 0;
                        }
                        if (st->waiter) {
                            auto w = std::exchange(st->waiter, nullptr);
                            w.resume();
                        }
                    });
                });
            }

            auto call = DnsService::instance().join_or_start(
                key, clean_host, port, effective_ipv6
            );
            st->call = call;

            {
                std::lock_guard<std::mutex> lock(call->mu);
                if (call->done) {
                    if (st->cancel && st->cancel_sub_id != 0) {
                        st->cancel->unsubscribe(st->cancel_sub_id);
                        st->cancel_sub_id = 0;
                    }
                    st->settled = true;
                    st->result = validate_ips_ssrf(call->result, clean_host, allow_private_ips);
                    return false;
                }
                uint64_t wid = call->next_id++;
                st->call_waiter_id = wid;
                call->waiters.push_back(InflightCall::Waiter{
                    wid,
                    [inbox_weak, st = st, clean_host = clean_host,
                     allow_private = allow_private_ips](const DnsResolveResult &raw) {
                        auto inbox = inbox_weak.lock();
                        if (!inbox) return;
                        inbox->post([st, raw, clean_host, allow_private]() {
                            if (st->cancel && st->cancel_sub_id != 0) {
                                st->cancel->unsubscribe(st->cancel_sub_id);
                                st->cancel_sub_id = 0;
                            }
                            if (st->settled) return;
                            st->settled = true;
                            st->result = validate_ips_ssrf(raw, clean_host, allow_private);
                            if (st->waiter) {
                                auto w = std::exchange(st->waiter, nullptr);
                                w.resume();
                            }
                        });
                    }
                });
            }

            if (st->cancel && st->cancel->is_cancelled() && !st->settled) {
                st->settled = true;
                st->result = DnsResolveResult{WP_ERR_CANCELLED, "DNS resolution cancelled", {}};
                if (st->cancel_sub_id != 0) {
                    st->cancel->unsubscribe(st->cancel_sub_id);
                    st->cancel_sub_id = 0;
                }
                if (st->call && st->call_waiter_id != 0) {
                    std::lock_guard<std::mutex> lock(st->call->mu);
                    auto &vec = st->call->waiters;
                    vec.erase(
                        std::remove_if(
                            vec.begin(), vec.end(),
                            [id = st->call_waiter_id](const InflightCall::Waiter &w) {
                                return w.id == id;
                            }
                        ),
                        vec.end()
                    );
                    st->call_waiter_id = 0;
                }
                return false;
            }
            return true;
        }

        DnsResolveResult await_resume() { return std::move(st->result); }
    };

    co_return co_await Awaiter{
        &reactor,
        key,
        std::move(clean_host),
        port,
        effective_ipv6,
        allow_private_ips,
        std::move(pending),
    };
}

void invalidate_host_dns_cache(std::string_view hostname, std::uint16_t port) {
    DnsService::instance().invalidate(hostname, port);
}

}  // namespace wp::core::async
