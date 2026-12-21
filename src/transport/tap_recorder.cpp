#include "transport/tap_recorder.hpp"

#include <openssl/sha.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>

#ifdef _WIN32
#  include <fcntl.h>
#  include <io.h>
#  include <sys/stat.h>
#else
#  include <fcntl.h>
#  include <sys/stat.h>
#  include <unistd.h>
#endif

namespace wp::core::transport {

namespace {

std::atomic<TapRecorder *> g_active_recorder{nullptr};
thread_local std::string g_scenario;

char ascii_lower_ch(char c) noexcept {
    return static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
}

bool is_b64url_char(char c) noexcept {
    return std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_';
}

bool is_email_local_char(char c) noexcept {
    return std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '_' || c == '-' ||
           c == '+';
}

bool is_text_content_type(std::string_view ct) {
    if (ct.empty()) return true;
    std::string low;
    low.reserve(ct.size());
    for (char c : ct) low.push_back(ascii_lower_ch(c));
    return low.find("json") != std::string::npos ||
           low.find("text/") != std::string::npos ||
           low.find("event-stream") != std::string::npos ||
           low.find("x-www-form-urlencoded") != std::string::npos ||
           low.find("javascript") != std::string::npos;
}

std::string json_escape(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 16);
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    static constexpr char kHex[] = "0123456789abcdef";
                    out += "\\u00";
                    out.push_back(kHex[(c >> 4) & 0xf]);
                    out.push_back(kHex[c & 0xf]);
                } else {
                    out.push_back(static_cast<char>(c));
                }
        }
    }
    return out;
}

std::vector<std::pair<std::string, std::string>> filter_headers(
    const std::vector<std::pair<std::string, std::string>> &hdrs
) {
    std::vector<std::pair<std::string, std::string>> out;
    for (const auto &[k, v] : hdrs) {
        if (!tap_is_allowed_response_header(k)) continue;
        std::string lk;
        lk.reserve(k.size());
        for (char c : k) lk.push_back(ascii_lower_ch(c));
        std::string val = (lk == "location") ? tap_strip_origin(v) : v;
        out.emplace_back(std::move(lk), std::move(val));
    }
    return out;
}

void append_headers_json(
    std::string &out, const std::vector<std::pair<std::string, std::string>> &hdrs
) {
    out.push_back('[');
    for (size_t i = 0; i < hdrs.size(); ++i) {
        if (i > 0) out.push_back(',');
        out += "[\"";
        out += json_escape(hdrs[i].first);
        out += "\",\"";
        out += json_escape(hdrs[i].second);
        out += "\"]";
    }
    out.push_back(']');
}

}  // namespace

TapRecorder *active_tap_recorder() noexcept {
    return g_active_recorder.load(std::memory_order_relaxed);
}

void set_active_tap_recorder(TapRecorder *recorder) noexcept {
    g_active_recorder.store(recorder, std::memory_order_release);
}

void set_tap_scenario(std::string_view name) {
    g_scenario.assign(name);
}

std::string current_tap_scenario() {
    return g_scenario.empty() ? std::string("default") : g_scenario;
}

bool tap_is_allowed_response_header(std::string_view name) {
    std::string low;
    low.reserve(name.size());
    for (char c : name) low.push_back(ascii_lower_ch(c));
    return low == "content-type" || low == "retry-after" || low == "transfer-encoding" ||
           low == "cache-control" || low == "location";
}

std::string tap_strip_origin(std::string_view url) {
    size_t scheme = url.find("://");
    if (scheme == std::string_view::npos) {
        return url.empty() ? std::string("/") : std::string(url);
    }
    size_t path = url.find('/', scheme + 3);
    if (path == std::string_view::npos) return "/";
    return std::string(url.substr(path));
}

std::string tap_base64_encode(const uint8_t *data, size_t len) {
    if (data == nullptr || len == 0) return {};
    static constexpr char kTable[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((len + 2) / 3) * 4);
    for (size_t i = 0; i < len; i += 3) {
        uint32_t v = static_cast<uint32_t>(data[i]) << 16;
        if (i + 1 < len) v |= static_cast<uint32_t>(data[i + 1]) << 8;
        if (i + 2 < len) v |= static_cast<uint32_t>(data[i + 2]);
        out.push_back(kTable[(v >> 18) & 0x3f]);
        out.push_back(kTable[(v >> 12) & 0x3f]);
        out.push_back((i + 1 < len) ? kTable[(v >> 6) & 0x3f] : '=');
        out.push_back((i + 2 < len) ? kTable[v & 0x3f] : '=');
    }
    return out;
}

std::string tap_sha256_hex(const uint8_t *data, size_t len) {
    unsigned char digest[SHA256_DIGEST_LENGTH];
    static const uint8_t kEmpty = 0;
    SHA256(data ? data : &kEmpty, len, digest);
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out(SHA256_DIGEST_LENGTH * 2, '\0');
    for (size_t i = 0; i < SHA256_DIGEST_LENGTH; ++i) {
        out[i * 2] = kHex[(digest[i] >> 4) & 0xf];
        out[i * 2 + 1] = kHex[digest[i] & 0xf];
    }
    return out;
}

std::string tap_sanitize_text(std::string_view input) {
    if (input.empty()) return {};
    std::string out;
    out.reserve(input.size());
    size_t i = 0;
    const size_t n = input.size();
    while (i < n) {
        // 1. Redact Bearer tokens: "Bearer <tok>"
        if (i + 7 <= n &&
            ascii_lower_ch(input[i]) == 'b' &&
            ascii_lower_ch(input[i + 1]) == 'e' &&
            ascii_lower_ch(input[i + 2]) == 'a' &&
            ascii_lower_ch(input[i + 3]) == 'r' &&
            ascii_lower_ch(input[i + 4]) == 'e' &&
            ascii_lower_ch(input[i + 5]) == 'r' &&
            input[i + 6] == ' ') {
            out += "Bearer [REDACTED]";
            i += 7;
            while (i < n && (is_b64url_char(input[i]) || input[i] == '.')) ++i;
            continue;
        }
        // 2. Redact JWTs: "eyJ<hdr>.<payload>.<sig>"
        if (i + 12 < n && input[i] == 'e' && input[i + 1] == 'y' && input[i + 2] == 'J' &&
            (i == 0 || !is_b64url_char(input[i - 1]))) {
            size_t j = i;
            int dots = 0;
            while (j < n && (is_b64url_char(input[j]) || input[j] == '.')) {
                if (input[j] == '.') ++dots;
                ++j;
            }
            if (dots == 2 && (j - i) >= 32) {
                out += "[REDACTED_JWT]";
                i = j;
                continue;
            }
        }
        // 3. Redact email addresses: local@domain.tld (leave @ mentions without dot untouched)
        if (input[i] == '@' && !out.empty() && is_email_local_char(out.back())) {
            size_t j = i + 1;
            bool saw_dot = false;
            while (j < n && (std::isalnum(static_cast<unsigned char>(input[j])) ||
                             input[j] == '.' || input[j] == '-')) {
                if (input[j] == '.') saw_dot = true;
                ++j;
            }
            if (saw_dot && j > i + 4) {
                while (!out.empty() && is_email_local_char(out.back())) out.pop_back();
                out += "[REDACTED_EMAIL]";
                i = j;
                continue;
            }
        }
        out.push_back(input[i]);
        ++i;
    }
    return out;
}

TapRecorder::TapRecorder(std::string output_path) : output_path_(std::move(output_path)) {
    std::filesystem::path p(output_path_);
    if (p.has_parent_path()) {
        std::error_code ec;
        std::filesystem::create_directories(p.parent_path(), ec);
#ifndef _WIN32
        ::chmod(p.parent_path().c_str(), 0700);
#endif
    }
#ifdef _WIN32
    fd_ = _open(output_path_.c_str(), _O_CREAT | _O_TRUNC | _O_WRONLY | _O_BINARY, _S_IREAD | _S_IWRITE);
#else
    fd_ = ::open(output_path_.c_str(), O_CREAT | O_TRUNC | O_WRONLY | O_CLOEXEC, 0600);
    if (fd_ >= 0) ::fchmod(fd_, 0600);
#endif
}

TapRecorder::~TapRecorder() {
    flush_all_ws();
    if (fd_ >= 0) {
#ifdef _WIN32
        _close(fd_);
#else
        ::close(fd_);
#endif
        fd_ = -1;
    }
}

void TapRecorder::write_json_line(const std::string &line) {
    if (fd_ < 0) return;
    std::string buf = line;
    buf.push_back('\n');
    std::lock_guard<std::mutex> lock(mu_);
    size_t off = 0;
    while (off < buf.size()) {
#ifdef _WIN32
        int w = _write(fd_, buf.data() + off, static_cast<unsigned int>(buf.size() - off));
#else
        ssize_t w = ::write(fd_, buf.data() + off, buf.size() - off);
#endif
        if (w <= 0) break;
        off += static_cast<size_t>(w);
    }
    bytes_written_.fetch_add(off, std::memory_order_relaxed);
}

void TapRecorder::record_http(
    std::string_view method,
    std::string_view url,
    std::string_view req_content_type,
    const uint8_t *req_body,
    size_t req_len,
    uint32_t status_code,
    const std::vector<std::pair<std::string, std::string>> &resp_headers,
    const uint8_t *resp_body,
    size_t resp_len
) {
    if (fd_ < 0) return;
    auto clean_hdrs = filter_headers(resp_headers);
    std::string resp_ct;
    for (const auto &[k, v] : clean_hdrs) {
        if (k == "content-type") {
            resp_ct = v;
            break;
        }
    }
    std::string body_b64;
    if (resp_body != nullptr && resp_len > 0) {
        if (is_text_content_type(resp_ct)) {
            std::string clean = tap_sanitize_text(
                std::string_view(reinterpret_cast<const char *>(resp_body), resp_len)
            );
            body_b64 = tap_base64_encode(
                reinterpret_cast<const uint8_t *>(clean.data()), clean.size()
            );
        } else {
            body_b64 = tap_base64_encode(resp_body, resp_len);
        }
    }
    uint64_t seq = seq_.fetch_add(1, std::memory_order_relaxed) + 1;
    std::string out;
    out.reserve(body_b64.size() + 256);
    out += "{\"seq\":";
    out += std::to_string(seq);
    out += ",\"scenario\":\"";
    out += json_escape(current_tap_scenario());
    out += "\",\"kind\":\"http\",\"req\":{\"method\":\"";
    out += json_escape(method);
    out += "\",\"path\":\"";
    out += json_escape(tap_strip_origin(url));
    out += "\",\"ct\":\"";
    out += json_escape(req_content_type);
    out += "\",\"body_sha256\":\"";
    out += tap_sha256_hex(req_body, req_len);
    out += "\"},\"resp\":{\"status\":";
    out += std::to_string(status_code);
    out += ",\"headers\":";
    append_headers_json(out, clean_hdrs);
    out += ",\"body_b64\":\"";
    out += body_b64;
    out += "\"}}";
    write_json_line(out);
}

void TapRecorder::record_http_stream(
    std::string_view method,
    std::string_view url,
    std::string_view req_content_type,
    const uint8_t *req_body,
    size_t req_len,
    uint32_t status_code,
    const std::vector<std::pair<std::string, std::string>> &resp_headers,
    const std::vector<std::pair<uint32_t, std::string>> &raw_chunks
) {
    if (fd_ < 0) return;
    auto clean_hdrs = filter_headers(resp_headers);
    uint64_t seq = seq_.fetch_add(1, std::memory_order_relaxed) + 1;
    std::string out;
    out.reserve(512 + raw_chunks.size() * 64);
    out += "{\"seq\":";
    out += std::to_string(seq);
    out += ",\"scenario\":\"";
    out += json_escape(current_tap_scenario());
    out += "\",\"kind\":\"http_stream\",\"req\":{\"method\":\"";
    out += json_escape(method);
    out += "\",\"path\":\"";
    out += json_escape(tap_strip_origin(url));
    out += "\",\"ct\":\"";
    out += json_escape(req_content_type);
    out += "\",\"body_sha256\":\"";
    out += tap_sha256_hex(req_body, req_len);
    out += "\"},\"resp\":{\"status\":";
    out += std::to_string(status_code);
    out += ",\"headers\":";
    append_headers_json(out, clean_hdrs);
    out += ",\"chunks\":[";
    for (size_t i = 0; i < raw_chunks.size(); ++i) {
        if (i > 0) out.push_back(',');
        std::string clean = tap_sanitize_text(raw_chunks[i].second);
        out += "{\"delay_ms\":";
        out += std::to_string(std::min<uint32_t>(raw_chunks[i].first, 200));
        out += ",\"data_b64\":\"";
        out += tap_base64_encode(reinterpret_cast<const uint8_t *>(clean.data()), clean.size());
        out += "\"}";
    }
    out += "]}}";
    write_json_line(out);
}

uint64_t TapRecorder::begin_ws_session(std::string_view url) {
    uint64_t id = next_ws_id_.fetch_add(1, std::memory_order_relaxed);
    std::lock_guard<std::mutex> lock(mu_);
    active_ws_.push_back(TapWsSession{
        id,
        current_tap_scenario(),
        tap_strip_origin(url),
        std::chrono::steady_clock::now(),
        {},
    });
    return id;
}

void TapRecorder::record_ws_frame(
    uint64_t session_id, bool inbound, uint32_t flags, const uint8_t *data, size_t len
) {
    if (session_id == 0) return;
    auto now = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> lock(mu_);
    for (auto &sess : active_ws_) {
        if (sess.id != session_id) continue;
        uint32_t delay = static_cast<uint32_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(now - sess.last_ts).count()
        );
        sess.last_ts = now;
        std::string b64;
        if (data != nullptr && len > 0) {
            if ((flags & 0x01u) != 0) {  // WP_WS_TEXT
                std::string clean = tap_sanitize_text(
                    std::string_view(reinterpret_cast<const char *>(data), len)
                );
                b64 = tap_base64_encode(
                    reinterpret_cast<const uint8_t *>(clean.data()), clean.size()
                );
            } else {
                b64 = tap_base64_encode(data, len);
            }
        }
        sess.frames.push_back(TapWsFrame{inbound, flags, std::min<uint32_t>(delay, 200), std::move(b64)});
        return;
    }
}

void TapRecorder::end_ws_session(uint64_t session_id) {
    if (session_id == 0) return;
    TapWsSession taken;
    bool found = false;
    {
        std::lock_guard<std::mutex> lock(mu_);
        auto it = std::find_if(active_ws_.begin(), active_ws_.end(), [session_id](const TapWsSession &s) {
            return s.id == session_id;
        });
        if (it != active_ws_.end()) {
            taken = std::move(*it);
            active_ws_.erase(it);
            found = true;
        }
    }
    if (!found || fd_ < 0) return;
    uint64_t seq = seq_.fetch_add(1, std::memory_order_relaxed) + 1;
    std::string out;
    out.reserve(256 + taken.frames.size() * 64);
    out += "{\"seq\":";
    out += std::to_string(seq);
    out += ",\"scenario\":\"";
    out += json_escape(taken.scenario);
    out += "\",\"kind\":\"ws_session\",\"req\":{\"path\":\"";
    out += json_escape(taken.path_and_query);
    out += "\"},\"frames\":[";
    for (size_t i = 0; i < taken.frames.size(); ++i) {
        if (i > 0) out.push_back(',');
        out += "{\"dir\":\"";
        out += taken.frames[i].inbound ? "in" : "out";
        out += "\",\"flags\":";
        out += std::to_string(taken.frames[i].flags);
        out += ",\"delay_ms\":";
        out += std::to_string(taken.frames[i].delay_ms);
        out += ",\"data_b64\":\"";
        out += taken.frames[i].data_b64;
        out += "\"}";
    }
    out += "]}";
    write_json_line(out);
}

void TapRecorder::flush_all_ws() {
    std::vector<uint64_t> ids;
    {
        std::lock_guard<std::mutex> lock(mu_);
        ids.reserve(active_ws_.size());
        for (const auto &s : active_ws_) ids.push_back(s.id);
    }
    for (uint64_t id : ids) end_ws_session(id);
}

}  // namespace wp::core::transport
