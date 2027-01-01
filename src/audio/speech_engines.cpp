#include "audio/speech_engines.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <deque>
#include <future>
#include <map>
#include <mutex>
#include <random>

#include "audio/s3_protobuf.hpp"
#include "concurrency/cancel_token.hpp"
#include "error.hpp"
#include "json/json.hpp"
#include "providers/common.hpp"
#include "sentinel/sentinel.h"
#include "transport/curl_websocket.hpp"

namespace wp::core::audio {

namespace {

struct ErrorGuard {
    wp_error_t e{};
    ErrorGuard() { wp_error_init(&e); }
    ~ErrorGuard() { wp_error_reset(&e); }
    ErrorGuard(const ErrorGuard &) = delete;
    ErrorGuard &operator=(const ErrorGuard &) = delete;
};

static bool is_ws_timeout(wp_status_t rc, const wp_error_t &e) noexcept {
    return rc == WP_ERR_STREAM && e.message != nullptr &&
           std::strstr(e.message, "timed out") != nullptr;
}

std::string sv_c(wp_str_view_t v) {
    return (v.data != nullptr && v.len > 0) ? std::string(v.data, v.len) : std::string();
}

bool is_loopback_origin(std::string_view origin) noexcept {
    return origin.find("127.0.0.1") != std::string_view::npos ||
           origin.find("localhost") != std::string_view::npos ||
           origin.find("[::1]") != std::string_view::npos;
}

std::string to_ws_origin(std::string_view origin, std::string_view default_ws_origin) {
    if (origin.empty()) return std::string(default_ws_origin);
    std::string out(origin);
    while (!out.empty() && out.back() == '/') out.pop_back();
    if (out.rfind("https://", 0) == 0) return "wss://" + out.substr(8);
    if (out.rfind("http://", 0) == 0) return "ws://" + out.substr(7);
    if (out.rfind("ws://", 0) == 0 || out.rfind("wss://", 0) == 0) return out;
    return std::string(default_ws_origin);
}

std::string to_http_origin(std::string_view origin, std::string_view default_http_origin) {
    if (origin.empty() || !is_loopback_origin(origin)) return std::string(default_http_origin);
    std::string out(origin);
    while (!out.empty() && out.back() == '/') out.pop_back();
    return out;
}

std::string encode_base64(const std::uint8_t *data, std::size_t len) {
    if (data == nullptr || len == 0) return {};
    std::size_t cap = sentinel_b64_encoded_size(len) + 1;
    std::string out(cap, '\0');
    std::size_t written = 0;
    if (sentinel_b64_encode(data, len, out.data(), cap, &written) != SENTINEL_OK) return {};
    out.resize(written);
    return out;
}

std::string random_alnum(std::size_t n) {
    static constexpr char kChars[] = "abcdefghijklmnopqrstuvwxyz0123456789";
    thread_local std::mt19937_64 rng{std::random_device{}()};
    std::uniform_int_distribution<std::size_t> dist(0, sizeof(kChars) - 2);
    std::string out;
    out.reserve(n);
    for (std::size_t i = 0; i < n; ++i) out.push_back(kChars[dist(rng)]);
    return out;
}

int random_rid() {
    thread_local std::mt19937_64 rng{std::random_device{}()};
    std::uniform_int_distribution<int> dist(10000, 90000);
    return dist(rng);
}

std::string join_trimmed(std::string_view a, std::string_view b, std::string_view c = {}) {
    auto trim = [](std::string_view s) {
        while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
        while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
        return s;
    };
    std::string out;
    for (std::string_view p : {trim(a), trim(b), trim(c)}) {
        if (!p.empty()) {
            if (!out.empty()) out.push_back(' ');
            out.append(p);
        }
    }
    return out;
}

void emit_event(
    wp_audio_event_fn cb,
    void *user_data,
    wp_transcription_event_kind_t kind,
    std::string_view text,
    std::string_view utterance_id = {},
    std::string_view language = {},
    std::string_view error_msg = {},
    bool is_final = false,
    std::int64_t revision = -1,
    std::int64_t audio_start_ms = -1,
    std::int64_t audio_duration_ms = -1,
    std::int64_t session_expires_at_ms = -1
) {
    if (cb == nullptr) return;
    wp_transcription_event_t ev{};
    ev.struct_size = static_cast<std::uint32_t>(sizeof(wp_transcription_event_t));
    ev.kind = kind;
    ev.text = wp_str_view_t{text.empty() ? nullptr : text.data(), text.size()};
    ev.utterance_id = wp_str_view_t{
        utterance_id.empty() ? nullptr : utterance_id.data(), utterance_id.size()
    };
    ev.language = wp_str_view_t{language.empty() ? nullptr : language.data(), language.size()};
    ev.error_message = wp_str_view_t{
        error_msg.empty() ? nullptr : error_msg.data(), error_msg.size()
    };
    ev.is_final = is_final ? 1 : 0;
    ev.revision = revision;
    ev.audio_start_ms = audio_start_ms;
    ev.audio_duration_ms = audio_duration_ms;
    ev.session_expires_at_ms = session_expires_at_ms;
    cb(&ev, user_data);
}

std::int64_t seconds_json_to_ms(yyjson_val *val) noexcept {
    if (val == nullptr) return -1;
    double sec = -1.0;
    if (yyjson_is_real(val)) sec = yyjson_get_real(val);
    else if (yyjson_is_int(val)) sec = static_cast<double>(yyjson_get_sint(val));
    else if (yyjson_is_uint(val)) sec = static_cast<double>(yyjson_get_uint(val));
    if (sec < 0.0) return -1;
    return static_cast<std::int64_t>(sec * 1000.0 + 0.5);
}

std::uint32_t effective_timeout_ms(const wp_audio_config_t &cfg) noexcept {
    return cfg.timeout_ms > 0 ? cfg.timeout_ms : 10000u;
}

std::uint32_t default_file_timeout_ms(
    const wp_audio_config_t &cfg, double est_duration_sec
) noexcept {
    if (cfg.timeout_ms > 0) return cfg.timeout_ms;
    const double raw_ms =
        (est_duration_sec > 0.0) ? (est_duration_sec * 1000.0 + 30000.0) : 60000.0;
    return static_cast<std::uint32_t>(std::clamp(raw_ms, 60000.0, 300000.0));
}

bool contains_ci(std::string_view hay, std::string_view needle) noexcept {
    if (needle.empty() || hay.size() < needle.size()) return false;
    for (std::size_t i = 0; i + needle.size() <= hay.size(); ++i) {
        bool ok = true;
        for (std::size_t j = 0; j < needle.size(); ++j) {
            auto a = static_cast<unsigned char>(hay[i + j]);
            auto b = static_cast<unsigned char>(needle[j]);
            if (std::tolower(a) != std::tolower(b)) {
                ok = false;
                break;
            }
        }
        if (ok) return true;
    }
    return false;
}

std::uint32_t next_utf8_cp(std::string_view s, std::size_t &pos) noexcept {
    const auto b0 = static_cast<unsigned char>(s[pos]);
    if (b0 < 0x80) {
        ++pos;
        return b0;
    }
    if ((b0 & 0xE0) == 0xC0 && pos + 1 < s.size()) {
        const auto b1 = static_cast<unsigned char>(s[pos + 1]);
        if ((b1 & 0xC0) == 0x80) {
            pos += 2;
            return ((b0 & 0x1Fu) << 6) | (b1 & 0x3Fu);
        }
    } else if ((b0 & 0xF0) == 0xE0 && pos + 2 < s.size()) {
        const auto b1 = static_cast<unsigned char>(s[pos + 1]);
        const auto b2 = static_cast<unsigned char>(s[pos + 2]);
        if ((b1 & 0xC0) == 0x80 && (b2 & 0xC0) == 0x80) {
            pos += 3;
            return ((b0 & 0x0Fu) << 12) | ((b1 & 0x3Fu) << 6) | (b2 & 0x3Fu);
        }
    } else if ((b0 & 0xF8) == 0xF0 && pos + 3 < s.size()) {
        const auto b1 = static_cast<unsigned char>(s[pos + 1]);
        const auto b2 = static_cast<unsigned char>(s[pos + 2]);
        const auto b3 = static_cast<unsigned char>(s[pos + 3]);
        if ((b1 & 0xC0) == 0x80 && (b2 & 0xC0) == 0x80 && (b3 & 0xC0) == 0x80) {
            pos += 4;
            return ((b0 & 0x07u) << 18) | ((b1 & 0x3Fu) << 12) |
                   ((b2 & 0x3Fu) << 6) | (b3 & 0x3Fu);
        }
    }
    ++pos;
    return b0;
}

std::uint32_t fold_case_cp(std::uint32_t cp) noexcept {
    if (cp >= 'A' && cp <= 'Z') return cp + 0x20u;
    if (cp == 0x0130u || cp == 0x0131u) return 'i'; // Turkish dotted I / dotless i
    if ((cp >= 0x00C0u && cp <= 0x00D6u) || (cp >= 0x00D8u && cp <= 0x00DEu)) return cp + 0x20u;
    if (cp == 0x0178u) return 0x00FFu; // Latin capital Y with diaeresis
    if ((cp >= 0x0100u && cp <= 0x012Eu && (cp & 1u) == 0u) ||
        (cp >= 0x0132u && cp <= 0x0136u && (cp & 1u) == 0u) ||
        (cp >= 0x014Au && cp <= 0x0176u && (cp & 1u) == 0u)) {
        return cp + 1u;
    }
    if ((cp >= 0x0139u && cp <= 0x0147u && (cp & 1u) == 1u) ||
        (cp >= 0x0179u && cp <= 0x017Du && (cp & 1u) == 1u)) {
        return cp + 1u;
    }
    if (cp >= 0x0410u && cp <= 0x042Fu) return cp + 0x20u; // Cyrillic U+0410..U+042F
    if (cp >= 0x0400u && cp <= 0x040Fu) return cp + 0x50u; // Cyrillic U+0400..U+040F
    if ((cp >= 0x0391u && cp <= 0x03A1u) || (cp >= 0x03A3u && cp <= 0x03ABu)) return cp + 0x20u;
    return cp;
}

bool is_utterance_delim(unsigned char c) noexcept {
    return std::isspace(c) || c == ',' || c == '.' || c == '!' || c == '?' || c == ':' || c == ';';
}

bool extends_utterance_ci(std::string_view prev, std::string_view next) noexcept {
    auto strip_tail = [](std::string_view s) {
        while (!s.empty() && is_utterance_delim(static_cast<unsigned char>(s.back()))) {
            s.remove_suffix(1);
        }
        return s;
    };
    prev = strip_tail(prev);
    next = strip_tail(next);
    if (prev.empty() || next.empty()) return false;
    std::size_t ppos = 0;
    std::size_t npos = 0;
    while (ppos < prev.size()) {
        if (npos >= next.size()) return false;
        std::uint32_t pc = fold_case_cp(next_utf8_cp(prev, ppos));
        std::uint32_t nc = fold_case_cp(next_utf8_cp(next, npos));
        // Skip combining dot above (U+0307) produced by NFD decompositions of dotted I.
        while (ppos < prev.size()) {
            std::size_t peek = ppos;
            if (next_utf8_cp(prev, peek) == 0x0307u) ppos = peek;
            else break;
        }
        while (npos < next.size()) {
            std::size_t peek = npos;
            if (next_utf8_cp(next, peek) == 0x0307u) npos = peek;
            else break;
        }
        if (pc != nc) return false;
    }
    return npos == next.size() || is_utterance_delim(static_cast<unsigned char>(next[npos]));
}

std::string build_result_json(
    std::string_view provider,
    std::string_view text,
    std::string_view language,
    std::uint32_t sample_rate,
    std::size_t pushed_bytes,
    std::uint16_t channels,
    const std::vector<std::pair<std::string, std::string>> &segments
) {
    json::JsonBuilder jb;
    auto *root = jb.make_root_obj();
    jb.obj_add_str(root, "text", text);
    jb.obj_add_str(root, "provider", provider);
    if (!language.empty()) jb.obj_add_str(root, "language", language);
    else jb.obj_add_null(root, "language");
    jb.obj_add_i64(root, "sample_rate", static_cast<std::int64_t>(sample_rate));

    double duration_sec = 0.0;
    if (sample_rate > 0 && channels > 0) {
        duration_sec = static_cast<double>(pushed_bytes) /
                       (static_cast<double>(sample_rate) * static_cast<double>(channels) * 2.0);
    }
    yyjson_mut_val *dur_val = yyjson_mut_real(jb.doc(), duration_sec);
    yyjson_mut_obj_add(root, yyjson_mut_str(jb.doc(), "duration_seconds"), dur_val);

    auto *segs = jb.new_arr();
    for (const auto &[uid, seg_text] : segments) {
        if (seg_text.empty()) continue;
        auto *sobj = jb.new_obj();
        if (!uid.empty()) jb.obj_add_str(sobj, "utterance_id", uid);
        jb.obj_add_str(sobj, "text", seg_text);
        jb.arr_append(segs, sobj);
    }
    jb.obj_add_val(root, "segments", segs);
    jb.obj_add_val(root, "metadata", jb.new_obj());
    return jb.dump().value_or("{}");
}

struct WsGuard {
    wp_ws_t *handle = nullptr;
    WsGuard() = default;
    ~WsGuard() { reset(); }
    WsGuard(const WsGuard &) = delete;
    WsGuard &operator=(const WsGuard &) = delete;
    void reset(wp_ws_t *next = nullptr) noexcept {
        if (handle != nullptr) wp_ws_destroy(handle);
        handle = next;
    }
};

class CoroutineSpeechBase : public AudioStreamSession {
public:
    CoroutineSpeechBase(wp_cancel_token_t *cancel, const char *provider_name)
        : provider_name_(provider_name),
          cancel_token_(cancel),
          cancel_user_(cancel ? cancel->state : nullptr),
          done_signal_(std::make_shared<concurrency::CancelTokenState>()),
          bg_cancel_(std::make_shared<concurrency::CancelTokenState>()),
          bg_exited_(std::make_shared<concurrency::CancelTokenState>()) {}

    ~CoroutineSpeechBase() override { remove_cancel_hook(); }

    void request_stop() noexcept override {
        cancelled_.store(true, std::memory_order_release);
        signal_done();
        bg_cancel_->cancel();
    }

protected:
    void signal_done() noexcept {
        done_.store(true, std::memory_order_release);
        done_signal_->cancel();
    }

    void install_cancel_hook() {
        if (!cancel_user_ || cancel_sub_id_ != 0) return;
        std::weak_ptr<AudioStreamSession> weak = weak_from_this();
        cancel_sub_id_ = cancel_user_->subscribe([weak]() {
            if (auto self = weak.lock()) {
                self->request_stop();
            }
        });
        if (cancel_user_->is_cancelled()) {
            request_stop();
        }
    }

    void remove_cancel_hook() noexcept {
        if (cancel_user_ && cancel_sub_id_ != 0) {
            cancel_user_->unsubscribe(cancel_sub_id_);
            cancel_sub_id_ = 0;
        }
    }

    void record_bg_error(wp_status_t code, std::string msg) {
        std::lock_guard<std::mutex> lk(state_mu_);
        if (!has_err_.load(std::memory_order_acquire)) {
            err_code_ = code;
            err_msg_ = std::move(msg);
            has_err_.store(true, std::memory_order_release);
        }
    }

    async::Task<void> await_done_signal(
        async::Reactor *r, std::chrono::milliseconds timeout
    ) {
        if (r != nullptr && !done_.load(std::memory_order_acquire) &&
            !done_signal_->is_cancelled()) {
            (void)co_await r->sleep_for(timeout, done_signal_);
        }
    }

    async::Task<void> stop_and_await_bg(async::Reactor *r) {
        bg_cancel_->cancel();
        if (r != nullptr && bg_started_.load(std::memory_order_acquire) &&
            !bg_exited_->is_cancelled()) {
            (void)co_await r->sleep_for(std::chrono::seconds(5), bg_exited_);
        }
    }

    const char *provider_name_;
    wp_cancel_token_t *cancel_token_ = nullptr;
    std::shared_ptr<concurrency::CancelTokenState> cancel_user_;
    std::uint64_t cancel_sub_id_ = 0;
    std::shared_ptr<concurrency::CancelTokenState> done_signal_;
    std::shared_ptr<concurrency::CancelTokenState> bg_cancel_;
    std::shared_ptr<concurrency::CancelTokenState> bg_exited_;

    std::mutex state_mu_;
    std::atomic<bool> bg_started_{false};
    std::atomic<bool> finishing_{false};
    std::atomic<bool> done_{false};
    std::atomic<bool> cancelled_{false};
    std::atomic<bool> has_err_{false};
    wp_status_t err_code_ = WP_OK;
    std::string err_msg_;
    std::size_t pushed_bytes_ = 0;
};

class WsSpeechBase : public CoroutineSpeechBase {
public:
    using CoroutineSpeechBase::CoroutineSpeechBase;

protected:
    virtual void process_frame(std::string_view raw) = 0;
    virtual void on_unexpected_disconnect(std::string_view msg) {
        (void)msg;
    }

    async::Task<bool> recv_one_async(std::uint32_t timeout_ms, wp_error_t *err) {
        wp_owned_bytes_t payload{};
        std::uint32_t flags = 0;
        wp_status_t rc = co_await transport::ws_recv_async(
            ws_.handle, timeout_ms, bg_cancel_, &payload, &flags, err
        );
        if (rc != WP_OK) {
            if (done_.load(std::memory_order_acquire) ||
                (err && is_ws_timeout(rc, *err) && done_.load(std::memory_order_acquire))) {
                co_return true;
            }
            co_return false;
        }
        if ((flags & WP_WS_CLOSE) != 0) {
            wp_owned_bytes_free(&payload);
            if (!finishing_.load(std::memory_order_acquire) &&
                !done_.load(std::memory_order_acquire) &&
                !cancelled_.load(std::memory_order_acquire)) {
                record_bg_error(WP_ERR_STREAM, "WebSocket closed unexpectedly");
                on_unexpected_disconnect("WebSocket closed unexpectedly");
            }
            signal_done();
            co_return true;
        }
        std::string raw;
        if (payload.data != nullptr && payload.len > 0) {
            raw.assign(reinterpret_cast<const char *>(payload.data), payload.len);
        }
        wp_owned_bytes_free(&payload);
        if (!raw.empty()) process_frame(raw);
        co_return true;
    }

    static async::Task<void> ws_recv_loop_task(std::shared_ptr<WsSpeechBase> self) {
        int consecutive_fast_timeouts = 0;
        while (!self->done_.load(std::memory_order_acquire) &&
               !self->cancelled_.load(std::memory_order_acquire) &&
               !self->bg_cancel_->is_cancelled()) {
            ErrorGuard eg;
            const auto t0 = std::chrono::steady_clock::now();
            if (!(co_await self->recv_one_async(3000, &eg.e))) {
                if (self->bg_cancel_->is_cancelled() ||
                    self->done_.load(std::memory_order_acquire) ||
                    self->cancelled_.load(std::memory_order_acquire)) {
                    break;
                }
                const bool fast_timeout =
                    is_ws_timeout(eg.e.status, eg.e) &&
                    (std::chrono::steady_clock::now() - t0 < std::chrono::milliseconds(50));
                if (fast_timeout && ++consecutive_fast_timeouts < 3) {
                    continue;
                }
                if (!is_ws_timeout(eg.e.status, eg.e) || consecutive_fast_timeouts >= 3) {
                    std::string msg = eg.e.message ? eg.e.message : "WebSocket receive failed";
                    self->record_bg_error(
                        eg.e.status != WP_OK ? eg.e.status : WP_ERR_STREAM,
                        msg
                    );
                    if (!self->finishing_.load(std::memory_order_acquire)) {
                        self->on_unexpected_disconnect(msg);
                    }
                    self->signal_done();
                    break;
                }
                consecutive_fast_timeouts = 0;
            } else {
                consecutive_fast_timeouts = 0;
            }
        }
        self->bg_exited_->cancel();
        co_return;
    }

    void start_ws_recv_loop(async::Reactor *r) {
        if (r == nullptr) return;
        bg_started_.store(true, std::memory_order_release);
        auto self = std::static_pointer_cast<WsSpeechBase>(shared_from_this());
        async::spawn_task(*r, ws_recv_loop_task(std::move(self)), [](std::exception_ptr) {});
    }

    void ws_close_and_reset() noexcept {
        if (ws_.handle != nullptr) {
            wp_ws_close(ws_.handle, nullptr);
            ws_.reset();
        }
    }

    WsGuard ws_;
};

// -----------------------------------------------------------------------------
// ChatGPT Dictation WebSocket Engine
// -----------------------------------------------------------------------------

class ChatGPTSpeechSession final : public WsSpeechBase {
public:
    ChatGPTSpeechSession(
        SpeechAuthContext auth,
        wp_audio_config_t cfg,
        wp_audio_event_fn cb,
        void *user_data,
        wp_cancel_token_t *cancel
    )
        : WsSpeechBase(cancel, "chatgpt"),
          auth_(std::move(auth)),
          cfg_(cfg),
          language_(sv_c(cfg.language_hint)),
          cb_(cb),
          user_data_(user_data),
          session_uuid_(providers::generate_uuid_v4()),
          attempt_id_(providers::generate_uuid_v4()) {
        cfg_.language_hint = {};
        if (cfg_.sample_rate_hz == 0) cfg_.sample_rate_hz = 16000;
        if (cfg_.channels == 0) cfg_.channels = 1;
    }

    ~ChatGPTSpeechSession() override {
        request_stop();
        ws_.reset();
    }

    async::Task<wp_status_t> open_async(wp_error_t *err) override {
        install_cancel_hook();
        std::string token = auth_.access_token;
        if (token.empty()) {
            co_return wp::core::set_error(
                err, WP_ERR_ACCOUNT_PAUSED,
                "ChatGPT session access token is missing; verify the account", "chatgpt"
            );
        }
        std::string ws_origin = to_ws_origin(auth_.origin, "wss://chatgpt.com");
        std::string url = ws_origin + "/backend-api/dictation/v2/stream?client_type=web"
                          "&dictation_surface=composer&dictation_attempt_id=" +
                          providers::url_encode(attempt_id_);

        std::string cookie_hdr = providers::build_cookie_header(auth_.cookies);
        std::vector<std::pair<std::string, std::string>> headers = {
            {"Origin", auth_.origin.empty() ? "https://chatgpt.com" : auth_.origin},
            {"Referer", (auth_.origin.empty() ? "https://chatgpt.com" : auth_.origin) + "/"},
            {"Sec-WebSocket-Protocol", "chatgpt-dictation, openai-bearer." + token},
        };
        if (!cookie_hdr.empty()) headers.emplace_back("Cookie", cookie_hdr);

        wp_transport_config_t tcfg = auth_.transport_cfg;
        if (tcfg.struct_size == 0) wp_transport_config_init(&tcfg);
        if (is_loopback_origin(ws_origin)) tcfg.allow_private_ips = 1;
        if (cfg_.timeout_ms > 0) {
            tcfg.connect_timeout_ms = cfg_.timeout_ms;
            tcfg.read_timeout_ms = cfg_.timeout_ms;
        }

        wp_ws_t *raw_ws = nullptr;
        wp_status_t rc = co_await transport::ws_connect_async(
            std::move(url), std::move(headers), tcfg, cancel_user_, &raw_ws, err
        );
        if (rc != WP_OK || raw_ws == nullptr) co_return rc != WP_OK ? rc : WP_ERR_STREAM;
        ws_.reset(raw_ws);

        json::JsonBuilder jb;
        auto *root = jb.make_root_obj();
        jb.obj_add_str(root, "type", "session.start");
        jb.obj_add_str(root, "dictation_session_id", session_uuid_);
        jb.obj_add_str(root, "attempt_id", attempt_id_);
        auto *caps = jb.new_arr();
        jb.arr_append_str(caps, "server_stop_requested");
        jb.obj_add_val(root, "client_capabilities", caps);
        auto *scfg = jb.new_obj();
        jb.obj_add_str(scfg, "input_audio_format", "pcm16");
        jb.obj_add_i64(scfg, "sample_rate_hz", static_cast<std::int64_t>(cfg_.sample_rate_hz));
        jb.obj_add_i64(scfg, "num_channels", static_cast<std::int64_t>(cfg_.channels));
        jb.obj_add_i64(scfg, "max_buffer_size_bytes", 4 * 1024 * 1024);
        jb.obj_add_i64(scfg, "max_utterance_duration_ms", 30000);
        jb.obj_add_i64(scfg, "session_ttl_ms", 300000);
        jb.obj_add_str(scfg, "provider_mode", "streaming_sse");
        jb.obj_add_str(scfg, "transcript_delivery_mode", "segment");
        if (!language_.empty()) jb.obj_add_str(scfg, "language", language_);
        jb.obj_add_val(root, "config", scfg);

        auto start_json = jb.dump();
        if (!start_json.has_value()) {
            co_return wp::core::set_error(err, WP_ERR_OUT_OF_MEMORY, "Failed to build session.start");
        }
        std::vector<uint8_t> sbytes(start_json->begin(), start_json->end());
        rc = co_await transport::ws_send_async(
            ws_.handle, std::move(sbytes), WP_WS_TEXT, cancel_user_, err
        );
        if (rc != WP_OK) co_return rc;

        const std::uint32_t wait_ms = effective_timeout_ms(cfg_);
        for (int iter = 0; iter < 64 && !done_.load(std::memory_order_acquire); ++iter) {
            if (!(co_await recv_one_async(wait_ms, err))) {
                co_return (err && err->status != WP_OK) ? err->status : WP_ERR_TRANSCRIPTION;
            }
            if (started_.load(std::memory_order_acquire)) break;
        }
        start_ws_recv_loop(co_await async::current_reactor());
        co_return WP_OK;
    }

    async::Task<wp_status_t> push_async(std::vector<std::uint8_t> bytes, wp_error_t *err) override {
        if (bytes.empty()) co_return WP_OK;
        if (cancelled_.load(std::memory_order_acquire) || ws_.handle == nullptr) {
            co_return wp::core::set_error(
                err, WP_ERR_INVALID_STATE, "Audio stream is closed or cancelled", "chatgpt"
            );
        }
        pushed_bytes_ += bytes.size();
        std::string b64 = encode_base64(bytes.data(), bytes.size());
        json::JsonBuilder jb;
        auto *root = jb.make_root_obj();
        jb.obj_add_str(root, "type", "audio.append");
        jb.obj_add_str(root, "audio", b64);
        auto payload = jb.dump();
        if (!payload.has_value()) co_return wp::core::set_error(err, WP_ERR_OUT_OF_MEMORY, "OOM");
        std::vector<uint8_t> wbuf(payload->begin(), payload->end());
        co_return co_await transport::ws_send_async(
            ws_.handle, std::move(wbuf), WP_WS_TEXT, bg_cancel_, err
        );
    }

    async::Task<wp_status_t> finish_async(std::string &out_result_json, wp_error_t *err) override {
        finishing_.store(true, std::memory_order_release);
        if (ws_.handle != nullptr) {
            std::string close_msg = R"({"type":"session.close"})";
            std::vector<uint8_t> wbuf(close_msg.begin(), close_msg.end());
            (void)co_await transport::ws_send_async(
                ws_.handle, std::move(wbuf), WP_WS_TEXT, bg_cancel_, nullptr
            );
        }
        async::Reactor *r = co_await async::current_reactor();
        co_await await_done_signal(r, std::chrono::milliseconds(effective_timeout_ms(cfg_)));
        co_await stop_and_await_bg(r);
        ws_close_and_reset();
        remove_cancel_hook();

        if (has_err_.load(std::memory_order_acquire)) {
            co_return wp::core::set_error(err, err_code_, err_msg_, "chatgpt");
        }
        std::string full_text;
        std::vector<std::pair<std::string, std::string>> segments;
        {
            std::lock_guard<std::mutex> lk(state_mu_);
            full_text = current_text_locked();
            for (const auto &id : order_) {
                const auto &u = utterances_.at(id);
                std::string piece = !u.final.empty() ? u.final : u.partial;
                if (!piece.empty()) segments.emplace_back(id, piece);
            }
        }
        emit_event(cb_, user_data_, WP_TRANSCRIBE_DONE, full_text, {}, language_, {}, true);
        out_result_json = build_result_json(
            "chatgpt",
            full_text,
            language_,
            cfg_.sample_rate_hz,
            pushed_bytes_,
            cfg_.channels,
            segments
        );
        co_return WP_OK;
    }

    async::Task<wp_status_t> cancel_async(wp_error_t *) override {
        request_stop();
        async::Reactor *r = co_await async::current_reactor();
        co_await stop_and_await_bg(r);
        ws_close_and_reset();
        remove_cancel_hook();
        co_return WP_OK;
    }

private:
    struct Utt {
        std::string partial;
        std::string final;
        std::int64_t last_partial_rev = -1;
        std::int64_t last_final_rev = -1;
    };

    std::string current_text_locked() const {
        std::string out;
        for (const auto &id : order_) {
            const auto &u = utterances_.at(id);
            const std::string &piece = !u.final.empty() ? u.final : u.partial;
            if (!piece.empty()) {
                if (!out.empty()) out.push_back(' ');
                out.append(piece);
            }
        }
        return out;
    }

    void on_unexpected_disconnect(std::string_view msg) override {
        emit_event(cb_, user_data_, WP_TRANSCRIBE_DISCONNECTED, {}, {}, language_, msg);
    }

    void process_frame(std::string_view raw) override {
        auto doc = json::JsonDoc::parse(raw);
        if (!doc.has_value() || !yyjson_is_obj(doc->root())) return;
        yyjson_val *root = doc->root();
        auto mtype = json::JsonDoc::as_str(yyjson_obj_get(root, "type")).value_or("");
        std::string utt_key = std::string(
            json::JsonDoc::as_str(yyjson_obj_get(root, "utterance_id")).value_or("_default")
        );
        std::int64_t rev =
            json::JsonDoc::as_i64(yyjson_obj_get(root, "revision")).value_or(-1);
        std::int64_t cmp_rev = rev >= 0 ? rev : 0;

        yyjson_val *sess_obj = yyjson_obj_get(root, "session");
        std::int64_t expires_at_ms = -1;
        std::string_view sess_status;
        if (yyjson_is_obj(sess_obj)) {
            expires_at_ms =
                json::JsonDoc::as_i64(yyjson_obj_get(sess_obj, "expires_at_ms")).value_or(-1);
            sess_status = json::JsonDoc::as_str(yyjson_obj_get(sess_obj, "status")).value_or("");
            if (expires_at_ms >= 0) {
                session_expires_at_ms_.store(expires_at_ms, std::memory_order_release);
            }
        }
        if (expires_at_ms < 0) {
            expires_at_ms = session_expires_at_ms_.load(std::memory_order_acquire);
        }

        auto ensure_utt = [&](const std::string &k) -> Utt & {
            auto it = utterances_.find(k);
            if (it == utterances_.end()) {
                order_.push_back(k);
                return utterances_[k];
            }
            return it->second;
        };

        if (mtype == "session.started") {
            started_.store(true);
            std::string cur;
            {
                std::lock_guard<std::mutex> lk(state_mu_);
                cur = current_text_locked();
            }
            emit_event(
                cb_, user_data_, WP_TRANSCRIBE_SESSION_STARTED, cur, {}, language_, {}, false,
                -1, -1, -1, expires_at_ms
            );
            return;
        }
        if (mtype == "session.updated") {
            if (sess_status == "server_stop_requested") {
                std::string cur;
                {
                    std::lock_guard<std::mutex> lk(state_mu_);
                    cur = current_text_locked();
                }
                emit_event(
                    cb_, user_data_, WP_TRANSCRIBE_SERVER_STOP_REQUESTED, cur, {}, language_, {},
                    false, -1, -1, -1, expires_at_ms
                );
                signal_done();
            } else if (sess_status == "expired" || sess_status == "session_expired") {
                std::string cur;
                {
                    std::lock_guard<std::mutex> lk(state_mu_);
                    cur = current_text_locked();
                }
                emit_event(
                    cb_, user_data_, WP_TRANSCRIBE_SESSION_EXPIRED, cur, {}, language_,
                    "ChatGPT dictation session expired", false, -1, -1, -1, expires_at_ms
                );
                signal_done();
            }
            return;
        }
        if (mtype == "server.stop_requested" || mtype == "session.stop_requested") {
            std::string cur;
            {
                std::lock_guard<std::mutex> lk(state_mu_);
                cur = current_text_locked();
            }
            emit_event(
                cb_, user_data_, WP_TRANSCRIBE_SERVER_STOP_REQUESTED, cur, {}, language_, {},
                false, -1, -1, -1, expires_at_ms
            );
            signal_done();
            return;
        }
        if (mtype == "session.expired" || mtype == "session.timeout") {
            std::string cur;
            {
                std::lock_guard<std::mutex> lk(state_mu_);
                cur = current_text_locked();
            }
            emit_event(
                cb_, user_data_, WP_TRANSCRIBE_SESSION_EXPIRED, cur, {}, language_,
                "ChatGPT dictation session expired", false, -1, -1, -1, expires_at_ms
            );
            signal_done();
            return;
        }
        if (mtype == "speech.started") {
            std::string cur;
            {
                std::lock_guard<std::mutex> lk(state_mu_);
                ensure_utt(utt_key);
                cur = current_text_locked();
            }
            emit_event(
                cb_, user_data_, WP_TRANSCRIBE_SPEECH_STARTED, cur, utt_key, language_, {}, false,
                -1, -1, -1, expires_at_ms
            );
            return;
        }
        if (mtype == "speech.stopped") {
            std::string cur;
            {
                std::lock_guard<std::mutex> lk(state_mu_);
                cur = current_text_locked();
            }
            emit_event(
                cb_, user_data_, WP_TRANSCRIBE_SPEECH_STOPPED, cur, utt_key, language_, {}, false,
                -1, -1, -1, expires_at_ms
            );
            return;
        }
        if (mtype == "transcript.segment") {
            auto seg_text = json::JsonDoc::as_str(yyjson_obj_get(root, "text")).value_or("");
            std::string cur;
            bool updated = false;
            {
                std::lock_guard<std::mutex> lk(state_mu_);
                Utt &u = ensure_utt(utt_key);
                if (u.final.empty() && cmp_rev >= u.last_partial_rev) {
                    u.partial = join_trimmed(seg_text, "");
                    u.last_partial_rev = cmp_rev;
                    cur = current_text_locked();
                    updated = true;
                }
            }
            if (updated) {
                emit_event(
                    cb_, user_data_, WP_TRANSCRIBE_PARTIAL, cur, utt_key, language_, {}, false,
                    rev, -1, -1, expires_at_ms
                );
            }
            return;
        }
        if (mtype == "transcript.final") {
            auto fin_text = json::JsonDoc::as_str(yyjson_obj_get(root, "text")).value_or("");
            std::string cur;
            bool updated = false;
            {
                std::lock_guard<std::mutex> lk(state_mu_);
                Utt &u = ensure_utt(utt_key);
                if (cmp_rev >= u.last_final_rev) {
                    u.final = join_trimmed(fin_text, "");
                    u.partial.clear();
                    u.last_final_rev = cmp_rev;
                    cur = current_text_locked();
                    updated = true;
                }
            }
            if (updated) {
                emit_event(
                    cb_, user_data_, WP_TRANSCRIBE_FINAL, cur, utt_key, language_, {}, true,
                    rev, -1, -1, expires_at_ms
                );
            }
            return;
        }
        if (mtype == "session.done" || mtype == "transcript.done") {
            signal_done();
            return;
        }
        if (mtype == "session.error" || mtype == "transcript.failed") {
            yyjson_val *ev = yyjson_obj_get(doc->root(), "error");
            std::string msg = "ChatGPT dictation failed";
            if (auto ms = json::JsonDoc::as_str(yyjson_is_obj(ev) ? yyjson_obj_get(ev, "message") : ev)) {
                msg = std::string(*ms);
            }
            bool fatal = json::JsonDoc::as_bool(yyjson_obj_get(doc->root(), "fatal")).value_or(true);
            if (!fatal) {
                emit_event(cb_, user_data_, WP_TRANSCRIBE_WARNING, {}, {}, language_, msg);
                return;
            }
            record_bg_error(WP_ERR_TRANSCRIPTION, msg);
            emit_event(cb_, user_data_, WP_TRANSCRIBE_ERROR, {}, {}, language_, msg);
            signal_done();
        }
    }

    SpeechAuthContext auth_;
    wp_audio_config_t cfg_;
    std::string language_;
    wp_audio_event_fn cb_ = nullptr;
    void *user_data_ = nullptr;
    std::string session_uuid_;
    std::string attempt_id_;

    std::atomic<bool> started_{false};
    std::atomic<std::int64_t> session_expires_at_ms_{-1};
    std::vector<std::string> order_;
    std::map<std::string, Utt> utterances_;
};

// -----------------------------------------------------------------------------
// Claude Speech-to-Text WebSocket Engine
// -----------------------------------------------------------------------------

class ClaudeSpeechSession final : public WsSpeechBase {
public:
    ClaudeSpeechSession(
        SpeechAuthContext auth,
        wp_audio_config_t cfg,
        wp_audio_event_fn cb,
        void *user_data,
        wp_cancel_token_t *cancel
    )
        : WsSpeechBase(cancel, "claude"),
          auth_(std::move(auth)),
          cfg_(cfg),
          language_(sv_c(cfg.language_hint)),
          cb_(cb),
          user_data_(user_data) {
        cfg_.language_hint = {};
        if (cfg_.sample_rate_hz == 0) cfg_.sample_rate_hz = 16000;
        if (cfg_.channels == 0) cfg_.channels = 1;
        if (language_.empty()) language_ = "en-US";
    }

    ~ClaudeSpeechSession() override {
        request_stop();
        ws_.reset();
    }

    async::Task<wp_status_t> open_async(wp_error_t *err) override {
        install_cancel_hook();
        std::string ws_origin = to_ws_origin(auth_.origin, "wss://claude.ai");
        std::string_view enc = (cfg_.format == WP_AUDIO_OPUS) ? "opus" : "linear16";
        std::string url = ws_origin + "/api/ws/speech_to_text/voice_stream?encoding=" +
                          std::string(enc) +
                          "&sample_rate=" + std::to_string(cfg_.sample_rate_hz) +
                          "&channels=" + std::to_string(cfg_.channels) +
                          "&endpointing_ms=300&utterance_end_ms=1000&language=" +
                          providers::url_encode(language_) +
                          "&use_conversation_engine=true&stt_provider=deepgram-nova3"
                          "&keepalive_ack=true&client_platform=web_claude_ai"
                          "&speech_backend=claudeai-speech";
        if (!auth_.organization_uuid.empty()) {
            url += "&organization_uuid=" + providers::url_encode(auth_.organization_uuid);
        }

        std::string cookie_hdr = providers::build_cookie_header(auth_.cookies);
        std::vector<std::pair<std::string, std::string>> headers = {
            {"Origin", auth_.origin.empty() ? "https://claude.ai" : auth_.origin},
            {"Referer", (auth_.origin.empty() ? "https://claude.ai" : auth_.origin) + "/"},
        };
        if (!cookie_hdr.empty()) headers.emplace_back("Cookie", cookie_hdr);

        wp_transport_config_t tcfg = auth_.transport_cfg;
        if (tcfg.struct_size == 0) wp_transport_config_init(&tcfg);
        if (is_loopback_origin(ws_origin)) tcfg.allow_private_ips = 1;
        if (cfg_.timeout_ms > 0) {
            tcfg.connect_timeout_ms = cfg_.timeout_ms;
            tcfg.read_timeout_ms = cfg_.timeout_ms;
        }

        wp_ws_t *raw_ws = nullptr;
        wp_status_t rc = co_await transport::ws_connect_async(
            std::move(url), std::move(headers), tcfg, cancel_user_, &raw_ws, err
        );
        if (rc != WP_OK || raw_ws == nullptr) co_return rc != WP_OK ? rc : WP_ERR_STREAM;
        ws_.reset(raw_ws);
        emit_event(cb_, user_data_, WP_TRANSCRIBE_SESSION_STARTED, {}, {}, language_);
        start_ws_recv_loop(co_await async::current_reactor());
        co_return WP_OK;
    }

    async::Task<wp_status_t> push_async(std::vector<std::uint8_t> bytes, wp_error_t *err) override {
        if (bytes.empty()) co_return WP_OK;
        if (cancelled_.load(std::memory_order_acquire) || ws_.handle == nullptr) {
            co_return wp::core::set_error(
                err, WP_ERR_INVALID_STATE, "Audio stream is closed or cancelled", "claude"
            );
        }
        pushed_bytes_ += bytes.size();
        co_return co_await transport::ws_send_async(
            ws_.handle, std::move(bytes), WP_WS_BINARY, bg_cancel_, err
        );
    }

    async::Task<wp_status_t> finish_async(std::string &out_result_json, wp_error_t *err) override {
        finishing_.store(true, std::memory_order_release);
        if (ws_.handle != nullptr) {
            std::string close_msg = R"({"type":"CloseStream"})";
            std::vector<uint8_t> wbuf(close_msg.begin(), close_msg.end());
            (void)co_await transport::ws_send_async(
                ws_.handle, std::move(wbuf), WP_WS_TEXT, bg_cancel_, nullptr
            );
        }
        async::Reactor *r = co_await async::current_reactor();
        co_await await_done_signal(r, std::chrono::milliseconds(effective_timeout_ms(cfg_)));
        co_await stop_and_await_bg(r);
        ws_close_and_reset();
        remove_cancel_hook();

        if (has_err_.load(std::memory_order_acquire)) {
            co_return wp::core::set_error(err, err_code_, err_msg_, "claude");
        }

        std::string full_text;
        std::vector<std::pair<std::string, std::string>> segments;
        {
            std::lock_guard<std::mutex> lk(state_mu_);
            if (!interim_.empty()) {
                finalized_.push_back(interim_);
                interim_.clear();
            }
            for (const auto &s : finalized_) {
                if (!s.empty()) {
                    if (!full_text.empty()) full_text.push_back(' ');
                    full_text.append(s);
                    segments.emplace_back(std::string(), s);
                }
            }
        }
        emit_event(cb_, user_data_, WP_TRANSCRIBE_DONE, full_text, {}, language_, {}, true);
        out_result_json = build_result_json(
            "claude", full_text, language_, cfg_.sample_rate_hz, pushed_bytes_, cfg_.channels, segments
        );
        co_return WP_OK;
    }

    async::Task<wp_status_t> cancel_async(wp_error_t *) override {
        request_stop();
        async::Reactor *r = co_await async::current_reactor();
        co_await stop_and_await_bg(r);
        ws_close_and_reset();
        remove_cancel_hook();
        co_return WP_OK;
    }

private:
    std::string current_text_locked() const {
        std::string out;
        for (const auto &s : finalized_) {
            if (!s.empty()) {
                if (!out.empty()) out.push_back(' ');
                out.append(s);
            }
        }
        if (!interim_.empty()) {
            if (!out.empty()) out.push_back(' ');
            out.append(interim_);
        }
        return out;
    }

    void on_unexpected_disconnect(std::string_view msg) override {
        emit_event(cb_, user_data_, WP_TRANSCRIBE_DISCONNECTED, {}, {}, language_, msg);
    }

    void process_frame(std::string_view raw) override {
        auto doc = json::JsonDoc::parse(raw);
        if (!doc.has_value() || !yyjson_is_obj(doc->root())) return;
        yyjson_val *root = doc->root();
        auto mtype = json::JsonDoc::as_str(yyjson_obj_get(root, "type")).value_or("");
        if (mtype == "KeepAliveAck") return;

        auto extract_txt = [&]() -> std::string {
            for (const char *k : {"text", "transcript", "utterance", "data"}) {
                if (auto s = json::JsonDoc::as_str(yyjson_obj_get(root, k))) {
                    std::string trimmed = join_trimmed(*s, "");
                    if (!trimmed.empty()) return trimmed;
                }
            }
            return {};
        };

        if (mtype == "TranscriptInterim") {
            std::string t = extract_txt();
            std::string cur;
            {
                std::lock_guard<std::mutex> lk(state_mu_);
                interim_ = t;
                cur = current_text_locked();
            }
            emit_event(cb_, user_data_, WP_TRANSCRIBE_PARTIAL, cur, {}, language_, {}, false);
            return;
        }
        if (mtype == "TranscriptText") {
            std::string t = extract_txt();
            std::string cur;
            {
                std::lock_guard<std::mutex> lk(state_mu_);
                if (!t.empty()) {
                    if (utterance_active_ && !finalized_.empty() &&
                        extends_utterance_ci(finalized_.back(), t)) {
                        finalized_.back() = t;
                    } else {
                        finalized_.push_back(t);
                        utterance_active_ = true;
                    }
                    interim_.clear();
                }
                cur = current_text_locked();
            }
            emit_event(cb_, user_data_, WP_TRANSCRIBE_FINAL, cur, {}, language_, {}, true);
            return;
        }
        if (mtype == "TranscriptEndpoint") {
            std::string cur;
            bool committed = false;
            {
                std::lock_guard<std::mutex> lk(state_mu_);
                if (!interim_.empty()) {
                    if (utterance_active_ && !finalized_.empty() &&
                        extends_utterance_ci(finalized_.back(), interim_)) {
                        finalized_.back() = interim_;
                    } else {
                        finalized_.push_back(interim_);
                    }
                    interim_.clear();
                    committed = true;
                }
                utterance_active_ = false;
                cur = current_text_locked();
            }
            if (committed) {
                emit_event(cb_, user_data_, WP_TRANSCRIBE_FINAL, cur, {}, language_, {}, true);
            }
            emit_event(cb_, user_data_, WP_TRANSCRIBE_SPEECH_STOPPED, cur, {}, language_);
            return;
        }
        if (mtype == "TranscriptStreamEnd") {
            auto outcome = json::JsonDoc::as_str(yyjson_obj_get(root, "outcome")).value_or("");
            if (contains_ci(outcome, "timeout") || contains_ci(outcome, "expired")) {
                emit_event(
                    cb_, user_data_, WP_TRANSCRIBE_SESSION_EXPIRED, {}, {}, language_, outcome
                );
            } else if (contains_ci(outcome, "server_stop") || contains_ci(outcome, "stop_requested")) {
                emit_event(
                    cb_, user_data_, WP_TRANSCRIBE_SERVER_STOP_REQUESTED, {}, {}, language_, outcome
                );
            }
            signal_done();
            return;
        }
        if (mtype == "TranscriptError" || mtype == "error" || yyjson_obj_get(root, "error")) {
            std::string msg = std::string(
                json::JsonDoc::as_str(yyjson_obj_get(root, "message"))
                    .value_or("Claude speech-to-text failed")
            );
            record_bg_error(WP_ERR_TRANSCRIPTION, msg);
            emit_event(cb_, user_data_, WP_TRANSCRIBE_ERROR, {}, {}, language_, msg);
            signal_done();
        }
    }

    SpeechAuthContext auth_;
    wp_audio_config_t cfg_;
    std::string language_;
    wp_audio_event_fn cb_ = nullptr;
    void *user_data_ = nullptr;

    std::vector<std::string> finalized_;
    std::string interim_;
    bool utterance_active_ = false;
};

// -----------------------------------------------------------------------------
// Grok STT WebSocket Engine
// -----------------------------------------------------------------------------

class GrokSpeechSession final : public WsSpeechBase {
public:
    GrokSpeechSession(
        SpeechAuthContext auth,
        wp_audio_config_t cfg,
        wp_audio_event_fn cb,
        void *user_data,
        wp_cancel_token_t *cancel
    )
        : WsSpeechBase(cancel, "grok"),
          auth_(std::move(auth)),
          cfg_(cfg),
          language_(sv_c(cfg.language_hint)),
          cb_(cb),
          user_data_(user_data) {
        cfg_.language_hint = {};
        if (cfg_.sample_rate_hz == 0) cfg_.sample_rate_hz = 16000;
        if (cfg_.channels == 0) cfg_.channels = 1;
    }

    ~GrokSpeechSession() override {
        request_stop();
        ws_.reset();
    }

    async::Task<wp_status_t> open_async(wp_error_t *err) override {
        install_cancel_hook();
        std::string ws_origin = to_ws_origin(auth_.origin, "wss://grok.com");
        std::string url = ws_origin + "/ws/v1/stt?sample_rate=" +
                          std::to_string(cfg_.sample_rate_hz) +
                          "&encoding=pcm&interim_results=true&endpointing=100"
                          "&vad_threshold=0.05&model=grok-voice-transcribe-2.0";

        std::string cookie_hdr = providers::build_cookie_header(auth_.cookies);
        std::vector<std::pair<std::string, std::string>> headers = {
            {"Origin", auth_.origin.empty() ? "https://grok.com" : auth_.origin},
            {"Referer", (auth_.origin.empty() ? "https://grok.com" : auth_.origin) + "/"},
        };
        if (!cookie_hdr.empty()) headers.emplace_back("Cookie", cookie_hdr);

        wp_transport_config_t tcfg = auth_.transport_cfg;
        if (tcfg.struct_size == 0) wp_transport_config_init(&tcfg);
        if (is_loopback_origin(ws_origin)) tcfg.allow_private_ips = 1;
        if (cfg_.timeout_ms > 0) {
            tcfg.connect_timeout_ms = cfg_.timeout_ms;
            tcfg.read_timeout_ms = cfg_.timeout_ms;
        }

        wp_ws_t *raw_ws = nullptr;
        wp_status_t rc = co_await transport::ws_connect_async(
            std::move(url), std::move(headers), tcfg, cancel_user_, &raw_ws, err
        );
        if (rc != WP_OK || raw_ws == nullptr) co_return rc != WP_OK ? rc : WP_ERR_STREAM;
        ws_.reset(raw_ws);

        const std::uint32_t wait_ms = effective_timeout_ms(cfg_);
        for (int i = 0; i < 32 && !done_.load(std::memory_order_acquire); ++i) {
            if (!(co_await recv_one_async(wait_ms, err))) {
                co_return (err && err->status != WP_OK) ? err->status : WP_ERR_TRANSCRIPTION;
            }
            if (started_.load(std::memory_order_acquire)) break;
        }
        start_ws_recv_loop(co_await async::current_reactor());
        co_return WP_OK;
    }

    async::Task<wp_status_t> push_async(std::vector<std::uint8_t> bytes, wp_error_t *err) override {
        if (bytes.empty()) co_return WP_OK;
        if (cancelled_.load(std::memory_order_acquire) || ws_.handle == nullptr) {
            co_return wp::core::set_error(
                err, WP_ERR_INVALID_STATE, "Audio stream is closed or cancelled", "grok"
            );
        }
        pushed_bytes_ += bytes.size();
        co_return co_await transport::ws_send_async(
            ws_.handle, std::move(bytes), WP_WS_BINARY, bg_cancel_, err
        );
    }

    async::Task<wp_status_t> finish_async(std::string &out_result_json, wp_error_t *err) override {
        finishing_.store(true, std::memory_order_release);
        if (ws_.handle != nullptr) {
            std::string done_msg = R"({"type":"audio.done"})";
            std::vector<uint8_t> wbuf(done_msg.begin(), done_msg.end());
            (void)co_await transport::ws_send_async(
                ws_.handle, std::move(wbuf), WP_WS_TEXT, bg_cancel_, nullptr
            );
        }
        async::Reactor *r = co_await async::current_reactor();
        co_await await_done_signal(r, std::chrono::milliseconds(effective_timeout_ms(cfg_)));
        co_await stop_and_await_bg(r);
        ws_close_and_reset();
        remove_cancel_hook();

        if (has_err_.load(std::memory_order_acquire)) {
            co_return wp::core::set_error(err, err_code_, err_msg_, "grok");
        }

        std::string full_text;
        std::vector<std::pair<std::string, std::string>> segments;
        {
            std::lock_guard<std::mutex> lk(state_mu_);
            full_text = current_text_locked();
            if (!full_text.empty()) segments.emplace_back(std::string(), full_text);
        }
        emit_event(cb_, user_data_, WP_TRANSCRIBE_DONE, full_text, {}, language_, {}, true);
        out_result_json = build_result_json(
            "grok", full_text, language_, cfg_.sample_rate_hz, pushed_bytes_, cfg_.channels, segments
        );
        co_return WP_OK;
    }

    async::Task<wp_status_t> cancel_async(wp_error_t *) override {
        request_stop();
        async::Reactor *r = co_await async::current_reactor();
        co_await stop_and_await_bg(r);
        ws_close_and_reset();
        remove_cancel_hook();
        co_return WP_OK;
    }

private:
    std::string current_text_locked() const {
        return join_trimmed(finalized_, chunk_, interim_);
    }

    void on_unexpected_disconnect(std::string_view msg) override {
        emit_event(cb_, user_data_, WP_TRANSCRIBE_DISCONNECTED, {}, {}, language_, msg);
    }

    void process_frame(std::string_view raw) override {
        auto doc = json::JsonDoc::parse(raw);
        if (!doc.has_value() || !yyjson_is_obj(doc->root())) return;
        yyjson_val *root = doc->root();
        auto mtype = json::JsonDoc::as_str(yyjson_obj_get(root, "type")).value_or("");

        if (mtype == "transcript.created") {
            started_.store(true);
            emit_event(cb_, user_data_, WP_TRANSCRIBE_SESSION_STARTED, {}, {}, language_);
            return;
        }
        if (mtype == "transcript.partial") {
            std::string txt = join_trimmed(
                json::JsonDoc::as_str(yyjson_obj_get(root, "text")).value_or(""), ""
            );
            auto det_lang = json::JsonDoc::as_str(yyjson_obj_get(root, "language")).value_or("");
            std::string ev_lang = !det_lang.empty() ? std::string(det_lang) : language_;
            std::int64_t start_ms = seconds_json_to_ms(yyjson_obj_get(root, "start"));
            std::int64_t dur_ms = seconds_json_to_ms(yyjson_obj_get(root, "duration"));
            bool is_final = json::JsonDoc::as_bool(yyjson_obj_get(root, "is_final")).value_or(false);
            bool speech_final =
                json::JsonDoc::as_bool(yyjson_obj_get(root, "speech_final")).value_or(false);
            std::string cur;
            wp_transcription_event_kind_t ev_kind = WP_TRANSCRIBE_PARTIAL;
            bool ev_final = false;
            {
                std::lock_guard<std::mutex> lk(state_mu_);
                if (!is_final) {
                    interim_ = txt;
                } else if (!speech_final) {
                    if (!chunk_.empty() && extends_utterance_ci(chunk_, txt)) {
                        chunk_ = txt;
                    } else {
                        chunk_ = join_trimmed(chunk_, txt);
                    }
                    interim_.clear();
                } else {
                    if (!chunk_.empty() && extends_utterance_ci(chunk_, txt)) {
                        finalized_ = join_trimmed(finalized_, txt);
                    } else {
                        finalized_ = join_trimmed(finalized_, chunk_, txt);
                    }
                    chunk_.clear();
                    interim_.clear();
                    ev_kind = WP_TRANSCRIBE_FINAL;
                    ev_final = true;
                }
                if (!det_lang.empty()) language_ = std::string(det_lang);
                cur = current_text_locked();
            }
            emit_event(
                cb_, user_data_, ev_kind, cur, {}, ev_lang, {}, ev_final, -1, start_ms, dur_ms
            );
            return;
        }
        if (mtype == "transcript.done") {
            std::string done_txt = join_trimmed(
                json::JsonDoc::as_str(yyjson_obj_get(root, "text")).value_or(""), ""
            );
            std::int64_t dur_ms = seconds_json_to_ms(yyjson_obj_get(root, "duration"));
            std::string cur_lang;
            {
                std::lock_guard<std::mutex> lk(state_mu_);
                if (!done_txt.empty()) {
                    finalized_ = done_txt;
                    chunk_.clear();
                    interim_.clear();
                }
                cur_lang = language_;
            }
            if (dur_ms >= 0) {
                emit_event(
                    cb_, user_data_, WP_TRANSCRIBE_FINAL, done_txt, {}, cur_lang, {}, true,
                    -1, -1, dur_ms
                );
            }
            signal_done();
            return;
        }
        if (mtype == "error" || yyjson_obj_get(root, "error")) {
            std::string msg = std::string(
                json::JsonDoc::as_str(yyjson_obj_get(root, "message"))
                    .value_or("Grok speech-to-text failed")
            );
            record_bg_error(WP_ERR_TRANSCRIPTION, msg);
            emit_event(cb_, user_data_, WP_TRANSCRIBE_ERROR, {}, {}, language_, msg);
            signal_done();
        }
    }

    SpeechAuthContext auth_;
    wp_audio_config_t cfg_;
    std::string language_;
    wp_audio_event_fn cb_ = nullptr;
    void *user_data_ = nullptr;

    std::atomic<bool> started_{false};
    std::string finalized_;
    std::string chunk_;
    std::string interim_;
};

// -----------------------------------------------------------------------------
// Gemini WebChannel v8 / S3 Protobuf Speech Engine
// -----------------------------------------------------------------------------

class GeminiSpeechSession final : public CoroutineSpeechBase {
public:
    GeminiSpeechSession(
        SpeechAuthContext auth,
        wp_audio_config_t cfg,
        wp_audio_event_fn cb,
        void *user_data,
        wp_cancel_token_t *cancel
    )
        : CoroutineSpeechBase(cancel, "gemini"),
          auth_(std::move(auth)),
          cfg_(cfg),
          cb_(cb),
          user_data_(user_data),
          rid_(random_rid()),
          uplink_wake_(std::make_shared<concurrency::CancelTokenState>()),
          uplink_exited_(std::make_shared<concurrency::CancelTokenState>()) {
        std::string hint = sv_c(cfg_.language_hint);
        cfg_.language_hint = {};
        if (cfg_.sample_rate_hz == 0) cfg_.sample_rate_hz = 16000;
        if (cfg_.channels == 0) cfg_.channels = 1;
        resolved_lang_ = normalize_gemini_language(
            hint.empty() ? auth_.language : hint, "en-US"
        );
        base_url_ = to_http_origin(auth_.origin, "https://speechs3proto2-pa.clients6.google.com") +
                    "/s3web/prod/streaming/channel";
    }

    ~GeminiSpeechSession() override {
        request_stop();
    }

    async::Task<wp_status_t> open_async(wp_error_t *err) override {
        install_cancel_hook();
        wp_transport_config_t tcfg = auth_.transport_cfg;
        if (tcfg.struct_size == 0) wp_transport_config_init(&tcfg);
        if (is_loopback_origin(base_url_)) tcfg.allow_private_ips = 1;

        std::string origin_base =
            base_url_.substr(0, base_url_.find("/s3web/prod/streaming/channel"));
        wp_transport_t *raw_tr = nullptr;
        wp_status_t rc = wp_transport_create(
            nullptr, providers::c_from_sv(origin_base), &tcfg, nullptr, &raw_tr, err
        );
        if (rc != WP_OK || raw_tr == nullptr) co_return rc != WP_OK ? rc : WP_ERR_STREAM;
        transport_.reset(raw_tr);

        // 1. WebChannel v8 Handshake
        std::string hs_url = base_url_ + "?VER=8&RID=" + std::to_string(rid_) +
                             "&CVER=22&X-HTTP-Session-Id=gsessionid&zx=" + random_alnum(12) + "&t=1";
        providers::HttpRespGuard hs_resp;
        rc = co_await providers::http_send_raw_async(
            transport_.handle,
            "POST",
            std::move(hs_url),
            base_headers(true),
            auth_.cookies,
            "count=0",
            true,
            cancel_token_,
            hs_resp,
            nullptr,
            err
        );
        if (rc != WP_OK) co_return rc;

        wp_str_view_t gsid =
            wp_http_response_header(&hs_resp.raw, providers::c_from_sv("x-http-session-id"));
        if (gsid.data && gsid.len > 0) gsessionid_.assign(gsid.data, gsid.len);

        WebChannelFrameDecoder dec;
        for (const auto &frame_json : dec.feed(hs_resp.text())) {
            if (auto s = extract_sid_from_webchannel_json(frame_json)) {
                sid_ = *s;
                break;
            }
        }
        if (sid_.empty()) {
            co_return wp::core::set_error(
                err, WP_ERR_TRANSCRIPTION, "Gemini WebChannel handshake returned no SID", "gemini"
            );
        }

        // 2. Start reactor-native background downlink GET stream
        async::Reactor *r = co_await async::current_reactor();
        if (r != nullptr) {
            bg_started_.store(true, std::memory_order_release);
            auto self = std::static_pointer_cast<GeminiSpeechSession>(shared_from_this());
            async::spawn_task(*r, run_downlink_task(std::move(self)), [](std::exception_ptr) {});
        }

        // 3. Uplink S3 InitRequest (+ 44-byte streaming WAV header batched into 1 POST)
        auto init_pb = encode_s3_init_request(
            resolved_lang_,
            cfg_.format == WP_AUDIO_PCM16 ? WP_AUDIO_WAV : cfg_.format,
            cfg_.sample_rate_hz,
            cfg_.channels,
            {},
            kGeminiS3Service,
            kGeminiS3AppId,
            err
        );
        if (!init_pb.has_value()) {
            co_await stop_and_await_bg(r);
            co_return WP_ERR_INVALID_ARG;
        }
        std::vector<std::vector<std::uint8_t>> init_batch;
        init_batch.push_back(std::move(*init_pb));
        if (cfg_.format == WP_AUDIO_PCM16) {
            auto hdr = streaming_wav_header(cfg_.sample_rate_hz, cfg_.channels);
            init_batch.push_back(encode_s3_audio_chunk(hdr.data(), hdr.size()));
        }
        rc = co_await send_uplink_batch_async(std::move(init_batch), err);
        if (rc != WP_OK) {
            co_await stop_and_await_bg(r);
            co_return rc;
        }
        if (r != nullptr) {
            uplink_started_.store(true, std::memory_order_release);
            auto self = std::static_pointer_cast<GeminiSpeechSession>(shared_from_this());
            async::spawn_task(*r, run_uplink_task(std::move(self)), [](std::exception_ptr) {});
        }
        emit_event(cb_, user_data_, WP_TRANSCRIBE_SESSION_STARTED, {}, {}, resolved_lang_);
        co_return WP_OK;
    }

    async::Task<wp_status_t> push_async(std::vector<std::uint8_t> bytes, wp_error_t *err) override {
        if (bytes.empty()) co_return WP_OK;
        if (cancelled_.load(std::memory_order_acquire)) {
            co_return wp::core::set_error(err, WP_ERR_CANCELLED, "Gemini audio stream cancelled", "gemini");
        }
        if (has_err_.load(std::memory_order_acquire)) {
            std::lock_guard<std::mutex> lk(state_mu_);
            co_return wp::core::set_error(err, err_code_, err_msg_, "gemini");
        }
        pushed_bytes_ += bytes.size();
        auto frame = encode_s3_audio_chunk(bytes.data(), bytes.size());
        if (!uplink_started_.load(std::memory_order_acquire)) {
            std::vector<std::vector<std::uint8_t>> single;
            single.push_back(std::move(frame));
            co_return co_await send_uplink_batch_async(std::move(single), err);
        }
        std::shared_ptr<concurrency::CancelTokenState> wake;
        {
            std::lock_guard<std::mutex> lk(uplink_mu_);
            uplink_queue_.push_back(std::move(frame));
            wake = uplink_wake_;
        }
        if (wake) wake->cancel();
        co_return WP_OK;
    }

    async::Task<wp_status_t> finish_async(std::string &out_result_json, wp_error_t *err) override {
        finishing_.store(true, std::memory_order_release);
        async::Reactor *r = co_await async::current_reactor();
        if (!cancelled_.load(std::memory_order_acquire)) {
            auto eod = encode_s3_end_of_data();
            if (uplink_started_.load(std::memory_order_acquire)) {
                std::shared_ptr<concurrency::CancelTokenState> wake;
                {
                    std::lock_guard<std::mutex> lk(uplink_mu_);
                    uplink_queue_.push_back(std::move(eod));
                    uplink_end_queued_.store(true, std::memory_order_release);
                    wake = uplink_wake_;
                }
                if (wake) wake->cancel();
                if (r != nullptr && !uplink_exited_->is_cancelled()) {
                    (void)co_await r->sleep_for(
                        std::chrono::milliseconds(effective_timeout_ms(cfg_)), uplink_exited_
                    );
                }
            } else {
                std::vector<std::vector<std::uint8_t>> single;
                single.push_back(std::move(eod));
                (void)co_await send_uplink_batch_async(std::move(single), nullptr);
            }
        }
        co_await await_done_signal(r, std::chrono::milliseconds(effective_timeout_ms(cfg_)));
        co_await stop_all_bg(r);
        remove_cancel_hook();

        if (has_err_.load(std::memory_order_acquire)) {
            co_return wp::core::set_error(err, err_code_, err_msg_, "gemini");
        }

        std::string full_text;
        std::vector<std::pair<std::string, std::string>> segments;
        {
            std::lock_guard<std::mutex> lk(state_mu_);
            if (!interim_.empty()) {
                finalized_.push_back(interim_);
                interim_.clear();
            }
            for (const auto &s : finalized_) {
                if (!s.empty()) {
                    if (!full_text.empty()) full_text.push_back(' ');
                    full_text.append(s);
                    segments.emplace_back(std::string(), s);
                }
            }
        }
        emit_event(cb_, user_data_, WP_TRANSCRIBE_DONE, full_text, {}, resolved_lang_, {}, true);
        out_result_json = build_result_json(
            "gemini",
            full_text,
            resolved_lang_,
            cfg_.sample_rate_hz,
            pushed_bytes_,
            cfg_.channels,
            segments
        );
        co_return WP_OK;
    }

    async::Task<wp_status_t> cancel_async(wp_error_t *) override {
        request_stop();
        std::shared_ptr<concurrency::CancelTokenState> wake;
        {
            std::lock_guard<std::mutex> lk(uplink_mu_);
            uplink_queue_.clear();
            wake = uplink_wake_;
        }
        if (wake) wake->cancel();
        async::Reactor *r = co_await async::current_reactor();
        co_await stop_all_bg(r);
        remove_cancel_hook();
        co_return WP_OK;
    }

private:
    std::vector<std::pair<std::string, std::string>> base_headers(bool form) const {
        std::string origin = is_loopback_origin(auth_.origin) ? auth_.origin : "https://gemini.google.com";
        std::vector<std::pair<std::string, std::string>> hdrs = {
            {"Origin", origin},
            {"Referer", origin + "/"},
            {"X-Goog-AuthUser", auth_.auth_user.empty() ? "0" : auth_.auth_user},
            {"X-Goog-Encode-Response-If-Executable", "base64"},
            {"X-WebChannel-Content-Type", "application/x-protobuf"},
        };
        if (form) hdrs.emplace_back("Content-Type", "application/x-www-form-urlencoded");
        if (!auth_.speech_api_key.empty()) hdrs.emplace_back("X-Goog-Api-Key", auth_.speech_api_key);
        if (auto sap = build_sapisidhash(auth_.cookies, "https://gemini.google.com")) {
            hdrs.emplace_back("Authorization", *sap);
        }
        return hdrs;
    }

    async::Task<void> stop_all_bg(async::Reactor *r) {
        std::shared_ptr<concurrency::CancelTokenState> wake;
        {
            std::lock_guard<std::mutex> lk(uplink_mu_);
            wake = uplink_wake_;
        }
        if (wake) wake->cancel();
        bg_cancel_->cancel();
        if (r != nullptr && uplink_started_.load(std::memory_order_acquire) &&
            !uplink_exited_->is_cancelled()) {
            (void)co_await r->sleep_for(std::chrono::seconds(5), uplink_exited_);
        }
        if (r != nullptr && bg_started_.load(std::memory_order_acquire) &&
            !bg_exited_->is_cancelled()) {
            (void)co_await r->sleep_for(std::chrono::seconds(5), bg_exited_);
        }
    }

    async::Task<wp_status_t> send_uplink_batch_async(
        std::vector<std::vector<std::uint8_t>> pbs, wp_error_t *err
    ) {
        if (pbs.empty()) co_return WP_OK;
        std::string url;
        std::string body;
        {
            std::lock_guard<std::mutex> lk(uplink_mu_);
            ++rid_;
            ++aid_;
            int cur_ofs = ofs_;
            ofs_ += static_cast<int>(pbs.size());
            url = base_url_ + "?VER=8&gsessionid=" +
                  providers::url_encode(gsessionid_) + "&SID=" +
                  providers::url_encode(sid_) + "&RID=" + std::to_string(rid_) +
                  "&AID=" + std::to_string(aid_) + "&zx=" + random_alnum(12) + "&t=1";
            body = "count=" + std::to_string(pbs.size()) + "&ofs=" + std::to_string(cur_ofs);
            for (std::size_t i = 0; i < pbs.size(); ++i) {
                std::string b64 = encode_base64(pbs[i].data(), pbs[i].size());
                body += "&req" + std::to_string(i) + "___data__=" + providers::url_encode(b64);
            }
        }

        wp_cancel_token local_cancel{bg_cancel_, Allocator::system()};
        providers::HttpRespGuard resp;
        co_return co_await providers::http_send_raw_async(
            transport_.handle,
            "POST",
            std::move(url),
            base_headers(true),
            auth_.cookies,
            std::move(body),
            true,
            &local_cancel,
            resp,
            nullptr,
            err
        );
    }

    static async::Task<void> run_uplink_task(std::shared_ptr<GeminiSpeechSession> self) {
        async::Reactor *r = co_await async::current_reactor();
        while (!self->cancelled_.load(std::memory_order_acquire) &&
               !self->bg_cancel_->is_cancelled()) {
            std::vector<std::vector<std::uint8_t>> batch;
            std::shared_ptr<concurrency::CancelTokenState> wake;
            bool end_after = false;
            constexpr std::size_t kMaxUplinkBatchBytes = 256u * 1024u;
            constexpr std::size_t kMaxUplinkBatchFrames = 16u;
            std::size_t batch_bytes = 0;
            {
                std::lock_guard<std::mutex> lk(self->uplink_mu_);
                while (!self->uplink_queue_.empty()) {
                    const std::size_t next_sz = self->uplink_queue_.front().size();
                    if (!batch.empty() &&
                        (batch.size() >= kMaxUplinkBatchFrames ||
                         batch_bytes + next_sz > kMaxUplinkBatchBytes)) {
                        break;
                    }
                    batch_bytes += next_sz;
                    batch.push_back(std::move(self->uplink_queue_.front()));
                    self->uplink_queue_.pop_front();
                }
                end_after = self->uplink_end_queued_.load(std::memory_order_acquire);
                if (batch.empty() && !end_after) {
                    wake = std::make_shared<concurrency::CancelTokenState>();
                    self->uplink_wake_ = wake;
                }
            }
            if (batch.empty()) {
                if (end_after) break;
                if (r != nullptr && wake) {
                    (void)co_await r->sleep_for(std::chrono::seconds(30), wake);
                }
                continue;
            }
            ErrorGuard eg;
            wp_status_t rc = co_await self->send_uplink_batch_async(std::move(batch), &eg.e);
            if (rc != WP_OK) {
                if (!self->cancelled_.load(std::memory_order_acquire) &&
                    !self->bg_cancel_->is_cancelled()) {
                    std::string msg =
                        (eg.e.message && eg.e.message[0]) ? eg.e.message : "Gemini uplink error";
                    self->record_bg_error(eg.e.status != WP_OK ? eg.e.status : rc, msg);
                    self->signal_done();
                }
                break;
            }
            if (end_after) {
                bool empty = false;
                {
                    std::lock_guard<std::mutex> lk(self->uplink_mu_);
                    empty = self->uplink_queue_.empty();
                }
                if (empty) break;
            }
        }
        self->uplink_exited_->cancel();
        co_return;
    }

    static async::Task<void> run_downlink_task(std::shared_ptr<GeminiSpeechSession> self) {
        std::string dl_url = self->base_url_ + "?gsessionid=" + providers::url_encode(self->gsessionid_) +
                             "&VER=8&RID=rpc&SID=" + providers::url_encode(self->sid_) +
                             "&AID=0&CI=0&TYPE=xmlhttp&zx=" + random_alnum(12) + "&t=1";

        struct Ctx {
            GeminiSpeechSession *self;
            WebChannelFrameDecoder dec;
        } ctx{self.get(), WebChannelFrameDecoder()};

        auto on_chunk = [](wp_bytes_view_t chunk, void *ud) -> int {
            auto *c = static_cast<Ctx *>(ud);
            if (c->self->cancelled_.load(std::memory_order_acquire) ||
                c->self->done_.load(std::memory_order_acquire)) {
                return 1;
            }
            std::string_view sv(reinterpret_cast<const char *>(chunk.data), chunk.len);
            for (const auto &frame_json : c->dec.feed(sv)) {
                for (const auto &pb : extract_s3_payloads_from_webchannel_json(frame_json)) {
                    c->self->handle_s3(pb.data(), pb.size());
                }
            }
            return c->self->done_.load(std::memory_order_acquire) ? 1 : 0;
        };

        wp_cancel_token local_cancel{self->bg_cancel_, Allocator::system()};
        ErrorGuard eg;
        wp_status_t rc = co_await providers::http_stream_async(
            self->transport_.handle,
            "GET",
            std::move(dl_url),
            self->base_headers(false),
            self->auth_.cookies,
            {},
            true,
            &local_cancel,
            nullptr,
            on_chunk,
            nullptr,
            &ctx,
            nullptr,
            &eg.e
        );
        if (rc != WP_OK && !self->done_.load(std::memory_order_acquire) &&
            !self->cancelled_.load(std::memory_order_acquire) &&
            !self->bg_cancel_->is_cancelled()) {
            std::string msg = eg.e.message ? eg.e.message : "Gemini WebChannel stream error";
            self->record_bg_error(eg.e.status != WP_OK ? eg.e.status : rc, msg);
            if (!self->finishing_.load(std::memory_order_acquire)) {
                emit_event(
                    self->cb_, self->user_data_, WP_TRANSCRIBE_DISCONNECTED, {}, {},
                    self->resolved_lang_, msg
                );
            }
        }
        self->signal_done();
        self->bg_exited_->cancel();
        co_return;
    }

    std::string current_text_locked() const {
        std::string out;
        for (const auto &s : finalized_) {
            if (!s.empty()) {
                if (!out.empty()) out.push_back(' ');
                out.append(s);
            }
        }
        if (!interim_.empty()) {
            if (!out.empty()) out.push_back(' ');
            out.append(interim_);
        }
        return out;
    }

    void handle_s3(const std::uint8_t *pb, std::size_t len) {
        ErrorGuard eg;
        auto decoded = decode_s3_response(pb, len, &eg.e);
        if (!decoded.has_value()) return;
        if (decoded->status == 2) {
            std::string msg = decoded->error_message.empty()
                                  ? "Gemini S3 recognition error"
                                  : decoded->error_message;
            record_bg_error(WP_ERR_TRANSCRIPTION, msg);
            wp_transcription_event_kind_t ek =
                (contains_ci(msg, "timeout") || contains_ci(msg, "expired") ||
                 contains_ci(msg, "deadline"))
                    ? WP_TRANSCRIBE_SESSION_EXPIRED
                    : WP_TRANSCRIBE_ERROR;
            emit_event(cb_, user_data_, ek, {}, {}, resolved_lang_, msg);
            signal_done();
            return;
        }
        if (decoded->has_event) {
            if (decoded->event_kind == WP_TRANSCRIBE_SPEECH_STARTED) {
                std::string cur;
                {
                    std::lock_guard<std::mutex> lk(state_mu_);
                    cur = current_text_locked();
                }
                emit_event(
                    cb_, user_data_, WP_TRANSCRIBE_SPEECH_STARTED, cur, {}, resolved_lang_
                );
            } else if (decoded->event_kind == WP_TRANSCRIBE_PARTIAL &&
                       !decoded->text.empty()) {
                std::string cur;
                {
                    std::lock_guard<std::mutex> lk(state_mu_);
                    interim_ = decoded->text;
                    cur = current_text_locked();
                }
                emit_event(
                    cb_, user_data_, WP_TRANSCRIBE_PARTIAL, cur, {}, resolved_lang_, {}, false
                );
            } else if (decoded->event_kind == WP_TRANSCRIBE_FINAL && !decoded->text.empty()) {
                std::string cur;
                {
                    std::lock_guard<std::mutex> lk(state_mu_);
                    finalized_.push_back(decoded->text);
                    interim_.clear();
                    cur = current_text_locked();
                }
                emit_event(
                    cb_, user_data_, WP_TRANSCRIBE_FINAL, cur, {}, resolved_lang_, {}, true
                );
            }
        }
        if (decoded->status == 1) {
            signal_done();
        }
    }

    SpeechAuthContext auth_;
    wp_audio_config_t cfg_;
    std::string resolved_lang_;
    std::string base_url_;
    wp_audio_event_fn cb_ = nullptr;
    void *user_data_ = nullptr;

    providers::TransportGuard transport_;
    int rid_ = 10000;
    int aid_ = 0;
    int ofs_ = 0;
    std::string gsessionid_;
    std::string sid_;
    std::mutex uplink_mu_;
    std::deque<std::vector<std::uint8_t>> uplink_queue_;
    std::shared_ptr<concurrency::CancelTokenState> uplink_wake_;
    std::shared_ptr<concurrency::CancelTokenState> uplink_exited_;
    std::atomic<bool> uplink_started_{false};
    std::atomic<bool> uplink_end_queued_{false};
    std::vector<std::string> finalized_;
    std::string interim_;
};

// Outer sync adapter holding a Shared reactor exclusively for blocking wp_audio_open_stream users
class SyncReactorSpeechSession final : public AudioStreamSession {
public:
    SyncReactorSpeechSession(
        std::unique_ptr<async::Reactor> reactor,
        std::shared_ptr<AudioStreamSession> inner
    )
        : sync_reactor_(std::move(reactor)), inner_(std::move(inner)) {}

    ~SyncReactorSpeechSession() override {
        if (inner_ && sync_reactor_) {
            (void)cancel(nullptr);
        }
        if (inner_) {
            inner_->request_stop();
        }
        sync_reactor_.reset();
        inner_.reset();
    }

    async::Task<wp_status_t> open_async(wp_error_t *err) override {
        co_return co_await inner_->open_async(err);
    }
    async::Task<wp_status_t> push_async(std::vector<std::uint8_t> bytes, wp_error_t *err) override {
        co_return co_await inner_->push_async(std::move(bytes), err);
    }
    async::Task<wp_status_t> finish_async(std::string &out_result_json, wp_error_t *err) override {
        co_return co_await inner_->finish_async(out_result_json, err);
    }
    async::Task<wp_status_t> cancel_async(wp_error_t *err) override {
        co_return co_await inner_->cancel_async(err);
    }

    wp_status_t open(wp_error_t *err) override {
        return run_sync(dispatch_open_coro(inner_, err));
    }
    wp_status_t push(const std::uint8_t *bytes, std::size_t len, wp_error_t *err) override {
        std::vector<std::uint8_t> buf;
        if (bytes != nullptr && len > 0) buf.assign(bytes, bytes + len);
        return run_sync(dispatch_push_coro(inner_, std::move(buf), err));
    }
    wp_status_t finish(std::string &out_result_json, wp_error_t *err) override {
        return run_sync(dispatch_finish_coro(inner_, &out_result_json, err));
    }
    wp_status_t cancel(wp_error_t *err) override {
        if (inner_) inner_->request_stop();
        return run_sync(dispatch_cancel_coro(inner_, err));
    }

private:
    static async::Task<wp_status_t> dispatch_open_coro(
        std::shared_ptr<AudioStreamSession> s, wp_error_t *err
    ) {
        co_return co_await s->open_async(err);
    }
    static async::Task<wp_status_t> dispatch_push_coro(
        std::shared_ptr<AudioStreamSession> s, std::vector<std::uint8_t> b, wp_error_t *err
    ) {
        co_return co_await s->push_async(std::move(b), err);
    }
    static async::Task<wp_status_t> dispatch_finish_coro(
        std::shared_ptr<AudioStreamSession> s, std::string *out, wp_error_t *err
    ) {
        co_return co_await s->finish_async(*out, err);
    }
    static async::Task<wp_status_t> dispatch_cancel_coro(
        std::shared_ptr<AudioStreamSession> s, wp_error_t *err
    ) {
        co_return co_await s->cancel_async(err);
    }

    wp_status_t run_sync(async::Task<wp_status_t> task) {
        if (!sync_reactor_ || !inner_) return WP_ERR_INVALID_STATE;
        auto prom = std::make_shared<std::promise<wp_status_t>>();
        auto fut = prom->get_future();
        async::spawn_task(
            *sync_reactor_,
            std::move(task),
            [prom](std::optional<wp_status_t> res, std::exception_ptr ex) {
                if (ex) {
                    prom->set_value(WP_ERR_PROVIDER);
                } else {
                    prom->set_value(res.value_or(WP_ERR_PROVIDER));
                }
            }
        );
        return fut.get();
    }

    std::unique_ptr<async::Reactor> sync_reactor_;
    std::shared_ptr<AudioStreamSession> inner_;
};

}  // namespace

std::string provider_audio_limits_json(wp_provider_type_t provider) {
    json::JsonBuilder jb;
    auto *root = jb.make_root_obj();
    auto *fmts = jb.new_arr();
    jb.arr_append_str(fmts, "pcm16");
    jb.arr_append_str(fmts, "wav");

    auto *channels = jb.new_arr();
    jb.arr_append_i64(channels, 1);

    auto *file_obj = jb.new_obj();
    auto *stream_obj = jb.new_obj();
    auto *kinds = jb.new_obj();

    auto copy_str_arr = [&](std::initializer_list<const char *> items) {
        auto *a = jb.new_arr();
        for (const char *s : items) jb.arr_append_str(a, s);
        return a;
    };

    switch (provider) {
        case WP_PROVIDER_CHATGPT: {
            // Live-probed on 2026-12-22 with real 16 kHz mono PCM16 speech (sample_en.wav):
            // - 4.50 MiB burst (147.46s): push accepted all bytes (230 partials), finish failed
            //   at 29.18s with WP_ERR_TRANSCRIPTION ("Streaming ASR failed before producing a final transcript.").
            // - 35.00s real-time paced utterance (1.07 MiB): push & finish succeeded (75 partials,
            //   1 final / 809 chars); 30s is requested client config, not a hard server cutoff.
            // - Session TTL: server advertises expires_at_ms ~299.85s after open; no proactive
            //   expiry event fires while idle, and finish after expiry fails with WP_ERR_TRANSCRIPTION
            //   ("Dictation session ... was not found.").
            jb.obj_add_str(root, "provider", "chatgpt");
            jb.obj_add_val(root, "supported_formats", fmts);
            jb.obj_add_i64(root, "default_sample_rate", 16000);
            jb.obj_add_i64(root, "default_channels", 1);
            jb.obj_add_null(root, "supported_sample_rates");
            jb.obj_add_val(root, "supported_channels", channels);
            jb.obj_add_null(root, "supported_languages");
            jb.obj_add_i64(root, "max_duration_seconds", 300);
            jb.obj_add_i64(root, "max_bytes", 4 * 1024 * 1024);
            jb.obj_add_i64(root, "max_buffer_bytes", 4 * 1024 * 1024);
            jb.obj_add_i64(root, "max_utterance_seconds", 30);
            jb.obj_add_i64(root, "session_ttl_ms", 300000);
            jb.obj_add_null(root, "silence_timeout_seconds");
            jb.obj_add_null(root, "max_concurrent_sessions");
            jb.obj_add_bool(root, "supports_language_hint", true);
            jb.obj_add_bool(root, "supports_auto_language", true);
            jb.obj_add_bool(root, "supports_live_stream", true);
            jb.obj_add_bool(root, "supports_partial_transcript", true);
            jb.obj_add_bool(root, "supports_final_transcript", true);
            jb.obj_add_bool(root, "supports_conversation_context", true);
            jb.obj_add_bool(root, "supports_audio_context_prompt", false);
            jb.obj_add_bool(root, "requires_resampling", false);

            jb.obj_add_val(file_obj, "supported_formats", copy_str_arr({"pcm16", "wav"}));
            jb.obj_add_i64(file_obj, "max_bytes", 4 * 1024 * 1024);
            jb.obj_add_i64(file_obj, "max_duration_seconds", 300);

            jb.obj_add_val(stream_obj, "supported_formats", copy_str_arr({"pcm16", "wav"}));
            jb.obj_add_i64(stream_obj, "max_buffer_bytes", 4 * 1024 * 1024);
            jb.obj_add_i64(stream_obj, "max_utterance_seconds", 30);
            jb.obj_add_i64(stream_obj, "session_ttl_ms", 300000);
            jb.obj_add_null(stream_obj, "silence_timeout_seconds");
            jb.obj_add_null(stream_obj, "max_concurrent_sessions");

            jb.obj_add_str(kinds, "max_bytes", "known");
            jb.obj_add_str(kinds, "max_duration_seconds", "known");
            jb.obj_add_str(kinds, "max_buffer_bytes", "known");
            jb.obj_add_str(kinds, "max_utterance_seconds", "known");
            jb.obj_add_str(kinds, "session_ttl_ms", "known");
            jb.obj_add_str(kinds, "silence_timeout_seconds", "unknown");
            jb.obj_add_str(kinds, "max_concurrent_sessions", "unknown");
            break;
        }
        case WP_PROVIDER_CLAUDE: {
            jb.obj_add_str(root, "provider", "claude");
            jb.arr_append_str(fmts, "opus");
            jb.obj_add_val(root, "supported_formats", fmts);
            jb.obj_add_i64(root, "default_sample_rate", 16000);
            jb.obj_add_i64(root, "default_channels", 1);
            jb.obj_add_null(root, "supported_sample_rates");
            jb.obj_add_val(root, "supported_channels", channels);
            jb.obj_add_null(root, "supported_languages");
            jb.obj_add_i64(root, "max_duration_seconds", 600);
            jb.obj_add_null(root, "max_bytes");
            jb.obj_add_null(root, "max_buffer_bytes");
            jb.obj_add_null(root, "max_utterance_seconds");
            jb.obj_add_null(root, "session_ttl_ms");
            jb.obj_add_null(root, "silence_timeout_seconds");
            jb.obj_add_null(root, "max_concurrent_sessions");
            jb.obj_add_bool(root, "supports_language_hint", true);
            jb.obj_add_bool(root, "supports_auto_language", true);
            jb.obj_add_bool(root, "supports_live_stream", true);
            jb.obj_add_bool(root, "supports_partial_transcript", true);
            jb.obj_add_bool(root, "supports_final_transcript", true);
            jb.obj_add_bool(root, "supports_conversation_context", true);
            jb.obj_add_bool(root, "supports_audio_context_prompt", false);
            jb.obj_add_bool(root, "requires_resampling", false);

            jb.obj_add_val(file_obj, "supported_formats", copy_str_arr({"pcm16", "wav", "opus"}));
            jb.obj_add_null(file_obj, "max_bytes");
            jb.obj_add_i64(file_obj, "max_duration_seconds", 600);

            jb.obj_add_val(stream_obj, "supported_formats", copy_str_arr({"pcm16", "wav", "opus"}));
            jb.obj_add_null(stream_obj, "max_buffer_bytes");
            jb.obj_add_null(stream_obj, "max_utterance_seconds");
            jb.obj_add_null(stream_obj, "session_ttl_ms");
            jb.obj_add_null(stream_obj, "silence_timeout_seconds");
            jb.obj_add_null(stream_obj, "max_concurrent_sessions");

            jb.obj_add_str(kinds, "max_bytes", "unknown");
            jb.obj_add_str(kinds, "max_duration_seconds", "known");
            jb.obj_add_str(kinds, "max_buffer_bytes", "unknown");
            jb.obj_add_str(kinds, "max_utterance_seconds", "unknown");
            jb.obj_add_str(kinds, "session_ttl_ms", "unknown");
            jb.obj_add_str(kinds, "silence_timeout_seconds", "unknown");
            jb.obj_add_str(kinds, "max_concurrent_sessions", "unknown");
            break;
        }
        case WP_PROVIDER_GEMINI: {
            jb.obj_add_str(root, "provider", "gemini");
            jb.arr_append_str(fmts, "webm_opus");
            jb.arr_append_str(fmts, "ogg_vorbis");
            jb.arr_append_str(fmts, "mp4_aac");
            jb.obj_add_val(root, "supported_formats", fmts);
            jb.obj_add_i64(root, "default_sample_rate", 16000);
            jb.obj_add_i64(root, "default_channels", 1);
            auto *sr = jb.new_arr();
            jb.arr_append_i64(sr, 16000);
            jb.obj_add_val(root, "supported_sample_rates", sr);
            jb.obj_add_val(root, "supported_channels", channels);
            jb.obj_add_null(root, "supported_languages");
            jb.obj_add_i64(root, "max_duration_seconds", 210);
            jb.obj_add_null(root, "max_bytes");
            jb.obj_add_null(root, "max_buffer_bytes");
            jb.obj_add_null(root, "max_utterance_seconds");
            jb.obj_add_null(root, "session_ttl_ms");
            jb.obj_add_i64(root, "silence_timeout_seconds", 30);
            jb.obj_add_null(root, "max_concurrent_sessions");
            jb.obj_add_bool(root, "supports_language_hint", true);
            jb.obj_add_bool(root, "supports_auto_language", false);
            jb.obj_add_bool(root, "supports_live_stream", true);
            jb.obj_add_bool(root, "supports_partial_transcript", true);
            jb.obj_add_bool(root, "supports_final_transcript", true);
            jb.obj_add_bool(root, "supports_conversation_context", false);
            jb.obj_add_bool(root, "supports_audio_context_prompt", false);
            jb.obj_add_bool(root, "requires_resampling", true);

            jb.obj_add_val(file_obj, "supported_formats", copy_str_arr({"pcm16", "wav", "webm_opus", "ogg_vorbis", "mp4_aac"}));
            jb.obj_add_null(file_obj, "max_bytes");
            jb.obj_add_i64(file_obj, "max_duration_seconds", 210);

            jb.obj_add_val(stream_obj, "supported_formats", copy_str_arr({"pcm16", "wav", "webm_opus", "ogg_vorbis", "mp4_aac"}));
            jb.obj_add_null(stream_obj, "max_buffer_bytes");
            jb.obj_add_null(stream_obj, "max_utterance_seconds");
            jb.obj_add_null(stream_obj, "session_ttl_ms");
            jb.obj_add_i64(stream_obj, "silence_timeout_seconds", 30);
            jb.obj_add_null(stream_obj, "max_concurrent_sessions");

            jb.obj_add_str(kinds, "max_bytes", "unknown");
            jb.obj_add_str(kinds, "max_duration_seconds", "known");
            jb.obj_add_str(kinds, "max_buffer_bytes", "unknown");
            jb.obj_add_str(kinds, "max_utterance_seconds", "unknown");
            jb.obj_add_str(kinds, "session_ttl_ms", "unknown");
            jb.obj_add_str(kinds, "silence_timeout_seconds", "known");
            jb.obj_add_str(kinds, "max_concurrent_sessions", "unknown");
            break;
        }
        case WP_PROVIDER_GROK:
        default: {
            jb.obj_add_str(root, "provider", "grok");
            jb.obj_add_val(root, "supported_formats", fmts);
            jb.obj_add_i64(root, "default_sample_rate", 16000);
            jb.obj_add_i64(root, "default_channels", 1);
            jb.obj_add_null(root, "supported_sample_rates");
            jb.obj_add_val(root, "supported_channels", channels);
            jb.obj_add_null(root, "supported_languages");
            jb.obj_add_null(root, "max_duration_seconds");
            jb.obj_add_null(root, "max_bytes");
            jb.obj_add_null(root, "max_buffer_bytes");
            jb.obj_add_null(root, "max_utterance_seconds");
            jb.obj_add_null(root, "session_ttl_ms");
            jb.obj_add_null(root, "silence_timeout_seconds");
            jb.obj_add_null(root, "max_concurrent_sessions");
            jb.obj_add_bool(root, "supports_language_hint", false);
            jb.obj_add_bool(root, "supports_auto_language", true);
            jb.obj_add_bool(root, "supports_live_stream", true);
            jb.obj_add_bool(root, "supports_partial_transcript", true);
            jb.obj_add_bool(root, "supports_final_transcript", true);
            jb.obj_add_bool(root, "supports_conversation_context", false);
            jb.obj_add_bool(root, "supports_audio_context_prompt", false);
            jb.obj_add_bool(root, "requires_resampling", false);

            jb.obj_add_val(file_obj, "supported_formats", copy_str_arr({"pcm16", "wav"}));
            jb.obj_add_null(file_obj, "max_bytes");
            jb.obj_add_null(file_obj, "max_duration_seconds");

            jb.obj_add_val(stream_obj, "supported_formats", copy_str_arr({"pcm16", "wav"}));
            jb.obj_add_null(stream_obj, "max_buffer_bytes");
            jb.obj_add_null(stream_obj, "max_utterance_seconds");
            jb.obj_add_null(stream_obj, "session_ttl_ms");
            jb.obj_add_null(stream_obj, "silence_timeout_seconds");
            jb.obj_add_null(stream_obj, "max_concurrent_sessions");

            jb.obj_add_str(kinds, "max_bytes", "unknown");
            jb.obj_add_str(kinds, "max_duration_seconds", "unknown");
            jb.obj_add_str(kinds, "max_buffer_bytes", "unknown");
            jb.obj_add_str(kinds, "max_utterance_seconds", "unknown");
            jb.obj_add_str(kinds, "session_ttl_ms", "unknown");
            jb.obj_add_str(kinds, "silence_timeout_seconds", "unknown");
            jb.obj_add_str(kinds, "max_concurrent_sessions", "unknown");
            break;
        }
    }
    jb.obj_add_val(root, "file", file_obj);
    jb.obj_add_val(root, "stream", stream_obj);
    jb.obj_add_val(root, "limit_kinds", kinds);
    return jb.dump().value_or("{}");
}

std::shared_ptr<AudioStreamSession> create_unopened_speech_session(
    const SpeechAuthContext &auth,
    const wp_audio_config_t *config,
    wp_audio_event_fn on_event,
    void *user_data,
    wp_cancel_token_t *cancel,
    wp_error_t *err
) {
    wp_audio_config_t cfg{};
    wp_audio_config_init(&cfg);
    if (config != nullptr) {
        if (config->struct_size == 0 || config->struct_size >= sizeof(wp_audio_config_t)) {
            cfg = *config;
            cfg.struct_size = static_cast<std::uint32_t>(sizeof(wp_audio_config_t));
        } else {
            const std::size_t n = std::min<std::size_t>(config->struct_size, sizeof(wp_audio_config_t));
            std::memcpy(&cfg, config, n);
            cfg.struct_size = static_cast<std::uint32_t>(sizeof(wp_audio_config_t));
        }
    }
    if (cfg.sample_rate_hz == 0) cfg.sample_rate_hz = 16000;
    if (cfg.channels == 0) cfg.channels = 1;
    if (cfg.bits_per_sample == 0) cfg.bits_per_sample = 16;

    switch (auth.provider) {
        case WP_PROVIDER_CHATGPT:
            return std::make_shared<ChatGPTSpeechSession>(auth, cfg, on_event, user_data, cancel);
        case WP_PROVIDER_CLAUDE:
            return std::make_shared<ClaudeSpeechSession>(auth, cfg, on_event, user_data, cancel);
        case WP_PROVIDER_GEMINI:
            return std::make_shared<GeminiSpeechSession>(auth, cfg, on_event, user_data, cancel);
        case WP_PROVIDER_GROK:
            return std::make_shared<GrokSpeechSession>(auth, cfg, on_event, user_data, cancel);
        case WP_PROVIDER_UNKNOWN:
        default:
            wp::core::set_error(err, WP_ERR_INVALID_ARG, "Unsupported provider for audio stream");
            return nullptr;
    }
}

std::unique_ptr<AudioStreamSession> create_speech_session(
    const SpeechAuthContext &auth,
    const wp_audio_config_t *config,
    wp_audio_event_fn on_event,
    void *user_data,
    wp_cancel_token_t *cancel,
    wp_error_t *err
) {
    auto inner = create_unopened_speech_session(auth, config, on_event, user_data, cancel, err);
    if (!inner) return nullptr;
    std::unique_ptr<async::Reactor> reactor;
    if (async::Reactor::create_shared(reactor, err) != WP_OK) {
        return nullptr;
    }
    auto sync_sess = std::make_unique<SyncReactorSpeechSession>(
        std::move(reactor), std::move(inner)
    );
    if (sync_sess->open(err) != WP_OK) return nullptr;
    return sync_sess;
}

async::Task<wp_status_t> transcribe_audio_bytes_async(
    SpeechAuthContext auth,
    std::vector<std::uint8_t> audio_bytes,
    wp_audio_config_t config,
    wp_audio_event_fn on_event,
    void *user_data,
    wp_cancel_token_t *cancel,
    std::string &out_result_json,
    wp_error_t *err
) {
    if (audio_bytes.empty()) {
        co_return wp::core::set_error(err, WP_ERR_INVALID_ARG, "Audio input must not be empty");
    }
    wp_audio_config_t cfg = config;
    const bool has_explicit_hint = (cfg.format != WP_AUDIO_UNKNOWN && cfg.format != WP_AUDIO_PCM16);

    auto info = inspect_audio_bytes(
        audio_bytes.data(),
        audio_bytes.size(),
        {},
        cfg.format,
        has_explicit_hint,
        cfg.sample_rate_hz,
        cfg.channels,
        err
    );
    if (!info.has_value()) co_return WP_ERR_INVALID_ARG;

    std::vector<std::uint8_t> pcm;
    std::uint32_t out_rate = info->sample_rate_hz > 0 ? info->sample_rate_hz : 16000;
    std::uint16_t out_ch = info->channels > 0 ? info->channels : 1;
    bool is_pcm_like =
        (info->format == WP_AUDIO_WAV || info->format == WP_AUDIO_PCM16);

    if (is_pcm_like) {
        std::uint32_t target_rate =
            (auth.provider == WP_PROVIDER_GEMINI) ? 16000 : (cfg.sample_rate_hz ? cfg.sample_rate_hz : out_rate);
        if (!prepare_pcm16(
                audio_bytes.data(),
                audio_bytes.size(),
                info->format,
                info->sample_rate_hz,
                info->channels,
                target_rate,
                1,
                16000,
                pcm,
                out_rate,
                out_ch,
                err
            )) {
            co_return WP_ERR_INVALID_ARG;
        }
        cfg.format = WP_AUDIO_PCM16;
        cfg.sample_rate_hz = out_rate;
        cfg.channels = out_ch;
    } else {
        cfg.format = info->format;
        cfg.sample_rate_hz = out_rate;
        cfg.channels = out_ch;
    }

    double est_dur_sec = 0.0;
    if (is_pcm_like) {
        const double bytes_per_sec =
            static_cast<double>(out_rate) * static_cast<double>(out_ch) * 2.0;
        if (bytes_per_sec > 0.0) est_dur_sec = static_cast<double>(pcm.size()) / bytes_per_sec;
    }
    cfg.timeout_ms = default_file_timeout_ms(cfg, est_dur_sec);

    auto sess = create_unopened_speech_session(auth, &cfg, on_event, user_data, cancel, err);
    if (!sess) co_return (err && err->status != WP_OK) ? err->status : WP_ERR_TRANSCRIPTION;

    wp_status_t orc = co_await sess->open_async(err);
    if (orc != WP_OK) {
        (void)co_await sess->cancel_async(nullptr);
        co_return orc;
    }

    const std::vector<std::uint8_t> &send_vec = is_pcm_like ? pcm : audio_bytes;
    const std::size_t kChunkBytes = (auth.provider == WP_PROVIDER_GEMINI) ? 65536 : 8192;
    for (std::size_t off = 0; off < send_vec.size(); off += kChunkBytes) {
        std::size_t n = std::min(kChunkBytes, send_vec.size() - off);
        std::vector<std::uint8_t> chunk(
            send_vec.begin() + static_cast<std::ptrdiff_t>(off),
            send_vec.begin() + static_cast<std::ptrdiff_t>(off + n)
        );
        wp_status_t rc = co_await sess->push_async(std::move(chunk), err);
        if (rc != WP_OK) {
            (void)co_await sess->cancel_async(nullptr);
            co_return rc;
        }
    }
    co_return co_await sess->finish_async(out_result_json, err);
}

wp_status_t transcribe_audio_bytes(
    const SpeechAuthContext &auth,
    const std::uint8_t *audio_bytes,
    std::size_t audio_len,
    const wp_audio_config_t *config,
    wp_audio_event_fn on_event,
    void *user_data,
    wp_cancel_token_t *cancel,
    std::string &out_result_json,
    wp_error_t *err
) {
    if (audio_bytes == nullptr || audio_len == 0) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "Audio input must not be empty");
    }
    wp_audio_config_t cfg{};
    if (config != nullptr) cfg = *config;
    SpeechAuthContext auth_copy = auth;
    std::vector<std::uint8_t> buf(audio_bytes, audio_bytes + audio_len);
    return async::drive_blocking(
        transcribe_audio_bytes_async(
            std::move(auth_copy),
            std::move(buf),
            cfg,
            on_event,
            user_data,
            cancel,
            out_result_json,
            err
        )
    );
}

}  // namespace wp::core::audio
