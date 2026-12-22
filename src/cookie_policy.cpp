#include "cookie_policy.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <openssl/evp.h>

#include "error.hpp"
#include "webaiprovider/webaiprovider.h"

namespace wp::core {

namespace {

bool contains_sv(const std::vector<std::string_view> &vec, std::string_view target) noexcept {
    for (std::string_view item : vec) {
        if (item == target) return true;
    }
    return false;
}

std::string lowercase_ascii(std::string_view s) {
    std::string out(s);
    for (char &ch : out) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return out;
}

const std::vector<std::string_view> &auth_fingerprint_keys(wp_provider_type_t provider) {
    static const std::vector<std::string_view> chatgpt_keys{
        "__Secure-next-auth.session-token",
        "__Secure-next-auth.session-token.0",
        "__Secure-next-auth.session-token.1",
    };
    static const std::vector<std::string_view> claude_keys{"sessionKey"};
    static const std::vector<std::string_view> gemini_keys{
        "__Secure-1PSID",
        "__Secure-3PSID",
        "SID",
    };
    static const std::vector<std::string_view> grok_keys{"sso", "sso-rw"};
    static const std::vector<std::string_view> empty{};

    switch (provider) {
        case WP_PROVIDER_CHATGPT:
            return chatgpt_keys;
        case WP_PROVIDER_CLAUDE:
            return claude_keys;
        case WP_PROVIDER_GEMINI:
            return gemini_keys;
        case WP_PROVIDER_GROK:
            return grok_keys;
        case WP_PROVIDER_UNKNOWN:
        default:
            return empty;
    }
}

bool is_noise_cookie(std::string_view name) noexcept {
    return name == "__cf_bm" || name == "cf_clearance" || name == "_ga" ||
           name == "_gid" || name == "_gat" || name == "oai-did";
}

void append_json_escaped(std::string &out, std::string_view sv) {
    out.push_back('"');
    for (unsigned char c : sv) {
        switch (c) {
            case '"':
                out.append("\\\"");
                break;
            case '\\':
                out.append("\\\\");
                break;
            case '\b':
                out.append("\\b");
                break;
            case '\f':
                out.append("\\f");
                break;
            case '\n':
                out.append("\\n");
                break;
            case '\r':
                out.append("\\r");
                break;
            case '\t':
                out.append("\\t");
                break;
            default:
                if (c < 0x20) {
                    char buf[7];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(c));
                    out.append(buf, 6);
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    out.push_back('"');
}

}  // namespace

bool is_cookie_chunk(std::string_view key, std::string_view base_name) noexcept {
    if (key.size() <= base_name.size() + 1) return false;
    if (!key.starts_with(base_name) || key[base_name.size()] != '.') return false;
    std::string_view suffix = key.substr(base_name.size() + 1);
    for (unsigned char ch : suffix) {
        if (ch < '0' || ch > '9') return false;
    }
    return true;
}

bool CookiePolicySpec::matches_name(std::string_view name) const noexcept {
    if (contains_sv(names, name)) return true;
    if (!allow_chunks) return false;
    if (is_cookie_chunk(name, required)) return true;
    for (std::string_view alt : alternatives) {
        if (is_cookie_chunk(name, alt)) return true;
    }
    return false;
}

bool CookiePolicySpec::accepted(
    const std::map<std::string, std::string> &cookies,
    std::string_view required_override
) const noexcept {
    std::vector<std::string_view> auth_names;
    if (!required_override.empty() && required_override != required) {
        auth_names.push_back(required_override);
    } else {
        auth_names.push_back(required);
        for (std::string_view alt : alternatives) {
            auth_names.push_back(alt);
        }
    }

    for (std::string_view base : auth_names) {
        auto direct = cookies.find(std::string(base));
        if (direct != cookies.end() && !direct->second.empty()) {
            return true;
        }
        if (allow_chunks) {
            size_t count = 0;
            for (const auto &[k, _] : cookies) {
                if (is_cookie_chunk(k, base)) {
                    ++count;
                }
            }
            if (count > 0) {
                bool complete = true;
                for (size_t i = 0; i < count; ++i) {
                    std::string chunk_key = std::string(base) + "." + std::to_string(i);
                    auto it = cookies.find(chunk_key);
                    if (it == cookies.end() || it->second.empty()) {
                        complete = false;
                        break;
                    }
                }
                if (complete) return true;
            }
        }
    }
    return false;
}

const CookiePolicySpec *find_cookie_policy(wp_provider_type_t provider) noexcept {
    static const CookiePolicySpec chatgpt{
        WP_PROVIDER_CHATGPT,
        "https://chatgpt.com",
        "chatgpt.com",
        {},
        "__Secure-next-auth.session-token",
        {"__Secure-authjs.session-token"},
        {
            "__Host-next-auth.csrf-token",
            "__Secure-next-auth.session-token",
            "__Secure-authjs.session-token",
            "__cf_bm",
            "cf_clearance",
            "oai-did",
        },
        {},
        {"__cf_bm", "cf_clearance"},
        true,
    };
    static const CookiePolicySpec claude{
        WP_PROVIDER_CLAUDE,
        "https://claude.ai",
        "claude.ai",
        {},
        "sessionKey",
        {},
        {"__cf_bm", "anthropic-device-id", "cf_clearance", "lastActiveOrg", "sessionKey"},
        {},
        {"__cf_bm", "cf_clearance"},
        true,
    };
    static const CookiePolicySpec gemini{
        WP_PROVIDER_GEMINI,
        "https://gemini.google.com",
        "gemini.google.com",
        "google.com",
        "__Secure-1PSID",
        {},
        {
            "APISID",
            "HSID",
            "OSID",
            "SAPISID",
            "SID",
            "SIDCC",
            "SSID",
            "__Secure-1PAPISID",
            "__Secure-1PSID",
            "__Secure-1PSIDCC",
            "__Secure-1PSIDTS",
            "__Secure-3PAPISID",
            "__Secure-3PSID",
            "__Secure-3PSIDCC",
            "__Secure-3PSIDTS",
            "__Secure-OSID",
        },
        {},
        {},
        false,
    };
    static const CookiePolicySpec grok{
        WP_PROVIDER_GROK,
        "https://grok.com",
        "grok.com",
        {},
        "sso",
        {"sso-rw"},
        {"sso", "sso-rw"},
        {"sso", "sso-rw"},
        {"sso-rw", "__cf_bm", "cf_clearance"},
        false,
    };

    switch (provider) {
        case WP_PROVIDER_CHATGPT:
            return &chatgpt;
        case WP_PROVIDER_CLAUDE:
            return &claude;
        case WP_PROVIDER_GEMINI:
            return &gemini;
        case WP_PROVIDER_GROK:
            return &grok;
        case WP_PROVIDER_UNKNOWN:
        default:
            return nullptr;
    }
}

bool domain_matches(std::string_view host, std::string_view cookie_domain) noexcept {
    if (cookie_domain.empty()) return true;
    while (!cookie_domain.empty() && cookie_domain.front() == '.') {
        cookie_domain.remove_prefix(1);
    }
    std::string h = lowercase_ascii(host);
    std::string d = lowercase_ascii(cookie_domain);
    if (h == d) return true;
    if (h.size() > d.size() + 1 && h.ends_with(d) && h[h.size() - d.size() - 1] == '.') {
        return true;
    }
    return false;
}

bool has_control_chars(std::string_view text) noexcept {
    for (char c : text) {
        if (c == '\r' || c == '\n' || c == '\0') return true;
    }
    return false;
}

std::string canonical_json_string_map(const std::map<std::string, std::string> &items) {
    std::string out;
    out.reserve(items.size() * 32 + 2);
    out.push_back('{');
    bool first = true;
    for (const auto &[k, v] : items) {
        if (!first) out.push_back(',');
        first = false;
        append_json_escaped(out, k);
        out.push_back(':');
        append_json_escaped(out, v);
    }
    out.push_back('}');
    return out;
}

std::optional<std::string> compute_session_fingerprint(
    wp_provider_type_t provider,
    const std::map<std::string, std::string> &cookies
) {
    if (cookies.empty()) return std::nullopt;

    std::map<std::string, std::string> selected;
    for (std::string_view key : auth_fingerprint_keys(provider)) {
        auto it = cookies.find(std::string(key));
        if (it != cookies.end() && !it->second.empty()) {
            selected.emplace(it->first, it->second);
        }
    }
    if (selected.empty()) {
        for (const auto &[k, v] : cookies) {
            if (!is_noise_cookie(k) && !v.empty()) {
                selected.emplace(k, v);
            }
        }
    }
    if (selected.empty()) return std::nullopt;

    std::string canonical = canonical_json_string_map(selected);
    std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
    unsigned int digest_len = 0;

    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    if (ctx == nullptr) return std::nullopt;
    bool ok = EVP_DigestInit_ex(ctx, EVP_sha256(), nullptr) == 1 &&
              EVP_DigestUpdate(ctx, canonical.data(), canonical.size()) == 1 &&
              EVP_DigestFinal_ex(ctx, digest.data(), &digest_len) == 1;
    EVP_MD_CTX_free(ctx);
    if (!ok) return std::nullopt;

    static constexpr char kHex[] = "0123456789abcdef";
    std::string hex;
    hex.resize(digest_len * 2);
    for (unsigned int i = 0; i < digest_len; ++i) {
        hex[2 * i] = kHex[(digest[i] >> 4) & 0xF];
        hex[2 * i + 1] = kHex[digest[i] & 0xF];
    }
    return hex;
}

}  // namespace wp::core

extern "C" {

wp_provider_type_t wp_provider_type_parse(wp_str_view_t name) {
    if (name.data == nullptr || name.len == 0) return WP_PROVIDER_UNKNOWN;
    std::string lower(name.data, name.len);
    for (char &ch : lower) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    if (lower == "chatgpt") return WP_PROVIDER_CHATGPT;
    if (lower == "claude") return WP_PROVIDER_CLAUDE;
    if (lower == "gemini") return WP_PROVIDER_GEMINI;
    if (lower == "grok") return WP_PROVIDER_GROK;
    return WP_PROVIDER_UNKNOWN;
}

const char *wp_provider_type_name(wp_provider_type_t provider) {
    switch (provider) {
        case WP_PROVIDER_CHATGPT:
            return "chatgpt";
        case WP_PROVIDER_CLAUDE:
            return "claude";
        case WP_PROVIDER_GEMINI:
            return "gemini";
        case WP_PROVIDER_GROK:
            return "grok";
        case WP_PROVIDER_UNKNOWN:
        default:
            return "unknown";
    }
}

const char *wp_capability_name(wp_capability_t cap) {
    switch (cap) {
        case WP_CAP_NONE:
            return "none";
        case WP_CAP_CHAT:
            return "chat";
        case WP_CAP_TEMPORARY:
            return "temporary";
        case WP_CAP_HISTORY:
            return "history";
        case WP_CAP_RENAME:
            return "rename";
        case WP_CAP_DELETE:
            return "delete";
        case WP_CAP_AUTH:
            return "auth";
        case WP_CAP_ATTACHMENTS:
            return "attachments";
        case WP_CAP_RESOURCES:
            return "resources";
        case WP_CAP_PROJECTS:
            return "projects";
        case WP_CAP_PROJECT_CREATE:
            return "project_create";
        case WP_CAP_PROJECT_UPDATE:
            return "project_update";
        case WP_CAP_PROJECT_DELETE:
            return "project_delete";
        case WP_CAP_PROJECT_MEMBERSHIP:
            return "project_membership";
        case WP_CAP_MODELS:
            return "models";
        case WP_CAP_EFFORT:
            return "effort";
        case WP_CAP_MESSAGE_EDIT:
            return "message_edit";
        case WP_CAP_MESSAGE_RETRY:
            return "message_retry";
        case WP_CAP_CHAT_BRANCH:
            return "chat_branch";
        case WP_CAP_WEB_SEARCH:
            return "web_search";
        case WP_CAP_IMAGE_GENERATION:
            return "image_generation";
        case WP_CAP_DEEP_RESEARCH:
            return "deep_research";
        case WP_CAP_TRANSCRIBE:
            return "transcribe";
        case WP_CAP_TEMPORARY_MULTI_TURN:
            return "temporary_multi_turn";
    }
    return "unknown";
}

const char *wp_lifecycle_state_name(wp_lifecycle_state_t state) {
    switch (state) {
        case WP_LIFECYCLE_CREATED:
            return "CREATED";
        case WP_LIFECYCLE_OPENING:
            return "OPENING";
        case WP_LIFECYCLE_OPEN:
            return "OPEN";
        case WP_LIFECYCLE_OPEN_FAILED:
            return "OPEN_FAILED";
        case WP_LIFECYCLE_CLOSING:
            return "CLOSING";
        case WP_LIFECYCLE_CLOSED:
            return "CLOSED";
        case WP_LIFECYCLE_CLOSE_FAILED:
            return "CLOSE_FAILED";
    }
    return "UNKNOWN";
}

wp_status_t wp_cookie_policy_get(
    wp_provider_type_t provider,
    wp_cookie_policy_info_t *out_info,
    wp_error_t *err
) {
    if (out_info == nullptr) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "out_info must not be null");
    }
    if (out_info->struct_size != 0 && out_info->struct_size != sizeof(wp_cookie_policy_info_t)) {
        return wp::core::set_error(err, WP_ERR_ABI_MISMATCH, "wp_cookie_policy_info_t struct_size mismatch");
    }
    const auto *spec = wp::core::find_cookie_policy(provider);
    if (spec == nullptr) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "Unsupported provider type");
    }
    out_info->struct_size = sizeof(wp_cookie_policy_info_t);
    out_info->provider = spec->provider;
    out_info->origin = wp_str_view_t{spec->origin.data(), spec->origin.size()};
    out_info->host = wp_str_view_t{spec->host.data(), spec->host.size()};
    out_info->browser_domain =
        spec->browser_domain.empty()
            ? wp_str_view_t{nullptr, 0}
            : wp_str_view_t{spec->browser_domain.data(), spec->browser_domain.size()};
    out_info->required_cookie = wp_str_view_t{spec->required.data(), spec->required.size()};
    out_info->allow_chunks = spec->allow_chunks ? 1 : 0;
    return WP_OK;
}

wp_status_t wp_cookie_policy_validate(
    wp_provider_type_t provider,
    wp_kv_list_t cookies,
    wp_error_t *err
) {
    const auto *spec = wp::core::find_cookie_policy(provider);
    if (spec == nullptr) {
        return wp::core::set_error(err, WP_ERR_INVALID_ARG, "Unsupported provider type");
    }
    const char *pname = wp_provider_type_name(provider);
    if (cookies.count == 0 || cookies.items == nullptr) {
        return wp::core::set_error(
            err,
            WP_ERR_ACCOUNT_PAUSED,
            "Reverify your session once through the Accounts section",
            pname
        );
    }

    std::map<std::string, std::string> map;
    for (size_t i = 0; i < cookies.count; ++i) {
        const wp_kv_t &kv = cookies.items[i];
        if (kv.key.data == nullptr || kv.value.data == nullptr) {
            return wp::core::set_error(err, WP_ERR_ACCOUNT_PAUSED, "Session record is invalid", pname);
        }
        std::string_view k(kv.key.data, kv.key.len);
        std::string_view v(kv.value.data, kv.value.len);
        if (wp::core::has_control_chars(k) || wp::core::has_control_chars(v)) {
            return wp::core::set_error(err, WP_ERR_ACCOUNT_PAUSED, "Session record is invalid", pname);
        }
        map[std::string(k)] = std::string(v);
    }

    if (!spec->accepted(map)) {
        return wp::core::set_error(
            err,
            WP_ERR_ACCOUNT_PAUSED,
            "Reverify your session once through the Accounts section",
            pname
        );
    }
    return WP_OK;
}

}  // extern "C"
