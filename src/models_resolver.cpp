#include "webaiprovider/models.h"

#include <cctype>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "error.hpp"
#include "json/json.hpp"
#include "memory.hpp"

namespace {

using wp::core::Allocator;
using wp::core::set_error;
using wp::core::json::JsonBuilder;
using wp::core::json::JsonDoc;

std::string_view sv(wp_str_view_t v) noexcept {
    return (v.data != nullptr && v.len > 0) ? std::string_view(v.data, v.len) : std::string_view{};
}

std::string to_lower_ascii(std::string_view s) {
    std::string out(s);
    for (char &c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

bool match_value(std::string_view candidate, std::string_view needle_low, wp_match_mode_t mode) {
    if (needle_low.empty()) return true;
    if (candidate.empty()) return false;
    std::string hay = to_lower_ascii(candidate);
    switch (mode) {
        case WP_MATCH_EXACT:
            return hay == needle_low;
        case WP_MATCH_STARTS_WITH:
            return hay.starts_with(needle_low);
        case WP_MATCH_ENDS_WITH:
            return hay.ends_with(needle_low);
        case WP_MATCH_CONTAINS:
        default:
            return hay.find(needle_low) != std::string::npos;
    }
}

yyjson_val *extract_models_array(yyjson_val *root, std::string_view &out_default_id) {
    out_default_id = {};
    if (yyjson_is_arr(root)) return root;
    if (!yyjson_is_obj(root)) return nullptr;
    if (auto dm = JsonDoc::as_str(yyjson_obj_get(root, "default_model")); dm && !dm->empty()) {
        out_default_id = *dm;
    } else if (auto d = JsonDoc::as_str(yyjson_obj_get(root, "default")); d && !d->empty()) {
        out_default_id = *d;
    }
    if (yyjson_val *m = yyjson_obj_get(root, "models"); yyjson_is_arr(m)) return m;
    if (yyjson_val *it = yyjson_obj_get(root, "items"); yyjson_is_arr(it)) return it;
    return nullptr;
}

std::string_view model_id(yyjson_val *entry) {
    for (const char *k : {"id", "slug", "model", "name"}) {
        if (auto s = JsonDoc::as_str(yyjson_obj_get(entry, k)); s && !s->empty()) return *s;
    }
    return {};
}

std::string_view model_title(yyjson_val *entry, std::string_view fallback_id) {
    for (const char *k : {"title", "name"}) {
        if (auto s = JsonDoc::as_str(yyjson_obj_get(entry, k)); s && !s->empty()) return *s;
    }
    return fallback_id;
}

bool model_matches(yyjson_val *entry, std::string_view needle_low, wp_match_mode_t mode) {
    if (needle_low.empty()) return true;
    for (const char *k : {"id", "slug", "model", "title", "name"}) {
        if (auto s = JsonDoc::as_str(yyjson_obj_get(entry, k)); s && match_value(*s, needle_low, mode)) {
            return true;
        }
    }
    return false;
}

struct EffortPick {
    std::string id;
    std::string title;
};

std::optional<EffortPick> resolve_effort(yyjson_val *model_obj, std::string_view requested_effort) {
    if (!yyjson_is_obj(model_obj)) return std::nullopt;
    yyjson_val *effs = yyjson_obj_get(model_obj, "thinking_efforts");
    if (!yyjson_is_arr(effs)) effs = yyjson_obj_get(model_obj, "efforts");
    if (!yyjson_is_arr(effs) || yyjson_arr_size(effs) == 0) return std::nullopt;

    std::string req_low = to_lower_ascii(requested_effort);
    yyjson_val *def_item = nullptr;
    yyjson_val *best_rank_item = nullptr;
    std::int64_t best_rank = std::numeric_limits<std::int64_t>::max();
    yyjson_val *first_item = nullptr;

    size_t idx = 0, max = 0;
    yyjson_val *e = nullptr;
    yyjson_arr_foreach(effs, idx, max, e) {
        if (yyjson_is_str(e)) {
            std::string_view eid = JsonDoc::as_str(e).value_or(std::string_view{});
            if (eid.empty()) continue;
            if (!req_low.empty() && to_lower_ascii(eid) == req_low) {
                return EffortPick{std::string(eid), std::string(eid)};
            }
            if (!first_item) first_item = e;
            continue;
        }
        if (!yyjson_is_obj(e)) continue;
        std::string_view eid = JsonDoc::as_str(yyjson_obj_get(e, "id")).value_or(std::string_view{});
        if (eid.empty()) continue;
        if (!first_item) first_item = e;

        std::string_view etitle = JsonDoc::as_str(yyjson_obj_get(e, "title")).value_or(std::string_view{});
        if (etitle.empty()) etitle = JsonDoc::as_str(yyjson_obj_get(e, "name")).value_or(eid);

        if (!req_low.empty() &&
            (to_lower_ascii(eid) == req_low || to_lower_ascii(etitle) == req_low)) {
            return EffortPick{std::string(eid), std::string(etitle)};
        }

        if (!def_item) {
            bool is_def = JsonDoc::as_bool(yyjson_obj_get(e, "default")).value_or(false) ||
                          JsonDoc::as_bool(yyjson_obj_get(e, "recommended")).value_or(false);
            if (is_def) def_item = e;
        }
        if (auto r = JsonDoc::as_i64(yyjson_obj_get(e, "rank"))) {
            if (*r < best_rank) {
                best_rank = *r;
                best_rank_item = e;
            }
        }
    }

    yyjson_val *chosen = nullptr;
    if (requested_effort.empty()) {
        chosen = def_item ? def_item : (best_rank_item ? best_rank_item : first_item);
    }
    if (!chosen) return std::nullopt;
    if (auto s = JsonDoc::as_str(chosen)) {
        return EffortPick{std::string(*s), std::string(*s)};
    }
    std::string_view eid = JsonDoc::as_str(yyjson_obj_get(chosen, "id")).value_or(std::string_view{});
    std::string_view etitle = JsonDoc::as_str(yyjson_obj_get(chosen, "title")).value_or(std::string_view{});
    if (etitle.empty()) etitle = JsonDoc::as_str(yyjson_obj_get(chosen, "name")).value_or(eid);
    return EffortPick{std::string(eid), std::string(etitle)};
}

yyjson_val *find_model_entry(
    yyjson_val *arr,
    std::string_view requested_id,
    std::string_view default_id
) {
    if (!yyjson_is_arr(arr)) return nullptr;
    std::string target_low = to_lower_ascii(requested_id.empty() ? default_id : requested_id);
    yyjson_val *first_obj = nullptr;
    size_t idx = 0, max = 0;
    yyjson_val *entry = nullptr;
    yyjson_arr_foreach(arr, idx, max, entry) {
        if (!yyjson_is_obj(entry)) continue;
        std::string_view mid = model_id(entry);
        if (mid.empty()) continue;
        if (!first_obj) first_obj = entry;
        if (!target_low.empty()) {
            for (const char *k : {"id", "slug", "model", "name", "title"}) {
                if (auto s = JsonDoc::as_str(yyjson_obj_get(entry, k));
                    s && to_lower_ascii(*s) == target_low) {
                    return entry;
                }
            }
        }
    }
    return requested_id.empty() ? first_obj : nullptr;
}

}  // namespace

extern "C" {

wp_status_t wp_models_search(
    wp_str_view_t catalog_json,
    wp_str_view_t query,
    wp_match_mode_t mode,
    uint8_t require_single,
    wp_owned_str_t *out_matches_json,
    wp_error_t *err
) {
    if (out_matches_json == nullptr) {
        return set_error(err, WP_ERR_INVALID_ARG, "out_matches_json must not be null");
    }
    out_matches_json->data = nullptr;
    out_matches_json->len = 0;

    std::string_view raw = sv(catalog_json);
    if (raw.empty()) {
        return Allocator::system().make_owned_str("[]", out_matches_json, err);
    }
    auto doc = JsonDoc::parse(raw, err);
    if (!doc) return WP_ERR_INVALID_ARG;

    std::string_view def_id;
    yyjson_val *arr = extract_models_array(doc->root(), def_id);
    std::string needle_low = to_lower_ascii(sv(query));

    JsonBuilder jb;
    auto *out_arr = jb.make_root_arr();
    if (yyjson_is_arr(arr)) {
        size_t idx = 0, max = 0;
        yyjson_val *entry = nullptr;
        yyjson_arr_foreach(arr, idx, max, entry) {
            if (!yyjson_is_obj(entry)) continue;
            if (!model_matches(entry, needle_low, mode)) continue;
            if (yyjson_mut_val *cp = yyjson_val_mut_copy(jb.doc(), entry)) {
                jb.arr_append(out_arr, cp);
            }
        }
    }
    if (require_single != 0 && yyjson_mut_arr_size(out_arr) > 1) {
        return set_error(err, WP_ERR_AMBIGUOUS_MATCH, "Multiple models matched query");
    }
    auto dumped = jb.dump();
    if (!dumped) return set_error(err, WP_ERR_OUT_OF_MEMORY, "Failed to serialize model matches");
    return Allocator::system().make_owned_str(*dumped, out_matches_json, err);
}

wp_status_t wp_models_resolve_selection(
    wp_str_view_t catalog_json,
    wp_str_view_t requested_model_id,
    wp_str_view_t requested_effort_id,
    wp_str_view_t static_fallback_json,
    wp_owned_str_t *out_selection_json,
    wp_error_t *err
) {
    if (out_selection_json == nullptr) {
        return set_error(err, WP_ERR_INVALID_ARG, "out_selection_json must not be null");
    }
    out_selection_json->data = nullptr;
    out_selection_json->len = 0;

    std::string_view req_model = sv(requested_model_id);
    std::string_view req_effort = sv(requested_effort_id);

    std::optional<JsonDoc> dyn_doc;
    yyjson_val *dyn_arr = nullptr;
    std::string_view dyn_def;
    if (auto s = sv(catalog_json); !s.empty()) {
        dyn_doc = JsonDoc::parse(s, err);
        if (!dyn_doc) return WP_ERR_INVALID_ARG;
        dyn_arr = extract_models_array(dyn_doc->root(), dyn_def);
    }

    std::optional<JsonDoc> st_doc;
    yyjson_val *st_arr = nullptr;
    std::string_view st_def;
    if (auto s = sv(static_fallback_json); !s.empty()) {
        st_doc = JsonDoc::parse(s, err);
        if (!st_doc) return WP_ERR_INVALID_ARG;
        st_arr = extract_models_array(st_doc->root(), st_def);
    }

    bool from_catalog = false;
    yyjson_val *chosen = find_model_entry(dyn_arr, req_model, dyn_def);
    if (chosen) {
        from_catalog = true;
    } else {
        chosen = find_model_entry(st_arr, req_model, st_def);
    }

    std::string out_mid;
    std::string out_mtitle;
    std::optional<EffortPick> epick;
    if (chosen) {
        std::string_view mid = model_id(chosen);
        out_mid.assign(mid);
        out_mtitle.assign(model_title(chosen, mid));
        epick = resolve_effort(chosen, req_effort);
        if (!epick && from_catalog && st_arr) {
            if (yyjson_val *st_entry = find_model_entry(st_arr, mid, {})) {
                epick = resolve_effort(st_entry, req_effort);
            }
        }
    } else if (!req_model.empty()) {
        out_mid.assign(req_model);
        out_mtitle.assign(req_model);
    } else {
        return set_error(err, WP_ERR_REMOTE_NOT_FOUND, "No matching model available");
    }

    if (!epick && !req_effort.empty()) {
        epick = EffortPick{std::string(req_effort), std::string(req_effort)};
    }

    JsonBuilder jb;
    auto *root = jb.make_root_obj();
    jb.obj_add_str(root, "model_id", out_mid);
    jb.obj_add_str(root, "model_title", out_mtitle);
    if (epick) {
        jb.obj_add_str(root, "effort_id", epick->id);
        jb.obj_add_str(root, "effort_title", epick->title);
    } else {
        jb.obj_add_null(root, "effort_id");
        jb.obj_add_null(root, "effort_title");
    }
    jb.obj_add_bool(root, "from_catalog", from_catalog);

    auto dumped = jb.dump();
    if (!dumped) return set_error(err, WP_ERR_OUT_OF_MEMORY, "Failed to serialize model selection");
    return Allocator::system().make_owned_str(*dumped, out_selection_json, err);
}

}  // extern "C"
