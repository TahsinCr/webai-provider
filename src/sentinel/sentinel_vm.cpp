#include "sentinel/sentinel_vm.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>
#include <iomanip>
#include <limits>
#include <random>
#include <regex>
#include <sstream>
#include <stdexcept>

#include "error.hpp"
#include "json/json.hpp"
#include "providers/common.hpp"
#include "sentinel.h"

namespace wp::core::sentinel {

namespace {

constexpr std::size_t kMaxVmRegexLength = 256;
constexpr std::size_t kMaxVmRegexText = 65536;

struct JsTypeError : public std::runtime_error {
    using std::runtime_error::runtime_error;
};

struct VmRejection : public std::runtime_error {
    using std::runtime_error::runtime_error;
};

double random_unit() {
    thread_local std::mt19937_64 rng{std::random_device{}()};
    std::uniform_real_distribution<double> dist(0.0, 1.0);
    return dist(rng);
}

std::size_t random_index(std::size_t bound) {
    if (bound <= 1) return 0;
    thread_local std::mt19937_64 rng{std::random_device{}()};
    std::uniform_int_distribution<std::size_t> dist(0, bound - 1);
    return dist(rng);
}

std::int64_t current_epoch_ms_rounded() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

double current_epoch_ms_exact() {
    using namespace std::chrono;
    const auto us = duration_cast<microseconds>(system_clock::now().time_since_epoch()).count();
    return std::round(static_cast<double>(us)) / 1000.0;
}

double round_3(double v) {
    return std::round(v * 1000.0) / 1000.0;
}

bool is_whole_num(double v) noexcept {
    return std::isfinite(v) && std::trunc(v) == v &&
           v >= static_cast<double>(std::numeric_limits<std::int64_t>::min() / 2) &&
           v <= static_cast<double>(std::numeric_limits<std::int64_t>::max() / 2);
}

bool is_truthy(const JsVal &val) {
    if (val.is_undefined() || val.is_null()) return false;
    if (val.is_bool()) return std::get<bool>(val.v);
    if (val.is_num()) {
        double d = std::get<double>(val.v);
        return d != 0.0 && !std::isnan(d);
    }
    if (val.is_str()) return !std::get<std::string>(val.v).empty();
    return true;
}

// Convert UTF-8 string into Latin-1 byte string matching JS btoa rules (codepoints <= 0xFF)
bool utf8_to_latin1(std::string_view utf8, std::string &out, wp_error_t *err) {
    out.clear();
    out.reserve(utf8.size());
    std::size_t i = 0;
    while (i < utf8.size()) {
        const auto b0 = static_cast<std::uint8_t>(utf8[i]);
        if (b0 < 0x80U) {
            out.push_back(static_cast<char>(b0));
            ++i;
            continue;
        }
        if ((b0 & 0xE0U) == 0xC0U && i + 1 < utf8.size()) {
            const auto b1 = static_cast<std::uint8_t>(utf8[i + 1]);
            if ((b1 & 0xC0U) == 0x80U) {
                std::uint32_t cp =
                    ((static_cast<std::uint32_t>(b0 & 0x1FU) << 6) |
                     static_cast<std::uint32_t>(b1 & 0x3FU));
                if (cp >= 0x80U && cp <= 0xFFU) {
                    out.push_back(static_cast<char>(cp));
                    i += 2;
                    continue;
                }
            }
        }
        wp::core::set_error(
            err, WP_ERR_COMPATIBILITY, "btoa input out of Latin-1 range", "chatgpt"
        );
        return false;
    }
    return true;
}

std::string latin1_to_utf8(std::string_view latin1) {
    std::string out;
    out.reserve(latin1.size() * 2);
    for (unsigned char c : latin1) {
        if (c < 0x80U) {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back(static_cast<char>(0xC0U | (c >> 6)));
            out.push_back(static_cast<char>(0x80U | (c & 0x3FU)));
        }
    }
    return out;
}

bool decode_utf8_to_codepoints(
    std::string_view s, std::vector<std::uint32_t> &cps, wp_error_t *err
) {
    cps.clear();
    cps.reserve(s.size());
    std::size_t i = 0;
    while (i < s.size()) {
        const auto b0 = static_cast<std::uint8_t>(s[i]);
        if (b0 < 0x80U) {
            cps.push_back(b0);
            ++i;
        } else if ((b0 & 0xE0U) == 0xC0U && i + 1 < s.size()) {
            const auto b1 = static_cast<std::uint8_t>(s[i + 1]);
            if ((b1 & 0xC0U) != 0x80U) {
                wp::core::set_error(err, WP_ERR_COMPATIBILITY, "Invalid UTF-8", "chatgpt");
                return false;
            }
            std::uint32_t cp =
                (static_cast<std::uint32_t>(b0 & 0x1FU) << 6) | (b1 & 0x3FU);
            cps.push_back(cp);
            i += 2;
        } else if ((b0 & 0xF0U) == 0xE0U && i + 2 < s.size()) {
            const auto b1 = static_cast<std::uint8_t>(s[i + 1]);
            const auto b2 = static_cast<std::uint8_t>(s[i + 2]);
            if ((b1 & 0xC0U) != 0x80U || (b2 & 0xC0U) != 0x80U) {
                wp::core::set_error(err, WP_ERR_COMPATIBILITY, "Invalid UTF-8", "chatgpt");
                return false;
            }
            std::uint32_t cp =
                (static_cast<std::uint32_t>(b0 & 0x0FU) << 12) |
                (static_cast<std::uint32_t>(b1 & 0x3FU) << 6) |
                (b2 & 0x3FU);
            cps.push_back(cp);
            i += 3;
        } else if ((b0 & 0xF8U) == 0xF0U && i + 3 < s.size()) {
            const auto b1 = static_cast<std::uint8_t>(s[i + 1]);
            const auto b2 = static_cast<std::uint8_t>(s[i + 2]);
            const auto b3 = static_cast<std::uint8_t>(s[i + 3]);
            if ((b1 & 0xC0U) != 0x80U || (b2 & 0xC0U) != 0x80U || (b3 & 0xC0U) != 0x80U) {
                wp::core::set_error(err, WP_ERR_COMPATIBILITY, "Invalid UTF-8", "chatgpt");
                return false;
            }
            std::uint32_t cp =
                (static_cast<std::uint32_t>(b0 & 0x07U) << 18) |
                (static_cast<std::uint32_t>(b1 & 0x3FU) << 12) |
                (static_cast<std::uint32_t>(b2 & 0x3FU) << 6) |
                (b3 & 0x3FU);
            cps.push_back(cp);
            i += 4;
        } else {
            wp::core::set_error(err, WP_ERR_COMPATIBILITY, "Invalid UTF-8", "chatgpt");
            return false;
        }
    }
    return true;
}

std::string encode_codepoints_to_utf8(const std::vector<std::uint32_t> &cps) {
    std::string out;
    out.reserve(cps.size());
    for (std::uint32_t cp : cps) {
        if (cp < 0x80U) {
            out.push_back(static_cast<char>(cp));
        } else if (cp < 0x800U) {
            out.push_back(static_cast<char>(0xC0U | (cp >> 6)));
            out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
        } else if (cp < 0x10000U) {
            out.push_back(static_cast<char>(0xE0U | (cp >> 12)));
            out.push_back(static_cast<char>(0x80U | ((cp >> 6) & 0x3FU)));
            out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
        } else {
            out.push_back(static_cast<char>(0xF0U | (cp >> 18)));
            out.push_back(static_cast<char>(0x80U | ((cp >> 12) & 0x3FU)));
            out.push_back(static_cast<char>(0x80U | ((cp >> 6) & 0x3FU)));
            out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
        }
    }
    return out;
}

std::string json_escape_string(std::string_view value) {
    std::string out;
    out.reserve(value.size() + 2);
    out.push_back('"');
    for (std::size_t i = 0; i < value.size(); ++i) {
        const auto ch = static_cast<unsigned char>(value[i]);
        switch (ch) {
            case '\b': out.append("\\b"); break;
            case '\t': out.append("\\t"); break;
            case '\n': out.append("\\n"); break;
            case '\f': out.append("\\f"); break;
            case '\r': out.append("\\r"); break;
            case '"': out.append("\\\""); break;
            case '\\': out.append("\\\\"); break;
            default:
                if (ch < 0x20U) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(ch));
                    out.append(buf);
                } else {
                    out.push_back(static_cast<char>(ch));
                }
                break;
        }
    }
    out.push_back('"');
    return out;
}

JsVal yyjson_to_jsval(yyjson_val *val) {
    if (val == nullptr || yyjson_is_null(val)) return JsVal::null_val();
    if (yyjson_is_bool(val)) return JsVal(yyjson_get_bool(val));
    if (yyjson_is_sint(val)) return JsVal(static_cast<double>(yyjson_get_sint(val)));
    if (yyjson_is_uint(val)) return JsVal(static_cast<double>(yyjson_get_uint(val)));
    if (yyjson_is_real(val)) return JsVal(yyjson_get_real(val));
    if (yyjson_is_str(val)) {
        const char *s = yyjson_get_str(val);
        std::size_t len = yyjson_get_len(val);
        return JsVal(std::string(s ? s : "", len));
    }
    if (yyjson_is_arr(val)) {
        auto arr = std::make_shared<JsArray>();
        arr->reserve(yyjson_arr_size(val));
        yyjson_arr_iter iter = yyjson_arr_iter_with(val);
        yyjson_val *item = nullptr;
        while ((item = yyjson_arr_iter_next(&iter)) != nullptr) {
            arr->push_back(yyjson_to_jsval(item));
        }
        return JsVal(std::move(arr));
    }
    if (yyjson_is_obj(val)) {
        auto obj = std::make_shared<JsObject>();
        obj->entries.reserve(yyjson_obj_size(val));
        yyjson_obj_iter iter = yyjson_obj_iter_with(val);
        yyjson_val *k = nullptr;
        while ((k = yyjson_obj_iter_next(&iter)) != nullptr) {
            yyjson_val *v = yyjson_obj_iter_get_val(k);
            const char *ks = yyjson_get_str(k);
            std::size_t klen = yyjson_get_len(k);
            obj->set(std::string(ks ? ks : "", klen), yyjson_to_jsval(v));
        }
        return JsVal(std::move(obj));
    }
    return JsVal::null_val();
}

bool is_all_digits(std::string_view s) noexcept {
    if (s.empty()) return false;
    for (unsigned char c : s) {
        if (c < '0' || c > '9') return false;
    }
    return true;
}

std::optional<std::regex> compile_vm_regex(std::string_view pattern, wp_error_t *err) {
    if (pattern.size() > kMaxVmRegexLength) {
        wp::core::set_error(
            err, WP_ERR_COMPATIBILITY, "Sentinel VM regex exceeded allowed length", "chatgpt"
        );
        return std::nullopt;
    }
    // Strip escapes and character classes before checking nested quantifiers
    std::string simplified;
    simplified.reserve(pattern.size());
    bool in_class = false;
    for (std::size_t i = 0; i < pattern.size(); ++i) {
        char c = pattern[i];
        if (c == '\\' && i + 1 < pattern.size()) {
            simplified.push_back('x');
            ++i;
            continue;
        }
        if (in_class) {
            if (c == ']') {
                in_class = false;
                simplified.push_back('x');
            }
            continue;
        }
        if (c == '[') {
            in_class = true;
            continue;
        }
        simplified.push_back(c);
    }
    static const std::regex kNestedQuantifier(
        R"(\([^()]*(?:[+*]|\{\d*,?\d*\})[^()]*\)\s*(?:[+*]|\{\d*,?\d*\}))"
    );
    if (std::regex_search(simplified, kNestedQuantifier)) {
        wp::core::set_error(
            err, WP_ERR_COMPATIBILITY, "Sentinel VM regex rejected as unsafe", "chatgpt"
        );
        return std::nullopt;
    }
    try {
        return std::regex(pattern.begin(), pattern.end(), std::regex::ECMAScript);
    } catch (const std::regex_error &) {
        wp::core::set_error(
            err, WP_ERR_COMPATIBILITY, "Sentinel VM received an invalid regex pattern", "chatgpt"
        );
        return std::nullopt;
    }
}

std::string uri_encode_component(std::string_view text) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(text.size() * 3);
    for (unsigned char c : text) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(kHex[(c >> 4) & 0x0F]);
            out.push_back(kHex[c & 0x0F]);
        }
    }
    return out;
}

std::string uri_decode_component(std::string_view text) {
    auto hex_val = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '%' && i + 2 < text.size()) {
            int hi = hex_val(text[i + 1]);
            int lo = hex_val(text[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out.push_back(static_cast<char>((hi << 4) | lo));
                i += 2;
                continue;
            }
        }
        out.push_back(text[i]);
    }
    return out;
}

const std::map<std::string, int> &default_vm_opcodes() {
    static const std::map<std::string, int> kOps = {
        {"recurse", 0},
        {"xor", 1},
        {"load_imm", 2},
        {"resolve", 3},
        {"reject", 4},
        {"add_or_push", 5},
        {"getprop", 6},
        {"call", 7},
        {"copy", 8},
        {"match_script", 11},
        {"load_reg_map", 12},
        {"try_call_raw", 13},
        {"json_parse", 14},
        {"json_stringify", 15},
        {"try_call", 17},
        {"atob", 18},
        {"btoa", 19},
        {"branch_eq", 20},
        {"branch_diff_gt", 21},
        {"try_subqueue", 22},
        {"branch_defined", 23},
        {"bind_method", 24},
        {"noop_25", 25},
        {"noop_26", 26},
        {"sub_or_remove", 27},
        {"noop_28", 28},
        {"lt", 29},
        {"def_subroutine", 30},
        {"mul", 33},
        {"move", 34},
        {"div", 35},
    };
    return kOps;
}

bool is_known_requirement_field(std::string_view key) noexcept {
    return key == "prepare_token" || key == "token" || key == "proofofwork" ||
           key == "turnstile" || key == "arkose" || key == "so" || key == "persona" ||
           key == "chat_requirements_token" || key == "expire_after";
}

JsVal js_getprop(const JsVal &target, const JsVal &prop, wp_error_t *err);

JsVal bind_sequence_method(const std::shared_ptr<JsArray> &seq, std::string_view name) {
    if (name == "join") {
        return JsVal::make_fn("join", [seq](const std::vector<JsVal> &args) -> JsVal {
            std::string sep = args.empty() ? "," : js_to_string(args[0]);
            std::string out;
            for (std::size_t i = 0; i < seq->size(); ++i) {
                if (i > 0) out.append(sep);
                const JsVal &item = (*seq)[i];
                if (!item.is_nullish()) out.append(js_to_string(item));
            }
            return JsVal(std::move(out));
        });
    }
    if (name == "slice") {
        return JsVal::make_fn("slice", [seq](const std::vector<JsVal> &args) -> JsVal {
            const auto len = static_cast<std::ptrdiff_t>(seq->size());
            auto clamp_idx = [len](double raw) -> std::ptrdiff_t {
                if (std::isnan(raw)) return 0;
                auto idx = static_cast<std::ptrdiff_t>(std::trunc(raw));
                if (idx < 0) idx = std::max<std::ptrdiff_t>(0, len + idx);
                return std::min(idx, len);
            };
            std::ptrdiff_t start = args.empty() ? 0 : clamp_idx(js_to_number(args[0]));
            std::ptrdiff_t end =
                (args.size() < 2 || args[1].is_nullish()) ? len : clamp_idx(js_to_number(args[1]));
            std::vector<JsVal> out;
            if (end > start) {
                out.insert(out.end(), seq->begin() + start, seq->begin() + end);
            }
            return JsVal::make_array(std::move(out));
        });
    }
    if (name == "includes") {
        return JsVal::make_fn("includes", [seq](const std::vector<JsVal> &args) -> JsVal {
            JsVal needle = args.empty() ? JsVal::undefined() : args[0];
            for (const auto &item : *seq) {
                if (js_equals(item, needle)) return JsVal(true);
            }
            return JsVal(false);
        });
    }
    if (name == "indexOf") {
        return JsVal::make_fn("indexOf", [seq](const std::vector<JsVal> &args) -> JsVal {
            JsVal needle = args.empty() ? JsVal::undefined() : args[0];
            for (std::size_t i = 0; i < seq->size(); ++i) {
                if (js_equals((*seq)[i], needle)) return JsVal(static_cast<double>(i));
            }
            return JsVal(-1);
        });
    }
    if (name == "push") {
        return JsVal::make_fn("push", [seq](const std::vector<JsVal> &args) -> JsVal {
            seq->insert(seq->end(), args.begin(), args.end());
            return JsVal(static_cast<double>(seq->size()));
        });
    }
    if (name == "pop") {
        return JsVal::make_fn("pop", [seq](const std::vector<JsVal> &) -> JsVal {
            if (seq->empty()) return JsVal::undefined();
            JsVal last = std::move(seq->back());
            seq->pop_back();
            return last;
        });
    }
    if (name == "shift") {
        return JsVal::make_fn("shift", [seq](const std::vector<JsVal> &) -> JsVal {
            if (seq->empty()) return JsVal::undefined();
            JsVal first = std::move(seq->front());
            seq->erase(seq->begin());
            return first;
        });
    }
    if (name == "map") {
        return JsVal::make_fn("map", [seq](const std::vector<JsVal> &args) -> JsVal {
            if (args.empty() || !args[0].is_fn()) throw JsTypeError("TypeError: fn is not a function");
            const auto &cb = std::get<std::shared_ptr<JsCallable>>(args[0].v);
            std::vector<JsVal> out;
            out.reserve(seq->size());
            JsVal seq_val(seq);
            for (std::size_t i = 0; i < seq->size(); ++i) {
                out.push_back(cb->fn({(*seq)[i], JsVal(static_cast<double>(i)), seq_val}));
            }
            return JsVal::make_array(std::move(out));
        });
    }
    if (name == "filter") {
        return JsVal::make_fn("filter", [seq](const std::vector<JsVal> &args) -> JsVal {
            if (args.empty() || !args[0].is_fn()) throw JsTypeError("TypeError: fn is not a function");
            const auto &cb = std::get<std::shared_ptr<JsCallable>>(args[0].v);
            std::vector<JsVal> out;
            JsVal seq_val(seq);
            for (std::size_t i = 0; i < seq->size(); ++i) {
                if (is_truthy(cb->fn({(*seq)[i], JsVal(static_cast<double>(i)), seq_val}))) {
                    out.push_back((*seq)[i]);
                }
            }
            return JsVal::make_array(std::move(out));
        });
    }
    if (name == "toString") {
        return JsVal::make_fn("toString", [seq](const std::vector<JsVal> &) -> JsVal {
            return JsVal(js_to_string(JsVal(seq)));
        });
    }
    return JsVal::undefined();
}

JsVal bind_string_method(std::string text, std::string_view name, wp_error_t *err) {
    if (name == "charCodeAt") {
        return JsVal::make_fn("charCodeAt", [text](const std::vector<JsVal> &args) -> JsVal {
            double idx_d = args.empty() ? 0.0 : js_to_number(args[0]);
            if (std::isnan(idx_d)) return JsVal(std::numeric_limits<double>::quiet_NaN());
            auto idx = static_cast<std::ptrdiff_t>(std::trunc(idx_d));
            if (idx < 0 || static_cast<std::size_t>(idx) >= text.size()) {
                return JsVal(std::numeric_limits<double>::quiet_NaN());
            }
            return JsVal(static_cast<double>(static_cast<unsigned char>(text[static_cast<std::size_t>(idx)])));
        });
    }
    if (name == "charAt") {
        return JsVal::make_fn("charAt", [text](const std::vector<JsVal> &args) -> JsVal {
            double idx_d = args.empty() ? 0.0 : js_to_number(args[0]);
            if (std::isnan(idx_d)) return JsVal(std::string());
            auto idx = static_cast<std::ptrdiff_t>(std::trunc(idx_d));
            if (idx < 0 || static_cast<std::size_t>(idx) >= text.size()) {
                return JsVal(std::string());
            }
            return JsVal(std::string(1, text[static_cast<std::size_t>(idx)]));
        });
    }
    if (name == "slice" || name == "substring") {
        return JsVal::make_fn(std::string(name), [text](const std::vector<JsVal> &args) -> JsVal {
            const auto len = static_cast<std::ptrdiff_t>(text.size());
            auto norm = [len](double raw) -> std::ptrdiff_t {
                if (std::isnan(raw)) return 0;
                auto idx = static_cast<std::ptrdiff_t>(std::trunc(raw));
                if (idx < 0) idx = std::max<std::ptrdiff_t>(0, len + idx);
                return std::min(idx, len);
            };
            std::ptrdiff_t s = args.empty() ? 0 : norm(js_to_number(args[0]));
            std::ptrdiff_t e =
                (args.size() < 2 || args[1].is_nullish()) ? len : norm(js_to_number(args[1]));
            if (e <= s) return JsVal(std::string());
            return JsVal(text.substr(static_cast<std::size_t>(s), static_cast<std::size_t>(e - s)));
        });
    }
    if (name == "split") {
        return JsVal::make_fn("split", [text](const std::vector<JsVal> &args) -> JsVal {
            std::string sep = args.empty() ? "" : js_to_string(args[0]);
            std::vector<JsVal> out;
            if (sep.empty()) {
                for (char ch : text) out.emplace_back(std::string(1, ch));
                return JsVal::make_array(std::move(out));
            }
            std::size_t start = 0;
            while (true) {
                std::size_t pos = text.find(sep, start);
                if (pos == std::string::npos) {
                    out.emplace_back(text.substr(start));
                    break;
                }
                out.emplace_back(text.substr(start, pos - start));
                start = pos + sep.size();
            }
            return JsVal::make_array(std::move(out));
        });
    }
    if (name == "indexOf") {
        return JsVal::make_fn("indexOf", [text](const std::vector<JsVal> &args) -> JsVal {
            std::string sub = args.empty() ? "" : js_to_string(args[0]);
            std::size_t pos = text.find(sub);
            return JsVal(pos == std::string::npos ? -1.0 : static_cast<double>(pos));
        });
    }
    if (name == "includes") {
        return JsVal::make_fn("includes", [text](const std::vector<JsVal> &args) -> JsVal {
            std::string sub = args.empty() ? "" : js_to_string(args[0]);
            return JsVal(text.find(sub) != std::string::npos);
        });
    }
    if (name == "toLowerCase") {
        return JsVal::make_fn("toLowerCase", [text](const std::vector<JsVal> &) -> JsVal {
            std::string out = text;
            for (char &c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            return JsVal(std::move(out));
        });
    }
    if (name == "toUpperCase") {
        return JsVal::make_fn("toUpperCase", [text](const std::vector<JsVal> &) -> JsVal {
            std::string out = text;
            for (char &c : out) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            return JsVal(std::move(out));
        });
    }
    if (name == "trim") {
        return JsVal::make_fn("trim", [text](const std::vector<JsVal> &) -> JsVal {
            std::size_t b = 0;
            while (b < text.size() && std::isspace(static_cast<unsigned char>(text[b]))) ++b;
            std::size_t e = text.size();
            while (e > b && std::isspace(static_cast<unsigned char>(text[e - 1]))) --e;
            return JsVal(text.substr(b, e - b));
        });
    }
    if (name == "replace") {
        return JsVal::make_fn("replace", [text](const std::vector<JsVal> &args) -> JsVal {
            std::string old_s = args.empty() ? "" : js_to_string(args[0]);
            std::string new_s = args.size() < 2 ? "" : js_to_string(args[1]);
            std::string out = text;
            if (!old_s.empty()) {
                std::size_t pos = out.find(old_s);
                if (pos != std::string::npos) out.replace(pos, old_s.size(), new_s);
            } else {
                out.insert(0, new_s);
            }
            return JsVal(std::move(out));
        });
    }
    if (name == "match") {
        return JsVal::make_fn("match", [text, err](const std::vector<JsVal> &args) -> JsVal {
            if (text.size() > kMaxVmRegexText) {
                throw std::runtime_error("Sentinel VM regex input exceeded allowed size");
            }
            std::string pat = args.empty() ? "" : js_to_string(args[0]);
            auto rx = compile_vm_regex(pat, err);
            if (!rx.has_value()) {
                throw std::runtime_error("Sentinel VM regex rejected");
            }
            std::smatch m;
            if (!std::regex_search(text, m, *rx)) {
                return JsVal::null_val();
            }
            std::vector<JsVal> groups;
            groups.reserve(m.size());
            for (const auto &g : m) {
                groups.emplace_back(g.matched ? JsVal(g.str()) : JsVal::undefined());
            }
            return JsVal::make_array(std::move(groups));
        });
    }
    if (name == "toString") {
        return JsVal::make_fn("toString", [text](const std::vector<JsVal> &) -> JsVal {
            return JsVal(text);
        });
    }
    return JsVal::undefined();
}

JsVal js_getprop(const JsVal &target, const JsVal &prop, wp_error_t *err) {
    if (target.is_nullish()) {
        throw JsTypeError("TypeError: Cannot read properties of " + js_to_string(target));
    }
    std::string key_str = js_to_string(prop);

    if (target.is_obj()) {
        const auto &obj = std::get<std::shared_ptr<JsObject>>(target.v);
        if (const JsVal *found = obj->get(key_str)) return *found;
        if (key_str == "toString") {
            return JsVal::make_fn("toString", [target](const std::vector<JsVal> &) -> JsVal {
                return JsVal(js_to_string(target));
            });
        }
        if (key_str == "hasOwnProperty") {
            return JsVal::make_fn("hasOwnProperty", [obj](const std::vector<JsVal> &args) -> JsVal {
                if (args.empty()) return JsVal(false);
                return JsVal(obj->has(js_to_string(args[0])));
            });
        }
        return JsVal::undefined();
    }

    if (target.is_arr()) {
        const auto &arr = std::get<std::shared_ptr<JsArray>>(target.v);
        if (key_str == "length") return JsVal(static_cast<double>(arr->size()));
        if (prop.is_num()) {
            double d = std::get<double>(prop.v);
            if (is_whole_num(d) && d >= 0 && static_cast<std::size_t>(d) < arr->size()) {
                return (*arr)[static_cast<std::size_t>(d)];
            }
        }
        if (is_all_digits(key_str)) {
            std::size_t idx = std::strtoull(key_str.c_str(), nullptr, 10);
            return idx < arr->size() ? (*arr)[idx] : JsVal::undefined();
        }
        return bind_sequence_method(arr, key_str);
    }

    if (target.is_str()) {
        const auto &s = std::get<std::string>(target.v);
        if (key_str == "length") return JsVal(static_cast<double>(s.size()));
        if (prop.is_num()) {
            double d = std::get<double>(prop.v);
            if (is_whole_num(d) && d >= 0 && static_cast<std::size_t>(d) < s.size()) {
                return JsVal(std::string(1, s[static_cast<std::size_t>(d)]));
            }
        }
        if (is_all_digits(key_str)) {
            std::size_t idx = std::strtoull(key_str.c_str(), nullptr, 10);
            return idx < s.size() ? JsVal(std::string(1, s[idx])) : JsVal::undefined();
        }
        return bind_string_method(s, key_str, err);
    }

    if (target.is_fn()) {
        const auto &fn_ptr = std::get<std::shared_ptr<JsCallable>>(target.v);
        if (key_str == "bind") {
            return JsVal::make_fn("bind", [fn_ptr](const std::vector<JsVal> &bind_args) -> JsVal {
                std::vector<JsVal> bound;
                if (bind_args.size() > 1) {
                    bound.assign(bind_args.begin() + 1, bind_args.end());
                }
                return JsVal::make_fn(fn_ptr->name, [fn_ptr, bound](const std::vector<JsVal> &call_args) {
                    std::vector<JsVal> merged = bound;
                    merged.insert(merged.end(), call_args.begin(), call_args.end());
                    return fn_ptr->fn(merged);
                });
            });
        }
        if (key_str == "name") return JsVal(fn_ptr->name);
        auto it = fn_ptr->props.find(key_str);
        if (it != fn_ptr->props.end() && it->second) return *it->second;
    }

    return JsVal::undefined();
}

}  // namespace

// -----------------------------------------------------------------------------
// JsObject
// -----------------------------------------------------------------------------

bool JsObject::has(std::string_view key) const {
    return get(key) != nullptr;
}

const JsVal *JsObject::get(std::string_view key) const {
    for (const auto &entry : entries) {
        if (entry.first == key) return &entry.second;
    }
    return nullptr;
}

JsVal *JsObject::get_mut(std::string_view key) {
    for (auto &entry : entries) {
        if (entry.first == key) return &entry.second;
    }
    return nullptr;
}

void JsObject::set(std::string key, JsVal val) {
    if (JsVal *existing = get_mut(key)) {
        *existing = std::move(val);
        return;
    }
    entries.emplace_back(std::move(key), std::move(val));
}

bool JsObject::remove(std::string_view key) {
    for (auto it = entries.begin(); it != entries.end(); ++it) {
        if (it->first == key) {
            entries.erase(it);
            return true;
        }
    }
    return false;
}

// -----------------------------------------------------------------------------
// SentinelSpec
// -----------------------------------------------------------------------------

std::vector<std::string> SentinelSpec::scripts() const {
    if (!bootstrap_url.empty() && !sdk_url.empty() && bootstrap_url != sdk_url) {
        return {bootstrap_url, sdk_url};
    }
    if (!sdk_url.empty()) return {sdk_url};
    return {};
}

const SentinelSpec &SentinelSpec::default_spec() {
    static const SentinelSpec kDefault = [] {
        SentinelSpec s;
        s.vm_opcodes = default_vm_opcodes();
        return s;
    }();
    return kDefault;
}

std::optional<SentinelSpec> SentinelSpec::from_sdk_source(
    std::string_view source,
    std::string_view sdk_url_arg,
    std::string_view bootstrap_url_arg,
    wp_error_t *err
) {
    bool has_non_ws = false;
    for (unsigned char c : source) {
        if (!std::isspace(c)) {
            has_non_ws = true;
            break;
        }
    }
    if (!has_non_ws) {
        wp::core::set_error(
            err, WP_ERR_COMPATIBILITY, "Sentinel SDK source must be a non-empty string", "chatgpt"
        );
        return std::nullopt;
    }

    SentinelSpec out = default_spec();
    std::string src(source);
    std::string combined = std::string(sdk_url_arg) + "\n" + src;

    static const std::regex kVersionRx(R"(sentinel/([A-Za-z0-9._-]+)/sdk\.js)");
    std::smatch m;
    if (std::regex_search(combined, m, kVersionRx) && m.size() > 1) {
        out.sdk_version = m[1].str();
    }
    out.sdk_url = sdk_url_arg.empty()
                      ? ("https://chatgpt.com/sentinel/" + out.sdk_version + "/sdk.js")
                      : std::string(sdk_url_arg);
    if (!bootstrap_url_arg.empty()) out.bootstrap_url = std::string(bootstrap_url_arg);

    static const std::regex kReqPrefixRx(R"(requirementsTokenPrefix\s*=\s*["']([^"']+)["'])");
    if (std::regex_search(src, m, kReqPrefixRx) && m.size() > 1) {
        out.initial_prefix = m[1].str();
    }
    static const std::regex kEnfPrefixRx(R"(enforcementTokenPrefix\s*=\s*["']([^"']+)["'])");
    if (std::regex_search(src, m, kEnfPrefixRx) && m.size() > 1) {
        out.enforcement_prefix = m[1].str();
    }
    static const std::regex kSuffixRx(
        R"(getRequirementsToken\([^)]*\)\s*\{[^}]*\+\s*["'](~[A-Za-z0-9_]+)["'])"
    );
    if (std::regex_search(src, m, kSuffixRx) && m.size() > 1) {
        out.proof_suffix = m[1].str();
    }
    static const std::regex kAttemptsRx(R"(maxAttempts\s*=\s*(\d+(?:[eE]\+?\d+)?))");
    if (std::regex_search(src, m, kAttemptsRx) && m.size() > 1) {
        double parsed = std::strtod(m[1].str().c_str(), nullptr);
        if (parsed >= 1.0 && parsed <= 5000000.0) {
            out.max_attempts = static_cast<std::uint64_t>(parsed);
        }
    }
    static const std::regex kSlotRx(
        R"(_runCheck\s*\([^)]*\)\s*\{[^}]*?\[(\d+)\]\s*=\s*[A-Za-z_$][\w$]*\s*,\s*[A-Za-z_$][\w$]*\[(\d+)\]\s*=\s*[A-Za-z_$][\w$]*)"
    );
    if (std::regex_search(src, m, kSlotRx) && m.size() > 2) {
        out.nonce_index = std::strtoull(m[1].str().c_str(), nullptr, 10);
        out.elapsed_index = std::strtoull(m[2].str().c_str(), nullptr, 10);
        if (out.nonce_index == 0 || out.elapsed_index <= out.nonce_index) {
            wp::core::set_error(
                err, WP_ERR_COMPATIBILITY, "Sentinel SDK source contained invalid PoW indices",
                "chatgpt"
            );
            return std::nullopt;
        }
    }

    static const std::regex kProbeRx(
        R"(\[((?:["'][^"']+["']\s*,?\s*){3,})\]\.map\([A-Za-z_$][\w$]*\s*=>\s*Number\([A-Za-z_$][\w$]*\s+in\s+window\)\))"
    );
    if (std::regex_search(src, m, kProbeRx) && m.size() > 1) {
        std::vector<std::string> probes;
        std::string inner = m[1].str();
        static const std::regex kQuoteItemRx(R"(["']([^"']+)["'])");
        for (std::sregex_iterator it(inner.begin(), inner.end(), kQuoteItemRx), end; it != end; ++it) {
            probes.push_back((*it)[1].str());
        }
        if (!probes.empty()) out.window_probe_keys = std::move(probes);
    }

    const std::pair<const char *, const char *> opcode_patterns[] = {
        {"resolve",
         R"(\.set\((\d+)\s*,\s*[A-Za-z_$][\w$]*\s*=>\s*\{\s*[A-Za-z_$][\w$]*\s*=\s*0\s*,\s*[A-Za-z_$][\w$]*\(btoa\()"},
        {"json_parse",
         R"(\.set\((\d+)\s*,\s*\([^)]*\)\s*=>\s*[A-Za-z_$][\w$]*\.set\([^,]+,\s*JSON\.parse\()"},
        {"json_stringify",
         R"(\.set\((\d+)\s*,\s*\([^)]*\)\s*=>\s*[A-Za-z_$][\w$]*\.set\([^,]+,\s*JSON\.stringify\()"},
        {"atob",
         R"(\.set\((\d+)\s*,\s*[A-Za-z_$][\w$]*\s*=>\s*[A-Za-z_$][\w$]*\.set\([^,]+,\s*atob\()"},
        {"btoa",
         R"(\.set\((\d+)\s*,\s*[A-Za-z_$][\w$]*\s*=>\s*[A-Za-z_$][\w$]*\.set\([^,]+,\s*btoa\()"},
        {"match_script",
         R"(\.set\((\d+)\s*,\s*\([^)]*\)\s*=>\s*\{[^}]*document\.scripts)"},
        {"bind_method", R"(\.set\((\d+)\s*,\s*\([^)]*\)\s*=>\s*\{[^}]*\.bind\()"},
    };
    for (const auto &[name, pat] : opcode_patterns) {
        try {
            std::regex rx(pat);
            if (std::regex_search(src, m, rx) && m.size() > 1) {
                out.vm_opcodes[name] = std::atoi(m[1].str().c_str());
            }
        } catch (const std::regex_error &) {
        }
    }

    return out;
}

// -----------------------------------------------------------------------------
// JS conversion & crypto/encoding helpers
// -----------------------------------------------------------------------------

std::string js_number_string(double value) {
    if (!std::isfinite(value)) return "null";
    if (value == 0.0) return "0";
    if (is_whole_num(value) && std::abs(value) < 1e20) {
        std::ostringstream oss;
        oss << static_cast<std::int64_t>(value);
        return oss.str();
    }
    char buf[64];
#if defined(__cpp_lib_to_chars) && __cpp_lib_to_chars >= 201611L
    auto [ptr, ec] = std::to_chars(buf, buf + sizeof(buf), value);
    if (ec == std::errc()) {
        return std::string(buf, ptr);
    }
#endif
    std::snprintf(buf, sizeof(buf), "%.15g", value);
    std::string raw(buf);
    if (raw.find("e+0") != std::string::npos) {
        raw.replace(raw.find("e+0"), 3, "e+");
    }
    return raw;
}

std::string js_to_string(const JsVal &val) {
    if (val.is_undefined()) return "undefined";
    if (val.is_null()) return "null";
    if (val.is_bool()) return std::get<bool>(val.v) ? "true" : "false";
    if (val.is_num()) {
        double d = std::get<double>(val.v);
        if (std::isnan(d)) return "NaN";
        if (std::isinf(d)) return d > 0 ? "Infinity" : "-Infinity";
        return js_number_string(d);
    }
    if (val.is_str()) return std::get<std::string>(val.v);
    if (val.is_arr()) {
        const auto &arr = std::get<std::shared_ptr<JsArray>>(val.v);
        std::string out;
        for (std::size_t i = 0; i < arr->size(); ++i) {
            if (i > 0) out.push_back(',');
            if (!(*arr)[i].is_nullish()) out.append(js_to_string((*arr)[i]));
        }
        return out;
    }
    if (val.is_obj()) {
        const auto &obj = std::get<std::shared_ptr<JsObject>>(val.v);
        if (const JsVal *custom = obj->get("__toString__"); custom && custom->is_fn()) {
            const auto &fn = std::get<std::shared_ptr<JsCallable>>(custom->v);
            return js_to_string(fn->fn({}));
        }
        return "[object Object]";
    }
    if (val.is_fn()) return "function () { [native code] }";
    return "undefined";
}

double js_to_number(const JsVal &val) {
    if (val.is_undefined()) return std::numeric_limits<double>::quiet_NaN();
    if (val.is_null()) return 0.0;
    if (val.is_bool()) return std::get<bool>(val.v) ? 1.0 : 0.0;
    if (val.is_num()) return std::get<double>(val.v);
    if (val.is_str()) {
        const auto &s = std::get<std::string>(val.v);
        std::size_t b = 0;
        while (b < s.size() && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
        std::size_t e = s.size();
        while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
        if (b == e) return 0.0;
        std::string sub = s.substr(b, e - b);
        char *end = nullptr;
        if (sub.size() > 2 && sub[0] == '0' && (sub[1] == 'x' || sub[1] == 'X')) {
            unsigned long long uv = std::strtoull(sub.c_str() + 2, &end, 16);
            return (end != nullptr && *end == '\0')
                       ? static_cast<double>(uv)
                       : std::numeric_limits<double>::quiet_NaN();
        }
        double dv = std::strtod(sub.c_str(), &end);
        return (end != nullptr && *end == '\0') ? dv : std::numeric_limits<double>::quiet_NaN();
    }
    if (val.is_arr()) {
        const auto &arr = std::get<std::shared_ptr<JsArray>>(val.v);
        if (arr->empty()) return 0.0;
        if (arr->size() == 1) return js_to_number((*arr)[0]);
    }
    return std::numeric_limits<double>::quiet_NaN();
}

bool js_equals(const JsVal &left, const JsVal &right) {
    if (left.is_nullish() && right.is_nullish()) return true;
    if (left.v.index() != right.v.index()) return false;
    if (left.is_bool()) return std::get<bool>(left.v) == std::get<bool>(right.v);
    if (left.is_num()) return std::get<double>(left.v) == std::get<double>(right.v);
    if (left.is_str()) return std::get<std::string>(left.v) == std::get<std::string>(right.v);
    if (left.is_arr()) {
        const auto &a = std::get<std::shared_ptr<JsArray>>(left.v);
        const auto &b = std::get<std::shared_ptr<JsArray>>(right.v);
        if (a.get() == b.get()) return true;
        if (a->size() != b->size()) return false;
        for (std::size_t i = 0; i < a->size(); ++i) {
            if (!js_equals((*a)[i], (*b)[i])) return false;
        }
        return true;
    }
    if (left.is_obj()) {
        return std::get<std::shared_ptr<JsObject>>(left.v).get() ==
               std::get<std::shared_ptr<JsObject>>(right.v).get();
    }
    if (left.is_fn()) {
        return std::get<std::shared_ptr<JsCallable>>(left.v).get() ==
               std::get<std::shared_ptr<JsCallable>>(right.v).get();
    }
    return true;
}

std::optional<std::string> js_json_stringify(const JsVal &val, wp_error_t *err) {
    if (val.is_nullish() || val.is_fn()) return std::string("null");
    if (val.is_bool()) return std::get<bool>(val.v) ? std::string("true") : std::string("false");
    if (val.is_num()) return js_number_string(std::get<double>(val.v));
    if (val.is_str()) return json_escape_string(std::get<std::string>(val.v));
    if (val.is_arr()) {
        const auto &arr = std::get<std::shared_ptr<JsArray>>(val.v);
        std::string out = "[";
        for (std::size_t i = 0; i < arr->size(); ++i) {
            if (i > 0) out.push_back(',');
            auto item = js_json_stringify((*arr)[i], err);
            if (!item.has_value()) return std::nullopt;
            out.append(*item);
        }
        out.push_back(']');
        return out;
    }
    if (val.is_obj()) {
        const auto &obj = std::get<std::shared_ptr<JsObject>>(val.v);
        std::string out = "{";
        bool first = true;
        for (const auto &[k, v] : obj->entries) {
            if (v.is_undefined() || v.is_fn()) continue;
            auto rendered = js_json_stringify(v, err);
            if (!rendered.has_value()) return std::nullopt;
            if (!first) out.push_back(',');
            first = false;
            out.append(json_escape_string(k));
            out.push_back(':');
            out.append(*rendered);
        }
        out.push_back('}');
        return out;
    }
    wp::core::set_error(
        err, WP_ERR_COMPATIBILITY, "Sentinel context contained an unsupported JSON value", "chatgpt"
    );
    return std::nullopt;
}

std::optional<JsVal> js_json_parse(std::string_view json_text, wp_error_t *err) {
    auto doc = json::JsonDoc::parse(json_text, err);
    if (!doc.has_value() || doc->root() == nullptr) {
        return std::nullopt;
    }
    return yyjson_to_jsval(doc->root());
}

std::optional<std::string> btoa_latin1(std::string_view text, wp_error_t *err) {
    std::string raw;
    if (!utf8_to_latin1(text, raw, err)) return std::nullopt;
    std::size_t cap = sentinel_b64_encoded_size(raw.size()) + 1;
    std::string out(cap, '\0');
    std::size_t written = 0;
    int rc = sentinel_b64_encode(
        reinterpret_cast<const std::uint8_t *>(raw.data()), raw.size(), out.data(), cap, &written
    );
    if (rc != SENTINEL_OK) {
        wp::core::set_error(err, WP_ERR_COMPATIBILITY, "btoa encoding failed", "chatgpt");
        return std::nullopt;
    }
    out.resize(written);
    return out;
}

std::optional<std::string> atob_latin1(std::string_view encoded, wp_error_t *err) {
    std::string cleaned;
    cleaned.reserve(encoded.size() + 4);
    for (unsigned char c : encoded) {
        if (!std::isspace(c)) cleaned.push_back(static_cast<char>(c));
    }
    if (cleaned.empty()) {
        wp::core::set_error(err, WP_ERR_COMPATIBILITY, "atob input was empty", "chatgpt");
        return std::nullopt;
    }
    while ((cleaned.size() % 4U) != 0U) cleaned.push_back('=');
    std::size_t cap = sentinel_b64_decoded_bound(cleaned.size());
    std::vector<std::uint8_t> raw(cap > 0 ? cap : 1);
    std::size_t written = 0;
    int rc = sentinel_b64_decode(cleaned.data(), cleaned.size(), raw.data(), raw.size(), &written);
    if (rc != SENTINEL_OK) {
        wp::core::set_error(
            err, WP_ERR_COMPATIBILITY, "atob received invalid base64 input", "chatgpt"
        );
        return std::nullopt;
    }
    return latin1_to_utf8(std::string_view(reinterpret_cast<const char *>(raw.data()), written));
}

std::optional<std::string> xor_utf32_strings(
    std::string_view data, std::string_view key, wp_error_t *err
) {
    if (key.empty()) {
        wp::core::set_error(
            err, WP_ERR_COMPATIBILITY, "Sentinel VM key must be non-empty", "chatgpt"
        );
        return std::nullopt;
    }
    std::vector<std::uint32_t> data_cp;
    std::vector<std::uint32_t> key_cp;
    if (!decode_utf8_to_codepoints(data, data_cp, err) ||
        !decode_utf8_to_codepoints(key, key_cp, err)) {
        return std::nullopt;
    }
    if (data_cp.empty()) return std::string();
    std::vector<std::uint32_t> out_cp(data_cp.size());
    std::uint32_t max_cp = 0;
    int rc = sentinel_xor_utf32(
        data_cp.data(), data_cp.size(), key_cp.data(), key_cp.size(), out_cp.data(), &max_cp
    );
    if (rc != SENTINEL_OK) {
        wp::core::set_error(err, WP_ERR_COMPATIBILITY, "Sentinel XOR failed", "chatgpt");
        return std::nullopt;
    }
    return encode_codepoints_to_utf8(out_cp);
}

std::optional<std::string> fnv1a_avalanche(std::string_view utf8, wp_error_t *err) {
    char hex[9]{};
    int rc = sentinel_fnv1a_avalanche_utf8(utf8.data() ? utf8.data() : "", utf8.size(), hex);
    if (rc != SENTINEL_OK) {
        wp::core::set_error(err, WP_ERR_COMPATIBILITY, "Invalid UTF-8 for FNV-1a", "chatgpt");
        return std::nullopt;
    }
    return std::string(hex, 8);
}

std::string format_js_date() {
    std::time_t now = std::time(nullptr);
    std::tm local_tm{};
    std::tm utc_tm{};
#if defined(_WIN32)
    localtime_s(&local_tm, &now);
    gmtime_s(&utc_tm, &now);
#else
    localtime_r(&now, &local_tm);
    gmtime_r(&now, &utc_tm);
#endif
    // Compute UTC offset in minutes cleanly across platforms
    std::time_t local_as_utc = std::mktime(&local_tm);
    std::tm utc_copy = utc_tm;
    utc_copy.tm_isdst = 0;
    std::time_t utc_as_utc = std::mktime(&utc_copy);
    long offset_sec = static_cast<long>(std::difftime(local_as_utc, utc_as_utc));
    long total_minutes = offset_sec / 60;
    char sign = total_minutes >= 0 ? '+' : '-';
    long abs_min = std::abs(total_minutes);
    int hh = static_cast<int>(abs_min / 60);
    int mm = static_cast<int>(abs_min % 60);

    static constexpr const char *kWeekdays[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
    static constexpr const char *kMonths[] = {
        "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec",
    };
    const char *wday = kWeekdays[(local_tm.tm_wday >= 0 && local_tm.tm_wday < 7) ? local_tm.tm_wday : 0];
    const char *mon = kMonths[(local_tm.tm_mon >= 0 && local_tm.tm_mon < 12) ? local_tm.tm_mon : 0];

    char buf[96];
    std::snprintf(
        buf,
        sizeof(buf),
        "%s %s %02d %04d %02d:%02d:%02d GMT%c%02d%02d (GMT%c%02d:%02d)",
        wday,
        mon,
        local_tm.tm_mday,
        local_tm.tm_year + 1900,
        local_tm.tm_hour,
        local_tm.tm_min,
        local_tm.tm_sec,
        sign,
        hh,
        mm,
        sign,
        hh,
        mm
    );
    return std::string(buf);
}

std::string platform_for_user_agent(std::string_view ua) {
    if (ua.find("Windows") != std::string_view::npos) return "Win32";
    if (ua.find("Macintosh") != std::string_view::npos || ua.find("Mac OS") != std::string_view::npos) {
        return "MacIntel";
    }
    return "Linux x86_64";
}

std::optional<std::string> solve_pow_context(
    std::vector<JsVal> &context,
    std::string_view seed,
    std::string_view difficulty,
    const SentinelSpec &spec,
    std::optional<std::int64_t> started_ns,
    std::optional<std::uint64_t> nonce_override,
    wp_error_t *err
) {
    if (seed.empty()) {
        wp::core::set_error(
            err, WP_ERR_COMPATIBILITY, "Sentinel proof-of-work seed was missing", "chatgpt"
        );
        return std::nullopt;
    }
    std::uint32_t target_int = 0;
    std::uint8_t shift = 0;
    if (sentinel_parse_difficulty(difficulty.data(), difficulty.size(), &target_int, &shift) !=
        SENTINEL_OK) {
        wp::core::set_error(
            err, WP_ERR_COMPATIBILITY, "Sentinel proof-of-work difficulty was invalid", "chatgpt"
        );
        return std::nullopt;
    }
    const std::size_t nonce_idx = spec.nonce_index;
    const std::size_t elapsed_idx = spec.elapsed_index;
    if (nonce_idx == 0 || nonce_idx >= elapsed_idx || elapsed_idx >= context.size()) {
        wp::core::set_error(
            err, WP_ERR_COMPATIBILITY, "Sentinel context does not match spec slot indices", "chatgpt"
        );
        return std::nullopt;
    }

    std::string prefix_bytes = "[";
    for (std::size_t i = 0; i < nonce_idx; ++i) {
        auto item = js_json_stringify(context[i], err);
        if (!item.has_value()) return std::nullopt;
        prefix_bytes.append(*item);
        prefix_bytes.push_back(',');
    }

    std::string middle_bytes = ",";
    if (nonce_idx + 1 < elapsed_idx) {
        for (std::size_t i = nonce_idx + 1; i < elapsed_idx; ++i) {
            auto item = js_json_stringify(context[i], err);
            if (!item.has_value()) return std::nullopt;
            middle_bytes.append(*item);
            middle_bytes.push_back(',');
        }
    }

    std::string suffix_bytes;
    if (elapsed_idx + 1 < context.size()) {
        suffix_bytes.push_back(',');
        for (std::size_t i = elapsed_idx + 1; i < context.size(); ++i) {
            if (i > elapsed_idx + 1) suffix_bytes.push_back(',');
            auto item = js_json_stringify(context[i], err);
            if (!item.has_value()) return std::nullopt;
            suffix_bytes.append(*item);
        }
    }
    suffix_bytes.push_back(']');

    const std::size_t aligned = (prefix_bytes.size() / 3U) * 3U;
    std::string head_b64;
    if (aligned > 0) {
        std::size_t b64_cap = sentinel_b64_encoded_size(aligned) + 1;
        head_b64.resize(b64_cap);
        std::size_t written = 0;
        if (sentinel_b64_encode(
                reinterpret_cast<const std::uint8_t *>(prefix_bytes.data()),
                aligned,
                head_b64.data(),
                b64_cap,
                &written
            ) != SENTINEL_OK) {
            wp::core::set_error(
                err, WP_ERR_COMPATIBILITY, "Sentinel PoW prefix encode failed", "chatgpt"
            );
            return std::nullopt;
        }
        head_b64.resize(written);
    }

    int utf8_err = SENTINEL_OK;
    std::uint32_t seed_hash =
        sentinel_fnv1a_step_utf8(SENTINEL_FNV1A_OFFSET_BASIS, seed.data(), seed.size(), &utf8_err);
    if (utf8_err != SENTINEL_OK) {
        wp::core::set_error(
            err, WP_ERR_COMPATIBILITY, "Invalid UTF-8 in Sentinel seed", "chatgpt"
        );
        return std::nullopt;
    }
    std::uint32_t prefix_hash = sentinel_fnv1a_step_bytes(
        seed_hash, reinterpret_cast<const std::uint8_t *>(head_b64.data()), head_b64.size()
    );

    const std::string_view tail_prefix(prefix_bytes.data() + aligned, prefix_bytes.size() - aligned);
    std::int64_t initial_elapsed_ns = 0;
    if (started_ns.has_value()) {
        std::int64_t now_ns = sentinel_monotonic_ns();
        if (now_ns > *started_ns) initial_elapsed_ns = now_ns - *started_ns;
    }

    SentinelPowSegments params{};
    params.prefix_hash = prefix_hash;
    params.tail_prefix = reinterpret_cast<const std::uint8_t *>(tail_prefix.data());
    params.tail_prefix_len = tail_prefix.size();
    params.middle = reinterpret_cast<const std::uint8_t *>(middle_bytes.data());
    params.middle_len = middle_bytes.size();
    params.suffix = reinterpret_cast<const std::uint8_t *>(suffix_bytes.data());
    params.suffix_len = suffix_bytes.size();
    params.target_int = target_int;
    params.shift = shift;
    params.nonce_start = nonce_override.value_or(0);
    params.max_attempts = nonce_override.has_value() ? 1 : spec.max_attempts;
    params.fixed_elapsed_ms = -1;
    params.initial_elapsed_ns = initial_elapsed_ns;

    SentinelPowSegmentResult seg{};
    int rc = sentinel_solve_pow_segments(&params, &seg);
    if (rc != SENTINEL_OK || seg.found == 0 || seg.tail_b64 == nullptr) {
        sentinel_pow_segment_result_reset(&seg);
        wp::core::set_error(
            err, WP_ERR_COMPATIBILITY, "Sentinel proof-of-work exceeded the attempt limit", "chatgpt"
        );
        return std::nullopt;
    }

    context[nonce_idx] = JsVal(static_cast<double>(seg.nonce));
    context[elapsed_idx] = JsVal(static_cast<double>(seg.elapsed_ms));
    std::string full_b64 = head_b64;
    full_b64.append(seg.tail_b64, seg.tail_b64_len);
    sentinel_pow_segment_result_reset(&seg);
    return full_b64;
}

std::optional<std::string> generate_enforcement_proof(
    std::string_view initial_proof,
    const JsVal &requirements_obj,
    const SentinelSpec &spec,
    wp_error_t *err
) {
    if (!requirements_obj.is_obj()) {
        wp::core::set_error(
            err, WP_ERR_COMPATIBILITY, "Sentinel requirements were not an object", "chatgpt"
        );
        return std::nullopt;
    }
    const auto &req_obj = std::get<std::shared_ptr<JsObject>>(requirements_obj.v);
    const JsVal *pow_val = req_obj->get("proofofwork");
    if (pow_val == nullptr || !pow_val->is_obj()) {
        wp::core::set_error(
            err, WP_ERR_COMPATIBILITY, "Sentinel proof-of-work challenge was not required", "chatgpt"
        );
        return std::nullopt;
    }
    const auto &pow_obj = std::get<std::shared_ptr<JsObject>>(pow_val->v);
    const JsVal *req_flag = pow_obj->get("required");
    if (req_flag == nullptr || !req_flag->is_bool() || !std::get<bool>(req_flag->v)) {
        wp::core::set_error(
            err, WP_ERR_COMPATIBILITY, "Sentinel proof-of-work challenge was not required", "chatgpt"
        );
        return std::nullopt;
    }
    const JsVal *seed_val = pow_obj->get("seed");
    const JsVal *diff_val = pow_obj->get("difficulty");
    std::string seed = (seed_val && seed_val->is_str()) ? std::get<std::string>(seed_val->v) : "";
    std::string difficulty =
        (diff_val && diff_val->is_str()) ? std::get<std::string>(diff_val->v) : "";

    if (initial_proof.size() < spec.initial_prefix.size() ||
        initial_proof.substr(0, spec.initial_prefix.size()) != spec.initial_prefix) {
        wp::core::set_error(
            err, WP_ERR_COMPATIBILITY, "Sentinel initial proof had an unexpected prefix", "chatgpt"
        );
        return std::nullopt;
    }
    std::string_view encoded = initial_proof.substr(spec.initial_prefix.size());
    if (!spec.proof_suffix.empty()) {
        if (encoded.size() < spec.proof_suffix.size() ||
            encoded.substr(encoded.size() - spec.proof_suffix.size()) != spec.proof_suffix) {
            wp::core::set_error(
                err, WP_ERR_COMPATIBILITY, "Sentinel initial proof had an unexpected suffix", "chatgpt"
            );
            return std::nullopt;
        }
        encoded.remove_suffix(spec.proof_suffix.size());
    }
    if (encoded.empty()) {
        wp::core::set_error(
            err, WP_ERR_COMPATIBILITY, "Sentinel initial proof was empty", "chatgpt"
        );
        return std::nullopt;
    }
    std::string b64_clean(encoded);
    std::size_t cap = sentinel_b64_decoded_bound(b64_clean.size());
    std::vector<std::uint8_t> raw(cap > 0 ? cap : 1);
    std::size_t written = 0;
    if (sentinel_b64_decode(
            b64_clean.data(), b64_clean.size(), raw.data(), raw.size(), &written
        ) != SENTINEL_OK) {
        wp::core::set_error(
            err, WP_ERR_COMPATIBILITY, "Sentinel initial proof could not be decoded", "chatgpt"
        );
        return std::nullopt;
    }
    std::string_view json_raw(reinterpret_cast<const char *>(raw.data()), written);
    auto ctx_val = js_json_parse(json_raw, err);
    if (!ctx_val.has_value() || !ctx_val->is_arr()) {
        wp::core::set_error(
            err, WP_ERR_COMPATIBILITY, "Sentinel initial proof had an unexpected context shape",
            "chatgpt"
        );
        return std::nullopt;
    }
    auto &ctx = *std::get<std::shared_ptr<JsArray>>(ctx_val->v);
    if (ctx.size() < spec.min_context_length) {
        wp::core::set_error(
            err, WP_ERR_COMPATIBILITY, "Sentinel initial proof had an unexpected context shape",
            "chatgpt"
        );
        return std::nullopt;
    }

    auto solved_b64 = solve_pow_context(ctx, seed, difficulty, spec, std::nullopt, std::nullopt, err);
    if (!solved_b64.has_value()) return std::nullopt;
    return spec.enforcement_prefix + *solved_b64 + spec.proof_suffix;
}

// -----------------------------------------------------------------------------
// Virtual browser window
// -----------------------------------------------------------------------------

std::shared_ptr<JsObject> build_virtual_window(
    std::string_view user_agent,
    const SentinelSpec &spec,
    double time_origin_ms,
    std::int64_t started_ns
) {
    auto storage_map = std::make_shared<std::map<std::string, std::string>>();
    auto local_storage = std::make_shared<JsObject>();
    local_storage->set(
        "getItem",
        JsVal::make_fn("getItem", [storage_map](const std::vector<JsVal> &args) -> JsVal {
            if (args.empty()) return JsVal::null_val();
            auto it = storage_map->find(js_to_string(args[0]));
            return it == storage_map->end() ? JsVal::null_val() : JsVal(it->second);
        })
    );
    local_storage->set(
        "setItem",
        JsVal::make_fn("setItem", [storage_map](const std::vector<JsVal> &args) -> JsVal {
            if (!args.empty()) {
                (*storage_map)[js_to_string(args[0])] =
                    args.size() > 1 ? js_to_string(args[1]) : "";
            }
            return JsVal::undefined();
        })
    );
    local_storage->set(
        "removeItem",
        JsVal::make_fn("removeItem", [storage_map](const std::vector<JsVal> &args) -> JsVal {
            if (!args.empty()) storage_map->erase(js_to_string(args[0]));
            return JsVal::undefined();
        })
    );
    local_storage->set(
        "clear",
        JsVal::make_fn("clear", [storage_map](const std::vector<JsVal> &) -> JsVal {
            storage_map->clear();
            return JsVal::undefined();
        })
    );

    auto location = std::make_shared<JsObject>();
    location->set("href", JsVal("https://chatgpt.com/"));
    location->set("origin", JsVal("https://chatgpt.com"));
    location->set("protocol", JsVal("https:"));
    location->set("host", JsVal("chatgpt.com"));
    location->set("hostname", JsVal("chatgpt.com"));
    location->set("pathname", JsVal("/"));
    location->set("search", JsVal(""));
    location->set("hash", JsVal(""));
    location->set(
        "__toString__",
        JsVal::make_fn("toString", [](const std::vector<JsVal> &) -> JsVal {
            return JsVal("https://chatgpt.com/");
        })
    );

    auto storage_mgr = std::make_shared<JsObject>();
    storage_mgr->set(
        "estimate",
        JsVal::make_fn("estimate", [limit = spec.heap_size_limit](const std::vector<JsVal> &) {
            auto obj = std::make_shared<JsObject>();
            obj->set("quota", JsVal(static_cast<double>(limit)));
            obj->set("usage", JsVal(0));
            return JsVal(obj);
        })
    );

    auto langs = std::make_shared<JsArray>();
    for (const auto &l : spec.languages) langs->emplace_back(l);

    auto navigator = std::make_shared<JsObject>();
    navigator->set("userAgent", JsVal(std::string(user_agent)));
    navigator->set("language", JsVal(spec.language));
    navigator->set("languages", JsVal(langs));
    navigator->set("platform", JsVal(platform_for_user_agent(user_agent)));
    navigator->set("vendor", JsVal("Google Inc."));
    navigator->set("webdriver", JsVal(false));
    navigator->set("maxTouchPoints", JsVal(0));
    navigator->set("hardwareConcurrency", JsVal(spec.hardware_concurrency));
    navigator->set("deviceMemory", JsVal(spec.device_memory));
    navigator->set("storage", JsVal(storage_mgr));

    auto screen = std::make_shared<JsObject>();
    screen->set("width", JsVal(1920));
    screen->set("height", JsVal(1080));
    screen->set("availWidth", JsVal(1920));
    screen->set("availHeight", JsVal(1080));
    screen->set("availLeft", JsVal(0));
    screen->set("availTop", JsVal(0));
    screen->set("colorDepth", JsVal(24));
    screen->set("pixelDepth", JsVal(24));

    auto history = std::make_shared<JsObject>();
    history->set("length", JsVal(1));
    history->set("state", JsVal::null_val());
    history->set(
        "pushState", JsVal::make_fn("pushState", [](const std::vector<JsVal> &) { return JsVal::null_val(); })
    );
    history->set(
        "replaceState",
        JsVal::make_fn("replaceState", [](const std::vector<JsVal> &) { return JsVal::null_val(); })
    );

    auto script_urls = spec.scripts();
    auto scripts_arr = std::make_shared<JsArray>();
    for (const auto &url : script_urls) {
        auto s_obj = std::make_shared<JsObject>();
        s_obj->set("src", JsVal(url));
        s_obj->set(
            "getAttribute",
            JsVal::make_fn("getAttribute", [](const std::vector<JsVal> &) { return JsVal::null_val(); })
        );
        scripts_arr->emplace_back(s_obj);
    }
    JsVal current_script = !scripts_arr->empty() ? scripts_arr->back() : [&] {
        auto fallback = std::make_shared<JsObject>();
        fallback->set("src", JsVal(spec.sdk_url));
        return JsVal(fallback);
    }();

    auto create_element = [](const std::vector<JsVal> &args) -> JsVal {
        std::string tag = args.empty() ? "DIV" : js_to_string(args[0]);
        for (char &c : tag) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        auto el = std::make_shared<JsObject>();
        el->set("tagName", JsVal(std::move(tag)));
        el->set("style", JsVal::make_object());
        el->set("src", JsVal(""));
        el->set("innerText", JsVal(""));
        el->set("appendChild", JsVal::make_fn("appendChild", [](const std::vector<JsVal> &a) {
                    return a.empty() ? JsVal::undefined() : a[0];
                }));
        el->set("removeChild", JsVal::make_fn("removeChild", [](const std::vector<JsVal> &a) {
                    return a.empty() ? JsVal::undefined() : a[0];
                }));
        el->set("remove", JsVal::make_fn("remove", [](const std::vector<JsVal> &) {
                    return JsVal::undefined();
                }));
        el->set("setAttribute", JsVal::make_fn("setAttribute", [](const std::vector<JsVal> &) {
                    return JsVal::undefined();
                }));
        el->set("getAttribute", JsVal::make_fn("getAttribute", [](const std::vector<JsVal> &) {
                    return JsVal::null_val();
                }));
        el->set(
            "getBoundingClientRect",
            JsVal::make_fn("getBoundingClientRect", [](const std::vector<JsVal> &) {
                auto r = std::make_shared<JsObject>();
                r->set("x", JsVal(0));
                r->set("y", JsVal(0));
                r->set("width", JsVal(0));
                r->set("height", JsVal(0));
                r->set("top", JsVal(0));
                r->set("right", JsVal(0));
                r->set("bottom", JsVal(0));
                r->set("left", JsVal(0));
                return JsVal(r);
            })
        );
        el->set("getContext", JsVal::make_fn("getContext", [](const std::vector<JsVal> &) {
                    return JsVal::null_val();
                }));
        return JsVal(el);
    };

    auto document = std::make_shared<JsObject>();
    document->set("location", JsVal(location));
    document->set("cookie", JsVal(""));
    document->set("scripts", JsVal(scripts_arr));
    document->set("currentScript", current_script);
    document->set("documentElement", create_element({JsVal("html")}));
    document->set("head", create_element({JsVal("head")}));
    document->set("body", create_element({JsVal("body")}));
    document->set("createElement", JsVal::make_fn("createElement", create_element));
    document->set("addEventListener",
                  JsVal::make_fn("addEventListener", [](const std::vector<JsVal> &) {
                      return JsVal::undefined();
                  }));
    document->set("removeEventListener",
                  JsVal::make_fn("removeEventListener", [](const std::vector<JsVal> &) {
                      return JsVal::undefined();
                  }));
    document->set("querySelector",
                  JsVal::make_fn("querySelector", [](const std::vector<JsVal> &) {
                      return JsVal::null_val();
                  }));

    auto perf_mem = std::make_shared<JsObject>();
    perf_mem->set("jsHeapSizeLimit", JsVal(static_cast<double>(spec.heap_size_limit)));
    perf_mem->set("totalJSHeapSize", JsVal(20971520.0));
    perf_mem->set("usedJSHeapSize", JsVal(10485760.0));

    auto performance = std::make_shared<JsObject>();
    performance->set("timeOrigin", JsVal(time_origin_ms));
    performance->set("memory", JsVal(perf_mem));
    performance->set("now", JsVal::make_fn("now", [started_ns](const std::vector<JsVal> &) -> JsVal {
                         std::int64_t delta_ns = sentinel_monotonic_ns() - started_ns;
                         if (delta_ns < 0) delta_ns = 0;
                         return JsVal(round_3(static_cast<double>(delta_ns) / 1000000.0));
                     }));

    auto crypto_obj = std::make_shared<JsObject>();
    crypto_obj->set("randomUUID", JsVal::make_fn("randomUUID", [](const std::vector<JsVal> &) {
                        return JsVal(wp::core::providers::generate_uuid_v4());
                    }));
    crypto_obj->set("getRandomValues",
                    JsVal::make_fn("getRandomValues", [](const std::vector<JsVal> &args) {
                        return args.empty() ? JsVal::undefined() : args[0];
                    }));

    auto reflect_ns = std::make_shared<JsObject>();
    reflect_ns->set(
        "set",
        JsVal::make_fn("set", [](const std::vector<JsVal> &args) -> JsVal {
            if (args.size() < 3) return JsVal(false);
            if (args[0].is_obj()) {
                std::get<std::shared_ptr<JsObject>>(args[0].v)->set(js_to_string(args[1]), args[2]);
                return JsVal(true);
            }
            if (args[0].is_arr()) {
                double idx_d = js_to_number(args[1]);
                const auto &arr = std::get<std::shared_ptr<JsArray>>(args[0].v);
                if (is_whole_num(idx_d) && idx_d >= 0 &&
                    static_cast<std::size_t>(idx_d) < arr->size()) {
                    (*arr)[static_cast<std::size_t>(idx_d)] = args[2];
                    return JsVal(true);
                }
            }
            return JsVal(false);
        })
    );
    reflect_ns->set(
        "get",
        JsVal::make_fn("get", [](const std::vector<JsVal> &args) -> JsVal {
            if (args.size() < 2) return JsVal::undefined();
            wp_error_t dummy{}; wp_error_init(&dummy);
            JsVal res = js_getprop(args[0], args[1], &dummy);
            wp_error_reset(&dummy);
            return res;
        })
    );
    reflect_ns->set(
        "has",
        JsVal::make_fn("has", [](const std::vector<JsVal> &args) -> JsVal {
            if (args.size() < 2 || !args[0].is_obj()) return JsVal(false);
            return JsVal(std::get<std::shared_ptr<JsObject>>(args[0].v)->has(js_to_string(args[1])));
        })
    );
    reflect_ns->set(
        "construct",
        JsVal::make_fn("construct", [](const std::vector<JsVal> &args) -> JsVal {
            if (args.empty() || !args[0].is_fn()) return JsVal::make_object();
            const auto &ctor = std::get<std::shared_ptr<JsCallable>>(args[0].v);
            std::vector<JsVal> cargs;
            if (args.size() > 1 && args[1].is_arr()) {
                cargs = *std::get<std::shared_ptr<JsArray>>(args[1].v);
            }
            return ctor->fn(cargs);
        })
    );

    auto object_ns = std::make_shared<JsObject>();
    object_ns->set("create", JsVal::make_fn("create", [](const std::vector<JsVal> &) {
                       return JsVal::make_object();
                   }));
    object_ns->set(
        "assign",
        JsVal::make_fn("assign", [](const std::vector<JsVal> &args) -> JsVal {
            if (args.empty()) return JsVal::undefined();
            if (!args[0].is_obj()) return args[0];
            auto &dst = std::get<std::shared_ptr<JsObject>>(args[0].v);
            for (std::size_t i = 1; i < args.size(); ++i) {
                if (args[i].is_obj()) {
                    const auto &src = std::get<std::shared_ptr<JsObject>>(args[i].v);
                    for (const auto &[k, v] : src->entries) dst->set(k, v);
                }
            }
            return args[0];
        })
    );
    object_ns->set(
        "keys",
        JsVal::make_fn("keys", [](const std::vector<JsVal> &args) -> JsVal {
            if (args.empty()) return JsVal::make_array();
            std::vector<JsVal> keys;
            if (args[0].is_obj()) {
                for (const auto &[k, _] : std::get<std::shared_ptr<JsObject>>(args[0].v)->entries) {
                    if (k.rfind("__", 0) != 0) keys.emplace_back(k);
                }
            } else if (args[0].is_arr()) {
                const auto n = std::get<std::shared_ptr<JsArray>>(args[0].v)->size();
                for (std::size_t i = 0; i < n; ++i) keys.emplace_back(std::to_string(i));
            } else if (args[0].is_str()) {
                const auto n = std::get<std::string>(args[0].v).size();
                for (std::size_t i = 0; i < n; ++i) keys.emplace_back(std::to_string(i));
            }
            return JsVal::make_array(std::move(keys));
        })
    );
    object_ns->set(
        "values",
        JsVal::make_fn("values", [](const std::vector<JsVal> &args) -> JsVal {
            if (args.empty()) return JsVal::make_array();
            std::vector<JsVal> vals;
            if (args[0].is_obj()) {
                for (const auto &[k, v] : std::get<std::shared_ptr<JsObject>>(args[0].v)->entries) {
                    if (k.rfind("__", 0) != 0) vals.push_back(v);
                }
            } else if (args[0].is_arr()) {
                vals = *std::get<std::shared_ptr<JsArray>>(args[0].v);
            } else if (args[0].is_str()) {
                for (char c : std::get<std::string>(args[0].v)) vals.emplace_back(std::string(1, c));
            }
            return JsVal::make_array(std::move(vals));
        })
    );
    object_ns->set(
        "entries",
        JsVal::make_fn("entries", [](const std::vector<JsVal> &args) -> JsVal {
            std::vector<JsVal> out;
            if (!args.empty() && args[0].is_obj()) {
                for (const auto &[k, v] : std::get<std::shared_ptr<JsObject>>(args[0].v)->entries) {
                    if (k.rfind("__", 0) != 0) {
                        out.push_back(JsVal::make_array({JsVal(k), v}));
                    }
                }
            }
            return JsVal::make_array(std::move(out));
        })
    );
    object_ns->set(
        "getOwnPropertyNames",
        JsVal::make_fn("getOwnPropertyNames", [](const std::vector<JsVal> &args) -> JsVal {
            std::vector<JsVal> out;
            if (!args.empty() && args[0].is_obj()) {
                for (const auto &[k, _] : std::get<std::shared_ptr<JsObject>>(args[0].v)->entries) {
                    if (k.rfind("__", 0) != 0) out.emplace_back(k);
                }
            }
            return JsVal::make_array(std::move(out));
        })
    );
    object_ns->set(
        "getPrototypeOf",
        JsVal::make_fn("getPrototypeOf", [](const std::vector<JsVal> &args) -> JsVal {
            if (!args.empty() && args[0].is_obj()) return args[0];
            return JsVal::make_object();
        })
    );

    auto math_ns = std::make_shared<JsObject>();
    math_ns->set("abs", JsVal::make_fn("abs", [](const std::vector<JsVal> &a) {
                     return JsVal(std::abs(a.empty() ? 0.0 : js_to_number(a[0])));
                 }));
    math_ns->set("floor", JsVal::make_fn("floor", [](const std::vector<JsVal> &a) {
                     return JsVal(std::floor(a.empty() ? 0.0 : js_to_number(a[0])));
                 }));
    math_ns->set("ceil", JsVal::make_fn("ceil", [](const std::vector<JsVal> &a) {
                     return JsVal(std::ceil(a.empty() ? 0.0 : js_to_number(a[0])));
                 }));
    math_ns->set("round", JsVal::make_fn("round", [](const std::vector<JsVal> &a) {
                     return JsVal(std::floor((a.empty() ? 0.0 : js_to_number(a[0])) + 0.5));
                 }));
    math_ns->set("sqrt", JsVal::make_fn("sqrt", [](const std::vector<JsVal> &a) {
                     double v = a.empty() ? 0.0 : js_to_number(a[0]);
                     return JsVal(std::sqrt(v < 0.0 ? 0.0 : v));
                 }));
    math_ns->set("hypot", JsVal::make_fn("hypot", [](const std::vector<JsVal> &a) {
                     double sum = 0.0;
                     for (const auto &item : a) {
                         double v = js_to_number(item);
                         sum += v * v;
                     }
                     return JsVal(std::sqrt(sum));
                 }));
    math_ns->set("max", JsVal::make_fn("max", [](const std::vector<JsVal> &a) {
                     if (a.empty()) return JsVal(-std::numeric_limits<double>::infinity());
                     double best = js_to_number(a[0]);
                     for (std::size_t i = 1; i < a.size(); ++i) {
                         double v = js_to_number(a[i]);
                         if (std::isnan(v)) return JsVal(v);
                         if (v > best) best = v;
                     }
                     return JsVal(best);
                 }));
    math_ns->set("min", JsVal::make_fn("min", [](const std::vector<JsVal> &a) {
                     if (a.empty()) return JsVal(std::numeric_limits<double>::infinity());
                     double best = js_to_number(a[0]);
                     for (std::size_t i = 1; i < a.size(); ++i) {
                         double v = js_to_number(a[i]);
                         if (std::isnan(v)) return JsVal(v);
                         if (v < best) best = v;
                     }
                     return JsVal(best);
                 }));
    math_ns->set("random", JsVal::make_fn("random", [](const std::vector<JsVal> &) {
                     return JsVal(random_unit());
                 }));

    auto json_ns = std::make_shared<JsObject>();
    json_ns->set("parse", JsVal::make_fn("parse", [](const std::vector<JsVal> &a) -> JsVal {
                     wp_error_t e{}; wp_error_init(&e);
                     auto parsed = js_json_parse(a.empty() ? "" : js_to_string(a[0]), &e);
                     wp_error_reset(&e);
                     if (!parsed.has_value()) {
                         throw JsTypeError("SyntaxError: invalid JSON");
                     }
                     return *parsed;
                 }));
    json_ns->set("stringify", JsVal::make_fn("stringify", [](const std::vector<JsVal> &a) -> JsVal {
                     wp_error_t e{}; wp_error_init(&e);
                     auto dumped = js_json_stringify(a.empty() ? JsVal::undefined() : a[0], &e);
                     wp_error_reset(&e);
                     if (!dumped.has_value()) throw JsTypeError("TypeError: JSON stringify failed");
                     return JsVal(*dumped);
                 }));

    JsVal string_ctor = JsVal::make_fn("String", [](const std::vector<JsVal> &a) -> JsVal {
        if (a.empty() || a[0].is_undefined()) return JsVal("");
        return JsVal(js_to_string(a[0]));
    });
    std::get<std::shared_ptr<JsCallable>>(string_ctor.v)->props["fromCharCode"] =
        std::make_shared<JsVal>(JsVal::make_fn("fromCharCode", [](const std::vector<JsVal> &a) {
            std::vector<std::uint32_t> cps;
            cps.reserve(a.size());
            for (const auto &v : a) {
                auto u = static_cast<std::uint32_t>(std::trunc(js_to_number(v))) & 0xFFFFU;
                cps.push_back(u);
            }
            return JsVal(encode_codepoints_to_utf8(cps));
        }));

    JsVal number_ctor = JsVal::make_fn("Number", [](const std::vector<JsVal> &a) -> JsVal {
        return JsVal(a.empty() ? 0.0 : js_to_number(a[0]));
    });
    auto &num_props = std::get<std::shared_ptr<JsCallable>>(number_ctor.v)->props;
    num_props["isSafeInteger"] =
        std::make_shared<JsVal>(JsVal::make_fn("isSafeInteger", [](const std::vector<JsVal> &a) {
            if (a.empty() || !a[0].is_num()) return JsVal(false);
            double d = std::get<double>(a[0].v);
            return JsVal(std::isfinite(d) && std::trunc(d) == d && std::abs(d) <= 9007199254740991.0);
        }));
    num_props["isFinite"] =
        std::make_shared<JsVal>(JsVal::make_fn("isFinite", [](const std::vector<JsVal> &a) {
            return JsVal(!a.empty() && a[0].is_num() && std::isfinite(std::get<double>(a[0].v)));
        }));
    num_props["isNaN"] =
        std::make_shared<JsVal>(JsVal::make_fn("isNaN", [](const std::vector<JsVal> &a) {
            return JsVal(!a.empty() && a[0].is_num() && std::isnan(std::get<double>(a[0].v)));
        }));

    JsVal array_ctor = JsVal::make_fn("Array", [](const std::vector<JsVal> &a) -> JsVal {
        if (a.size() == 1 && a[0].is_num() && is_whole_num(std::get<double>(a[0].v))) {
            auto n = static_cast<std::ptrdiff_t>(std::get<double>(a[0].v));
            return JsVal::make_array(std::vector<JsVal>(n > 0 ? static_cast<std::size_t>(n) : 0, JsVal::null_val()));
        }
        return JsVal::make_array(a);
    });
    auto &arr_props = std::get<std::shared_ptr<JsCallable>>(array_ctor.v)->props;
    arr_props["isArray"] =
        std::make_shared<JsVal>(JsVal::make_fn("isArray", [](const std::vector<JsVal> &a) {
            return JsVal(!a.empty() && a[0].is_arr());
        }));
    arr_props["from"] =
        std::make_shared<JsVal>(JsVal::make_fn("from", [](const std::vector<JsVal> &a) {
            if (a.empty()) return JsVal::make_array();
            if (a[0].is_arr()) return JsVal::make_array(*std::get<std::shared_ptr<JsArray>>(a[0].v));
            if (a[0].is_str()) {
                std::vector<JsVal> chars;
                for (char c : std::get<std::string>(a[0].v)) chars.emplace_back(std::string(1, c));
                return JsVal::make_array(std::move(chars));
            }
            return JsVal::make_array();
        }));

    JsVal date_ctor = JsVal::make_fn("Date", [](const std::vector<JsVal> &) -> JsVal {
        return JsVal(format_js_date());
    });
    std::get<std::shared_ptr<JsCallable>>(date_ctor.v)->props["now"] =
        std::make_shared<JsVal>(JsVal::make_fn("now", [](const std::vector<JsVal> &) {
            return JsVal(static_cast<double>(current_epoch_ms_rounded()));
        }));

    JsVal weak_set_ctor = JsVal::make_fn("WeakSet", [](const std::vector<JsVal> &) -> JsVal {
        auto items = std::make_shared<std::set<std::uintptr_t>>();
        auto ptr_id = [](const JsVal &v) -> std::uintptr_t {
            if (v.is_obj()) {
                return reinterpret_cast<std::uintptr_t>(std::get<std::shared_ptr<JsObject>>(v.v).get());
            }
            if (v.is_arr()) {
                return reinterpret_cast<std::uintptr_t>(std::get<std::shared_ptr<JsArray>>(v.v).get());
            }
            if (v.is_fn()) {
                return reinterpret_cast<std::uintptr_t>(std::get<std::shared_ptr<JsCallable>>(v.v).get());
            }
            return 0;
        };
        auto ws = std::make_shared<JsObject>();
        ws->set("add", JsVal::make_fn("add", [items, ptr_id](const std::vector<JsVal> &a) {
                    if (!a.empty()) items->insert(ptr_id(a[0]));
                    return JsVal::undefined();
                }));
        ws->set("has", JsVal::make_fn("has", [items, ptr_id](const std::vector<JsVal> &a) {
                    return JsVal(!a.empty() && items->count(ptr_id(a[0])) > 0);
                }));
        ws->set("delete", JsVal::make_fn("delete", [items, ptr_id](const std::vector<JsVal> &a) {
                    return JsVal(!a.empty() && items->erase(ptr_id(a[0])) > 0);
                }));
        return JsVal(ws);
    });

    auto console_obj = std::make_shared<JsObject>();
    console_obj->set("log", JsVal::make_fn("log", [](const std::vector<JsVal> &) { return JsVal::undefined(); }));
    console_obj->set("warn", JsVal::make_fn("warn", [](const std::vector<JsVal> &) { return JsVal::undefined(); }));
    console_obj->set("error", JsVal::make_fn("error", [](const std::vector<JsVal> &) { return JsVal::undefined(); }));

    auto window = std::make_shared<JsObject>();
    window->set("crypto", JsVal(crypto_obj));
    window->set("performance", JsVal(performance));
    window->set("document", JsVal(document));
    window->set("navigator", JsVal(navigator));
    window->set("location", JsVal(location));
    window->set("screen", JsVal(screen));
    window->set("history", JsVal(history));
    window->set("localStorage", JsVal(local_storage));
    window->set("sessionStorage", JsVal(local_storage));
    window->set("console", JsVal(console_obj));
    window->set("SentinelSDK", JsVal::make_object());
    window->set("__sentinel_token_pending", JsVal::make_array());
    window->set("__sentinel_init_pending", JsVal::make_array());
    window->set("__sentinel_script_loads", JsVal(static_cast<double>(scripts_arr->size())));
    window->set("atob", JsVal::make_fn("atob", [](const std::vector<JsVal> &a) {
                    wp_error_t e{}; wp_error_init(&e);
                    auto out = atob_latin1(a.empty() ? "" : js_to_string(a[0]), &e);
                    wp_error_reset(&e);
                    if (!out.has_value()) throw std::runtime_error("atob failed");
                    return JsVal(*out);
                }));
    window->set("btoa", JsVal::make_fn("btoa", [](const std::vector<JsVal> &a) {
                    wp_error_t e{}; wp_error_init(&e);
                    auto out = btoa_latin1(a.empty() ? "" : js_to_string(a[0]), &e);
                    wp_error_reset(&e);
                    if (!out.has_value()) throw std::runtime_error("btoa failed");
                    return JsVal(*out);
                }));
    window->set("Reflect", JsVal(reflect_ns));
    window->set("Object", JsVal(object_ns));
    window->set("Math", JsVal(math_ns));
    window->set("JSON", JsVal(json_ns));
    window->set("String", string_ctor);
    window->set("Number", number_ctor);
    window->set("Boolean", JsVal::make_fn("Boolean", [](const std::vector<JsVal> &a) {
                    return JsVal(!a.empty() && is_truthy(a[0]));
                }));
    window->set("Array", array_ctor);
    window->set("Date", date_ctor);
    window->set("WeakSet", weak_set_ctor);
    window->set("addEventListener",
                JsVal::make_fn("addEventListener", [](const std::vector<JsVal> &) { return JsVal::undefined(); }));
    window->set("removeEventListener",
                JsVal::make_fn("removeEventListener", [](const std::vector<JsVal> &) { return JsVal::undefined(); }));
    window->set("parseInt", JsVal::make_fn("parseInt", [](const std::vector<JsVal> &a) {
                    std::string s = a.empty() ? "0" : js_to_string(a[0]);
                    int radix = a.size() > 1 ? static_cast<int>(js_to_number(a[1])) : 10;
                    if (radix == 0) radix = 10;
                    return JsVal(static_cast<double>(std::strtoll(s.c_str(), nullptr, radix)));
                }));
    window->set("parseFloat", JsVal::make_fn("parseFloat", [](const std::vector<JsVal> &a) {
                    return JsVal(a.empty() ? 0.0 : js_to_number(a[0]));
                }));
    window->set("encodeURIComponent",
                JsVal::make_fn("encodeURIComponent", [](const std::vector<JsVal> &a) {
                    return JsVal(uri_encode_component(a.empty() ? "" : js_to_string(a[0])));
                }));
    window->set("decodeURIComponent",
                JsVal::make_fn("decodeURIComponent", [](const std::vector<JsVal> &a) {
                    return JsVal(uri_decode_component(a.empty() ? "" : js_to_string(a[0])));
                }));
    window->set("isNaN", JsVal::make_fn("isNaN", [](const std::vector<JsVal> &a) {
                    return JsVal(std::isnan(a.empty() ? std::numeric_limits<double>::quiet_NaN() : js_to_number(a[0])));
                }));
    window->set("isFinite", JsVal::make_fn("isFinite", [](const std::vector<JsVal> &a) {
                    return JsVal(std::isfinite(a.empty() ? std::numeric_limits<double>::quiet_NaN() : js_to_number(a[0])));
                }));
    window->set("setTimeout", JsVal::make_fn("setTimeout", [](const std::vector<JsVal> &a) {
                    if (!a.empty() && a[0].is_fn()) {
                        std::vector<JsVal> cargs;
                        if (a.size() > 2) cargs.assign(a.begin() + 2, a.end());
                        return std::get<std::shared_ptr<JsCallable>>(a[0].v)->fn(cargs);
                    }
                    return JsVal(0);
                }));
    window->set("clearTimeout",
                JsVal::make_fn("clearTimeout", [](const std::vector<JsVal> &) { return JsVal::undefined(); }));

    // Keep self/window/top/parent/globalThis references cleanly without reference cycles at runtime
    // Note: weak/non-owning isn't trivial with shared_ptr<JsObject>, so clone a shallow view or break on close if needed.
    // Wait: SentinelVM runs per-runtime and window holds these entries; to avoid memory leaks on Runtime destroy,
    // clear() / ~SentinelRuntime cleans window entries! Let's still wire self/window/top/parent/globalThis
    // and clear window->entries when SentinelRuntime destructs or closes!
    window->set("window", JsVal(window));
    window->set("self", JsVal(window));
    window->set("top", JsVal(window));
    window->set("parent", JsVal(window));
    window->set("globalThis", JsVal(window));
    return window;
}

// -----------------------------------------------------------------------------
// SentinelVM
// -----------------------------------------------------------------------------

SentinelVM::SentinelVM(std::shared_ptr<JsObject> window_env, SentinelSpec spec)
    : window_env_(std::move(window_env)), spec_(std::move(spec)) {}

std::optional<std::string> SentinelVM::execute(
    std::string_view dx, std::string_view key, bool allow_empty_resolve, wp_error_t *err
) {
    bool has_non_ws = false;
    for (unsigned char c : dx) {
        if (!std::isspace(c)) {
            has_non_ws = true;
            break;
        }
    }
    if (!has_non_ws) {
        wp::core::set_error(
            err, WP_ERR_COMPATIBILITY, "Sentinel challenge bytecode (dx) was empty", "chatgpt"
        );
        return std::nullopt;
    }
    if (key.empty()) {
        wp::core::set_error(
            err, WP_ERR_COMPATIBILITY, "Sentinel challenge key was empty", "chatgpt"
        );
        return std::nullopt;
    }

    auto decoded_b64 = atob_latin1(dx, err);
    if (!decoded_b64.has_value()) {
        wp::core::set_error(
            err, WP_ERR_COMPATIBILITY, "Sentinel challenge bytecode could not be decoded", "chatgpt"
        );
        return std::nullopt;
    }
    auto decrypted = xor_utf32_strings(*decoded_b64, key, err);
    if (!decrypted.has_value()) {
        wp::core::set_error(
            err, WP_ERR_COMPATIBILITY, "Sentinel challenge bytecode could not be decoded", "chatgpt"
        );
        return std::nullopt;
    }
    auto program_val = js_json_parse(*decrypted, err);
    if (!program_val.has_value() || !program_val->is_arr()) {
        wp::core::set_error(
            err, WP_ERR_COMPATIBILITY,
            "Sentinel challenge bytecode did not contain a valid instruction list", "chatgpt"
        );
        return std::nullopt;
    }
    const auto &program = *std::get<std::shared_ptr<JsArray>>(program_val->v);
    if (program.empty()) {
        wp::core::set_error(
            err, WP_ERR_COMPATIBILITY,
            "Sentinel challenge bytecode did not contain a valid instruction list", "chatgpt"
        );
        return std::nullopt;
    }
    for (const auto &instr : program) {
        if (!instr.is_arr() || std::get<std::shared_ptr<JsArray>>(instr.v)->empty()) {
            wp::core::set_error(
                err, WP_ERR_COMPATIBILITY,
                "Sentinel challenge bytecode did not contain a valid instruction list", "chatgpt"
            );
            return std::nullopt;
        }
    }

    auto reg = std::make_shared<JsObject>();
    struct RegClearGuard {
        std::shared_ptr<JsObject> &r;
        ~RegClearGuard() {
            if (r) r->entries.clear();
        }
    } reg_clear_guard{reg};
    const std::string queue_k = std::to_string(spec_.vm_queue_register);
    const std::string window_k = std::to_string(spec_.vm_window_register);
    const std::string key_k = std::to_string(spec_.vm_key_register);

    std::size_t step_count = 0;
    int try_depth = 0;
    std::string resolved_token;
    bool has_resolved = false;

    auto reg_get = [&](const JsVal &slot, JsVal def = JsVal::undefined()) -> JsVal {
        const JsVal *v = reg->get(js_to_string(slot));
        return v == nullptr ? std::move(def) : *v;
    };
    auto reg_set = [&](const JsVal &slot, JsVal v) {
        reg->set(js_to_string(slot), std::move(v));
    };
    auto reg_has = [&](const JsVal &slot) -> bool {
        return reg->has(js_to_string(slot));
    };

    auto invoke = [&](const JsVal &fn_slot, const std::vector<JsVal> &args) -> JsVal {
        JsVal fn = reg_get(fn_slot);
        if (!fn.is_fn()) {
            wp::core::set_error(
                err,
                WP_ERR_COMPATIBILITY,
                "Unsupported or non-callable Sentinel VM register: " + js_to_string(fn_slot),
                "chatgpt"
            );
            throw std::runtime_error("non-callable");
        }
        return std::get<std::shared_ptr<JsCallable>>(fn.v)->fn(args);
    };

    std::function<void()> run_queue = [&]() {
        while (true) {
            const JsVal *qv = reg->get(queue_k);
            if (qv == nullptr || !qv->is_arr()) break;
            auto qarr = std::get<std::shared_ptr<JsArray>>(qv->v);
            if (qarr->empty()) break;
            ++step_count;
            if (step_count > spec_.max_vm_steps) {
                wp::core::set_error(
                    err, WP_ERR_COMPATIBILITY, "Sentinel VM exceeded maximum instruction step limit",
                    "chatgpt"
                );
                throw std::runtime_error("step-limit");
            }
            JsVal instruction = std::move(qarr->front());
            qarr->erase(qarr->begin());
            if (!instruction.is_arr()) {
                wp::core::set_error(
                    err, WP_ERR_COMPATIBILITY, "Sentinel VM encountered a malformed instruction",
                    "chatgpt"
                );
                throw std::runtime_error("bad-instr");
            }
            const auto &parts = *std::get<std::shared_ptr<JsArray>>(instruction.v);
            if (parts.empty()) {
                wp::core::set_error(
                    err, WP_ERR_COMPATIBILITY, "Sentinel VM encountered a malformed instruction",
                    "chatgpt"
                );
                throw std::runtime_error("empty-instr");
            }
            std::vector<JsVal> args(parts.begin() + 1, parts.end());
            invoke(parts[0], args);
        }
    };

    const std::string key_str(key);
    auto bind_op = [&](const char *name, std::function<JsVal(const std::vector<JsVal> &)> fn) {
        auto it = spec_.vm_opcodes.find(name);
        if (it != spec_.vm_opcodes.end()) {
            reg->set(std::to_string(it->second), JsVal::make_fn(name, std::move(fn)));
        }
    };

    bind_op("recurse", [&](const std::vector<JsVal> &a) -> JsVal {
        JsVal sub_dx = a.empty() ? JsVal::undefined() : a[0];
        JsVal target = sub_dx.is_str() ? sub_dx : reg_get(sub_dx, sub_dx);
        const JsVal *kv = reg->get(key_k);
        std::string cur_key = kv == nullptr ? key_str : js_to_string(*kv);
        auto res = this->execute(js_to_string(target), cur_key, allow_empty_resolve, err);
        if (!res.has_value()) throw std::runtime_error("recurse-failed");
        return JsVal(*res);
    });

    bind_op("xor", [&](const std::vector<JsVal> &a) -> JsVal {
        if (a.size() < 2) return JsVal::undefined();
        std::string d = js_to_string(reg_get(a[0], JsVal("")));
        std::string k = js_to_string(reg_get(a[1], JsVal("")));
        auto out = xor_utf32_strings(d, k, err);
        if (!out.has_value()) throw std::runtime_error("xor-failed");
        reg_set(a[0], JsVal(*out));
        return JsVal::undefined();
    });

    bind_op("load_imm", [&](const std::vector<JsVal> &a) -> JsVal {
        if (!a.empty()) {
            reg_set(a[0], a.size() > 1 ? a[1] : JsVal::null_val());
        }
        return JsVal::undefined();
    });

    bind_op("resolve", [&](const std::vector<JsVal> &a) -> JsVal {
        step_count = 0;
        JsVal val = a.empty() ? JsVal("") : a[0];
        std::string rendered;
        if (val.is_nullish()) {
            if (!allow_empty_resolve) {
                wp::core::set_error(
                    err, WP_ERR_COMPATIBILITY,
                    "Sentinel VM attempted to resolve an undefined challenge value", "chatgpt"
                );
                throw std::runtime_error("undef-resolve");
            }
            rendered = js_to_string(val);
        } else {
            rendered = js_to_string(val);
            if (rendered.empty() && !allow_empty_resolve) {
                wp::core::set_error(
                    err, WP_ERR_COMPATIBILITY,
                    "Sentinel VM attempted to resolve an empty challenge value", "chatgpt"
                );
                throw std::runtime_error("empty-resolve");
            }
        }
        if (!has_resolved) {
            auto b = btoa_latin1(rendered, err);
            if (!b.has_value()) throw std::runtime_error("resolve-btoa");
            resolved_token = *b;
            has_resolved = true;
        }
        return JsVal::undefined();
    });

    bind_op("reject", [&](const std::vector<JsVal> &a) -> JsVal {
        step_count = 0;
        std::string msg = js_to_string(a.empty() ? JsVal("") : a[0]);
        auto b = btoa_latin1(msg, err);
        throw VmRejection(b.value_or(msg));
    });

    bind_op("add_or_push", [&](const std::vector<JsVal> &a) -> JsVal {
        if (a.size() < 2) return JsVal::undefined();
        JsVal cur = reg_get(a[0]);
        JsVal rhs = reg_get(a[1]);
        if (cur.is_arr()) {
            std::get<std::shared_ptr<JsArray>>(cur.v)->push_back(rhs);
        } else if (cur.is_num() && rhs.is_num()) {
            reg_set(a[0], JsVal(std::get<double>(cur.v) + std::get<double>(rhs.v)));
        } else {
            reg_set(a[0], JsVal(js_to_string(cur) + js_to_string(rhs)));
        }
        return JsVal::undefined();
    });

    bind_op("getprop", [&](const std::vector<JsVal> &a) -> JsVal {
        if (a.size() < 3) return JsVal::undefined();
        JsVal val = js_getprop(reg_get(a[1]), reg_get(a[2]), err);
        reg_set(a[0], std::move(val));
        return JsVal::undefined();
    });

    bind_op("call", [&](const std::vector<JsVal> &a) -> JsVal {
        if (a.empty()) return JsVal::undefined();
        std::vector<JsVal> call_args;
        call_args.reserve(a.size() - 1);
        for (std::size_t i = 1; i < a.size(); ++i) call_args.push_back(reg_get(a[i]));
        return invoke(a[0], call_args);
    });

    auto do_copy = [&](const std::vector<JsVal> &a) -> JsVal {
        if (a.size() >= 2) reg_set(a[0], reg_get(a[1]));
        return JsVal::undefined();
    };
    bind_op("copy", do_copy);
    bind_op("move", do_copy);

    bind_op("match_script", [&](const std::vector<JsVal> &a) -> JsVal {
        if (a.size() < 2) return JsVal::undefined();
        std::string pattern = js_to_string(reg_get(a[1], JsVal("")));
        auto rx = compile_vm_regex(pattern, err);
        if (!rx.has_value()) throw std::runtime_error("bad-regex");
        JsVal matched = JsVal::null_val();
        const JsVal *doc_v = window_env_ ? window_env_->get("document") : nullptr;
        if (doc_v && doc_v->is_obj()) {
            const JsVal *scripts_v = std::get<std::shared_ptr<JsObject>>(doc_v->v)->get("scripts");
            if (scripts_v && scripts_v->is_arr()) {
                for (const auto &s : *std::get<std::shared_ptr<JsArray>>(scripts_v->v)) {
                    if (!s.is_obj()) continue;
                    const JsVal *src_v = std::get<std::shared_ptr<JsObject>>(s.v)->get("src");
                    if (src_v && src_v->is_str()) {
                        std::smatch m;
                        const auto &src_s = std::get<std::string>(src_v->v);
                        if (std::regex_search(src_s, m, *rx)) {
                            matched = JsVal(m[0].str());
                            break;
                        }
                    }
                }
            }
        }
        if (matched.is_null() && pattern.find("sentinel/") != std::string::npos) {
            wp::core::set_error(
                err, WP_ERR_COMPATIBILITY,
                "Sentinel challenge expected a newer SDK script version", "chatgpt"
            );
            throw std::runtime_error("sdk-mismatch");
        }
        reg_set(a[0], std::move(matched));
        return JsVal::undefined();
    });

    bind_op("load_reg_map", [&](const std::vector<JsVal> &a) -> JsVal {
        if (!a.empty()) {
            reg_set(a[0], JsVal(reg));
        }
        return JsVal::undefined();
    });

    bind_op("try_call_raw", [&](const std::vector<JsVal> &a) -> JsVal {
        if (a.size() < 2) return JsVal::undefined();
        std::vector<JsVal> raw_args(a.begin() + 2, a.end());
        ++try_depth;
        try {
            invoke(a[1], raw_args);
        } catch (const VmRejection &) {
            --try_depth;
            throw;
        } catch (const JsTypeError &e) {
            reg_set(a[0], JsVal(std::string("Error: ") + e.what()));
        } catch (const std::exception &e) {
            if (err && err->status != WP_OK) {
                --try_depth;
                throw;
            }
            reg_set(a[0], JsVal(std::string("Error: ") + e.what()));
        }
        --try_depth;
        return JsVal::undefined();
    });

    bind_op("json_parse", [&](const std::vector<JsVal> &a) -> JsVal {
        if (a.size() < 2) return JsVal::undefined();
        auto parsed = js_json_parse(js_to_string(reg_get(a[1])), try_depth > 0 ? nullptr : err);
        if (!parsed.has_value()) {
            if (try_depth > 0) {
                throw JsTypeError("SyntaxError: Sentinel VM failed to parse JSON register value");
            }
            wp::core::set_error(
                err, WP_ERR_COMPATIBILITY, "Sentinel VM failed to parse JSON register value",
                "chatgpt"
            );
            throw std::runtime_error("json-parse");
        }
        reg_set(a[0], *parsed);
        return JsVal::undefined();
    });

    bind_op("json_stringify", [&](const std::vector<JsVal> &a) -> JsVal {
        if (a.size() < 2) return JsVal::undefined();
        auto dumped = js_json_stringify(reg_get(a[1]), try_depth > 0 ? nullptr : err);
        if (!dumped.has_value()) {
            if (try_depth > 0) throw JsTypeError("TypeError: Sentinel VM failed to stringify JSON");
            throw std::runtime_error("json-stringify");
        }
        reg_set(a[0], JsVal(*dumped));
        return JsVal::undefined();
    });

    bind_op("try_call", [&](const std::vector<JsVal> &a) -> JsVal {
        if (a.size() < 2) return JsVal::undefined();
        JsVal fn = reg_get(a[1]);
        if (!fn.is_fn()) {
            if (try_depth > 0) {
                throw JsTypeError("TypeError: " + js_to_string(a[1]) + " is not a function");
            }
            wp::core::set_error(
                err, WP_ERR_COMPATIBILITY,
                "Unsupported or non-callable Sentinel VM register: " + js_to_string(a[1]), "chatgpt"
            );
            throw std::runtime_error("non-callable");
        }
        std::vector<JsVal> cargs;
        cargs.reserve(a.size() - 2);
        for (std::size_t i = 2; i < a.size(); ++i) cargs.push_back(reg_get(a[i]));
        try {
            reg_set(a[0], std::get<std::shared_ptr<JsCallable>>(fn.v)->fn(cargs));
        } catch (const std::exception &e) {
            if ((err && err->status != WP_OK) || try_depth > 0) throw;
            reg_set(a[0], JsVal(std::string("Error: ") + e.what()));
        }
        return JsVal::undefined();
    });

    bind_op("atob", [&](const std::vector<JsVal> &a) -> JsVal {
        if (!a.empty()) {
            auto out = atob_latin1(js_to_string(reg_get(a[0])), try_depth > 0 ? nullptr : err);
            if (!out.has_value()) {
                if (try_depth > 0) throw JsTypeError("InvalidCharacterError: atob failed");
                throw std::runtime_error("atob");
            }
            reg_set(a[0], JsVal(*out));
        }
        return JsVal::undefined();
    });

    bind_op("btoa", [&](const std::vector<JsVal> &a) -> JsVal {
        if (!a.empty()) {
            auto out = btoa_latin1(js_to_string(reg_get(a[0])), try_depth > 0 ? nullptr : err);
            if (!out.has_value()) {
                if (try_depth > 0) throw JsTypeError("InvalidCharacterError: btoa failed");
                throw std::runtime_error("btoa");
            }
            reg_set(a[0], JsVal(*out));
        }
        return JsVal::undefined();
    });

    bind_op("branch_eq", [&](const std::vector<JsVal> &a) -> JsVal {
        if (a.size() < 3) return JsVal::undefined();
        if (js_equals(reg_get(a[0]), reg_get(a[1]))) {
            std::vector<JsVal> raw(a.begin() + 3, a.end());
            return invoke(a[2], raw);
        }
        return JsVal::undefined();
    });

    bind_op("branch_diff_gt", [&](const std::vector<JsVal> &a) -> JsVal {
        if (a.size() < 4) return JsVal::undefined();
        double diff = std::abs(js_to_number(reg_get(a[0])) - js_to_number(reg_get(a[1])));
        if (diff > js_to_number(reg_get(a[2]))) {
            std::vector<JsVal> raw(a.begin() + 4, a.end());
            return invoke(a[3], raw);
        }
        return JsVal::undefined();
    });

    bind_op("try_subqueue", [&](const std::vector<JsVal> &a) -> JsVal {
        if (a.size() < 2 || !a[1].is_arr()) {
            wp::core::set_error(
                err, WP_ERR_COMPATIBILITY, "Sentinel VM subqueue was not a list", "chatgpt"
            );
            throw std::runtime_error("bad-subqueue");
        }
        JsVal saved = reg_get(JsVal(static_cast<double>(spec_.vm_queue_register)), JsVal::make_array());
        auto copy_q = std::make_shared<JsArray>(*std::get<std::shared_ptr<JsArray>>(a[1].v));
        for (auto &item : *copy_q) {
            if (item.is_arr()) {
                item = JsVal::make_array(*std::get<std::shared_ptr<JsArray>>(item.v));
            }
        }
        reg->set(queue_k, JsVal(copy_q));
        ++try_depth;
        try {
            run_queue();
        } catch (const VmRejection &) {
            --try_depth;
            reg->set(queue_k, saved);
            throw;
        } catch (const std::exception &e) {
            if (err && err->status != WP_OK) {
                --try_depth;
                reg->set(queue_k, saved);
                throw;
            }
            reg_set(a[0], JsVal(std::string("Error: ") + e.what()));
        }
        --try_depth;
        reg->set(queue_k, saved);
        return JsVal::undefined();
    });

    bind_op("branch_defined", [&](const std::vector<JsVal> &a) -> JsVal {
        if (a.size() < 2) return JsVal::undefined();
        if (reg_has(a[0]) && !reg_get(a[0]).is_undefined()) {
            std::vector<JsVal> raw(a.begin() + 2, a.end());
            return invoke(a[1], raw);
        }
        return JsVal::undefined();
    });

    bind_op("bind_method", [&](const std::vector<JsVal> &a) -> JsVal {
        if (a.size() < 3) return JsVal::undefined();
        JsVal member = js_getprop(reg_get(a[1]), reg_get(a[2]), err);
        if (!member.is_fn()) {
            throw JsTypeError("TypeError: " + js_to_string(reg_get(a[2])) + " is not a function");
        }
        reg_set(a[0], std::move(member));
        return JsVal::undefined();
    });

    auto noop = [](const std::vector<JsVal> &) -> JsVal { return JsVal::undefined(); };
    bind_op("noop_25", noop);
    bind_op("noop_26", noop);
    bind_op("noop_28", noop);

    bind_op("sub_or_remove", [&](const std::vector<JsVal> &a) -> JsVal {
        if (a.size() < 2) return JsVal::undefined();
        JsVal cur = reg_get(a[0]);
        JsVal rhs = reg_get(a[1]);
        if (cur.is_arr()) {
            auto &arr = *std::get<std::shared_ptr<JsArray>>(cur.v);
            for (auto it = arr.begin(); it != arr.end(); ++it) {
                if (js_equals(*it, rhs)) {
                    arr.erase(it);
                    break;
                }
            }
        } else {
            reg_set(a[0], JsVal(js_to_number(cur) - js_to_number(rhs)));
        }
        return JsVal::undefined();
    });

    bind_op("lt", [&](const std::vector<JsVal> &a) -> JsVal {
        if (a.size() < 3) return JsVal::undefined();
        reg_set(a[0], JsVal(js_to_number(reg_get(a[1])) < js_to_number(reg_get(a[2]))));
        return JsVal::undefined();
    });

    bind_op("def_subroutine", [&](const std::vector<JsVal> &a) -> JsVal {
        if (a.size() < 3) return JsVal::undefined();
        JsVal fn_dst = a[0];
        JsVal ret_slot = a[1];
        bool has_params = a.size() >= 4 && !a[3].is_nullish();
        std::vector<JsVal> param_slots;
        std::vector<JsVal> body_template;
        if (has_params) {
            if (a[2].is_arr()) param_slots = *std::get<std::shared_ptr<JsArray>>(a[2].v);
            if (a[3].is_arr()) body_template = *std::get<std::shared_ptr<JsArray>>(a[3].v);
        } else {
            if (a[2].is_arr()) body_template = *std::get<std::shared_ptr<JsArray>>(a[2].v);
        }

        reg_set(
            fn_dst,
            JsVal::make_fn(
                "subroutine",
                [&, ret_slot, has_params, param_slots, body_template](
                    const std::vector<JsVal> &call_args
                ) -> JsVal {
                    std::vector<std::pair<std::string, std::optional<JsVal>>> saved_params;
                    if (has_params) {
                        for (std::size_t idx = 0; idx < param_slots.size(); ++idx) {
                            std::string pk = js_to_string(param_slots[idx]);
                            const JsVal *pv = reg->get(pk);
                            saved_params.emplace_back(
                                pk, pv == nullptr ? std::nullopt : std::optional<JsVal>(*pv)
                            );
                            if (idx < call_args.size()) {
                                const JsVal &arg = call_args[idx];
                                if (arg.is_num() && is_whole_num(std::get<double>(arg.v)) &&
                                    reg_has(arg)) {
                                    reg->set(pk, reg_get(arg));
                                } else {
                                    reg->set(pk, arg);
                                }
                            } else {
                                reg->set(pk, JsVal::null_val());
                            }
                        }
                    }
                    JsVal saved_q = reg_get(
                        JsVal(static_cast<double>(spec_.vm_queue_register)), JsVal::make_array()
                    );
                    auto sub_q = std::make_shared<JsArray>(body_template);
                    for (auto &instr : *sub_q) {
                        if (instr.is_arr()) {
                            instr = JsVal::make_array(*std::get<std::shared_ptr<JsArray>>(instr.v));
                        }
                    }
                    reg->set(queue_k, JsVal(sub_q));
                    try {
                        run_queue();
                        JsVal ret_val = reg_get(ret_slot);
                        reg->set(queue_k, saved_q);
                        for (const auto &[pk, prev] : saved_params) {
                            if (prev.has_value()) reg->set(pk, *prev);
                            else reg->remove(pk);
                        }
                        return ret_val;
                    } catch (...) {
                        reg->set(queue_k, saved_q);
                        for (const auto &[pk, prev] : saved_params) {
                            if (prev.has_value()) reg->set(pk, *prev);
                            else reg->remove(pk);
                        }
                        throw;
                    }
                }
            )
        );
        return JsVal::undefined();
    });

    bind_op("mul", [&](const std::vector<JsVal> &a) -> JsVal {
        if (a.size() < 3) return JsVal::undefined();
        reg_set(a[0], JsVal(js_to_number(reg_get(a[1])) * js_to_number(reg_get(a[2]))));
        return JsVal::undefined();
    });

    bind_op("div", [&](const std::vector<JsVal> &a) -> JsVal {
        if (a.size() < 3) return JsVal::undefined();
        double divisor = js_to_number(reg_get(a[2]));
        reg_set(a[0], JsVal(divisor == 0.0 ? 0.0 : js_to_number(reg_get(a[1])) / divisor));
        return JsVal::undefined();
    });

    reg->set(window_k, window_env_ ? JsVal(window_env_) : JsVal::make_object());
    reg->set(key_k, JsVal(key_str));

    auto prog_q = std::make_shared<JsArray>(program);
    for (auto &instr : *prog_q) {
        if (instr.is_arr()) instr = JsVal::make_array(*std::get<std::shared_ptr<JsArray>>(instr.v));
    }
    reg->set(queue_k, JsVal(prog_q));

    try {
        run_queue();
    } catch (const VmRejection &) {
        wp::core::set_error(err, WP_ERR_COMPATIBILITY, "Sentinel VM rejected challenge", "chatgpt");
        return std::nullopt;
    } catch (const std::exception &) {
        if (err == nullptr || err->status == WP_OK) {
            wp::core::set_error(
                err, WP_ERR_COMPATIBILITY, "Sentinel challenge bytecode execution failed",
                "chatgpt"
            );
        }
        return std::nullopt;
    }

    if (!has_resolved || resolved_token.empty()) {
        wp::core::set_error(
            err, WP_ERR_COMPATIBILITY,
            "Sentinel challenge bytecode completed without resolving a token", "chatgpt"
        );
        return std::nullopt;
    }
    return resolved_token;
}

// -----------------------------------------------------------------------------
// SentinelRuntime
// -----------------------------------------------------------------------------

std::string SentinelRuntime::default_user_agent() {
#if defined(_WIN32)
    return "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "
           "(KHTML, like Gecko) Chrome/136.0.0.0 Safari/537.36";
#elif defined(__APPLE__)
    return "Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) AppleWebKit/537.36 "
           "(KHTML, like Gecko) Chrome/136.0.0.0 Safari/537.36";
#else
    return "Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 "
           "(KHTML, like Gecko) Chrome/136.0.0.0 Safari/537.36";
#endif
}

SentinelRuntime::SentinelRuntime(std::string user_agent, SentinelSpec spec)
    : spec_(std::move(spec)),
      user_agent_(user_agent.empty() ? default_user_agent() : std::move(user_agent)),
      sid_(wp::core::providers::generate_uuid_v4()),
      requirements_seed_(js_number_string(random_unit())),
      time_origin_ms_(current_epoch_ms_exact()),
      started_ns_(sentinel_monotonic_ns()),
      data_build_value_(data_build()),
      window_(build_virtual_window(user_agent_, spec_, time_origin_ms_, started_ns_)),
      vm_(std::make_unique<SentinelVM>(window_, spec_)) {}

std::optional<std::string> SentinelRuntime::data_build() const {
    static const std::regex kDataBuildRx(R"(c/[^/]*/_)");
    for (const auto &url : spec_.scripts()) {
        std::smatch m;
        if (std::regex_search(url, m, kDataBuildRx)) {
            return m[0].str();
        }
    }
    return std::nullopt;
}

std::string SentinelRuntime::random_navigator_fingerprint_locked() const {
    if (spec_.navigator_keys.empty()) return "userAgent";
    const std::string &key = spec_.navigator_keys[random_index(spec_.navigator_keys.size())];
    const JsVal *nav = window_ ? window_->get("navigator") : nullptr;
    if (!nav || !nav->is_obj()) return key;
    const JsVal *v = std::get<std::shared_ptr<JsObject>>(nav->v)->get(key);
    if (!v || v->is_nullish()) return key;
    return key + "\xE2\x88\x92" + js_to_string(*v);
}

std::vector<JsVal> SentinelRuntime::build_fingerprint_config_locked() const {
    std::int64_t delta_ns = sentinel_monotonic_ns() - started_ns_;
    if (delta_ns < 0) delta_ns = 0;
    double now_ms = round_3(static_cast<double>(delta_ns) / 1000000.0);

    auto script_urls = spec_.scripts();
    JsVal chosen_script = script_urls.empty()
                              ? JsVal::null_val()
                              : JsVal(script_urls[random_index(script_urls.size())]);
    JsVal build_val = data_build_value_.has_value() ? JsVal(*data_build_value_) : JsVal::null_val();

    std::string langs_joined;
    for (std::size_t i = 0; i < spec_.languages.size(); ++i) {
        if (i > 0) langs_joined.push_back(',');
        langs_joined.append(spec_.languages[i]);
    }

    JsVal doc_key = spec_.document_keys.empty()
                        ? JsVal("cookie")
                        : JsVal(spec_.document_keys[random_index(spec_.document_keys.size())]);
    JsVal win_key = spec_.window_keys.empty()
                        ? JsVal("window")
                        : JsVal(spec_.window_keys[random_index(spec_.window_keys.size())]);

    std::vector<JsVal> cfg;
    cfg.reserve(19 + spec_.window_probe_keys.size());
    cfg.emplace_back(static_cast<double>(spec_.screen_sum));
    cfg.emplace_back(format_js_date());
    cfg.emplace_back(static_cast<double>(spec_.heap_size_limit));
    cfg.emplace_back(random_unit());  // index 3 -> nonce slot
    cfg.emplace_back(user_agent_);
    cfg.push_back(chosen_script);
    cfg.push_back(build_val);
    cfg.emplace_back(spec_.language);
    cfg.emplace_back(std::move(langs_joined));
    cfg.emplace_back(random_unit());  // index 9 -> elapsed slot
    cfg.emplace_back(random_navigator_fingerprint_locked());
    cfg.push_back(doc_key);
    cfg.push_back(win_key);
    cfg.emplace_back(now_ms);
    cfg.emplace_back(sid_);
    cfg.emplace_back(std::string());
    cfg.emplace_back(static_cast<double>(spec_.hardware_concurrency));
    cfg.emplace_back(time_origin_ms_);
    for (const auto &pk : spec_.window_probe_keys) {
        cfg.emplace_back(window_ && window_->has(pk) ? 1.0 : 0.0);
    }
    return cfg;
}

std::optional<std::string> SentinelRuntime::create_initial_proof_locked(wp_error_t *err) {
    if (closed_) {
        wp::core::set_error(err, WP_ERR_INVALID_STATE, "Sentinel runtime is closed", "chatgpt");
        return std::nullopt;
    }
    std::int64_t t0 = sentinel_monotonic_ns();
    auto cfg = build_fingerprint_config_locked();
    auto encoded = solve_pow_context(
        cfg, requirements_seed_, spec_.initial_difficulty, spec_, t0, std::nullopt, err
    );
    if (!encoded.has_value()) return std::nullopt;
    std::string token = spec_.initial_prefix + *encoded + spec_.proof_suffix;
    last_initial_proof_ = token;
    return token;
}

std::optional<std::string> SentinelRuntime::create_initial_proof(wp_error_t *err) {
    std::lock_guard<std::mutex> lock(mu_);
    return create_initial_proof_locked(err);
}

std::optional<std::string> SentinelRuntime::build_requirement_token(
    std::string_view /*persona*/,
    std::string_view /*flow*/,
    std::string_view user_agent,
    wp_error_t *err
) {
    std::lock_guard<std::mutex> lock(mu_);
    if (!user_agent.empty() && user_agent != user_agent_) {
        user_agent_ = std::string(user_agent);
        if (window_) window_->entries.clear();
        window_ = build_virtual_window(user_agent_, spec_, time_origin_ms_, started_ns_);
        vm_ = std::make_unique<SentinelVM>(window_, spec_);
    }
    return create_initial_proof_locked(err);
}

bool SentinelRuntime::validate_supported_challenges(const JsVal &requirements, wp_error_t *err) const {
    if (!requirements.is_obj()) {
        wp::core::set_error(
            err, WP_ERR_COMPATIBILITY, "Sentinel requirements were not an object", "chatgpt"
        );
        return false;
    }
    const auto &obj = std::get<std::shared_ptr<JsObject>>(requirements.v);
    if (const JsVal *e = obj->get("error"); e && is_truthy(*e)) {
        wp::core::set_error(
            err, WP_ERR_COMPATIBILITY, "Sentinel prepare response reported an error", "chatgpt"
        );
        return false;
    }
    if (const JsVal *d = obj->get("detail"); d && is_truthy(*d)) {
        wp::core::set_error(
            err, WP_ERR_COMPATIBILITY, "Sentinel prepare response reported an error", "chatgpt"
        );
        return false;
    }
    for (const auto &[k, v] : obj->entries) {
        if (k == "proofofwork" || k == "turnstile" || k == "so") continue;
        if (v.is_obj()) {
            const JsVal *req = std::get<std::shared_ptr<JsObject>>(v.v)->get("required");
            if (req && req->is_bool() && std::get<bool>(req->v)) {
                wp::core::set_error(
                    err, WP_ERR_COMPATIBILITY, "Unsupported required Sentinel challenge: " + k,
                    "chatgpt"
                );
                return false;
            }
        }
        if (!is_known_requirement_field(k) && (v.is_obj() || v.is_arr())) {
            wp::core::set_error(
                err, WP_ERR_COMPATIBILITY,
                "Unknown structured Sentinel requirement field: " + k, "chatgpt"
            );
            return false;
        }
    }
    return true;
}

std::optional<std::string> SentinelRuntime::execute_so_locked(
    const JsVal &so_val, std::string_view initial_proof, wp_error_t *err
) {
    if (!so_val.is_obj()) {
        wp::core::set_error(
            err, WP_ERR_COMPATIBILITY, "Sentinel session observer field was invalid", "chatgpt"
        );
        return std::nullopt;
    }
    const auto &so_obj = std::get<std::shared_ptr<JsObject>>(so_val.v);
    const JsVal *req_flag = so_obj->get("required");
    if (!req_flag || !req_flag->is_bool()) {
        wp::core::set_error(
            err, WP_ERR_COMPATIBILITY, "Sentinel session observer field was invalid", "chatgpt"
        );
        return std::nullopt;
    }
    if (!std::get<bool>(req_flag->v)) return std::nullopt;

    const JsVal *coll = so_obj->get("collector_dx");
    const JsVal *snap = so_obj->get("snapshot_dx");
    bool has_snap = snap && snap->is_str() &&
                    std::any_of(std::get<std::string>(snap->v).begin(),
                                std::get<std::string>(snap->v).end(),
                                [](unsigned char c) { return !std::isspace(c); });
    if (coll && coll->is_str()) {
        const auto &cdx = std::get<std::string>(coll->v);
        if (std::any_of(cdx.begin(), cdx.end(), [](unsigned char c) { return !std::isspace(c); })) {
            auto cres = vm_->execute(cdx, initial_proof, true, err);
            if (!cres.has_value()) return std::nullopt;
            if (!has_snap) return cres;
        }
    }
    if (!has_snap) {
        wp::core::set_error(
            err, WP_ERR_COMPATIBILITY, "Sentinel session observer challenge is missing bytecode",
            "chatgpt"
        );
        return std::nullopt;
    }
    return vm_->execute(std::get<std::string>(snap->v), initial_proof, false, err);
}

std::optional<SentinelTokensBundle> SentinelRuntime::solve_challenge(
    std::string_view req_json,
    std::string_view user_agent,
    std::string_view cached_token,
    wp_error_t *err
) {
    auto parsed = js_json_parse(req_json, err);
    if (!parsed.has_value() || !parsed->is_obj()) {
        wp::core::set_error(
            err, WP_ERR_COMPATIBILITY, "Sentinel prepare returned an invalid response", "chatgpt"
        );
        return std::nullopt;
    }

    std::lock_guard<std::mutex> lock(mu_);
    if (closed_) {
        wp::core::set_error(err, WP_ERR_INVALID_STATE, "Sentinel runtime is closed", "chatgpt");
        return std::nullopt;
    }
    if (!user_agent.empty() && user_agent != user_agent_) {
        user_agent_ = std::string(user_agent);
        if (window_) window_->entries.clear();
        window_ = build_virtual_window(user_agent_, spec_, time_origin_ms_, started_ns_);
        vm_ = std::make_unique<SentinelVM>(window_, spec_);
    }

    if (!validate_supported_challenges(*parsed, err)) return std::nullopt;
    const auto &req_obj = std::get<std::shared_ptr<JsObject>>(parsed->v);

    std::string initial;
    if (!cached_token.empty()) {
        initial = std::string(cached_token);
    } else if (last_initial_proof_.has_value()) {
        initial = *last_initial_proof_;
    } else {
        auto gen = create_initial_proof_locked(err);
        if (!gen.has_value()) return std::nullopt;
        initial = *gen;
    }

    std::string prepare_token;
    if (const JsVal *pt = req_obj->get("prepare_token"); pt && pt->is_str()) {
        prepare_token = std::get<std::string>(pt->v);
    } else if (const JsVal *t = req_obj->get("token"); t && t->is_str()) {
        prepare_token = std::get<std::string>(t->v);
    }

    std::string proof;
    const JsVal *pow_v = req_obj->get("proofofwork");
    if (pow_v && pow_v->is_obj()) {
        const JsVal *pow_req = std::get<std::shared_ptr<JsObject>>(pow_v->v)->get("required");
        if (pow_req && pow_req->is_bool() && std::get<bool>(pow_req->v)) {
            auto enf = generate_enforcement_proof(initial, *parsed, spec_, err);
            if (!enf.has_value()) return std::nullopt;
            proof = *enf;
        } else if (pow_req && pow_req->is_bool() && !std::get<bool>(pow_req->v)) {
            proof = initial;
        } else {
            wp::core::set_error(
                err, WP_ERR_COMPATIBILITY, "Sentinel proof-of-work challenge was invalid", "chatgpt"
            );
            return std::nullopt;
        }
    } else if (pow_v == nullptr || pow_v->is_null()) {
        proof = initial;
    } else {
        wp::core::set_error(
            err, WP_ERR_COMPATIBILITY, "Sentinel proof-of-work challenge was invalid", "chatgpt"
        );
        return std::nullopt;
    }

    std::optional<std::string> turnstile;
    const JsVal *ts_v = req_obj->get("turnstile");
    if (ts_v && ts_v->is_obj()) {
        const auto &ts_obj = std::get<std::shared_ptr<JsObject>>(ts_v->v);
        const JsVal *ts_req = ts_obj->get("required");
        if (ts_req && ts_req->is_bool() && std::get<bool>(ts_req->v)) {
            const JsVal *dx = ts_obj->get("dx");
            if (!dx || !dx->is_str() || std::get<std::string>(dx->v).empty()) {
                wp::core::set_error(
                    err, WP_ERR_COMPATIBILITY, "Sentinel turnstile challenge is missing bytecode (dx)",
                    "chatgpt"
                );
                return std::nullopt;
            }
            auto ts_out = vm_->execute(std::get<std::string>(dx->v), initial, false, err);
            if (!ts_out.has_value()) return std::nullopt;
            turnstile = *ts_out;
        } else if (!ts_req || !ts_req->is_bool()) {
            wp::core::set_error(
                err, WP_ERR_COMPATIBILITY, "Sentinel turnstile field was invalid", "chatgpt"
            );
            return std::nullopt;
        }
    } else if (ts_v != nullptr && !ts_v->is_null()) {
        wp::core::set_error(
            err, WP_ERR_COMPATIBILITY, "Sentinel turnstile field was invalid", "chatgpt"
        );
        return std::nullopt;
    }

    std::optional<std::string> so_token;
    if (const JsVal *so_v = req_obj->get("so"); so_v && !so_v->is_null()) {
        const JsVal *so_req =
            so_v->is_obj() ? std::get<std::shared_ptr<JsObject>>(so_v->v)->get("required") : nullptr;
        if (!so_req || !so_req->is_bool()) {
            wp::core::set_error(
                err, WP_ERR_COMPATIBILITY, "Sentinel session observer field was invalid", "chatgpt"
            );
            return std::nullopt;
        }
        if (std::get<bool>(so_req->v)) {
            auto s = execute_so_locked(*so_v, initial, err);
            if (!s.has_value() || s->empty()) {
                if (err && err->status == WP_OK) {
                    wp::core::set_error(
                        err, WP_ERR_COMPATIBILITY,
                        "Sentinel session observer challenge returned no token", "chatgpt"
                    );
                }
                return std::nullopt;
            }
            so_token = *s;
        }
    }

    SentinelTokensBundle bundle;
    bundle.initial_proof = std::move(initial);
    bundle.prepare_token = std::move(prepare_token);
    bundle.proof_token = std::move(proof);
    bundle.turnstile_token = std::move(turnstile);
    bundle.so_token = std::move(so_token);
    return bundle;
}

bool SentinelRuntime::prepare_turn_build_request(
    std::string_view base_url,
    const std::vector<std::pair<std::string, std::string>> &headers,
    std::string_view flow,
    std::string_view cached_token,
    bool force_refresh,
    std::string &out_initial,
    std::string &out_url,
    std::vector<std::pair<std::string, std::string>> &out_headers,
    std::string &out_body,
    wp_error_t *err
) {
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (closed_) {
            wp::core::set_error(err, WP_ERR_INVALID_STATE, "Sentinel runtime is closed", "chatgpt");
            return false;
        }
        if (!force_refresh && !cached_token.empty()) {
            out_initial = std::string(cached_token);
        } else {
            auto gen = create_initial_proof_locked(err);
            if (!gen.has_value()) return false;
            out_initial = *gen;
        }
    }

    json::JsonBuilder jb;
    auto *root = jb.make_root_obj();
    jb.obj_add_str(root, "p", out_initial);
    if (!flow.empty()) jb.obj_add_str(root, "flow", flow);
    auto body = jb.dump();
    if (!body.has_value()) {
        wp::core::set_error(err, WP_ERR_OUT_OF_MEMORY, "Failed to encode Sentinel prepare payload");
        return false;
    }
    out_body = std::move(*body);

    out_url.assign(base_url);
    while (!out_url.empty() && out_url.back() == '/') out_url.pop_back();
    if (out_url.empty()) out_url = "https://chatgpt.com";
    out_url.append("/backend-api/sentinel/chat-requirements/prepare");

    out_headers = headers;
    out_headers.emplace_back("Content-Type", "application/json");
    out_headers.emplace_back("Accept", "application/json");
    return true;
}

std::optional<SentinelTokensBundle> SentinelRuntime::prepare_turn(
    wp_transport_t *transport,
    std::string_view base_url,
    const std::vector<std::pair<std::string, std::string>> &headers,
    const std::map<std::string, std::string> &cookies,
    std::string_view flow,
    std::string_view cached_token,
    bool force_refresh,
    wp_cancel_token_t *cancel,
    wp_error_t *err
) {
    if (transport == nullptr) {
        wp::core::set_error(
            err, WP_ERR_INVALID_ARG, "transport must not be null for Sentinel prepare_turn", "chatgpt"
        );
        return std::nullopt;
    }

    std::string initial;
    std::string url;
    std::vector<std::pair<std::string, std::string>> req_headers;
    std::string body;
    if (!prepare_turn_build_request(
            base_url, headers, flow, cached_token, force_refresh, initial, url, req_headers, body, err
        )) {
        return std::nullopt;
    }

    providers::HttpRespGuard resp;
    if (providers::http_send_raw(
            transport, "POST", url, req_headers, cookies, body, true, cancel, resp, nullptr, err
        ) != WP_OK) {
        return std::nullopt;
    }
    auto bundle = solve_challenge(resp.text(), {}, initial, err);
    if (!bundle.has_value()) return std::nullopt;
    if (bundle->prepare_token.empty()) {
        wp::core::set_error(
            err, WP_ERR_COMPATIBILITY, "Sentinel did not return required enforcement tokens", "chatgpt"
        );
        return std::nullopt;
    }
    return bundle;
}

async::Task<std::optional<SentinelTokensBundle>> SentinelRuntime::prepare_turn_async(
    std::shared_ptr<SentinelRuntime> self,
    wp_transport_t *transport,
    std::string base_url,
    std::vector<std::pair<std::string, std::string>> headers,
    std::map<std::string, std::string> cookies,
    std::string flow,
    std::string cached_token,
    bool force_refresh,
    wp_cancel_token_t *cancel,
    wp_error_t *err
) {
    if (!self || transport == nullptr) {
        wp::core::set_error(
            err, WP_ERR_INVALID_ARG, "transport must not be null for Sentinel prepare_turn", "chatgpt"
        );
        co_return std::nullopt;
    }

    std::string initial;
    std::string url;
    std::vector<std::pair<std::string, std::string>> req_headers;
    std::string body;
    if (!self->prepare_turn_build_request(
            base_url, headers, flow, cached_token, force_refresh, initial, url, req_headers, body, err
        )) {
        co_return std::nullopt;
    }

    providers::HttpRespGuard resp;
    if ((co_await providers::http_send_raw_async(
            transport, "POST", std::move(url), std::move(req_headers), std::move(cookies),
            std::move(body), true, cancel, resp, nullptr, err
        )) != WP_OK) {
        co_return std::nullopt;
    }

    struct SolveResult {
        std::optional<SentinelTokensBundle> bundle;
        wp_status_t status = WP_OK;
        std::string message;
        int http_status = 0;
    };
    std::string req_json(resp.text());
    auto *reactor = co_await async::current_reactor();
    std::shared_ptr<concurrency::CancelTokenState> cancel_state =
        cancel ? cancel->state : nullptr;

    SolveResult res = co_await async::offload_cpu(
        *reactor,
        [self, req_json = std::move(req_json), initial = std::move(initial)]() -> SolveResult {
            wp_error_t local_err;
            wp_error_init(&local_err);
            SolveResult out;
            out.bundle = self->solve_challenge(req_json, {}, initial, &local_err);
            if (!out.bundle.has_value()) {
                out.status = local_err.status != WP_OK ? local_err.status : WP_ERR_COMPATIBILITY;
                if (local_err.message != nullptr && local_err.message_len > 0) {
                    out.message.assign(local_err.message, local_err.message_len);
                }
                out.http_status = local_err.http_status;
            }
            wp_error_reset(&local_err);
            return out;
        },
        cancel_state
    );

    if (cancel_state && cancel_state->is_cancelled()) {
        wp::core::set_error(err, WP_ERR_CANCELLED, "Operation cancelled", "chatgpt");
        co_return std::nullopt;
    }
    if (!res.bundle.has_value()) {
        wp::core::set_error(
            err,
            res.status != WP_OK ? res.status : WP_ERR_COMPATIBILITY,
            res.message.empty() ? std::string_view("Sentinel challenge solve failed")
                                : std::string_view(res.message),
            "chatgpt",
            res.http_status
        );
        co_return std::nullopt;
    }
    if (res.bundle->prepare_token.empty()) {
        wp::core::set_error(
            err, WP_ERR_COMPATIBILITY, "Sentinel did not return required enforcement tokens", "chatgpt"
        );
        co_return std::nullopt;
    }
    co_return std::move(res.bundle);
}

void SentinelRuntime::clear() {
    std::lock_guard<std::mutex> lock(mu_);
    last_initial_proof_.reset();
    if (!closed_) {
        if (window_) window_->entries.clear();
        window_ = build_virtual_window(user_agent_, spec_, time_origin_ms_, started_ns_);
        vm_ = std::make_unique<SentinelVM>(window_, spec_);
    }
}

void SentinelRuntime::close() {
    std::lock_guard<std::mutex> lock(mu_);
    closed_ = true;
    last_initial_proof_.reset();
    if (window_) window_->entries.clear();
    window_.reset();
    vm_.reset();
}

bool SentinelRuntime::is_closed() const {
    std::lock_guard<std::mutex> lock(mu_);
    return closed_;
}

std::string SentinelRuntime::serialize_bundle_json(const SentinelTokensBundle &bundle) {
    json::JsonBuilder jb;
    auto *root = jb.make_root_obj();
    jb.obj_add_str(root, "initial_proof", bundle.initial_proof);
    jb.obj_add_str(root, "prepare_token", bundle.prepare_token);
    jb.obj_add_str(root, "proof_token", bundle.proof_token);
    if (bundle.turnstile_token.has_value()) {
        jb.obj_add_str(root, "turnstile_token", *bundle.turnstile_token);
    }
    if (bundle.so_token.has_value()) {
        jb.obj_add_str(root, "so_token", *bundle.so_token);
    }
    auto *hdrs = jb.new_obj();
    if (!bundle.prepare_token.empty()) {
        jb.obj_add_str(hdrs, "openai-sentinel-chat-requirements-prepare-token", bundle.prepare_token);
    }
    if (!bundle.proof_token.empty()) {
        jb.obj_add_str(hdrs, "openai-sentinel-proof-token", bundle.proof_token);
    }
    if (bundle.turnstile_token.has_value() && !bundle.turnstile_token->empty()) {
        jb.obj_add_str(hdrs, "openai-sentinel-turnstile-token", *bundle.turnstile_token);
    }
    if (bundle.so_token.has_value() && !bundle.so_token->empty()) {
        jb.obj_add_str(hdrs, "openai-sentinel-so-token", *bundle.so_token);
    }
    jb.obj_add_val(root, "headers", hdrs);
    return jb.dump().value_or("{}");
}

}  // namespace wp::core::sentinel
