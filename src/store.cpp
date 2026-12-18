#include "webaiprovider/store.h"

#include <atomic>
#include <cerrno>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <string_view>

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "error.hpp"
#include "handles.hpp"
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

std::atomic<uint64_t> g_tmp_seq{0};

}  // namespace

struct wp_store {
    Allocator allocator;
    bool is_file = false;
    std::filesystem::path file_path;
    std::mutex mu;
    std::map<std::string, std::string> entries;
};

namespace {

bool check_not_symlink(const std::filesystem::path &p, wp_error_t *err) {
    std::error_code ec;
    auto st = std::filesystem::symlink_status(p, ec);
    if (!ec && st.type() == std::filesystem::file_type::symlink) {
        set_error(err, WP_ERR_CONFIGURATION, "Store target path must not be a symlink");
        return false;
    }
    return true;
}

wp_status_t read_file_locked(wp_store *store, wp_error_t *err) {
    if (!store->is_file) return WP_OK;
    if (!check_not_symlink(store->file_path, err)) return WP_ERR_CONFIGURATION;

    std::error_code ec;
    if (!std::filesystem::exists(store->file_path, ec)) {
        store->entries.clear();
        return WP_OK;
    }
    auto st = std::filesystem::symlink_status(store->file_path, ec);
    if (ec || st.type() != std::filesystem::file_type::regular) {
        return set_error(err, WP_ERR_CONFIGURATION, "Store path is not a regular file");
    }

    std::string raw;
#if !defined(_WIN32)
    int fd = ::open(store->file_path.c_str(), O_RDONLY | O_NOFOLLOW);
    if (fd < 0) {
        if (errno == ENOENT) {
            store->entries.clear();
            return WP_OK;
        }
        return set_error(err, WP_ERR_CONFIGURATION, "Failed to open credential store file");
    }
    char buf[4096];
    ssize_t n = 0;
    while ((n = ::read(fd, buf, sizeof(buf))) > 0) {
        if (raw.size() + static_cast<size_t>(n) > 16u * 1024u * 1024u) {
            ::close(fd);
            return set_error(err, WP_ERR_CONTENT, "Credential store file exceeds 16 MiB");
        }
        raw.append(buf, static_cast<size_t>(n));
    }
    int r_errno = (n < 0) ? errno : 0;
    ::close(fd);
    if (r_errno != 0) {
        return set_error(err, WP_ERR_CONFIGURATION, "Failed to read credential store file");
    }
#else
    std::ifstream in(store->file_path, std::ios::binary);
    if (!in) {
        return set_error(err, WP_ERR_CONFIGURATION, "Failed to open credential store file");
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    raw = ss.str();
#endif

    store->entries.clear();
    if (raw.empty()) return WP_OK;
    auto doc = JsonDoc::parse(raw, err);
    if (!doc || !yyjson_is_obj(doc->root())) {
        return set_error(err, WP_ERR_FRAME_DECODE, "Credential store JSON is invalid");
    }
    yyjson_val *k = nullptr;
    yyjson_val *v = nullptr;
    yyjson_obj_iter iter = yyjson_obj_iter_with(doc->root());
    while ((k = yyjson_obj_iter_next(&iter)) != nullptr) {
        v = yyjson_obj_iter_get_val(k);
        auto ks = JsonDoc::as_str(k);
        if (!ks || ks->empty()) continue;
        store->entries[std::string(*ks)] = JsonDoc::stringify(v);
    }
    return WP_OK;
}

wp_status_t write_file_locked(wp_store *store, wp_error_t *err) {
    if (!store->is_file) return WP_OK;
    if (!check_not_symlink(store->file_path, err)) return WP_ERR_CONFIGURATION;

    JsonBuilder jb;
    auto *root = jb.make_root_obj();
    for (const auto &[k, val_json] : store->entries) {
        if (auto pdoc = JsonDoc::parse(val_json, nullptr); pdoc.has_value() && pdoc->root() != nullptr) {
            if (yyjson_mut_val *cp = yyjson_val_mut_copy(jb.doc(), pdoc->root())) {
                if (yyjson_mut_val *key_copy = yyjson_mut_strncpy(jb.doc(), k.data(), k.size())) {
                    yyjson_mut_obj_add(root, key_copy, cp);
                }
            }
        } else {
            if (yyjson_mut_val *key_copy = yyjson_mut_strncpy(jb.doc(), k.data(), k.size())) {
                yyjson_mut_obj_add(root, key_copy, jb.new_str(val_json));
            }
        }
    }
    auto dumped = jb.dump();
    if (!dumped) return set_error(err, WP_ERR_OUT_OF_MEMORY, "Failed to serialize store");

    std::error_code ec;
    auto parent = store->file_path.parent_path();
    if (!parent.empty()) {
        std::filesystem::create_directories(parent, ec);
        if (ec) {
            return set_error(err, WP_ERR_CONFIGURATION, "Failed to create store parent directory");
        }
        if (!check_not_symlink(parent, err)) return WP_ERR_CONFIGURATION;
    }

    auto seq = g_tmp_seq.fetch_add(1, std::memory_order_relaxed) + 1;
    std::filesystem::path tmp_path = store->file_path;
    tmp_path += ".tmp." + std::to_string(seq);

#if !defined(_WIN32)
    int fd = ::open(tmp_path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
    if (fd < 0) {
        return set_error(err, WP_ERR_CONFIGURATION, "Failed to create temp store file");
    }
    size_t written = 0;
    while (written < dumped->size()) {
        ssize_t n = ::write(fd, dumped->data() + written, dumped->size() - written);
        if (n < 0) {
            if (errno == EINTR) continue;
            ::close(fd);
            std::filesystem::remove(tmp_path, ec);
            return set_error(err, WP_ERR_CONFIGURATION, "Failed to write temp store file");
        }
        written += static_cast<size_t>(n);
    }
    ::close(fd);
    if (!check_not_symlink(store->file_path, err)) {
        std::filesystem::remove(tmp_path, ec);
        return WP_ERR_CONFIGURATION;
    }
    std::filesystem::rename(tmp_path, store->file_path, ec);
    if (ec) {
        std::filesystem::remove(tmp_path, ec);
        return set_error(err, WP_ERR_CONFIGURATION, "Failed to replace credential store file");
    }
    ::chmod(store->file_path.c_str(), 0600);
#else
    {
        std::ofstream out(tmp_path, std::ios::binary | std::ios::trunc);
        if (!out) {
            return set_error(err, WP_ERR_CONFIGURATION, "Failed to open temp store file");
        }
        out.write(dumped->data(), static_cast<std::streamsize>(dumped->size()));
        if (!out.good()) {
            out.close();
            std::filesystem::remove(tmp_path, ec);
            return set_error(err, WP_ERR_CONFIGURATION, "Failed to write temp store file");
        }
    }
    std::filesystem::rename(tmp_path, store->file_path, ec);
    if (ec) {
        std::filesystem::remove(tmp_path, ec);
        return set_error(err, WP_ERR_CONFIGURATION, "Failed to replace credential store file");
    }
#endif
    return WP_OK;
}

wp_status_t alloc_store(
    wp_runtime_t *runtime,
    bool is_file,
    std::filesystem::path file_path,
    wp_store_t **out_store,
    wp_error_t *err
) {
    if (out_store == nullptr) {
        return set_error(err, WP_ERR_INVALID_ARG, "out_store must not be null");
    }
    *out_store = nullptr;
    Allocator alloc = runtime ? runtime->allocator : Allocator::system();
    void *raw = alloc.allocate(sizeof(wp_store));
    if (!raw) return set_error(err, WP_ERR_OUT_OF_MEMORY, "Out of memory");
    wp_store *st = nullptr;
    try {
        st = new (raw) wp_store{alloc, is_file, std::move(file_path), {}, {}};
        if (is_file) {
            std::lock_guard<std::mutex> lock(st->mu);
            wp_status_t rc = read_file_locked(st, err);
            if (rc != WP_OK) {
                st->~wp_store();
                alloc.deallocate(st);
                return rc;
            }
        }
    } catch (...) {
        if (st) st->~wp_store();
        alloc.deallocate(raw);
        return set_error(err, WP_ERR_OUT_OF_MEMORY, "Failed to construct wp_store");
    }
    *out_store = st;
    return WP_OK;
}

}  // namespace

extern "C" {

wp_status_t wp_store_create_memory(
    wp_runtime_t *runtime,
    wp_store_t **out_store,
    wp_error_t *err
) {
    return alloc_store(runtime, false, {}, out_store, err);
}

wp_status_t wp_store_create_file(
    wp_runtime_t *runtime,
    wp_str_view_t file_path,
    wp_store_t **out_store,
    wp_error_t *err
) {
    std::string_view fp = sv(file_path);
    if (fp.empty()) {
        return set_error(err, WP_ERR_INVALID_ARG, "file_path must not be empty");
    }
    return alloc_store(runtime, true, std::filesystem::path(fp), out_store, err);
}

wp_status_t wp_store_save(
    wp_store_t *store,
    wp_str_view_t key,
    wp_str_view_t payload_json,
    wp_error_t *err
) {
    if (store == nullptr) return set_error(err, WP_ERR_INVALID_ARG, "store must not be null");
    std::string_view k = sv(key);
    std::string_view v = sv(payload_json);
    if (k.empty() || v.empty()) {
        return set_error(err, WP_ERR_INVALID_ARG, "key and payload_json must not be empty");
    }
    if (!JsonDoc::parse(v, err).has_value()) {
        return WP_ERR_INVALID_ARG;
    }

    std::lock_guard<std::mutex> lock(store->mu);
    if (store->is_file) {
        wp_status_t rc = read_file_locked(store, err);
        if (rc != WP_OK) return rc;
    }
    store->entries[std::string(k)] = std::string(v);
    return write_file_locked(store, err);
}

wp_status_t wp_store_load(
    wp_store_t *store,
    wp_str_view_t key,
    wp_owned_str_t *out_payload_json,
    wp_error_t *err
) {
    if (store == nullptr || out_payload_json == nullptr) {
        return set_error(err, WP_ERR_INVALID_ARG, "store and out_payload_json must not be null");
    }
    out_payload_json->data = nullptr;
    out_payload_json->len = 0;

    std::string_view k = sv(key);
    if (k.empty()) return set_error(err, WP_ERR_INVALID_ARG, "key must not be empty");

    std::lock_guard<std::mutex> lock(store->mu);
    if (store->is_file) {
        wp_status_t rc = read_file_locked(store, err);
        if (rc != WP_OK) return rc;
    }
    auto it = store->entries.find(std::string(k));
    if (it == store->entries.end()) {
        return set_error(err, WP_ERR_REMOTE_NOT_FOUND, "Credential store key not found");
    }
    return store->allocator.make_owned_str(it->second, out_payload_json, err);
}

wp_status_t wp_store_delete(
    wp_store_t *store,
    wp_str_view_t key,
    wp_error_t *err
) {
    if (store == nullptr) return set_error(err, WP_ERR_INVALID_ARG, "store must not be null");
    std::string_view k = sv(key);
    if (k.empty()) return set_error(err, WP_ERR_INVALID_ARG, "key must not be empty");

    std::lock_guard<std::mutex> lock(store->mu);
    if (store->is_file) {
        wp_status_t rc = read_file_locked(store, err);
        if (rc != WP_OK) return rc;
    }
    if (store->entries.erase(std::string(k)) > 0 && store->is_file) {
        return write_file_locked(store, err);
    }
    return WP_OK;
}

wp_status_t wp_store_list_keys(
    wp_store_t *store,
    wp_owned_str_t *out_keys_json,
    wp_error_t *err
) {
    if (store == nullptr || out_keys_json == nullptr) {
        return set_error(err, WP_ERR_INVALID_ARG, "store and out_keys_json must not be null");
    }
    out_keys_json->data = nullptr;
    out_keys_json->len = 0;

    std::lock_guard<std::mutex> lock(store->mu);
    if (store->is_file) {
        wp_status_t rc = read_file_locked(store, err);
        if (rc != WP_OK) return rc;
    }
    JsonBuilder jb;
    auto *arr = jb.make_root_arr();
    for (const auto &[k, _] : store->entries) {
        jb.arr_append_str(arr, k);
    }
    auto dumped = jb.dump();
    if (!dumped) return set_error(err, WP_ERR_OUT_OF_MEMORY, "Failed to serialize store keys");
    return store->allocator.make_owned_str(*dumped, out_keys_json, err);
}

void wp_store_destroy(wp_store_t *store) {
    if (store == nullptr) return;
    Allocator alloc = store->allocator;
    store->~wp_store();
    alloc.deallocate(store);
}

}  // extern "C"
