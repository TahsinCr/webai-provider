#include "core/providers/common.hpp"

#include <array>
#include <cctype>
#include <cstdio>
#include <openssl/rand.h>

#include "core/error.hpp"

namespace wp::core::providers {

std::string generate_uuid_v4() {
    std::array<unsigned char, 16> bytes{};
    if (RAND_bytes(bytes.data(), static_cast<int>(bytes.size())) != 1) {
        return "00000000-0000-4000-8000-000000000000";
    }
    bytes[6] = static_cast<unsigned char>((bytes[6] & 0x0Fu) | 0x40u);
    bytes[8] = static_cast<unsigned char>((bytes[8] & 0x3Fu) | 0x80u);
    char buf[37];
    std::snprintf(
        buf,
        sizeof(buf),
        "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
        bytes[0], bytes[1], bytes[2], bytes[3],
        bytes[4], bytes[5], bytes[6], bytes[7],
        bytes[8], bytes[9], bytes[10], bytes[11],
        bytes[12], bytes[13], bytes[14], bytes[15]
    );
    return std::string(buf, 36);
}

std::string url_encode(std::string_view s) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(kHex[(c >> 4) & 0xFu]);
            out.push_back(kHex[c & 0xFu]);
        }
    }
    return out;
}

std::string build_cookie_header(const std::map<std::string, std::string> &cookies) {
    std::string out;
    for (const auto &[k, v] : cookies) {
        if (k.empty()) continue;
        if (!out.empty()) out.append("; ");
        out.append(k);
        out.push_back('=');
        out.append(v);
    }
    return out;
}

std::string ascii_lower(std::string_view s) {
    std::string out(s);
    for (char &ch : out) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return out;
}

bool contains_ci(std::string_view haystack, std::string_view needle) noexcept {
    if (needle.empty()) return true;
    if (haystack.size() < needle.size()) return false;
    for (size_t i = 0; i <= haystack.size() - needle.size(); ++i) {
        bool match = true;
        for (size_t j = 0; j < needle.size(); ++j) {
            if (std::tolower(static_cast<unsigned char>(haystack[i + j])) !=
                std::tolower(static_cast<unsigned char>(needle[j]))) {
                match = false;
                break;
            }
        }
        if (match) return true;
    }
    return false;
}

wp_status_t http_send_raw(
    wp_transport_t *transport,
    std::string_view method,
    std::string_view url,
    const std::vector<std::pair<std::string, std::string>> &headers,
    const std::map<std::string, std::string> &cookies,
    std::string_view body,
    bool check_status,
    wp_cancel_token_t *cancel,
    HttpRespGuard &out_resp,
    wp_timing_snapshot_t *out_timing,
    wp_error_t *err
) {
    std::vector<wp_kv_t> hkv;
    hkv.reserve(headers.size());
    for (const auto &[k, v] : headers) {
        hkv.push_back(wp_kv_t{c_from_sv(k), c_from_sv(v)});
    }
    std::vector<wp_kv_t> ckv;
    ckv.reserve(cookies.size());
    for (const auto &[k, v] : cookies) {
        ckv.push_back(wp_kv_t{c_from_sv(k), c_from_sv(v)});
    }

    wp_http_request_t req{};
    wp_http_request_init(&req);
    req.method = c_from_sv(method);
    req.url = c_from_sv(url);
    req.headers = wp_kv_list_t{hkv.empty() ? nullptr : hkv.data(), hkv.size()};
    req.cookies = wp_kv_list_t{ckv.empty() ? nullptr : ckv.data(), ckv.size()};
    req.body = wp_bytes_view_t{
        body.empty() ? nullptr : reinterpret_cast<const uint8_t *>(body.data()),
        body.size(),
    };
    req.check_status = check_status ? 1 : 0;

    return wp_transport_send(transport, &req, cancel, &out_resp.raw, out_timing, err);
}

std::optional<wp::core::json::JsonDoc> http_send_json(
    wp_transport_t *transport,
    std::string_view method,
    std::string_view url,
    const std::vector<std::pair<std::string, std::string>> &headers,
    const std::map<std::string, std::string> &cookies,
    std::string_view body,
    bool check_status,
    wp_cancel_token_t *cancel,
    wp_error_t *err
) {
    HttpRespGuard resp;
    if (http_send_raw(
            transport,
            method,
            url,
            headers,
            cookies,
            body,
            check_status,
            cancel,
            resp,
            nullptr,
            err
        ) != WP_OK) {
        return std::nullopt;
    }
    if (resp.raw.status_code == 204 || resp.text().empty()) {
        return wp::core::json::JsonDoc::parse("{}", err);
    }
    return wp::core::json::JsonDoc::parse(resp.text(), err);
}

struct ModelCatalog::Result {
    std::string body;
    wp_status_t status = WP_OK;
    wp_error_t error{};
    Result() { wp_error_init(&error); }
    ~Result() { wp_error_reset(&error); }
};

ModelCatalog::Snapshot ModelCatalog::current_locked() {
    if (cached_ && Clock::now() >= expiry_) cached_.reset();
    return cached_;
}

void ModelCatalog::clear() {
    std::lock_guard lock(mu_);
    ++generation_;
    cached_.reset();
}

wp_status_t ModelCatalog::load(
    bool refresh, std::string_view provider, std::string &out, wp_error_t *err, const Fetch &fetch
) {
    uint64_t generation;
    Snapshot hit;
    {
        std::lock_guard lock(mu_);
        generation = generation_;
        if (!refresh) hit = current_locked();
    }
    if (hit) {
        out = hit->body;
        return WP_OK;
    }
    auto flight = requests_.execute(generation, nullptr, [&](const auto &) -> Snapshot {
        if (!refresh) {
            std::lock_guard lock(mu_);
            if (generation == generation_) {
                if (auto cached = current_locked()) return cached;
            }
        }
        auto result = std::make_shared<Result>();
        HttpRespGuard response;
        result->status = fetch(response, &result->error);
        if (result->status != WP_OK) return result;
        if (!json::JsonDoc::parse(response.text(), &result->error)) {
            result->status = WP_ERR_PROVIDER;
            return result;
        }
        result->body = response.text();
        std::lock_guard lock(mu_);
        // A request from a closed session must not populate a reopened one.
        if (generation == generation_) {
            cached_ = result->body.size() <= 512 * 1024 ? result : nullptr;
            expiry_ = Clock::now() + std::chrono::seconds(300);
        }
        return result;
    });
    if (!flight.value) return set_error(err, WP_ERR_PROVIDER, "Failed to load models", provider);
    const auto &result = **flight.value;
    if (result.status != WP_OK) {
        const auto &e = result.error;
        return set_error(
            err, result.status, e.message ? std::string_view(e.message, e.message_len) : "Failed to load models",
            provider, e.http_status, e.retry_after_ms, e.message_submitted,
            static_cast<wp_capability_t>(e.capability), e.fatal != 0
        );
    }
    out = result.body;
    return WP_OK;
}

StreamEventEmitter::StreamEventEmitter(wp_stream_event_cb cb, void *userdata)
    : cb_(cb), userdata_(userdata), machine_(wp::core::make_operation_machine()) {}

void StreamEventEmitter::ensure_streaming() noexcept {
    if (machine_.state() == WP_OP_PENDING) machine_.transition(WP_OP_PREPARING);
    if (machine_.state() == WP_OP_PREPARING) machine_.transition(WP_OP_SENDING);
    if (machine_.state() == WP_OP_SENDING) machine_.transition(WP_OP_STREAMING);
}

bool StreamEventEmitter::dispatch(
    wp_stream_event_kind_t kind,
    std::string_view part_id,
    std::string_view text,
    std::string_view meta_json,
    wp_research_status_t rstatus
) {
    if (aborted_) return false;
    if (cb_ == nullptr) return true;
    wp_stream_event_t ev{};
    ev.struct_size = sizeof(wp_stream_event_t);
    ev.kind = kind;
    ev.operation_state = machine_.state();
    ev.part_id = c_from_sv(part_id);
    ev.text = c_from_sv(text);
    ev.metadata_json = c_from_sv(meta_json);
    ev.research_status = rstatus;
    if (cb_(&ev, userdata_) != 0) {
        aborted_ = true;
        return false;
    }
    return true;
}

void StreamEventEmitter::close_thinking() {
    if (thinking_open_) {
        thinking_open_ = false;
        dispatch(WP_EVENT_THINKING_END, thinking_part_id_);
    }
}

void StreamEventEmitter::close_output() {
    if (output_open_) {
        output_open_ = false;
        dispatch(WP_EVENT_OUTPUT_END, output_part_id_);
    }
}

bool StreamEventEmitter::emit_thinking_delta(std::string_view part_id, std::string_view text) {
    ensure_streaming();
    if (!thinking_open_ || thinking_part_id_ != part_id) {
        close_thinking();
        thinking_part_id_.assign(part_id);
        thinking_open_ = true;
        if (!dispatch(WP_EVENT_THINKING_BEGIN, thinking_part_id_)) return false;
    }
    return dispatch(WP_EVENT_THINKING_DELTA, thinking_part_id_, text);
}

bool StreamEventEmitter::emit_thinking_replace(std::string_view part_id, std::string_view text) {
    ensure_streaming();
    if (!thinking_open_ || thinking_part_id_ != part_id) {
        close_thinking();
        thinking_part_id_.assign(part_id);
        thinking_open_ = true;
        if (!dispatch(WP_EVENT_THINKING_BEGIN, thinking_part_id_)) return false;
    }
    return dispatch(WP_EVENT_THINKING_REPLACE, thinking_part_id_, text);
}

bool StreamEventEmitter::emit_output_delta(std::string_view part_id, std::string_view text) {
    ensure_streaming();
    close_thinking();
    if (!output_open_ || output_part_id_ != part_id) {
        close_output();
        output_part_id_.assign(part_id);
        output_open_ = true;
        if (!dispatch(WP_EVENT_OUTPUT_BEGIN, output_part_id_)) return false;
    }
    return dispatch(WP_EVENT_OUTPUT_DELTA, output_part_id_, text);
}

bool StreamEventEmitter::emit_output_replace(std::string_view part_id, std::string_view text) {
    ensure_streaming();
    close_thinking();
    if (!output_open_ || output_part_id_ != part_id) {
        close_output();
        output_part_id_.assign(part_id);
        output_open_ = true;
        if (!dispatch(WP_EVENT_OUTPUT_BEGIN, output_part_id_)) return false;
    }
    return dispatch(WP_EVENT_OUTPUT_REPLACE, output_part_id_, text);
}

bool StreamEventEmitter::emit_tool(
    std::string_view part_id, std::string_view text, std::string_view meta_json
) {
    ensure_streaming();
    return dispatch(WP_EVENT_TOOL_EVENT, part_id, text, meta_json);
}

bool StreamEventEmitter::emit_source(std::string_view meta_json) {
    ensure_streaming();
    return dispatch(WP_EVENT_SOURCE_DISCOVERED, {}, {}, meta_json);
}

bool StreamEventEmitter::emit_artifact(
    std::string_view part_id, std::string_view text, std::string_view meta_json
) {
    ensure_streaming();
    return dispatch(WP_EVENT_ARTIFACT_DISCOVERED, part_id, text, meta_json);
}

bool StreamEventEmitter::emit_research_plan(
    wp_research_status_t status, std::string_view text, std::string_view meta_json
) {
    ensure_streaming();
    return dispatch(WP_EVENT_RESEARCH_PLAN_READY, {}, text, meta_json, status);
}

bool StreamEventEmitter::emit_complete(std::string_view meta_json) {
    if (terminal_emitted_) return !aborted_;
    ensure_streaming();
    close_thinking();
    close_output();
    machine_.transition(WP_OP_COMPLETED);
    if (!dispatch(WP_EVENT_GENERATION_END, {}, {}, meta_json)) {
        terminal_emitted_ = true;
        return false;
    }
    terminal_emitted_ = true;
    return dispatch(WP_EVENT_STATUS_TERMINAL);
}

wp_status_t StreamEventEmitter::result(wp_error_t *err, std::string_view provider) const noexcept {
    if (!aborted_) return WP_OK;
    return set_error(
        err, WP_ERR_CANCELLED, "Stream cancelled by callback", provider, 0, -1, WP_TRISTATE_TRUE
    );
}

void StreamEventEmitter::emit_terminal_failure(bool cancelled) {
    if (terminal_emitted_) return;
    close_thinking();
    close_output();
    wp_operation_state_t target = cancelled ? WP_OP_CANCELLED : WP_OP_FAILED;
    machine_.transition(target);
    terminal_emitted_ = true;
    dispatch(WP_EVENT_STATUS_TERMINAL);
}

}  // namespace wp::core::providers
