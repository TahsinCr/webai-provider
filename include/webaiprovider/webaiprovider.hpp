#ifndef WEBAIPROVIDER_WEBAIPROVIDER_HPP
#define WEBAIPROVIDER_WEBAIPROVIDER_HPP

#include <algorithm>
#include <cctype>
#include <charconv>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

#include "events.hpp"
#include "webaiprovider.h"

namespace wp {

struct Error {
    wp_status_t status = WP_OK;
    std::uint32_t http_status = 0;
    std::int64_t retry_after_ms = -1;
    wp_tristate_t message_submitted = WP_TRISTATE_UNKNOWN;
    wp_capability_t capability = WP_CAP_NONE;
    bool fatal = true;
    std::string code;
    std::string provider;
    std::string message;

    static Error from_c(const wp_error_t &err) {
        Error out;
        out.status = err.status;
        out.http_status = err.http_status;
        out.retry_after_ms = err.retry_after_ms;
        out.message_submitted = err.message_submitted;
        out.capability = static_cast<wp_capability_t>(err.capability);
        out.fatal = err.fatal != 0;
        out.code = err.code[0] != '\0' ? std::string(err.code) : std::string(wp_status_code_name(err.status));
        out.provider = err.provider[0] != '\0' ? std::string(err.provider) : std::string();
        if (err.message != nullptr && err.message_len > 0) {
            out.message.assign(err.message, err.message_len);
        }
        return out;
    }

    static Error make(wp_status_t st, std::string msg, std::string_view prov = {}) {
        Error out;
        out.status = st;
        out.code = wp_status_code_name(st);
        out.provider.assign(prov);
        out.message = std::move(msg);
        return out;
    }
};

template <typename T>
class Result {
public:
    Result(T value) : storage_(std::move(value)) {}
    Result(Error error) : storage_(std::move(error)) {}

    [[nodiscard]] bool has_value() const noexcept { return std::holds_alternative<T>(storage_); }
    explicit operator bool() const noexcept { return has_value(); }

    T &value() & { return std::get<T>(storage_); }
    const T &value() const & { return std::get<T>(storage_); }
    T &&value() && { return std::move(std::get<T>(storage_)); }

    Error &error() & { return std::get<Error>(storage_); }
    const Error &error() const & { return std::get<Error>(storage_); }

private:
    std::variant<T, Error> storage_;
};

template <>
class Result<void> {
public:
    Result() = default;
    Result(Error error) : error_(std::move(error)), ok_(false) {}

    static Result ok() { return Result{}; }

    [[nodiscard]] bool has_value() const noexcept { return ok_; }
    explicit operator bool() const noexcept { return ok_; }
    [[nodiscard]] const Error &error() const & { return error_; }

private:
    Error error_;
    bool ok_ = true;
};

namespace detail {

class ErrorGuard {
public:
    ErrorGuard() { wp_error_init(&err_); }
    ~ErrorGuard() { wp_error_reset(&err_); }
    ErrorGuard(const ErrorGuard &) = delete;
    ErrorGuard &operator=(const ErrorGuard &) = delete;

    wp_error_t *ptr() noexcept { return &err_; }
    [[nodiscard]] Error to_error() const { return Error::from_c(err_); }

private:
    wp_error_t err_{};
};

inline wp_str_view_t to_view(std::string_view sv) noexcept {
    return wp_str_view_t{sv.empty() ? nullptr : sv.data(), sv.size()};
}

inline wp_bytes_view_t to_bytes(std::span<const std::uint8_t> bytes) noexcept {
    return wp_bytes_view_t{bytes.empty() ? nullptr : bytes.data(), bytes.size()};
}

inline std::string take_owned_str(wp_owned_str_t &owned) {
    std::string out;
    if (owned.data != nullptr && owned.len > 0) {
        out.assign(owned.data, owned.len);
    }
    wp_owned_str_free(&owned);
    return out;
}

inline std::string to_lower_ascii(std::string_view s) {
    std::string out(s);
    for (char &c : out) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

inline bool match_text_ci(std::string_view hay, std::string_view needle_low, wp_match_mode_t mode) {
    if (needle_low.empty()) {
        return true;
    }
    if (hay.empty()) {
        return false;
    }
    std::string low = to_lower_ascii(hay);
    switch (mode) {
        case WP_MATCH_EXACT:
            return low == needle_low;
        case WP_MATCH_STARTS_WITH:
            return low.starts_with(needle_low);
        case WP_MATCH_ENDS_WITH:
            return low.ends_with(needle_low);
        case WP_MATCH_CONTAINS:
        default:
            return low.find(needle_low) != std::string::npos;
    }
}

inline std::string json_escape(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 8);
    out.push_back('"');
    for (unsigned char c : s) {
        switch (c) {
            case '"':
                out += "\\\"";
                break;
            case '\\':
                out += "\\\\";
                break;
            case '\b':
                out += "\\b";
                break;
            case '\f':
                out += "\\f";
                break;
            case '\n':
                out += "\\n";
                break;
            case '\r':
                out += "\\r";
                break;
            case '\t':
                out += "\\t";
                break;
            default:
                if (c < 0x20) {
                    static constexpr char kHex[] = "0123456789abcdef";
                    out += "\\u00";
                    out.push_back(kHex[(c >> 4) & 0x0F]);
                    out.push_back(kHex[c & 0x0F]);
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    out.push_back('"');
    return out;
}

struct JsonValue;
using JsonArray = std::vector<JsonValue>;
using JsonObject = std::map<std::string, JsonValue, std::less<>>;

struct JsonValue {
    using Storage = std::variant<std::nullptr_t, bool, std::int64_t, double, std::string, JsonArray, JsonObject>;
    Storage value = nullptr;

    [[nodiscard]] bool is_null() const noexcept { return std::holds_alternative<std::nullptr_t>(value); }
    [[nodiscard]] bool is_bool() const noexcept { return std::holds_alternative<bool>(value); }
    [[nodiscard]] bool is_int() const noexcept { return std::holds_alternative<std::int64_t>(value); }
    [[nodiscard]] bool is_double() const noexcept { return std::holds_alternative<double>(value); }
    [[nodiscard]] bool is_string() const noexcept { return std::holds_alternative<std::string>(value); }
    [[nodiscard]] bool is_array() const noexcept { return std::holds_alternative<JsonArray>(value); }
    [[nodiscard]] bool is_object() const noexcept { return std::holds_alternative<JsonObject>(value); }

    [[nodiscard]] const JsonObject *as_object() const noexcept {
        return std::get_if<JsonObject>(&value);
    }
    [[nodiscard]] const JsonArray *as_array() const noexcept {
        return std::get_if<JsonArray>(&value);
    }
    [[nodiscard]] std::optional<std::string_view> as_str() const noexcept {
        if (const auto *s = std::get_if<std::string>(&value)) {
            return std::string_view(*s);
        }
        return std::nullopt;
    }
    [[nodiscard]] std::optional<bool> as_bool() const noexcept {
        if (const auto *b = std::get_if<bool>(&value)) {
            return *b;
        }
        return std::nullopt;
    }
    [[nodiscard]] std::optional<std::int64_t> as_i64() const noexcept {
        if (const auto *i = std::get_if<std::int64_t>(&value)) {
            return *i;
        }
        if (const auto *d = std::get_if<double>(&value)) {
            return static_cast<std::int64_t>(*d);
        }
        return std::nullopt;
    }
    [[nodiscard]] std::optional<double> as_f64() const noexcept {
        if (const auto *d = std::get_if<double>(&value)) {
            return *d;
        }
        if (const auto *i = std::get_if<std::int64_t>(&value)) {
            return static_cast<double>(*i);
        }
        return std::nullopt;
    }

    [[nodiscard]] const JsonValue *get(std::string_view key) const noexcept {
        const auto *obj = as_object();
        if (obj == nullptr) {
            return nullptr;
        }
        auto it = obj->find(key);
        return it == obj->end() ? nullptr : &it->second;
    }
};

class JsonParser {
public:
    explicit JsonParser(std::string_view input) noexcept : src_(input) {}

    std::optional<JsonValue> parse_root() {
        skip_ws();
        auto val = parse_value(0);
        if (!val.has_value()) {
            return std::nullopt;
        }
        skip_ws();
        if (pos_ != src_.size()) {
            return std::nullopt;
        }
        return val;
    }

private:
    static constexpr int kMaxDepth = 64;

    void skip_ws() noexcept {
        while (pos_ < src_.size()) {
            char c = src_[pos_];
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
                ++pos_;
            } else {
                break;
            }
        }
    }

    std::optional<JsonValue> parse_value(int depth) {
        if (depth > kMaxDepth) {
            return std::nullopt;
        }
        skip_ws();
        if (pos_ >= src_.size()) {
            return std::nullopt;
        }
        char c = src_[pos_];
        if (c == '"') {
            auto s = parse_string();
            if (!s.has_value()) return std::nullopt;
            return JsonValue{std::move(*s)};
        }
        if (c == '{') {
            return parse_object(depth + 1);
        }
        if (c == '[') {
            return parse_array(depth + 1);
        }
        if (c == 't' && src_.substr(pos_).starts_with("true")) {
            pos_ += 4;
            return JsonValue{true};
        }
        if (c == 'f' && src_.substr(pos_).starts_with("false")) {
            pos_ += 5;
            return JsonValue{false};
        }
        if (c == 'n' && src_.substr(pos_).starts_with("null")) {
            pos_ += 4;
            return JsonValue{nullptr};
        }
        if (c == '-' || (c >= '0' && c <= '9')) {
            return parse_number();
        }
        return std::nullopt;
    }

    static bool parse_hex4(std::string_view s, std::uint32_t &out) noexcept {
        if (s.size() < 4) {
            return false;
        }
        std::uint32_t v = 0;
        for (int i = 0; i < 4; ++i) {
            char ch = s[static_cast<std::size_t>(i)];
            v <<= 4;
            if (ch >= '0' && ch <= '9') v |= static_cast<std::uint32_t>(ch - '0');
            else if (ch >= 'a' && ch <= 'f') v |= static_cast<std::uint32_t>(ch - 'a' + 10);
            else if (ch >= 'A' && ch <= 'F') v |= static_cast<std::uint32_t>(ch - 'A' + 10);
            else return false;
        }
        out = v;
        return true;
    }

    static void append_utf8(std::string &out, std::uint32_t cp) {
        if (cp <= 0x7F) {
            out.push_back(static_cast<char>(cp));
        } else if (cp <= 0x7FF) {
            out.push_back(static_cast<char>(0xC0 | ((cp >> 6) & 0x1F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp <= 0xFFFF) {
            out.push_back(static_cast<char>(0xE0 | ((cp >> 12) & 0x0F)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp <= 0x10FFFF) {
            out.push_back(static_cast<char>(0xF0 | ((cp >> 18) & 0x07)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
    }

    std::optional<std::string> parse_string() {
        if (pos_ >= src_.size() || src_[pos_] != '"') {
            return std::nullopt;
        }
        ++pos_;
        std::string out;
        while (pos_ < src_.size()) {
            char c = src_[pos_++];
            if (c == '"') {
                return out;
            }
            if (static_cast<unsigned char>(c) < 0x20) {
                return std::nullopt;
            }
            if (c == '\\') {
                if (pos_ >= src_.size()) return std::nullopt;
                char esc = src_[pos_++];
                switch (esc) {
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/': out.push_back('/'); break;
                    case 'b': out.push_back('\b'); break;
                    case 'f': out.push_back('\f'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    case 'u': {
                        if (pos_ + 4 > src_.size()) return std::nullopt;
                        std::uint32_t cp = 0;
                        if (!parse_hex4(src_.substr(pos_, 4), cp)) return std::nullopt;
                        pos_ += 4;
                        if (cp >= 0xD800 && cp <= 0xDBFF) {
                            if (pos_ + 6 <= src_.size() && src_[pos_] == '\\' && src_[pos_ + 1] == 'u') {
                                std::uint32_t low = 0;
                                if (!parse_hex4(src_.substr(pos_ + 2, 4), low)) return std::nullopt;
                                if (low >= 0xDC00 && low <= 0xDFFF) {
                                    pos_ += 6;
                                    cp = 0x10000 + (((cp - 0xD800) << 10) | (low - 0xDC00));
                                }
                            }
                        }
                        append_utf8(out, cp);
                        break;
                    }
                    default:
                        return std::nullopt;
                }
            } else {
                out.push_back(c);
            }
        }
        return std::nullopt;
    }

    std::optional<JsonValue> parse_number() {
        std::size_t start = pos_;
        bool is_float = false;
        if (src_[pos_] == '-') ++pos_;
        if (pos_ >= src_.size()) return std::nullopt;
        if (src_[pos_] == '0') {
            ++pos_;
        } else if (src_[pos_] >= '1' && src_[pos_] <= '9') {
            while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') ++pos_;
        } else {
            return std::nullopt;
        }
        if (pos_ < src_.size() && src_[pos_] == '.') {
            is_float = true;
            ++pos_;
            if (pos_ >= src_.size() || src_[pos_] < '0' || src_[pos_] > '9') return std::nullopt;
            while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') ++pos_;
        }
        if (pos_ < src_.size() && (src_[pos_] == 'e' || src_[pos_] == 'E')) {
            is_float = true;
            ++pos_;
            if (pos_ < src_.size() && (src_[pos_] == '+' || src_[pos_] == '-')) ++pos_;
            if (pos_ >= src_.size() || src_[pos_] < '0' || src_[pos_] > '9') return std::nullopt;
            while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') ++pos_;
        }
        std::string_view token = src_.substr(start, pos_ - start);
        if (!is_float) {
            std::int64_t i64 = 0;
            auto [ptr, ec] = std::from_chars(token.data(), token.data() + token.size(), i64);
            if (ec == std::errc() && ptr == token.data() + token.size()) {
                return JsonValue{i64};
            }
        }
        std::string buf(token);
        char *end_ptr = nullptr;
        double d = std::strtod(buf.c_str(), &end_ptr);
        if (end_ptr == buf.c_str() + buf.size()) {
            return JsonValue{d};
        }
        return std::nullopt;
    }

    std::optional<JsonValue> parse_array(int depth) {
        ++pos_;  // skip '['
        JsonArray arr;
        skip_ws();
        if (pos_ < src_.size() && src_[pos_] == ']') {
            ++pos_;
            return JsonValue{std::move(arr)};
        }
        while (pos_ < src_.size()) {
            auto item = parse_value(depth);
            if (!item.has_value()) return std::nullopt;
            arr.push_back(std::move(*item));
            skip_ws();
            if (pos_ >= src_.size()) return std::nullopt;
            if (src_[pos_] == ']') {
                ++pos_;
                return JsonValue{std::move(arr)};
            }
            if (src_[pos_] != ',') return std::nullopt;
            ++pos_;
        }
        return std::nullopt;
    }

    std::optional<JsonValue> parse_object(int depth) {
        ++pos_;  // skip '{'
        JsonObject obj;
        skip_ws();
        if (pos_ < src_.size() && src_[pos_] == '}') {
            ++pos_;
            return JsonValue{std::move(obj)};
        }
        while (pos_ < src_.size()) {
            skip_ws();
            auto key = parse_string();
            if (!key.has_value()) return std::nullopt;
            skip_ws();
            if (pos_ >= src_.size() || src_[pos_] != ':') return std::nullopt;
            ++pos_;
            auto val = parse_value(depth);
            if (!val.has_value()) return std::nullopt;
            obj.insert_or_assign(std::move(*key), std::move(*val));
            skip_ws();
            if (pos_ >= src_.size()) return std::nullopt;
            if (src_[pos_] == '}') {
                ++pos_;
                return JsonValue{std::move(obj)};
            }
            if (src_[pos_] != ',') return std::nullopt;
            ++pos_;
        }
        return std::nullopt;
    }

    std::string_view src_;
    std::size_t pos_ = 0;
};

inline std::optional<JsonValue> parse_json(std::string_view input) {
    if (input.empty()) {
        return std::nullopt;
    }
    JsonParser parser(input);
    return parser.parse_root();
}

inline std::string serialize_json(const JsonValue &v) {
    if (v.is_null()) return "null";
    if (const auto *b = std::get_if<bool>(&v.value)) return *b ? "true" : "false";
    if (const auto *i = std::get_if<std::int64_t>(&v.value)) return std::to_string(*i);
    if (const auto *d = std::get_if<double>(&v.value)) return std::to_string(*d);
    if (const auto *s = std::get_if<std::string>(&v.value)) return json_escape(*s);
    if (const auto *arr = v.as_array()) {
        std::string out = "[";
        for (std::size_t i = 0; i < arr->size(); ++i) {
            if (i > 0) out.push_back(',');
            out += serialize_json((*arr)[i]);
        }
        out.push_back(']');
        return out;
    }
    if (const auto *obj = v.as_object()) {
        std::string out = "{";
        bool first = true;
        for (const auto &[k, val] : *obj) {
            if (!first) out.push_back(',');
            first = false;
            out += json_escape(k);
            out.push_back(':');
            out += serialize_json(val);
        }
        out.push_back('}');
        return out;
    }
    return "null";
}

inline std::string str_field(
    const JsonValue &obj,
    std::initializer_list<const char *> keys,
    std::string_view fallback = {}
) {
    for (const char *k : keys) {
        if (const auto *v = obj.get(k)) {
            if (auto s = v->as_str()) {
                if (!s->empty()) {
                    return std::string(*s);
                }
            }
        }
    }
    return std::string(fallback);
}

inline std::optional<std::string> opt_str_field(const JsonValue &obj, const char *key) {
    if (const auto *v = obj.get(key)) {
        if (auto s = v->as_str()) {
            return std::string(*s);
        }
    }
    return std::nullopt;
}

inline std::optional<std::int64_t> i64_field(const JsonValue &obj, const char *key) {
    if (const auto *v = obj.get(key)) {
        return v->as_i64();
    }
    return std::nullopt;
}

inline std::optional<double> f64_field(const JsonValue &obj, const char *key) {
    if (const auto *v = obj.get(key)) {
        return v->as_f64();
    }
    return std::nullopt;
}

inline bool bool_field(const JsonValue &obj, const char *key, bool fallback = false) {
    if (const auto *v = obj.get(key)) {
        if (auto b = v->as_bool()) {
            return *b;
        }
    }
    return fallback;
}

inline const JsonArray *extract_items_array(const JsonValue &root) noexcept {
    if (const auto *arr = root.as_array()) {
        return arr;
    }
    for (const char *k : {"items", "conversations", "projects", "workspaces", "models", "attachments"}) {
        if (const auto *v = root.get(k)) {
            if (const auto *arr = v->as_array()) {
                return arr;
            }
        }
    }
    return nullptr;
}

inline void publish_provider_event(
    EventBus *bus,
    std::string_view provider_id,
    std::string_view account_id,
    std::string event_name,
    std::string_view resource_id = {},
    std::string_view correlation_id = {},
    std::string payload_json = {}
) {
    if (bus == nullptr || bus->is_closed()) {
        return;
    }
    EventEnvelope env = bus->make_envelope(
        std::move(event_name),
        std::string(provider_id),
        std::string(account_id),
        std::string(resource_id),
        std::string(correlation_id),
        std::move(payload_json)
    );
    bus->publish(env);
}

}  // namespace detail

struct DownloadedResource {
    std::vector<std::uint8_t> bytes;
    std::string mime_type;
};

struct SseFrame {
    std::string data;
    std::string event;
    std::string id;
    bool has_id = false;
    std::int64_t retry_ms = 0;
    bool has_retry = false;
};

class CancelToken {
public:
    CancelToken() = default;
    ~CancelToken() { reset(); }

    CancelToken(const CancelToken &) = delete;
    CancelToken &operator=(const CancelToken &) = delete;

    CancelToken(CancelToken &&other) noexcept : handle_(std::exchange(other.handle_, nullptr)) {}
    CancelToken &operator=(CancelToken &&other) noexcept {
        if (this != &other) {
            reset();
            handle_ = std::exchange(other.handle_, nullptr);
        }
        return *this;
    }

    static Result<CancelToken> create(const wp_allocator_t *allocator = nullptr) {
        detail::ErrorGuard guard;
        wp_cancel_token_t *tok = nullptr;
        if (wp_cancel_token_create(allocator, &tok, guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        return CancelToken(tok);
    }

    Result<CancelToken> child(const wp_allocator_t *allocator = nullptr) const {
        detail::ErrorGuard guard;
        wp_cancel_token_t *tok = nullptr;
        if (wp_cancel_token_create_child(handle_, allocator, &tok, guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        return CancelToken(tok);
    }

    void cancel() const noexcept {
        if (handle_ != nullptr) {
            wp_cancel_token_cancel(handle_);
        }
    }

    [[nodiscard]] bool is_cancelled() const noexcept {
        return handle_ != nullptr && wp_cancel_token_is_cancelled(handle_) != 0;
    }

    [[nodiscard]] wp_cancel_token_t *raw() const noexcept { return handle_; }

    void reset() noexcept {
        if (handle_ != nullptr) {
            wp_cancel_token_destroy(handle_);
            handle_ = nullptr;
        }
    }

private:
    explicit CancelToken(wp_cancel_token_t *handle) noexcept : handle_(handle) {}
    wp_cancel_token_t *handle_ = nullptr;
};

class Runtime {
public:
    Runtime() = default;
    ~Runtime() { reset(); }

    Runtime(const Runtime &) = delete;
    Runtime &operator=(const Runtime &) = delete;

    Runtime(Runtime &&other) noexcept : handle_(std::exchange(other.handle_, nullptr)) {}
    Runtime &operator=(Runtime &&other) noexcept {
        if (this != &other) {
            reset();
            handle_ = std::exchange(other.handle_, nullptr);
        }
        return *this;
    }

    static Result<Runtime> create(std::uint32_t worker_threads = 0, const wp_allocator_t *allocator = nullptr) {
        if (!wp_abi_is_compatible(wp_abi_version())) {
            Error error;
            error.status = WP_ERR_ABI_MISMATCH;
            error.code = "abi_mismatch";
            error.message = "Incompatible WebAI Provider core ABI";
            return error;
        }
        wp_runtime_options_t opts{};
        wp_runtime_options_init(&opts);
        opts.worker_threads = worker_threads;
        opts.allocator = allocator;
        detail::ErrorGuard guard;
        wp_runtime_t *rt = nullptr;
        if (wp_runtime_create(&opts, &rt, guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        return Runtime(rt);
    }

    [[nodiscard]] wp_runtime_t *raw() const noexcept { return handle_; }

    void reset() noexcept {
        if (handle_ != nullptr) {
            wp_runtime_destroy(handle_);
            handle_ = nullptr;
        }
    }

private:
    explicit Runtime(wp_runtime_t *handle) noexcept : handle_(handle) {}
    wp_runtime_t *handle_ = nullptr;
};

class Account {
public:
    Account() = default;
    ~Account() { reset(); }

    Account(const Account &) = delete;
    Account &operator=(const Account &) = delete;

    Account(Account &&other) noexcept : handle_(std::exchange(other.handle_, nullptr)) {}
    Account &operator=(Account &&other) noexcept {
        if (this != &other) {
            reset();
            handle_ = std::exchange(other.handle_, nullptr);
        }
        return *this;
    }

    static Result<Account> from_cookies(
        const Runtime &runtime,
        wp_provider_type_t provider,
        const std::vector<std::pair<std::string_view, std::string_view>> &cookies,
        std::string_view id = {},
        std::string_view name = {}
    ) {
        std::vector<wp_kv_t> kv;
        kv.reserve(cookies.size());
        for (const auto &entry : cookies) {
            kv.push_back(wp_kv_t{detail::to_view(entry.first), detail::to_view(entry.second)});
        }
        wp_account_options_t opts{};
        wp_account_options_init(&opts);
        opts.provider = provider;
        opts.id = detail::to_view(id);
        opts.name = detail::to_view(name);
        opts.cookies = wp_kv_list_t{kv.empty() ? nullptr : kv.data(), kv.size()};
        opts.is_active = 1;

        detail::ErrorGuard guard;
        wp_account_t *acc = nullptr;
        if (wp_account_create(runtime.raw(), &opts, &acc, guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        return Account(acc);
    }

    [[nodiscard]] wp_provider_type_t provider() const noexcept {
        return handle_ != nullptr ? wp_account_provider(handle_) : WP_PROVIDER_UNKNOWN;
    }

    [[nodiscard]] std::string_view id() const noexcept {
        if (handle_ == nullptr) return {};
        wp_str_view_t v = wp_account_id(handle_);
        return v.data ? std::string_view(v.data, v.len) : std::string_view{};
    }

    [[nodiscard]] std::string_view name() const noexcept {
        if (handle_ == nullptr) return {};
        wp_str_view_t v = wp_account_name(handle_);
        return v.data ? std::string_view(v.data, v.len) : std::string_view{};
    }

    Result<std::string> session_fingerprint() const {
        wp_owned_str_t out{};
        detail::ErrorGuard guard;
        if (wp_account_session_fingerprint(handle_, &out, guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        return detail::take_owned_str(out);
    }

    [[nodiscard]] wp_account_t *raw() const noexcept { return handle_; }

    void reset() noexcept {
        if (handle_ != nullptr) {
            wp_account_destroy(handle_);
            handle_ = nullptr;
        }
    }

private:
    explicit Account(wp_account_t *handle) noexcept : handle_(handle) {}
    wp_account_t *handle_ = nullptr;
};

/* --- Typed Static & Dynamic Model Primitives --- */

enum class ModelsPolicy {
    Auto = 0,
    Low = 1,
    Medium = 2,
    High = 3,
};

struct EffortOption {
    std::string id;
    std::string title;
};

struct EffortRef {
    wp_provider_type_t provider = WP_PROVIDER_UNKNOWN;
    std::string_view model_id{};
    std::string_view id{};
    std::string_view name{};
    int rank = 0;

    explicit constexpr EffortRef() = default;
    constexpr EffortRef(
        wp_provider_type_t prov,
        std::string_view mid,
        std::string_view eid,
        std::string_view ename = {},
        int r = 0
    ) noexcept
        : provider(prov), model_id(mid), id(eid), name(ename), rank(r) {}
};

struct StaticModelInfo {
    wp_provider_type_t provider = WP_PROVIDER_UNKNOWN;
    std::string_view id{};
    std::string_view name{};
    std::string_view default_effort_id{};
    std::span<const EffortRef> efforts{};
};

template <typename EffortSetT = void>
struct ModelRef {
    using effort_set_type = EffortSetT;

    wp_provider_type_t provider = WP_PROVIDER_UNKNOWN;
    std::string_view id{};
    std::string_view name{};
    std::string_view default_effort_id{};
    std::span<const EffortRef> efforts{};

    [[nodiscard]] constexpr StaticModelInfo erase() const noexcept {
        return StaticModelInfo{provider, id, name, default_effort_id, efforts};
    }

    [[nodiscard]] constexpr operator StaticModelInfo() const noexcept { return erase(); }
};

namespace detail {

inline bool static_model_matches(
    const StaticModelInfo &m,
    std::string_view needle_low,
    wp_match_mode_t mode
) {
    return match_text_ci(m.id, needle_low, mode) || match_text_ci(m.name, needle_low, mode);
}

inline Result<std::optional<StaticModelInfo>> static_models_find(
    std::span<const StaticModelInfo> models,
    std::string_view query,
    wp_match_mode_t mode = WP_MATCH_CONTAINS,
    bool require_single = false
) {
    std::string needle_low = to_lower_ascii(query);
    std::optional<StaticModelInfo> first;
    std::size_t hits = 0;
    for (const auto &m : models) {
        if (static_model_matches(m, needle_low, mode)) {
            if (!first.has_value()) {
                first = m;
            }
            ++hits;
            if (!require_single) {
                return first;
            }
            if (hits > 1) {
                return Error::make(WP_ERR_AMBIGUOUS_MATCH, "Multiple static models match query");
            }
        }
    }
    return first;
}

inline std::vector<StaticModelInfo> static_models_search(
    std::span<const StaticModelInfo> models,
    std::string_view query,
    wp_match_mode_t mode = WP_MATCH_CONTAINS,
    std::size_t limit = 0
) {
    std::string needle_low = to_lower_ascii(query);
    std::vector<StaticModelInfo> out;
    for (const auto &m : models) {
        if (static_model_matches(m, needle_low, mode)) {
            out.push_back(m);
            if (limit > 0 && out.size() >= limit) {
                break;
            }
        }
    }
    return out;
}

}  // namespace detail

struct ModelSelection {
    std::string model_id;
    std::string model_title;
    std::string effort_id;
    std::string effort_title;
    bool from_catalog = false;

    template <typename EffortSetT>
    static ModelSelection from_model(const ModelRef<EffortSetT> &model) {
        ModelSelection sel;
        sel.model_id.assign(model.id);
        sel.model_title.assign(model.name.empty() ? model.id : model.name);
        if (!model.default_effort_id.empty()) {
            sel.effort_id.assign(model.default_effort_id);
            for (const auto &ef : model.efforts) {
                if (ef.id == model.default_effort_id) {
                    sel.effort_title.assign(ef.name.empty() ? ef.id : ef.name);
                    break;
                }
            }
        }
        return sel;
    }

    static ModelSelection from_effort(const EffortRef &effort) {
        ModelSelection sel;
        sel.model_id.assign(effort.model_id);
        sel.model_title.assign(effort.model_id);
        sel.effort_id.assign(effort.id);
        sel.effort_title.assign(effort.name.empty() ? effort.id : effort.name);
        return sel;
    }

    static ModelSelection from_ids(std::string_view model_id, std::string_view effort_id = {}) {
        ModelSelection sel;
        sel.model_id.assign(model_id);
        sel.model_title.assign(model_id);
        sel.effort_id.assign(effort_id);
        sel.effort_title.assign(effort_id);
        return sel;
    }
};

struct ModelInfo {
    std::string id;
    std::string title;
    std::string default_effort;
    std::vector<EffortOption> efforts;
    bool is_default = false;
    std::string raw_json;
};

/* --- Typed Tools, Attachments & SendOptions --- */

struct WebSearchTool {
    std::uint32_t timeout_ms = 0;
};

struct ImageGenerationTool {
    std::uint32_t timeout_ms = 0;
};

struct DeepResearchTool {
    std::uint32_t timeout_ms = 0;
};

enum class DeepResearchSources {
    Web = 0,
    Chat = 1,
    WebAndChat = 2,
};

struct GeminiDeepResearchTool {
    DeepResearchSources sources = DeepResearchSources::Web;
    std::uint32_t timeout_ms = 0;
};

struct AttachmentInput {
    std::string path;
    std::string name;
    std::string mime_type;
    std::vector<std::uint8_t> data;
};

struct SendOptions {
    std::string chat_id;
    std::string prompt;
    std::string model;
    std::string effort;
    wp_tool_kind_t tool = WP_TOOL_NONE;
    std::uint32_t tool_timeout_ms = 0;
    DeepResearchSources deep_research_sources = DeepResearchSources::Web;
    bool temporary = false;
    const CancelToken *cancel_token = nullptr;
    wp_message_action_t action = WP_ACTION_SEND;
    std::string target_message_id;
    std::vector<AttachmentInput> attachments;
    std::string project_id;

    SendOptions &with_prompt(std::string_view text) {
        prompt.assign(text);
        return *this;
    }

    SendOptions &with_chat_id(std::string_view id) {
        chat_id.assign(id);
        return *this;
    }

    SendOptions &with_project_id(std::string_view id) {
        project_id.assign(id);
        return *this;
    }

    SendOptions &with_model(std::string_view model_id, std::string_view effort_id = {}) {
        model.assign(model_id);
        effort.assign(effort_id);
        return *this;
    }

    template <typename EffortSetT>
    SendOptions &with_model(const ModelRef<EffortSetT> &ref) {
        model.assign(ref.id);
        if (!ref.default_effort_id.empty()) {
            effort.assign(ref.default_effort_id);
        }
        return *this;
    }

    SendOptions &with_effort(const EffortRef &ref) {
        if (!ref.model_id.empty()) {
            model.assign(ref.model_id);
        }
        effort.assign(ref.id);
        return *this;
    }

    SendOptions &with_selection(const ModelSelection &sel) {
        model = sel.model_id;
        effort = sel.effort_id;
        return *this;
    }

    SendOptions &with_tool(const WebSearchTool &t) {
        tool = WP_TOOL_WEB_SEARCH;
        tool_timeout_ms = t.timeout_ms;
        return *this;
    }

    SendOptions &with_tool(const ImageGenerationTool &t) {
        tool = WP_TOOL_IMAGE_GENERATION;
        tool_timeout_ms = t.timeout_ms;
        return *this;
    }

    SendOptions &with_tool(const DeepResearchTool &t) {
        tool = WP_TOOL_DEEP_RESEARCH;
        tool_timeout_ms = t.timeout_ms;
        return *this;
    }

    SendOptions &with_tool(const GeminiDeepResearchTool &t) {
        tool = WP_TOOL_DEEP_RESEARCH;
        tool_timeout_ms = t.timeout_ms;
        deep_research_sources = t.sources;
        return *this;
    }

    SendOptions &with_temporary(bool temp) {
        temporary = temp;
        return *this;
    }

    SendOptions &with_cancel(const CancelToken *token) {
        cancel_token = token;
        return *this;
    }
};

/* --- Stream Events, Details, Artifacts & Response --- */

struct StreamEvent {
    std::uint64_t seq = 0;
    wp_stream_event_kind_t kind = WP_EVENT_OUTPUT_DELTA;
    wp_operation_state_t operation_state = WP_OP_STREAMING;
    std::string part_id;
    std::string text;
    std::string metadata_json;
    wp_research_status_t research_status = WP_RESEARCH_PLANNING;
};

struct Source {
    std::string url;
    std::optional<std::string> file_id;
    std::string title;
    std::string snippet;
    std::optional<bool> cited;
};

struct Artifact {
    std::string id;
    std::string name;
    std::string kind;
    std::string mime_type;
    std::string title;
    std::optional<std::int64_t> width;
    std::optional<std::int64_t> height;
    std::optional<std::string> download_url;
    std::optional<std::string> content;
};

struct FileReference {
    std::string url;
    std::string name;
    std::optional<std::string> message_id;
    std::optional<std::string> media_type;
    std::optional<std::int64_t> size_bytes;
};

struct MarkdownLink {
    std::string label;
    std::string url;
    bool is_image = false;
};

struct ResponsePart {
    std::string id;
    std::string channel;
    std::string text;
    bool finalized = false;
};

struct Response {
    wp_operation_state_t state = WP_OP_PENDING;
    bool done = false;
    std::string text;
    std::string thinking;
    std::string conversation_id;
    std::string message_id;
    wp_research_status_t research_status = WP_RESEARCH_PLANNING;
    std::string research_plan_id;
    std::vector<ResponsePart> parts;
    std::vector<Source> sources;
    std::vector<Artifact> artifacts;
    std::vector<FileReference> file_references;
    wp_timing_snapshot_t timing{};
    std::string raw_json;
};

namespace detail {

inline Source parse_source_obj(const JsonValue &item) {
    Source s;
    s.url = str_field(item, {"url"});
    s.file_id = opt_str_field(item, "file_id");
    s.title = str_field(item, {"title"});
    s.snippet = str_field(item, {"snippet"});
    if (const auto *v = item.get("cited")) {
        if (auto b = v->as_bool()) s.cited = *b;
    }
    return s;
}

inline Artifact parse_artifact_obj(const JsonValue &item) {
    Artifact a;
    a.id = str_field(item, {"id"});
    a.name = str_field(item, {"name"});
    a.kind = str_field(item, {"kind"});
    a.mime_type = str_field(item, {"mime_type"});
    a.title = str_field(item, {"title"});
    a.width = i64_field(item, "width");
    a.height = i64_field(item, "height");
    a.download_url = opt_str_field(item, "download_url");
    a.content = opt_str_field(item, "content");
    return a;
}

inline FileReference parse_file_ref_obj(const JsonValue &item) {
    FileReference f;
    f.url = str_field(item, {"url"});
    f.name = str_field(item, {"name"});
    f.message_id = opt_str_field(item, "message_id");
    f.media_type = opt_str_field(item, "media_type");
    f.size_bytes = i64_field(item, "size_bytes");
    return f;
}

inline wp_timing_snapshot_t parse_timing_obj(const JsonValue &t) {
    wp_timing_snapshot_t out{};
    out.dns_ms = f64_field(t, "dns_ms").value_or(0.0);
    out.tcp_connect_ms = f64_field(t, "tcp_connect_ms").value_or(0.0);
    out.tls_connect_ms = f64_field(t, "tls_connect_ms").value_or(0.0);
    out.ready_ms = f64_field(t, "ready_ms").value_or(0.0);
    out.first_byte_ms = f64_field(t, "first_byte_ms").value_or(0.0);
    out.response_wait_ms = f64_field(t, "response_wait_ms").value_or(0.0);
    out.total_ms = f64_field(t, "total_ms").value_or(0.0);
    out.connections_reused = static_cast<std::uint32_t>(i64_field(t, "connections_reused").value_or(0));
    out.connections_opened = static_cast<std::uint32_t>(i64_field(t, "connections_opened").value_or(0));
    return out;
}

inline Response parse_response_snapshot(std::string raw_json) {
    Response r;
    r.raw_json = std::move(raw_json);
    auto doc = parse_json(r.raw_json);
    if (!doc.has_value() || !doc->is_object()) {
        return r;
    }
    const auto &root = *doc;
    r.state = static_cast<wp_operation_state_t>(i64_field(root, "state").value_or(WP_OP_PENDING));
    r.done = bool_field(root, "done", false);
    r.text = str_field(root, {"text"});
    r.thinking = str_field(root, {"thinking"});
    r.conversation_id = str_field(root, {"conversation_id"});
    r.message_id = str_field(root, {"message_id"});
    r.research_status = static_cast<wp_research_status_t>(
        i64_field(root, "research_status").value_or(WP_RESEARCH_PLANNING)
    );
    r.research_plan_id = str_field(root, {"research_plan_id"});

    if (const auto *parts_v = root.get("parts")) {
        if (const auto *arr = parts_v->as_array()) {
            for (const auto &p : *arr) {
                if (!p.is_object()) continue;
                ResponsePart rp;
                rp.id = str_field(p, {"id"});
                rp.channel = str_field(p, {"channel"});
                rp.text = str_field(p, {"text"});
                rp.finalized = bool_field(p, "finalized", false);
                r.parts.push_back(std::move(rp));
            }
        }
    }
    if (const auto *src_v = root.get("sources")) {
        if (const auto *arr = src_v->as_array()) {
            for (const auto &item : *arr) {
                if (item.is_object()) r.sources.push_back(parse_source_obj(item));
            }
        }
    }
    if (const auto *art_v = root.get("artifacts")) {
        if (const auto *arr = art_v->as_array()) {
            for (const auto &item : *arr) {
                if (item.is_object()) r.artifacts.push_back(parse_artifact_obj(item));
            }
        }
    }
    if (const auto *file_v = root.get("file_references")) {
        if (const auto *arr = file_v->as_array()) {
            for (const auto &item : *arr) {
                if (item.is_object()) r.file_references.push_back(parse_file_ref_obj(item));
            }
        }
    }
    if (const auto *t_v = root.get("timing"); t_v != nullptr && t_v->is_object()) {
        r.timing = parse_timing_obj(*t_v);
    }
    return r;
}

inline ModelInfo parse_model_info(const JsonValue &item, std::string_view default_model_id) {
    ModelInfo mi;
    mi.id = str_field(item, {"id", "slug", "model", "name"});
    mi.title = str_field(item, {"title", "name"}, mi.id);
    mi.default_effort = str_field(item, {"default_effort"});
    mi.raw_json = serialize_json(item);
    mi.is_default = bool_field(item, "is_default", false) ||
                    bool_field(item, "default", false) ||
                    (!default_model_id.empty() && mi.id == default_model_id);
    if (const auto *effs_v = item.get("efforts")) {
        if (const auto *arr = effs_v->as_array()) {
            for (const auto &e : *arr) {
                if (e.is_object()) {
                    EffortOption opt;
                    opt.id = str_field(e, {"id", "slug", "name"});
                    opt.title = str_field(e, {"title", "name"}, opt.id);
                    if (!opt.id.empty()) {
                        mi.efforts.push_back(std::move(opt));
                    }
                } else if (auto s = e.as_str(); s.has_value() && !s->empty()) {
                    EffortOption opt{std::string(*s), std::string(*s)};
                    mi.efforts.push_back(std::move(opt));
                }
            }
        }
    }
    return mi;
}

struct SendOptionsMarshaller {
    std::vector<wp_attachment_input_t> c_attachments;
    wp_chat_send_options_t c_opts{};

    explicit SendOptionsMarshaller(const SendOptions &opts) {
        wp_chat_send_options_init(&c_opts);
        c_opts.chat_id = to_view(opts.chat_id);
        c_opts.prompt = to_view(opts.prompt);
        c_opts.model = to_view(opts.model);
        c_opts.effort = to_view(opts.effort);
        c_opts.tool = opts.tool;
        c_opts.tool_timeout_ms = opts.tool_timeout_ms;
        c_opts.temporary = opts.temporary ? 1 : 0;
        c_opts.cancel_token = opts.cancel_token ? opts.cancel_token->raw() : nullptr;
        c_opts.action = opts.action;
        c_opts.target_message_id = to_view(opts.target_message_id);
        c_opts.project_id = to_view(opts.project_id);

        if (!opts.attachments.empty()) {
            c_attachments.reserve(opts.attachments.size());
            for (const auto &a : opts.attachments) {
                wp_attachment_input_t item{};
                item.path = to_view(a.path);
                item.name = to_view(a.name);
                item.mime_type = to_view(a.mime_type);
                item.data = a.data.empty() ? nullptr : a.data.data();
                item.data_len = a.data.size();
                c_attachments.push_back(item);
            }
            c_opts.attachments = c_attachments.data();
            c_opts.attachment_count = c_attachments.size();
        }
    }
};

}  // namespace detail

struct Details {
    static Result<std::vector<MarkdownLink>> scan_markdown_links(
        std::string_view markdown,
        std::uint32_t max_links = 128,
        std::uint32_t max_label_chars = 200
    ) {
        wp_owned_str_t out{};
        detail::ErrorGuard guard;
        if (wp_markdown_scan_links(
                detail::to_view(markdown), max_links, max_label_chars, &out, guard.ptr()
            ) != WP_OK) {
            return guard.to_error();
        }
        std::string json = detail::take_owned_str(out);
        auto doc = detail::parse_json(json);
        std::vector<MarkdownLink> links;
        if (doc.has_value()) {
            if (const auto *arr = doc->as_array()) {
                for (const auto &item : *arr) {
                    if (!item.is_object()) continue;
                    MarkdownLink ml;
                    ml.label = detail::str_field(item, {"label"});
                    ml.url = detail::str_field(item, {"url"});
                    ml.is_image = detail::bool_field(item, "is_image", false);
                    links.push_back(std::move(ml));
                }
            }
        }
        return links;
    }

    static Result<std::vector<Source>> extract_sources(
        std::string_view events_json,
        std::string_view final_text,
        bool include_markdown_links = true
    ) {
        wp_owned_str_t out{};
        detail::ErrorGuard guard;
        if (wp_details_extract_sources(
                detail::to_view(events_json),
                detail::to_view(final_text),
                include_markdown_links ? 1 : 0,
                &out,
                guard.ptr()
            ) != WP_OK) {
            return guard.to_error();
        }
        std::string json = detail::take_owned_str(out);
        auto doc = detail::parse_json(json);
        std::vector<Source> sources;
        if (doc.has_value()) {
            if (const auto *arr = doc->as_array()) {
                for (const auto &item : *arr) {
                    if (item.is_object()) sources.push_back(detail::parse_source_obj(item));
                }
            }
        }
        return sources;
    }

    static Result<std::vector<Artifact>> extract_artifacts(
        std::string_view events_json,
        std::string_view final_text,
        bool include_markdown_sandbox_links = true
    ) {
        wp_owned_str_t out{};
        detail::ErrorGuard guard;
        if (wp_details_extract_artifacts(
                detail::to_view(events_json),
                detail::to_view(final_text),
                include_markdown_sandbox_links ? 1 : 0,
                &out,
                guard.ptr()
            ) != WP_OK) {
            return guard.to_error();
        }
        std::string json = detail::take_owned_str(out);
        auto doc = detail::parse_json(json);
        std::vector<Artifact> artifacts;
        if (doc.has_value()) {
            if (const auto *arr = doc->as_array()) {
                for (const auto &item : *arr) {
                    if (item.is_object()) artifacts.push_back(detail::parse_artifact_obj(item));
                }
            }
        }
        return artifacts;
    }

    static Result<std::vector<FileReference>> extract_file_references(std::string_view events_json) {
        wp_owned_str_t out{};
        detail::ErrorGuard guard;
        if (wp_details_extract_file_references(detail::to_view(events_json), &out, guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        std::string json = detail::take_owned_str(out);
        auto doc = detail::parse_json(json);
        std::vector<FileReference> files;
        if (doc.has_value()) {
            if (const auto *arr = doc->as_array()) {
                for (const auto &item : *arr) {
                    if (item.is_object()) files.push_back(detail::parse_file_ref_obj(item));
                }
            }
        }
        return files;
    }
};

/* --- Credential Store --- */

class CredentialStore {
public:
    CredentialStore() = default;
    ~CredentialStore() { reset(); }

    CredentialStore(const CredentialStore &) = delete;
    CredentialStore &operator=(const CredentialStore &) = delete;

    CredentialStore(CredentialStore &&other) noexcept
        : handle_(std::exchange(other.handle_, nullptr)) {}
    CredentialStore &operator=(CredentialStore &&other) noexcept {
        if (this != &other) {
            reset();
            handle_ = std::exchange(other.handle_, nullptr);
        }
        return *this;
    }

    static Result<CredentialStore> memory(const Runtime &runtime) {
        detail::ErrorGuard guard;
        wp_store_t *st = nullptr;
        if (wp_store_create_memory(runtime.raw(), &st, guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        return CredentialStore(st);
    }

    static Result<CredentialStore> file(const Runtime &runtime, std::string_view path) {
        detail::ErrorGuard guard;
        wp_store_t *st = nullptr;
        if (wp_store_create_file(runtime.raw(), detail::to_view(path), &st, guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        return CredentialStore(st);
    }

    Result<void> save(std::string_view key, std::string_view payload_json) {
        detail::ErrorGuard guard;
        if (wp_store_save(handle_, detail::to_view(key), detail::to_view(payload_json), guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        return Result<void>::ok();
    }

    Result<std::string> load(std::string_view key) const {
        wp_owned_str_t out{};
        detail::ErrorGuard guard;
        if (wp_store_load(handle_, detail::to_view(key), &out, guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        return detail::take_owned_str(out);
    }

    Result<void> remove(std::string_view key) {
        detail::ErrorGuard guard;
        if (wp_store_delete(handle_, detail::to_view(key), guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        return Result<void>::ok();
    }

    Result<std::vector<std::string>> list_keys() const {
        wp_owned_str_t out{};
        detail::ErrorGuard guard;
        if (wp_store_list_keys(handle_, &out, guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        std::string json = detail::take_owned_str(out);
        std::vector<std::string> keys;
        if (auto doc = detail::parse_json(json); doc.has_value()) {
            if (const auto *arr = doc->as_array()) {
                for (const auto &el : *arr) {
                    if (auto s = el.as_str()) {
                        keys.emplace_back(*s);
                    }
                }
            }
        }
        return keys;
    }

    [[nodiscard]] wp_store_t *raw() const noexcept { return handle_; }

    void reset() noexcept {
        if (handle_ != nullptr) {
            wp_store_destroy(handle_);
            handle_ = nullptr;
        }
    }

private:
    explicit CredentialStore(wp_store_t *handle) noexcept : handle_(handle) {}
    wp_store_t *handle_ = nullptr;
};

/* --- RAII Operation Engine Handle --- */

class MessageOperation {
public:
    MessageOperation() = default;
    ~MessageOperation() { reset(); }

    MessageOperation(const MessageOperation &) = delete;
    MessageOperation &operator=(const MessageOperation &) = delete;

    MessageOperation(MessageOperation &&other) noexcept
        : handle_(std::exchange(other.handle_, nullptr)),
          client_(std::exchange(other.client_, nullptr)) {}

    MessageOperation &operator=(MessageOperation &&other) noexcept {
        if (this != &other) {
            reset();
            handle_ = std::exchange(other.handle_, nullptr);
            client_ = std::exchange(other.client_, nullptr);
        }
        return *this;
    }

    static Result<MessageOperation> create(
        wp_client_t *client,
        const SendOptions &send_opts,
        const wp_operation_options_t *op_opts = nullptr
    ) {
        detail::SendOptionsMarshaller m(send_opts);
        detail::ErrorGuard guard;
        wp_operation_t *op = nullptr;
        if (wp_operation_create(client, &m.c_opts, op_opts, &op, guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        return MessageOperation(op, client);
    }

    Result<void> start(wp_reactor_t *reactor = nullptr) {
        detail::ErrorGuard guard;
        if (wp_operation_start(handle_, reactor, guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        return Result<void>::ok();
    }

    Result<void> run_blocking() {
        detail::ErrorGuard guard;
        if (wp_operation_run_blocking(handle_, guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        return Result<void>::ok();
    }

    Result<wp_operation_state_t> wait_stage(
        wp_operation_state_t target,
        std::int64_t timeout_ms = -1,
        const CancelToken *waiter_cancel = nullptr
    ) const {
        detail::ErrorGuard guard;
        wp_operation_state_t out_state = WP_OP_PENDING;
        if (wp_operation_wait_stage(
                handle_, target, timeout_ms, waiter_cancel ? waiter_cancel->raw() : nullptr,
                &out_state, guard.ptr()
            ) != WP_OK) {
            return guard.to_error();
        }
        return out_state;
    }

    Result<Response> wait(
        std::int64_t timeout_ms = -1,
        const CancelToken *waiter_cancel = nullptr
    ) {
        if (handle_ == nullptr) {
            return Error::make(WP_ERR_INVALID_ARG, "Operation is empty");
        }
        if (state() == WP_OP_PENDING &&
            (client_ == nullptr || wp_client_reactor(client_) == nullptr)) {
            auto rc = run_blocking();
            if (!rc.has_value()) {
                return rc.error();
            }
        } else {
            auto st = wait_stage(WP_OP_COMPLETED, timeout_ms, waiter_cancel);
            if (!st.has_value()) {
                return st.error();
            }
        }
        auto op_err = error();
        if (!op_err.has_value()) {
            return op_err.error();
        }
        return snapshot_response();
    }

    Result<std::vector<StreamEvent>> poll_events(
        std::uint64_t from_seq,
        std::uint32_t max_events,
        std::uint64_t *out_next_seq = nullptr,
        bool *out_eof = nullptr
    ) const {
        wp_owned_str_t out{};
        detail::ErrorGuard guard;
        std::uint64_t next_seq = from_seq;
        std::uint8_t eof = 0;
        if (wp_operation_poll_events(
                handle_, from_seq, max_events, &out, &next_seq, &eof, guard.ptr()
            ) != WP_OK) {
            return guard.to_error();
        }
        if (out_next_seq != nullptr) *out_next_seq = next_seq;
        if (out_eof != nullptr) *out_eof = (eof != 0);

        std::string json = detail::take_owned_str(out);
        std::vector<StreamEvent> events;
        if (auto doc = detail::parse_json(json); doc.has_value()) {
            if (const auto *arr = doc->as_array()) {
                for (const auto &item : *arr) {
                    if (!item.is_object()) continue;
                    StreamEvent ev;
                    ev.seq = static_cast<std::uint64_t>(detail::i64_field(item, "seq").value_or(0));
                    ev.kind = static_cast<wp_stream_event_kind_t>(
                        detail::i64_field(item, "kind").value_or(WP_EVENT_OUTPUT_DELTA)
                    );
                    ev.operation_state = static_cast<wp_operation_state_t>(
                        detail::i64_field(item, "operation_state").value_or(WP_OP_STREAMING)
                    );
                    ev.part_id = detail::str_field(item, {"part_id"});
                    ev.text = detail::str_field(item, {"text"});
                    ev.metadata_json = detail::str_field(item, {"metadata_json"});
                    ev.research_status = static_cast<wp_research_status_t>(
                        detail::i64_field(item, "research_status").value_or(WP_RESEARCH_PLANNING)
                    );
                    events.push_back(std::move(ev));
                }
            }
        }
        return events;
    }

    Result<void> ack_events(std::uint64_t observer_id, std::uint64_t acked_seq) {
        if (wp_operation_ack_events(handle_, observer_id, acked_seq) != WP_OK) {
            return Error::make(WP_ERR_INVALID_ARG, "Failed to acknowledge operation events");
        }
        return Result<void>::ok();
    }

    void cancel() const noexcept {
        if (handle_ != nullptr) {
            wp_operation_cancel(handle_);
        }
    }

    [[nodiscard]] wp_operation_state_t state() const noexcept {
        return handle_ != nullptr ? wp_operation_state(handle_) : WP_OP_PENDING;
    }

    [[nodiscard]] bool is_done() const noexcept {
        return handle_ != nullptr && wp_operation_is_done(handle_) != 0;
    }

    Result<void> error() const {
        detail::ErrorGuard guard;
        if (wp_operation_error(handle_, guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        return Result<void>::ok();
    }

    Result<wp_timing_snapshot_t> timing() const {
        wp_timing_snapshot_t snap{};
        if (wp_operation_timing(handle_, &snap) != WP_OK) {
            return Error::make(WP_ERR_INVALID_ARG, "Failed to read operation timing");
        }
        return snap;
    }

    Result<Response> snapshot_response() const {
        wp_owned_str_t out{};
        detail::ErrorGuard guard;
        if (wp_operation_snapshot_response(handle_, &out, guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        return detail::parse_response_snapshot(detail::take_owned_str(out));
    }

    [[nodiscard]] wp_operation_t *raw() const noexcept { return handle_; }

    void reset() noexcept {
        if (handle_ != nullptr) {
            wp_operation_destroy(handle_);
            handle_ = nullptr;
            client_ = nullptr;
        }
    }

private:
    explicit MessageOperation(wp_operation_t *handle, wp_client_t *client) noexcept
        : handle_(handle), client_(client) {}
    wp_operation_t *handle_ = nullptr;
    wp_client_t *client_ = nullptr;
};

/* --- Provider Spec Marker & Narrowed Resources --- */

struct GenericProvider {
    static constexpr wp_provider_type_t type = WP_PROVIDER_UNKNOWN;
    static constexpr std::string_view name = "generic";
    static constexpr bool supports_branch = true;
    static constexpr bool supports_move_to = true;
    static constexpr bool supports_memory_share = true;
    static constexpr bool supports_deep_research = true;
    static constexpr bool supports_image_generation = true;
    static constexpr bool supports_web_search = true;
    static constexpr bool supports_notebooks = false;
};

namespace detail {

template <typename Callback>
Result<void> send_stream_impl(
    wp_client_t *handle,
    const SendOptions &opts,
    Callback &&cb,
    wp_timing_snapshot_t *out_timing = nullptr
) {
    struct Trampoline {
        Callback &fn;
        static int call(const wp_stream_event_t *ev, void *userdata) {
            auto *self = static_cast<Trampoline *>(userdata);
            StreamEvent out;
            out.kind = ev->kind;
            out.operation_state = ev->operation_state;
            if (ev->part_id.data && ev->part_id.len) {
                out.part_id.assign(ev->part_id.data, ev->part_id.len);
            }
            if (ev->text.data && ev->text.len) {
                out.text.assign(ev->text.data, ev->text.len);
            }
            if (ev->metadata_json.data && ev->metadata_json.len) {
                out.metadata_json.assign(ev->metadata_json.data, ev->metadata_json.len);
            }
            out.research_status = ev->research_status;
            return self->fn(out) ? 0 : 1;
        }
    } tramp{cb};

    SendOptionsMarshaller m(opts);
    ErrorGuard guard;
    if (wp_chats_send_stream(handle, &m.c_opts, &Trampoline::call, &tramp, out_timing, guard.ptr()) != WP_OK) {
        return guard.to_error();
    }
    return Result<void>::ok();
}

}  // namespace detail

template <typename P>
class Chat {
public:
    Chat() = default;
    Chat(
        wp_client_t *handle,
        EventBus *events,
        std::string provider_name,
        std::string account_id,
        std::string id,
        std::string title = {},
        std::string project_id = {},
        std::string raw_json = {}
    )
        : handle_(handle),
          events_(events),
          provider_name_(std::move(provider_name)),
          account_id_(std::move(account_id)),
          id_(std::move(id)),
          title_(std::move(title)),
          project_id_(std::move(project_id)),
          raw_json_(std::move(raw_json)) {}

    [[nodiscard]] const std::string &id() const noexcept { return id_; }
    [[nodiscard]] const std::string &title() const noexcept { return title_; }
    [[nodiscard]] const std::string &project_id() const noexcept { return project_id_; }
    [[nodiscard]] const std::string &raw_json() const noexcept { return raw_json_; }
    [[nodiscard]] wp_client_t *client_handle() const noexcept { return handle_; }

    static Chat<P> from_json(
        wp_client_t *handle,
        EventBus *events,
        std::string_view provider_name,
        std::string_view account_id,
        const detail::JsonValue &obj,
        std::string raw_json = {}
    ) {
        if (raw_json.empty()) {
            raw_json = detail::serialize_json(obj);
        }
        std::string cid = detail::str_field(obj, {"id", "conversation_id", "conversationId", "uuid"});
        std::string title = detail::str_field(obj, {"title", "name"});
        std::string pid = detail::str_field(obj, {"project_id", "projectId", "workspaceId"});
        return Chat<P>(
            handle, events, std::string(provider_name), std::string(account_id),
            std::move(cid), std::move(title), std::move(pid), std::move(raw_json)
        );
    }

    Result<Chat<P>> refresh() {
        wp_owned_str_t out{};
        detail::ErrorGuard guard;
        if (wp_chats_get(handle_, detail::to_view(id_), &out, guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        std::string json = detail::take_owned_str(out);
        auto doc = detail::parse_json(json);
        if (doc.has_value() && doc->is_object()) {
            auto updated = from_json(handle_, events_, provider_name_, account_id_, *doc, std::move(json));
            if (updated.id_.empty()) updated.id_ = id_;
            if (updated.project_id_.empty()) updated.project_id_ = project_id_;
            *this = updated;
            return updated;
        }
        raw_json_ = std::move(json);
        return *this;
    }

    Result<std::string> prepare() const {
        wp_owned_str_t out{};
        detail::ErrorGuard guard;
        if (wp_chats_prepare(handle_, detail::to_view(id_), &out, guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        return detail::take_owned_str(out);
    }

    Result<void> rename(std::string_view new_title) {
        detail::ErrorGuard guard;
        if (wp_chats_rename(handle_, detail::to_view(id_), detail::to_view(new_title), guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        title_.assign(new_title);
        detail::publish_provider_event(
            events_, provider_name_, account_id_, "chat.renamed", id_, {},
            std::string("{\"title\":") + detail::json_escape(title_) + "}"
        );
        return Result<void>::ok();
    }

    Result<void> remove() const {
        detail::ErrorGuard guard;
        if (wp_chats_delete(handle_, detail::to_view(id_), guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        detail::publish_provider_event(events_, provider_name_, account_id_, "chat.deleted", id_);
        return Result<void>::ok();
    }

    Result<Chat<P>> branch(std::string_view message_id) const
        requires (P::supports_branch)
    {
        wp_owned_str_t out{};
        detail::ErrorGuard guard;
        if (wp_chats_branch(
                handle_, detail::to_view(id_), detail::to_view(message_id), &out, guard.ptr()
            ) != WP_OK) {
            return guard.to_error();
        }
        std::string json = detail::take_owned_str(out);
        if (auto doc = detail::parse_json(json); doc.has_value() && doc->is_object()) {
            return from_json(handle_, events_, provider_name_, account_id_, *doc, std::move(json));
        }
        return Chat<P>(handle_, events_, provider_name_, account_id_, id_, title_, project_id_, std::move(json));
    }

    Result<void> move_to(std::string_view project_id)
        requires (P::supports_move_to)
    {
        detail::ErrorGuard guard;
        if (wp_chats_move_to_project(
                handle_, detail::to_view(id_), detail::to_view(project_id), guard.ptr()
            ) != WP_OK) {
            return guard.to_error();
        }
        project_id_.assign(project_id);
        detail::publish_provider_event(
            events_, provider_name_, account_id_, "chat.moved", id_, {},
            std::string("{\"project_id\":") + detail::json_escape(project_id_) + "}"
        );
        return Result<void>::ok();
    }

    Result<DownloadedResource> download_resource(std::string_view resource_uri) const {
        wp_owned_bytes_t bytes{};
        wp_owned_str_t mime{};
        detail::ErrorGuard guard;
        if (wp_chats_download_resource(
                handle_, detail::to_view(id_), detail::to_view(resource_uri), &bytes, &mime, guard.ptr()
            ) != WP_OK) {
            return guard.to_error();
        }
        DownloadedResource out;
        if (bytes.data != nullptr && bytes.len > 0) {
            out.bytes.assign(bytes.data, bytes.data + bytes.len);
        }
        wp_owned_bytes_free(&bytes);
        out.mime_type = detail::take_owned_str(mime);
        return out;
    }

    Result<MessageOperation> create_operation(
        SendOptions opts,
        const wp_operation_options_t *op_opts = nullptr
    ) const {
        if (opts.chat_id.empty()) opts.chat_id = id_;
        if (opts.project_id.empty()) opts.project_id = project_id_;
        return MessageOperation::create(handle_, opts, op_opts);
    }

    Result<Response> send(SendOptions opts) const {
        auto op_res = create_operation(std::move(opts));
        if (!op_res.has_value()) {
            return op_res.error();
        }
        auto op = std::move(op_res).value();
        auto resp = op.wait();
        if (resp.has_value()) {
            detail::publish_provider_event(
                events_, provider_name_, account_id_, "response.completed",
                resp.value().conversation_id.empty() ? id_ : resp.value().conversation_id
            );
        }
        return resp;
    }

    Result<Response> send(
        std::string_view prompt,
        std::string_view model = {},
        std::string_view effort = {},
        wp_tool_kind_t tool = WP_TOOL_NONE,
        bool temporary = false,
        const CancelToken *cancel = nullptr
    ) const {
        SendOptions opts;
        opts.chat_id = id_;
        opts.project_id = project_id_;
        opts.prompt.assign(prompt);
        opts.model.assign(model);
        opts.effort.assign(effort);
        opts.tool = tool;
        opts.temporary = temporary;
        opts.cancel_token = cancel;
        return send(std::move(opts));
    }

    template <typename Callback>
    Result<void> send_with_options(
        const SendOptions &opts_in,
        Callback &&cb,
        wp_timing_snapshot_t *out_timing = nullptr
    ) const {
        SendOptions opts = opts_in;
        if (opts.chat_id.empty()) opts.chat_id = id_;
        if (opts.project_id.empty()) opts.project_id = project_id_;
        return detail::send_stream_impl(handle_, opts, std::forward<Callback>(cb), out_timing);
    }

    template <typename EventCb>
    Result<void> send_stream(
        std::string_view prompt,
        EventCb &&on_event,
        std::string_view model = {},
        std::string_view effort = {},
        wp_tool_kind_t tool = WP_TOOL_NONE,
        bool temporary = false,
        const CancelToken *cancel = nullptr,
        wp_timing_snapshot_t *out_timing = nullptr
    ) const {
        SendOptions opts;
        opts.chat_id = id_;
        opts.project_id = project_id_;
        opts.prompt.assign(prompt);
        opts.model.assign(model);
        opts.effort.assign(effort);
        opts.tool = tool;
        opts.temporary = temporary;
        opts.cancel_token = cancel;
        return detail::send_stream_impl(handle_, opts, std::forward<EventCb>(on_event), out_timing);
    }

    Result<Response> edit(
        std::string_view message_id,
        std::string_view prompt,
        std::string_view model = {},
        std::string_view effort = {},
        const CancelToken *cancel = nullptr
    ) const {
        SendOptions opts;
        opts.chat_id = id_;
        opts.project_id = project_id_;
        opts.action = WP_ACTION_EDIT;
        opts.target_message_id.assign(message_id);
        opts.prompt.assign(prompt);
        opts.model.assign(model);
        opts.effort.assign(effort);
        opts.cancel_token = cancel;
        return send(std::move(opts));
    }

    template <typename Callback>
    Result<void> edit_stream(
        std::string_view message_id,
        std::string_view prompt,
        Callback &&cb,
        std::string_view model = {},
        std::string_view effort = {},
        wp_tool_kind_t tool = WP_TOOL_NONE,
        const CancelToken *cancel_token = nullptr,
        wp_timing_snapshot_t *out_timing = nullptr
    ) const {
        SendOptions opts;
        opts.chat_id = id_;
        opts.project_id = project_id_;
        opts.action = WP_ACTION_EDIT;
        opts.target_message_id.assign(message_id);
        opts.prompt.assign(prompt);
        opts.model.assign(model);
        opts.effort.assign(effort);
        opts.tool = tool;
        opts.cancel_token = cancel_token;
        return detail::send_stream_impl(handle_, opts, std::forward<Callback>(cb), out_timing);
    }

    Result<Response> retry(
        std::string_view message_id,
        std::string_view model = {},
        std::string_view effort = {},
        const CancelToken *cancel = nullptr
    ) const {
        SendOptions opts;
        opts.chat_id = id_;
        opts.project_id = project_id_;
        opts.action = WP_ACTION_RETRY;
        opts.target_message_id.assign(message_id);
        opts.model.assign(model);
        opts.effort.assign(effort);
        opts.cancel_token = cancel;
        return send(std::move(opts));
    }

    template <typename Callback>
    Result<void> retry_stream(
        std::string_view message_id,
        Callback &&cb,
        std::string_view model = {},
        std::string_view effort = {},
        wp_tool_kind_t tool = WP_TOOL_NONE,
        const CancelToken *cancel_token = nullptr,
        wp_timing_snapshot_t *out_timing = nullptr
    ) const {
        SendOptions opts;
        opts.chat_id = id_;
        opts.project_id = project_id_;
        opts.action = WP_ACTION_RETRY;
        opts.target_message_id.assign(message_id);
        opts.model.assign(model);
        opts.effort.assign(effort);
        opts.tool = tool;
        opts.cancel_token = cancel_token;
        return detail::send_stream_impl(handle_, opts, std::forward<Callback>(cb), out_timing);
    }

private:
    wp_client_t *handle_ = nullptr;
    EventBus *events_ = nullptr;
    std::string provider_name_;
    std::string account_id_;
    std::string id_;
    std::string title_;
    std::string project_id_;
    std::string raw_json_;
};

template <typename P>
struct ChatPage {
    std::vector<Chat<P>> items;
    std::string next_cursor;
    std::string raw_json;
};

template <typename P>
class ChatsCollection {
public:
    ChatsCollection(
        wp_client_t *handle,
        EventBus *events,
        std::string provider_name,
        std::string account_id
    )
        : handle_(handle),
          events_(events),
          provider_name_(std::move(provider_name)),
          account_id_(std::move(account_id)) {}

    Result<std::string> list_page_json(std::string_view cursor = {}, std::uint32_t limit = 0) const {
        wp_owned_str_t out{};
        detail::ErrorGuard guard;
        if (wp_chats_list_page(handle_, detail::to_view(cursor), limit, &out, guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        return detail::take_owned_str(out);
    }

    Result<ChatPage<P>> list_page(std::string_view cursor = {}, std::uint32_t limit = 0) const {
        auto json_res = list_page_json(cursor, limit);
        if (!json_res.has_value()) {
            return json_res.error();
        }
        ChatPage<P> page;
        page.raw_json = std::move(json_res).value();
        if (auto doc = detail::parse_json(page.raw_json); doc.has_value()) {
            page.next_cursor = detail::str_field(*doc, {"next_cursor", "cursor"});
            if (const auto *arr = detail::extract_items_array(*doc)) {
                page.items.reserve(arr->size());
                for (const auto &entry : *arr) {
                    if (entry.is_object()) {
                        page.items.push_back(
                            Chat<P>::from_json(handle_, events_, provider_name_, account_id_, entry)
                        );
                    }
                }
            }
        }
        return page;
    }

    Result<std::vector<Chat<P>>> list_with_projects(
        std::uint32_t limit = 0,
        std::uint32_t project_limit = 0,
        std::uint32_t page_size = 0,
        std::uint32_t max_pages = 500,
        const CancelToken *cancel = nullptr
    ) const {
        wp_owned_str_t out{};
        detail::ErrorGuard guard;
        const std::uint32_t eff_limit = (limit == 0) ? 1000000u : limit;
        const std::uint32_t eff_proj_limit = (project_limit == 0) ? 1000u : project_limit;
        if (wp_chats_list_all_with_projects(
                handle_, eff_limit, eff_proj_limit, page_size, max_pages,
                cancel ? cancel->raw() : nullptr, &out, guard.ptr()
            ) != WP_OK) {
            return guard.to_error();
        }
        std::string json = detail::take_owned_str(out);
        std::vector<Chat<P>> items;
        if (auto doc = detail::parse_json(json); doc.has_value()) {
            if (const auto *arr = doc->as_array()) {
                items.reserve(arr->size());
                for (const auto &entry : *arr) {
                    if (entry.is_object()) {
                        items.push_back(
                            Chat<P>::from_json(handle_, events_, provider_name_, account_id_, entry)
                        );
                    }
                }
            }
        }
        return items;
    }

    Result<std::vector<Chat<P>>> all(
        std::uint32_t limit = 0,
        bool include_projects = false,
        std::uint32_t project_limit = 0,
        std::uint32_t page_size = 0,
        std::uint32_t max_pages = 500,
        const CancelToken *cancel = nullptr
    ) const {
        if (include_projects) {
            return list_with_projects(limit, project_limit, page_size, max_pages, cancel);
        }
        std::vector<Chat<P>> out;
        std::unordered_set<std::string> seen_cursors;
        std::string cursor;
        const std::uint32_t ceil_pages = max_pages == 0 ? 500u : max_pages;
        for (std::uint32_t page_idx = 0; page_idx < ceil_pages; ++page_idx) {
            auto pg = list_page(cursor, page_size);
            if (!pg.has_value()) {
                return pg.error();
            }
            for (auto &item : pg.value().items) {
                out.push_back(std::move(item));
                if (limit > 0 && out.size() >= limit) {
                    return out;
                }
            }
            if (pg.value().next_cursor.empty()) {
                break;
            }
            if (!seen_cursors.insert(pg.value().next_cursor).second) {
                return Error::make(
                    WP_ERR_COMPATIBILITY, "Repeated pagination cursor detected in chats listing",
                    provider_name_
                );
            }
            cursor = std::move(pg.value().next_cursor);
        }
        return out;
    }

    Result<std::string> get_json(std::string_view chat_id) const {
        wp_owned_str_t out{};
        detail::ErrorGuard guard;
        if (wp_chats_get(handle_, detail::to_view(chat_id), &out, guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        return detail::take_owned_str(out);
    }

    Result<Chat<P>> get(std::string_view chat_id) const {
        auto json_res = get_json(chat_id);
        if (!json_res.has_value()) {
            return json_res.error();
        }
        std::string raw = std::move(json_res).value();
        if (auto doc = detail::parse_json(raw); doc.has_value() && doc->is_object()) {
            return Chat<P>::from_json(handle_, events_, provider_name_, account_id_, *doc, std::move(raw));
        }
        return Chat<P>(handle_, events_, provider_name_, account_id_, std::string(chat_id), {}, {}, std::move(raw));
    }

    Result<std::optional<Chat<P>>> first() const {
        auto items = all(1);
        if (!items.has_value()) return items.error();
        if (items.value().empty()) return std::optional<Chat<P>>{};
        return std::optional<Chat<P>>(std::move(items.value().front()));
    }

    Result<std::optional<Chat<P>>> last() const {
        auto items = all();
        if (!items.has_value()) return items.error();
        if (items.value().empty()) return std::optional<Chat<P>>{};
        return std::optional<Chat<P>>(std::move(items.value().back()));
    }

    Result<std::optional<Chat<P>>> single() const {
        auto items = all(2);
        if (!items.has_value()) return items.error();
        if (items.value().empty()) return std::optional<Chat<P>>{};
        if (items.value().size() > 1) {
            return Error::make(WP_ERR_AMBIGUOUS_MATCH, "Expected at most one chat", provider_name_);
        }
        return std::optional<Chat<P>>(std::move(items.value().front()));
    }

    Result<std::vector<Chat<P>>> search(
        std::string_view query,
        wp_match_mode_t mode = WP_MATCH_CONTAINS,
        std::uint32_t limit = 0
    ) const {
        auto items_res = all();
        if (!items_res.has_value()) return items_res.error();
        std::string arr_json = serialize_chats_array(items_res.value());
        wp_owned_str_t out{};
        detail::ErrorGuard guard;
        if (wp_query_items_json(
                detail::to_view(arr_json), detail::to_view(query), mode, 0, limit, &out, guard.ptr()
            ) != WP_OK) {
            return guard.to_error();
        }
        return parse_chats_array(detail::take_owned_str(out));
    }

    Result<std::optional<Chat<P>>> find(
        std::string_view query,
        wp_match_mode_t mode = WP_MATCH_CONTAINS,
        bool require_single = false
    ) const {
        auto items_res = all();
        if (!items_res.has_value()) return items_res.error();
        std::string arr_json = serialize_chats_array(items_res.value());
        wp_owned_str_t out{};
        detail::ErrorGuard guard;
        if (wp_query_items_json(
                detail::to_view(arr_json), detail::to_view(query), mode,
                require_single ? 1 : 0, 1, &out, guard.ptr()
            ) != WP_OK) {
            return guard.to_error();
        }
        auto parsed = parse_chats_array(detail::take_owned_str(out));
        if (parsed.empty()) return std::optional<Chat<P>>{};
        return std::optional<Chat<P>>(std::move(parsed.front()));
    }

    Result<void> rename(std::string_view chat_id, std::string_view title) const {
        detail::ErrorGuard guard;
        if (wp_chats_rename(
                handle_, detail::to_view(chat_id), detail::to_view(title), guard.ptr()
            ) != WP_OK) {
            return guard.to_error();
        }
        detail::publish_provider_event(
            events_, provider_name_, account_id_, "chat.renamed", chat_id, {},
            std::string("{\"title\":") + detail::json_escape(title) + "}"
        );
        return Result<void>::ok();
    }

    Result<void> remove(std::string_view chat_id) const {
        detail::ErrorGuard guard;
        if (wp_chats_delete(handle_, detail::to_view(chat_id), guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        detail::publish_provider_event(events_, provider_name_, account_id_, "chat.deleted", chat_id);
        return Result<void>::ok();
    }

    Result<Chat<P>> branch(std::string_view chat_id, std::string_view message_id) const
        requires (P::supports_branch)
    {
        wp_owned_str_t out{};
        detail::ErrorGuard guard;
        if (wp_chats_branch(
                handle_, detail::to_view(chat_id), detail::to_view(message_id), &out, guard.ptr()
            ) != WP_OK) {
            return guard.to_error();
        }
        std::string json = detail::take_owned_str(out);
        if (auto doc = detail::parse_json(json); doc.has_value() && doc->is_object()) {
            return Chat<P>::from_json(handle_, events_, provider_name_, account_id_, *doc, std::move(json));
        }
        return Chat<P>(handle_, events_, provider_name_, account_id_, std::string(chat_id), {}, {}, std::move(json));
    }

    Result<void> move_to_project(std::string_view chat_id, std::string_view project_id) const
        requires (P::supports_move_to)
    {
        detail::ErrorGuard guard;
        if (wp_chats_move_to_project(
                handle_, detail::to_view(chat_id), detail::to_view(project_id), guard.ptr()
            ) != WP_OK) {
            return guard.to_error();
        }
        detail::publish_provider_event(
            events_, provider_name_, account_id_, "chat.moved", chat_id, {},
            std::string("{\"project_id\":") + detail::json_escape(project_id) + "}"
        );
        return Result<void>::ok();
    }

    Result<std::string> prepare(std::string_view chat_id) const {
        wp_owned_str_t out{};
        detail::ErrorGuard guard;
        if (wp_chats_prepare(handle_, detail::to_view(chat_id), &out, guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        return detail::take_owned_str(out);
    }

    Result<DownloadedResource> download_resource(
        std::string_view chat_id,
        std::string_view resource_uri
    ) const {
        wp_owned_bytes_t bytes{};
        wp_owned_str_t mime{};
        detail::ErrorGuard guard;
        if (wp_chats_download_resource(
                handle_, detail::to_view(chat_id), detail::to_view(resource_uri),
                &bytes, &mime, guard.ptr()
            ) != WP_OK) {
            return guard.to_error();
        }
        DownloadedResource out;
        if (bytes.data != nullptr && bytes.len > 0) {
            out.bytes.assign(bytes.data, bytes.data + bytes.len);
        }
        wp_owned_bytes_free(&bytes);
        out.mime_type = detail::take_owned_str(mime);
        return out;
    }

    Result<MessageOperation> create_operation(
        const SendOptions &opts,
        const wp_operation_options_t *op_opts = nullptr
    ) const {
        return MessageOperation::create(handle_, opts, op_opts);
    }

    Result<Response> send(const SendOptions &opts) const {
        auto op_res = create_operation(opts);
        if (!op_res.has_value()) {
            return op_res.error();
        }
        auto op = std::move(op_res).value();
        return op.wait();
    }

    template <typename EventCb>
    Result<void> send_stream(
        std::string_view prompt,
        EventCb &&on_event,
        std::string_view chat_id = {},
        std::string_view model = {},
        std::string_view effort = {},
        wp_tool_kind_t tool = WP_TOOL_NONE,
        bool temporary = false,
        const CancelToken *cancel = nullptr,
        wp_timing_snapshot_t *out_timing = nullptr
    ) const {
        SendOptions opts;
        opts.chat_id.assign(chat_id);
        opts.prompt.assign(prompt);
        opts.model.assign(model);
        opts.effort.assign(effort);
        opts.tool = tool;
        opts.temporary = temporary;
        opts.cancel_token = cancel;
        return detail::send_stream_impl(handle_, opts, std::forward<EventCb>(on_event), out_timing);
    }

    template <typename Callback>
    Result<void> send_with_options(
        const SendOptions &opts,
        Callback &&cb,
        wp_timing_snapshot_t *out_timing = nullptr
    ) const {
        return detail::send_stream_impl(handle_, opts, std::forward<Callback>(cb), out_timing);
    }

    template <typename Callback>
    Result<void> edit_stream(
        std::string_view chat_id,
        std::string_view message_id,
        std::string_view prompt,
        Callback &&cb,
        std::string_view model = {},
        std::string_view effort = {},
        wp_tool_kind_t tool = WP_TOOL_NONE,
        const CancelToken *cancel_token = nullptr,
        wp_timing_snapshot_t *out_timing = nullptr
    ) const {
        SendOptions opts;
        opts.chat_id.assign(chat_id);
        opts.action = WP_ACTION_EDIT;
        opts.target_message_id.assign(message_id);
        opts.prompt.assign(prompt);
        opts.model.assign(model);
        opts.effort.assign(effort);
        opts.tool = tool;
        opts.cancel_token = cancel_token;
        return detail::send_stream_impl(handle_, opts, std::forward<Callback>(cb), out_timing);
    }

    template <typename Callback>
    Result<void> retry_stream(
        std::string_view chat_id,
        std::string_view message_id,
        Callback &&cb,
        std::string_view model = {},
        std::string_view effort = {},
        wp_tool_kind_t tool = WP_TOOL_NONE,
        const CancelToken *cancel_token = nullptr,
        wp_timing_snapshot_t *out_timing = nullptr
    ) const {
        SendOptions opts;
        opts.chat_id.assign(chat_id);
        opts.action = WP_ACTION_RETRY;
        opts.target_message_id.assign(message_id);
        opts.model.assign(model);
        opts.effort.assign(effort);
        opts.tool = tool;
        opts.cancel_token = cancel_token;
        return detail::send_stream_impl(handle_, opts, std::forward<Callback>(cb), out_timing);
    }

private:
    static std::string serialize_chats_array(const std::vector<Chat<P>> &items) {
        std::string out = "[";
        for (std::size_t i = 0; i < items.size(); ++i) {
            if (i > 0) out.push_back(',');
            if (!items[i].raw_json().empty()) {
                out += items[i].raw_json();
            } else {
                out += "{\"id\":" + detail::json_escape(items[i].id()) +
                       ",\"title\":" + detail::json_escape(items[i].title()) + "}";
            }
        }
        out.push_back(']');
        return out;
    }

    std::vector<Chat<P>> parse_chats_array(const std::string &json) const {
        std::vector<Chat<P>> out;
        if (auto doc = detail::parse_json(json); doc.has_value()) {
            if (const auto *arr = doc->as_array()) {
                for (const auto &entry : *arr) {
                    if (entry.is_object()) {
                        out.push_back(
                            Chat<P>::from_json(handle_, events_, provider_name_, account_id_, entry)
                        );
                    }
                }
            }
        }
        return out;
    }

    wp_client_t *handle_ = nullptr;
    EventBus *events_ = nullptr;
    std::string provider_name_;
    std::string account_id_;
};

template <typename P>
class Project {
public:
    Project() = default;
    Project(
        wp_client_t *handle,
        EventBus *events,
        std::string provider_name,
        std::string account_id,
        std::string id,
        std::string name = {},
        std::string instructions = {},
        std::string raw_json = {}
    )
        : handle_(handle),
          events_(events),
          provider_name_(std::move(provider_name)),
          account_id_(std::move(account_id)),
          id_(std::move(id)),
          name_(std::move(name)),
          instructions_(std::move(instructions)),
          raw_json_(std::move(raw_json)) {}

    [[nodiscard]] const std::string &id() const noexcept { return id_; }
    [[nodiscard]] const std::string &name() const noexcept { return name_; }
    [[nodiscard]] const std::string &instructions() const noexcept { return instructions_; }
    [[nodiscard]] const std::string &raw_json() const noexcept { return raw_json_; }
    [[nodiscard]] wp_client_t *client_handle() const noexcept { return handle_; }

    static Project<P> from_json(
        wp_client_t *handle,
        EventBus *events,
        std::string_view provider_name,
        std::string_view account_id,
        const detail::JsonValue &obj,
        std::string raw_json = {}
    ) {
        if (raw_json.empty()) {
            raw_json = detail::serialize_json(obj);
        }
        std::string pid = detail::str_field(obj, {"id", "project_id", "workspaceId", "uuid"});
        std::string nm = detail::str_field(obj, {"name", "title"});
        std::string instr = detail::str_field(obj, {"instructions", "prompt_template", "customPersonality"});
        return Project<P>(
            handle, events, std::string(provider_name), std::string(account_id),
            std::move(pid), std::move(nm), std::move(instr), std::move(raw_json)
        );
    }

    Result<Project<P>> refresh() {
        wp_owned_str_t out{};
        detail::ErrorGuard guard;
        if (wp_projects_get(handle_, detail::to_view(id_), &out, guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        std::string json = detail::take_owned_str(out);
        if (auto doc = detail::parse_json(json); doc.has_value() && doc->is_object()) {
            auto updated = from_json(handle_, events_, provider_name_, account_id_, *doc, std::move(json));
            if (updated.id_.empty()) updated.id_ = id_;
            *this = updated;
            return updated;
        }
        raw_json_ = std::move(json);
        return *this;
    }

    Result<Project<P>> update(std::string_view new_name = {}, std::string_view new_instructions = {}) {
        wp_owned_str_t out{};
        detail::ErrorGuard guard;
        if (wp_projects_update(
                handle_, detail::to_view(id_), detail::to_view(new_name),
                detail::to_view(new_instructions), &out, guard.ptr()
            ) != WP_OK) {
            return guard.to_error();
        }
        std::string json = detail::take_owned_str(out);
        if (!new_name.empty()) name_.assign(new_name);
        if (!new_instructions.empty()) instructions_.assign(new_instructions);
        if (auto doc = detail::parse_json(json); doc.has_value() && doc->is_object()) {
            auto updated = from_json(handle_, events_, provider_name_, account_id_, *doc, std::move(json));
            if (updated.id_.empty()) updated.id_ = id_;
            *this = updated;
        } else {
            raw_json_ = std::move(json);
        }
        detail::publish_provider_event(
            events_, provider_name_, account_id_, "project.updated", id_, {},
            std::string("{\"name\":") + detail::json_escape(name_) + "}"
        );
        return *this;
    }

    Result<void> remove() const {
        detail::ErrorGuard guard;
        if (wp_projects_delete(handle_, detail::to_view(id_), guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        detail::publish_provider_event(events_, provider_name_, account_id_, "project.deleted", id_);
        return Result<void>::ok();
    }

    Result<std::vector<Chat<P>>> chats(std::uint32_t limit = 0, std::string_view cursor = {}) const {
        wp_owned_str_t out{};
        detail::ErrorGuard guard;
        if (wp_projects_list_chats(
                handle_, detail::to_view(id_), limit, detail::to_view(cursor), &out, guard.ptr()
            ) != WP_OK) {
            return guard.to_error();
        }
        std::string json = detail::take_owned_str(out);
        std::vector<Chat<P>> result;
        if (auto doc = detail::parse_json(json); doc.has_value()) {
            if (const auto *arr = detail::extract_items_array(*doc)) {
                for (const auto &entry : *arr) {
                    if (entry.is_object()) {
                        auto c = Chat<P>::from_json(handle_, events_, provider_name_, account_id_, entry);
                        result.push_back(std::move(c));
                    }
                }
            }
        }
        return result;
    }

    Result<std::string> upload_attachment(
        std::string_view filename,
        std::string_view mime_type,
        std::span<const std::uint8_t> data
    ) const {
        wp_owned_str_t out{};
        detail::ErrorGuard guard;
        if (wp_projects_attachments_upload(
                handle_, detail::to_view(id_), detail::to_view(filename),
                detail::to_view(mime_type), detail::to_bytes(data), &out, guard.ptr()
            ) != WP_OK) {
            return guard.to_error();
        }
        return detail::take_owned_str(out);
    }

    Result<std::string> list_attachments() const {
        wp_owned_str_t out{};
        detail::ErrorGuard guard;
        if (wp_projects_attachments_list(handle_, detail::to_view(id_), &out, guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        return detail::take_owned_str(out);
    }

    Result<void> delete_attachment(std::string_view attachment_id) const {
        detail::ErrorGuard guard;
        if (wp_projects_attachments_delete(
                handle_, detail::to_view(id_), detail::to_view(attachment_id), guard.ptr()
            ) != WP_OK) {
            return guard.to_error();
        }
        return Result<void>::ok();
    }

private:
    wp_client_t *handle_ = nullptr;
    EventBus *events_ = nullptr;
    std::string provider_name_;
    std::string account_id_;
    std::string id_;
    std::string name_;
    std::string instructions_;
    std::string raw_json_;
};

template <typename P>
struct ProjectPage {
    std::vector<Project<P>> items;
    std::string next_cursor;
    std::string raw_json;
};

template <typename P>
class ProjectsCollection {
public:
    ProjectsCollection(
        wp_client_t *handle,
        EventBus *events,
        std::string provider_name,
        std::string account_id
    )
        : handle_(handle),
          events_(events),
          provider_name_(std::move(provider_name)),
          account_id_(std::move(account_id)) {}

    Result<std::string> list_page_json(std::string_view cursor = {}, std::uint32_t limit = 0) const {
        wp_owned_str_t out{};
        detail::ErrorGuard guard;
        if (wp_projects_list_page(handle_, detail::to_view(cursor), limit, &out, guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        return detail::take_owned_str(out);
    }

    Result<ProjectPage<P>> list_page(std::string_view cursor = {}, std::uint32_t limit = 0) const {
        auto json_res = list_page_json(cursor, limit);
        if (!json_res.has_value()) {
            return json_res.error();
        }
        ProjectPage<P> page;
        page.raw_json = std::move(json_res).value();
        if (auto doc = detail::parse_json(page.raw_json); doc.has_value()) {
            page.next_cursor = detail::str_field(*doc, {"next_cursor", "cursor"});
            if (const auto *arr = detail::extract_items_array(*doc)) {
                for (const auto &entry : *arr) {
                    if (entry.is_object()) {
                        page.items.push_back(
                            Project<P>::from_json(handle_, events_, provider_name_, account_id_, entry)
                        );
                    }
                }
            }
        }
        return page;
    }

    Result<std::vector<Project<P>>> all(std::uint32_t limit = 0, std::uint32_t page_size = 0) const {
        std::vector<Project<P>> out;
        std::unordered_set<std::string> seen_cursors;
        std::string cursor;
        for (std::uint32_t page_idx = 0; page_idx < 500; ++page_idx) {
            auto pg = list_page(cursor, page_size);
            if (!pg.has_value()) {
                return pg.error();
            }
            for (auto &item : pg.value().items) {
                out.push_back(std::move(item));
                if (limit > 0 && out.size() >= limit) {
                    return out;
                }
            }
            if (pg.value().next_cursor.empty()) {
                break;
            }
            if (!seen_cursors.insert(pg.value().next_cursor).second) {
                return Error::make(
                    WP_ERR_COMPATIBILITY, "Repeated pagination cursor detected in projects listing",
                    provider_name_
                );
            }
            cursor = std::move(pg.value().next_cursor);
        }
        return out;
    }

    Result<std::string> get_json(std::string_view project_id) const {
        wp_owned_str_t out{};
        detail::ErrorGuard guard;
        if (wp_projects_get(handle_, detail::to_view(project_id), &out, guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        return detail::take_owned_str(out);
    }

    Result<Project<P>> get(std::string_view project_id) const {
        auto json_res = get_json(project_id);
        if (!json_res.has_value()) {
            return json_res.error();
        }
        std::string raw = std::move(json_res).value();
        if (auto doc = detail::parse_json(raw); doc.has_value() && doc->is_object()) {
            return Project<P>::from_json(handle_, events_, provider_name_, account_id_, *doc, std::move(raw));
        }
        return Project<P>(handle_, events_, provider_name_, account_id_, std::string(project_id), {}, {}, std::move(raw));
    }

    Result<std::optional<Project<P>>> first() const {
        auto items = all(1);
        if (!items.has_value()) return items.error();
        if (items.value().empty()) return std::optional<Project<P>>{};
        return std::optional<Project<P>>(std::move(items.value().front()));
    }

    Result<std::optional<Project<P>>> last() const {
        auto items = all();
        if (!items.has_value()) return items.error();
        if (items.value().empty()) return std::optional<Project<P>>{};
        return std::optional<Project<P>>(std::move(items.value().back()));
    }

    Result<std::optional<Project<P>>> single() const {
        auto items = all(2);
        if (!items.has_value()) return items.error();
        if (items.value().empty()) return std::optional<Project<P>>{};
        if (items.value().size() > 1) {
            return Error::make(WP_ERR_AMBIGUOUS_MATCH, "Expected at most one project", provider_name_);
        }
        return std::optional<Project<P>>(std::move(items.value().front()));
    }

    Result<std::vector<Project<P>>> search(
        std::string_view query,
        wp_match_mode_t mode = WP_MATCH_CONTAINS,
        std::uint32_t limit = 0
    ) const {
        auto items_res = all();
        if (!items_res.has_value()) return items_res.error();
        std::string arr_json = serialize_projects_array(items_res.value());
        wp_owned_str_t out{};
        detail::ErrorGuard guard;
        if (wp_query_items_json(
                detail::to_view(arr_json), detail::to_view(query), mode, 0, limit, &out, guard.ptr()
            ) != WP_OK) {
            return guard.to_error();
        }
        return parse_projects_array(detail::take_owned_str(out));
    }

    Result<std::optional<Project<P>>> find(
        std::string_view query,
        wp_match_mode_t mode = WP_MATCH_CONTAINS,
        bool require_single = false
    ) const {
        auto items_res = all();
        if (!items_res.has_value()) return items_res.error();
        std::string arr_json = serialize_projects_array(items_res.value());
        wp_owned_str_t out{};
        detail::ErrorGuard guard;
        if (wp_query_items_json(
                detail::to_view(arr_json), detail::to_view(query), mode,
                require_single ? 1 : 0, 1, &out, guard.ptr()
            ) != WP_OK) {
            return guard.to_error();
        }
        auto parsed = parse_projects_array(detail::take_owned_str(out));
        if (parsed.empty()) return std::optional<Project<P>>{};
        return std::optional<Project<P>>(std::move(parsed.front()));
    }

    Result<Project<P>> create(std::string_view name, std::string_view instructions = {}) const {
        wp_owned_str_t out{};
        detail::ErrorGuard guard;
        if (wp_projects_create(
                handle_, detail::to_view(name), detail::to_view(instructions), &out, guard.ptr()
            ) != WP_OK) {
            return guard.to_error();
        }
        return build_created_project(detail::take_owned_str(out), name, instructions);
    }

    Result<Project<P>> create(
        std::string_view name,
        std::string_view instructions,
        bool memory_share
    ) const
        requires (P::supports_memory_share)
    {
        wp_project_create_options_t opts{};
        wp_project_create_options_init(&opts);
        opts.memory_share = memory_share ? 1 : 0;

        wp_owned_str_t out{};
        detail::ErrorGuard guard;
        if (wp_projects_create_with_options(
                handle_, detail::to_view(name), detail::to_view(instructions), &opts, &out, guard.ptr()
            ) != WP_OK) {
            return guard.to_error();
        }
        return build_created_project(detail::take_owned_str(out), name, instructions);
    }

    Result<Project<P>> update(
        std::string_view project_id,
        std::string_view name = {},
        std::string_view instructions = {}
    ) const {
        wp_owned_str_t out{};
        detail::ErrorGuard guard;
        if (wp_projects_update(
                handle_, detail::to_view(project_id), detail::to_view(name),
                detail::to_view(instructions), &out, guard.ptr()
            ) != WP_OK) {
            return guard.to_error();
        }
        std::string json = detail::take_owned_str(out);
        detail::publish_provider_event(
            events_, provider_name_, account_id_, "project.updated", project_id, {},
            std::string("{\"name\":") + detail::json_escape(name) + "}"
        );
        if (auto doc = detail::parse_json(json); doc.has_value() && doc->is_object()) {
            return Project<P>::from_json(handle_, events_, provider_name_, account_id_, *doc, std::move(json));
        }
        return Project<P>(
            handle_, events_, provider_name_, account_id_, std::string(project_id),
            std::string(name), std::string(instructions), std::move(json)
        );
    }

    Result<void> remove(std::string_view project_id) const {
        detail::ErrorGuard guard;
        if (wp_projects_delete(handle_, detail::to_view(project_id), guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        detail::publish_provider_event(events_, provider_name_, account_id_, "project.deleted", project_id);
        return Result<void>::ok();
    }

    Result<std::string> list_attachments(std::string_view project_id) const {
        wp_owned_str_t out{};
        detail::ErrorGuard guard;
        if (wp_projects_attachments_list(handle_, detail::to_view(project_id), &out, guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        return detail::take_owned_str(out);
    }

    Result<std::string> upload_attachment(
        std::string_view project_id,
        std::string_view filename,
        std::string_view mime_type,
        std::span<const std::uint8_t> data
    ) const {
        wp_owned_str_t out{};
        detail::ErrorGuard guard;
        if (wp_projects_attachments_upload(
                handle_, detail::to_view(project_id), detail::to_view(filename),
                detail::to_view(mime_type), detail::to_bytes(data), &out, guard.ptr()
            ) != WP_OK) {
            return guard.to_error();
        }
        return detail::take_owned_str(out);
    }

    Result<void> delete_attachment(std::string_view project_id, std::string_view attachment_id) const {
        detail::ErrorGuard guard;
        if (wp_projects_attachments_delete(
                handle_, detail::to_view(project_id), detail::to_view(attachment_id), guard.ptr()
            ) != WP_OK) {
            return guard.to_error();
        }
        return Result<void>::ok();
    }

    Result<std::string> list_chats(
        std::string_view project_id,
        std::uint32_t limit = 0,
        std::string_view cursor = {}
    ) const {
        wp_owned_str_t out{};
        detail::ErrorGuard guard;
        if (wp_projects_list_chats(
                handle_, detail::to_view(project_id), limit, detail::to_view(cursor), &out, guard.ptr()
            ) != WP_OK) {
            return guard.to_error();
        }
        return detail::take_owned_str(out);
    }

    Result<std::string> options() const {
        wp_owned_str_t out{};
        detail::ErrorGuard guard;
        if (wp_projects_options(handle_, &out, guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        return detail::take_owned_str(out);
    }

private:
    Project<P> build_created_project(
        std::string json,
        std::string_view fallback_name,
        std::string_view fallback_instr
    ) const {
        std::optional<Project<P>> proj;
        if (auto doc = detail::parse_json(json); doc.has_value() && doc->is_object()) {
            proj = Project<P>::from_json(handle_, events_, provider_name_, account_id_, *doc, json);
        }
        if (!proj.has_value()) {
            proj = Project<P>(
                handle_, events_, provider_name_, account_id_, {},
                std::string(fallback_name), std::string(fallback_instr), std::move(json)
            );
        }
        detail::publish_provider_event(
            events_, provider_name_, account_id_, "project.created", proj->id(), {},
            std::string("{\"name\":") + detail::json_escape(proj->name()) + "}"
        );
        return std::move(*proj);
    }

    static std::string serialize_projects_array(const std::vector<Project<P>> &items) {
        std::string out = "[";
        for (std::size_t i = 0; i < items.size(); ++i) {
            if (i > 0) out.push_back(',');
            if (!items[i].raw_json().empty()) {
                out += items[i].raw_json();
            } else {
                out += "{\"id\":" + detail::json_escape(items[i].id()) +
                       ",\"name\":" + detail::json_escape(items[i].name()) + "}";
            }
        }
        out.push_back(']');
        return out;
    }

    std::vector<Project<P>> parse_projects_array(const std::string &json) const {
        std::vector<Project<P>> out;
        if (auto doc = detail::parse_json(json); doc.has_value()) {
            if (const auto *arr = doc->as_array()) {
                for (const auto &entry : *arr) {
                    if (entry.is_object()) {
                        out.push_back(
                            Project<P>::from_json(handle_, events_, provider_name_, account_id_, entry)
                        );
                    }
                }
            }
        }
        return out;
    }

    wp_client_t *handle_ = nullptr;
    EventBus *events_ = nullptr;
    std::string provider_name_;
    std::string account_id_;
};

class ModelCatalog {
public:
    explicit ModelCatalog(wp_client_t *handle) noexcept : handle_(handle) {}

    Result<std::string> list_json(bool force_refresh = false) const {
        wp_owned_str_t out{};
        detail::ErrorGuard guard;
        if (wp_models_list(handle_, force_refresh ? 1 : 0, &out, guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        return detail::take_owned_str(out);
    }

    Result<std::vector<ModelInfo>> list(bool force_refresh = false) const {
        auto json_res = list_json(force_refresh);
        if (!json_res.has_value()) {
            return json_res.error();
        }
        std::vector<ModelInfo> out;
        if (auto doc = detail::parse_json(json_res.value()); doc.has_value()) {
            std::string def_id = detail::str_field(*doc, {"default_model", "default"});
            if (const auto *arr = detail::extract_items_array(*doc)) {
                for (const auto &entry : *arr) {
                    if (entry.is_object()) {
                        out.push_back(detail::parse_model_info(entry, def_id));
                    }
                }
            }
        }
        return out;
    }

    Result<ModelInfo> get(std::string_view id, bool force_refresh = false) const {
        auto found = find(id, WP_MATCH_EXACT, false, force_refresh);
        if (!found.has_value()) {
            return found.error();
        }
        if (!found.value().has_value()) {
            return Error::make(WP_ERR_REMOTE_NOT_FOUND, "Model not found in catalog");
        }
        return std::move(*found.value());
    }

    Result<std::optional<ModelInfo>> find(
        std::string_view query,
        wp_match_mode_t mode = WP_MATCH_CONTAINS,
        bool require_single = false,
        bool force_refresh = false
    ) const {
        auto json_res = list_json(force_refresh);
        if (!json_res.has_value()) {
            return json_res.error();
        }
        wp_owned_str_t out{};
        detail::ErrorGuard guard;
        if (wp_models_search(
                detail::to_view(json_res.value()), detail::to_view(query), mode,
                require_single ? 1 : 0, &out, guard.ptr()
            ) != WP_OK) {
            return guard.to_error();
        }
        std::string matches_json = detail::take_owned_str(out);
        if (auto doc = detail::parse_json(matches_json); doc.has_value()) {
            if (const auto *arr = doc->as_array(); arr != nullptr && !arr->empty() && (*arr)[0].is_object()) {
                return std::optional<ModelInfo>(detail::parse_model_info((*arr)[0], {}));
            }
        }
        return std::optional<ModelInfo>{};
    }

    Result<std::vector<ModelInfo>> search(
        std::string_view query,
        wp_match_mode_t mode = WP_MATCH_CONTAINS,
        bool force_refresh = false
    ) const {
        auto json_res = list_json(force_refresh);
        if (!json_res.has_value()) {
            return json_res.error();
        }
        wp_owned_str_t out{};
        detail::ErrorGuard guard;
        if (wp_models_search(
                detail::to_view(json_res.value()), detail::to_view(query), mode, 0, &out, guard.ptr()
            ) != WP_OK) {
            return guard.to_error();
        }
        std::string matches_json = detail::take_owned_str(out);
        std::vector<ModelInfo> out_models;
        if (auto doc = detail::parse_json(matches_json); doc.has_value()) {
            if (const auto *arr = doc->as_array()) {
                for (const auto &item : *arr) {
                    if (item.is_object()) {
                        out_models.push_back(detail::parse_model_info(item, {}));
                    }
                }
            }
        }
        return out_models;
    }

    Result<ModelSelection> resolve(
        const ModelSelection &requested,
        std::string_view static_fallback_json = {},
        bool force_refresh = false
    ) const {
        auto json_res = list_json(force_refresh);
        if (!json_res.has_value()) {
            return json_res.error();
        }
        wp_owned_str_t out{};
        detail::ErrorGuard guard;
        if (wp_models_resolve_selection(
                detail::to_view(json_res.value()),
                detail::to_view(requested.model_id),
                detail::to_view(requested.effort_id),
                detail::to_view(static_fallback_json),
                &out,
                guard.ptr()
            ) != WP_OK) {
            return guard.to_error();
        }
        std::string sel_json = detail::take_owned_str(out);
        ModelSelection sel;
        if (auto doc = detail::parse_json(sel_json); doc.has_value() && doc->is_object()) {
            sel.model_id = detail::str_field(*doc, {"model_id"});
            sel.model_title = detail::str_field(*doc, {"model_title"}, sel.model_id);
            sel.effort_id = detail::str_field(*doc, {"effort_id"});
            sel.effort_title = detail::str_field(*doc, {"effort_title"}, sel.effort_id);
            sel.from_catalog = detail::bool_field(*doc, "from_catalog", false);
        }
        return sel;
    }

    template <typename EffortSetT>
    Result<ModelSelection> resolve(
        const ModelRef<EffortSetT> &model,
        std::string_view static_fallback_json = {},
        bool force_refresh = false
    ) const {
        return resolve(ModelSelection::from_model(model), static_fallback_json, force_refresh);
    }

    Result<ModelSelection> resolve(
        const EffortRef &effort,
        std::string_view static_fallback_json = {},
        bool force_refresh = false
    ) const {
        return resolve(ModelSelection::from_effort(effort), static_fallback_json, force_refresh);
    }

    Result<ModelSelection> resolve(
        ModelsPolicy policy,
        bool force_refresh = false
    ) const {
        std::string_view effort_q = "auto";
        switch (policy) {
            case ModelsPolicy::Low: effort_q = "low"; break;
            case ModelsPolicy::Medium: effort_q = "medium"; break;
            case ModelsPolicy::High: effort_q = "high"; break;
            case ModelsPolicy::Auto:
            default: effort_q = "auto"; break;
        }
        return resolve(ModelSelection::from_ids({}, effort_q), {}, force_refresh);
    }

private:
    wp_client_t *handle_;
};

/* --- Audio / Dictation --- */

struct AudioInspection {
    std::string format;
    std::uint64_t size_bytes = 0;
    std::optional<std::uint32_t> sample_rate_hz;
    std::optional<std::uint16_t> channels;
    std::optional<std::uint16_t> sample_width;
    std::optional<double> duration_seconds;
    std::string raw_json;
};

struct AudioLimits {
    std::string provider;
    std::vector<std::string> supported_formats;
    std::uint32_t default_sample_rate = 0;
    std::uint16_t default_channels = 0;
    std::optional<std::uint64_t> max_bytes;
    std::optional<std::uint64_t> max_buffer_bytes;
    std::optional<double> max_duration_seconds;
    std::optional<double> max_utterance_seconds;
    std::optional<std::uint64_t> session_ttl_ms;
    std::optional<double> silence_timeout_seconds;
    std::optional<std::uint32_t> max_concurrent_sessions;
    bool supports_language_hint = false;
    bool supports_auto_language = false;
    bool supports_live_stream = false;
    bool supports_partial_transcript = false;
    bool supports_final_transcript = false;
    bool supports_conversation_context = false;
    bool supports_audio_context_prompt = false;
    bool requires_resampling = false;
    std::string raw_json;
};

struct AudioTranscription {
    std::string text;
    std::string raw_json;
};

class AudioStream {
public:
    AudioStream() = default;
    explicit AudioStream(wp_audio_stream_t *handle) noexcept : handle_(handle) {}
    ~AudioStream() { reset(); }

    AudioStream(const AudioStream &) = delete;
    AudioStream &operator=(const AudioStream &) = delete;

    AudioStream(AudioStream &&o) noexcept : handle_(std::exchange(o.handle_, nullptr)) {}
    AudioStream &operator=(AudioStream &&o) noexcept {
        if (this != &o) {
            reset();
            handle_ = std::exchange(o.handle_, nullptr);
        }
        return *this;
    }

    Result<void> push(std::span<const std::uint8_t> bytes) {
        detail::ErrorGuard guard;
        if (wp_audio_stream_push(handle_, bytes.data(), bytes.size(), guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        return Result<void>::ok();
    }

    Result<AudioTranscription> finish() {
        wp_owned_str_t out{};
        detail::ErrorGuard guard;
        if (wp_audio_stream_finish(handle_, &out, guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        return parse_transcription(detail::take_owned_str(out));
    }

    Result<std::string> finish_json() {
        wp_owned_str_t out{};
        detail::ErrorGuard guard;
        if (wp_audio_stream_finish(handle_, &out, guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        return detail::take_owned_str(out);
    }

    Result<void> cancel() {
        detail::ErrorGuard guard;
        if (wp_audio_stream_cancel(handle_, guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        return Result<void>::ok();
    }

    [[nodiscard]] wp_audio_stream_t *raw() const noexcept { return handle_; }

    void reset() noexcept {
        if (handle_ != nullptr) {
            wp_audio_stream_destroy(handle_);
            handle_ = nullptr;
        }
    }

private:
    static AudioTranscription parse_transcription(std::string raw_json) {
        AudioTranscription tr;
        tr.raw_json = std::move(raw_json);
        if (auto doc = detail::parse_json(tr.raw_json); doc.has_value() && doc->is_object()) {
            tr.text = detail::str_field(*doc, {"text", "transcript"});
        }
        return tr;
    }

    wp_audio_stream_t *handle_ = nullptr;
};

class Audio {
public:
    explicit Audio(wp_client_t *handle) noexcept : handle_(handle) {}

    static Result<AudioInspection> inspect(
        std::span<const std::uint8_t> audio_bytes,
        std::string_view filename = {},
        wp_audio_format_t format_hint = WP_AUDIO_UNKNOWN,
        std::uint32_t sample_rate_hz = 0,
        std::uint16_t channels = 0
    ) {
        wp_owned_str_t out{};
        detail::ErrorGuard guard;
        if (wp_audio_inspect(
                audio_bytes.data(), audio_bytes.size(), detail::to_view(filename),
                format_hint, sample_rate_hz, channels, &out, guard.ptr()
            ) != WP_OK) {
            return guard.to_error();
        }
        AudioInspection ins;
        ins.raw_json = detail::take_owned_str(out);
        if (auto doc = detail::parse_json(ins.raw_json); doc.has_value() && doc->is_object()) {
            ins.format = detail::str_field(*doc, {"format"});
            ins.size_bytes = static_cast<std::uint64_t>(detail::i64_field(*doc, "size_bytes").value_or(0));
            if (auto sr = detail::i64_field(*doc, "sample_rate_hz")) {
                ins.sample_rate_hz = static_cast<std::uint32_t>(*sr);
            }
            if (auto ch = detail::i64_field(*doc, "channels")) {
                ins.channels = static_cast<std::uint16_t>(*ch);
            }
            if (auto sw = detail::i64_field(*doc, "sample_width")) {
                ins.sample_width = static_cast<std::uint16_t>(*sw);
            }
            ins.duration_seconds = detail::f64_field(*doc, "duration_seconds");
        }
        return ins;
    }

    Result<AudioInspection> validate(
        std::span<const std::uint8_t> audio_bytes,
        std::string_view filename = {},
        wp_audio_format_t format_hint = WP_AUDIO_UNKNOWN,
        std::uint32_t sample_rate_hz = 0,
        std::uint16_t channels = 0
    ) const {
        wp_owned_str_t out{};
        detail::ErrorGuard guard;
        if (wp_audio_validate(
                handle_, audio_bytes.data(), audio_bytes.size(), detail::to_view(filename),
                format_hint, sample_rate_hz, channels, &out, guard.ptr()
            ) != WP_OK) {
            return guard.to_error();
        }
        AudioInspection ins;
        ins.raw_json = detail::take_owned_str(out);
        if (auto doc = detail::parse_json(ins.raw_json); doc.has_value() && doc->is_object()) {
            ins.format = detail::str_field(*doc, {"format"});
            ins.size_bytes = static_cast<std::uint64_t>(detail::i64_field(*doc, "size_bytes").value_or(0));
            if (auto sr = detail::i64_field(*doc, "sample_rate_hz")) {
                ins.sample_rate_hz = static_cast<std::uint32_t>(*sr);
            }
            if (auto ch = detail::i64_field(*doc, "channels")) {
                ins.channels = static_cast<std::uint16_t>(*ch);
            }
            if (auto sw = detail::i64_field(*doc, "sample_width")) {
                ins.sample_width = static_cast<std::uint16_t>(*sw);
            }
            ins.duration_seconds = detail::f64_field(*doc, "duration_seconds");
        }
        return ins;
    }

    Result<std::string> limits_json() const {
        wp_owned_str_t out{};
        detail::ErrorGuard guard;
        if (wp_audio_limits(handle_, &out, guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        return detail::take_owned_str(out);
    }

    Result<AudioLimits> limits() const {
        auto json_res = limits_json();
        if (!json_res.has_value()) {
            return json_res.error();
        }
        AudioLimits lim;
        lim.raw_json = std::move(json_res).value();
        if (auto doc = detail::parse_json(lim.raw_json); doc.has_value() && doc->is_object()) {
            lim.provider = detail::str_field(*doc, {"provider"});
            lim.default_sample_rate = static_cast<std::uint32_t>(
                detail::i64_field(*doc, "default_sample_rate").value_or(0)
            );
            lim.default_channels = static_cast<std::uint16_t>(
                detail::i64_field(*doc, "default_channels").value_or(0)
            );
            if (auto v = detail::i64_field(*doc, "max_bytes")) lim.max_bytes = static_cast<std::uint64_t>(*v);
            if (auto v = detail::i64_field(*doc, "max_buffer_bytes")) lim.max_buffer_bytes = static_cast<std::uint64_t>(*v);
            lim.max_duration_seconds = detail::f64_field(*doc, "max_duration_seconds");
            lim.max_utterance_seconds = detail::f64_field(*doc, "max_utterance_seconds");
            if (auto v = detail::i64_field(*doc, "session_ttl_ms")) lim.session_ttl_ms = static_cast<std::uint64_t>(*v);
            lim.silence_timeout_seconds = detail::f64_field(*doc, "silence_timeout_seconds");
            if (auto v = detail::i64_field(*doc, "max_concurrent_sessions")) lim.max_concurrent_sessions = static_cast<std::uint32_t>(*v);
            lim.supports_language_hint = detail::bool_field(*doc, "supports_language_hint", false);
            lim.supports_auto_language = detail::bool_field(*doc, "supports_auto_language", false);
            lim.supports_live_stream = detail::bool_field(*doc, "supports_live_stream", false);
            lim.supports_partial_transcript = detail::bool_field(*doc, "supports_partial_transcript", false);
            lim.supports_final_transcript = detail::bool_field(*doc, "supports_final_transcript", false);
            lim.supports_conversation_context = detail::bool_field(*doc, "supports_conversation_context", false);
            lim.supports_audio_context_prompt = detail::bool_field(*doc, "supports_audio_context_prompt", false);
            lim.requires_resampling = detail::bool_field(*doc, "requires_resampling", false);
            if (const auto *fmts = doc->get("supported_formats")) {
                if (const auto *arr = fmts->as_array()) {
                    for (const auto &el : *arr) {
                        if (auto s = el.as_str()) lim.supported_formats.emplace_back(*s);
                    }
                }
            }
        }
        return lim;
    }

    Result<AudioStream> open_stream(
        const wp_audio_config_t *cfg = nullptr,
        wp_audio_event_fn on_event = nullptr,
        void *user_data = nullptr,
        const CancelToken *cancel = nullptr
    ) const {
        wp_audio_stream_t *raw = nullptr;
        detail::ErrorGuard guard;
        if (wp_audio_open_stream(
                handle_, cfg, on_event, user_data, cancel ? cancel->raw() : nullptr, &raw, guard.ptr()
            ) != WP_OK) {
            return guard.to_error();
        }
        return AudioStream(raw);
    }

    Result<std::string> transcribe_json(
        std::span<const std::uint8_t> audio_bytes,
        const wp_audio_config_t *cfg = nullptr,
        const CancelToken *cancel = nullptr
    ) const {
        wp_owned_str_t out{};
        detail::ErrorGuard guard;
        if (wp_audio_transcribe(
                handle_, audio_bytes.data(), audio_bytes.size(), cfg,
                cancel ? cancel->raw() : nullptr, &out, guard.ptr()
            ) != WP_OK) {
            return guard.to_error();
        }
        return detail::take_owned_str(out);
    }

    Result<AudioTranscription> transcribe(
        std::span<const std::uint8_t> audio_bytes,
        const wp_audio_config_t *cfg = nullptr,
        const CancelToken *cancel = nullptr
    ) const {
        auto json_res = transcribe_json(audio_bytes, cfg, cancel);
        if (!json_res.has_value()) {
            return json_res.error();
        }
        AudioTranscription tr;
        tr.raw_json = std::move(json_res).value();
        if (auto doc = detail::parse_json(tr.raw_json); doc.has_value() && doc->is_object()) {
            tr.text = detail::str_field(*doc, {"text", "transcript"});
        }
        return tr;
    }

    Result<std::string> transcribe_stream_json(
        std::span<const std::uint8_t> audio_bytes,
        const wp_audio_config_t *cfg,
        wp_audio_event_fn on_event,
        void *user_data,
        const CancelToken *cancel = nullptr
    ) const {
        wp_owned_str_t out{};
        detail::ErrorGuard guard;
        if (wp_audio_transcribe_stream(
                handle_, audio_bytes.data(), audio_bytes.size(), cfg, on_event, user_data,
                cancel ? cancel->raw() : nullptr, &out, guard.ptr()
            ) != WP_OK) {
            return guard.to_error();
        }
        return detail::take_owned_str(out);
    }

    Result<AudioTranscription> transcribe_stream(
        std::span<const std::uint8_t> audio_bytes,
        const wp_audio_config_t *cfg,
        wp_audio_event_fn on_event,
        void *user_data,
        const CancelToken *cancel = nullptr
    ) const {
        auto json_res = transcribe_stream_json(audio_bytes, cfg, on_event, user_data, cancel);
        if (!json_res.has_value()) {
            return json_res.error();
        }
        AudioTranscription tr;
        tr.raw_json = std::move(json_res).value();
        if (auto doc = detail::parse_json(tr.raw_json); doc.has_value() && doc->is_object()) {
            tr.text = detail::str_field(*doc, {"text", "transcript"});
        }
        return tr;
    }

private:
    wp_client_t *handle_;
};

/* --- Deep Research & Gemini Notebooks --- */

class Research {
public:
    explicit Research(wp_client_t *handle) noexcept : handle_(handle) {}

    Result<std::string> start(
        std::string_view prompt,
        std::string_view chat_id = {},
        std::string_view model_id = {},
        const CancelToken *cancel = nullptr
    ) const {
        wp_owned_str_t out{};
        detail::ErrorGuard guard;
        if (wp_research_start(
                handle_, detail::to_view(prompt), detail::to_view(chat_id),
                detail::to_view(model_id), cancel ? cancel->raw() : nullptr, &out, guard.ptr()
            ) != WP_OK) {
            return guard.to_error();
        }
        return detail::take_owned_str(out);
    }

    Result<std::string> approve(
        std::string_view session_id,
        std::string_view chat_id = {},
        const CancelToken *cancel = nullptr
    ) const {
        wp_owned_str_t out{};
        detail::ErrorGuard guard;
        if (wp_research_approve(
                handle_, detail::to_view(session_id), detail::to_view(chat_id),
                cancel ? cancel->raw() : nullptr, &out, guard.ptr()
            ) != WP_OK) {
            return guard.to_error();
        }
        return detail::take_owned_str(out);
    }

    Result<std::string> poll(
        std::string_view session_id,
        std::string_view chat_id = {},
        const CancelToken *cancel = nullptr
    ) const {
        wp_owned_str_t out{};
        detail::ErrorGuard guard;
        if (wp_research_poll(
                handle_, detail::to_view(session_id), detail::to_view(chat_id),
                cancel ? cancel->raw() : nullptr, &out, guard.ptr()
            ) != WP_OK) {
            return guard.to_error();
        }
        return detail::take_owned_str(out);
    }

    Result<void> cancel(std::string_view session_id) const {
        detail::ErrorGuard guard;
        if (wp_research_cancel(handle_, detail::to_view(session_id), guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        return Result<void>::ok();
    }

private:
    wp_client_t *handle_;
};

class GeminiNotebooks {
public:
    explicit GeminiNotebooks(wp_client_t *handle) noexcept : handle_(handle) {}

    Result<std::string> list(std::string_view cursor = {}, std::uint32_t limit = 0) const {
        wp_owned_str_t out{};
        detail::ErrorGuard guard;
        if (wp_projects_list_page(handle_, detail::to_view(cursor), limit, &out, guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        return detail::take_owned_str(out);
    }

    Result<std::string> get(std::string_view notebook_id) const {
        wp_owned_str_t out{};
        detail::ErrorGuard guard;
        if (wp_projects_get(handle_, detail::to_view(notebook_id), &out, guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        return detail::take_owned_str(out);
    }

    Result<std::string> chats(
        std::string_view notebook_id,
        std::string_view cursor = {},
        std::uint32_t limit = 0
    ) const {
        wp_owned_str_t out{};
        detail::ErrorGuard guard;
        if (wp_projects_list_chats(
                handle_, detail::to_view(notebook_id), limit, detail::to_view(cursor), &out, guard.ptr()
            ) != WP_OK) {
            return guard.to_error();
        }
        return detail::take_owned_str(out);
    }

private:
    wp_client_t *handle_;
};

/* --- Unified Strictly-Typed WebAIProvider<P> --- */

template <typename P = GenericProvider>
class WebAIProvider {
public:
    using provider_spec = P;

    WebAIProvider() = default;
    ~WebAIProvider() { reset(); }

    WebAIProvider(const WebAIProvider &) = delete;
    WebAIProvider &operator=(const WebAIProvider &) = delete;

    WebAIProvider(WebAIProvider &&other) noexcept
        : handle_(std::exchange(other.handle_, nullptr)),
          events_(std::move(other.events_)),
          account_id_(std::move(other.account_id_)),
          provider_name_(std::move(other.provider_name_)) {}

    WebAIProvider &operator=(WebAIProvider &&other) noexcept {
        if (this != &other) {
            reset();
            handle_ = std::exchange(other.handle_, nullptr);
            events_ = std::move(other.events_);
            account_id_ = std::move(other.account_id_);
            provider_name_ = std::move(other.provider_name_);
        }
        return *this;
    }

    static Result<WebAIProvider<P>> create(
        const Runtime &runtime,
        const Account &account,
        const wp_client_options_t *opts = nullptr
    ) {
        if constexpr (P::type != WP_PROVIDER_UNKNOWN) {
            if (account.provider() != P::type) {
                return Error::make(
                    WP_ERR_INVALID_ARG,
                    "Account provider does not match concrete WebAIProvider type",
                    P::name
                );
            }
        }
        detail::ErrorGuard guard;
        wp_client_t *client = nullptr;
        if (wp_client_create(runtime.raw(), account.raw(), opts, &client, guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        std::string pname = wp_provider_type_name(wp_client_provider(client));
        return WebAIProvider<P>(client, std::string(account.id()), std::move(pname));
    }

    Result<void> open() {
        detail::ErrorGuard guard;
        if (wp_client_open(handle_, guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        detail::publish_provider_event(event_bus_ptr(), provider_name_, account_id_, "provider.opened");
        return Result<void>::ok();
    }

    Result<void> close() {
        detail::ErrorGuard guard;
        if (wp_client_close(handle_, guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        detail::publish_provider_event(event_bus_ptr(), provider_name_, account_id_, "provider.closed");
        return Result<void>::ok();
    }

    Result<std::string> verify_account() const {
        wp_owned_str_t out{};
        detail::ErrorGuard guard;
        if (wp_account_verify(handle_, &out, guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        return detail::take_owned_str(out);
    }

    Result<Response> ask(SendOptions opts) {
        auto op_res = MessageOperation::create(handle_, opts);
        if (!op_res.has_value()) {
            return op_res.error();
        }
        auto op = std::move(op_res).value();
        auto resp = op.wait();
        if (resp.has_value()) {
            detail::publish_provider_event(
                event_bus_ptr(), provider_name_, account_id_, "response.completed",
                resp.value().conversation_id
            );
        } else {
            detail::publish_provider_event(
                event_bus_ptr(), provider_name_, account_id_, "response.failed",
                opts.chat_id, {},
                std::string("{\"message\":") + detail::json_escape(resp.error().message) + "}"
            );
        }
        return resp;
    }

    Result<Response> ask(
        std::string_view prompt,
        std::string_view chat_id = {},
        std::string_view model = {},
        std::string_view effort = {},
        wp_tool_kind_t tool = WP_TOOL_NONE,
        bool temporary = false,
        const CancelToken *cancel = nullptr
    ) {
        SendOptions opts;
        opts.chat_id.assign(chat_id);
        opts.prompt.assign(prompt);
        opts.model.assign(model);
        opts.effort.assign(effort);
        opts.tool = tool;
        opts.temporary = temporary;
        opts.cancel_token = cancel;
        return ask(std::move(opts));
    }

    template <typename EffortSetT>
    Result<Response> ask(
        std::string_view prompt,
        const ModelRef<EffortSetT> &model_ref,
        std::string_view chat_id = {},
        bool temporary = false,
        const CancelToken *cancel = nullptr
    ) {
        SendOptions opts;
        opts.chat_id.assign(chat_id);
        opts.prompt.assign(prompt);
        opts.with_model(model_ref);
        opts.temporary = temporary;
        opts.cancel_token = cancel;
        return ask(std::move(opts));
    }

    Result<Response> ask(
        std::string_view prompt,
        const EffortRef &effort_ref
    ) {
        SendOptions opts;
        opts.prompt.assign(prompt);
        opts.with_effort(effort_ref);
        return ask(std::move(opts));
    }

    Result<Response> ask(
        std::string_view prompt,
        std::string_view chat_id,
        const EffortRef &effort_ref,
        bool temporary = false,
        const CancelToken *cancel = nullptr
    ) {
        SendOptions opts;
        opts.chat_id.assign(chat_id);
        opts.prompt.assign(prompt);
        opts.with_effort(effort_ref);
        opts.temporary = temporary;
        opts.cancel_token = cancel;
        return ask(std::move(opts));
    }

    [[nodiscard]] ChatsCollection<P> chats() noexcept {
        return ChatsCollection<P>(handle_, event_bus_ptr(), provider_name_, account_id_);
    }

    [[nodiscard]] ProjectsCollection<P> projects() noexcept {
        return ProjectsCollection<P>(handle_, event_bus_ptr(), provider_name_, account_id_);
    }

    [[nodiscard]] ModelCatalog models() const noexcept { return ModelCatalog(handle_); }
    [[nodiscard]] Audio audio() const noexcept { return Audio(handle_); }

    [[nodiscard]] Research research() const noexcept
        requires (P::supports_deep_research)
    {
        return Research(handle_);
    }

    [[nodiscard]] GeminiNotebooks notebooks() const noexcept
        requires (P::supports_notebooks)
    {
        return GeminiNotebooks(handle_);
    }

    [[nodiscard]] EventBus &events() {
        if (!events_) {
            events_ = std::make_unique<EventBus>(ErrorPolicy::Isolate);
        }
        return *events_;
    }

    [[nodiscard]] wp_lifecycle_state_t lifecycle_state() const noexcept {
        return handle_ != nullptr ? wp_client_lifecycle_state(handle_) : WP_LIFECYCLE_CLOSED;
    }

    [[nodiscard]] wp_provider_type_t provider_type() const noexcept {
        return handle_ != nullptr ? wp_client_provider(handle_) : P::type;
    }

    [[nodiscard]] wp_capability_mask_t capabilities() const noexcept {
        return handle_ != nullptr ? wp_client_capabilities(handle_) : 0;
    }

    [[nodiscard]] bool has_capability(wp_capability_t cap) const noexcept {
        return handle_ != nullptr && wp_client_has_capability(handle_, cap) != 0;
    }

    [[nodiscard]] wp_client_t *raw() const noexcept { return handle_; }

    void reset() noexcept {
        if (handle_ != nullptr) {
            wp_client_destroy(handle_);
            handle_ = nullptr;
        }
    }

private:
    WebAIProvider(wp_client_t *handle, std::string account_id, std::string provider_name)
        : handle_(handle),
          events_(std::make_unique<EventBus>(ErrorPolicy::Isolate)),
          account_id_(std::move(account_id)),
          provider_name_(std::move(provider_name)) {}

    [[nodiscard]] EventBus *event_bus_ptr() noexcept {
        if (!events_) {
            events_ = std::make_unique<EventBus>(ErrorPolicy::Isolate);
        }
        return events_.get();
    }

    wp_client_t *handle_ = nullptr;
    std::unique_ptr<EventBus> events_;
    std::string account_id_;
    std::string provider_name_;
};

/* --- Frame Decoders, Transport, WebSocket & Sentinel --- */

class SseDecoder {
public:
    SseDecoder() = default;
    ~SseDecoder() { reset(); }

    SseDecoder(const SseDecoder &) = delete;
    SseDecoder &operator=(const SseDecoder &) = delete;

    SseDecoder(SseDecoder &&other) noexcept : handle_(std::exchange(other.handle_, nullptr)) {}
    SseDecoder &operator=(SseDecoder &&other) noexcept {
        if (this != &other) {
            reset();
            handle_ = std::exchange(other.handle_, nullptr);
        }
        return *this;
    }

    static Result<SseDecoder> create(
        const wp_sse_config_t *cfg = nullptr,
        const wp_allocator_t *allocator = nullptr
    ) {
        detail::ErrorGuard guard;
        wp_sse_decoder_t *dec = nullptr;
        if (wp_sse_decoder_create(cfg, allocator, &dec, guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        return SseDecoder(dec);
    }

    template <typename Callback>
    Result<void> feed(std::span<const std::uint8_t> chunk, bool final_chunk, Callback &&cb) {
        struct Trampoline {
            Callback &fn;
            static int call(const wp_sse_frame_t *frame, void *userdata) {
                auto *self = static_cast<Trampoline *>(userdata);
                SseFrame out;
                out.data.assign(frame->data.data, frame->data.len);
                out.event.assign(frame->event.data, frame->event.len);
                if (frame->has_id && frame->id.data) {
                    out.has_id = true;
                    out.id.assign(frame->id.data, frame->id.len);
                }
                out.has_retry = frame->has_retry != 0;
                out.retry_ms = frame->retry_ms;
                return self->fn(out) ? 0 : 1;
            }
        } tramp{cb};

        detail::ErrorGuard guard;
        if (wp_sse_decoder_feed(
                handle_,
                detail::to_bytes(chunk),
                final_chunk ? 1 : 0,
                &Trampoline::call,
                &tramp,
                guard.ptr()
            ) != WP_OK) {
            return guard.to_error();
        }
        return Result<void>::ok();
    }

    void reset() noexcept {
        if (handle_ != nullptr) {
            wp_sse_decoder_destroy(handle_);
            handle_ = nullptr;
        }
    }

private:
    explicit SseDecoder(wp_sse_decoder_t *handle) noexcept : handle_(handle) {}
    wp_sse_decoder_t *handle_ = nullptr;
};

class JspbDecoder {
public:
    JspbDecoder() = default;
    ~JspbDecoder() { reset(); }

    JspbDecoder(const JspbDecoder &) = delete;
    JspbDecoder &operator=(const JspbDecoder &) = delete;

    JspbDecoder(JspbDecoder &&other) noexcept : handle_(std::exchange(other.handle_, nullptr)) {}
    JspbDecoder &operator=(JspbDecoder &&other) noexcept {
        if (this != &other) {
            reset();
            handle_ = std::exchange(other.handle_, nullptr);
        }
        return *this;
    }

    static Result<JspbDecoder> create(
        const wp_jspb_config_t *cfg = nullptr,
        const wp_allocator_t *allocator = nullptr
    ) {
        detail::ErrorGuard guard;
        wp_jspb_decoder_t *dec = nullptr;
        if (wp_jspb_decoder_create(cfg, allocator, &dec, guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        return JspbDecoder(dec);
    }

    template <typename Callback>
    Result<void> feed(std::span<const std::uint8_t> chunk, bool final_chunk, Callback &&cb) {
        struct Trampoline {
            Callback &fn;
            static int call(wp_str_view_t payload, void *userdata) {
                auto *self = static_cast<Trampoline *>(userdata);
                std::string_view sv(payload.data ? payload.data : "", payload.len);
                return self->fn(sv) ? 0 : 1;
            }
        } tramp{cb};

        detail::ErrorGuard guard;
        if (wp_jspb_decoder_feed(
                handle_,
                detail::to_bytes(chunk),
                final_chunk ? 1 : 0,
                &Trampoline::call,
                &tramp,
                guard.ptr()
            ) != WP_OK) {
            return guard.to_error();
        }
        return Result<void>::ok();
    }

    void reset() noexcept {
        if (handle_ != nullptr) {
            wp_jspb_decoder_destroy(handle_);
            handle_ = nullptr;
        }
    }

private:
    explicit JspbDecoder(wp_jspb_decoder_t *handle) noexcept : handle_(handle) {}
    wp_jspb_decoder_t *handle_ = nullptr;
};

struct HttpResponse {
    wp_http_response_t raw{};

    HttpResponse() { raw.struct_size = sizeof(wp_http_response_t); }
    ~HttpResponse() { wp_http_response_free(&raw); }

    HttpResponse(const HttpResponse &) = delete;
    HttpResponse &operator=(const HttpResponse &) = delete;

    HttpResponse(HttpResponse &&other) noexcept : raw(other.raw) {
        other.raw = {};
        other.raw.struct_size = sizeof(wp_http_response_t);
    }
    HttpResponse &operator=(HttpResponse &&other) noexcept {
        if (this != &other) {
            wp_http_response_free(&raw);
            raw = other.raw;
            other.raw = {};
            other.raw.struct_size = sizeof(wp_http_response_t);
        }
        return *this;
    }

    [[nodiscard]] std::uint32_t status_code() const noexcept { return raw.status_code; }
    [[nodiscard]] std::span<const std::uint8_t> body_bytes() const noexcept {
        return {raw.body.data, raw.body.len};
    }
    [[nodiscard]] std::string_view text() const noexcept {
        if (raw.body.data == nullptr || raw.body.len == 0) return {};
        return std::string_view(reinterpret_cast<const char *>(raw.body.data), raw.body.len);
    }
    [[nodiscard]] std::string_view header(std::string_view name) const noexcept {
        wp_str_view_t v = wp_http_response_header(&raw, detail::to_view(name));
        return v.data ? std::string_view(v.data, v.len) : std::string_view{};
    }
};

class Transport {
public:
    Transport() = default;
    ~Transport() { reset(); }

    Transport(const Transport &) = delete;
    Transport &operator=(const Transport &) = delete;

    Transport(Transport &&other) noexcept : handle_(std::exchange(other.handle_, nullptr)) {}
    Transport &operator=(Transport &&other) noexcept {
        if (this != &other) {
            reset();
            handle_ = std::exchange(other.handle_, nullptr);
        }
        return *this;
    }

    static Result<Transport> create(
        const Runtime &runtime,
        std::string_view origin,
        const wp_transport_config_t *cfg = nullptr,
        const wp_transport_vtable_t *custom_vtable = nullptr
    ) {
        detail::ErrorGuard guard;
        wp_transport_t *tp = nullptr;
        if (wp_transport_create(runtime.raw(), detail::to_view(origin), cfg, custom_vtable, &tp, guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        return Transport(tp);
    }

    Result<HttpResponse> send(
        std::string_view method,
        std::string_view url,
        const std::vector<std::pair<std::string_view, std::string_view>> &headers = {},
        const std::vector<std::pair<std::string_view, std::string_view>> &cookies = {},
        std::span<const std::uint8_t> body = {},
        const CancelToken *cancel = nullptr,
        bool check_status = true,
        wp_timing_snapshot_t *out_timing = nullptr
    ) {
        std::vector<wp_kv_t> hkvs;
        hkvs.reserve(headers.size());
        for (const auto &p : headers) hkvs.push_back({detail::to_view(p.first), detail::to_view(p.second)});

        std::vector<wp_kv_t> ckvs;
        ckvs.reserve(cookies.size());
        for (const auto &p : cookies) ckvs.push_back({detail::to_view(p.first), detail::to_view(p.second)});

        wp_http_request_t req{};
        wp_http_request_init(&req);
        req.method = detail::to_view(method);
        req.url = detail::to_view(url);
        req.headers = wp_kv_list_t{hkvs.empty() ? nullptr : hkvs.data(), hkvs.size()};
        req.cookies = wp_kv_list_t{ckvs.empty() ? nullptr : ckvs.data(), ckvs.size()};
        req.body = detail::to_bytes(body);
        req.check_status = check_status ? 1 : 0;

        HttpResponse resp;
        detail::ErrorGuard guard;
        if (wp_transport_send(handle_, &req, cancel ? cancel->raw() : nullptr, &resp.raw, out_timing, guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        return resp;
    }

    template <typename ChunkCb>
    Result<void> stream(
        std::string_view method,
        std::string_view url,
        ChunkCb &&on_chunk,
        const std::vector<std::pair<std::string_view, std::string_view>> &headers = {},
        std::span<const std::uint8_t> body = {},
        const CancelToken *cancel = nullptr,
        bool check_status = true,
        wp_timing_snapshot_t *out_timing = nullptr
    ) {
        std::vector<wp_kv_t> hkvs;
        hkvs.reserve(headers.size());
        for (const auto &p : headers) hkvs.push_back({detail::to_view(p.first), detail::to_view(p.second)});

        wp_http_request_t req{};
        wp_http_request_init(&req);
        req.method = detail::to_view(method);
        req.url = detail::to_view(url);
        req.headers = wp_kv_list_t{hkvs.empty() ? nullptr : hkvs.data(), hkvs.size()};
        req.body = detail::to_bytes(body);
        req.check_status = check_status ? 1 : 0;

        struct Trampoline {
            ChunkCb &fn;
            static int on_bytes(wp_bytes_view_t bytes, void *ud) {
                auto *self = static_cast<Trampoline *>(ud);
                return self->fn(std::span<const std::uint8_t>(bytes.data, bytes.len)) ? 0 : 1;
            }
        } tramp{on_chunk};

        detail::ErrorGuard guard;
        if (wp_transport_stream(
                handle_,
                &req,
                cancel ? cancel->raw() : nullptr,
                nullptr,
                &Trampoline::on_bytes,
                &tramp,
                out_timing,
                guard.ptr()
            ) != WP_OK) {
            return guard.to_error();
        }
        return Result<void>::ok();
    }

    [[nodiscard]] wp_transport_t *raw() const noexcept { return handle_; }

    void reset() noexcept {
        if (handle_ != nullptr) {
            wp_transport_destroy(handle_);
            handle_ = nullptr;
        }
    }

private:
    explicit Transport(wp_transport_t *handle) noexcept : handle_(handle) {}
    wp_transport_t *handle_ = nullptr;
};

class WebSocket {
public:
    WebSocket() = default;
    ~WebSocket() { reset(); }

    WebSocket(const WebSocket &) = delete;
    WebSocket &operator=(const WebSocket &) = delete;

    WebSocket(WebSocket &&other) noexcept : handle_(std::exchange(other.handle_, nullptr)) {}
    WebSocket &operator=(WebSocket &&other) noexcept {
        if (this != &other) {
            reset();
            handle_ = std::exchange(other.handle_, nullptr);
        }
        return *this;
    }

    static Result<WebSocket> connect(
        const Runtime &runtime,
        std::string_view url,
        const wp_transport_config_t *cfg = nullptr,
        const std::vector<std::pair<std::string_view, std::string_view>> &headers = {},
        const CancelToken *cancel = nullptr
    ) {
        std::vector<wp_kv_t> hkvs;
        hkvs.reserve(headers.size());
        for (const auto &p : headers) hkvs.push_back({detail::to_view(p.first), detail::to_view(p.second)});
        wp_kv_list_t hlist{hkvs.empty() ? nullptr : hkvs.data(), hkvs.size()};

        detail::ErrorGuard guard;
        wp_ws_t *ws = nullptr;
        if (wp_ws_connect(runtime.raw(), detail::to_view(url), hlist, cfg, cancel ? cancel->raw() : nullptr, &ws, guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        return WebSocket(ws);
    }

    Result<void> send_text(std::string_view text) {
        detail::ErrorGuard guard;
        wp_bytes_view_t view{
            text.empty() ? nullptr : reinterpret_cast<const std::uint8_t *>(text.data()),
            text.size(),
        };
        if (wp_ws_send(handle_, view, WP_WS_TEXT, guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        return Result<void>::ok();
    }

    Result<void> send_binary(std::span<const std::uint8_t> bytes) {
        detail::ErrorGuard guard;
        if (wp_ws_send(handle_, detail::to_bytes(bytes), WP_WS_BINARY, guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        return Result<void>::ok();
    }

    Result<std::pair<std::vector<std::uint8_t>, std::uint32_t>> recv(
        std::uint32_t timeout_ms = 5000,
        const CancelToken *cancel = nullptr
    ) {
        wp_owned_bytes_t buf{};
        std::uint32_t flags = 0;
        detail::ErrorGuard guard;
        if (wp_ws_recv(handle_, timeout_ms, cancel ? cancel->raw() : nullptr, &buf, &flags, guard.ptr()) != WP_OK) {
            wp_owned_bytes_free(&buf);
            return guard.to_error();
        }
        std::vector<std::uint8_t> out;
        if (buf.data != nullptr && buf.len > 0) {
            out.assign(buf.data, buf.data + buf.len);
        }
        wp_owned_bytes_free(&buf);
        return std::make_pair(std::move(out), flags);
    }

    Result<void> close() {
        detail::ErrorGuard guard;
        if (wp_ws_close(handle_, guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        return Result<void>::ok();
    }

    void reset() noexcept {
        if (handle_ != nullptr) {
            wp_ws_destroy(handle_);
            handle_ = nullptr;
        }
    }

private:
    explicit WebSocket(wp_ws_t *handle) noexcept : handle_(handle) {}
    wp_ws_t *handle_ = nullptr;
};

class SentinelRuntime {
public:
    SentinelRuntime() = default;
    ~SentinelRuntime() { reset(); }

    SentinelRuntime(const SentinelRuntime &) = delete;
    SentinelRuntime &operator=(const SentinelRuntime &) = delete;
    SentinelRuntime(SentinelRuntime &&o) noexcept : handle_(std::exchange(o.handle_, nullptr)) {}
    SentinelRuntime &operator=(SentinelRuntime &&o) noexcept {
        if (this != &o) {
            reset();
            handle_ = std::exchange(o.handle_, nullptr);
        }
        return *this;
    }

    static Result<SentinelRuntime> create() {
        detail::ErrorGuard guard;
        wp_sentinel_runtime_t *rt = nullptr;
        if (wp_sentinel_runtime_create(&rt, guard.ptr()) != WP_OK) {
            return guard.to_error();
        }
        return SentinelRuntime(rt);
    }

    Result<std::string> build_requirement_token(
        std::string_view persona = {},
        std::string_view flow = {},
        std::string_view user_agent = {}
    ) {
        wp_owned_str_t out{};
        detail::ErrorGuard guard;
        if (wp_sentinel_runtime_build_requirement_token(
                handle_, detail::to_view(persona), detail::to_view(flow),
                detail::to_view(user_agent), &out, guard.ptr()
            ) != WP_OK) {
            return guard.to_error();
        }
        return detail::take_owned_str(out);
    }

    Result<std::string> solve_challenge(
        std::string_view req_json,
        std::string_view user_agent = {},
        std::string_view cached_token = {}
    ) {
        wp_owned_str_t out{};
        detail::ErrorGuard guard;
        if (wp_sentinel_runtime_solve_challenge(
                handle_, detail::to_view(req_json), detail::to_view(user_agent),
                detail::to_view(cached_token), &out, guard.ptr()
            ) != WP_OK) {
            return guard.to_error();
        }
        return detail::take_owned_str(out);
    }

    Result<std::string> prepare_turn(
        wp_transport_t *transport,
        std::string_view base_url,
        std::string_view headers_json = {},
        std::string_view flow = {},
        std::string_view cached_token = {},
        bool force_refresh = false,
        const CancelToken *cancel = nullptr
    ) {
        wp_owned_str_t out{};
        detail::ErrorGuard guard;
        if (wp_sentinel_runtime_prepare_turn(
                handle_, transport, detail::to_view(base_url), detail::to_view(headers_json),
                detail::to_view(flow), detail::to_view(cached_token), force_refresh ? 1 : 0,
                cancel ? cancel->raw() : nullptr, &out, guard.ptr()
            ) != WP_OK) {
            return guard.to_error();
        }
        return detail::take_owned_str(out);
    }

    Result<void> clear() {
        if (wp_sentinel_runtime_clear(handle_) != WP_OK) {
            return Error::make(WP_ERR_INVALID_ARG, "Invalid sentinel runtime handle");
        }
        return Result<void>::ok();
    }

    [[nodiscard]] wp_sentinel_runtime_t *raw() const noexcept { return handle_; }

    void reset() noexcept {
        if (handle_ != nullptr) {
            wp_sentinel_runtime_destroy(handle_);
            handle_ = nullptr;
        }
    }

private:
    explicit SentinelRuntime(wp_sentinel_runtime_t *handle) noexcept : handle_(handle) {}
    wp_sentinel_runtime_t *handle_ = nullptr;
};

}  // namespace wp

#include "providers/chatgpt.hpp"
#include "providers/claude.hpp"
#include "providers/gemini.hpp"
#include "providers/grok.hpp"

#endif /* WEBAIPROVIDER_WEBAIPROVIDER_HPP */
