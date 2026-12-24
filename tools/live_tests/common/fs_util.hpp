#ifndef WP_LIVE_COMMON_FS_UTIL_HPP
#define WP_LIVE_COMMON_FS_UTIL_HPP

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>

#ifdef _WIN32
#  include <fcntl.h>
#  include <io.h>
#  include <sys/stat.h>
#else
#  include <fcntl.h>
#  include <sys/stat.h>
#  include <sys/wait.h>
#  include <unistd.h>
#endif

namespace wp::live {

inline bool is_symlink_path(const std::filesystem::path &p) {
    std::error_code ec;
    auto st = std::filesystem::symlink_status(p, ec);
    return !ec && std::filesystem::is_symlink(st);
}

inline bool ensure_private_dir(const std::filesystem::path &dir, std::string &err) {
    if (is_symlink_path(dir)) {
        err = "Private directory must not be a symlink: " + dir.string();
        return false;
    }
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (ec) {
        err = "Cannot create directory " + dir.string() + ": " + ec.message();
        return false;
    }
#ifndef _WIN32
    if (::chmod(dir.c_str(), 0700) != 0) {
        err = "Cannot set mode 0700 on " + dir.string();
        return false;
    }
#endif
    return true;
}

inline bool check_private_dir(const std::filesystem::path &dir, std::string &err) {
    if (is_symlink_path(dir)) {
        err = "Private directory must not be a symlink: " + dir.string();
        return false;
    }
#ifdef _WIN32
    if (!std::filesystem::is_directory(dir)) {
        err = "Private directory missing: " + dir.string();
        return false;
    }
#else
    struct stat st{};
    if (::lstat(dir.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) {
        err = "Private directory missing: " + dir.string();
        return false;
    }
    if (st.st_uid != ::geteuid() || (st.st_mode & 0777) != 0700) {
        err = "Private directory must be owned by you with mode 0700: " + dir.string();
        return false;
    }
#endif
    return true;
}

inline bool check_private_file(const std::filesystem::path &path, std::string &err) {
    if (is_symlink_path(path)) {
        err = "Private file must not be a symlink: " + path.string();
        return false;
    }
#ifdef _WIN32
    if (!std::filesystem::is_regular_file(path)) {
        err = "Private file missing: " + path.string();
        return false;
    }
#else
    struct stat st{};
    if (::lstat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) {
        err = "Private file missing: " + path.string();
        return false;
    }
    if (st.st_uid != ::geteuid() || (st.st_mode & 0777) != 0600) {
        err = "Private file must be owned by you with mode 0600: " + path.string();
        return false;
    }
#endif
    return true;
}

inline bool write_private_file_atomic(
    const std::filesystem::path &path, std::string_view content, std::string &err
) {
    if (path.has_parent_path()) {
        if (!ensure_private_dir(path.parent_path(), err)) return false;
    }
    if (is_symlink_path(path)) {
        err = "Refusing to overwrite symlink: " + path.string();
        return false;
    }
    auto tmp = path;
    tmp += ".tmp";
#ifdef _WIN32
    int fd = _open(tmp.string().c_str(), _O_CREAT | _O_TRUNC | _O_WRONLY | _O_BINARY, _S_IREAD | _S_IWRITE);
    if (fd < 0) {
        err = "Failed to open temp file for writing: " + tmp.string();
        return false;
    }
    size_t off = 0;
    while (off < content.size()) {
        int w = _write(fd, content.data() + off, static_cast<unsigned int>(content.size() - off));
        if (w <= 0) {
            _close(fd);
            std::error_code ec;
            std::filesystem::remove(tmp, ec);
            err = "Write failed for " + path.string();
            return false;
        }
        off += static_cast<size_t>(w);
    }
    _close(fd);
#else
    int fd = ::open(tmp.c_str(), O_CREAT | O_TRUNC | O_WRONLY | O_CLOEXEC, 0600);
    if (fd < 0) {
        err = "Failed to open temp file for writing: " + tmp.string();
        return false;
    }
    (void)::fchmod(fd, 0600);
    size_t off = 0;
    while (off < content.size()) {
        ssize_t w = ::write(fd, content.data() + off, content.size() - off);
        if (w <= 0) {
            ::close(fd);
            std::error_code ec;
            std::filesystem::remove(tmp, ec);
            err = "Write failed for " + path.string();
            return false;
        }
        off += static_cast<size_t>(w);
    }
    (void)::fsync(fd);
    ::close(fd);
#endif
    std::error_code ec;
    std::filesystem::rename(tmp, path, ec);
    if (ec) {
        std::filesystem::remove(tmp, ec);
        err = "Atomic rename failed for " + path.string() + ": " + ec.message();
        return false;
    }
    return true;
}

inline bool read_file_text(const std::filesystem::path &path, std::string &out, std::string &err) {
    std::ifstream in(path, std::ios::binary);
    if (!in.is_open()) {
        err = "Cannot open file: " + path.string();
        return false;
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    out = ss.str();
    return true;
}

inline bool require_git_ignored(
    const std::filesystem::path &repo_root, const std::filesystem::path &path, std::string &err
) {
    std::error_code ec;
    auto rel = std::filesystem::relative(path, repo_root, ec);
    if (ec || rel.empty() || rel.string().rfind("..", 0) == 0) {
        err = "Credential file must reside inside the repository root";
        return false;
    }
#ifdef _WIN32
    return true;
#else
    pid_t pid = ::fork();
    if (pid < 0) {
        err = "fork() failed for git check-ignore";
        return false;
    }
    if (pid == 0) {
        int devnull = ::open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            ::dup2(devnull, STDOUT_FILENO);
            ::dup2(devnull, STDERR_FILENO);
            ::close(devnull);
        }
        if (::chdir(repo_root.c_str()) != 0) ::_exit(127);
        std::string rel_s = rel.string();
        char *const args[] = {
            const_cast<char *>("git"),
            const_cast<char *>("check-ignore"),
            const_cast<char *>("--quiet"),
            const_cast<char *>("--"),
            rel_s.data(),
            nullptr,
        };
        ::execvp("git", args);
        ::_exit(127);
    }
    int status = 0;
    ::waitpid(pid, &status, 0);
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        err = "Safety block: " + rel.string() + " is NOT ignored by Git!";
        return false;
    }
    return true;
#endif
}

inline std::string make_run_id() {
    auto now = std::chrono::system_clock::now().time_since_epoch();
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%llx", static_cast<unsigned long long>(ms));
    return std::string("wp-live-") + buf;
}

inline std::string base64_decode(std::string_view input) {
    static const int8_t kDec[256] = {
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,62,-1,-1,-1,63,
        52,53,54,55,56,57,58,59,60,61,-1,-1,-1,-2,-1,-1,
        -1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9,10,11,12,13,14,
        15,16,17,18,19,20,21,22,23,24,25,-1,-1,-1,-1,-1,
        -1,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40,
        41,42,43,44,45,46,47,48,49,50,51,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
    };
    std::string out;
    out.reserve((input.size() * 3) / 4);
    uint32_t buf = 0;
    int bits = 0;
    for (unsigned char c : input) {
        int8_t v = kDec[c];
        if (v == -2) break;
        if (v < 0) continue;
        buf = (buf << 6) | static_cast<uint32_t>(v);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<char>((buf >> bits) & 0xff));
        }
    }
    return out;
}

inline std::filesystem::path find_repo_root() {
    auto cwd = std::filesystem::current_path();
    if (std::filesystem::is_regular_file(cwd / "CMakeLists.txt") &&
        std::filesystem::is_directory(cwd / "src/providers")) {
        return cwd;
    }
#ifdef WP_REPO_ROOT
    return std::filesystem::path(WP_REPO_ROOT);
#else
    return cwd;
#endif
}

}  // namespace wp::live

#endif  // WP_LIVE_COMMON_FS_UTIL_HPP
