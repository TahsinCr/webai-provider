#include "core/audio/speech_engines.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <random>
#include <thread>

#include "core/audio/s3_protobuf.hpp"
#include "core/error.hpp"
#include "core/json/json.hpp"
#include "core/providers/common.hpp"
#include "core/sentinel/sentinel.h"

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
    bool is_final = false
) {
    if (cb == nullptr) return;
    wp_transcription_event_t ev{};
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
    cb(&ev, user_data);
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

// -----------------------------------------------------------------------------
// ChatGPT Dictation WebSocket Engine
// -----------------------------------------------------------------------------

class ChatGPTSpeechSession final : public AudioStreamSession {
public:
    ChatGPTSpeechSession(
        SpeechAuthContext auth,
        wp_audio_config_t cfg,
        wp_audio_event_fn cb,
        void *user_data,
        wp_cancel_token_t *cancel
    )
        : auth_(std::move(auth)),
          cfg_(cfg),
          language_(sv_c(cfg.language_hint)),
          cb_(cb),
          user_data_(user_data),
          cancel_(cancel),
          session_uuid_(providers::generate_uuid_v4()),
          attempt_id_(providers::generate_uuid_v4()) {
        if (cfg_.sample_rate_hz == 0) cfg_.sample_rate_hz = 16000;
        if (cfg_.channels == 0) cfg_.channels = 1;
    }

    ~ChatGPTSpeechSession() override {
        stop_recv_thread();
        ws_.reset();
    }

    wp_status_t open(wp_error_t *err) override {
        std::string token = auth_.access_token;
        if (token.empty()) {
            return wp::core::set_error(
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

        std::vector<wp_kv_t> hkv;
        hkv.reserve(headers.size());
        for (const auto &[k, v] : headers) {
            hkv.push_back(wp_kv_t{providers::c_from_sv(k), providers::c_from_sv(v)});
        }

        wp_transport_config_t tcfg = auth_.transport_cfg;
        if (tcfg.struct_size == 0) wp_transport_config_init(&tcfg);
        if (is_loopback_origin(ws_origin)) tcfg.allow_private_ips = 1;

        wp_ws_t *raw_ws = nullptr;
        wp_status_t rc = wp_ws_connect(
            nullptr,
            providers::c_from_sv(url),
            wp_kv_list_t{hkv.data(), hkv.size()},
            &tcfg,
            cancel_,
            &raw_ws,
            err
        );
        if (rc != WP_OK || raw_ws == nullptr) return rc != WP_OK ? rc : WP_ERR_STREAM;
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
            return wp::core::set_error(err, WP_ERR_OUT_OF_MEMORY, "Failed to build session.start");
        }
        rc = wp_ws_send(
            ws_.handle,
            wp_bytes_view_t{
                reinterpret_cast<const uint8_t *>(start_json->data()), start_json->size()
            },
            WP_WS_TEXT,
            err
        );
        if (rc != WP_OK) return rc;

        // Wait for session.started (or initial frames)
        for (int iter = 0; iter < 64 && !done_.load(); ++iter) {
            if (!recv_one(10000, err)) return (err && err->status != WP_OK) ? err->status : WP_ERR_TRANSCRIPTION;
            if (started_.load()) break;
        }
        recv_thread_ = std::thread([this]() { recv_loop(); });
        return WP_OK;
    }

    wp_status_t push(const std::uint8_t *bytes, std::size_t len, wp_error_t *err) override {
        if (bytes == nullptr || len == 0) return WP_OK;
        if (cancelled_.load() || ws_.handle == nullptr) {
            return wp::core::set_error(
                err, WP_ERR_INVALID_STATE, "Audio stream is closed or cancelled", "chatgpt"
            );
        }
        pushed_bytes_ += len;
        std::string b64 = encode_base64(bytes, len);
        json::JsonBuilder jb;
        auto *root = jb.make_root_obj();
        jb.obj_add_str(root, "type", "audio.append");
        jb.obj_add_str(root, "audio", b64);
        auto payload = jb.dump();
        if (!payload.has_value()) return wp::core::set_error(err, WP_ERR_OUT_OF_MEMORY, "OOM");
        std::lock_guard<std::mutex> slock(send_mu_);
        return wp_ws_send(
            ws_.handle,
            wp_bytes_view_t{reinterpret_cast<const uint8_t *>(payload->data()), payload->size()},
            WP_WS_TEXT,
            err
        );
    }

    wp_status_t finish(std::string &out_result_json, wp_error_t *err) override {
        if (ws_.handle != nullptr) {
            std::string close_msg = R"({"type":"session.close"})";
            {
                std::lock_guard<std::mutex> slock(send_mu_);
                wp_ws_send(
                    ws_.handle,
                    wp_bytes_view_t{
                        reinterpret_cast<const uint8_t *>(close_msg.data()), close_msg.size()
                    },
                    WP_WS_TEXT,
                    nullptr
                );
            }
        }
        {
            std::unique_lock<std::mutex> lk(state_mu_);
            cv_.wait_for(lk, std::chrono::seconds(10), [this]() { return done_.load(); });
        }
        stop_recv_thread();
        if (ws_.handle != nullptr) wp_ws_close(ws_.handle, nullptr);
        if (has_err_.load()) {
            return wp::core::set_error(err, err_code_, err_msg_, "chatgpt");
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
        return WP_OK;
    }

    wp_status_t cancel(wp_error_t *) override {
        cancelled_.store(true);
        done_.store(true);
        cv_.notify_all();
        if (ws_.handle != nullptr) wp_ws_close(ws_.handle, nullptr);
        stop_recv_thread();
        return WP_OK;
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

    bool recv_one(std::uint32_t timeout_ms, wp_error_t *err) {
        wp_owned_bytes_t payload{};
        std::uint32_t flags = 0;
        wp_status_t rc = wp_ws_recv(ws_.handle, timeout_ms, cancel_, &payload, &flags, err);
        if (rc != WP_OK) {
            if (done_.load() || (err && is_ws_timeout(rc, *err) && done_.load())) return true;
            return false;
        }
        if ((flags & WP_WS_CLOSE) != 0) {
            wp_owned_bytes_free(&payload);
            done_.store(true);
            cv_.notify_all();
            return true;
        }
        std::string text;
        if (payload.data != nullptr && payload.len > 0) {
            text.assign(reinterpret_cast<const char *>(payload.data), payload.len);
        }
        wp_owned_bytes_free(&payload);
        if (!text.empty()) process_frame(text);
        return true;
    }

    void recv_loop() {
        while (!done_.load() && !cancelled_.load()) {
            ErrorGuard eg;
            if (!recv_one(3000, &eg.e)) {
                if (!is_ws_timeout(eg.e.status, eg.e)) {
                    if (!done_.load() && !cancelled_.load()) {
                        std::lock_guard<std::mutex> lk(state_mu_);
                        if (!has_err_.load()) {
                            err_code_ = eg.e.status != WP_OK ? eg.e.status : WP_ERR_STREAM;
                            err_msg_ = eg.e.message ? eg.e.message : "WebSocket receive failed";
                            has_err_.store(true);
                        }
                    }
                    done_.store(true);
                    cv_.notify_all();
                    break;
                }
            }
        }
    }

    void process_frame(std::string_view raw) {
        auto doc = json::JsonDoc::parse(raw);
        if (!doc.has_value() || !yyjson_is_obj(doc->root())) return;
        auto mtype = json::JsonDoc::as_str(yyjson_obj_get(doc->root(), "type")).value_or("");
        std::string utt_key = std::string(
            json::JsonDoc::as_str(yyjson_obj_get(doc->root(), "utterance_id")).value_or("_default")
        );
        std::int64_t rev =
            json::JsonDoc::as_i64(yyjson_obj_get(doc->root(), "revision")).value_or(0);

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
            emit_event(cb_, user_data_, WP_TRANSCRIBE_SESSION_STARTED, cur, {}, language_);
            return;
        }
        if (mtype == "speech.started") {
            std::string cur;
            {
                std::lock_guard<std::mutex> lk(state_mu_);
                ensure_utt(utt_key);
                cur = current_text_locked();
            }
            emit_event(cb_, user_data_, WP_TRANSCRIBE_SPEECH_STARTED, cur, utt_key, language_);
            return;
        }
        if (mtype == "speech.stopped") {
            std::string cur;
            {
                std::lock_guard<std::mutex> lk(state_mu_);
                cur = current_text_locked();
            }
            emit_event(cb_, user_data_, WP_TRANSCRIBE_SPEECH_STOPPED, cur, utt_key, language_);
            return;
        }
        if (mtype == "transcript.segment") {
            auto seg_text = json::JsonDoc::as_str(yyjson_obj_get(doc->root(), "text")).value_or("");
            std::string cur;
            bool updated = false;
            {
                std::lock_guard<std::mutex> lk(state_mu_);
                Utt &u = ensure_utt(utt_key);
                if (u.final.empty() && rev >= u.last_partial_rev) {
                    u.partial = join_trimmed(seg_text, "");
                    u.last_partial_rev = rev;
                    cur = current_text_locked();
                    updated = true;
                }
            }
            if (updated) {
                emit_event(
                    cb_, user_data_, WP_TRANSCRIBE_PARTIAL, cur, utt_key, language_, {}, false
                );
            }
            return;
        }
        if (mtype == "transcript.final") {
            auto fin_text = json::JsonDoc::as_str(yyjson_obj_get(doc->root(), "text")).value_or("");
            std::string cur;
            bool updated = false;
            {
                std::lock_guard<std::mutex> lk(state_mu_);
                Utt &u = ensure_utt(utt_key);
                if (rev >= u.last_final_rev) {
                    u.final = join_trimmed(fin_text, "");
                    u.partial.clear();
                    u.last_final_rev = rev;
                    cur = current_text_locked();
                    updated = true;
                }
            }
            if (updated) {
                emit_event(
                    cb_, user_data_, WP_TRANSCRIBE_FINAL, cur, utt_key, language_, {}, true
                );
            }
            return;
        }
        if (mtype == "session.done" || mtype == "transcript.done") {
            done_.store(true);
            cv_.notify_all();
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
            {
                std::lock_guard<std::mutex> lk(state_mu_);
                err_code_ = WP_ERR_TRANSCRIPTION;
                err_msg_ = msg;
                has_err_.store(true);
            }
            emit_event(cb_, user_data_, WP_TRANSCRIBE_ERROR, {}, {}, language_, msg);
            done_.store(true);
            cv_.notify_all();
        }
    }

    void stop_recv_thread() {
        if (recv_thread_.joinable()) recv_thread_.join();
    }

    SpeechAuthContext auth_;
    wp_audio_config_t cfg_;
    std::string language_;
    wp_audio_event_fn cb_ = nullptr;
    void *user_data_ = nullptr;
    wp_cancel_token_t *cancel_ = nullptr;
    std::string session_uuid_;
    std::string attempt_id_;

    WsGuard ws_;
    std::mutex send_mu_;
    std::mutex state_mu_;
    std::condition_variable cv_;
    std::thread recv_thread_;
    std::atomic<bool> started_{false};
    std::atomic<bool> done_{false};
    std::atomic<bool> cancelled_{false};
    std::atomic<bool> has_err_{false};
    wp_status_t err_code_ = WP_OK;
    std::string err_msg_;
    std::size_t pushed_bytes_ = 0;
    std::vector<std::string> order_;
    std::map<std::string, Utt> utterances_;
};

// -----------------------------------------------------------------------------
// Claude Speech-to-Text WebSocket Engine
// -----------------------------------------------------------------------------

class ClaudeSpeechSession final : public AudioStreamSession {
public:
    ClaudeSpeechSession(
        SpeechAuthContext auth,
        wp_audio_config_t cfg,
        wp_audio_event_fn cb,
        void *user_data,
        wp_cancel_token_t *cancel
    )
        : auth_(std::move(auth)),
          cfg_(cfg),
          language_(sv_c(cfg.language_hint)),
          cb_(cb),
          user_data_(user_data),
          cancel_(cancel) {
        if (cfg_.sample_rate_hz == 0) cfg_.sample_rate_hz = 16000;
        if (cfg_.channels == 0) cfg_.channels = 1;
        if (language_.empty()) language_ = "en-US";
    }

    ~ClaudeSpeechSession() override {
        stop_recv_thread();
        ws_.reset();
    }

    wp_status_t open(wp_error_t *err) override {
        std::string ws_origin = to_ws_origin(auth_.origin, "wss://claude.ai");
        std::string url = ws_origin + "/api/ws/speech_to_text/voice_stream?encoding=linear16"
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

        std::vector<wp_kv_t> hkv;
        hkv.reserve(headers.size());
        for (const auto &[k, v] : headers) {
            hkv.push_back(wp_kv_t{providers::c_from_sv(k), providers::c_from_sv(v)});
        }

        wp_transport_config_t tcfg = auth_.transport_cfg;
        if (tcfg.struct_size == 0) wp_transport_config_init(&tcfg);
        if (is_loopback_origin(ws_origin)) tcfg.allow_private_ips = 1;

        wp_ws_t *raw_ws = nullptr;
        wp_status_t rc = wp_ws_connect(
            nullptr,
            providers::c_from_sv(url),
            wp_kv_list_t{hkv.data(), hkv.size()},
            &tcfg,
            cancel_,
            &raw_ws,
            err
        );
        if (rc != WP_OK || raw_ws == nullptr) return rc != WP_OK ? rc : WP_ERR_STREAM;
        ws_.reset(raw_ws);
        emit_event(cb_, user_data_, WP_TRANSCRIBE_SESSION_STARTED, {}, {}, language_);
        recv_thread_ = std::thread([this]() { recv_loop(); });
        return WP_OK;
    }

    wp_status_t push(const std::uint8_t *bytes, std::size_t len, wp_error_t *err) override {
        if (bytes == nullptr || len == 0) return WP_OK;
        if (cancelled_.load() || ws_.handle == nullptr) {
            return wp::core::set_error(
                err, WP_ERR_INVALID_STATE, "Audio stream is closed or cancelled", "claude"
            );
        }
        pushed_bytes_ += len;
        std::lock_guard<std::mutex> slock(send_mu_);
        return wp_ws_send(ws_.handle, wp_bytes_view_t{bytes, len}, WP_WS_BINARY, err);
    }

    wp_status_t finish(std::string &out_result_json, wp_error_t *err) override {
        if (ws_.handle != nullptr) {
            std::string close_msg = R"({"type":"CloseStream"})";
            std::lock_guard<std::mutex> slock(send_mu_);
            wp_ws_send(
                ws_.handle,
                wp_bytes_view_t{reinterpret_cast<const uint8_t *>(close_msg.data()), close_msg.size()},
                WP_WS_TEXT,
                nullptr
            );
        }
        {
            std::unique_lock<std::mutex> lk(state_mu_);
            cv_.wait_for(lk, std::chrono::seconds(10), [this]() { return done_.load(); });
        }
        stop_recv_thread();
        if (ws_.handle != nullptr) wp_ws_close(ws_.handle, nullptr);
        if (has_err_.load()) return wp::core::set_error(err, err_code_, err_msg_, "claude");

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
        return WP_OK;
    }

    wp_status_t cancel(wp_error_t *) override {
        cancelled_.store(true);
        done_.store(true);
        cv_.notify_all();
        if (ws_.handle != nullptr) wp_ws_close(ws_.handle, nullptr);
        stop_recv_thread();
        return WP_OK;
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

    void recv_loop() {
        while (!done_.load() && !cancelled_.load()) {
            wp_owned_bytes_t payload{};
            std::uint32_t flags = 0;
            ErrorGuard eg;
            wp_status_t rc = wp_ws_recv(ws_.handle, 3000, cancel_, &payload, &flags, &eg.e);
            if (rc != WP_OK) {
                if (is_ws_timeout(rc, eg.e)) continue;
                if (!done_.load() && !cancelled_.load()) {
                    std::lock_guard<std::mutex> lk(state_mu_);
                    err_code_ = eg.e.status != WP_OK ? eg.e.status : WP_ERR_STREAM;
                    err_msg_ = eg.e.message ? eg.e.message : "Claude WebSocket error";
                    has_err_.store(true);
                }
                done_.store(true);
                cv_.notify_all();
                break;
            }
            if ((flags & WP_WS_CLOSE) != 0) {
                wp_owned_bytes_free(&payload);
                done_.store(true);
                cv_.notify_all();
                break;
            }
            std::string raw;
            if (payload.data && payload.len > 0) {
                raw.assign(reinterpret_cast<const char *>(payload.data), payload.len);
            }
            wp_owned_bytes_free(&payload);
            if (!raw.empty()) process_frame(raw);
        }
    }

    void process_frame(std::string_view raw) {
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
                    finalized_.push_back(t);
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
                    finalized_.push_back(interim_);
                    interim_.clear();
                    committed = true;
                }
                cur = current_text_locked();
            }
            if (committed) {
                emit_event(cb_, user_data_, WP_TRANSCRIBE_FINAL, cur, {}, language_, {}, true);
            }
            emit_event(cb_, user_data_, WP_TRANSCRIBE_SPEECH_STOPPED, cur, {}, language_);
            return;
        }
        if (mtype == "TranscriptStreamEnd") {
            done_.store(true);
            cv_.notify_all();
            return;
        }
        if (mtype == "TranscriptError" || mtype == "error" || yyjson_obj_get(root, "error")) {
            std::string msg = std::string(
                json::JsonDoc::as_str(yyjson_obj_get(root, "message"))
                    .value_or("Claude speech-to-text failed")
            );
            {
                std::lock_guard<std::mutex> lk(state_mu_);
                err_code_ = WP_ERR_TRANSCRIPTION;
                err_msg_ = msg;
                has_err_.store(true);
            }
            emit_event(cb_, user_data_, WP_TRANSCRIBE_ERROR, {}, {}, language_, msg);
            done_.store(true);
            cv_.notify_all();
        }
    }

    void stop_recv_thread() {
        if (recv_thread_.joinable()) recv_thread_.join();
    }

    SpeechAuthContext auth_;
    wp_audio_config_t cfg_;
    std::string language_;
    wp_audio_event_fn cb_ = nullptr;
    void *user_data_ = nullptr;
    wp_cancel_token_t *cancel_ = nullptr;

    WsGuard ws_;
    std::mutex send_mu_;
    std::mutex state_mu_;
    std::condition_variable cv_;
    std::thread recv_thread_;
    std::atomic<bool> done_{false};
    std::atomic<bool> cancelled_{false};
    std::atomic<bool> has_err_{false};
    wp_status_t err_code_ = WP_OK;
    std::string err_msg_;
    std::size_t pushed_bytes_ = 0;
    std::vector<std::string> finalized_;
    std::string interim_;
};

// -----------------------------------------------------------------------------
// Grok STT WebSocket Engine
// -----------------------------------------------------------------------------

class GrokSpeechSession final : public AudioStreamSession {
public:
    GrokSpeechSession(
        SpeechAuthContext auth,
        wp_audio_config_t cfg,
        wp_audio_event_fn cb,
        void *user_data,
        wp_cancel_token_t *cancel
    )
        : auth_(std::move(auth)),
          cfg_(cfg),
          language_(sv_c(cfg.language_hint)),
          cb_(cb),
          user_data_(user_data),
          cancel_(cancel) {
        if (cfg_.sample_rate_hz == 0) cfg_.sample_rate_hz = 16000;
        if (cfg_.channels == 0) cfg_.channels = 1;
    }

    ~GrokSpeechSession() override {
        stop_recv_thread();
        ws_.reset();
    }

    wp_status_t open(wp_error_t *err) override {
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

        std::vector<wp_kv_t> hkv;
        hkv.reserve(headers.size());
        for (const auto &[k, v] : headers) {
            hkv.push_back(wp_kv_t{providers::c_from_sv(k), providers::c_from_sv(v)});
        }

        wp_transport_config_t tcfg = auth_.transport_cfg;
        if (tcfg.struct_size == 0) wp_transport_config_init(&tcfg);
        if (is_loopback_origin(ws_origin)) tcfg.allow_private_ips = 1;

        wp_ws_t *raw_ws = nullptr;
        wp_status_t rc = wp_ws_connect(
            nullptr,
            providers::c_from_sv(url),
            wp_kv_list_t{hkv.data(), hkv.size()},
            &tcfg,
            cancel_,
            &raw_ws,
            err
        );
        if (rc != WP_OK || raw_ws == nullptr) return rc != WP_OK ? rc : WP_ERR_STREAM;
        ws_.reset(raw_ws);

        for (int i = 0; i < 32 && !done_.load(); ++i) {
            if (!recv_one(10000, err)) return (err && err->status != WP_OK) ? err->status : WP_ERR_TRANSCRIPTION;
            if (started_.load()) break;
        }
        recv_thread_ = std::thread([this]() { recv_loop(); });
        return WP_OK;
    }

    wp_status_t push(const std::uint8_t *bytes, std::size_t len, wp_error_t *err) override {
        if (bytes == nullptr || len == 0) return WP_OK;
        if (cancelled_.load() || ws_.handle == nullptr) {
            return wp::core::set_error(
                err, WP_ERR_INVALID_STATE, "Audio stream is closed or cancelled", "grok"
            );
        }
        pushed_bytes_ += len;
        std::lock_guard<std::mutex> slock(send_mu_);
        return wp_ws_send(ws_.handle, wp_bytes_view_t{bytes, len}, WP_WS_BINARY, err);
    }

    wp_status_t finish(std::string &out_result_json, wp_error_t *err) override {
        if (ws_.handle != nullptr) {
            std::string done_msg = R"({"type":"audio.done"})";
            std::lock_guard<std::mutex> slock(send_mu_);
            wp_ws_send(
                ws_.handle,
                wp_bytes_view_t{reinterpret_cast<const uint8_t *>(done_msg.data()), done_msg.size()},
                WP_WS_TEXT,
                nullptr
            );
        }
        {
            std::unique_lock<std::mutex> lk(state_mu_);
            cv_.wait_for(lk, std::chrono::seconds(10), [this]() { return done_.load(); });
        }
        stop_recv_thread();
        if (ws_.handle != nullptr) wp_ws_close(ws_.handle, nullptr);
        if (has_err_.load()) return wp::core::set_error(err, err_code_, err_msg_, "grok");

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
        return WP_OK;
    }

    wp_status_t cancel(wp_error_t *) override {
        cancelled_.store(true);
        done_.store(true);
        cv_.notify_all();
        if (ws_.handle != nullptr) wp_ws_close(ws_.handle, nullptr);
        stop_recv_thread();
        return WP_OK;
    }

private:
    std::string current_text_locked() const {
        return join_trimmed(finalized_, chunk_, interim_);
    }

    bool recv_one(std::uint32_t timeout_ms, wp_error_t *err) {
        wp_owned_bytes_t payload{};
        std::uint32_t flags = 0;
        wp_status_t rc = wp_ws_recv(ws_.handle, timeout_ms, cancel_, &payload, &flags, err);
        if (rc != WP_OK) {
            if (done_.load() || (err && is_ws_timeout(rc, *err) && done_.load())) return true;
            return false;
        }
        if ((flags & WP_WS_CLOSE) != 0) {
            wp_owned_bytes_free(&payload);
            done_.store(true);
            cv_.notify_all();
            return true;
        }
        std::string raw;
        if (payload.data && payload.len > 0) {
            raw.assign(reinterpret_cast<const char *>(payload.data), payload.len);
        }
        wp_owned_bytes_free(&payload);
        if (!raw.empty()) process_frame(raw);
        return true;
    }

    void recv_loop() {
        while (!done_.load() && !cancelled_.load()) {
            ErrorGuard eg;
            if (!recv_one(3000, &eg.e)) {
                if (!is_ws_timeout(eg.e.status, eg.e)) {
                    if (!done_.load() && !cancelled_.load()) {
                        std::lock_guard<std::mutex> lk(state_mu_);
                        err_code_ = eg.e.status != WP_OK ? eg.e.status : WP_ERR_STREAM;
                        err_msg_ = eg.e.message ? eg.e.message : "Grok WebSocket error";
                        has_err_.store(true);
                    }
                    done_.store(true);
                    cv_.notify_all();
                    break;
                }
            }
        }
    }

    void process_frame(std::string_view raw) {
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
                    chunk_ = join_trimmed(chunk_, txt);
                    interim_.clear();
                } else {
                    finalized_ = join_trimmed(finalized_, txt);
                    chunk_.clear();
                    interim_.clear();
                    ev_kind = WP_TRANSCRIBE_FINAL;
                    ev_final = true;
                }
                cur = current_text_locked();
            }
            emit_event(cb_, user_data_, ev_kind, cur, {}, language_, {}, ev_final);
            return;
        }
        if (mtype == "transcript.done") {
            std::string done_txt = join_trimmed(
                json::JsonDoc::as_str(yyjson_obj_get(root, "text")).value_or(""), ""
            );
            {
                std::lock_guard<std::mutex> lk(state_mu_);
                if (!done_txt.empty()) {
                    finalized_ = done_txt;
                    chunk_.clear();
                    interim_.clear();
                }
            }
            done_.store(true);
            cv_.notify_all();
            return;
        }
        if (mtype == "error" || yyjson_obj_get(root, "error")) {
            std::string msg = std::string(
                json::JsonDoc::as_str(yyjson_obj_get(root, "message"))
                    .value_or("Grok speech-to-text failed")
            );
            {
                std::lock_guard<std::mutex> lk(state_mu_);
                err_code_ = WP_ERR_TRANSCRIPTION;
                err_msg_ = msg;
                has_err_.store(true);
            }
            emit_event(cb_, user_data_, WP_TRANSCRIBE_ERROR, {}, {}, language_, msg);
            done_.store(true);
            cv_.notify_all();
        }
    }

    void stop_recv_thread() {
        if (recv_thread_.joinable()) recv_thread_.join();
    }

    SpeechAuthContext auth_;
    wp_audio_config_t cfg_;
    std::string language_;
    wp_audio_event_fn cb_ = nullptr;
    void *user_data_ = nullptr;
    wp_cancel_token_t *cancel_ = nullptr;

    WsGuard ws_;
    std::mutex send_mu_;
    std::mutex state_mu_;
    std::condition_variable cv_;
    std::thread recv_thread_;
    std::atomic<bool> started_{false};
    std::atomic<bool> done_{false};
    std::atomic<bool> cancelled_{false};
    std::atomic<bool> has_err_{false};
    wp_status_t err_code_ = WP_OK;
    std::string err_msg_;
    std::size_t pushed_bytes_ = 0;
    std::string finalized_;
    std::string chunk_;
    std::string interim_;
};

// -----------------------------------------------------------------------------
// Gemini WebChannel v8 / S3 Protobuf Speech Engine
// -----------------------------------------------------------------------------

class GeminiSpeechSession final : public AudioStreamSession {
public:
    GeminiSpeechSession(
        SpeechAuthContext auth,
        wp_audio_config_t cfg,
        wp_audio_event_fn cb,
        void *user_data,
        wp_cancel_token_t *cancel
    )
        : auth_(std::move(auth)),
          cfg_(cfg),
          cb_(cb),
          user_data_(user_data),
          cancel_(cancel),
          rid_(random_rid()) {
        if (cfg_.sample_rate_hz == 0) cfg_.sample_rate_hz = 16000;
        if (cfg_.channels == 0) cfg_.channels = 1;
        std::string hint = sv_c(cfg_.language_hint);
        resolved_lang_ = normalize_gemini_language(
            hint.empty() ? auth_.language : hint, "en-US"
        );
        base_url_ = to_http_origin(auth_.origin, "https://speechs3proto2-pa.clients6.google.com") +
                    "/s3web/prod/streaming/channel";
    }

    ~GeminiSpeechSession() override {
        cancelled_.store(true);
        if (downlink_thread_.joinable()) downlink_thread_.join();
    }

    wp_status_t open(wp_error_t *err) override {
        wp_transport_config_t tcfg = auth_.transport_cfg;
        if (tcfg.struct_size == 0) wp_transport_config_init(&tcfg);
        if (is_loopback_origin(base_url_)) tcfg.allow_private_ips = 1;

        std::string origin_base =
            base_url_.substr(0, base_url_.find("/s3web/prod/streaming/channel"));
        wp_transport_t *raw_tr = nullptr;
        wp_status_t rc = wp_transport_create(
            nullptr, providers::c_from_sv(origin_base), &tcfg, nullptr, &raw_tr, err
        );
        if (rc != WP_OK || raw_tr == nullptr) return rc != WP_OK ? rc : WP_ERR_STREAM;
        transport_.reset(raw_tr);

        // 1. WebChannel v8 Handshake
        std::string hs_url = base_url_ + "?VER=8&RID=" + std::to_string(rid_) +
                             "&CVER=22&X-HTTP-Session-Id=gsessionid&zx=" + random_alnum(12) + "&t=1";
        providers::HttpRespGuard hs_resp;
        rc = providers::http_send_raw(
            transport_.handle,
            "POST",
            hs_url,
            base_headers(true),
            auth_.cookies,
            "count=0",
            true,
            cancel_,
            hs_resp,
            nullptr,
            err
        );
        if (rc != WP_OK) return rc;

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
            return wp::core::set_error(
                err, WP_ERR_TRANSCRIPTION, "Gemini WebChannel handshake returned no SID", "gemini"
            );
        }

        // 2. Start background downlink GET stream
        downlink_thread_ = std::thread([this]() { run_downlink(); });

        // 3. Uplink S3 InitRequest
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
        if (!init_pb.has_value()) return WP_ERR_INVALID_ARG;
        rc = send_uplink(*init_pb, err);
        if (rc != WP_OK) return rc;

        // If raw PCM16, prepend streaming WAV header frame first
        if (cfg_.format == WP_AUDIO_PCM16) {
            auto hdr = streaming_wav_header(cfg_.sample_rate_hz, cfg_.channels);
            auto frame = encode_s3_audio_chunk(hdr.data(), hdr.size());
            rc = send_uplink(frame, err);
            if (rc != WP_OK) return rc;
        }
        emit_event(cb_, user_data_, WP_TRANSCRIBE_SESSION_STARTED, {}, {}, resolved_lang_);
        return WP_OK;
    }

    wp_status_t push(const std::uint8_t *bytes, std::size_t len, wp_error_t *err) override {
        if (bytes == nullptr || len == 0) return WP_OK;
        if (cancelled_.load()) {
            return wp::core::set_error(err, WP_ERR_CANCELLED, "Gemini audio stream cancelled", "gemini");
        }
        pushed_bytes_ += len;
        auto frame = encode_s3_audio_chunk(bytes, len);
        return send_uplink(frame, err);
    }

    wp_status_t finish(std::string &out_result_json, wp_error_t *err) override {
        if (!cancelled_.load()) {
            auto eod = encode_s3_end_of_data();
            send_uplink(eod, nullptr);
        }
        if (downlink_thread_.joinable()) downlink_thread_.join();
        if (has_err_.load()) return wp::core::set_error(err, err_code_, err_msg_, "gemini");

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
        return WP_OK;
    }

    wp_status_t cancel(wp_error_t *) override {
        cancelled_.store(true);
        done_.store(true);
        if (downlink_thread_.joinable()) downlink_thread_.join();
        return WP_OK;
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

    wp_status_t send_uplink(const std::vector<std::uint8_t> &pb, wp_error_t *err) {
        std::lock_guard<std::mutex> lk(uplink_mu_);
        ++rid_;
        ++aid_;
        int cur_ofs = ofs_++;
        std::string url = base_url_ + "?VER=8&gsessionid=" +
                          providers::url_encode(gsessionid_) + "&SID=" +
                          providers::url_encode(sid_) + "&RID=" + std::to_string(rid_) +
                          "&AID=" + std::to_string(aid_) + "&zx=" + random_alnum(12) + "&t=1";
        std::string b64 = encode_base64(pb.data(), pb.size());
        std::string body =
            "count=1&ofs=" + std::to_string(cur_ofs) + "&req0___data__=" + providers::url_encode(b64);

        providers::HttpRespGuard resp;
        return providers::http_send_raw(
            transport_.handle,
            "POST",
            url,
            base_headers(true),
            auth_.cookies,
            body,
            true,
            cancel_,
            resp,
            nullptr,
            err
        );
    }

    void run_downlink() {
        std::string dl_url = base_url_ + "?gsessionid=" + providers::url_encode(gsessionid_) +
                             "&VER=8&RID=rpc&SID=" + providers::url_encode(sid_) +
                             "&AID=0&CI=0&TYPE=xmlhttp&zx=" + random_alnum(12) + "&t=1";

        const auto hdrs = base_headers(false);
        std::vector<wp_kv_t> hkv;
        for (const auto &[k, v] : hdrs) {
            hkv.push_back(wp_kv_t{providers::c_from_sv(k), providers::c_from_sv(v)});
        }
        std::vector<wp_kv_t> ckv;
        for (const auto &[k, v] : auth_.cookies) {
            ckv.push_back(wp_kv_t{providers::c_from_sv(k), providers::c_from_sv(v)});
        }

        wp_http_request_t req{};
        wp_http_request_init(&req);
        req.method = providers::c_from_sv("GET");
        req.url = providers::c_from_sv(dl_url);
        req.headers = wp_kv_list_t{hkv.data(), hkv.size()};
        req.cookies = wp_kv_list_t{ckv.empty() ? nullptr : ckv.data(), ckv.size()};
        req.check_status = 1;

        struct Ctx {
            GeminiSpeechSession *self;
            WebChannelFrameDecoder dec;
        } ctx{this, WebChannelFrameDecoder()};

        auto on_chunk = [](wp_bytes_view_t chunk, void *ud) -> int {
            auto *c = static_cast<Ctx *>(ud);
            if (c->self->cancelled_.load() || c->self->done_.load()) return 1;
            std::string_view sv(reinterpret_cast<const char *>(chunk.data), chunk.len);
            for (const auto &frame_json : c->dec.feed(sv)) {
                for (const auto &pb : extract_s3_payloads_from_webchannel_json(frame_json)) {
                    c->self->handle_s3(pb.data(), pb.size());
                }
            }
            return c->self->done_.load() ? 1 : 0;
        };

        ErrorGuard eg;
        wp_status_t rc = wp_transport_stream(
            transport_.handle, &req, cancel_, nullptr, on_chunk, &ctx, nullptr, &eg.e
        );
        if (rc != WP_OK && !done_.load() && !cancelled_.load()) {
            std::lock_guard<std::mutex> lk(state_mu_);
            if (!has_err_.load()) {
                err_code_ = eg.e.status != WP_OK ? eg.e.status : rc;
                err_msg_ = eg.e.message ? eg.e.message : "Gemini WebChannel stream error";
                has_err_.store(true);
            }
        }
        done_.store(true);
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
            {
                std::lock_guard<std::mutex> lk(state_mu_);
                err_code_ = WP_ERR_TRANSCRIPTION;
                err_msg_ = msg;
                has_err_.store(true);
            }
            emit_event(cb_, user_data_, WP_TRANSCRIBE_ERROR, {}, {}, resolved_lang_, msg);
            done_.store(true);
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
            done_.store(true);
        }
    }

    SpeechAuthContext auth_;
    wp_audio_config_t cfg_;
    std::string resolved_lang_;
    std::string base_url_;
    wp_audio_event_fn cb_ = nullptr;
    void *user_data_ = nullptr;
    wp_cancel_token_t *cancel_ = nullptr;

    providers::TransportGuard transport_;
    int rid_ = 10000;
    int aid_ = 0;
    int ofs_ = 0;
    std::string gsessionid_;
    std::string sid_;
    std::mutex uplink_mu_;
    std::mutex state_mu_;
    std::thread downlink_thread_;
    std::atomic<bool> done_{false};
    std::atomic<bool> cancelled_{false};
    std::atomic<bool> has_err_{false};
    wp_status_t err_code_ = WP_OK;
    std::string err_msg_;
    std::size_t pushed_bytes_ = 0;
    std::vector<std::string> finalized_;
    std::string interim_;
};

}  // namespace

std::string provider_audio_limits_json(wp_provider_type_t provider) {
    json::JsonBuilder jb;
    auto *root = jb.make_root_obj();
    auto *fmts = jb.new_arr();
    jb.arr_append_str(fmts, "pcm16");
    jb.arr_append_str(fmts, "wav");

    switch (provider) {
        case WP_PROVIDER_CHATGPT:
            jb.obj_add_str(root, "provider", "chatgpt");
            jb.obj_add_val(root, "supported_formats", fmts);
            jb.obj_add_i64(root, "default_sample_rate", 16000);
            jb.obj_add_i64(root, "default_channels", 1);
            jb.obj_add_i64(root, "max_duration_seconds", 300);
            jb.obj_add_i64(root, "max_bytes", 4 * 1024 * 1024);
            jb.obj_add_i64(root, "max_utterance_seconds", 30);
            jb.obj_add_null(root, "silence_timeout_seconds");
            jb.obj_add_bool(root, "supports_language_hint", true);
            jb.obj_add_bool(root, "supports_live_stream", true);
            jb.obj_add_bool(root, "supports_conversation_context", true);
            jb.obj_add_bool(root, "requires_resampling", false);
            break;
        case WP_PROVIDER_CLAUDE:
            jb.obj_add_str(root, "provider", "claude");
            jb.arr_append_str(fmts, "opus");
            jb.obj_add_val(root, "supported_formats", fmts);
            jb.obj_add_i64(root, "default_sample_rate", 16000);
            jb.obj_add_i64(root, "default_channels", 1);
            jb.obj_add_i64(root, "max_duration_seconds", 600);
            jb.obj_add_null(root, "max_bytes");
            jb.obj_add_null(root, "max_utterance_seconds");
            jb.obj_add_null(root, "silence_timeout_seconds");
            jb.obj_add_bool(root, "supports_language_hint", true);
            jb.obj_add_bool(root, "supports_live_stream", true);
            jb.obj_add_bool(root, "supports_conversation_context", true);
            jb.obj_add_bool(root, "requires_resampling", false);
            break;
        case WP_PROVIDER_GEMINI:
            jb.obj_add_str(root, "provider", "gemini");
            jb.arr_append_str(fmts, "webm_opus");
            jb.arr_append_str(fmts, "ogg_vorbis");
            jb.arr_append_str(fmts, "mp4_aac");
            jb.obj_add_val(root, "supported_formats", fmts);
            jb.obj_add_i64(root, "default_sample_rate", 16000);
            jb.obj_add_i64(root, "default_channels", 1);
            jb.obj_add_i64(root, "max_duration_seconds", 210);
            jb.obj_add_null(root, "max_bytes");
            jb.obj_add_null(root, "max_utterance_seconds");
            jb.obj_add_i64(root, "silence_timeout_seconds", 30);
            jb.obj_add_bool(root, "supports_language_hint", true);
            jb.obj_add_bool(root, "supports_live_stream", true);
            jb.obj_add_bool(root, "supports_conversation_context", false);
            jb.obj_add_bool(root, "requires_resampling", true);
            break;
        case WP_PROVIDER_GROK:
        default:
            jb.obj_add_str(root, "provider", "grok");
            jb.obj_add_val(root, "supported_formats", fmts);
            jb.obj_add_i64(root, "default_sample_rate", 16000);
            jb.obj_add_i64(root, "default_channels", 1);
            jb.obj_add_null(root, "max_duration_seconds");
            jb.obj_add_null(root, "max_bytes");
            jb.obj_add_null(root, "max_utterance_seconds");
            jb.obj_add_null(root, "silence_timeout_seconds");
            jb.obj_add_bool(root, "supports_language_hint", false);
            jb.obj_add_bool(root, "supports_live_stream", true);
            jb.obj_add_bool(root, "supports_conversation_context", false);
            jb.obj_add_bool(root, "requires_resampling", false);
            break;
    }
    return jb.dump().value_or("{}");
}

std::unique_ptr<AudioStreamSession> create_speech_session(
    const SpeechAuthContext &auth,
    const wp_audio_config_t *config,
    wp_audio_event_fn on_event,
    void *user_data,
    wp_cancel_token_t *cancel,
    wp_error_t *err
) {
    wp_audio_config_t cfg{};
    if (config != nullptr) cfg = *config;
    if (cfg.sample_rate_hz == 0) cfg.sample_rate_hz = 16000;
    if (cfg.channels == 0) cfg.channels = 1;
    if (cfg.bits_per_sample == 0) cfg.bits_per_sample = 16;

    std::unique_ptr<AudioStreamSession> sess;
    switch (auth.provider) {
        case WP_PROVIDER_CHATGPT:
            sess = std::make_unique<ChatGPTSpeechSession>(auth, cfg, on_event, user_data, cancel);
            break;
        case WP_PROVIDER_CLAUDE:
            sess = std::make_unique<ClaudeSpeechSession>(auth, cfg, on_event, user_data, cancel);
            break;
        case WP_PROVIDER_GEMINI:
            sess = std::make_unique<GeminiSpeechSession>(auth, cfg, on_event, user_data, cancel);
            break;
        case WP_PROVIDER_GROK:
            sess = std::make_unique<GrokSpeechSession>(auth, cfg, on_event, user_data, cancel);
            break;
        case WP_PROVIDER_UNKNOWN:
        default:
            wp::core::set_error(err, WP_ERR_INVALID_ARG, "Unsupported provider for audio stream");
            return nullptr;
    }

    if (sess->open(err) != WP_OK) return nullptr;
    return sess;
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

    auto info = inspect_audio_bytes(
        audio_bytes,
        audio_len,
        {},
        cfg.format,
        config != nullptr && cfg.format != WP_AUDIO_PCM16,
        cfg.sample_rate_hz,
        cfg.channels,
        err
    );
    if (!info.has_value()) return WP_ERR_INVALID_ARG;

    std::vector<std::uint8_t> pcm;
    std::uint32_t out_rate = info->sample_rate_hz > 0 ? info->sample_rate_hz : 16000;
    std::uint16_t out_ch = info->channels > 0 ? info->channels : 1;
    bool is_pcm_like =
        (info->format == WP_AUDIO_WAV || info->format == WP_AUDIO_PCM16);

    if (is_pcm_like) {
        std::uint32_t target_rate =
            (auth.provider == WP_PROVIDER_GEMINI) ? 16000 : (cfg.sample_rate_hz ? cfg.sample_rate_hz : out_rate);
        if (!prepare_pcm16(
                audio_bytes,
                audio_len,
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
            return WP_ERR_INVALID_ARG;
        }
        cfg.format = WP_AUDIO_PCM16;
        cfg.sample_rate_hz = out_rate;
        cfg.channels = out_ch;
    }

    auto sess = create_speech_session(auth, &cfg, on_event, user_data, cancel, err);
    if (!sess) return (err && err->status != WP_OK) ? err->status : WP_ERR_TRANSCRIPTION;

    const std::uint8_t *send_ptr = is_pcm_like ? pcm.data() : audio_bytes;
    const std::size_t send_len = is_pcm_like ? pcm.size() : audio_len;
    constexpr std::size_t kChunkBytes = 8192;
    for (std::size_t off = 0; off < send_len; off += kChunkBytes) {
        std::size_t n = std::min(kChunkBytes, send_len - off);
        wp_status_t rc = sess->push(send_ptr + off, n, err);
        if (rc != WP_OK) return rc;
    }
    return sess->finish(out_result_json, err);
}

}  // namespace wp::core::audio
