#include "webaiprovider/browser_auth.h"

#include <openssl/evp.h>
#include <sqlite3.h>
#include <yyjson.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#if defined(__linux__)
#include <arpa/inet.h>
#include <cerrno>
#include <dlfcn.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#elif defined(__APPLE__)
#include <Security/Security.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#if defined(_WIN32)
#include <winsock2.h>
#include <windows.h>
#include <wincrypt.h>
#endif

#include <chrono>
#include <thread>

#include "error.hpp"
#include "json/json.hpp"
#include "memory.hpp"
#include "transport/network_policy.hpp"
#include "webaiprovider/webaiprovider.h"

namespace fs = std::filesystem;

namespace {

using wp::core::Allocator;
using wp::core::set_error;
using wp::core::json::JsonBuilder;
using wp::core::json::JsonDoc;

std::string ascii_lower(std::string_view sv) {
    std::string out(sv);
    for (char &ch : out) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return out;
}

std::string trim_copy(std::string_view sv) {
    size_t a = 0;
    while (a < sv.size() && (sv[a] == ' ' || sv[a] == '\t' || sv[a] == '\r' || sv[a] == '\n')) {
        ++a;
    }
    size_t b = sv.size();
    while (b > a && (sv[b - 1] == ' ' || sv[b - 1] == '\t' || sv[b - 1] == '\r' || sv[b - 1] == '\n')) {
        --b;
    }
    return std::string(sv.substr(a, b - a));
}

bool read_file_bounded(const fs::path &p, size_t max_bytes, std::string &out) {
    std::ifstream in(p, std::ios::binary | std::ios::ate);
    if (!in.is_open()) return false;
    auto sz = in.tellg();
    if (sz < 0 || static_cast<size_t>(sz) > max_bytes) return false;
    out.resize(static_cast<size_t>(sz));
    in.seekg(0);
    if (sz > 0 && !in.read(out.data(), sz)) return false;
    return true;
}

struct BrowserSpec {
    const char *id;
    const char *family;  // "chromium" or "firefox"
    const char *backend;
    const char *linux_rel;
    const char *darwin_rel;
    const char *win_rel;
};

constexpr BrowserSpec kBrowserSpecs[] = {
    {"chrome", "chromium", "chrome", ".config/google-chrome", "Library/Application Support/Google/Chrome", "Google/Chrome/User Data"},
    {"chromium", "chromium", "chromium", ".config/chromium", "Library/Application Support/Chromium", "Chromium/User Data"},
    {"brave", "chromium", "brave", ".config/BraveSoftware/Brave-Browser", "Library/Application Support/BraveSoftware/Brave-Browser", "BraveSoftware/Brave-Browser/User Data"},
    {"brave-origin", "chromium", "brave", ".config/BraveSoftware/Brave-Origin", "Library/Application Support/BraveSoftware/Brave-Origin", "BraveSoftware/Brave-Origin/User Data"},
    {"edge", "chromium", "edge", ".config/microsoft-edge", "Library/Application Support/Microsoft Edge", "Microsoft/Edge/User Data"},
    {"vivaldi", "chromium", "vivaldi", ".config/vivaldi", "Library/Application Support/Vivaldi", "Vivaldi/User Data"},
    {"arc", "chromium", "arc", ".config/arc", "Library/Application Support/Arc/User Data", "Arc/User Data"},
    {"firefox", "firefox", "firefox", ".mozilla/firefox", "Library/Application Support/Firefox", "Mozilla/Firefox"},
    {"librewolf", "firefox", "librewolf", ".librewolf", "Library/Application Support/LibreWolf", "LibreWolf"},
    {"zen", "firefox", "zen", ".zen", "Library/Application Support/zen", "zen"},
};

fs::path home_root() {
    if (const char *override_home = std::getenv("WP_BROWSER_AUTH_HOME");
        override_home && override_home[0] != '\0') {
        return fs::path(override_home);
    }
#if defined(_WIN32)
    if (const char *local = std::getenv("LOCALAPPDATA"); local && local[0] != '\0') {
        return fs::path(local);
    }
    if (const char *home = std::getenv("USERPROFILE"); home && home[0] != '\0') {
        return fs::path(home) / "AppData/Local";
    }
#else
    if (const char *home = std::getenv("HOME"); home && home[0] != '\0') {
        return fs::path(home);
    }
#endif
    return fs::current_path();
}

fs::path browser_root_dir(const BrowserSpec &spec) {
    fs::path root = home_root();
#if defined(_WIN32)
    if (std::strcmp(spec.family, "firefox") == 0) {
        if (const char *roaming = std::getenv("APPDATA");
            roaming && roaming[0] != '\0' && std::getenv("WP_BROWSER_AUTH_HOME") == nullptr) {
            return fs::path(roaming) / spec.win_rel;
        }
    }
    return root / spec.win_rel;
#elif defined(__APPLE__)
    return root / spec.darwin_rel;
#else
    if (std::strcmp(spec.family, "chromium") == 0) {
        if (const char *xdg = std::getenv("XDG_CONFIG_HOME");
            xdg && xdg[0] != '\0' && std::getenv("WP_BROWSER_AUTH_HOME") == nullptr) {
            std::string_view rel(spec.linux_rel);
            if (rel.starts_with(".config/")) rel.remove_prefix(8);
            return fs::path(xdg) / rel;
        }
    }
    return root / spec.linux_rel;
#endif
}

struct DiscoveredProfile {
    std::string family;
    std::string browser;
    std::string id;
    std::string name;
    std::string cookies_path;
    std::string key_file_path;
};

void discover_chromium_profiles(const BrowserSpec &spec, std::vector<DiscoveredProfile> &out) {
    std::error_code ec;
    fs::path base = browser_root_dir(spec);
    if (!fs::is_directory(base, ec)) return;

    fs::path local_state = base / "Local State";
    std::string key_file = fs::is_regular_file(local_state, ec) ? local_state.string() : std::string();

    std::vector<std::pair<std::string, std::string>> entries;
    std::string ls_raw;
    if (!key_file.empty() && read_file_bounded(local_state, 8u * 1024u * 1024u, ls_raw)) {
        if (auto doc = JsonDoc::parse(ls_raw, nullptr)) {
            yyjson_val *cache = doc->ptr("/profile/info_cache");
            if (yyjson_is_obj(cache)) {
                size_t idx = 0, max = 0;
                yyjson_val *k = nullptr, *v = nullptr;
                yyjson_obj_foreach(cache, idx, max, k, v) {
                    auto dir_name = JsonDoc::as_str(k);
                    if (!dir_name || dir_name->empty()) continue;
                    std::string disp(*dir_name);
                    if (yyjson_is_obj(v)) {
                        if (auto n = JsonDoc::as_str(yyjson_obj_get(v, "name")); n && !n->empty()) {
                            disp.assign(*n);
                        }
                    }
                    entries.emplace_back(std::string(*dir_name), std::move(disp));
                }
            }
        }
    }

    if (entries.empty()) {
        for (const auto &entry : fs::directory_iterator(base, ec)) {
            if (!entry.is_directory(ec)) continue;
            std::string dir_name = entry.path().filename().string();
            if (dir_name == "Default" || dir_name.starts_with("Profile ")) {
                entries.emplace_back(dir_name, dir_name);
            }
        }
    }

    for (const auto &[dir_name, disp] : entries) {
        fs::path p1 = base / dir_name / "Network" / "Cookies";
        fs::path p2 = base / dir_name / "Cookies";
        fs::path cookies_p = fs::is_regular_file(p1, ec) ? p1 : p2;
        if (!fs::is_regular_file(cookies_p, ec)) continue;
        out.push_back(DiscoveredProfile{
            spec.family,
            spec.id,
            dir_name,
            disp,
            cookies_p.string(),
            key_file,
        });
    }
}

void discover_firefox_profiles(const BrowserSpec &spec, std::vector<DiscoveredProfile> &out) {
    std::error_code ec;
    fs::path base = browser_root_dir(spec);
    fs::path ini_path = base / "profiles.ini";
    std::string raw;
    if (read_file_bounded(ini_path, 1024u * 1024u, raw)) {
        std::istringstream ss(raw);
        std::string line;
        std::string section;
        std::string pname;
        std::string ppath;
        bool is_rel = true;

        auto flush_section = [&]() {
            if (!section.starts_with("Profile") || ppath.empty()) return;
            fs::path resolved = is_rel ? (base / ppath) : fs::path(ppath);
            fs::path cookies_p = resolved / "cookies.sqlite";
            if (fs::is_regular_file(cookies_p, ec)) {
                out.push_back(DiscoveredProfile{
                    spec.family,
                    spec.id,
                    resolved.filename().string(),
                    pname.empty() ? resolved.filename().string() : pname,
                    cookies_p.string(),
                    "",
                });
            }
        };

        while (std::getline(ss, line)) {
            line = trim_copy(line);
            if (line.empty() || line[0] == '#' || line[0] == ';') continue;
            if (line.front() == '[' && line.back() == ']') {
                flush_section();
                section = line.substr(1, line.size() - 2);
                pname.clear();
                ppath.clear();
                is_rel = true;
                continue;
            }
            size_t eq = line.find('=');
            if (eq == std::string::npos) continue;
            std::string key = ascii_lower(trim_copy(std::string_view(line).substr(0, eq)));
            std::string val = trim_copy(std::string_view(line).substr(eq + 1));
            if (key == "name") pname = val;
            else if (key == "path") ppath = val;
            else if (key == "isrelative") is_rel = (val != "0");
        }
        flush_section();
    } else if (fs::is_directory(base, ec)) {
        for (const auto &entry : fs::directory_iterator(base, ec)) {
            if (!entry.is_directory(ec)) continue;
            fs::path cookies_p = entry.path() / "cookies.sqlite";
            if (fs::is_regular_file(cookies_p, ec)) {
                std::string dname = entry.path().filename().string();
                out.push_back(DiscoveredProfile{
                    spec.family,
                    spec.id,
                    dname,
                    dname,
                    cookies_p.string(),
                    "",
                });
            }
        }
    }
}

bool selector_matches(std::string_view selector, const BrowserSpec &spec) {
    if (selector.empty()) return true;
    std::string low = ascii_lower(selector);
    if (low == spec.id) return true;
    if (std::strcmp(spec.id, "edge") == 0 && (low == "msedge" || low == "microsoft-edge")) return true;
    if (std::strcmp(spec.id, "chrome") == 0 && low == "google-chrome") return true;
    return false;
}

class TempDirGuard {
public:
    TempDirGuard() = default;
    ~TempDirGuard() {
        if (!path_.empty()) {
            std::error_code ec;
            fs::remove_all(path_, ec);
        }
    }
    TempDirGuard(const TempDirGuard &) = delete;
    TempDirGuard &operator=(const TempDirGuard &) = delete;
    void set_path(fs::path p) { path_ = std::move(p); }
    const fs::path &path() const noexcept { return path_; }

private:
    fs::path path_;
};

std::optional<fs::path> snapshot_sqlite_db(const fs::path &src_db, TempDirGuard &guard_out, wp_error_t *err) {
    std::error_code ec;
    if (!fs::is_regular_file(src_db, ec)) {
        set_error(err, WP_ERR_PROFILE_NOT_FOUND, "Browser cookie database was not found");
        return std::nullopt;
    }

    fs::path tmp_base = fs::temp_directory_path(ec);
    if (ec) {
        set_error(err, WP_ERR_PROFILE_PERMISSION, "Cannot locate temporary directory for snapshot");
        return std::nullopt;
    }

    static std::atomic<uint64_t> counter{0};
    fs::path tmp_dir =
        tmp_base / ("wp_cookie_snap_" + std::to_string(counter.fetch_add(1, std::memory_order_relaxed)));
    fs::create_directories(tmp_dir, ec);
    if (ec) {
        set_error(err, WP_ERR_PROFILE_PERMISSION, "Failed to create secure cookie snapshot directory");
        return std::nullopt;
    }
    fs::permissions(tmp_dir, fs::perms::owner_all, fs::perm_options::replace, ec);
    guard_out.set_path(tmp_dir);

    fs::path dst_db = tmp_dir / "cookies.sqlite";
    if (!fs::copy_file(src_db, dst_db, fs::copy_options::overwrite_existing, ec)) {
        set_error(err, WP_ERR_PROFILE_PERMISSION, "Failed to snapshot browser cookie database");
        return std::nullopt;
    }
    for (const char *suffix : {"-wal", "-shm"}) {
        fs::path side = src_db.string() + suffix;
        if (fs::is_regular_file(side, ec)) {
            fs::copy_file(side, dst_db.string() + suffix, fs::copy_options::overwrite_existing, ec);
        }
    }
    return dst_db;
}

std::string_view policy_domain(const wp_cookie_policy_info_t &pol) noexcept {
    if (pol.browser_domain.data && pol.browser_domain.len > 0) {
        return std::string_view(pol.browser_domain.data, pol.browser_domain.len);
    }
    if (pol.host.data && pol.host.len > 0) {
        return std::string_view(pol.host.data, pol.host.len);
    }
    return {};
}

std::string_view policy_target_host(const wp_cookie_policy_info_t &pol) noexcept {
    if (pol.host.data && pol.host.len > 0) {
        return std::string_view(pol.host.data, pol.host.len);
    }
    if (pol.browser_domain.data && pol.browser_domain.len > 0) {
        return std::string_view(pol.browser_domain.data, pol.browser_domain.len);
    }
    return {};
}

bool domain_matches_policy(std::string_view cookie_host, std::string_view browser_domain) {
    std::string h = ascii_lower(cookie_host);
    if (!h.empty() && h.front() == '.') h.erase(0, 1);
    std::string b = ascii_lower(browser_domain);
    if (!b.empty() && b.front() == '.') b.erase(0, 1);
    if (h.empty() || b.empty()) return false;
    if (h == b) return true;
    return h.size() > b.size() && h[h.size() - b.size() - 1] == '.' && h.ends_with(b);
}

bool cookie_applies_to_host(std::string_view cookie_host, std::string_view target_host) {
    std::string h = ascii_lower(cookie_host);
    bool is_domain = !h.empty() && h.front() == '.';
    if (is_domain) h.erase(0, 1);
    std::string t = ascii_lower(target_host);
    if (!t.empty() && t.front() == '.') t.erase(0, 1);
    if (h.empty() || t.empty()) return false;
    if (h == t) return true;
    // RFC 6265: a parent domain cookie (e.g. .google.com) applies to target_host
    // (e.g. gemini.google.com), whereas sibling subdomains (e.g. ogs.google.com,
    // mail.google.com) must NOT be sent and cause CookieMismatch redirects.
    return t.size() > h.size() && t[t.size() - h.size() - 1] == '.' && t.ends_with(h);
}

bool cookie_host_matches(
    std::string_view cookie_host,
    std::string_view browser_domain,
    std::string_view target_host
) {
    if (!target_host.empty()) {
        return cookie_applies_to_host(cookie_host, target_host);
    }
    return domain_matches_policy(cookie_host, browser_domain);
}

std::string infer_browser_name_from_paths(const fs::path &db_path, const fs::path &key_path) {
    std::string combined = ascii_lower(db_path.string() + " " + key_path.string());
    if (combined.find("brave-origin") != std::string::npos ||
        combined.find("brave") != std::string::npos) {
        return "brave";
    }
    if (combined.find("microsoft-edge") != std::string::npos ||
        combined.find("msedge") != std::string::npos ||
        combined.find("\\edge\\") != std::string::npos ||
        combined.find("/edge/") != std::string::npos) {
        return "edge";
    }
    if (combined.find("vivaldi") != std::string::npos) return "vivaldi";
    if (combined.find("opera") != std::string::npos) return "opera";
    if (combined.find("chromium") != std::string::npos) return "chromium";
    if (combined.find("chrome") != std::string::npos) return "chrome";
    return {};
}

bool is_valid_cookie_value(std::string_view v) noexcept {
    if (v.empty()) return false;
    for (unsigned char c : v) {
        // Reject control characters, NUL, non-ASCII garbage from wrong decryption keys,
        // and header-breaking delimiters.
        if (c < 0x20u || c > 0x7Eu || c == ';' || c == '\r' || c == '\n') {
            return false;
        }
    }
    return true;
}

bool matches_chromium_host_hash(std::string_view plain, std::string_view host_key) noexcept {
    if (plain.size() < 32) return false;
    unsigned char digest[32]{};
    unsigned int dlen = 0;
    if (EVP_Digest(host_key.data(), host_key.size(), digest, &dlen, EVP_sha256(), nullptr) != 1 ||
        dlen != 32) {
        return false;
    }
    return std::memcmp(plain.data(), digest, 32) == 0;
}

#if defined(__linux__)
std::optional<std::string> run_kwallet_query(
    const char *wallet,
    const char *folder,
    const char *entry
) {
    int fds[2]{-1, -1};
    if (pipe(fds) != 0) return std::nullopt;

    pid_t pid = fork();
    if (pid < 0) {
        close(fds[0]);
        close(fds[1]);
        return std::nullopt;
    }
    if (pid == 0) {
        close(fds[0]);
        dup2(fds[1], STDOUT_FILENO);
        close(fds[1]);
        int devnull = ::open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            dup2(devnull, STDERR_FILENO);
            close(devnull);
        }
        const char *const argv[] = {
            "kwallet-query", "-r", entry, "-f", folder, wallet, nullptr
        };
        execvp("kwallet-query", const_cast<char *const *>(argv));
        _exit(127);
    }

    close(fds[1]);
    int fl = fcntl(fds[0], F_GETFL, 0);
    if (fl >= 0) fcntl(fds[0], F_SETFL, fl | O_NONBLOCK);

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(2000);
    std::string out;
    char buf[256];
    bool timed_out = false;
    bool capped = false;
    while (true) {
        auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
            timed_out = true;
            break;
        }
        auto rem_ms =
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
        pollfd pfd{fds[0], POLLIN, 0};
        int pr = poll(&pfd, 1, static_cast<int>(rem_ms));
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (pr == 0) {
            timed_out = true;
            break;
        }
        ssize_t n = read(fds[0], buf, sizeof(buf));
        if (n > 0) {
            if (out.size() + static_cast<size_t>(n) > 4096) {
                capped = true;
                break;
            }
            out.append(buf, static_cast<size_t>(n));
            continue;
        }
        if (n == 0) break;
        if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
        break;
    }
    close(fds[0]);

    int status = 0;
    if (timed_out || capped) {
        kill(pid, SIGKILL);
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
        return std::nullopt;
    }

    pid_t wp = 0;
    while (true) {
        wp = waitpid(pid, &status, WNOHANG);
        if (wp == pid) break;
        if (wp < 0) {
            if (errno == EINTR) continue;
            return std::nullopt;
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            kill(pid, SIGKILL);
            while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
            return std::nullopt;
        }
        poll(nullptr, 0, 10);
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) return std::nullopt;
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
    if (out.empty()) return std::nullopt;
    return out;
}

void push_unique_pw(std::vector<std::string> &out, std::string pw) {
    if (pw.empty()) return;
    if (std::find(out.begin(), out.end(), pw) == out.end()) {
        out.push_back(std::move(pw));
    }
}

void lookup_linux_kwallet_passwords(std::string_view app_name, std::vector<std::string> &out) {
    struct Entry {
        const char *folder;
        const char *key;
    };
    std::string low = ascii_lower(app_name);
    std::vector<Entry> candidates;
    if (low.find("brave") != std::string::npos) {
        candidates.push_back({"Brave Keys", "Brave Safe Storage"});
    } else if (low.find("edge") != std::string::npos) {
        candidates.push_back({"Edge Keys", "Microsoft Edge Safe Storage"});
    } else if (low.find("chromium") != std::string::npos) {
        candidates.push_back({"Chromium Keys", "Chromium Safe Storage"});
    } else if (low.find("vivaldi") != std::string::npos) {
        candidates.push_back({"Vivaldi Keys", "Vivaldi Safe Storage"});
    } else if (low.find("opera") != std::string::npos) {
        candidates.push_back({"Opera Keys", "Opera Safe Storage"});
    }
    candidates.push_back({"Chrome Keys", "Chrome Safe Storage"});
    candidates.push_back({"Chromium Keys", "Chromium Safe Storage"});
    candidates.push_back({"Brave Keys", "Brave Safe Storage"});
    candidates.push_back({"Edge Keys", "Microsoft Edge Safe Storage"});
    candidates.push_back({"Vivaldi Keys", "Vivaldi Safe Storage"});

    static constexpr const char *kWallets[] = {"kdewallet", "Default"};
    for (const char *wallet : kWallets) {
        for (const auto &c : candidates) {
            if (auto pw = run_kwallet_query(wallet, c.folder, c.key)) {
                push_unique_pw(out, std::move(*pw));
            }
        }
    }
}

std::vector<std::string> lookup_linux_secret_passwords(std::string_view app_name) {
    using LookupFn = char *(*)(const void *schema, void *cancellable, void *error, ...);
    using FreeFn = void (*)(char *password);

    static std::mutex libsecret_mu;
    static void *lib_handle = nullptr;
    static LookupFn lookup_sync = nullptr;
    static FreeFn free_pw = nullptr;
    static bool init_attempted = false;

    std::lock_guard<std::mutex> lock(libsecret_mu);
    if (!init_attempted) {
        init_attempted = true;
        // GLib/GObject types registered by libsecret cannot be safely unloaded via dlclose().
        lib_handle = dlopen("libsecret-1.so.0", RTLD_LAZY | RTLD_NODELETE);
        if (lib_handle) {
            lookup_sync = reinterpret_cast<LookupFn>(dlsym(lib_handle, "secret_password_lookup_sync"));
            free_pw = reinterpret_cast<FreeFn>(dlsym(lib_handle, "secret_password_free"));
        }
    }

    std::vector<std::string> results;
    if (lookup_sync && free_pw) {
        // SecretSchema layout matching GNOME libsecret chrome_libsecret_os_crypt_password_v2
        struct CompatAttribute {
            const char *name;
            int type;
        };
        struct CompatSchema {
            const char *name;
            int flags;
            CompatAttribute attributes[32];
            int reserved;
            void *reserved1;
            void *reserved2;
            void *reserved3;
            void *reserved4;
            void *reserved5;
            void *reserved6;
            void *reserved7;
        } schema{};
        schema.name = "chrome_libsecret_os_crypt_password_v2";
        schema.flags = 2;  // SECRET_SCHEMA_DONT_MATCH_NAME
        schema.attributes[0] = {"application", 0};

        auto try_lookup = [&](const std::string &candidate) {
            char *pw = lookup_sync(&schema, nullptr, nullptr, "application", candidate.c_str(), nullptr);
            if (pw == nullptr) return;
            push_unique_pw(results, std::string(pw));
            free_pw(pw);
        };

        std::string app = ascii_lower(app_name);
        if (!app.empty()) {
            try_lookup(app);
            if (app.find("brave") != std::string::npos) {
                try_lookup("brave");
                try_lookup("brave-origin");
            }
        }
        for (const char *fallback : {"brave", "chrome", "chromium", "edge", "vivaldi", "opera"}) {
            try_lookup(fallback);
        }
    }
    lookup_linux_kwallet_passwords(app_name, results);
    return results;
}
#endif

#if !defined(_WIN32)
std::optional<std::vector<uint8_t>> derive_chromium_posix_key(
    std::string_view password,
    int iterations
) {
    static constexpr const unsigned char kSalt[] = "saltysalt";
    std::vector<uint8_t> key(16);
    if (PKCS5_PBKDF2_HMAC(
            password.data(),
            static_cast<int>(password.size()),
            kSalt,
            9,
            iterations,
            EVP_sha1(),
            16,
            key.data()
        ) != 1) {
        return std::nullopt;
    }
    return key;
}

std::optional<std::string> aes128_cbc_decrypt_chromium(
    const uint8_t *cipher,
    size_t cipher_len,
    const std::vector<uint8_t> &key
) {
    if (key.size() != 16 || cipher_len == 0 || (cipher_len % 16) != 0) return std::nullopt;
    static constexpr uint8_t kIv[16] = {
        ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' '
    };
    EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
    if (!ctx) return std::nullopt;
    std::vector<uint8_t> plain(cipher_len + 16);
    int len1 = 0;
    int len2 = 0;
    bool ok = EVP_DecryptInit_ex(ctx, EVP_aes_128_cbc(), nullptr, key.data(), kIv) == 1 &&
              EVP_DecryptUpdate(ctx, plain.data(), &len1, cipher, static_cast<int>(cipher_len)) == 1 &&
              EVP_DecryptFinal_ex(ctx, plain.data() + len1, &len2) == 1;
    EVP_CIPHER_CTX_free(ctx);
    if (!ok) return std::nullopt;
    plain.resize(static_cast<size_t>(len1 + len2));
    return std::string(reinterpret_cast<const char *>(plain.data()), plain.size());
}
#endif

#if defined(_WIN32)
std::optional<std::string> base64_decode_raw(std::string_view b64) {
    std::string clean(b64);
    std::vector<uint8_t> out((clean.size() * 3) / 4 + 4);
    int n = EVP_DecodeBlock(
        out.data(),
        reinterpret_cast<const unsigned char *>(clean.data()),
        static_cast<int>(clean.size())
    );
    if (n < 0) return std::nullopt;
    size_t pad = 0;
    if (!clean.empty() && clean.back() == '=') ++pad;
    if (clean.size() >= 2 && clean[clean.size() - 2] == '=') ++pad;
    if (static_cast<size_t>(n) >= pad) n -= static_cast<int>(pad);
    return std::string(reinterpret_cast<const char *>(out.data()), static_cast<size_t>(n));
}

std::optional<std::vector<uint8_t>> load_win_chromium_master_key(const fs::path &local_state_path) {
    std::string raw;
    if (!read_file_bounded(local_state_path, 8u * 1024u * 1024u, raw)) return std::nullopt;
    auto doc = JsonDoc::parse(raw, nullptr);
    if (!doc) return std::nullopt;
    auto b64 = JsonDoc::as_str(doc->ptr("/os_crypt/encrypted_key"));
    if (!b64) return std::nullopt;
    auto decoded = base64_decode_raw(*b64);
    if (!decoded || decoded->size() <= 5 || !decoded->starts_with("DPAPI")) return std::nullopt;
    DATA_BLOB in_blob{};
    in_blob.pbData = reinterpret_cast<BYTE *>(decoded->data() + 5);
    in_blob.cbData = static_cast<DWORD>(decoded->size() - 5);
    DATA_BLOB out_blob{};
    if (!CryptUnprotectData(&in_blob, nullptr, nullptr, nullptr, nullptr, 0, &out_blob)) {
        return std::nullopt;
    }
    std::vector<uint8_t> key(out_blob.pbData, out_blob.pbData + out_blob.cbData);
    LocalFree(out_blob.pbData);
    return key;
}

std::optional<std::string> aes256_gcm_decrypt_chromium(
    const uint8_t *blob,
    size_t blob_len,
    const std::vector<uint8_t> &key
) {
    if (key.size() != 32 || blob_len < 3 + 12 + 16) return std::nullopt;
    const uint8_t *nonce = blob + 3;
    const uint8_t *cipher = blob + 15;
    size_t cipher_len = blob_len - 15 - 16;
    const uint8_t *tag = blob + 15 + cipher_len;

    EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
    if (!ctx) return std::nullopt;
    std::vector<uint8_t> plain(cipher_len + 16);
    int len1 = 0, len2 = 0;
    bool ok = EVP_DecryptInit_ex(ctx, EVP_aes_256_gcm(), nullptr, nullptr, nullptr) == 1 &&
              EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, 12, nullptr) == 1 &&
              EVP_DecryptInit_ex(ctx, nullptr, nullptr, key.data(), nonce) == 1 &&
              EVP_DecryptUpdate(ctx, plain.data(), &len1, cipher, static_cast<int>(cipher_len)) == 1 &&
              EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_TAG, 16, const_cast<uint8_t *>(tag)) == 1 &&
              EVP_DecryptFinal_ex(ctx, plain.data() + len1, &len2) == 1;
    EVP_CIPHER_CTX_free(ctx);
    if (!ok) return std::nullopt;
    plain.resize(static_cast<size_t>(len1 + len2));
    return std::string(reinterpret_cast<const char *>(plain.data()), plain.size());
}
#endif

struct DecodedCookie {
    std::string name;
    std::string value;
    std::string domain;
    std::string path;
    int64_t expires_unix = 0;
    bool secure = false;
};

void upsert_decoded_cookie(std::vector<DecodedCookie> &out, DecodedCookie candidate) {
    auto norm_len = [](std::string_view dom) noexcept -> size_t {
        if (!dom.empty() && dom.front() == '.') return dom.size() - 1;
        return dom.size();
    };
    auto is_better = [&](const DecodedCookie &a, const DecodedCookie &b) noexcept -> bool {
        size_t al = norm_len(a.domain);
        size_t bl = norm_len(b.domain);
        if (al != bl) return al > bl;
        if (a.expires_unix != b.expires_unix) return a.expires_unix > b.expires_unix;
        if (a.path.size() != b.path.size()) return a.path.size() < b.path.size();
        return false;
    };

    for (auto &existing : out) {
        if (existing.name == candidate.name) {
            if (is_better(candidate, existing)) {
                existing = std::move(candidate);
            }
            return;
        }
    }
    out.push_back(std::move(candidate));
}

wp_status_t extract_from_firefox_db(
    const fs::path &db_path,
    std::string_view browser_domain,
    std::string_view target_host,
    std::vector<DecodedCookie> &out,
    wp_error_t *err
) {
    TempDirGuard guard;
    auto snap = snapshot_sqlite_db(db_path, guard, err);
    if (!snap) return err ? err->status : WP_ERR_PROFILE_NOT_FOUND;

    sqlite3 *db = nullptr;
    if (sqlite3_open_v2(snap->string().c_str(), &db, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK) {
        if (db) sqlite3_close(db);
        return set_error(err, WP_ERR_PROFILE_DATABASE, "Unable to open Firefox cookie database");
    }

    const char *sql = "SELECT name, value, host, path, expiry, isSecure FROM moz_cookies";
    sqlite3_stmt *stmt = nullptr;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr) != SQLITE_OK) {
        sqlite3_close(db);
        return set_error(err, WP_ERR_PROFILE_DATABASE, "Invalid Firefox moz_cookies schema");
    }

    while (sqlite3_step(stmt) == SQLITE_ROW) {
        auto col_str = [&](int idx) -> std::string {
            const unsigned char *p = sqlite3_column_text(stmt, idx);
            int n = sqlite3_column_bytes(stmt, idx);
            return (p && n > 0) ? std::string(reinterpret_cast<const char *>(p), static_cast<size_t>(n))
                                : std::string();
        };
        std::string host = col_str(2);
        if (!cookie_host_matches(host, browser_domain, target_host)) continue;
        DecodedCookie c;
        c.name = col_str(0);
        c.value = col_str(1);
        c.domain = std::move(host);
        c.path = col_str(3);
        c.expires_unix = sqlite3_column_int64(stmt, 4);
        c.secure = sqlite3_column_int(stmt, 5) != 0;
        if (!c.name.empty() && is_valid_cookie_value(c.value)) {
            upsert_decoded_cookie(out, std::move(c));
        }
    }

    sqlite3_finalize(stmt);
    sqlite3_close(db);
    return WP_OK;
}

wp_status_t extract_from_chromium_db(
    const fs::path &db_path,
    const fs::path &key_file_path,
    std::string_view browser_name,
    std::string_view browser_domain,
    std::string_view target_host,
    std::vector<DecodedCookie> &out,
    wp_error_t *err
) {
    TempDirGuard guard;
    auto snap = snapshot_sqlite_db(db_path, guard, err);
    if (!snap) return err ? err->status : WP_ERR_PROFILE_NOT_FOUND;

    sqlite3 *db = nullptr;
    if (sqlite3_open_v2(snap->string().c_str(), &db, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK) {
        if (db) sqlite3_close(db);
        return set_error(err, WP_ERR_PROFILE_DATABASE, "Unable to open Chromium cookie database");
    }

    int meta_version = 0;
    {
        sqlite3_stmt *mstmt = nullptr;
        if (sqlite3_prepare_v2(db, "SELECT value FROM meta WHERE key='version'", -1, &mstmt, nullptr) ==
            SQLITE_OK) {
            if (sqlite3_step(mstmt) == SQLITE_ROW) {
                const unsigned char *v = sqlite3_column_text(mstmt, 0);
                if (v) meta_version = std::atoi(reinterpret_cast<const char *>(v));
            }
            sqlite3_finalize(mstmt);
        }
    }

    const char *sql =
        "SELECT name, value, encrypted_value, host_key, path, expires_utc, is_secure FROM cookies";
    sqlite3_stmt *stmt = nullptr;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr) != SQLITE_OK) {
        sqlite3_close(db);
        return set_error(err, WP_ERR_PROFILE_DATABASE, "Invalid Chromium cookies schema");
    }

    std::optional<std::vector<uint8_t>> key_v10;
#if defined(__linux__)
    std::optional<std::vector<uint8_t>> key_v11;
    std::vector<std::vector<uint8_t>> candidate_keys_v11;
    bool tried_v11 = false;
#endif
    bool had_decrypt_error = false;

    auto validate_and_strip = [&](std::string &plain, std::string_view host) -> bool {
        if (meta_version >= 24) {
            if (!matches_chromium_host_hash(plain, host)) return false;
            plain.erase(0, 32);
        }
        return is_valid_cookie_value(plain);
    };

    while (sqlite3_step(stmt) == SQLITE_ROW) {
        auto col_str = [&](int idx) -> std::string {
            const unsigned char *p = sqlite3_column_text(stmt, idx);
            int n = sqlite3_column_bytes(stmt, idx);
            return (p && n > 0) ? std::string(reinterpret_cast<const char *>(p), static_cast<size_t>(n))
                                : std::string();
        };
        std::string host = col_str(3);
        if (!cookie_host_matches(host, browser_domain, target_host)) continue;

        std::string name = col_str(0);
        std::string val = col_str(1);
        const auto *enc_ptr = static_cast<const uint8_t *>(sqlite3_column_blob(stmt, 2));
        int enc_len = sqlite3_column_bytes(stmt, 2);

        if (val.empty() && enc_ptr != nullptr && enc_len > 3) {
            std::string_view prefix(reinterpret_cast<const char *>(enc_ptr), 3);
            // v20 (Chromium App-Bound Encryption) requires interactive /auth login.
            if (prefix == "v20") {
                had_decrypt_error = true;
                continue;
            }
            std::optional<std::string> decrypted;
#if defined(_WIN32)
            if (prefix == "v10" || prefix == "v11") {
                if (!key_v10 && !key_file_path.empty()) {
                    key_v10 = load_win_chromium_master_key(key_file_path);
                }
                if (key_v10) {
                    if (auto d = aes256_gcm_decrypt_chromium(
                            enc_ptr, static_cast<size_t>(enc_len), *key_v10
                        )) {
                        if (validate_and_strip(*d, host)) {
                            decrypted = std::move(*d);
                        }
                    }
                }
            }
#else
            if (prefix == "v10") {
                if (!key_v10) {
#if defined(__APPLE__)
                    key_v10 = derive_chromium_posix_key("peanuts", 1003);
#else
                    key_v10 = derive_chromium_posix_key("peanuts", 1);
#endif
                }
                if (key_v10) {
                    if (auto d = aes128_cbc_decrypt_chromium(
                            enc_ptr + 3, static_cast<size_t>(enc_len - 3), *key_v10
                        )) {
                        if (validate_and_strip(*d, host)) {
                            decrypted = std::move(*d);
                        }
                    }
                }
            } else if (prefix == "v11") {
#if defined(__linux__)
                if (key_v11) {
                    if (auto d = aes128_cbc_decrypt_chromium(
                            enc_ptr + 3, static_cast<size_t>(enc_len - 3), *key_v11
                        )) {
                        if (validate_and_strip(*d, host)) {
                            decrypted = std::move(*d);
                        }
                    }
                } else {
                    if (!tried_v11) {
                        tried_v11 = true;
                        std::string app =
                            browser_name.empty() ? std::string("chrome") : std::string(browser_name);
                        for (const auto &pw : lookup_linux_secret_passwords(app)) {
                            if (auto k = derive_chromium_posix_key(pw, 1)) {
                                candidate_keys_v11.push_back(std::move(*k));
                            }
                        }
                    }
                    for (const auto &cand_key : candidate_keys_v11) {
                        if (auto d = aes128_cbc_decrypt_chromium(
                                enc_ptr + 3, static_cast<size_t>(enc_len - 3), cand_key
                            )) {
                            if (validate_and_strip(*d, host)) {
                                key_v11 = cand_key;
                                decrypted = std::move(*d);
                                break;
                            }
                        }
                    }
                }
#endif
            }
#endif
            if (!decrypted) {
                had_decrypt_error = true;
                continue;
            }
            val = std::move(*decrypted);
        }

        if (name.empty() || !is_valid_cookie_value(val)) continue;

        int64_t chrome_us = sqlite3_column_int64(stmt, 5);
        int64_t unix_sec = chrome_us > 11644473600000000LL ? (chrome_us / 1000000LL - 11644473600LL) : 0;

        DecodedCookie c;
        c.name = std::move(name);
        c.value = std::move(val);
        c.domain = std::move(host);
        c.path = col_str(4);
        c.expires_unix = unix_sec;
        c.secure = sqlite3_column_int(stmt, 6) != 0;
        upsert_decoded_cookie(out, std::move(c));
    }

    sqlite3_finalize(stmt);
    sqlite3_close(db);
    (void)key_file_path;
    (void)browser_name;
    if (out.empty() && had_decrypt_error) {
        return set_error(err, WP_ERR_PROFILE_DECRYPTION, "Failed to decrypt Chromium cookie");
    }
    return WP_OK;
}

wp_status_t pack_cookie_list(
    const std::vector<DecodedCookie> &cookies,
    const Allocator &alloc,
    wp_browser_cookie_list_t *out_cookies,
    wp_error_t *err
) {
    std::memset(out_cookies, 0, sizeof(*out_cookies));
    if (cookies.empty()) return WP_OK;

    auto *arr = static_cast<wp_browser_cookie_entry_t *>(
        alloc.allocate(sizeof(wp_browser_cookie_entry_t) * cookies.size())
    );
    if (!arr) return set_error(err, WP_ERR_OUT_OF_MEMORY, "Failed to allocate cookie list");
    std::memset(arr, 0, sizeof(wp_browser_cookie_entry_t) * cookies.size());

    out_cookies->items = arr;
    out_cookies->count = 0;
    out_cookies->alloc_ctx_ = alloc.ctx;
    out_cookies->free_fn_ = alloc.free_fn;

    for (size_t i = 0; i < cookies.size(); ++i) {
        if (alloc.make_owned_str(cookies[i].name, &arr[i].name, err) != WP_OK ||
            alloc.make_owned_str(cookies[i].value, &arr[i].value, err) != WP_OK ||
            alloc.make_owned_str(cookies[i].domain, &arr[i].domain, err) != WP_OK ||
            alloc.make_owned_str(cookies[i].path, &arr[i].path, err) != WP_OK) {
            out_cookies->count = i + 1;
            wp_browser_cookie_list_free(out_cookies);
            return WP_ERR_OUT_OF_MEMORY;
        }
        arr[i].expires_unix = cookies[i].expires_unix;
        arr[i].secure = cookies[i].secure ? 1u : 0u;
        out_cookies->count = i + 1;
    }
    return WP_OK;
}

bool parse_loopback_http_origin(std::string_view url, std::string &out_origin, std::string &out_path) {
    if (!url.starts_with("http://")) return false;
    std::string_view rest = url.substr(7);
    size_t slash = rest.find('/');
    std::string_view authority = slash == std::string_view::npos ? rest : rest.substr(0, slash);
    out_path = slash == std::string_view::npos ? "/" : std::string(rest.substr(slash));
    std::string_view host = authority;
    if (host.starts_with('[')) {
        size_t close = host.find(']');
        if (close == std::string_view::npos) return false;
        if (host.substr(1, close - 1) != "::1") return false;
    } else {
        size_t colon = host.rfind(':');
        if (colon != std::string_view::npos) host = host.substr(0, colon);
        std::string low = ascii_lower(host);
        if (low != "127.0.0.1" && low != "localhost") return false;
    }
    out_origin = "http://" + std::string(authority);
    return true;
}

}  // namespace

extern "C" {

uint32_t wp_browser_auth_abi_version(void) {
    return WP_BROWSER_AUTH_ABI_VERSION;
}

wp_status_t wp_browser_list_profiles(
    wp_str_view_t browser_selector,
    const wp_allocator_t *allocator,
    wp_browser_profile_list_t *out_profiles,
    wp_error_t *err
) {
    if (!out_profiles) {
        return set_error(err, WP_ERR_INVALID_ARG, "out_profiles must not be null");
    }
    std::memset(out_profiles, 0, sizeof(*out_profiles));

    Allocator alloc;
    if (!Allocator::from_c(allocator, alloc, err)) return WP_ERR_INVALID_ARG;

    std::string_view sel =
        (browser_selector.data && browser_selector.len > 0)
            ? std::string_view(browser_selector.data, browser_selector.len)
            : std::string_view();

    std::vector<DiscoveredProfile> found;
    for (const auto &spec : kBrowserSpecs) {
        if (!selector_matches(sel, spec)) continue;
        if (std::strcmp(spec.family, "chromium") == 0) {
            discover_chromium_profiles(spec, found);
        } else {
            discover_firefox_profiles(spec, found);
        }
    }

    if (found.empty()) return WP_OK;

    auto *arr = static_cast<wp_browser_profile_t *>(
        alloc.allocate(sizeof(wp_browser_profile_t) * found.size())
    );
    if (!arr) return set_error(err, WP_ERR_OUT_OF_MEMORY, "Failed to allocate profile list");
    std::memset(arr, 0, sizeof(wp_browser_profile_t) * found.size());

    out_profiles->items = arr;
    out_profiles->count = 0;
    out_profiles->alloc_ctx_ = alloc.ctx;
    out_profiles->free_fn_ = alloc.free_fn;

    for (size_t i = 0; i < found.size(); ++i) {
        if (alloc.make_owned_str(found[i].family, &arr[i].family, err) != WP_OK ||
            alloc.make_owned_str(found[i].browser, &arr[i].browser, err) != WP_OK ||
            alloc.make_owned_str(found[i].id, &arr[i].id, err) != WP_OK ||
            alloc.make_owned_str(found[i].name, &arr[i].name, err) != WP_OK ||
            alloc.make_owned_str(found[i].cookies_path, &arr[i].cookies_path, err) != WP_OK ||
            alloc.make_owned_str(found[i].key_file_path, &arr[i].key_file_path, err) != WP_OK) {
            out_profiles->count = i + 1;
            wp_browser_profile_list_free(out_profiles);
            return WP_ERR_OUT_OF_MEMORY;
        }
        out_profiles->count = i + 1;
    }
    return WP_OK;
}

wp_status_t wp_browser_extract_cookies_from_profile(
    wp_provider_type_t provider,
    wp_str_view_t family,
    wp_str_view_t cookies_path,
    wp_str_view_t key_file_path,
    const wp_allocator_t *allocator,
    wp_browser_cookie_list_t *out_cookies,
    wp_error_t *err
) {
    if (!out_cookies || !family.data || family.len == 0 || !cookies_path.data || cookies_path.len == 0) {
        return set_error(err, WP_ERR_INVALID_ARG, "family, cookies_path, and out_cookies are required");
    }
    std::memset(out_cookies, 0, sizeof(*out_cookies));

    Allocator alloc;
    if (!Allocator::from_c(allocator, alloc, err)) return WP_ERR_INVALID_ARG;

    wp_cookie_policy_info_t pol{};
    pol.struct_size = sizeof(pol);
    wp_status_t prc = wp_cookie_policy_get(provider, &pol, err);
    if (prc != WP_OK) return prc;

    std::string_view bdom = policy_domain(pol);
    std::string_view thost = policy_target_host(pol);
    std::string fam = ascii_lower(std::string_view(family.data, family.len));
    fs::path db_p(std::string(cookies_path.data, cookies_path.len));
    fs::path key_p = (key_file_path.data && key_file_path.len > 0)
                         ? fs::path(std::string(key_file_path.data, key_file_path.len))
                         : fs::path();

    std::vector<DecodedCookie> cookies;
    wp_status_t rc = WP_OK;
    if (fam == "firefox") {
        rc = extract_from_firefox_db(db_p, bdom, thost, cookies, err);
    } else if (fam == "chromium") {
        std::string browser_name = infer_browser_name_from_paths(db_p, key_p);
        rc = extract_from_chromium_db(db_p, key_p, browser_name, bdom, thost, cookies, err);
    } else {
        return set_error(err, WP_ERR_PROFILE, "Unsupported browser family");
    }
    if (rc != WP_OK) return rc;
    return pack_cookie_list(cookies, alloc, out_cookies, err);
}

wp_status_t wp_browser_extract_cookies(
    wp_provider_type_t provider,
    wp_str_view_t browser_selector,
    wp_str_view_t profile_id,
    const wp_allocator_t *allocator,
    wp_browser_cookie_list_t *out_cookies,
    wp_error_t *err
) {
    if (!out_cookies) {
        return set_error(err, WP_ERR_INVALID_ARG, "out_cookies must not be null");
    }
    std::memset(out_cookies, 0, sizeof(*out_cookies));

    Allocator alloc;
    if (!Allocator::from_c(allocator, alloc, err)) return WP_ERR_INVALID_ARG;

    wp_cookie_policy_info_t pol{};
    pol.struct_size = sizeof(pol);
    wp_status_t prc = wp_cookie_policy_get(provider, &pol, err);
    if (prc != WP_OK) return prc;
    std::string_view bdom = policy_domain(pol);
    std::string_view thost = policy_target_host(pol);

    wp_browser_profile_list_t plist{};
    wp_status_t lrc = wp_browser_list_profiles(browser_selector, allocator, &plist, err);
    if (lrc != WP_OK) return lrc;
    if (plist.count == 0) {
        return set_error(err, WP_ERR_PROFILE_NOT_FOUND, "The default browser profile was not found");
    }

    std::string_view wanted_pid =
        (profile_id.data && profile_id.len > 0) ? std::string_view(profile_id.data, profile_id.len)
                                                : std::string_view();

    const wp_browser_profile_t *chosen = nullptr;
    for (size_t i = 0; i < plist.count; ++i) {
        std::string_view idv(plist.items[i].id.data ? plist.items[i].id.data : "", plist.items[i].id.len);
        std::string_view nv(plist.items[i].name.data ? plist.items[i].name.data : "", plist.items[i].name.len);
        if (wanted_pid.empty() || idv == wanted_pid || nv == wanted_pid) {
            chosen = &plist.items[i];
            break;
        }
    }
    if (!chosen) {
        wp_browser_profile_list_free(&plist);
        return set_error(err, WP_ERR_PROFILE_NOT_FOUND, "Requested browser profile was not found");
    }

    std::string fam(chosen->family.data ? chosen->family.data : "", chosen->family.len);
    std::string browser(chosen->browser.data ? chosen->browser.data : "", chosen->browser.len);
    fs::path db_p(chosen->cookies_path.data ? chosen->cookies_path.data : "");
    fs::path key_p(chosen->key_file_path.data ? chosen->key_file_path.data : "");
    wp_browser_profile_list_free(&plist);

    std::vector<DecodedCookie> cookies;
    wp_status_t rc = (fam == "firefox")
                         ? extract_from_firefox_db(db_p, bdom, thost, cookies, err)
                         : extract_from_chromium_db(db_p, key_p, browser, bdom, thost, cookies, err);
    if (rc != WP_OK) return rc;
    if (cookies.empty()) {
        return set_error(
            err, WP_ERR_PROFILE_SESSION_NOT_FOUND, "No active provider session was found in this profile."
        );
    }
    return pack_cookie_list(cookies, alloc, out_cookies, err);
}

wp_status_t wp_browser_cdp_extract_cookies(
    wp_runtime_t *runtime,
    wp_provider_type_t provider,
    wp_str_view_t cdp_http_url,
    uint32_t timeout_ms,
    wp_cancel_token_t *cancel_token,
    const wp_allocator_t *allocator,
    wp_browser_cookie_list_t *out_cookies,
    wp_error_t *err
) {
    if (!out_cookies || !cdp_http_url.data || cdp_http_url.len == 0) {
        return set_error(err, WP_ERR_INVALID_ARG, "cdp_http_url and out_cookies are required");
    }
    std::memset(out_cookies, 0, sizeof(*out_cookies));

    Allocator alloc;
    if (!Allocator::from_c(allocator, alloc, err)) return WP_ERR_INVALID_ARG;

    wp_cookie_policy_info_t pol{};
    pol.struct_size = sizeof(pol);
    if (wp_cookie_policy_get(provider, &pol, err) != WP_OK) return WP_ERR_INVALID_ARG;
    std::string_view bdom = policy_domain(pol);
    std::string_view thost = policy_target_host(pol);

    std::string origin;
    std::string base_path;
    if (!parse_loopback_http_origin(
            std::string_view(cdp_http_url.data, cdp_http_url.len), origin, base_path
        )) {
        return set_error(err, WP_ERR_INVALID_ARG, "CDP endpoint must use a loopback http:// URL");
    }

    wp_transport_config_t cfg{};
    wp_transport_config_init(&cfg);
    cfg.allow_private_ips = 1;
    cfg.verify_tls = 0;
    cfg.trust_env_proxy = 0;
    if (timeout_ms > 0) {
        cfg.connect_timeout_ms = timeout_ms;
        cfg.read_timeout_ms = timeout_ms;
    }

    wp_transport_t *tr = nullptr;
    wp_status_t rc = wp_transport_create(
        runtime, wp_str_view_t{origin.data(), origin.size()}, &cfg, nullptr, &tr, err
    );
    if (rc != WP_OK) return rc;

    auto fetch_ws_url = [&](std::string_view path) -> std::optional<std::string> {
        wp_http_request_t req{};
        wp_http_request_init(&req);
        req.method = wp_str_view_t{"GET", 3};
        req.url = wp_str_view_t{path.data(), path.size()};
        req.check_status = 1;
        wp_http_response_t resp{};
        wp_error_t lerr;
        wp_error_init(&lerr);
        if (wp_transport_send(tr, &req, cancel_token, &resp, nullptr, &lerr) != WP_OK) {
            wp_http_response_free(&resp);
            wp_error_reset(&lerr);
            return std::nullopt;
        }
        std::string_view body(reinterpret_cast<const char *>(resp.body.data), resp.body.len);
        std::optional<std::string> ws;
        if (auto doc = JsonDoc::parse(body, nullptr)) {
            if (auto w = JsonDoc::as_str(doc->ptr("/webSocketDebuggerUrl")); w && !w->empty()) {
                ws.emplace(*w);
            } else if (yyjson_is_arr(doc->root())) {
                yyjson_val *first = yyjson_arr_get_first(doc->root());
                if (auto w2 = JsonDoc::as_str(yyjson_obj_get(first, "webSocketDebuggerUrl"));
                    w2 && !w2->empty()) {
                    ws.emplace(*w2);
                }
            }
        }
        wp_http_response_free(&resp);
        return ws;
    };

    std::string ver_path = (base_path == "/") ? "/json/version" : (base_path + "/json/version");
    auto ws_url = fetch_ws_url(ver_path);
    if (!ws_url) {
        std::string list_path = (base_path == "/") ? "/json/list" : (base_path + "/json/list");
        ws_url = fetch_ws_url(list_path);
    }
    wp_transport_destroy(tr);

    if (!ws_url || !ws_url->starts_with("ws://")) {
        return set_error(err, WP_ERR_PROVIDER, "CDP endpoint did not expose a loopback WebSocket URL");
    }
    // Validate WebSocket host is loopback as well
    {
        std::string fake_http = "http://" + ws_url->substr(5);
        std::string o2, p2;
        if (!parse_loopback_http_origin(fake_http, o2, p2)) {
            return set_error(err, WP_ERR_INVALID_ARG, "Refusing non-loopback CDP WebSocket debugger URL");
        }
    }

    wp_ws_t *ws = nullptr;
    rc = wp_ws_connect(
        runtime,
        wp_str_view_t{ws_url->data(), ws_url->size()},
        wp_kv_list_t{nullptr, 0},
        &cfg,
        cancel_token,
        &ws,
        err
    );
    if (rc != WP_OK) return rc;

    static constexpr const char kReq[] = R"({"id":1,"method":"Storage.getCookies","params":{}})";
    rc = wp_ws_send(
        ws, wp_bytes_view_t{reinterpret_cast<const uint8_t *>(kReq), sizeof(kReq) - 1}, WP_WS_TEXT, err
    );
    if (rc != WP_OK) {
        wp_ws_destroy(ws);
        return rc;
    }

    std::vector<DecodedCookie> cookies;
    uint32_t wait_ms = timeout_ms > 0 ? timeout_ms : 5000u;
    for (;;) {
        wp_owned_bytes_t frame{};
        uint32_t flags = 0;
        rc = wp_ws_recv(ws, wait_ms, cancel_token, &frame, &flags, err);
        if (rc != WP_OK) {
            wp_owned_bytes_free(&frame);
            wp_ws_destroy(ws);
            return rc;
        }
        std::string_view payload(reinterpret_cast<const char *>(frame.data), frame.len);
        auto doc = JsonDoc::parse(payload, nullptr);
        wp_owned_bytes_free(&frame);
        if (!doc) continue;

        auto id_val = JsonDoc::as_i64(yyjson_obj_get(doc->root(), "id"));
        if (id_val != 1) continue;

        yyjson_val *arr = doc->ptr("/result/cookies");
        if (yyjson_is_arr(arr)) {
            size_t idx = 0, max = 0;
            yyjson_val *item = nullptr;
            yyjson_arr_foreach(arr, idx, max, item) {
                auto dom = JsonDoc::as_str(yyjson_obj_get(item, "domain"));
                auto name = JsonDoc::as_str(yyjson_obj_get(item, "name"));
                auto val = JsonDoc::as_str(yyjson_obj_get(item, "value"));
                if (!dom || !name || !val || name->empty() || val->empty()) continue;
                if (!cookie_host_matches(*dom, bdom, thost)) continue;
                if (!is_valid_cookie_value(*val)) continue;
                DecodedCookie c;
                c.name.assign(*name);
                c.value.assign(*val);
                c.domain.assign(*dom);
                if (auto p = JsonDoc::as_str(yyjson_obj_get(item, "path"))) c.path.assign(*p);
                if (auto ex = JsonDoc::as_num(yyjson_obj_get(item, "expires")); ex && *ex > 0.0) {
                    c.expires_unix = static_cast<int64_t>(*ex);
                }
                c.secure = JsonDoc::as_bool(yyjson_obj_get(item, "secure")) == true;
                upsert_decoded_cookie(cookies, std::move(c));
            }
        }
        break;
    }

    wp_ws_close(ws, nullptr);
    wp_ws_destroy(ws);
    return pack_cookie_list(cookies, alloc, out_cookies, err);
}

}  // extern "C"

namespace {

uint16_t pick_free_loopback_port() {
#if !defined(_WIN32)
    int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return 0;
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    if (::bind(fd, reinterpret_cast<const sockaddr *>(&addr), sizeof(addr)) != 0) {
        ::close(fd);
        return 0;
    }
    socklen_t len = sizeof(addr);
    uint16_t port = 0;
    if (::getsockname(fd, reinterpret_cast<sockaddr *>(&addr), &len) == 0) {
        port = ntohs(addr.sin_port);
    }
    ::close(fd);
    return port;
#else
    return 9222;
#endif
}

std::string find_chromium_executable(std::string_view selector) {
    if (const char *env_bin = std::getenv("WP_BROWSER_BIN"); env_bin && env_bin[0] != '\0') {
        if (fs::exists(env_bin)) return std::string(env_bin);
    }
    std::string sel = ascii_lower(selector);
    std::vector<std::string> candidates;
    if (!sel.empty()) {
        if (sel == "chrome") {
            candidates = {"google-chrome", "google-chrome-stable", "chrome"};
        } else if (sel == "edge") {
            candidates = {"microsoft-edge", "microsoft-edge-stable", "msedge"};
        } else if (sel == "brave" || sel == "brave-origin") {
            candidates = {"brave-browser", "brave"};
        } else {
            candidates = {sel};
        }
    } else {
        candidates = {
            "google-chrome", "google-chrome-stable", "chromium", "chromium-browser",
            "brave-browser", "microsoft-edge", "vivaldi",
        };
    }

#if !defined(_WIN32)
    if (const char *path_env = std::getenv("PATH")) {
        std::stringstream ss(path_env);
        std::string dir;
        while (std::getline(ss, dir, ':')) {
            if (dir.empty()) continue;
            for (const auto &c : candidates) {
                fs::path p = fs::path(dir) / c;
                std::error_code ec;
                if (fs::is_regular_file(p, ec) && ::access(p.c_str(), X_OK) == 0) {
                    return p.string();
                }
            }
        }
    }
#endif
#if defined(__APPLE__)
    const char *mac_paths[] = {
        "/Applications/Google Chrome.app/Contents/MacOS/Google Chrome",
        "/Applications/Chromium.app/Contents/MacOS/Chromium",
        "/Applications/Brave Browser.app/Contents/MacOS/Brave Browser",
        "/Applications/Microsoft Edge.app/Contents/MacOS/Microsoft Edge",
    };
    for (const char *mp : mac_paths) {
        if (fs::exists(mp)) return std::string(mp);
    }
#elif defined(_WIN32)
    const char *win_paths[] = {
        "C:\\Program Files\\Google\\Chrome\\Application\\chrome.exe",
        "C:\\Program Files (x86)\\Google\\Chrome\\Application\\chrome.exe",
        "C:\\Program Files\\Microsoft\\Edge\\Application\\msedge.exe",
        "C:\\Program Files\\BraveSoftware\\Brave-Browser\\Application\\brave.exe",
    };
    for (const char *wp : win_paths) {
        if (fs::exists(wp)) return std::string(wp);
    }
#endif
    return {};
}

bool cookie_list_has_required(
    const wp_browser_cookie_list_t &list, std::string_view required
) {
    if (list.count == 0 || !list.items) return false;
    if (required.empty()) return true;
    for (size_t i = 0; i < list.count; ++i) {
        if (list.items[i].name.data &&
            std::string_view(list.items[i].name.data, list.items[i].name.len) == required &&
            list.items[i].value.len > 0) {
            return true;
        }
    }
    return false;
}

}  // namespace

extern "C" {

wp_status_t wp_browser_login_interactive(
    struct wp_runtime *runtime,
    wp_provider_type_t provider,
    wp_str_view_t browser_selector,
    wp_str_view_t profile_id,
    uint32_t timeout_ms,
    int headless,
    struct wp_cancel_token *cancel_token,
    const wp_allocator_t *allocator,
    wp_browser_cookie_list_t *out_cookies,
    wp_error_t *err
) {
    if (!out_cookies) {
        return set_error(err, WP_ERR_INVALID_ARG, "out_cookies must not be null");
    }
    std::memset(out_cookies, 0, sizeof(*out_cookies));

    wp_cookie_policy_info_t pol{};
    pol.struct_size = sizeof(pol);
    if (wp_cookie_policy_get(provider, &pol, err) != WP_OK) return WP_ERR_INVALID_ARG;
    if (cancel_token && wp_cancel_token_is_cancelled(cancel_token) != 0) {
        return set_error(err, WP_ERR_CANCELLED, "Browser interactive login cancelled");
    }

    std::string sel = (browser_selector.data && browser_selector.len > 0)
                          ? std::string(browser_selector.data, browser_selector.len)
                          : std::string();
    std::string exe = find_chromium_executable(sel);
    if (exe.empty()) {
        return set_error(
            err,
            WP_ERR_PROFILE_DEPENDENCY,
            "No supported Chromium browser executable found (set WP_BROWSER_BIN to override)"
        );
    }

    uint16_t port = pick_free_loopback_port();
    if (port == 0) {
        return set_error(err, WP_ERR_PROFILE, "Failed to allocate loopback debugging port");
    }

    std::error_code ec;
    fs::path tmp_dir =
        fs::temp_directory_path(ec) / ("wp_login_" + std::to_string(port));
    fs::create_directories(tmp_dir, ec);

    std::string port_arg = "--remote-debugging-port=" + std::to_string(port);
    std::string data_dir_arg = "--user-data-dir=" + tmp_dir.string();
    std::string prof_arg = (profile_id.data && profile_id.len > 0)
                               ? ("--profile-directory=" +
                                  std::string(profile_id.data, profile_id.len))
                               : std::string();
    std::string target_url(pol.origin.data ? pol.origin.data : "https://chatgpt.com", pol.origin.len);
    std::string cdp_url = "http://127.0.0.1:" + std::to_string(port);
    std::string_view req_cookie(
        pol.required_cookie.data ? pol.required_cookie.data : "", pol.required_cookie.len
    );

#if !defined(_WIN32)
    pid_t pid = ::fork();
    if (pid < 0) {
        fs::remove_all(tmp_dir, ec);
        return set_error(err, WP_ERR_PROFILE, "Failed to fork browser login process");
    }
    if (pid == 0) {
        std::vector<std::string> args = {
            exe,
            port_arg,
            data_dir_arg,
            "--no-first-run",
            "--no-default-browser-check",
        };
        if (!prof_arg.empty()) args.push_back(prof_arg);
        if (headless != 0) args.emplace_back("--headless=new");
        args.push_back(target_url);

        std::vector<char *> argv;
        argv.reserve(args.size() + 1);
        for (auto &a : args) argv.push_back(a.data());
        argv.push_back(nullptr);
        ::execvp(exe.c_str(), argv.data());
        ::_exit(127);
    }

    auto cleanup_child = [&]() {
        ::kill(pid, SIGTERM);
        for (int i = 0; i < 10; ++i) {
            int st = 0;
            if (::waitpid(pid, &st, WNOHANG) != 0) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        ::kill(pid, SIGKILL);
        int st = 0;
        ::waitpid(pid, &st, 0);
        fs::remove_all(tmp_dir, ec);
    };
#else
    std::string cmd = "\"" + exe + "\" " + port_arg + " \"" + data_dir_arg +
                      "\" --no-first-run --no-default-browser-check";
    if (!prof_arg.empty()) cmd += " \"" + prof_arg + "\"";
    if (headless != 0) cmd += " --headless=new";
    cmd += " \"" + target_url + "\"";

    STARTUPINFOA si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessA(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
        fs::remove_all(tmp_dir, ec);
        return set_error(err, WP_ERR_PROFILE, "Failed to launch browser login process");
    }
    auto cleanup_child = [&]() {
        TerminateProcess(pi.hProcess, 0);
        WaitForSingleObject(pi.hProcess, 2000);
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
        fs::remove_all(tmp_dir, ec);
    };
#endif

    const uint32_t budget_ms = timeout_ms > 0 ? timeout_ms : 120000u;
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(budget_ms);

    while (std::chrono::steady_clock::now() < deadline) {
        if (cancel_token && wp_cancel_token_is_cancelled(cancel_token) != 0) {
            cleanup_child();
            return set_error(err, WP_ERR_CANCELLED, "Browser interactive login cancelled");
        }
#if !defined(_WIN32)
        int st = 0;
        if (::waitpid(pid, &st, WNOHANG) == pid) {
            fs::remove_all(tmp_dir, ec);
            return set_error(
                err, WP_ERR_PROFILE, "Browser closed before authentication cookies were obtained"
            );
        }
#else
        if (WaitForSingleObject(pi.hProcess, 0) == WAIT_OBJECT_0) {
            CloseHandle(pi.hProcess);
            CloseHandle(pi.hThread);
            fs::remove_all(tmp_dir, ec);
            return set_error(
                err, WP_ERR_PROFILE, "Browser closed before authentication cookies were obtained"
            );
        }
#endif
        wp_browser_cookie_list_t polled{};
        wp_error_t lerr{};
        wp_error_init(&lerr);
        wp_status_t crc = wp_browser_cdp_extract_cookies(
            runtime,
            provider,
            wp_str_view_t{cdp_url.data(), cdp_url.size()},
            500,
            cancel_token,
            allocator,
            &polled,
            &lerr
        );
        wp_error_reset(&lerr);
        if (crc == WP_OK && cookie_list_has_required(polled, req_cookie)) {
            *out_cookies = polled;
            cleanup_child();
            return WP_OK;
        }
        wp_browser_cookie_list_free(&polled);
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
    }

    cleanup_child();
    return set_error(
        err, WP_ERR_PROFILE_TIMEOUT, "Timed out waiting for interactive browser login cookies"
    );
}

namespace {

wp_status_t create_account_from_cookies(
    struct wp_runtime *runtime,
    wp_provider_type_t provider,
    wp_browser_cookie_list_t *cookies,
    struct wp_account **out_account,
    wp_error_t *err
) {
    std::vector<wp_kv_t> kvs;
    kvs.reserve(cookies->count);
    for (size_t i = 0; i < cookies->count; ++i) {
        if (cookies->items[i].name.len == 0 || cookies->items[i].value.len == 0) continue;
        kvs.push_back(wp_kv_t{
            wp_str_view_t{cookies->items[i].name.data, cookies->items[i].name.len},
            wp_str_view_t{cookies->items[i].value.data, cookies->items[i].value.len},
        });
    }
    wp_account_options_t acc_opts{};
    wp_account_options_init(&acc_opts);
    acc_opts.provider = provider;
    acc_opts.cookies = wp_kv_list_t{kvs.empty() ? nullptr : kvs.data(), kvs.size()};
    wp_status_t st = wp_account_create(runtime, &acc_opts, out_account, err);
    wp_browser_cookie_list_free(cookies);
    return st;
}

}  // namespace

wp_status_t wp_browser_account_from_browser(
    struct wp_runtime *runtime,
    wp_provider_type_t provider,
    wp_str_view_t browser_selector,
    wp_str_view_t profile_id,
    const wp_allocator_t *allocator,
    struct wp_account **out_account,
    wp_error_t *err
) {
    if (!runtime || !out_account) {
        return set_error(err, WP_ERR_INVALID_ARG, "runtime and out_account must not be null");
    }
    *out_account = nullptr;
    wp_browser_cookie_list_t cookies{};
    wp_status_t st = wp_browser_extract_cookies(
        provider, browser_selector, profile_id, allocator, &cookies, err
    );
    if (st != WP_OK) return st;
    return create_account_from_cookies(runtime, provider, &cookies, out_account, err);
}

wp_status_t wp_browser_account_from_cdp(
    struct wp_runtime *runtime,
    wp_provider_type_t provider,
    wp_str_view_t cdp_http_url,
    uint32_t timeout_ms,
    struct wp_cancel_token *cancel_token,
    const wp_allocator_t *allocator,
    struct wp_account **out_account,
    wp_error_t *err
) {
    if (!runtime || !out_account) {
        return set_error(err, WP_ERR_INVALID_ARG, "runtime and out_account must not be null");
    }
    *out_account = nullptr;
    wp_browser_cookie_list_t cookies{};
    wp_status_t st = wp_browser_cdp_extract_cookies(
        runtime, provider, cdp_http_url, timeout_ms, cancel_token, allocator, &cookies, err
    );
    if (st != WP_OK) return st;
    return create_account_from_cookies(runtime, provider, &cookies, out_account, err);
}

wp_status_t wp_browser_account_from_login(
    struct wp_runtime *runtime,
    wp_provider_type_t provider,
    wp_str_view_t browser_selector,
    wp_str_view_t profile_id,
    uint32_t timeout_ms,
    int headless,
    struct wp_cancel_token *cancel_token,
    const wp_allocator_t *allocator,
    struct wp_account **out_account,
    wp_error_t *err
) {
    if (!runtime || !out_account) {
        return set_error(err, WP_ERR_INVALID_ARG, "runtime and out_account must not be null");
    }
    *out_account = nullptr;
    wp_browser_cookie_list_t cookies{};
    wp_status_t st = wp_browser_login_interactive(
        runtime,
        provider,
        browser_selector,
        profile_id,
        timeout_ms,
        headless,
        cancel_token,
        allocator,
        &cookies,
        err
    );
    if (st != WP_OK) return st;
    return create_account_from_cookies(runtime, provider, &cookies, out_account, err);
}

void wp_browser_profile_list_free(wp_browser_profile_list_t *list) {
    if (!list || !list->items) return;
    for (size_t i = 0; i < list->count; ++i) {
        wp_owned_str_free(&list->items[i].family);
        wp_owned_str_free(&list->items[i].browser);
        wp_owned_str_free(&list->items[i].id);
        wp_owned_str_free(&list->items[i].name);
        wp_owned_str_free(&list->items[i].cookies_path);
        wp_owned_str_free(&list->items[i].key_file_path);
    }
    if (list->free_fn_) list->free_fn_(list->alloc_ctx_, list->items);
    else std::free(list->items);
    list->items = nullptr;
    list->count = 0;
}

void wp_browser_cookie_list_free(wp_browser_cookie_list_t *list) {
    if (!list || !list->items) return;
    for (size_t i = 0; i < list->count; ++i) {
        wp_owned_str_free(&list->items[i].name);
        wp_owned_str_free(&list->items[i].value);
        wp_owned_str_free(&list->items[i].domain);
        wp_owned_str_free(&list->items[i].path);
    }
    if (list->free_fn_) list->free_fn_(list->alloc_ctx_, list->items);
    else std::free(list->items);
    list->items = nullptr;
    list->count = 0;
}

}  // extern "C"
