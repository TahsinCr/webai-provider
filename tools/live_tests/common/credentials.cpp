#include "credentials.hpp"

#include <algorithm>
#include <cctype>

#include "fs_util.hpp"
#include "json/json.hpp"
#ifdef WP_HAS_BROWSER_AUTH
#  include "webaiprovider/browser_auth.h"
#endif

namespace wp::live {

wp_provider_type_t parse_provider_name(const std::string &name) noexcept {
    if (name == "chatgpt") return WP_PROVIDER_CHATGPT;
    if (name == "claude") return WP_PROVIDER_CLAUDE;
    if (name == "gemini") return WP_PROVIDER_GEMINI;
    if (name == "grok") return WP_PROVIDER_GROK;
    return WP_PROVIDER_UNKNOWN;
}

const char *provider_name_str(wp_provider_type_t p) noexcept {
    switch (p) {
        case WP_PROVIDER_CHATGPT: return "chatgpt";
        case WP_PROVIDER_CLAUDE: return "claude";
        case WP_PROVIDER_GEMINI: return "gemini";
        case WP_PROVIDER_GROK: return "grok";
        default: return "unknown";
    }
}

wp_provider_type_t LiveAccount::provider_type() const noexcept {
    return parse_provider_name(provider);
}

CredentialStore::CredentialStore(std::filesystem::path repo_root)
    : repo_root_(std::move(repo_root)),
      config_dir_(repo_root_ / ".config"),
      file_(config_dir_ / "credentials.json") {}

bool CredentialStore::load_all(std::vector<LiveAccount> &out, std::string &err) {
    std::lock_guard<std::mutex> lock(mu_);
    return load_all_locked(out, err);
}

bool CredentialStore::load_all_locked(std::vector<LiveAccount> &out, std::string &err) {
    out.clear();
    if (!std::filesystem::exists(file_)) {
        return true;
    }
    if (!check_private_dir(config_dir_, err)) return false;
    if (!check_private_file(file_, err)) return false;
    if (!require_git_ignored(repo_root_, file_, err)) return false;

    std::string raw;
    if (!read_file_text(file_, raw, err)) return false;
    auto doc = wp::core::json::JsonDoc::parse(raw, nullptr);
    if (!doc.has_value() || !yyjson_is_obj(doc->root())) {
        err = "Malformed .config/credentials.json (contents were not printed)";
        return false;
    }
    auto ver = wp::core::json::JsonDoc::as_i64(yyjson_obj_get(doc->root(), "version"));
    if (!ver.has_value() || *ver != 1) {
        err = "Credentials JSON must use \"version\": 1";
        return false;
    }
    yyjson_val *arr = yyjson_obj_get(doc->root(), "accounts");
    if (!yyjson_is_arr(arr)) {
        err = "Credentials JSON must contain an \"accounts\" array";
        return false;
    }
    size_t idx = 0, max = 0;
    yyjson_val *entry = nullptr;
    yyjson_arr_foreach(arr, idx, max, entry) {
        if (!yyjson_is_obj(entry)) continue;
        auto id = wp::core::json::JsonDoc::as_str(yyjson_obj_get(entry, "id"));
        auto prov = wp::core::json::JsonDoc::as_str(yyjson_obj_get(entry, "provider"));
        if (!id || !prov) continue;
        LiveAccount acc;
        acc.alias.assign(*id);
        acc.provider.assign(*prov);
        for (char &c : acc.provider) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (acc.provider_type() == WP_PROVIDER_UNKNOWN) continue;
        yyjson_val *creds = yyjson_obj_get(entry, "credentials");
        yyjson_val *cookies = yyjson_is_obj(creds) ? yyjson_obj_get(creds, "cookies") : nullptr;
        if (yyjson_is_obj(cookies)) {
            size_t ki = 0, km = 0;
            yyjson_val *k = nullptr, *v = nullptr;
            yyjson_obj_foreach(cookies, ki, km, k, v) {
                auto vs = wp::core::json::JsonDoc::as_str(v);
                if (vs) {
                    acc.cookies.emplace(
                        std::string(yyjson_get_str(k), yyjson_get_len(k)), std::string(*vs)
                    );
                }
            }
        }
        out.push_back(std::move(acc));
    }
    return true;
}

bool CredentialStore::save_all_locked(const std::vector<LiveAccount> &accounts, std::string &err) {
    if (!ensure_private_dir(config_dir_, err)) return false;
    if (!require_git_ignored(repo_root_, file_, err)) return false;
    wp::core::json::JsonBuilder jb;
    auto *root = jb.make_root_obj();
    jb.obj_add_i64(root, "version", 1);
    auto *arr = jb.new_arr();
    for (const auto &acc : accounts) {
        auto *obj = jb.new_obj();
        jb.obj_add_str(obj, "id", acc.alias);
        jb.obj_add_str(obj, "provider", acc.provider);
        auto *creds = jb.new_obj();
        auto *cookies = jb.new_obj();
        for (const auto &[k, v] : acc.cookies) {
            jb.obj_add_str(cookies, k.c_str(), v);
        }
        jb.obj_add_val(creds, "cookies", cookies);
        jb.obj_add_val(obj, "credentials", creds);
        jb.arr_append(arr, obj);
    }
    jb.obj_add_val(root, "accounts", arr);
    auto dumped = jb.dump();
    if (!dumped.has_value()) {
        err = "Failed to serialize credentials.json";
        return false;
    }
    return write_private_file_atomic(file_, *dumped + "\n", err);
}

bool CredentialStore::refresh_default_browser(
    const std::string &provider,
    const std::string &browser_name,
    LiveAccount &out,
    std::string &err
) {
#ifndef WP_HAS_BROWSER_AUTH
    (void)provider;
    (void)browser_name;
    (void)out;
    err = "Browser cookie import addon is not compiled in this build";
    return false;
#else
    wp_provider_type_t ptype = parse_provider_name(provider);
    if (ptype == WP_PROVIDER_UNKNOWN) {
        err = "Unknown provider: " + provider;
        return false;
    }
    wp_browser_cookie_list_t list{};
    wp_error_t werr{};
    wp_error_init(&werr);
    wp_str_view_t bview{browser_name.data(), browser_name.size()};
    wp_str_view_t empty_profile{nullptr, 0};
    wp_status_t rc = wp_browser_extract_cookies(ptype, bview, empty_profile, nullptr, &list, &werr);
    if (rc != WP_OK) {
        err = werr.message ? std::string(werr.message) : ("Browser cookie import failed for " + provider);
        wp_error_reset(&werr);
        return false;
    }
    out = LiveAccount{};
    out.alias = "default-browser";
    out.provider = provider;
    for (size_t i = 0; i < list.count; ++i) {
        const auto &kv = list.items[i];
        if (kv.name.data && kv.name.len > 0 && kv.value.data) {
            out.cookies.emplace(
                std::string(kv.name.data, kv.name.len),
                std::string(kv.value.data, kv.value.len)
            );
        }
    }
    wp_browser_cookie_list_free(&list);
    if (out.cookies.empty()) {
        err = "No browser cookies found for " + provider;
        return false;
    }
    std::lock_guard<std::mutex> lock(mu_);
    std::vector<LiveAccount> all;
    std::string lerr;
    (void)load_all_locked(all, lerr);
    bool updated = false;
    bool changed = false;
    for (auto &a : all) {
        if (a.provider == provider && a.alias == "default-browser") {
            if (a.cookies != out.cookies) {
                a.cookies = out.cookies;
                changed = true;
            }
            updated = true;
            break;
        }
    }
    if (!updated) {
        all.push_back(out);
        changed = true;
    }
    if (!changed) {
        return true;
    }
    return save_all_locked(all, err);
#endif
}

bool CredentialStore::select_for_provider(
    const std::string &provider,
    const std::string &alias_filter,
    bool allow_browser_import,
    const std::string &browser_name,
    LiveAccount &out,
    std::string &err
) {
    std::vector<LiveAccount> matching;
    {
        std::vector<LiveAccount> all;
        if (!load_all(all, err)) return false;
        for (auto &acc : all) {
            if (acc.provider != provider) continue;
            if (!alias_filter.empty() && acc.alias != alias_filter) continue;
            if (!acc.cookies.empty()) matching.push_back(std::move(acc));
        }
    }
    if (matching.size() > 1) {
        err = "Multiple saved accounts for " + provider + "; specify --account <alias>";
        return false;
    }

    const bool has_cached = (matching.size() == 1);
    if (!has_cached && !alias_filter.empty() && alias_filter != "default-browser") {
        err = "Account alias '" + alias_filter + "' not configured for " + provider;
        return false;
    }
    const bool is_default_browser = !has_cached || matching[0].alias == "default-browser";
    if (!is_default_browser) {
        out = std::move(matching[0]);
        return true;
    }

    // Always prefer fresh live browser cookies for default-browser so rotated sessions
    // (across all providers) never stall on stale cache; extraction runs outside mu_
    // so parallel providers do not block each other.
    if (allow_browser_import) {
        LiveAccount fresh;
        std::string rerr;
        if (refresh_default_browser(provider, browser_name, fresh, rerr)) {
            out = std::move(fresh);
            return true;
        }
        if (has_cached) {
            out = std::move(matching[0]);
            return true;
        }
        err = std::move(rerr);
        return false;
    }

    if (has_cached) {
        out = std::move(matching[0]);
        return true;
    }
    if (!alias_filter.empty() && alias_filter != "default-browser") {
        err = "Account alias '" + alias_filter + "' not configured for " + provider;
        return false;
    }
    err = "No configured account found for " + provider;
    return false;
}

}  // namespace wp::live
