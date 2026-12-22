#include "matcher.hpp"

#include <fstream>

#include "../common/fs_util.hpp"
#include "json/json.hpp"

namespace wp::replay {

std::string TapeMatcher::strip_query(const std::string &p) {
    size_t q = p.find('?');
    return q == std::string::npos ? p : p.substr(0, q);
}

bool TapeMatcher::load_jsonl(const std::filesystem::path &path, std::string &err) {
    std::ifstream in(path);
    if (!in.is_open()) {
        err = "Cannot open tape file: " + path.string();
        return false;
    }
    std::string line;
    std::lock_guard<std::mutex> lock(mu_);
    while (std::getline(in, line)) {
        if (line.empty()) continue;
        auto doc = wp::core::json::JsonDoc::parse(line, nullptr);
        if (!doc.has_value() || !yyjson_is_obj(doc->root())) continue;
        yyjson_val *r = doc->root();
        TapeEntry e;
        e.seq = static_cast<uint64_t>(
            wp::core::json::JsonDoc::as_i64(yyjson_obj_get(r, "seq")).value_or(0)
        );
        e.scenario = std::string(
            wp::core::json::JsonDoc::as_str(yyjson_obj_get(r, "scenario")).value_or("default")
        );
        e.kind = std::string(
            wp::core::json::JsonDoc::as_str(yyjson_obj_get(r, "kind")).value_or("http")
        );
        if (yyjson_val *req = yyjson_obj_get(r, "req"); yyjson_is_obj(req)) {
            e.method = std::string(
                wp::core::json::JsonDoc::as_str(yyjson_obj_get(req, "method")).value_or("GET")
            );
            e.path = std::string(
                wp::core::json::JsonDoc::as_str(yyjson_obj_get(req, "path")).value_or("/")
            );
            e.base_path = strip_query(e.path);
        }
        if (yyjson_val *resp = yyjson_obj_get(r, "resp"); yyjson_is_obj(resp)) {
            e.status = static_cast<uint32_t>(
                wp::core::json::JsonDoc::as_i64(yyjson_obj_get(resp, "status")).value_or(200)
            );
            if (yyjson_val *hdrs = yyjson_obj_get(resp, "headers"); yyjson_is_arr(hdrs)) {
                size_t i = 0, m = 0;
                yyjson_val *pair = nullptr;
                yyjson_arr_foreach(hdrs, i, m, pair) {
                    if (!yyjson_is_arr(pair) || yyjson_arr_size(pair) < 2) continue;
                    auto k = wp::core::json::JsonDoc::as_str(yyjson_arr_get(pair, 0));
                    auto v = wp::core::json::JsonDoc::as_str(yyjson_arr_get(pair, 1));
                    if (k && v) e.headers.emplace_back(std::string(*k), std::string(*v));
                }
            }
            if (auto b64 = wp::core::json::JsonDoc::as_str(yyjson_obj_get(resp, "body_b64"))) {
                e.body = wp::live::base64_decode(*b64);
            }
            if (yyjson_val *chunks = yyjson_obj_get(resp, "chunks"); yyjson_is_arr(chunks)) {
                size_t i = 0, m = 0;
                yyjson_val *ch = nullptr;
                yyjson_arr_foreach(chunks, i, m, ch) {
                    if (!yyjson_is_obj(ch)) continue;
                    uint32_t delay = static_cast<uint32_t>(
                        wp::core::json::JsonDoc::as_i64(yyjson_obj_get(ch, "delay_ms")).value_or(0)
                    );
                    auto b64 = wp::core::json::JsonDoc::as_str(yyjson_obj_get(ch, "data_b64"));
                    e.chunks.push_back(ReplayChunk{
                        delay,
                        b64 ? wp::live::base64_decode(*b64) : std::string(),
                    });
                }
            }
        }
        if (yyjson_val *frames = yyjson_obj_get(r, "frames"); yyjson_is_arr(frames)) {
            size_t i = 0, m = 0;
            yyjson_val *f = nullptr;
            yyjson_arr_foreach(frames, i, m, f) {
                if (!yyjson_is_obj(f)) continue;
                auto dir = wp::core::json::JsonDoc::as_str(yyjson_obj_get(f, "dir")).value_or("in");
                uint32_t flags = static_cast<uint32_t>(
                    wp::core::json::JsonDoc::as_i64(yyjson_obj_get(f, "flags")).value_or(1)
                );
                uint32_t delay = static_cast<uint32_t>(
                    wp::core::json::JsonDoc::as_i64(yyjson_obj_get(f, "delay_ms")).value_or(0)
                );
                auto b64 = wp::core::json::JsonDoc::as_str(yyjson_obj_get(f, "data_b64"));
                e.ws_frames.push_back(ReplayWsFrame{
                    dir == "in",
                    flags,
                    delay,
                    b64 ? wp::live::base64_decode(*b64) : std::string(),
                });
            }
        }
        entries_.push_back(std::move(e));
    }
    return true;
}

void TapeMatcher::reset() {
    std::lock_guard<std::mutex> lock(mu_);
    for (auto &e : entries_) e.consumed = false;
}

namespace {

bool is_hex_ch(char c) noexcept {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

bool is_uuid_segment(std::string_view seg) noexcept {
    if (seg.size() != 36) return false;
    for (size_t i = 0; i < 36; ++i) {
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (seg[i] != '-') return false;
        } else if (!is_hex_ch(seg[i])) {
            return false;
        }
    }
    return true;
}

std::string normalize_dynamic_path(std::string_view base) {
    std::string out;
    out.reserve(base.size());
    size_t i = 0;
    while (i < base.size()) {
        size_t slash = base.find('/', i);
        size_t end = (slash == std::string_view::npos) ? base.size() : slash;
        std::string_view seg = base.substr(i, end - i);
        if (is_uuid_segment(seg)) out += "{uuid}";
        else out.append(seg);
        if (slash == std::string_view::npos) break;
        out.push_back('/');
        i = slash + 1;
    }
    return out;
}

}  // namespace

std::optional<TapeEntry> TapeMatcher::match_http(
    const std::string &method, const std::string &path_and_query
) {
    std::string base = strip_query(path_and_query);
    std::string norm = normalize_dynamic_path(base);
    std::lock_guard<std::mutex> lock(mu_);
    // For Gemini GET /app, ignore earlier transient bootstrap responses lacking SNlM0e if a valid one exists.
    const bool prefer_snlm0e = (method == "GET" && base == "/app") &&
        std::any_of(entries_.begin(), entries_.end(), [](const TapeEntry &e) {
            return e.kind != "ws_session" && e.method == "GET" && e.base_path == "/app" &&
                   e.body.find("SNlM0e") != std::string::npos;
        });
    auto usable = [prefer_snlm0e](const TapeEntry &e) {
        return !prefer_snlm0e || e.body.find("SNlM0e") != std::string::npos;
    };
    // 1. Exact unconsumed method + path+query match.
    for (auto &e : entries_) {
        if (e.consumed || e.kind == "ws_session" || !usable(e)) continue;
        if (e.method == method && e.path == path_and_query) {
            e.consumed = true;
            return e;
        }
    }
    // 2. Unconsumed method + base_path match (handles dynamic query/cursors).
    for (auto &e : entries_) {
        if (e.consumed || e.kind == "ws_session" || !usable(e)) continue;
        if (e.method == method && e.base_path == base) {
            e.consumed = true;
            return e;
        }
    }
    // 3. Re-use last matching base_path entry (allows multiple languages to replay without reset).
    for (auto it = entries_.rbegin(); it != entries_.rend(); ++it) {
        if (it->kind == "ws_session" || !usable(*it)) continue;
        if (it->method == method && it->base_path == base) {
            return *it;
        }
    }
    // 4. Normalized UUID segment fallback (e.g. Claude /chat_conversations/<uuid>/completion across 4 bindings).
    if (norm.find("{uuid}") != std::string::npos) {
        for (auto it = entries_.rbegin(); it != entries_.rend(); ++it) {
            if (it->kind == "ws_session" || it->method != method || !usable(*it)) continue;
            if (normalize_dynamic_path(it->base_path) == norm) {
                return *it;
            }
        }
    }
    return std::nullopt;
}

std::optional<TapeEntry> TapeMatcher::match_ws(const std::string &path_and_query) {
    std::string base = strip_query(path_and_query);
    std::lock_guard<std::mutex> lock(mu_);
    for (auto &e : entries_) {
        if (e.kind != "ws_session" || e.consumed) continue;
        if (e.base_path == base) {
            e.consumed = true;
            return e;
        }
    }
    for (auto &e : entries_) {
        if (e.kind == "ws_session" && e.base_path == base) return e;
    }
    return std::nullopt;
}

}  // namespace wp::replay
