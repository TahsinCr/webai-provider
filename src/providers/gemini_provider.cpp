#include "providers/gemini_provider.hpp"

#include <algorithm>
#include <cctype>
#include <unordered_map>
#include <unordered_set>

#include "audio/speech_engines.hpp"
#include "error.hpp"
#include "frames/jspb_decoder.hpp"
#include "json/json.hpp"

namespace wp::core::providers {

namespace {

std::optional<std::string> extract_html_config_value(std::string_view html, std::string_view key) {
    std::string needle = "\"" + std::string(key) + "\":\"";
    size_t pos = html.find(needle);
    if (pos == std::string_view::npos) return std::nullopt;
    pos += needle.size();
    size_t end = html.find('"', pos);
    if (end == std::string_view::npos) return std::nullopt;
    return std::string(html.substr(pos, end - pos));
}

std::optional<std::string> extract_html_int_or_str(std::string_view html, std::string_view key) {
    if (auto s = extract_html_config_value(html, key)) return s;
    std::string needle = "\"" + std::string(key) + "\":";
    size_t pos = html.find(needle);
    if (pos == std::string_view::npos) return std::nullopt;
    pos += needle.size();
    while (pos < html.size() && (html[pos] == ' ' || html[pos] == '\t')) ++pos;
    size_t end = pos;
    while (end < html.size() && std::isdigit(static_cast<unsigned char>(html[end]))) ++end;
    if (end == pos) return std::nullopt;
    return std::string(html.substr(pos, end - pos));
}

std::string normalize_gemini_bcp47(std::string_view lang) {
    if (lang.empty()) return "en-US";
    std::string out(lang);
    std::replace(out.begin(), out.end(), '_', '-');
    if (out.find('-') != std::string::npos) return out;
    if (out == "en") return "en-US";
    if (out == "zh") return "zh-CN";
    if (out == "ja") return "ja-JP";
    if (out == "ko") return "ko-KR";
    if (out.size() == 2) {
        std::string region = out;
        for (char &ch : region) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
        return out + "-" + region;
    }
    return "en-US";
}

std::string notebook_source_path(std::string_view project_id) {
    constexpr std::string_view kPrefix = "notebooks/";
    if (project_id.starts_with(kPrefix) && project_id.size() > kPrefix.size()) {
        return "/notebook/" + std::string(project_id.substr(kPrefix.size()));
    }
    return "/app";
}

void build_notebook_files_arr(
    json::JsonBuilder &jb, yyjson_val *sources_arr, yyjson_mut_val *out_files
) {
    if (!yyjson_is_arr(sources_arr)) return;
    size_t sidx = 0, smax = 0;
    yyjson_val *src = nullptr;
    yyjson_arr_foreach(sources_arr, sidx, smax, src) {
        if (!yyjson_is_arr(src)) continue;
        auto sid = json::JsonDoc::as_str(yyjson_arr_get(src, 5));
        auto sname = json::JsonDoc::as_str(yyjson_arr_get(src, 2));
        if (!sid.has_value() || sid->empty()) continue;
        auto *fobj = jb.new_obj();
        jb.obj_add_str(fobj, "id", *sid);
        jb.obj_add_str(fobj, "name", sname.value_or("source"));
        jb.arr_append(out_files, fobj);
    }
}

void append_notebook_obj(json::JsonBuilder &jb, yyjson_mut_val *arr, yyjson_val *row) {
    if (!yyjson_is_arr(row)) return;
    auto pid = json::JsonDoc::as_str(yyjson_arr_get(row, 0));
    if (!pid.has_value() || pid->empty()) return;
    auto *obj = jb.new_obj();
    jb.obj_add_str(obj, "id", *pid);
    yyjson_val *col1 = yyjson_arr_get(row, 1);
    if (auto simple_name = json::JsonDoc::as_str(col1)) {
        jb.obj_add_str(obj, "name", *simple_name);
        jb.obj_add_null(obj, "instructions");
        jb.obj_add_val(obj, "files", jb.new_arr());
        jb.arr_append(arr, obj);
        return;
    }
    std::string_view pname = *pid;
    if (yyjson_is_arr(col1)) {
        if (auto n = json::JsonDoc::as_str(yyjson_arr_get(col1, 0))) pname = *n;
    }
    jb.obj_add_str(obj, "name", pname);
    yyjson_val *col2 = yyjson_arr_get(row, 2);
    if (yyjson_is_arr(col2)) {
        if (auto instr = json::JsonDoc::as_str(yyjson_arr_get(col2, 0))) {
            jb.obj_add_str(obj, "instructions", *instr);
        } else {
            jb.obj_add_null(obj, "instructions");
        }
    } else {
        jb.obj_add_null(obj, "instructions");
    }
    auto *files = jb.new_arr();
    if (yyjson_is_arr(col1)) {
        yyjson_val *bundle = yyjson_arr_get(col1, 10);
        if (yyjson_is_arr(bundle)) {
            build_notebook_files_arr(jb, yyjson_arr_get(bundle, 0), files);
        }
    }
    jb.obj_add_val(obj, "files", files);
    jb.arr_append(arr, obj);
}

yyjson_val *find_created_notebook_row(yyjson_val *v) {
    if (!yyjson_is_arr(v)) return nullptr;
    if (yyjson_arr_size(v) >= 2) {
        auto s0 = json::JsonDoc::as_str(yyjson_arr_get(v, 0));
        if (s0.has_value() && s0->starts_with("notebooks/")) return v;
    }
    size_t idx = 0, max = 0;
    yyjson_val *child = nullptr;
    yyjson_arr_foreach(v, idx, max, child) {
        if (yyjson_val *found = find_created_notebook_row(child)) return found;
    }
    return nullptr;
}

std::string normalize_gemini_projects_list(std::string_view raw) {
    auto doc = json::JsonDoc::parse(raw, nullptr);
    if (!doc.has_value() || !yyjson_is_arr(doc->root())) return R"({"items":[]})";
    json::JsonBuilder jb;
    auto *root = jb.make_root_obj();
    auto *items = jb.new_arr();
    yyjson_val *top = doc->root();
    // Live CNgdBe returns [null, null, [row0, ...]]; test mocks may return [[row0], ...].
    yyjson_val *rows = yyjson_arr_get(top, 2);
    if (yyjson_is_arr(rows)) {
        size_t idx = 0, max = 0;
        yyjson_val *row = nullptr;
        yyjson_arr_foreach(rows, idx, max, row) append_notebook_obj(jb, items, row);
    }
    if (yyjson_mut_arr_size(items) == 0) {
        size_t idx = 0, max = 0;
        yyjson_val *elem = nullptr;
        yyjson_arr_foreach(top, idx, max, elem) append_notebook_obj(jb, items, elem);
    }
    jb.obj_add_val(root, "items", items);
    return jb.dump().value_or(R"({"items":[]})");
}

std::string normalize_gemini_single_project(
    std::string_view raw, std::string_view fallback_id, std::string_view fallback_name
) {
    auto doc = json::JsonDoc::parse(raw, nullptr);
    json::JsonBuilder jb;
    auto *arr = jb.make_root_arr();
    if (doc.has_value() && yyjson_is_arr(doc->root())) {
        yyjson_val *top = doc->root();
        if (yyjson_val *found = find_created_notebook_row(top)) {
            append_notebook_obj(jb, arr, found);
        } else {
            size_t idx = 0, max = 0;
            yyjson_val *row = nullptr;
            yyjson_arr_foreach(top, idx, max, row) {
                if (yyjson_is_arr(row) && json::JsonDoc::as_str(yyjson_arr_get(row, 0)) == fallback_id) {
                    append_notebook_obj(jb, arr, row);
                    break;
                }
            }
        }
    }
    if (yyjson_mut_arr_size(arr) > 0) {
        if (auto serialized = jb.dump()) {
            auto parsed = json::JsonDoc::parse(*serialized, nullptr);
            if (parsed.has_value() && yyjson_is_arr(parsed->root())) {
                if (yyjson_val *first = yyjson_arr_get_first(parsed->root())) {
                    return json::JsonDoc::stringify(first);
                }
            }
        }
    }
    json::JsonBuilder fb;
    auto *fobj = fb.make_root_obj();
    fb.obj_add_str(fobj, "id", fallback_id);
    fb.obj_add_str(fobj, "name", fallback_name.empty() ? fallback_id : fallback_name);
    fb.obj_add_null(fobj, "instructions");
    fb.obj_add_val(fobj, "files", fb.new_arr());
    return fb.dump().value_or("{}");
}

yyjson_val *arr_idx(yyjson_val *v, size_t idx) noexcept {
    return yyjson_is_arr(v) ? yyjson_arr_get(v, idx) : nullptr;
}

template <typename... Indices>
yyjson_val *rpc_path(yyjson_val *v, size_t first, Indices... rest) noexcept {
    yyjson_val *next = arr_idx(v, first);
    if constexpr (sizeof...(rest) == 0) {
        return next;
    } else {
        return next ? rpc_path(next, rest...) : nullptr;
    }
}

yyjson_val *jspb_field(yyjson_val *container, size_t index) noexcept {
    if (!yyjson_is_arr(container)) return nullptr;
    size_t n = yyjson_arr_size(container);
    if (n == 0) return nullptr;
    yyjson_val *val = yyjson_arr_get(container, index);
    if (val != nullptr && !yyjson_is_null(val) && !yyjson_is_obj(val) &&
        !(yyjson_is_arr(val) && yyjson_arr_size(val) == 0)) {
        return val;
    }
    yyjson_val *tail = yyjson_arr_get(container, n - 1);
    if (!yyjson_is_obj(tail)) return nullptr;
    std::string key = std::to_string(index + 1);
    yyjson_val *fv = yyjson_obj_get(tail, key.c_str());
    if (fv == nullptr || yyjson_is_null(fv) || (yyjson_is_arr(fv) && yyjson_arr_size(fv) == 0)) {
        return nullptr;
    }
    return fv;
}

std::optional<std::string> decode_wrb_fr_first(
    std::string_view text,
    std::string_view rpc_id,
    bool allow_empty,
    wp_error_t *err
) {
    size_t pos = 0;
    while (pos < text.size()) {
        size_t eol = text.find('\n', pos);
        std::string_view line =
            eol == std::string_view::npos ? text.substr(pos) : text.substr(pos, eol - pos);
        pos = eol == std::string_view::npos ? text.size() : eol + 1;
        while (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        if (!line.starts_with("[[")) continue;

        auto doc = json::JsonDoc::parse(line, nullptr);
        if (!doc.has_value() || !yyjson_is_arr(doc->root())) continue;

        size_t idx = 0;
        size_t max = 0;
        yyjson_val *row = nullptr;
        yyjson_arr_foreach(doc->root(), idx, max, row) {
            if (!yyjson_is_arr(row) || yyjson_arr_size(row) < 3) continue;
            if (json::JsonDoc::as_str(yyjson_arr_get(row, 0)) == "wrb.fr" &&
                json::JsonDoc::as_str(yyjson_arr_get(row, 1)) == rpc_id) {
                yyjson_val *body_val = yyjson_arr_get(row, 2);
                if (yyjson_is_null(body_val)) {
                    if (allow_empty) return std::string("[]");
                    set_error(
                        err,
                        WP_ERR_PROVIDER,
                        "Gemini denied permission or the RPC contract changed.",
                        "gemini"
                    );
                    return std::nullopt;
                }
                if (auto s = json::JsonDoc::as_str(body_val)) {
                    return std::string(*s);
                }
                return json::JsonDoc::stringify(body_val);
            }
        }
    }
    if (allow_empty) return std::string("[]");
    set_error(err, WP_ERR_COMPATIBILITY, "Gemini RPC response format has changed", "gemini");
    return std::nullopt;
}

bool arr_contains_i64(yyjson_val *arr, std::int64_t target) {
    if (!yyjson_is_arr(arr)) return false;
    size_t i = 0, m = 0;
    yyjson_val *v = nullptr;
    yyjson_arr_foreach(arr, i, m, v) {
        if (json::JsonDoc::as_i64(v) == target) return true;
    }
    return false;
}

std::string mode_category_name(yyjson_val *v) {
    if (auto s = json::JsonDoc::as_str(v)) return std::string(*s);
    if (auto c = json::JsonDoc::as_i64(v)) {
        switch (*c) {
        case 1: return "MODE_CATEGORY_FAST";
        case 2: return "MODE_CATEGORY_THINKING";
        case 3: return "MODE_CATEGORY_PRO";
        case 4: return "MODE_CATEGORY_AUTO";
        case 5: return "MODE_CATEGORY_FAST_DYNAMIC_THINKING";
        case 6: return "MODE_CATEGORY_FLASH_LITE";
        case 7: return "MODE_CATEGORY_FLASH_PLUS";
        case 8: return "MODE_CATEGORY_ULTRA";
        default: return "MODE_CATEGORY_UNSPECIFIED";
        }
    }
    return "MODE_CATEGORY_UNSPECIFIED";
}

std::string thinking_id_for_code(std::int64_t code) {
    switch (code) {
    case 1: return "standard";
    case 4: return "medium";
    case 2: return "extended";
    case 3: return "deep_think";
    default: return {};
    }
}

int thinking_order_for_id(std::string_view id) {
    if (id == "standard") return 0;
    if (id == "medium") return 1;
    if (id == "extended") return 2;
    if (id == "deep_think") return 3;
    return 99;
}

std::string canonical_gemini_slug(
    std::string_view remote, std::string_view category, std::string_view title
) {
    if (remote == "8c46e95b1a07cecc") return "auto";
    if (remote == "e6fa609c3fa255c0") return "neon";
    if (remote == "95a4c0abcba24364") return "carbon";
    std::string combined = ascii_lower(std::string(category) + " " + std::string(title));
    for (char &c : combined) {
        if (c == '-' || c == '_') c = ' ';
    }
    auto has_tok = [&](std::string_view tok) -> bool {
        size_t p = 0;
        while (p < combined.size()) {
            while (p < combined.size() && combined[p] == ' ') ++p;
            size_t e = p;
            while (e < combined.size() && combined[e] != ' ') ++e;
            if (e > p && std::string_view(combined.data() + p, e - p) == tok) return true;
            p = e;
        }
        return false;
    };
    if (remote == "56fdd199312815e2" && !has_tok("flash")) return "helium";
    std::string_view cat_sv = category;
    while (!cat_sv.empty() && cat_sv.front() == ' ') cat_sv.remove_prefix(1);
    while (!cat_sv.empty() && cat_sv.back() == ' ') cat_sv.remove_suffix(1);
    size_t vi = 0;
    if (vi < cat_sv.size() && std::isdigit(static_cast<unsigned char>(cat_sv[vi]))) {
        while (vi < cat_sv.size() && std::isdigit(static_cast<unsigned char>(cat_sv[vi]))) ++vi;
        if (vi < cat_sv.size() && cat_sv[vi] == '.') {
            size_t vj = vi + 1;
            if (vj < cat_sv.size() && std::isdigit(static_cast<unsigned char>(cat_sv[vj]))) {
                while (vj < cat_sv.size() && std::isdigit(static_cast<unsigned char>(cat_sv[vj]))) ++vj;
                vi = vj;
            }
        }
        if (vi < cat_sv.size() && std::isspace(static_cast<unsigned char>(cat_sv[vi]))) {
            while (vi < cat_sv.size() && std::isspace(static_cast<unsigned char>(cat_sv[vi]))) ++vi;
            cat_sv.remove_prefix(vi);
        }
    }
    std::string raw_slug = ascii_lower(cat_sv.empty() ? category : cat_sv);
    for (char &c : raw_slug) {
        if (c == ' ') c = '-';
    }
    if (raw_slug == "otomatik") return "auto";
    if (raw_slug == "helyum" || raw_slug == "helium4p0") return "helium";
    if (raw_slug == "karbon") return "carbon";
    return raw_slug;
}

}  // namespace

GeminiProviderEngine::GeminiProviderEngine(
    std::string origin,
    std::map<std::string, std::string> cookies,
    wp_transport_t *transport
)
    : origin_(std::move(origin)),
      cookies_(std::move(cookies)),
      transport_(transport),
      metadata_(128, 128 * 1024, std::chrono::seconds(1800)) {}

std::vector<std::pair<std::string, std::string>> GeminiProviderEngine::default_headers() const {
    return {
        {"origin", "https://gemini.google.com"},
        {"referer", "https://gemini.google.com/"},
        {"x-same-domain", "1"},
    };
}

async::Task<wp_status_t> GeminiProviderEngine::open_async(wp_error_t *err) {
    HttpRespGuard resp;
    wp_status_t rc = co_await http_send_raw_async(
        transport_.handle, "GET", "/app", default_headers(), cookies_, {}, true, nullptr, resp, nullptr, err
    );
    if (rc != WP_OK) co_return rc;

    std::string_view html = resp.text();
    auto tok = extract_html_config_value(html, "SNlM0e");
    if (!tok.has_value() || tok->empty()) {
        co_return set_error(
            err, WP_ERR_ACCOUNT_PAUSED, "Gemini session expired or missing SNlM0e token", "gemini"
        );
    }

    {
        std::lock_guard<std::mutex> lock(mu_);
        token_ = std::move(*tok);
        bl_ = extract_html_config_value(html, "cfb2h").value_or("boq_assistant-bard-web-server_20250101.00_p0");
        sid_ = extract_html_config_value(html, "FdrFJe").value_or("0");
        push_id_ = extract_html_config_value(html, "qKIAYe").value_or("");
        language_ = extract_html_config_value(html, "TuX5cc").value_or("en");
        speech_api_key_ = extract_html_config_value(html, "VVlN6d").value_or("");
        auth_user_ = extract_html_int_or_str(html, "QrtxK").value_or("0");
        if (auth_user_.empty()) auth_user_ = "0";
    }
    co_return WP_OK;
}

async::Task<wp_status_t> GeminiProviderEngine::close_async(wp_error_t *) {
    {
        std::lock_guard<std::mutex> lock(mu_);
        token_.clear();
        bl_.clear();
        sid_.clear();
        push_id_.clear();
        speech_api_key_.clear();
        language_ = "en";
        auth_user_ = "0";
        models_meta_.clear();
        default_model_id_.clear();
        models_json_cache_.clear();
        models_expiry_ = {};
    }
    {
        std::lock_guard<std::mutex> elock(ext_mu_);
        ext_transports_.clear();
    }
    metadata_.clear();
    co_return WP_OK;
}

async::Task<wp_status_t> GeminiProviderEngine::call_batchexecute_async(
    std::string rpc_id,
    std::string args_json,
    std::string source_path,
    bool allow_empty,
    std::string &out_payload_json,
    wp_error_t *err
) {
    std::string tok;
    std::string bl;
    std::string sid;
    std::uint64_t reqid = 0;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (token_.empty()) {
            co_return set_error(err, WP_ERR_ACCOUNT_PAUSED, "Gemini session is not initialized", "gemini");
        }
        tok = token_;
        bl = bl_;
        sid = sid_;
        reqid = reqid_;
        reqid_ += 100000;
    }

    json::JsonBuilder fjb;
    auto *outer = fjb.make_root_arr();
    auto *inner_list = fjb.new_arr();
    auto *rpc_item = fjb.new_arr();
    fjb.arr_append_str(rpc_item, rpc_id);
    fjb.arr_append_str(rpc_item, args_json);
    fjb.arr_append_null(rpc_item);
    fjb.arr_append_str(rpc_item, "generic");
    fjb.arr_append(inner_list, rpc_item);
    fjb.arr_append(outer, inner_list);
    std::string freq = fjb.dump().value_or("[]");

    std::string form = "at=" + url_encode(tok) + "&f.req=" + url_encode(freq);
    std::string path =
        "/_/BardChatUi/data/batchexecute?rpcids=" + url_encode(rpc_id) +
        "&source-path=" + url_encode(source_path) +
        "&bl=" + url_encode(bl) +
        "&f.sid=" + url_encode(sid) +
        "&hl=en&_reqid=" + std::to_string(reqid) + "&rt=c";

    auto hdrs = default_headers();
    hdrs.emplace_back("content-type", "application/x-www-form-urlencoded;charset=utf-8");

    HttpRespGuard resp;
    wp_status_t rc = co_await http_send_raw_async(
        transport_.handle, "POST", std::move(path), std::move(hdrs), cookies_, std::move(form),
        true, nullptr, resp, nullptr, err
    );
    if (rc != WP_OK) co_return rc;

    auto decoded = decode_wrb_fr_first(resp.text(), rpc_id, allow_empty, err);
    if (!decoded.has_value()) {
        co_return err && err->status != WP_OK ? err->status : WP_ERR_COMPATIBILITY;
    }
    out_payload_json = std::move(*decoded);
    co_return WP_OK;
}

wp_status_t GeminiProviderEngine::parse_otAQ7b_catalog(
    std::string_view raw,
    std::vector<GeminiModelEntry> &out_models,
    std::string &out_json,
    wp_error_t *err
) {
    out_models.clear();
    auto doc = json::JsonDoc::parse(raw, err);
    if (!doc.has_value()) {
        return err && err->status != WP_OK ? err->status : WP_ERR_COMPATIBILITY;
    }
    yyjson_val *body = doc->root();
    if (json::JsonDoc::as_i64(arr_idx(body, 14)) == 1016) {
        return set_error(
            err, WP_ERR_ACCOUNT_PAUSED, "Gemini account could not be verified; guest mode was not used", "gemini"
        );
    }
    yyjson_val *rows = arr_idx(body, 15);
    yyjson_val *tiers = arr_idx(body, 16);
    yyjson_val *flags = arr_idx(body, 17);
    yyjson_val *raw_configs = rpc_path(body, 24, 1);
    if (!yyjson_is_arr(rows) || !yyjson_is_arr(raw_configs)) {
        return set_error(err, WP_ERR_COMPATIBILITY, "Gemini model catalog contract has changed", "gemini");
    }

    std::unordered_map<std::string, std::string> cat_to_remote;
    {
        size_t ri = 0, rm = 0;
        yyjson_val *row = nullptr;
        yyjson_arr_foreach(rows, ri, rm, row) {
            auto r_id = json::JsonDoc::as_str(arr_idx(row, 0));
            yyjson_val *cat_v = arr_idx(row, 17);
            if (r_id.has_value() && !r_id->empty() && cat_v != nullptr && !yyjson_is_null(cat_v)) {
                cat_to_remote.emplace(mode_category_name(cat_v), std::string(*r_id));
            }
        }
    }

    struct PolicyEntry {
        std::string category;
        std::string picker_title;
        std::string title;
        std::vector<std::pair<std::string, int>> efforts;
        std::optional<int> implicit_code;
        std::string default_effort;
    };
    std::unordered_map<std::string, PolicyEntry> policies;
    {
        size_t ci = 0, cm = 0;
        yyjson_val *entry = nullptr;
        yyjson_arr_foreach(raw_configs, ci, cm, entry) {
            yyjson_val *mode = arr_idx(entry, 0);
            if (!yyjson_is_arr(mode)) continue;
            yyjson_val *hosts_v = arr_idx(entry, 3);
            if (yyjson_is_arr(hosts_v) && yyjson_arr_size(hosts_v) > 0) {
                bool ok_host = false;
                size_t hi = 0, hm = 0;
                yyjson_val *hv = nullptr;
                yyjson_arr_foreach(hosts_v, hi, hm, hv) {
                    if (json::JsonDoc::as_i64(hv) == 1 ||
                        json::JsonDoc::as_str(hv) == "MODE_PICKER_HOST_CHAT") {
                        ok_host = true;
                        break;
                    }
                }
                if (!ok_host) continue;
            }
            yyjson_val *upsell = arr_idx(mode, 14);
            if (upsell != nullptr && !yyjson_is_null(upsell)) continue;

            std::string category = mode_category_name(arr_idx(mode, 1));
            std::string variant_id(json::JsonDoc::as_str(arr_idx(mode, 3)).value_or(""));
            std::string mode_id(json::JsonDoc::as_str(arr_idx(mode, 0)).value_or(""));
            std::string remote = !variant_id.empty() ? variant_id : mode_id;
            if (remote.empty()) {
                auto it = cat_to_remote.find(category);
                if (it != cat_to_remote.end()) remote = it->second;
            }
            if (remote.empty()) continue;

            PolicyEntry pe;
            pe.category = std::move(category);
            pe.picker_title = std::string(json::JsonDoc::as_str(arr_idx(mode, 4)).value_or(""));
            pe.title = std::string(json::JsonDoc::as_str(arr_idx(mode, 12)).value_or(""));
            yyjson_val *opts_arr = arr_idx(entry, 1);
            if (yyjson_is_arr(opts_arr)) {
                size_t oi = 0, om = 0;
                yyjson_val *opt = nullptr;
                yyjson_arr_foreach(opts_arr, oi, om, opt) {
                    auto lcode = json::JsonDoc::as_i64(arr_idx(opt, 0));
                    if (!lcode.has_value() || *lcode == 0) continue;
                    std::string eid = thinking_id_for_code(*lcode);
                    if (eid.empty()) continue;
                    bool dup = false;
                    for (const auto &e : pe.efforts) {
                        if (e.first == eid) {
                            dup = true;
                            break;
                        }
                    }
                    if (!dup) pe.efforts.emplace_back(std::move(eid), static_cast<int>(*lcode));
                }
                std::sort(
                    pe.efforts.begin(),
                    pe.efforts.end(),
                    [](const auto &a, const auto &b) {
                        return thinking_order_for_id(a.first) < thinking_order_for_id(b.first);
                    }
                );
            }
            if (auto imp = json::JsonDoc::as_i64(arr_idx(entry, 2)); imp.has_value() && *imp != 0) {
                pe.implicit_code = static_cast<int>(*imp);
                std::string def_eid = thinking_id_for_code(*imp);
                for (const auto &e : pe.efforts) {
                    if (e.first == def_eid) {
                        pe.default_effort = def_eid;
                        break;
                    }
                }
            }
            policies.emplace(std::move(remote), std::move(pe));
        }
    }

    int capacity = 1;
    int capacity_slot = 12;
    if (arr_contains_i64(tiers, 21)) {
        capacity = 1;
        capacity_slot = 13;
    } else if (arr_contains_i64(tiers, 22)) {
        capacity = 2;
        capacity_slot = 13;
    } else if (arr_contains_i64(flags, 115)) {
        capacity = 4;
        capacity_slot = 12;
    } else if (arr_contains_i64(tiers, 16) || arr_contains_i64(flags, 106)) {
        capacity = 3;
        capacity_slot = 12;
    } else if (arr_contains_i64(tiers, 8) || arr_contains_i64(flags, 19)) {
        capacity = 2;
        capacity_slot = 12;
    }

    size_t ri = 0, rm = 0;
    yyjson_val *row = nullptr;
    yyjson_arr_foreach(rows, ri, rm, row) {
        auto remote_opt = json::JsonDoc::as_str(arr_idx(row, 0));
        if (!remote_opt.has_value() || remote_opt->empty()) continue;
        auto pit = policies.find(std::string(*remote_opt));
        if (pit == policies.end()) continue;

        const PolicyEntry &pe = pit->second;
        std::string category_s(
            json::JsonDoc::as_str(arr_idx(row, 1))
                .value_or(json::JsonDoc::as_str(arr_idx(row, 10)).value_or(*remote_opt))
        );
        std::string title = !pe.picker_title.empty() ? pe.picker_title
                            : (!pe.title.empty() ? pe.title : category_s);
        std::string slug = canonical_gemini_slug(*remote_opt, category_s, title);

        int number = 1;
        if (auto n17 = json::JsonDoc::as_i64(arr_idx(row, 17))) number = static_cast<int>(*n17);
        else if (auto n9 = json::JsonDoc::as_i64(arr_idx(row, 9))) number = static_cast<int>(*n9);

        GeminiModelEntry gm;
        gm.id = "gemini-" + slug;
        gm.remote_id = std::string(*remote_opt);
        gm.title = std::move(title);
        gm.selector_id = gm.remote_id;
        gm.number = number;
        gm.capacity = capacity;
        gm.capacity_slot = capacity_slot;
        gm.default_thinking = pe.implicit_code;
        gm.default_effort = pe.default_effort;
        if (!gm.default_thinking.has_value() && !pe.efforts.empty()) {
            gm.default_thinking = pe.efforts.front().second;
            if (gm.default_effort.empty()) gm.default_effort = pe.efforts.front().first;
        }
        gm.efforts = pe.efforts;
        gm.description = std::string(
            json::JsonDoc::as_str(arr_idx(row, 12))
                .value_or(json::JsonDoc::as_str(arr_idx(row, 2)).value_or(""))
        );
        out_models.push_back(std::move(gm));
    }

    if (out_models.empty()) {
        return set_error(err, WP_ERR_PROVIDER, "Gemini returned no available models", "gemini");
    }

    json::JsonBuilder jb;
    auto *root = jb.make_root_obj();
    jb.obj_add_str(root, "default_model", out_models.front().id);
    auto *marr = jb.new_arr();
    for (const auto &gm : out_models) {
        auto *mo = jb.new_obj();
        jb.obj_add_str(mo, "id", gm.id);
        jb.obj_add_str(mo, "name", gm.title);
        if (!gm.description.empty()) jb.obj_add_str(mo, "description", gm.description);
        if (!gm.default_effort.empty()) jb.obj_add_str(mo, "default_thinking_effort", gm.default_effort);
        if (!gm.efforts.empty()) {
            auto *earr = jb.new_arr();
            for (const auto &[eid, _code] : gm.efforts) {
                auto *eo = jb.new_obj();
                jb.obj_add_str(eo, "id", eid);
                std::string etitle = eid;
                if (!etitle.empty()) {
                    etitle[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(etitle[0])));
                }
                std::replace(etitle.begin(), etitle.end(), '_', ' ');
                jb.obj_add_str(eo, "title", etitle);
                jb.arr_append(earr, eo);
            }
            jb.obj_add_val(mo, "thinking_efforts", earr);
        }
        jb.arr_append(marr, mo);
    }
    jb.obj_add_val(root, "models", marr);
    out_json = jb.dump().value_or("{}");
    return WP_OK;
}

async::Task<void> GeminiProviderEngine::ensure_models_loaded_async() {
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (!models_meta_.empty() && std::chrono::steady_clock::now() < models_expiry_) {
            co_return;
        }
    }
    if (origin_.find("127.0.0.1") != std::string::npos ||
        origin_.find("localhost") != std::string::npos) {
        co_return;
    }
    std::string ignored;
    wp_error_t ig_err{};
    wp_error_init(&ig_err);
    co_await list_models_async(false, ignored, &ig_err);
    wp_error_reset(&ig_err);
}

wp_status_t GeminiProviderEngine::get_ext_transport(
    std::string_view origin_url, wp_transport_t **out_tr, wp_error_t *err
) {
    std::string key(origin_url);
    std::lock_guard<std::mutex> lock(ext_mu_);
    auto it = ext_transports_.find(key);
    if (it != ext_transports_.end() && it->second.handle != nullptr) {
        *out_tr = it->second.handle;
        return WP_OK;
    }
    wp_transport_config_t cfg{};
    wp_transport_config_init(&cfg);
    TransportGuard tg;
    wp_status_t rc = wp_transport_create(nullptr, c_from_sv(key), &cfg, nullptr, &tg.handle, err);
    if (rc != WP_OK) return rc;
    *out_tr = tg.handle;
    ext_transports_.emplace(std::move(key), std::move(tg));
    return WP_OK;
}

async::Task<wp_status_t> GeminiProviderEngine::list_models_async(
    bool force_refresh,
    std::string &out_json,
    wp_error_t *err
) {
    const auto now = std::chrono::steady_clock::now();
    if (!force_refresh) {
        std::lock_guard<std::mutex> lock(mu_);
        if (!models_json_cache_.empty() && now < models_expiry_) {
            out_json = models_json_cache_;
            co_return WP_OK;
        }
    }

    std::string raw;
    wp_error_t ot_err{};
    wp_error_init(&ot_err);
    wp_status_t rc = co_await call_batchexecute_async(
        "otAQ7b", "[null,null,0,null,null,null,null,null,null,null,1]", "/app", false, raw, &ot_err
    );
    if (rc == WP_OK) {
        std::vector<GeminiModelEntry> parsed_models;
        std::string parsed_json;
        wp_status_t prc = parse_otAQ7b_catalog(raw, parsed_models, parsed_json, &ot_err);
        if (prc == WP_OK) {
            {
                std::lock_guard<std::mutex> lock(mu_);
                models_meta_ = std::move(parsed_models);
                default_model_id_ = models_meta_.empty() ? std::string{} : models_meta_.front().id;
                models_json_cache_ = parsed_json;
                models_expiry_ = std::chrono::steady_clock::now() + std::chrono::seconds(300);
            }
            out_json = std::move(parsed_json);
            wp_error_reset(&ot_err);
            co_return WP_OK;
        }
        rc = prc;
    }

    const bool is_loopback =
        origin_.find("://127.0.0.1") != std::string::npos ||
        origin_.find("://localhost") != std::string::npos ||
        origin_.find("://[::1]") != std::string::npos;
    const bool mock_fallback =
        is_loopback &&
        (ot_err.http_status == 404 ||
         (rc == WP_ERR_COMPATIBILITY && (ot_err.http_status == 200 || ot_err.http_status == 0)));
    if (mock_fallback) {
        wp_error_reset(&ot_err);
        out_json = R"({"default_model":"gemini-2.5-flash","models":[{"id":"gemini-2.5-flash","name":"Gemini 2.5 Flash"},{"id":"gemini-2.5-pro","name":"Gemini 2.5 Pro"},{"id":"gemini-2.0-flash","name":"Gemini 2.0 Flash"}]})";
        {
            std::lock_guard<std::mutex> lock(mu_);
            models_json_cache_ = out_json;
            models_expiry_ = std::chrono::steady_clock::now() + std::chrono::seconds(300);
        }
        co_return WP_OK;
    }

    if (err != nullptr) {
        set_error(
            err,
            rc,
            (ot_err.message != nullptr && ot_err.message[0] != '\0')
                ? std::string_view(ot_err.message)
                : std::string_view("Gemini model catalog request failed"),
            "gemini",
            ot_err.http_status,
            ot_err.retry_after_ms
        );
    }
    wp_error_reset(&ot_err);
    co_return rc;
}

async::Task<wp_status_t> GeminiProviderEngine::list_chats_async(
    std::string cursor,
    std::uint32_t limit,
    std::string &out_json,
    wp_error_t *err
) {
    std::uint32_t lim = limit == 0 ? 50u : limit;
    json::JsonBuilder jb;
    auto *arr = jb.make_root_arr();
    jb.arr_append_i64(arr, static_cast<std::int64_t>(lim));
    if (cursor.empty()) jb.arr_append_null(arr);
    else jb.arr_append_str(arr, cursor);
    auto *inner = jb.new_arr();
    jb.arr_append_i64(inner, 0);
    jb.arr_append_null(inner);
    jb.arr_append_i64(inner, 1);
    jb.arr_append(arr, inner);
    std::string raw;
    wp_status_t rc =
        co_await call_batchexecute_async("MaZiqc", jb.dump().value_or("[]"), "/app", true, raw, err);
    if (rc != WP_OK) co_return rc;
    out_json = normalize_page_json(raw, false);
    co_return WP_OK;
}

static bool extract_latest_gemini_meta(
    std::string_view chat_id,
    std::string_view raw_json,
    std::array<std::string, 3> &out_meta
) {
    auto doc = json::JsonDoc::parse(raw_json, nullptr);
    if (!doc.has_value() || !yyjson_is_arr(doc->root())) return false;
    yyjson_val *turns = yyjson_arr_get(doc->root(), 0);
    if (!yyjson_is_arr(turns) || yyjson_arr_size(turns) == 0) return false;
    yyjson_val *latest = yyjson_arr_get(turns, 0);
    yyjson_val *t0 = yyjson_is_arr(latest) ? yyjson_arr_get(latest, 0) : nullptr;
    std::string rid;
    if (yyjson_is_arr(t0)) {
        if (auto s = json::JsonDoc::as_str(yyjson_arr_get(t0, 1)); s.has_value()) {
            rid.assign(*s);
        }
    }
    if (rid.empty()) return false;
    yyjson_val *t3 = yyjson_is_arr(latest) ? yyjson_arr_get(latest, 3) : nullptr;
    yyjson_val *t30 = yyjson_is_arr(t3) ? yyjson_arr_get(t3, 0) : nullptr;
    yyjson_val *t300 = yyjson_is_arr(t30) ? yyjson_arr_get(t30, 0) : nullptr;
    std::string rcid;
    if (yyjson_is_arr(t300)) {
        if (auto s = json::JsonDoc::as_str(yyjson_arr_get(t300, 0)); s.has_value()) {
            rcid.assign(*s);
        }
    }
    out_meta[0] = std::string(chat_id);
    out_meta[1] = std::move(rid);
    out_meta[2] = std::move(rcid);
    return true;
}

async::Task<wp_status_t> GeminiProviderEngine::get_chat_async(
    std::string chat_id,
    std::string &out_json,
    wp_error_t *err
) {
    if (chat_id.empty()) {
        co_return set_error(err, WP_ERR_INVALID_ARG, "chat_id must not be empty", "gemini");
    }
    json::JsonBuilder jb;
    auto *arr = jb.make_root_arr();
    jb.arr_append_str(arr, chat_id);
    jb.arr_append_i64(arr, 10);
    jb.arr_append_null(arr);
    jb.arr_append_i64(arr, 1);
    wp_status_t rc =
        co_await call_batchexecute_async("hNvQHb", jb.dump().value_or("[]"), "/app", false, out_json, err);
    if (rc == WP_OK) {
        std::array<std::string, 3> meta{};
        if (extract_latest_gemini_meta(chat_id, out_json, meta)) {
            const size_t bytes = sizeof(meta) + meta[0].size() + meta[1].size() + meta[2].size();
            metadata_.put(meta[0], meta, bytes);
        }
    }
    co_return rc;
}

async::Task<wp_status_t> GeminiProviderEngine::rename_chat_async(
    std::string chat_id,
    std::string title,
    wp_error_t *err
) {
    if (chat_id.empty() || title.empty()) {
        co_return set_error(err, WP_ERR_INVALID_ARG, "chat_id and title must not be empty", "gemini");
    }
    json::JsonBuilder jb;
    auto *arr = jb.make_root_arr();
    jb.arr_append_null(arr);
    auto *outer_fields = jb.new_arr();
    auto *f = jb.new_arr();
    jb.arr_append_str(f, "title");
    jb.arr_append(outer_fields, f);
    jb.arr_append(arr, outer_fields);
    auto *target = jb.new_arr();
    jb.arr_append_str(target, chat_id);
    jb.arr_append_str(target, title);
    jb.arr_append(arr, target);

    std::string payload;
    wp_status_t rc =
        co_await call_batchexecute_async("MUAZcd", jb.dump().value_or("[]"), "/app", false, payload, err);
    if (rc != WP_OK) co_return rc;

    auto doc = json::JsonDoc::parse(payload, err);
    if (!doc.has_value()) co_return WP_ERR_COMPATIBILITY;
    yyjson_val *row = rpc_path(doc->root(), 1);
    if (json::JsonDoc::as_str(arr_idx(row, 0)) != chat_id ||
        json::JsonDoc::as_str(arr_idx(row, 1)) != title) {
        co_return set_error(
            err,
            WP_ERR_PROVIDER,
            "Gemini conversation rename could not be confirmed by the server",
            "gemini"
        );
    }
    co_return WP_OK;
}

async::Task<wp_status_t> GeminiProviderEngine::delete_chat_async(std::string chat_id, wp_error_t *err) {
    if (chat_id.empty()) {
        co_return set_error(err, WP_ERR_INVALID_ARG, "chat_id must not be empty", "gemini");
    }
    metadata_.invalidate(chat_id);
    json::JsonBuilder jb;
    auto *arr = jb.make_root_arr();
    jb.arr_append_str(arr, chat_id);
    std::string ignored;
    co_return co_await call_batchexecute_async("GzXR5e", jb.dump().value_or("[]"), "/app", true, ignored, err);
}

async::Task<wp_status_t> GeminiProviderEngine::branch_chat_async(
    std::string chat_id,
    std::string message_id,
    std::string &out_json,
    wp_error_t *err
) {
    if (chat_id.empty()) {
        co_return set_error(err, WP_ERR_INVALID_ARG, "chat_id must not be empty", "gemini");
    }
    std::string_view turn_id = message_id;
    if (turn_id.ends_with(":model")) {
        turn_id.remove_suffix(6);
    } else if (turn_id.ends_with(":user")) {
        turn_id.remove_suffix(5);
    }
    std::string resolved_turn(turn_id);
    if (resolved_turn.empty()) {
        std::string hist_json;
        wp_status_t hrc = co_await get_chat_async(chat_id, hist_json, err);
        if (hrc != WP_OK) co_return hrc;
        auto hdoc = json::JsonDoc::parse(hist_json, err);
        if (!hdoc.has_value()) {
            co_return err && err->status != WP_OK ? err->status : WP_ERR_COMPATIBILITY;
        }
        yyjson_val *turns = arr_idx(hdoc->root(), 0);
        yyjson_val *latest = arr_idx(turns, 0);
        yyjson_val *tmeta = arr_idx(latest, 0);
        if (auto rid = json::JsonDoc::as_str(arr_idx(tmeta, 1)); rid.has_value() && !rid->empty()) {
            resolved_turn.assign(*rid);
        }
    }
    if (resolved_turn.empty()) {
        co_return set_error(err, WP_ERR_INVALID_ARG, "turn_id could not be resolved for branch", "gemini");
    }

    json::JsonBuilder jb;
    auto *arr = jb.make_root_arr();
    jb.arr_append_str(arr, chat_id);
    jb.arr_append_str(arr, resolved_turn);

    std::string raw;
    wp_status_t rc =
        co_await call_batchexecute_async("KDNZr", jb.dump().value_or("[]"), "/app", false, raw, err);
    if (rc != WP_OK) co_return rc;

    auto doc = json::JsonDoc::parse(raw, err);
    if (!doc.has_value()) co_return err && err->status != WP_OK ? err->status : WP_ERR_COMPATIBILITY;

    yyjson_val *row = arr_idx(doc->root(), 0);
    if (yyjson_is_arr(arr_idx(row, 0))) {
        row = arr_idx(row, 0);
    }
    auto remote = json::JsonDoc::as_str(arr_idx(row, 0));
    if (!remote.has_value() || !remote->starts_with("c_") || *remote == chat_id) {
        co_return set_error(
            err, WP_ERR_PROVIDER, "Gemini did not confirm a new branched conversation", "gemini"
        );
    }
    std::string title = "Gemini Chat";
    if (auto t = json::JsonDoc::as_str(arr_idx(row, 1)); t.has_value() && !t->empty()) {
        title.assign(*t);
    }
    json::JsonBuilder ojb;
    auto *obj = ojb.make_root_obj();
    ojb.obj_add_str(obj, "id", *remote);
    ojb.obj_add_str(obj, "title", title);
    out_json = ojb.dump().value_or("{}");
    co_return WP_OK;
}

async::Task<wp_status_t> GeminiProviderEngine::list_projects_async(
    std::string,
    std::uint32_t,
    std::string &out_json,
    wp_error_t *err
) {
    std::string raw;
    wp_status_t rc =
        co_await call_batchexecute_async("CNgdBe", R"([2,["en"],0,null,[2]])", "/notebooks/view", true, raw, err);
    if (rc != WP_OK) co_return rc;
    out_json = normalize_gemini_projects_list(raw);
    co_return WP_OK;
}

wp_status_t GeminiProviderEngine::audio_limits(std::string &out_json, wp_error_t *) {
    out_json = wp::core::audio::provider_audio_limits_json(WP_PROVIDER_GEMINI);
    return WP_OK;
}

async::Task<wp_status_t> GeminiProviderEngine::send_stream_async(
    const wp_chat_send_options_t *opts,
    wp_stream_event_cb on_event,
    transport::BackpressureController *bp,
    void *userdata,
    wp_timing_snapshot_t *out_timing,
    wp_error_t *err
) {
    std::string prompt_str(sv_from_c(opts->prompt));
    const wp_message_action_t action_val = opts->action;
    const std::string req_model(sv_from_c(opts->model));
    const std::string req_eff(sv_from_c(opts->effort));
    const std::string chat_id(sv_from_c(opts->chat_id));
    const std::string target_msg(sv_from_c(opts->target_message_id));
    const uint8_t temporary_flag = opts->temporary;
    const wp_tool_kind_t tool_val = opts->tool;
    wp_cancel_token_t *cancel_tok = opts->cancel_token;

    if (prompt_str.empty() && action_val != WP_ACTION_RETRY) {
        co_return set_error(err, WP_ERR_INVALID_ARG, "Prompt must not be empty", "gemini");
    }

    co_await ensure_models_loaded_async();

    std::string tok;
    std::string bl;
    std::string sid;
    std::uint64_t reqid = 0;
    std::optional<GeminiModelEntry> selected_model;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (token_.empty()) {
            co_return set_error(err, WP_ERR_ACCOUNT_PAUSED, "Gemini session is not initialized", "gemini");
        }
        tok = token_;
        bl = bl_;
        sid = sid_;
        reqid = reqid_;
        reqid_ += 100000;
        if (!req_model.empty()) {
            for (const auto &gm : models_meta_) {
                if (gm.id == req_model || gm.remote_id == req_model) {
                    selected_model = gm;
                    break;
                }
            }
        }
        if (!selected_model.has_value() && !models_meta_.empty()) {
            selected_model = models_meta_.front();
        }
    }
    std::optional<int> model_number;
    std::optional<int> model_thinking;
    std::optional<std::string> selector_id;
    int cap_val = 1;
    int cap_slot = 12;
    if (selected_model.has_value()) {
        model_number = selected_model->number;
        selector_id = selected_model->selector_id;
        cap_val = selected_model->capacity;
        cap_slot = selected_model->capacity_slot;
        if (!req_eff.empty()) {
            std::string norm_eff = ascii_lower(req_eff);
            if (norm_eff == "low" || norm_eff == "dusuk") norm_eff = "standard";
            else if (norm_eff == "high" || norm_eff == "yuksek") norm_eff = "extended";
            for (const auto &[eid, code] : selected_model->efforts) {
                if (eid == norm_eff) {
                    model_thinking = code;
                    break;
                }
            }
        }
        if (!model_thinking.has_value()) {
            model_thinking = selected_model->default_thinking;
        }
    }

    StreamEventEmitter emitter(on_event, userdata);
    emitter.mark_preparing();

    std::string resolved_prompt(prompt_str);
    std::array<std::string, 3> meta_ctx{};
    if (!chat_id.empty()) {
        if (auto cached = metadata_.get(chat_id)) {
            meta_ctx = std::move(*cached);
        } else {
            meta_ctx[0] = chat_id;
        }
    }

    const bool is_action =
        (action_val == WP_ACTION_RETRY || action_val == WP_ACTION_EDIT) && !chat_id.empty();
    bool is_retry = (action_val == WP_ACTION_RETRY);
    std::optional<json::JsonDoc> action_hist_doc;
    yyjson_val *action_files_val = nullptr;

    if (is_action) {
        std::string_view target_rid = target_msg;
        if (target_rid.ends_with(":model")) {
            target_rid.remove_suffix(6);
        } else if (target_rid.ends_with(":user")) {
            target_rid.remove_suffix(5);
        }

        std::string hist_json;
        wp_status_t hrc = co_await get_chat_async(chat_id, hist_json, err);
        if (hrc != WP_OK) {
            emitter.emit_terminal_failure(false);
            co_return hrc;
        }
        action_hist_doc = json::JsonDoc::parse(hist_json, err);
        if (!action_hist_doc.has_value()) {
            emitter.emit_terminal_failure(false);
            co_return err && err->status != WP_OK ? err->status : WP_ERR_COMPATIBILITY;
        }
        yyjson_val *turns = yyjson_arr_get(action_hist_doc->root(), 0);
        if (!yyjson_is_arr(turns) || yyjson_arr_size(turns) == 0) {
            emitter.emit_terminal_failure(false);
            co_return set_error(err, WP_ERR_REMOTE_NOT_FOUND, "Gemini turn history not found", "gemini");
        }
        size_t tcount = yyjson_arr_size(turns);
        size_t selected_index = tcount;
        if (target_rid.empty()) {
            selected_index = 0;
        } else {
            for (size_t ti = 0; ti < tcount; ++ti) {
                yyjson_val *t = yyjson_arr_get(turns, ti);
                yyjson_val *t0 = yyjson_is_arr(t) ? yyjson_arr_get(t, 0) : nullptr;
                auto trid = yyjson_is_arr(t0) ? json::JsonDoc::as_str(yyjson_arr_get(t0, 1))
                                              : std::nullopt;
                if (trid.has_value() && *trid == target_rid) {
                    selected_index = ti;
                    break;
                }
                // Legacy fallback: match candidate ID (rc_...) stored by older sync_chat callers.
                yyjson_val *t3 = yyjson_is_arr(t) ? yyjson_arr_get(t, 3) : nullptr;
                yyjson_val *t30 = yyjson_is_arr(t3) ? yyjson_arr_get(t3, 0) : nullptr;
                yyjson_val *t300 = yyjson_is_arr(t30) ? yyjson_arr_get(t30, 0) : nullptr;
                auto trcid = yyjson_is_arr(t300) ? json::JsonDoc::as_str(yyjson_arr_get(t300, 0))
                                                 : std::nullopt;
                if (trcid.has_value() && *trcid == target_rid) {
                    selected_index = ti;
                    break;
                }
            }
        }
        if (selected_index >= tcount) {
            emitter.emit_terminal_failure(false);
            co_return set_error(err, WP_ERR_REMOTE_NOT_FOUND, "Gemini target message not found", "gemini");
        }
        yyjson_val *original = yyjson_arr_get(turns, selected_index);
        yyjson_val *orig2 = yyjson_is_arr(original) ? yyjson_arr_get(original, 2) : nullptr;
        yyjson_val *orig20 = yyjson_is_arr(orig2) ? yyjson_arr_get(orig2, 0) : nullptr;
        if (action_val == WP_ACTION_RETRY) {
            if (auto oprompt = yyjson_is_arr(orig20)
                                   ? json::JsonDoc::as_str(yyjson_arr_get(orig20, 0))
                                   : std::nullopt;
                oprompt.has_value()) {
                resolved_prompt = std::string(*oprompt);
            }
            if (resolved_prompt.empty()) {
                emitter.emit_terminal_failure(false);
                co_return set_error(
                    err, WP_ERR_COMPATIBILITY, "Could not resolve original Gemini prompt for retry", "gemini"
                );
            }
            is_retry = (selected_index == 0);
        }
        if (yyjson_val *af = yyjson_is_arr(orig20) ? yyjson_arr_get(orig20, 3) : nullptr;
            yyjson_is_arr(af) && yyjson_arr_size(af) > 0) {
            action_files_val = af;
        }
        meta_ctx[0] = chat_id;
        if (selected_index + 1 < tcount) {
            yyjson_val *nt = yyjson_arr_get(turns, selected_index + 1);
            yyjson_val *nt0 = yyjson_is_arr(nt) ? yyjson_arr_get(nt, 0) : nullptr;
            auto nrid = yyjson_is_arr(nt0) ? json::JsonDoc::as_str(yyjson_arr_get(nt0, 1)) : std::nullopt;
            yyjson_val *nt3 = yyjson_is_arr(nt) ? yyjson_arr_get(nt, 3) : nullptr;
            yyjson_val *nt30 = yyjson_is_arr(nt3) ? yyjson_arr_get(nt3, 0) : nullptr;
            yyjson_val *nt300 = yyjson_is_arr(nt30) ? yyjson_arr_get(nt30, 0) : nullptr;
            auto nrcid =
                yyjson_is_arr(nt300) ? json::JsonDoc::as_str(yyjson_arr_get(nt300, 0)) : std::nullopt;
            if (!nrid.has_value() || nrid->empty() || !nrcid.has_value() || nrcid->empty()) {
                emitter.emit_terminal_failure(false);
                co_return set_error(
                    err, WP_ERR_COMPATIBILITY, "Could not retrieve Gemini conversation continuation IDs", "gemini"
                );
            }
            meta_ctx[1] = std::string(*nrid);
            meta_ctx[2] = std::string(*nrcid);
        } else {
            meta_ctx[1].clear();
            meta_ctx[2].clear();
        }
    } else if (!target_msg.empty()) {
        meta_ctx[1] = target_msg;
    } else if (!chat_id.empty() && temporary_flag == 0 && meta_ctx[1].empty()) {
        // Hydrate continuation IDs (r_..., rc_...) on cache miss so follow-up turns
        // after a restart do not submit ["c_...", null, null] and reset/stall the chat.
        std::string hist_json;
        wp_error_t herr{};
        wp_error_init(&herr);
        if (co_await get_chat_async(chat_id, hist_json, &herr) == WP_OK) {
            (void)extract_latest_gemini_meta(chat_id, hist_json, meta_ctx);
        }
        wp_error_reset(&herr);
    }

    std::vector<std::pair<std::string, std::string>> uploaded_files;
    if (opts->attachment_count > 0 && opts->attachments != nullptr) {
        for (size_t i = 0; i < opts->attachment_count; ++i) {
            std::string fname;
            std::string fmime;
            std::vector<std::uint8_t> fbytes;
            if (!read_attachment_input(opts->attachments[i], fname, fmime, fbytes, err)) {
                emitter.emit_terminal_failure(false);
                co_return err && err->status != WP_OK ? err->status : WP_ERR_INVALID_ARG;
            }
            std::string boundary;
            std::string mbody = build_multipart_form_data(
                "file", fname, fmime, fbytes.data(), fbytes.size(), boundary
            );
            std::string push_id_hdr;
            {
                std::lock_guard<std::mutex> lk(mu_);
                push_id_hdr = push_id_.empty() ? std::string("feeds/mcudyrk2a4khkz") : push_id_;
            }
            std::vector<std::pair<std::string, std::string>> uhdrs = {
                {"Origin", "https://gemini.google.com"},
                {"Referer", "https://gemini.google.com/"},
                {"X-Tenant-Id", "bard-storage"},
                {"Push-ID", push_id_hdr},
                {"content-type", "multipart/form-data; boundary=" + boundary},
            };
            HttpRespGuard uresp;
            std::string upload_url =
                (origin_.find("127.0.0.1") != std::string::npos ||
                 origin_.find("localhost") != std::string::npos)
                    ? "/upload"
                    : "https://content-push.googleapis.com/upload";
            wp_transport_t *up_tr = transport_.handle;
            if (auto up_origin = extract_http_origin(upload_url);
                up_origin.has_value() && *up_origin != origin_) {
                wp_status_t tr_crc = get_ext_transport(*up_origin, &up_tr, err);
                if (tr_crc != WP_OK) {
                    emitter.emit_terminal_failure(false);
                    co_return tr_crc;
                }
            }
            wp_status_t urc = co_await http_send_raw_async(
                up_tr,
                "POST",
                std::move(upload_url),
                std::move(uhdrs),
                {},
                std::move(mbody),
                true,
                cancel_tok,
                uresp,
                nullptr,
                err
            );
            if (urc != WP_OK) {
                emitter.emit_terminal_failure(false);
                co_return urc;
            }
            uploaded_files.emplace_back(std::string(uresp.text()), fname + "|" + fmime);
        }
    }

    // Build [null, json.dumps(body[0..80])] or [0..98] for actions matching Gemini StreamGenerate JSPB schema
    json::JsonBuilder bjb;
    auto *b = bjb.make_root_arr();
    auto *prompt_blk = bjb.new_arr();
    bjb.arr_append_str(prompt_blk, resolved_prompt);
    bjb.arr_append_i64(prompt_blk, 0);
    bjb.arr_append_null(prompt_blk);
    if (!uploaded_files.empty()) {
        auto *farr = bjb.new_arr();
        for (const auto &[ref, nm] : uploaded_files) {
            auto bar = nm.find('|');
            std::string fn = bar == std::string::npos ? nm : nm.substr(0, bar);
            auto *entry = bjb.new_arr();
            auto *inner = bjb.new_arr();
            bjb.arr_append_str(inner, ref);
            bjb.arr_append_i64(inner, 1);
            bjb.arr_append(entry, inner);
            bjb.arr_append_str(entry, fn);
            bjb.arr_append(farr, entry);
        }
        bjb.arr_append(prompt_blk, farr);
    } else if (action_files_val != nullptr) {
        yyjson_mut_val *copied = yyjson_val_mut_copy(bjb.doc(), action_files_val);
        if (copied != nullptr) bjb.arr_append(prompt_blk, copied);
        else bjb.arr_append_null(prompt_blk);
    } else {
        bjb.arr_append_null(prompt_blk);
    }
    bjb.arr_append_null(prompt_blk);
    bjb.arr_append_null(prompt_blk);
    bjb.arr_append_i64(prompt_blk, 0);

    auto *langs = bjb.new_arr();
    bjb.arr_append_str(langs, "en");

    auto *ctx_arr = bjb.new_arr();
    for (const auto &s : meta_ctx) {
        if (s.empty()) bjb.arr_append_null(ctx_arr);
        else bjb.arr_append_str(ctx_arr, s);
    }

    std::string req_uuid = generate_uuid_v4();
    for (char &ch : req_uuid) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));

    auto make_i64_arr1 = [&](std::int64_t v) {
        auto *a = bjb.new_arr();
        bjb.arr_append_i64(a, v);
        return a;
    };

    const bool has_action = (action_val == WP_ACTION_RETRY || action_val == WP_ACTION_EDIT);
    const size_t body_max = has_action ? 98 : 80;
    for (size_t idx = 0; idx <= body_max; ++idx) {
        if (idx == 0) bjb.arr_append(b, prompt_blk);
        else if (idx == 1) bjb.arr_append(b, langs);
        else if (idx == 2) bjb.arr_append(b, ctx_arr);
        else if (idx == 6) bjb.arr_append(b, make_i64_arr1(has_action ? 0 : 1));
        else if (idx == 7) bjb.arr_append_i64(b, 1);
        else if (idx == 10) bjb.arr_append_i64(b, 1);
        else if (idx == 11) bjb.arr_append_i64(b, 0);
        else if (idx == 17) {
            if (has_action) {
                bjb.arr_append_null(b);
            } else {
                auto *outer17 = bjb.new_arr();
                auto *inner17 = bjb.new_arr();
                bjb.arr_append_i64(inner17, tool_val == WP_TOOL_IMAGE_GENERATION ? 2 : 0);
                bjb.arr_append(outer17, inner17);
                bjb.arr_append(b, outer17);
            }
        } else if (idx == 18) bjb.arr_append_i64(b, (has_action && is_retry) ? 2 : 0);
        else if (idx == 27) bjb.arr_append_i64(b, 1);
        else if (idx == 30) bjb.arr_append(b, make_i64_arr1(4));
        else if (idx == 32 && has_action) bjb.arr_append_i64(b, 1);
        else if (idx == 41) bjb.arr_append(b, make_i64_arr1(1));
        else if (idx == 45 && temporary_flag != 0) {
            bjb.arr_append_i64(b, 1);
        } else if (idx == 49 && tool_val != WP_TOOL_NONE) {
            if (tool_val == WP_TOOL_WEB_SEARCH) bjb.arr_append_i64(b, 13);
            else if (tool_val == WP_TOOL_IMAGE_GENERATION) bjb.arr_append_i64(b, 0);
            else if (tool_val == WP_TOOL_DEEP_RESEARCH) bjb.arr_append_i64(b, 1);
            else bjb.arr_append_null(b);
        } else if (idx == 53) bjb.arr_append_i64(b, 0);
        else if (idx == 55 && has_action) bjb.arr_append(b, bjb.new_arr());
        else if (idx == 59) bjb.arr_append_str(b, req_uuid);
        else if (idx == 61) {
            auto *a61 = bjb.new_arr();
            if (has_action) {
                bjb.arr_append_null(a61);
                bjb.arr_append_null(a61);
                bjb.arr_append_null(a61);
                bjb.arr_append_i64(a61, 0);
            }
            bjb.arr_append(b, a61);
        } else if (idx == 68) bjb.arr_append_i64(b, 1);
        else if (idx == 72 && has_action) bjb.arr_append_i64(b, is_retry ? 7 : 2);
        else if (idx == 79 && model_number.has_value()) bjb.arr_append_i64(b, *model_number);
        else if (idx == 80 && model_thinking.has_value()) bjb.arr_append_i64(b, *model_thinking);
        else if (idx == 91 && has_action) bjb.arr_append_i64(b, 1);
        else if (idx == 96 && has_action) bjb.arr_append_i64(b, 0);
        else if (idx == 98 && has_action) bjb.arr_append_i64(b, 1);
        else {
            bjb.arr_append_null(b);
        }
    }
    std::string inner_json = bjb.dump().value_or("[]");

    json::JsonBuilder ojb;
    auto *oroot = ojb.make_root_arr();
    ojb.arr_append_null(oroot);
    ojb.arr_append_str(oroot, inner_json);
    std::string freq = ojb.dump().value_or("[]");
    std::string form = "at=" + url_encode(tok) + "&f.req=" + url_encode(freq);

    std::string stream_path =
        "/_/BardChatUi/data/assistant.lamda.BardFrontendService/StreamGenerate?bl=" +
        url_encode(bl) + "&f.sid=" + url_encode(sid) +
        "&hl=en&_reqid=" + std::to_string(reqid) + "&rt=c";

    std::string req_id_hdr = "[\"" + req_uuid + "\",1]";
    json::JsonBuilder sjb;
    auto *sarr = sjb.make_root_arr();
    sjb.arr_append_i64(sarr, 1);
    sjb.arr_append_null(sarr);
    sjb.arr_append_null(sarr);
    sjb.arr_append_null(sarr);
    if (selector_id.has_value()) sjb.arr_append_str(sarr, *selector_id);
    else sjb.arr_append_null(sarr);
    sjb.arr_append_null(sarr);
    sjb.arr_append_null(sarr);
    sjb.arr_append_i64(sarr, temporary_flag != 0 ? 1 : 0);
    auto *s_caps = sjb.new_arr();
    for (int cv : {4, 5, 6, 8}) sjb.arr_append_i64(s_caps, cv);
    sjb.arr_append(sarr, s_caps);
    sjb.arr_append_null(sarr);
    sjb.arr_append_null(sarr);
    for (int pad = 11; pad < cap_slot - 1; ++pad) {
        sjb.arr_append_null(sarr);
    }
    sjb.arr_append_i64(sarr, cap_val);
    sjb.arr_append_null(sarr);
    sjb.arr_append_null(sarr);
    if (model_number.has_value()) sjb.arr_append_i64(sarr, *model_number);
    else sjb.arr_append_null(sarr);
    if (model_thinking.has_value()) sjb.arr_append_i64(sarr, *model_thinking);
    else sjb.arr_append_null(sarr);
    if (!sid.empty()) sjb.arr_append_str(sarr, sid);
    else sjb.arr_append_null(sarr);
    std::string selector_hdr = sjb.dump().value_or("[1]");
    auto hdrs = default_headers();
    hdrs.emplace_back("content-type", "application/x-www-form-urlencoded;charset=utf-8");
    hdrs.emplace_back("x-goog-ext-525005358-jspb", req_id_hdr);
    hdrs.emplace_back("x-goog-ext-525001261-jspb", selector_hdr);
    hdrs.emplace_back("x-goog-ext-73010989-jspb", "[0]");
    hdrs.emplace_back("x-goog-ext-73010990-jspb", "[0,0,0]");

    struct StreamCtx {
        StreamEventEmitter &emitter;
        wp::core::frames::JspbDecoder jspb;
        std::array<std::string, 3> meta;
        std::string last_text;
        std::string last_thoughts;
        bool completed = false;
        wp_status_t frame_rc = WP_OK;
        wp_error_t *out_err = nullptr;
    } sctx{
        emitter,
        wp::core::frames::JspbDecoder(")]}'\n\n", 8u * 1024u * 1024u, true),
        meta_ctx,
        {},
        {},
        false,
        WP_OK,
        err,
    };

    std::unordered_set<std::string> seen_sources;
    std::unordered_set<std::string> seen_files;

    auto handle_single_frame = [&](yyjson_val *frame) -> int {
        auto frame_tag = json::JsonDoc::as_str(arr_idx(frame, 0));
        if (!frame_tag.has_value() || *frame_tag != "wrb.fr") return 0;

        yyjson_val *rej = rpc_path(frame, 5, 2, 0, 1, 0);
        if (rej != nullptr && !yyjson_is_null(rej)) {
            std::string code_str;
            if (auto s = json::JsonDoc::as_str(rej)) code_str.assign(*s);
            else if (auto n = json::JsonDoc::as_i64(rej)) code_str = std::to_string(*n);
            if (code_str == "1037") {
                sctx.frame_rc = set_error(
                    sctx.out_err,
                    WP_ERR_RATE_LIMITED,
                    "Gemini rate limit reached.",
                    "Gemini",
                    0,
                    -1,
                    WP_TRISTATE_FALSE
                );
                return 1;
            }
            if (!code_str.empty()) {
                sctx.frame_rc = set_error(
                    sctx.out_err,
                    WP_ERR_PROVIDER,
                    "Gemini rejected the generation request (code=" + code_str + ")",
                    "gemini"
                );
                return 1;
            }
        }

        auto payload = json::JsonDoc::as_str(arr_idx(frame, 2));
        if (!payload.has_value() || payload->empty()) return 0;

        auto bdoc = json::JsonDoc::parse(*payload, nullptr);
        if (!bdoc.has_value() || !yyjson_is_arr(bdoc->root())) {
            sctx.frame_rc = set_error(
                sctx.out_err, WP_ERR_COMPATIBILITY, "Gemini response body format has changed", "gemini"
            );
            return 1;
        }
        yyjson_val *body = bdoc->root();

        if (yyjson_val *ret = arr_idx(body, 1); yyjson_is_arr(ret)) {
            for (size_t i = 0; i < 3; ++i) {
                if (auto v = json::JsonDoc::as_str(arr_idx(ret, i)); v.has_value() && !v->empty()) {
                    sctx.meta[i].assign(*v);
                }
            }
        }
        if (json::JsonDoc::as_str(arr_idx(body, 25)).has_value()) {
            sctx.completed = true;
        }

        yyjson_val *cands = arr_idx(body, 4);
        size_t cidx = 0;
        size_t cmax = 0;
        yyjson_val *cand = nullptr;
        yyjson_arr_foreach(cands, cidx, cmax, cand) {
            auto rcid = json::JsonDoc::as_str(arr_idx(cand, 0));
            if (!rcid.has_value() || rcid->empty()) continue;
            sctx.meta[2].assign(*rcid);

            if (json::JsonDoc::as_i64(rpc_path(cand, 8, 0)) == 2) {
                sctx.completed = true;
            }

            // Thoughts at candidate[37][0][0]
            if (auto thoughts = json::JsonDoc::as_str(rpc_path(cand, 37, 0, 0));
                thoughts.has_value() && !thoughts->empty() && *thoughts != sctx.last_thoughts) {
                bool is_append = thoughts->starts_with(sctx.last_thoughts);
                std::string_view piece = is_append ? thoughts->substr(sctx.last_thoughts.size()) : *thoughts;
                sctx.last_thoughts.assign(*thoughts);
                if (is_append ? !emitter.emit_thinking_delta(*rcid, piece)
                              : !emitter.emit_thinking_replace(*rcid, piece)) {
                    return 1;
                }
            }

            // Text at candidate[1][0] with card_content fallback candidate[22][0]
            auto text = json::JsonDoc::as_str(rpc_path(cand, 1, 0));
            if (text.has_value() &&
                (text->starts_with("http://googleusercontent.com/card_content/") ||
                 text->starts_with("https://googleusercontent.com/card_content/"))) {
                if (auto fb = json::JsonDoc::as_str(rpc_path(cand, 22, 0)); fb.has_value() && !fb->empty()) {
                    text = fb;
                }
            }
            if (text.has_value() && !text->empty() && *text != sctx.last_text) {
                bool is_append = text->starts_with(sctx.last_text);
                std::string_view piece = is_append ? text->substr(sctx.last_text.size()) : *text;
                sctx.last_text.assign(*text);
                if (is_append ? !emitter.emit_output_delta(*rcid, piece)
                              : !emitter.emit_output_replace(*rcid, piece)) {
                    return 1;
                }
            }

            auto emit_img = [&](std::string_view url,
                                std::string_view name,
                                std::string_view media_type,
                                std::string_view alias) -> bool {
                if (url.empty() || !seen_files.emplace(url).second) return true;
                json::JsonBuilder ajb;
                auto *aobj = ajb.make_root_obj();
                std::string_view eff_id = alias.empty() ? url : alias;
                std::string_view eff_name = name.empty() ? std::string_view("image.png") : name;
                ajb.obj_add_str(aobj, "id", eff_id);
                ajb.obj_add_str(aobj, "kind", "image");
                ajb.obj_add_str(aobj, "name", eff_name);
                ajb.obj_add_str(aobj, "remote_url", url);
                if (!media_type.empty()) ajb.obj_add_str(aobj, "media_type", media_type);
                return emitter.emit_artifact(*rcid, "", ajb.dump().value_or("{}"));
            };
            yyjson_val *cand_rich = arr_idx(cand, 12);
            if (yyjson_val *gen_imgs = arr_idx(jspb_field(cand_rich, 7), 0); yyjson_is_arr(gen_imgs)) {
                size_t iidx = 0, imax = 0;
                yyjson_val *gitem = nullptr;
                yyjson_arr_foreach(gen_imgs, iidx, imax, gitem) {
                    auto iurl = json::JsonDoc::as_str(rpc_path(gitem, 0, 3, 3));
                    if (!iurl.has_value() || iurl->empty()) continue;
                    auto iname = json::JsonDoc::as_str(rpc_path(gitem, 0, 3, 2)).value_or("");
                    auto imime = json::JsonDoc::as_str(rpc_path(gitem, 0, 3, 11)).value_or("image/png");
                    auto ialias = json::JsonDoc::as_str(rpc_path(gitem, 1, 0)).value_or("");
                    if (!emit_img(*iurl, iname, imime, ialias)) return 1;
                }
            }
            if (yyjson_val *web_imgs = jspb_field(cand_rich, 1); yyjson_is_arr(web_imgs)) {
                size_t iidx = 0, imax = 0;
                yyjson_val *witem = nullptr;
                yyjson_arr_foreach(web_imgs, iidx, imax, witem) {
                    auto wurl = json::JsonDoc::as_str(rpc_path(witem, 0, 0, 0));
                    if (wurl.has_value() && !wurl->empty()) {
                        if (!emit_img(*wurl, "web-image", "", "")) return 1;
                    }
                }
            }

            auto emit_src = [&](std::string_view url, std::string_view title) -> bool {
                if (url.empty() || !seen_sources.emplace(url).second) return true;
                json::JsonBuilder sjb;
                auto *sobj = sjb.make_root_obj();
                sjb.obj_add_str(sobj, "url", url);
                if (!title.empty()) sjb.obj_add_str(sobj, "title", title);
                return emitter.emit_source(sjb.dump().value_or("{}"));
            };
            if (yyjson_val *acts = rpc_path(cand, 37, 1); yyjson_is_arr(acts)) {
                size_t aidx = 0, amax = 0;
                yyjson_val *act = nullptr;
                yyjson_arr_foreach(acts, aidx, amax, act) {
                    yyjson_val *results = arr_idx(act, 7);
                    if (!yyjson_is_arr(results)) continue;
                    size_t ridx = 0, rmax = 0;
                    yyjson_val *res = nullptr;
                    yyjson_arr_foreach(results, ridx, rmax, res) {
                        auto surl = json::JsonDoc::as_str(arr_idx(res, 1));
                        if (!surl.has_value() || surl->empty()) continue;
                        auto stitle = json::JsonDoc::as_str(arr_idx(res, 2)).value_or("");
                        if (!emit_src(*surl, stitle)) return 1;
                    }
                }
            }
            if (yyjson_val *cgroups = jspb_field(cand_rich, 43); yyjson_is_arr(cgroups)) {
                size_t gidx = 0, gmax = 0;
                yyjson_val *grp = nullptr;
                yyjson_arr_foreach(cgroups, gidx, gmax, grp) {
                    yyjson_val *entries = arr_idx(grp, 1);
                    if (!yyjson_is_arr(entries)) continue;
                    size_t eidx = 0, emax = 0;
                    yyjson_val *ent = nullptr;
                    yyjson_arr_foreach(entries, eidx, emax, ent) {
                        auto surl = json::JsonDoc::as_str(rpc_path(ent, 3, 0, 1));
                        if (!surl.has_value() || surl->empty()) continue;
                        auto stitle = json::JsonDoc::as_str(rpc_path(ent, 3, 0, 2)).value_or("");
                        if (!emit_src(*surl, stitle)) return 1;
                    }
                }
            }
        }
        return 0;
    };

    auto process_packet = [&](std::string_view packet_json) -> int {
        auto pdoc = json::JsonDoc::parse(packet_json, nullptr);
        if (!pdoc.has_value()) {
            sctx.frame_rc = set_error(
                sctx.out_err, WP_ERR_COMPATIBILITY, "Gemini JSPB packet format changed", "gemini"
            );
            return 1;
        }
        yyjson_val *root_v = pdoc->root();
        if (yyjson_is_arr(root_v)) {
            // Check whether elements are nested frames [[ "wrb.fr", ... ]] or a single frame.
            yyjson_val *first = yyjson_arr_get_first(root_v);
            if (yyjson_is_arr(first)) {
                size_t idx = 0;
                size_t max = 0;
                yyjson_val *sub = nullptr;
                yyjson_arr_foreach(root_v, idx, max, sub) {
                    if (handle_single_frame(sub) != 0) return 1;
                }
                return 0;
            }
        }
        return handle_single_frame(root_v);
    };

    struct Wrap {
        StreamCtx *ctx;
        decltype(process_packet) *fn;
    } wrap{&sctx, &process_packet};

    auto stream_cb = [](wp_bytes_view_t bytes, void *ud) -> int {
        auto *w = static_cast<Wrap *>(ud);
        wp_status_t frc = w->ctx->jspb.feed(bytes.data, bytes.len, false, *(w->fn), w->ctx->out_err);
        if (frc != WP_OK) {
            w->ctx->frame_rc = frc;
            return 1;
        }
        return (w->ctx->frame_rc != WP_OK || w->ctx->emitter.aborted()) ? 1 : 0;
    };

    emitter.mark_sending();
    wp_status_t tr_rc = co_await http_stream_async(
        transport_.handle,
        "POST",
        std::move(stream_path),
        std::move(hdrs),
        cookies_,
        std::move(form),
        true,
        cancel_tok,
        nullptr,
        stream_cb,
        bp,
        &wrap,
        out_timing,
        err
    );
    if (sctx.frame_rc != WP_OK) {
        emitter.emit_terminal_failure(false);
        co_return sctx.frame_rc;
    }
    if (tr_rc != WP_OK) {
        emitter.emit_terminal_failure(tr_rc == WP_ERR_CANCELLED);
        co_return tr_rc;
    }
    if (!emitter.aborted()) {
        wp_status_t fin_rc = sctx.jspb.feed(nullptr, 0, true, process_packet, err);
        if (fin_rc != WP_OK) {
            emitter.emit_terminal_failure(false);
            co_return fin_rc;
        }
        if (sctx.frame_rc != WP_OK) {
            emitter.emit_terminal_failure(false);
            co_return sctx.frame_rc;
        }
    }
    if (!emitter.aborted() && !sctx.completed) {
        emitter.emit_terminal_failure(false);
        co_return set_error(err, WP_ERR_STREAM, "Gemini stream ended before completion", "gemini");
    }
    if (sctx.completed && !sctx.meta[0].empty()) {
        const auto &meta = sctx.meta;
        const size_t bytes = sizeof(meta) + meta[0].size() + meta[1].size() + meta[2].size();
        metadata_.put(meta[0], meta, bytes);
    }
    if (!emitter.aborted()) {
        json::JsonBuilder cjb;
        auto *cobj = cjb.make_root_obj();
        if (!sctx.meta[0].empty()) cjb.obj_add_str(cobj, "conversation_id", sctx.meta[0]);
        if (!sctx.meta[1].empty()) {
            cjb.obj_add_str(cobj, "message_id", sctx.meta[1] + ":model");
        }
        emitter.emit_complete(cjb.dump().value_or("{}"));
    }
    co_return emitter.result(err, "gemini");
}

async::Task<wp_status_t> GeminiProviderEngine::get_project_async(
    std::string project_id, std::string &out_json, wp_error_t *err
) {
    json::JsonBuilder jb;
    auto *arr = jb.make_root_arr();
    jb.arr_append_str(arr, project_id);
    auto *langs = jb.new_arr();
    jb.arr_append_str(langs, "en");
    jb.arr_append(arr, langs);
    jb.arr_append_i64(arr, 0);
    std::string raw;
    wp_status_t rc = co_await call_batchexecute_async(
        "HcT8bb", jb.dump().value_or("[]"), notebook_source_path(project_id), false, raw, err
    );
    if (rc != WP_OK) co_return rc;
    out_json = normalize_gemini_single_project(raw, project_id, {});
    co_return WP_OK;
}

async::Task<wp_status_t> GeminiProviderEngine::create_project_async(
    std::string name,
    std::string instructions,
    std::string &out_json,
    wp_error_t *err
) {
    json::JsonBuilder jb;
    auto *outer = jb.make_root_arr();
    auto *detail = jb.new_arr();
    jb.arr_append_str(detail, name);
    jb.arr_append_str(detail, "");
    for (int i = 0; i < 6; ++i) jb.arr_append_null(detail);
    jb.arr_append_i64(detail, 0);
    jb.arr_append_null(detail);
    jb.arr_append_i64(detail, 1);
    for (int i = 0; i < 5; ++i) jb.arr_append_null(detail);
    auto *tail = jb.new_arr();
    jb.arr_append_i64(tail, 2);
    for (int i = 0; i < 3; ++i) jb.arr_append_null(tail);
    jb.arr_append_i64(tail, 1);
    jb.arr_append(detail, tail);
    jb.arr_append(outer, detail);

    std::string raw;
    wp_status_t rc =
        co_await call_batchexecute_async("oMH3Zd", jb.dump().value_or("[]"), "/app", false, raw, err);
    if (rc != WP_OK) co_return rc;

    auto doc = json::JsonDoc::parse(raw, nullptr);
    std::string created_id;
    if (doc.has_value() && yyjson_is_arr(doc->root())) {
        if (yyjson_val *found = find_created_notebook_row(doc->root())) {
            created_id = std::string(json::JsonDoc::as_str(yyjson_arr_get(found, 0)).value_or(""));
        }
    }
    if (!created_id.empty() && !instructions.empty()) {
        std::string updated;
        wp_status_t urc =
            co_await update_project_async(created_id, name, std::move(instructions), updated, err);
        if (urc == WP_OK) {
            out_json = std::move(updated);
            co_return WP_OK;
        }
    }
    out_json = normalize_gemini_single_project(raw, created_id, name);
    co_return WP_OK;
}

async::Task<wp_status_t> GeminiProviderEngine::update_project_async(
    std::string project_id,
    std::string name,
    std::string instructions,
    std::string &out_json,
    wp_error_t *err
) {
    // Load existing project metadata to preserve native[12] notebook settings.
    std::string spath = notebook_source_path(project_id);
    std::string cur_raw;
    {
        json::JsonBuilder gjb;
        auto *garr = gjb.make_root_arr();
        gjb.arr_append_str(garr, project_id);
        auto *glangs = gjb.new_arr();
        gjb.arr_append_str(glangs, "en");
        gjb.arr_append(garr, glangs);
        gjb.arr_append_i64(garr, 0);
        wp_status_t grc = co_await call_batchexecute_async(
            "HcT8bb", gjb.dump().value_or("[]"), spath, false, cur_raw, err
        );
        if (grc != WP_OK) co_return grc;
    }

    auto cur_doc = json::JsonDoc::parse(cur_raw, nullptr);
    yyjson_val *cur_row = (cur_doc.has_value() && yyjson_is_arr(cur_doc->root()))
                              ? find_created_notebook_row(cur_doc->root())
                              : nullptr;
    yyjson_val *cur_detail = cur_row ? yyjson_arr_get(cur_row, 1) : nullptr;
    std::string eff_name = std::move(name);
    if (eff_name.empty() && cur_detail) {
        eff_name = std::string(json::JsonDoc::as_str(yyjson_arr_get(cur_detail, 0)).value_or(""));
    }
    std::string_view eff_desc =
        cur_detail ? json::JsonDoc::as_str(yyjson_arr_get(cur_detail, 1)).value_or("") : "";
    std::string eff_instr = std::move(instructions);
    if (eff_instr.empty() && cur_row) {
        eff_instr = std::string(json::JsonDoc::as_str(rpc_path(cur_row, 2, 0)).value_or(""));
    }

    json::JsonBuilder jb;
    auto *outer = jb.make_root_arr();
    jb.arr_append_str(outer, project_id);
    auto *detail = jb.new_arr();
    jb.arr_append_str(detail, eff_name);
    jb.arr_append_str(detail, eff_desc);
    jb.arr_append_str(detail, eff_instr);
    for (int i = 0; i < 5; ++i) jb.arr_append_null(detail);
    jb.arr_append_i64(detail, 0);
    jb.arr_append_i64(detail, 0);
    jb.arr_append_null(detail);
    jb.arr_append_null(detail);
    auto *s12 = jb.new_arr();
    jb.arr_append_null(s12);
    jb.arr_append_null(s12);
    jb.arr_append_i64(s12, 0);
    jb.arr_append_i64(s12, 1);
    jb.arr_append_i64(s12, 0);
    jb.arr_append(detail, s12);
    jb.arr_append_null(detail);
    jb.arr_append_null(detail);
    jb.arr_append_i64(detail, 0);
    yyjson_val *native12 = cur_detail ? yyjson_arr_get(cur_detail, 12) : nullptr;
    yyjson_mut_val *copied12 =
        yyjson_is_arr(native12) ? yyjson_val_mut_copy(jb.doc(), native12) : nullptr;
    jb.arr_append(detail, copied12 ? copied12 : jb.new_arr());
    jb.arr_append_null(detail);
    jb.arr_append_null(detail);
    jb.arr_append(outer, detail);

    std::string raw;
    wp_status_t rc =
        co_await call_batchexecute_async("kHv0Vd", jb.dump().value_or("[]"), spath, true, raw, err);
    if (rc != WP_OK) co_return rc;
    co_return co_await get_project_async(std::move(project_id), out_json, err);
}

async::Task<wp_status_t> GeminiProviderEngine::delete_project_async(std::string project_id, wp_error_t *err) {
    json::JsonBuilder jb;
    auto *arr = jb.make_root_arr();
    jb.arr_append_str(arr, project_id);
    std::string ignored;
    co_return co_await call_batchexecute_async(
        "Nwkn9", jb.dump().value_or("[]"), notebook_source_path(project_id), true, ignored, err
    );
}

async::Task<wp_status_t> GeminiProviderEngine::list_project_attachments_async(
    std::string project_id, std::string &out_json, wp_error_t *err
) {
    std::string proj_json;
    wp_status_t rc = co_await get_project_async(std::move(project_id), proj_json, err);
    if (rc != WP_OK) co_return rc;
    auto pdoc = json::JsonDoc::parse(proj_json, nullptr);
    yyjson_val *files = pdoc.has_value() ? yyjson_obj_get(pdoc->root(), "files") : nullptr;
    out_json = std::string(R"({"items":)") + (files ? json::JsonDoc::stringify(files) : "[]") + "}";
    co_return WP_OK;
}

async::Task<wp_status_t> GeminiProviderEngine::upload_project_attachment_async(
    std::string project_id,
    std::string filename,
    std::string mime_type,
    std::vector<std::uint8_t> data,
    std::string &out_json,
    wp_error_t *err
) {
    std::string spath = notebook_source_path(project_id);
    std::string uploaded_ref;
    std::string eff_mime;
    if (!mime_type.empty() && mime_type != "application/octet-stream") {
        eff_mime = mime_type;
    } else if (filename.ends_with(".txt") || filename.ends_with(".md") ||
               filename.ends_with(".csv") || filename.ends_with(".log")) {
        eff_mime = "text/plain";
    } else if (filename.ends_with(".json")) {
        eff_mime = "application/json";
    } else if (filename.ends_with(".pdf")) {
        eff_mime = "application/pdf";
    } else if (filename.ends_with(".png")) {
        eff_mime = "image/png";
    } else if (filename.ends_with(".jpg") || filename.ends_with(".jpeg")) {
        eff_mime = "image/jpeg";
    } else {
        eff_mime = mime_type.empty() ? std::string("application/octet-stream") : mime_type;
    }
    bool is_text = (mime_type == "text/plain" || eff_mime == "text/plain");

    if (!is_text) {
        std::string boundary;
        std::string mbody = build_multipart_form_data(
            "file", filename.empty() ? "attachment.bin" : filename, eff_mime,
            data.data(), data.size(), boundary
        );
        std::string push_id_hdr;
        {
            std::lock_guard<std::mutex> lk(mu_);
            push_id_hdr = push_id_.empty() ? std::string("feeds/mcudyrk2a4khkz") : push_id_;
        }
        std::vector<std::pair<std::string, std::string>> uhdrs = {
            {"Origin", "https://gemini.google.com"},
            {"Referer", "https://gemini.google.com/"},
            {"X-Tenant-Id", "bard-storage"},
            {"Push-ID", push_id_hdr},
            {"content-type", "multipart/form-data; boundary=" + boundary},
        };
        std::string upload_url =
            (origin_.find("127.0.0.1") != std::string::npos ||
             origin_.find("localhost") != std::string::npos)
                ? "/upload"
                : "https://content-push.googleapis.com/upload";
        wp_transport_t *up_tr = transport_.handle;
        if (auto up_origin = extract_http_origin(upload_url);
            up_origin.has_value() && *up_origin != origin_) {
            wp_status_t tr_crc = get_ext_transport(*up_origin, &up_tr, err);
            if (tr_crc != WP_OK) co_return tr_crc;
        }
        HttpRespGuard uresp;
        wp_status_t urc = co_await http_send_raw_async(
            up_tr, "POST", std::move(upload_url), std::move(uhdrs), {}, std::move(mbody),
            true, nullptr, uresp, nullptr, err
        );
        if (urc != WP_OK) co_return urc;
        uploaded_ref.assign(uresp.text());
        while (!uploaded_ref.empty() && (uploaded_ref.back() == '\n' || uploaded_ref.back() == '\r')) {
            uploaded_ref.pop_back();
        }
    }

    json::JsonBuilder jb;
    auto *outer = jb.make_root_arr();
    jb.arr_append_str(outer, project_id);
    auto *detail = jb.new_arr();
    jb.arr_append_null(detail);
    jb.arr_append_str(detail, filename);
    jb.arr_append_null(detail);
    jb.arr_append_null(detail);
    if (!is_text) {
        auto *up = jb.new_arr();
        jb.arr_append_str(up, uploaded_ref);
        jb.arr_append_str(up, eff_mime);
        jb.arr_append(detail, up);
        jb.arr_append_null(detail);
    } else {
        jb.arr_append_null(detail);
        auto *tx = jb.new_arr();
        jb.arr_append_str(
            tx,
            !data.empty() ? std::string_view(reinterpret_cast<const char *>(data.data()), data.size())
                          : std::string_view{}
        );
        jb.arr_append_i64(tx, 1);
        jb.arr_append(detail, tx);
    }
    jb.arr_append_null(detail);
    jb.arr_append_null(detail);
    jb.arr_append_str(detail, eff_mime);
    jb.arr_append(outer, detail);
    auto *flags = jb.new_arr();
    jb.arr_append_i64(flags, 1);
    jb.arr_append_i64(flags, 3);
    jb.arr_append(outer, flags);

    std::string raw;
    wp_status_t rc =
        co_await call_batchexecute_async("ko3zcd", jb.dump().value_or("[]"), spath, false, raw, err);
    if (rc != WP_OK) co_return rc;
    co_return co_await get_project_async(std::move(project_id), out_json, err);
}

async::Task<wp_status_t> GeminiProviderEngine::delete_project_attachment_async(
    std::string project_id, std::string attachment_id, wp_error_t *err
) {
    json::JsonBuilder jb;
    auto *arr = jb.make_root_arr();
    jb.arr_append_str(arr, attachment_id);
    auto *flags = jb.new_arr();
    jb.arr_append_i64(flags, 1);
    jb.arr_append_i64(flags, 3);
    jb.arr_append(arr, flags);
    std::string ignored;
    co_return co_await call_batchexecute_async(
        "AptDmf", jb.dump().value_or("[]"), notebook_source_path(project_id), true, ignored, err
    );
}

async::Task<wp_status_t> GeminiProviderEngine::download_resource_async(
    std::string,
    std::string resource_uri,
    std::vector<std::uint8_t> &out_bytes,
    std::string &out_mime_type,
    wp_error_t *err
) {
    std::string current_url = std::move(resource_uri);
    int last_sc = 0;
    for (int hop = 0; hop < 6; ++hop) {
        HttpRespGuard resp;
        wp_transport_t *dl_tr = transport_.handle;
        std::vector<std::pair<std::string, std::string>> dl_headers = default_headers();
        std::map<std::string, std::string> dl_cookies = cookies_;
        auto target_origin = extract_http_origin(current_url);
        if (target_origin.has_value() && *target_origin != origin_) {
            wp_status_t crc = get_ext_transport(*target_origin, &dl_tr, err);
            if (crc != WP_OK) co_return crc;
            dl_headers = {{"Referer", "https://gemini.google.com/"}, {"Accept", "*/*"}};
            dl_cookies.clear();
            if (target_origin->find("googleusercontent.com") != std::string::npos ||
                target_origin->find("usercontent.google.com") != std::string::npos) {
                for (const char *cname : {"__Secure-1PSID", "__Secure-1PSIDTS"}) {
                    auto it = cookies_.find(cname);
                    if (it != cookies_.end()) dl_cookies.emplace(it->first, it->second);
                }
            }
        }
        wp_status_t rc = co_await http_send_raw_async(
            dl_tr, "GET", current_url, std::move(dl_headers), std::move(dl_cookies),
            {}, false, nullptr, resp, nullptr, err
        );
        if (rc != WP_OK) co_return rc;
        int sc = resp.raw.status_code;
        last_sc = sc;
        if (sc == 301 || sc == 302 || sc == 303 || sc == 307 || sc == 308) {
            wp_str_view_t loc = wp_http_response_header(&resp.raw, c_from_sv("location"));
            std::string_view loc_sv = sv_from_c(loc);
            if (loc_sv.empty() ||
                loc_sv.find("accounts.google.com/ServiceLogin") != std::string_view::npos ||
                loc_sv.find("accounts.google.com/v3/signin") != std::string_view::npos) {
                co_return set_error(
                    err, WP_ERR_ACCOUNT_PAUSED, "Gemini resource requires sign-in", "gemini", sc
                );
            }
            if (loc_sv.starts_with("/")) {
                auto base_orig = extract_http_origin(current_url).value_or(origin_);
                current_url = base_orig + std::string(loc_sv);
            } else {
                current_url.assign(loc_sv);
            }
            continue;
        }
        if (sc < 200 || sc >= 300) {
            wp_status_t st = WP_ERR_PROVIDER;
            if (sc == 401 || sc == 403) st = WP_ERR_ACCOUNT_PAUSED;
            else if (sc == 429) st = WP_ERR_RATE_LIMITED;
            co_return set_error(err, st, "Gemini resource download failed", "gemini", sc);
        }
        if (resp.raw.body.data && resp.raw.body.len > 0) {
            out_bytes.assign(resp.raw.body.data, resp.raw.body.data + resp.raw.body.len);
        }
        wp_str_view_t ct = wp_http_response_header(&resp.raw, c_from_sv("content-type"));
        out_mime_type = (ct.data && ct.len > 0) ? std::string(ct.data, ct.len)
                                                : std::string("application/octet-stream");
        co_return WP_OK;
    }
    co_return set_error(
        err, WP_ERR_PROVIDER, "Gemini download redirected too many times", "gemini", last_sc
    );
}

async::Task<wp_status_t> GeminiProviderEngine::verify_account_async(std::string &out_json, wp_error_t *err) {
    wp_status_t rc = co_await open_async(err);
    if (rc != WP_OK) co_return rc;
    out_json = R"({"authenticated":true,"provider":"gemini"})";
    co_return WP_OK;
}

async::Task<wp_status_t> GeminiProviderEngine::list_project_chats_async(
    std::string project_id,
    std::uint32_t limit,
    std::string cursor,
    std::string &out_json,
    wp_error_t *err
) {
    if (project_id.empty()) {
        co_return set_error(err, WP_ERR_INVALID_ARG, "project_id must not be empty", "gemini");
    }
    const std::uint32_t lim = limit == 0 ? 10u : limit;
    json::JsonBuilder jb;
    auto *arr = jb.make_root_arr();
    jb.arr_append_i64(arr, static_cast<std::int64_t>(lim));
    if (cursor.empty()) jb.arr_append_null(arr);
    else jb.arr_append_str(arr, cursor);
    auto *inner = jb.new_arr();
    jb.arr_append_null(inner);
    jb.arr_append_null(inner);
    jb.arr_append_i64(inner, 1);
    jb.arr_append_str(inner, project_id);
    jb.arr_append_i64(inner, 1);
    jb.arr_append(arr, inner);

    std::string raw;
    wp_status_t rc = co_await call_batchexecute_async(
        "MaZiqc", jb.dump().value_or("[]"), "/notebooks/view", true, raw, err
    );
    if (rc != WP_OK) co_return rc;
    out_json = normalize_page_json(raw, false);
    if (auto doc = json::JsonDoc::parse(out_json, nullptr);
        doc.has_value() && yyjson_is_obj(doc->root())) {
        json::JsonBuilder ojb;
        auto *oroot = ojb.make_root_obj();
        auto *oitems = ojb.new_arr();
        ojb.obj_add_val(oroot, "items", oitems);
        if (yyjson_val *cur = yyjson_obj_get(doc->root(), "cursor");
            cur != nullptr && yyjson_is_str(cur)) {
            ojb.obj_add_str(oroot, "cursor", json::JsonDoc::as_str(cur).value_or(""));
        } else {
            ojb.obj_add_null(oroot, "cursor");
        }
        if (yyjson_val *items = yyjson_obj_get(doc->root(), "items"); yyjson_is_arr(items)) {
            size_t idx = 0, max = 0;
            yyjson_val *it = nullptr;
            yyjson_arr_foreach(items, idx, max, it) {
                if (!yyjson_is_obj(it)) continue;
                auto *obj = ojb.new_obj();
                size_t kidx = 0, kmax = 0;
                yyjson_val *key = nullptr, *val = nullptr;
                yyjson_obj_foreach(it, kidx, kmax, key, val) {
                    std::string_view ksv(yyjson_get_str(key), yyjson_get_len(key));
                    if (ksv == "project_id") continue;
                    yyjson_mut_obj_add_val(
                        ojb.doc(), obj, yyjson_get_str(key), yyjson_val_mut_copy(ojb.doc(), val)
                    );
                }
                ojb.obj_add_str(obj, "project_id", project_id);
                ojb.arr_append(oitems, obj);
            }
        }
        if (auto dumped = ojb.dump()) {
            out_json = std::move(*dumped);
        }
    }
    co_return WP_OK;
}

async::Task<wp_status_t> GeminiProviderEngine::project_options_async(std::string &out_json, wp_error_t *) {
    out_json =
        R"({"fields":["name","instructions"],"sources":[{"id":"text","title":"Text"},{"id":"file","title":"File","accept":"*/*"}],"remove_sources":true})";
    co_return WP_OK;
}

async::Task<wp_status_t> GeminiProviderEngine::research_start_async(
    std::string prompt,
    std::string chat_id,
    std::string model_id,
    std::string &out_json,
    wp_error_t *err
) {
    wp_chat_send_options_t opts{};
    wp_chat_send_options_init(&opts);
    opts.prompt = c_from_sv(prompt);
    opts.chat_id = c_from_sv(chat_id);
    opts.model = c_from_sv(model_id);
    opts.tool = WP_TOOL_DEEP_RESEARCH;
    opts.tool_timeout_ms = 120000;

    struct Cap {
        std::string conv_id;
        std::string text;
    } cap{chat_id, {}};

    auto cb = [](const wp_stream_event_t *ev, void *ud) -> int {
        auto *c = static_cast<Cap *>(ud);
        if (ev->text.data && ev->text.len > 0) {
            if (ev->kind == WP_EVENT_OUTPUT_DELTA) {
                c->text.append(ev->text.data, ev->text.len);
            } else if (ev->kind == WP_EVENT_OUTPUT_REPLACE) {
                c->text.assign(ev->text.data, ev->text.len);
            }
        }
        if (ev->metadata_json.data && ev->metadata_json.len > 0) {
            auto doc = json::JsonDoc::parse(std::string_view(ev->metadata_json.data, ev->metadata_json.len));
            if (doc.has_value() && doc->root()) {
                if (auto cid = json::JsonDoc::as_str(yyjson_obj_get(doc->root(), "conversation_id"))) {
                    c->conv_id.assign(*cid);
                }
            }
        }
        return 0;
    };
    wp_status_t rc = co_await send_stream_async(&opts, cb, nullptr, &cap, nullptr, err);
    if (rc != WP_OK) co_return rc;

    json::JsonBuilder jb;
    auto *root = jb.make_root_obj();
    jb.obj_add_str(root, "status", "waiting_for_approval");
    jb.obj_add_str(root, "session_id", cap.conv_id);
    jb.obj_add_str(root, "conversation_id", cap.conv_id);
    jb.obj_add_str(root, "text", cap.text);
    out_json = jb.dump().value_or("{}");
    co_return WP_OK;
}

async::Task<wp_status_t> GeminiProviderEngine::research_approve_async(
    std::string session_id,
    std::string chat_id,
    std::string &out_json,
    wp_error_t *err
) {
    std::string cid = !chat_id.empty() ? std::move(chat_id) : session_id;
    wp_chat_send_options_t opts{};
    wp_chat_send_options_init(&opts);
    opts.chat_id = c_from_sv(cid);
    opts.prompt = c_from_sv("Start research");
    opts.tool = WP_TOOL_DEEP_RESEARCH;

    auto cb = [](const wp_stream_event_t *, void *) -> int { return 0; };
    wp_status_t rc = co_await send_stream_async(&opts, cb, nullptr, nullptr, nullptr, err);
    if (rc != WP_OK) co_return rc;

    json::JsonBuilder jb;
    auto *root = jb.make_root_obj();
    jb.obj_add_str(root, "status", "running");
    jb.obj_add_str(root, "session_id", session_id);
    jb.obj_add_str(root, "conversation_id", cid);
    out_json = jb.dump().value_or("{}");
    co_return WP_OK;
}

async::Task<wp_status_t> GeminiProviderEngine::research_poll_async(
    std::string session_id,
    std::string chat_id,
    std::string &out_json,
    wp_error_t *err
) {
    std::string cid = !chat_id.empty() ? std::move(chat_id) : session_id;
    json::JsonBuilder jb;
    auto *arr = jb.make_root_arr();
    jb.arr_append_str(arr, cid);
    jb.arr_append_i64(arr, 10);
    jb.arr_append_null(arr);
    jb.arr_append_i64(arr, 1);
    std::string payload;
    wp_status_t rc =
        co_await call_batchexecute_async("hNvQHb", jb.dump().value_or("[]"), "/app", false, payload, err);
    if (rc != WP_OK) co_return rc;

    json::JsonBuilder outjb;
    auto *root = outjb.make_root_obj();
    outjb.obj_add_str(root, "status", "completed");
    outjb.obj_add_str(root, "session_id", session_id);
    outjb.obj_add_str(root, "conversation_id", cid);
    outjb.obj_add_str(root, "raw_payload", payload);
    out_json = outjb.dump().value_or("{}");
    co_return WP_OK;
}

wp_status_t GeminiProviderEngine::speech_auth_context(
    wp::core::audio::SpeechAuthContext &out, wp_error_t *err
) {
    bool need_open = false;
    {
        std::lock_guard<std::mutex> lk(mu_);
        need_open = token_.empty();
    }
    if (need_open) {
        wp_status_t orc = open(err);
        if (orc != WP_OK) return orc;
    }
    std::lock_guard<std::mutex> lk(mu_);
    out.provider = WP_PROVIDER_GEMINI;
    out.origin = origin_;
    out.cookies = cookies_;
    out.speech_api_key = speech_api_key_;
    out.auth_user = auth_user_.empty() ? std::string("0") : auth_user_;
    out.language = normalize_gemini_bcp47(language_);
    out.transport = transport_.handle;
    wp_transport_config_init(&out.transport_cfg);
    return WP_OK;
}

}  // namespace wp::core::providers
