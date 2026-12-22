#ifndef WP_LIVE_COMMON_CREDENTIALS_HPP
#define WP_LIVE_COMMON_CREDENTIALS_HPP

#include <filesystem>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "webaiprovider/types.h"

namespace wp::live {

struct LiveAccount {
    std::string alias;
    std::string provider;  // "chatgpt" | "claude" | "gemini" | "grok"
    std::map<std::string, std::string> cookies;

    [[nodiscard]] wp_provider_type_t provider_type() const noexcept;
};

class CredentialStore {
public:
    explicit CredentialStore(std::filesystem::path repo_root);

    bool load_all(std::vector<LiveAccount> &out, std::string &err);
    bool select_for_provider(
        const std::string &provider,
        const std::string &alias_filter,
        bool allow_browser_import,
        const std::string &browser_name,
        LiveAccount &out,
        std::string &err
    );
    bool refresh_default_browser(
        const std::string &provider,
        const std::string &browser_name,
        LiveAccount &out,
        std::string &err
    );

    [[nodiscard]] const std::filesystem::path &path() const noexcept { return file_; }

private:
    bool load_all_locked(std::vector<LiveAccount> &out, std::string &err);
    bool save_all_locked(const std::vector<LiveAccount> &accounts, std::string &err);

    mutable std::mutex mu_;
    std::filesystem::path repo_root_;
    std::filesystem::path config_dir_;
    std::filesystem::path file_;
};

wp_provider_type_t parse_provider_name(const std::string &name) noexcept;
const char *provider_name_str(wp_provider_type_t p) noexcept;

}  // namespace wp::live

#endif  // WP_LIVE_COMMON_CREDENTIALS_HPP
