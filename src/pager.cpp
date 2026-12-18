#include "webaiprovider/pager.h"

#include <cctype>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "error.hpp"
#include "handles.hpp"
#include "json/json.hpp"
#include "memory.hpp"
#include "webaiprovider/webaiprovider.h"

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

bool item_matches(yyjson_val *entry, std::string_view needle_low, wp_match_mode_t mode) {
    if (needle_low.empty()) return true;
    if (auto s = JsonDoc::as_str(entry)) return match_value(*s, needle_low, mode);
    if (!yyjson_is_obj(entry)) return false;
    for (const char *k : {"id", "uuid", "conversationId", "conversation_id", "name", "title", "text"}) {
        if (auto s = JsonDoc::as_str(yyjson_obj_get(entry, k)); s && match_value(*s, needle_low, mode)) {
            return true;
        }
    }
    return false;
}

struct OwnedStrGuard {
    wp_owned_str_t str{};
    ~OwnedStrGuard() { wp_owned_str_free(&str); }
    std::string_view view() const noexcept {
        return (str.data != nullptr && str.len > 0) ? std::string_view(str.data, str.len) : std::string_view{};
    }
    void reset() noexcept { wp_owned_str_free(&str); }
};

std::string extract_id(yyjson_val *obj) {
    if (!yyjson_is_obj(obj)) return {};
    for (const char *k : {"id", "uuid", "conversationId", "conversation_id", "project_id", "workspaceId"}) {
        if (auto s = JsonDoc::as_str(yyjson_obj_get(obj, k)); s && !s->empty()) {
            return std::string(*s);
        }
    }
    return {};
}

std::string extract_cursor(yyjson_val *root) {
    if (!yyjson_is_obj(root)) return {};
    for (const char *k : {"cursor", "next_cursor"}) {
        if (auto s = JsonDoc::as_str(yyjson_obj_get(root, k)); s && !s->empty()) {
            return std::string(*s);
        }
    }
    return {};
}

yyjson_val *extract_items_arr(yyjson_val *root) {
    if (yyjson_is_arr(root)) return root;
    if (!yyjson_is_obj(root)) return nullptr;
    for (const char *k : {"items", "conversations", "chats", "projects", "workspaces", "results", "data"}) {
        if (yyjson_val *arr = yyjson_obj_get(root, k); yyjson_is_arr(arr)) return arr;
    }
    return nullptr;
}

std::string extract_project_id_from_chat(yyjson_val *obj) {
    if (!yyjson_is_obj(obj)) return {};
    for (const char *k : {"project_id", "project_uuid", "workspaceId", "gizmo_id", "conversation_template_id"}) {
        if (auto s = JsonDoc::as_str(yyjson_obj_get(obj, k)); s && !s->empty()) {
            return std::string(*s);
        }
    }
    return {};
}

struct ChatEntry {
    std::string id;
    std::string project_id;
    std::string raw_json;
};

template <typename FetchPageFn>
wp_status_t collect_unique_pages(
    std::uint32_t limit,
    std::uint32_t page_size,
    std::uint32_t max_pages,
    wp_cancel_token_t *cancel,
    FetchPageFn &&fetch_page,
    std::vector<ChatEntry> &out,
    wp_error_t *err
) {
    std::unordered_set<std::string> seen_cursors;
    std::unordered_set<std::string> seen_ids;
    std::string cursor;
    std::uint32_t page_num = 0;

    while (out.size() < limit) {
        if (cancel && wp_cancel_token_is_cancelled(cancel)) {
            return set_error(err, WP_ERR_CANCELLED, "Pagination cancelled");
        }
        if (page_num >= max_pages) {
            return set_error(err, WP_ERR_INVALID_STATE, "Pagination exceeded max_pages limit");
        }
        ++page_num;

        std::uint32_t remaining = limit - static_cast<std::uint32_t>(out.size());
        std::uint32_t req_limit = (page_size > 0 && page_size < remaining) ? page_size : remaining;

        OwnedStrGuard page_str;
        wp_status_t rc = fetch_page(cursor, req_limit, &page_str.str, err);
        if (rc != WP_OK) return rc;
        if (cancel && wp_cancel_token_is_cancelled(cancel)) {
            return set_error(err, WP_ERR_CANCELLED, "Pagination cancelled");
        }

        auto doc = JsonDoc::parse(page_str.view(), err);
        if (!doc) return WP_ERR_FRAME_DECODE;

        std::string next_cursor = extract_cursor(doc->root());
        yyjson_val *arr = extract_items_arr(doc->root());

        if (yyjson_is_arr(arr)) {
            size_t idx = 0, max = 0;
            yyjson_val *item = nullptr;
            yyjson_arr_foreach(arr, idx, max, item) {
                if (out.size() >= limit) break;
                if (!yyjson_is_obj(item)) continue;
                std::string id = extract_id(item);
                if (id.empty() || !seen_ids.insert(id).second) continue;
                out.push_back({std::move(id), extract_project_id_from_chat(item), JsonDoc::stringify(item)});
            }
        }

        if (next_cursor.empty() || out.size() >= limit) break;
        if (next_cursor == cursor || !seen_cursors.insert(next_cursor).second) {
            return set_error(err, WP_ERR_INVALID_STATE, "Pagination repeated cursor");
        }
        cursor = std::move(next_cursor);
    }
    return WP_OK;
}

}  // namespace

extern "C" {

wp_status_t wp_query_items_json(
    wp_str_view_t items_json,
    wp_str_view_t query,
    wp_match_mode_t mode,
    uint8_t require_single,
    uint32_t limit,
    wp_owned_str_t *out_items_json,
    wp_error_t *err
) {
    if (out_items_json == nullptr) {
        return set_error(err, WP_ERR_INVALID_ARG, "out_items_json must not be null");
    }
    out_items_json->data = nullptr;
    out_items_json->len = 0;

    std::string_view raw = sv(items_json);
    if (raw.empty()) {
        return Allocator::system().make_owned_str("[]", out_items_json, err);
    }
    auto doc = JsonDoc::parse(raw, err);
    if (!doc) return WP_ERR_INVALID_ARG;

    yyjson_val *arr = extract_items_arr(doc->root());
    if (!yyjson_is_arr(arr)) {
        return set_error(err, WP_ERR_INVALID_ARG, "items_json must be a JSON array or page object");
    }

    std::string needle_low = to_lower_ascii(sv(query));
    JsonBuilder jb;
    auto *out_arr = jb.make_root_arr();

    size_t match_count = 0;
    size_t idx = 0, max = 0;
    yyjson_val *entry = nullptr;
    yyjson_arr_foreach(arr, idx, max, entry) {
        if (!item_matches(entry, needle_low, mode)) continue;
        ++match_count;
        if (require_single != 0 && match_count > 1) {
            return set_error(err, WP_ERR_AMBIGUOUS_MATCH, "Multiple items matched query");
        }
        if (limit == 0 || yyjson_mut_arr_size(out_arr) < limit) {
            if (yyjson_mut_val *cp = yyjson_val_mut_copy(jb.doc(), entry)) {
                jb.arr_append(out_arr, cp);
            }
        }
        if (require_single == 0 && limit > 0 && yyjson_mut_arr_size(out_arr) >= limit) {
            break;
        }
    }

    auto dumped = jb.dump();
    if (!dumped) return set_error(err, WP_ERR_OUT_OF_MEMORY, "Failed to serialize queried items");
    return Allocator::system().make_owned_str(*dumped, out_items_json, err);
}

wp_status_t wp_chats_list_all_with_projects(
    wp_client_t *client,
    uint32_t limit,
    uint32_t project_limit,
    uint32_t page_size,
    uint32_t max_pages,
    wp_cancel_token_t *cancel,
    wp_owned_str_t *out_chats_json,
    wp_error_t *err
) {
    if (client == nullptr || out_chats_json == nullptr) {
        return set_error(err, WP_ERR_INVALID_ARG, "client and out_chats_json must not be null");
    }
    out_chats_json->data = nullptr;
    out_chats_json->len = 0;

    if (cancel && wp_cancel_token_is_cancelled(cancel)) {
        return set_error(err, WP_ERR_CANCELLED, "Operation cancelled");
    }
    if (limit == 0) {
        return client->allocator.make_owned_str("[]", out_chats_json, err);
    }

    const uint32_t eff_page = (page_size == 0) ? 50u : page_size;
    const uint32_t eff_max_pages = (max_pages == 0) ? 500u : max_pages;

    std::vector<ChatEntry> ordered;
    std::unordered_map<std::string, size_t> index_by_id;

    wp_status_t rc = collect_unique_pages(
        limit,
        eff_page,
        eff_max_pages,
        cancel,
        [&](const std::string &cursor, std::uint32_t req_lim, wp_owned_str_t *out, wp_error_t *e) {
            return wp_chats_list_page(client, wp_str_view_t{cursor.data(), cursor.size()}, req_lim, out, e);
        },
        ordered,
        err
    );
    if (rc != WP_OK) return rc;

    for (size_t i = 0; i < ordered.size(); ++i) {
        index_by_id[ordered[i].id] = i;
    }

    if (project_limit > 0 && wp_client_has_capability(client, WP_CAP_PROJECTS)) {
        std::vector<ChatEntry> projects;
        rc = collect_unique_pages(
            project_limit,
            eff_page,
            eff_max_pages,
            cancel,
            [&](const std::string &cursor, std::uint32_t req_lim, wp_owned_str_t *out, wp_error_t *e) {
                return wp_projects_list_page(
                    client, wp_str_view_t{cursor.data(), cursor.size()}, req_lim, out, e
                );
            },
            projects,
            err
        );
        if (rc != WP_OK) return rc;

        for (const auto &proj : projects) {
            if (cancel && wp_cancel_token_is_cancelled(cancel)) {
                return set_error(err, WP_ERR_CANCELLED, "Operation cancelled");
            }
            std::vector<ChatEntry> pchats;
            rc = collect_unique_pages(
                limit,
                eff_page,
                eff_max_pages,
                cancel,
                [&](const std::string &cursor, std::uint32_t req_lim, wp_owned_str_t *out, wp_error_t *e) {
                    return wp_projects_list_chats(
                        client,
                        wp_str_view_t{proj.id.data(), proj.id.size()},
                        req_lim,
                        wp_str_view_t{cursor.data(), cursor.size()},
                        out,
                        e
                    );
                },
                pchats,
                err
            );
            if (rc != WP_OK) return rc;

            for (auto &pc : pchats) {
                if (pc.project_id.empty()) pc.project_id = proj.id;
                auto it = index_by_id.find(pc.id);
                if (it != index_by_id.end()) {
                    ChatEntry &existing = ordered[it->second];
                    if (existing.project_id.empty()) {
                        existing.project_id = pc.project_id;
                        // Merge project_id into existing raw_json
                        auto edoc = JsonDoc::parse(existing.raw_json, nullptr);
                        auto pdoc = JsonDoc::parse(pc.raw_json, nullptr);
                        if (edoc && yyjson_is_obj(edoc->root())) {
                            JsonBuilder mjb;
                            auto *mroot = mjb.make_root_obj();
                            if (pdoc && yyjson_is_obj(pdoc->root())) {
                                yyjson_val *k = nullptr;
                                yyjson_obj_iter pit = yyjson_obj_iter_with(pdoc->root());
                                while ((k = yyjson_obj_iter_next(&pit)) != nullptr) {
                                    auto ks = JsonDoc::as_str(k);
                                    if (!ks) continue;
                                    yyjson_mut_val *cp = yyjson_val_mut_copy(mjb.doc(), yyjson_obj_iter_get_val(k));
                                    if (cp) {
                                        yyjson_mut_val *kc = yyjson_mut_strncpy(mjb.doc(), ks->data(), ks->size());
                                        if (kc) yyjson_mut_obj_add(mroot, kc, cp);
                                    }
                                }
                            }
                            yyjson_val *k = nullptr;
                            yyjson_obj_iter eit = yyjson_obj_iter_with(edoc->root());
                            while ((k = yyjson_obj_iter_next(&eit)) != nullptr) {
                                auto ks = JsonDoc::as_str(k);
                                if (!ks) continue;
                                yyjson_mut_val *cp = yyjson_val_mut_copy(mjb.doc(), yyjson_obj_iter_get_val(k));
                                if (cp) {
                                    yyjson_mut_val *kc = yyjson_mut_strncpy(mjb.doc(), ks->data(), ks->size());
                                    if (kc) yyjson_mut_obj_add(mroot, kc, cp);
                                }
                            }
                            mjb.obj_add_str(mroot, "project_id", existing.project_id);
                            if (auto merged = mjb.dump()) existing.raw_json = std::move(*merged);
                        }
                    }
                } else if (ordered.size() < limit) {
                    auto pdoc = JsonDoc::parse(pc.raw_json, nullptr);
                    if (pdoc && yyjson_is_obj(pdoc->root()) &&
                        !JsonDoc::as_str(yyjson_obj_get(pdoc->root(), "project_id")).has_value()) {
                        JsonBuilder pjb;
                        auto *proot = pjb.make_root_obj();
                        yyjson_val *k = nullptr;
                        yyjson_obj_iter pit = yyjson_obj_iter_with(pdoc->root());
                        while ((k = yyjson_obj_iter_next(&pit)) != nullptr) {
                            auto ks = JsonDoc::as_str(k);
                            if (!ks) continue;
                            yyjson_mut_val *cp = yyjson_val_mut_copy(pjb.doc(), yyjson_obj_iter_get_val(k));
                            if (cp) {
                                yyjson_mut_val *kc = yyjson_mut_strncpy(pjb.doc(), ks->data(), ks->size());
                                if (kc) yyjson_mut_obj_add(proot, kc, cp);
                            }
                        }
                        pjb.obj_add_str(proot, "project_id", pc.project_id);
                        if (auto upd = pjb.dump()) pc.raw_json = std::move(*upd);
                    }
                    index_by_id[pc.id] = ordered.size();
                    ordered.push_back(std::move(pc));
                }
            }
        }
    }

    JsonBuilder jb;
    auto *out_arr = jb.make_root_arr();
    for (const auto &ch : ordered) {
        if (auto cdoc = JsonDoc::parse(ch.raw_json, nullptr); cdoc && cdoc->root()) {
            if (yyjson_mut_val *cp = yyjson_val_mut_copy(jb.doc(), cdoc->root())) {
                jb.arr_append(out_arr, cp);
            }
        }
    }
    auto dumped = jb.dump();
    if (!dumped) return set_error(err, WP_ERR_OUT_OF_MEMORY, "Failed to serialize aggregated chats");
    return client->allocator.make_owned_str(*dumped, out_chats_json, err);
}

}  // extern "C"
