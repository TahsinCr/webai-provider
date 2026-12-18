#include "webaiprovider/details.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

#include "error.hpp"
#include "json/json.hpp"
#include "memory.hpp"
#include "webaiprovider/types.h"

namespace {

using wp::core::Allocator;
using wp::core::set_error;
using wp::core::json::JsonBuilder;
using wp::core::json::JsonDoc;

std::string_view sv(wp_str_view_t v) noexcept {
    return (v.data != nullptr && v.len > 0) ? std::string_view(v.data, v.len) : std::string_view{};
}

bool is_md_punctuation(char c) noexcept {
    unsigned char uc = static_cast<unsigned char>(c);
    return (uc >= 33 && uc <= 47) || (uc >= 58 && uc <= 64) ||
           (uc >= 91 && uc <= 96) || (uc >= 123 && uc <= 126);
}

bool is_escaped_at(std::string_view s, size_t i) noexcept {
    return i + 1 < s.size() && s[i] == '\\' && is_md_punctuation(s[i + 1]);
}

std::string unescape_md(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
        if (is_escaped_at(s, i)) {
            out.push_back(s[i + 1]);
            i += 2;
        } else {
            out.push_back(s[i++]);
        }
    }
    return out;
}

std::string clean_text(std::string_view raw, size_t max_codepoints) {
    std::string collapsed;
    collapsed.reserve(raw.size());
    bool pending_space = false;
    for (unsigned char c : raw) {
        if (c < 0x20 || c == 0x7f) continue;
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v') {
            if (!collapsed.empty()) pending_space = true;
            continue;
        }
        if (pending_space) {
            collapsed.push_back(' ');
            pending_space = false;
        }
        collapsed.push_back(static_cast<char>(c));
    }
    if (max_codepoints == 0) return collapsed;

    size_t cp = 0;
    size_t i = 0;
    while (i < collapsed.size() && cp < max_codepoints) {
        unsigned char b = static_cast<unsigned char>(collapsed[i]);
        size_t adv = 1;
        if ((b & 0xe0) == 0xc0) adv = 2;
        else if ((b & 0xf0) == 0xe0) adv = 3;
        else if ((b & 0xf8) == 0xf0) adv = 4;
        if (i + adv > collapsed.size()) break;
        i += adv;
        cp += 1;
    }
    collapsed.resize(i);
    return collapsed;
}

bool valid_web_link(std::string_view url) noexcept {
    if (url.empty() || url.size() > 8192) return false;
    size_t scheme_len = 0;
    auto eq_ci = [](std::string_view a, std::string_view b) {
        if (a.size() != b.size()) return false;
        for (size_t i = 0; i < a.size(); ++i) {
            if (std::tolower(static_cast<unsigned char>(a[i])) !=
                std::tolower(static_cast<unsigned char>(b[i]))) {
                return false;
            }
        }
        return true;
    };
    if (url.size() > 7 && eq_ci(url.substr(0, 7), "http://")) scheme_len = 7;
    else if (url.size() > 8 && eq_ci(url.substr(0, 8), "https://")) scheme_len = 8;
    else return false;

    for (unsigned char c : url) {
        if (c <= 0x20 || c == 0x7f || c == '\\') return false;
    }
    std::string_view rest = url.substr(scheme_len);
    size_t auth_end = rest.find_first_of("/?#");
    std::string_view authority = rest.substr(0, auth_end);
    if (authority.empty()) return false;
    if (authority.find('@') != std::string_view::npos) return false;
    if (authority.front() == ':') return false;
    if (authority.front() == '[') {
        size_t rb = authority.find(']');
        if (rb == std::string_view::npos || rb <= 1) return false;
    }
    return true;
}

bool is_valid_control_free_id(std::string_view s, size_t max_chars = 256, size_t max_bytes = 512) noexcept {
    if (s.empty() || s.size() > max_bytes) return false;
    size_t cp = 0;
    for (size_t i = 0; i < s.size();) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        if (c < 0x20 || c == 0x7f) return false;
        size_t adv = 1;
        if ((c & 0xe0) == 0xc0) adv = 2;
        else if ((c & 0xf0) == 0xe0) adv = 3;
        else if ((c & 0xf8) == 0xf0) adv = 4;
        if (i + adv > s.size()) return false;
        i += adv;
        if (++cp > max_chars) return false;
    }
    return true;
}

bool is_valid_media_type(std::string_view s) noexcept {
    if (s.empty() || s.size() > 120) return false;
    auto ok_ch = [](unsigned char c) {
        return std::isalnum(c) || c == '_' || c == '!' || c == '#' || c == '$' ||
               c == '&' || c == '^' || c == '.' || c == '+' || c == '-';
    };
    size_t slash = s.find('/');
    if (slash == std::string_view::npos || slash == 0 || slash + 1 >= s.size()) return false;
    for (size_t i = 0; i < slash; ++i) {
        if (!ok_ch(static_cast<unsigned char>(s[i]))) return false;
    }
    for (size_t i = slash + 1; i < s.size(); ++i) {
        if (!ok_ch(static_cast<unsigned char>(s[i]))) return false;
    }
    return true;
}

std::optional<std::string> sandbox_name(std::string_view url) {
    constexpr std::string_view kPrefix = "sandbox:/mnt/data/";
    if (!url.starts_with(kPrefix)) return std::nullopt;
    std::string_view tail = url.substr(kPrefix.size());
    size_t q = tail.find_first_of("?#");
    if (q != std::string_view::npos) tail = tail.substr(0, q);

    std::string decoded;
    decoded.reserve(tail.size());
    for (size_t i = 0; i < tail.size(); ++i) {
        if (tail[i] == '%') {
            if (i + 2 >= tail.size()) return std::nullopt;
            auto hex = [](char c) -> int {
                if (c >= '0' && c <= '9') return c - '0';
                if (c >= 'a' && c <= 'f') return c - 'a' + 10;
                if (c >= 'A' && c <= 'F') return c - 'A' + 10;
                return -1;
            };
            int hi = hex(tail[i + 1]);
            int lo = hex(tail[i + 2]);
            if (hi < 0 || lo < 0) return std::nullopt;
            decoded.push_back(static_cast<char>((hi << 4) | lo));
            i += 2;
        } else {
            decoded.push_back(tail[i]);
        }
    }
    if (decoded.empty()) return std::nullopt;
    for (unsigned char c : decoded) {
        if (c < 0x20 || c == 0x7f || c == '\\') return std::nullopt;
    }
    std::string last_seg;
    size_t pos = 0;
    while (pos <= decoded.size()) {
        size_t slash = decoded.find('/', pos);
        std::string_view seg = (slash == std::string_view::npos)
                                   ? std::string_view(decoded).substr(pos)
                                   : std::string_view(decoded).substr(pos, slash - pos);
        if (seg.empty() || seg == "." || seg == "..") return std::nullopt;
        last_seg.assign(seg);
        if (slash == std::string_view::npos) break;
        pos = slash + 1;
    }
    return last_seg;
}

std::optional<std::pair<std::string, size_t>> parse_md_destination(std::string_view line, size_t start) {
    size_t i = start;
    auto skip_ws = [&]() {
        while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) ++i;
    };
    skip_ws();
    const bool angle = (i < line.size() && line[i] == '<');
    if (angle) ++i;
    const size_t from = i;
    int depth = 0;
    while (i < line.size() && i - from <= 8192) {
        char c = line[i];
        if (is_escaped_at(line, i)) {
            i += 2;
            continue;
        }
        if (angle) {
            if (c == '>') break;
        } else {
            if ((c == ')' && depth == 0) || c == ' ' || c == '\t' || c == '\r' || c == '\n') break;
        }
        if (c == '<' || c == '>') return std::nullopt;
        if (!angle && c == '(') {
            if (++depth > 16) return std::nullopt;
        } else if (!angle && c == ')') {
            --depth;
        }
        ++i;
    }
    if (depth != 0 || i == from || i - from > 8192) return std::nullopt;
    std::string url = unescape_md(line.substr(from, i - from));
    for (unsigned char c : url) {
        if (c <= 0x20 || c == 0x7f || c == '\\') return std::nullopt;
    }
    if (angle) {
        if (i >= line.size() || line[i++] != '>') return std::nullopt;
    }
    const size_t stop = i;
    skip_ws();
    if (i > stop && i < line.size() && (line[i] == '"' || line[i] == '\'' || line[i] == '(')) {
        const char close_ch = (line[i] == '(') ? ')' : line[i];
        const size_t title_start = ++i;
        while (i < line.size() && line[i] != close_ch && i - title_start <= 1024) {
            i += is_escaped_at(line, i) ? 2 : 1;
        }
        if (i - title_start > 1024 || i >= line.size() || line[i++] != close_ch) {
            return std::nullopt;
        }
        skip_ws();
    }
    if (i < line.size() && line[i] == ')') {
        return std::make_pair(std::move(url), i + 1);
    }
    return std::nullopt;
}

struct MdLink {
    std::string label;
    std::string url;
    bool is_image = false;
};

std::vector<MdLink> scan_markdown_impl(std::string_view text) {
    std::vector<MdLink> out;
    char fence_ch = 0;
    size_t fence_len = 0;

    for (size_t pos = 0; pos < text.size();) {
        size_t nl = text.find('\n', pos);
        std::string_view line =
            (nl == std::string_view::npos) ? text.substr(pos) : text.substr(pos, nl - pos);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        pos = (nl == std::string_view::npos) ? text.size() : nl + 1;

        size_t lead = 0;
        while (lead < line.size() && lead < 3 && line[lead] == ' ') ++lead;
        char marker_ch = 0;
        size_t marker_len = 0;
        if (lead < line.size() && (line[lead] == '`' || line[lead] == '~')) {
            char ch = line[lead];
            size_t j = lead;
            while (j < line.size() && line[j] == ch) ++j;
            if (j - lead >= 3) {
                marker_ch = ch;
                marker_len = j - lead;
            }
        }
        if (fence_ch != 0) {
            if (marker_ch == fence_ch && marker_len >= fence_len) {
                std::string_view rem = line.substr(lead + marker_len);
                bool all_ws = true;
                for (unsigned char c : rem) {
                    if (c != ' ' && c != '\t') {
                        all_ws = false;
                        break;
                    }
                }
                if (all_ws) {
                    fence_ch = 0;
                    fence_len = 0;
                }
            }
            continue;
        }
        if (marker_ch != 0) {
            // Single-line fenced opener without closing ticks in opener for backtick fences
            bool has_extra_tick = false;
            if (marker_ch == '`') {
                has_extra_tick = line.substr(lead + marker_len).find('`') != std::string_view::npos;
            }
            if (!has_extra_tick) {
                fence_ch = marker_ch;
                fence_len = marker_len;
                continue;
            }
        }
        if (line.find("](") == std::string_view::npos) continue;

        struct LabelStart {
            size_t idx;
            bool is_image;
        };
        std::vector<LabelStart> labels;
        for (size_t i = 0; i < line.size();) {
            if (is_escaped_at(line, i)) {
                i += 2;
                continue;
            }
            char c = line[i++];
            if (c == '`') {
                const size_t from = i - 1;
                while (i < line.size() && line[i] == '`') ++i;
                std::string_view ticks = line.substr(from, i - from);
                size_t close_pos = line.find(ticks, i);
                if (close_pos == std::string_view::npos) break;
                i = close_pos + ticks.size();
            } else if (c == '[') {
                bool img = (i >= 2 && line[i - 2] == '!' && !(i >= 3 && line[i - 3] == '\\'));
                if (labels.size() == 16) labels.clear();
                labels.push_back({i, img});
            } else if (c == ']' && !labels.empty()) {
                LabelStart ls = labels.back();
                labels.pop_back();
                if (i >= line.size() || line[i] != '(' || (i - ls.idx) > 1025) continue;
                auto dest = parse_md_destination(line, i + 1);
                if (!dest.has_value()) continue;
                out.push_back({
                    unescape_md(line.substr(ls.idx, i - 1 - ls.idx)),
                    std::move(dest->first),
                    ls.is_image,
                });
                i = dest->second;
                labels.clear();
            }
        }
    }
    return out;
}

std::string url_host_lower(std::string_view url) {
    size_t p = url.find("://");
    if (p == std::string_view::npos) return {};
    std::string_view rest = url.substr(p + 3);
    size_t end = rest.find_first_of("/?#");
    std::string out(rest.substr(0, end));
    for (char &c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

std::string url_last_path_segment(std::string_view url) {
    size_t p = url.find("://");
    if (p == std::string_view::npos) return {};
    std::string_view rest = url.substr(p + 3);
    size_t slash = rest.find('/');
    if (slash == std::string_view::npos) return {};
    rest = rest.substr(slash);
    size_t q = rest.find_first_of("?#");
    if (q != std::string_view::npos) rest = rest.substr(0, q);
    // Basic percent-decode for filename readability
    std::string decoded;
    decoded.reserve(rest.size());
    for (size_t i = 0; i < rest.size(); ++i) {
        if (rest[i] == '%' && i + 2 < rest.size()) {
            auto hex = [](char c) -> int {
                if (c >= '0' && c <= '9') return c - '0';
                if (c >= 'a' && c <= 'f') return c - 'a' + 10;
                if (c >= 'A' && c <= 'F') return c - 'A' + 10;
                return -1;
            };
            int hi = hex(rest[i + 1]);
            int lo = hex(rest[i + 2]);
            if (hi >= 0 && lo >= 0) {
                decoded.push_back(static_cast<char>((hi << 4) | lo));
                i += 2;
                continue;
            }
        }
        decoded.push_back(rest[i]);
    }
    size_t last = decoded.rfind('/');
    std::string seg = (last == std::string::npos) ? decoded : decoded.substr(last + 1);
    return seg.empty() ? url_host_lower(url) : seg;
}

struct EventRow {
    int kind = 0;
    std::string_view text;
    std::string_view metadata_json;
};

bool parse_events_array(const JsonDoc &doc, std::vector<EventRow> &out) {
    yyjson_val *root = doc.root();
    if (!yyjson_is_arr(root)) return false;
    size_t idx = 0, max = 0;
    yyjson_val *item = nullptr;
    yyjson_arr_foreach(root, idx, max, item) {
        if (!yyjson_is_obj(item)) continue;
        EventRow row;
        row.kind = static_cast<int>(JsonDoc::as_i64(yyjson_obj_get(item, "kind")).value_or(0));
        row.text = JsonDoc::as_str(yyjson_obj_get(item, "text")).value_or(std::string_view{});
        row.metadata_json =
            JsonDoc::as_str(yyjson_obj_get(item, "metadata_json"))
                .value_or(
                    JsonDoc::as_str(yyjson_obj_get(item, "metadataJson")).value_or(std::string_view{})
                );
        out.push_back(row);
    }
    return true;
}

std::string_view first_str(yyjson_val *obj, std::initializer_list<const char *> keys) {
    if (!yyjson_is_obj(obj)) return {};
    for (const char *k : keys) {
        if (auto s = JsonDoc::as_str(yyjson_obj_get(obj, k)); s && !s->empty()) return *s;
    }
    return {};
}

}  // namespace

extern "C" {

wp_status_t wp_markdown_scan_links(
    wp_str_view_t markdown,
    uint32_t max_links,
    uint32_t max_label_chars,
    wp_owned_str_t *out_links_json,
    wp_error_t *err
) {
    if (out_links_json == nullptr) {
        return set_error(err, WP_ERR_INVALID_ARG, "out_links_json must not be null");
    }
    out_links_json->data = nullptr;
    out_links_json->len = 0;

    const uint32_t cap = (max_links == 0) ? 128u : max_links;
    const uint32_t label_cap = (max_label_chars == 0) ? 200u : max_label_chars;

    auto scanned = scan_markdown_impl(sv(markdown));
    JsonBuilder jb;
    auto *arr = jb.make_root_arr();
    std::unordered_set<std::string> seen;
    for (const auto &link : scanned) {
        if (yyjson_mut_arr_size(arr) >= cap) break;
        if (!valid_web_link(link.url) && !sandbox_name(link.url).has_value()) continue;
        if (!seen.insert(link.url).second) continue;
        auto *obj = jb.new_obj();
        jb.obj_add_str(obj, "label", clean_text(link.label, label_cap));
        jb.obj_add_str(obj, "url", link.url);
        jb.obj_add_bool(obj, "is_image", link.is_image);
        jb.arr_append(arr, obj);
    }
    auto dumped = jb.dump();
    if (!dumped) return set_error(err, WP_ERR_OUT_OF_MEMORY, "Failed to serialize markdown links");
    return Allocator::system().make_owned_str(*dumped, out_links_json, err);
}

wp_status_t wp_details_extract_sources(
    wp_str_view_t events_json,
    wp_str_view_t final_text,
    uint8_t include_markdown_links,
    wp_owned_str_t *out_sources_json,
    wp_error_t *err
) {
    if (out_sources_json == nullptr) {
        return set_error(err, WP_ERR_INVALID_ARG, "out_sources_json must not be null");
    }
    out_sources_json->data = nullptr;
    out_sources_json->len = 0;

    struct SourceItem {
        std::string url;
        std::optional<std::string> file_id;
        std::string title;
        std::string snippet;
        std::optional<bool> cited;
    };
    std::vector<SourceItem> items;
    std::unordered_set<std::string> seen;

    auto add_entry = [&](yyjson_val *entry, std::string_view fallback) {
        if (items.size() >= 128) return;
        std::optional<std::string_view> str_url;
        if (auto s = JsonDoc::as_str(entry)) {
            str_url = *s;
        }
        yyjson_val *obj = yyjson_is_obj(entry) ? entry : nullptr;
        if (!obj && !str_url.has_value()) return;

        yyjson_val *v = obj;
        if (obj) {
            for (const char *wk : {"web", "source", "url_citation"}) {
                if (yyjson_val *sub = yyjson_obj_get(obj, wk); yyjson_is_obj(sub)) {
                    v = sub;
                    break;
                }
            }
        }
        std::string_view url = str_url.has_value()
                                   ? *str_url
                                   : first_str(v, {"url", "uri", "href"});
        std::string_view fid;
        if (url.empty() && v) {
            fid = JsonDoc::as_str(yyjson_obj_get(v, "file_id")).value_or(std::string_view{});
            if (fid.empty() && !fallback.empty()) url = fallback;
        }
        if (!fid.empty()) {
            if (!is_valid_control_free_id(fid)) return;
            std::string key = "file:" + std::string(fid);
            if (!seen.insert(std::move(key)).second) return;
            std::string_view t = first_str(v, {"title", "filename", "name"});
            if (t.empty()) t = fid;
            items.push_back({"", std::string(fid), clean_text(t, 200), "", std::nullopt});
            return;
        }
        if (!valid_web_link(url)) return;
        if (!seen.insert(std::string(url)).second) return;

        std::string_view t = v ? first_str(v, {"title", "name"}) : std::string_view{};
        if (t.empty() && obj) t = first_str(obj, {"title"});
        if (t.empty()) t = url;

        std::string_view sn = v ? first_str(v, {"description", "snippet"}) : std::string_view{};
        if (sn.empty() && obj) sn = first_str(obj, {"description", "snippet"});

        std::optional<bool> cited = v ? JsonDoc::as_bool(yyjson_obj_get(v, "cited")) : std::nullopt;
        items.push_back({std::string(url), std::nullopt, clean_text(t, 200), clean_text(sn, 1200), cited});
    };

    static constexpr std::array<const char *, 9> kSourceKeys = {
        "citations", "sources", "content_references", "annotations", "items",
        "grouped_webpages", "webSearchResults", "web_search_results", "entries"
    };
    static constexpr std::array<const char *, 6> kNestedKeys = {
        "metadata", "native", "content", "candidate", "grounding_metadata", "groundingMetadata"
    };

    int budget = 2048;
    auto visit = [&](auto &self, yyjson_val *val, bool direct, std::string_view fallback, int depth) -> void {
        if (depth > 4 || budget-- <= 0 || items.size() >= 128 || val == nullptr) return;
        if (yyjson_is_arr(val)) {
            size_t idx = 0, max = 0;
            yyjson_val *el = nullptr;
            yyjson_arr_foreach(val, idx, max, el) {
                if (idx >= 128 || budget <= 0 || items.size() >= 128) break;
                self(self, el, direct, fallback, depth + 1);
            }
            return;
        }
        if (direct) add_entry(val, fallback);
        if (!yyjson_is_obj(val)) return;

        for (const char *k : kSourceKeys) {
            yyjson_val *child = yyjson_obj_get(val, k);
            if (!child) continue;
            if (yyjson_is_arr(child)) {
                size_t idx = 0, max = 0;
                yyjson_val *el = nullptr;
                yyjson_arr_foreach(child, idx, max, el) {
                    if (idx >= 128) break;
                    self(self, el, true, {}, depth + 1);
                }
            } else {
                self(self, child, true, {}, depth + 1);
            }
        }
        if (yyjson_val *srg = yyjson_obj_get(val, "search_result_groups")) {
            self(self, srg, false, {}, depth + 1);
        }
        for (const char *k : kNestedKeys) {
            if (yyjson_val *sub = yyjson_obj_get(val, k)) {
                self(self, sub, false, {}, depth + 1);
            }
        }
        for (const char *gk : {"grounding_chunks", "groundingChunks"}) {
            yyjson_val *gc = yyjson_obj_get(val, gk);
            if (!yyjson_is_arr(gc)) continue;
            size_t idx = 0, max = 0;
            yyjson_val *el = nullptr;
            yyjson_arr_foreach(gc, idx, max, el) {
                if (idx >= 128 || budget-- <= 0 || items.size() >= 128) break;
                add_entry(el, {});
            }
        }
    };

    std::string_view ev_sv = sv(events_json);
    if (!ev_sv.empty()) {
        auto doc = JsonDoc::parse(ev_sv, err);
        if (!doc) return WP_ERR_INVALID_ARG;
        std::vector<EventRow> rows;
        if (!parse_events_array(*doc, rows)) {
            return set_error(err, WP_ERR_INVALID_ARG, "events_json must be a JSON array");
        }
        for (const auto &ev : rows) {
            if (ev.kind != WP_EVENT_SOURCE_DISCOVERED && ev.kind != WP_EVENT_RESPONSE_PARTS_RESOLVED) {
                continue;
            }
            if (ev.metadata_json.empty()) {
                if (ev.kind == WP_EVENT_SOURCE_DISCOVERED && !ev.text.empty()) {
                    if (valid_web_link(ev.text) && seen.insert(std::string(ev.text)).second) {
                        items.push_back({std::string(ev.text), std::nullopt, clean_text(ev.text, 200), "", std::nullopt});
                    }
                }
                continue;
            }
            auto mdoc = JsonDoc::parse(ev.metadata_json, nullptr);
            if (mdoc) {
                visit(visit, mdoc->root(), ev.kind == WP_EVENT_SOURCE_DISCOVERED,
                      ev.kind == WP_EVENT_SOURCE_DISCOVERED ? ev.text : std::string_view{}, 0);
            } else if (ev.kind == WP_EVENT_SOURCE_DISCOVERED && valid_web_link(ev.text) &&
                       seen.insert(std::string(ev.text)).second) {
                items.push_back({std::string(ev.text), std::nullopt, clean_text(ev.text, 200), "", std::nullopt});
            }
            if (items.size() >= 128 || budget <= 0) break;
        }
    }

    if (include_markdown_links != 0 && items.size() < 128) {
        for (const auto &link : scan_markdown_impl(sv(final_text))) {
            if (items.size() >= 128) break;
            if (!valid_web_link(link.url)) continue;
            if (!seen.insert(link.url).second) continue;
            std::string_view title = link.label.empty() ? std::string_view(link.url) : std::string_view(link.label);
            items.push_back({link.url, std::nullopt, clean_text(title, 200), "", std::nullopt});
        }
    }

    JsonBuilder jb;
    auto *arr = jb.make_root_arr();
    for (const auto &it : items) {
        auto *obj = jb.new_obj();
        jb.obj_add_str(obj, "url", it.url);
        if (it.file_id) jb.obj_add_str(obj, "file_id", *it.file_id);
        else jb.obj_add_null(obj, "file_id");
        jb.obj_add_str(obj, "title", it.title);
        jb.obj_add_str(obj, "snippet", it.snippet);
        if (it.cited.has_value()) jb.obj_add_bool(obj, "cited", *it.cited);
        else jb.obj_add_null(obj, "cited");
        jb.arr_append(arr, obj);
    }
    auto dumped = jb.dump();
    if (!dumped) return set_error(err, WP_ERR_OUT_OF_MEMORY, "Failed to serialize sources");
    return Allocator::system().make_owned_str(*dumped, out_sources_json, err);
}

wp_status_t wp_details_extract_artifacts(
    wp_str_view_t events_json,
    wp_str_view_t final_text,
    uint8_t include_markdown_sandbox_links,
    wp_owned_str_t *out_artifacts_json,
    wp_error_t *err
) {
    if (out_artifacts_json == nullptr) {
        return set_error(err, WP_ERR_INVALID_ARG, "out_artifacts_json must not be null");
    }
    out_artifacts_json->data = nullptr;
    out_artifacts_json->len = 0;

    struct ArtifactItem {
        std::string id;
        std::string name;
        std::string kind = "file";
        std::string mime_type = "application/octet-stream";
        std::string title;
        std::optional<std::int64_t> width;
        std::optional<std::int64_t> height;
        std::optional<std::string> download_url;
        std::optional<std::string> content;
    };
    std::vector<ArtifactItem> items;
    std::unordered_set<std::string> seen_urls;

    auto add_entry = [&](yyjson_val *entry, std::string_view fallback) {
        if (items.size() >= 128) return;
        ArtifactItem a;
        if (auto s = JsonDoc::as_str(entry)) {
            a.name = std::string(fallback);
            a.download_url = std::string(*s);
        } else if (yyjson_is_obj(entry)) {
            a.id = std::string(first_str(entry, {"id", "file_id"}));
            a.name = std::string(first_str(entry, {"name", "file_name", "filename"}));
            if (a.name.empty()) a.name = std::string(fallback);
            if (auto k = first_str(entry, {"kind"}); !k.empty()) a.kind = std::string(k);
            if (auto m = first_str(entry, {"mime_type", "mimeType", "media_type", "content_type"}); !m.empty()) {
                a.mime_type = std::string(m);
            }
            a.title = std::string(first_str(entry, {"title"}));
            if (auto w = JsonDoc::as_i64(yyjson_obj_get(entry, "width")); w && *w >= 0) a.width = *w;
            if (auto h = JsonDoc::as_i64(yyjson_obj_get(entry, "height")); h && *h >= 0) a.height = *h;
            if (auto du = first_str(entry, {"download_url", "downloadUrl", "resource_uri", "url"}); !du.empty()) {
                a.download_url = std::string(du);
            }
            if (auto ct = JsonDoc::as_str(yyjson_obj_get(entry, "content"))) {
                a.content = std::string(*ct);
            }
        } else {
            return;
        }
        if (a.download_url.has_value() && !a.content.has_value()) {
            if (!seen_urls.insert(*a.download_url).second) return;
        }
        items.push_back(std::move(a));
    };

    static constexpr std::array<const char *, 6> kNestedKeys = {
        "metadata", "native", "content", "candidate", "grounding_metadata", "groundingMetadata"
    };

    int budget = 2048;
    auto visit = [&](auto &self, yyjson_val *val, bool direct, std::string_view fallback, int depth) -> void {
        if (depth > 4 || budget-- <= 0 || items.size() >= 128 || val == nullptr) return;
        if (yyjson_is_arr(val)) {
            size_t idx = 0, max = 0;
            yyjson_val *el = nullptr;
            yyjson_arr_foreach(val, idx, max, el) {
                if (idx >= 128 || budget <= 0 || items.size() >= 128) break;
                self(self, el, direct, fallback, depth + 1);
            }
            return;
        }
        if (direct) add_entry(val, fallback);
        if (!yyjson_is_obj(val)) return;

        for (const char *k : {"files", "artifacts"}) {
            yyjson_val *child = yyjson_obj_get(val, k);
            if (!child) continue;
            if (yyjson_is_arr(child)) {
                size_t idx = 0, max = 0;
                yyjson_val *el = nullptr;
                yyjson_arr_foreach(child, idx, max, el) {
                    if (idx >= 128) break;
                    self(self, el, true, {}, depth + 1);
                }
            } else {
                self(self, child, true, {}, depth + 1);
            }
        }
        if (yyjson_val *srg = yyjson_obj_get(val, "search_result_groups")) {
            self(self, srg, false, {}, depth + 1);
        }
        for (const char *k : kNestedKeys) {
            if (yyjson_val *sub = yyjson_obj_get(val, k)) {
                self(self, sub, false, {}, depth + 1);
            }
        }
    };

    std::string_view ev_sv = sv(events_json);
    if (!ev_sv.empty()) {
        auto doc = JsonDoc::parse(ev_sv, err);
        if (!doc) return WP_ERR_INVALID_ARG;
        std::vector<EventRow> rows;
        if (!parse_events_array(*doc, rows)) {
            return set_error(err, WP_ERR_INVALID_ARG, "events_json must be a JSON array");
        }
        for (const auto &ev : rows) {
            if (ev.kind != WP_EVENT_ARTIFACT_DISCOVERED && ev.kind != WP_EVENT_RESPONSE_PARTS_RESOLVED) {
                continue;
            }
            if (ev.metadata_json.empty()) continue;
            auto mdoc = JsonDoc::parse(ev.metadata_json, nullptr);
            if (mdoc) {
                visit(visit, mdoc->root(), ev.kind == WP_EVENT_ARTIFACT_DISCOVERED,
                      ev.kind == WP_EVENT_ARTIFACT_DISCOVERED ? ev.text : std::string_view{}, 0);
            }
            if (items.size() >= 128 || budget <= 0) break;
        }
    }

    if (include_markdown_sandbox_links != 0 && items.size() < 128) {
        for (const auto &link : scan_markdown_impl(sv(final_text))) {
            if (items.size() >= 128) break;
            auto sname = sandbox_name(link.url);
            if (!sname) continue;
            if (!seen_urls.insert(link.url).second) continue;
            ArtifactItem a;
            a.name = clean_text(link.label.empty() ? std::string_view(*sname) : std::string_view(link.label), 200);
            a.download_url = link.url;
            items.push_back(std::move(a));
        }
    }

    JsonBuilder jb;
    auto *arr = jb.make_root_arr();
    for (const auto &it : items) {
        auto *obj = jb.new_obj();
        jb.obj_add_str(obj, "id", it.id);
        jb.obj_add_str(obj, "name", it.name);
        jb.obj_add_str(obj, "kind", it.kind);
        jb.obj_add_str(obj, "mime_type", it.mime_type);
        jb.obj_add_str(obj, "title", it.title);
        if (it.width) jb.obj_add_i64(obj, "width", *it.width);
        else jb.obj_add_null(obj, "width");
        if (it.height) jb.obj_add_i64(obj, "height", *it.height);
        else jb.obj_add_null(obj, "height");
        if (it.download_url) jb.obj_add_str(obj, "download_url", *it.download_url);
        else jb.obj_add_null(obj, "download_url");
        if (it.content) jb.obj_add_str(obj, "content", *it.content);
        else jb.obj_add_null(obj, "content");
        jb.arr_append(arr, obj);
    }
    auto dumped = jb.dump();
    if (!dumped) return set_error(err, WP_ERR_OUT_OF_MEMORY, "Failed to serialize artifacts");
    return Allocator::system().make_owned_str(*dumped, out_artifacts_json, err);
}

wp_status_t wp_details_extract_file_references(
    wp_str_view_t events_json,
    wp_owned_str_t *out_files_json,
    wp_error_t *err
) {
    if (out_files_json == nullptr) {
        return set_error(err, WP_ERR_INVALID_ARG, "out_files_json must not be null");
    }
    out_files_json->data = nullptr;
    out_files_json->len = 0;

    struct FileRefItem {
        std::string url;
        std::string name;
        std::optional<std::string> message_id;
        std::optional<std::string> media_type;
        std::optional<std::int64_t> size_bytes;
    };
    std::vector<FileRefItem> items;
    std::unordered_set<std::string> seen;

    static constexpr std::array<const char *, 8> kFileGroups = {
        "files", "resources", "attachments", "artifacts",
        "resource", "file", "output_files", "files_metadata"
    };
    static constexpr std::array<const char *, 6> kContainers = {
        "metadata", "native", "native_message", "content", "parts", "value"
    };

    int budget = 2048;
    auto visit = [&](auto &self, yyjson_val *val, bool resource, std::string_view owner, int depth) -> void {
        if (depth > 7 || budget-- <= 0 || items.size() >= 128 || val == nullptr) return;
        if (yyjson_is_arr(val)) {
            size_t idx = 0, max = 0;
            yyjson_val *el = nullptr;
            yyjson_arr_foreach(val, idx, max, el) {
                if (idx >= 128 || budget <= 0 || items.size() >= 128) break;
                self(self, el, resource, owner, depth + 1);
            }
            return;
        }
        if (!yyjson_is_obj(val)) return;

        if (yyjson_obj_get(val, "role") != nullptr || yyjson_obj_get(val, "author") != nullptr) {
            if (auto oid = JsonDoc::as_str(yyjson_obj_get(val, "id")); oid && !oid->empty()) {
                owner = *oid;
            }
        }

        if (resource || yyjson_obj_get(val, "download_url") != nullptr ||
            yyjson_obj_get(val, "file_path") != nullptr ||
            yyjson_obj_get(val, "asset_pointer") != nullptr) {
            yyjson_val *meta = yyjson_obj_get(val, "metadata");
            yyjson_val *nat = yyjson_is_obj(meta) ? yyjson_obj_get(meta, "native") : nullptr;
            if (!yyjson_is_obj(nat)) nat = nullptr;

            auto pick = [&](std::initializer_list<const char *> keys) -> std::string_view {
                if (auto s = first_str(val, keys); !s.empty()) return s;
                return nat ? first_str(nat, keys) : std::string_view{};
            };

            std::string_view url = pick({"download_url", "remote_url", "file_path", "path", "url", "asset_pointer"});
            if (valid_web_link(url) && seen.insert(std::string(url)).second) {
                std::string name_buf;
                std::string_view name = pick({"name", "file_name", "filename"});
                if (name.empty()) {
                    name_buf = url_last_path_segment(url);
                    name = name_buf;
                }
                std::string_view msg_id = pick({"message_id"});
                if (msg_id.empty()) msg_id = owner;
                std::string_view media = pick({"media_type", "mime_type", "content_type"});

                std::optional<std::int64_t> sz;
                yyjson_val *szv = yyjson_obj_get(val, "size_bytes");
                if (!szv) szv = yyjson_obj_get(val, "size");
                if (!szv && nat) {
                    szv = yyjson_obj_get(nat, "size_bytes");
                    if (!szv) szv = yyjson_obj_get(nat, "size");
                }
                if (szv) {
                    if (auto i = JsonDoc::as_i64(szv); i && *i >= 0) sz = *i;
                }

                FileRefItem item;
                item.url = std::string(url);
                item.name = clean_text(name, 200);
                if (!msg_id.empty() && is_valid_control_free_id(msg_id)) {
                    item.message_id = std::string(msg_id);
                }
                if (!media.empty() && is_valid_media_type(media)) {
                    item.media_type = std::string(media);
                }
                item.size_bytes = sz;
                items.push_back(std::move(item));
            }
        }

        if (yyjson_val *t = yyjson_obj_get(val, "text")) {
            self(self, t, false, owner, depth + 1);
        }
        for (const char *k : kFileGroups) {
            if (yyjson_val *sub = yyjson_obj_get(val, k)) {
                self(self, sub, true, owner, depth + 1);
            }
        }
        for (const char *k : kContainers) {
            if (yyjson_val *sub = yyjson_obj_get(val, k)) {
                self(self, sub, false, owner, depth + 1);
            }
        }
    };

    std::string_view ev_sv = sv(events_json);
    if (!ev_sv.empty()) {
        auto doc = JsonDoc::parse(ev_sv, err);
        if (!doc) return WP_ERR_INVALID_ARG;
        std::vector<EventRow> rows;
        if (!parse_events_array(*doc, rows)) {
            return set_error(err, WP_ERR_INVALID_ARG, "events_json must be a JSON array");
        }
        for (const auto &ev : rows) {
            if (budget <= 0 || items.size() >= 128) break;
            if (ev.metadata_json.empty()) continue;
            auto mdoc = JsonDoc::parse(ev.metadata_json, nullptr);
            if (!mdoc) continue;
            std::string_view root_owner;
            if (yyjson_is_obj(mdoc->root())) {
                root_owner = JsonDoc::as_str(yyjson_obj_get(mdoc->root(), "message_id"))
                                 .value_or(std::string_view{});
            }
            visit(visit, mdoc->root(), ev.kind == WP_EVENT_ARTIFACT_DISCOVERED, root_owner, 0);
        }
    }

    JsonBuilder jb;
    auto *arr = jb.make_root_arr();
    for (const auto &it : items) {
        auto *obj = jb.new_obj();
        jb.obj_add_str(obj, "url", it.url);
        jb.obj_add_str(obj, "name", it.name);
        if (it.message_id) jb.obj_add_str(obj, "message_id", *it.message_id);
        else jb.obj_add_null(obj, "message_id");
        if (it.media_type) jb.obj_add_str(obj, "media_type", *it.media_type);
        else jb.obj_add_null(obj, "media_type");
        if (it.size_bytes) jb.obj_add_i64(obj, "size_bytes", *it.size_bytes);
        else jb.obj_add_null(obj, "size_bytes");
        jb.arr_append(arr, obj);
    }
    auto dumped = jb.dump();
    if (!dumped) return set_error(err, WP_ERR_OUT_OF_MEMORY, "Failed to serialize file references");
    return Allocator::system().make_owned_str(*dumped, out_files_json, err);
}

}  // extern "C"
