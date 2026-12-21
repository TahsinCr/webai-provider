#include "journal.hpp"

#include <algorithm>

#include "fs_util.hpp"
#include "json/json.hpp"

namespace wp::live {

CleanupJournal::CleanupJournal(std::filesystem::path dir, std::string provider)
    : dir_(std::move(dir)),
      provider_(std::move(provider)),
      file_(dir_ / ("cleanup-" + provider_ + ".json")) {}

bool CleanupJournal::load(std::string &err) {
    entries_.clear();
    if (!std::filesystem::exists(file_)) return true;
    std::string raw;
    if (!read_file_text(file_, raw, err)) return false;
    auto doc = wp::core::json::JsonDoc::parse(raw, nullptr);
    if (!doc.has_value() || !yyjson_is_obj(doc->root())) {
        err = "Malformed cleanup journal: " + file_.string();
        return false;
    }
    yyjson_val *arr = yyjson_obj_get(doc->root(), "entries");
    if (!yyjson_is_arr(arr)) return true;
    size_t idx = 0, max = 0;
    yyjson_val *v = nullptr;
    yyjson_arr_foreach(arr, idx, max, v) {
        if (!yyjson_is_obj(v)) continue;
        auto kind = wp::core::json::JsonDoc::as_str(yyjson_obj_get(v, "kind"));
        auto id = wp::core::json::JsonDoc::as_str(yyjson_obj_get(v, "id"));
        auto marker = wp::core::json::JsonDoc::as_str(yyjson_obj_get(v, "marker"));
        if (kind && id) {
            entries_.push_back(CleanupEntry{
                std::string(*kind),
                std::string(*id),
                marker ? std::string(*marker) : std::string(),
            });
        }
    }
    return true;
}

bool CleanupJournal::record(
    const std::string &kind, const std::string &id, const std::string &marker, std::string &err
) {
    for (const auto &e : entries_) {
        if (e.kind == kind && e.id == id) return true;
    }
    entries_.push_back(CleanupEntry{kind, id, marker});
    return save(err);
}

bool CleanupJournal::remove(
    const std::string &kind, const std::string &id, std::string &err
) {
    entries_.erase(
        std::remove_if(entries_.begin(), entries_.end(), [&](const CleanupEntry &e) {
            return e.kind == kind && e.id == id;
        }),
        entries_.end()
    );
    if (entries_.empty()) {
        std::error_code ec;
        std::filesystem::remove(file_, ec);
        return true;
    }
    return save(err);
}

bool CleanupJournal::save(std::string &err) const {
    if (!ensure_private_dir(dir_, err)) return false;
    wp::core::json::JsonBuilder jb;
    auto *root = jb.make_root_obj();
    jb.obj_add_i64(root, "version", 1);
    jb.obj_add_str(root, "provider", provider_);
    auto *arr = jb.new_arr();
    for (const auto &e : entries_) {
        auto *obj = jb.new_obj();
        jb.obj_add_str(obj, "kind", e.kind);
        jb.obj_add_str(obj, "id", e.id);
        jb.obj_add_str(obj, "marker", e.marker);
        jb.arr_append(arr, obj);
    }
    jb.obj_add_val(root, "entries", arr);
    auto dumped = jb.dump();
    if (!dumped.has_value()) {
        err = "Failed to serialize cleanup journal";
        return false;
    }
    return write_private_file_atomic(file_, *dumped + "\n", err);
}

}  // namespace wp::live
