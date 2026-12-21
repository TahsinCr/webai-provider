#ifndef WP_LIVE_COMMON_JOURNAL_HPP
#define WP_LIVE_COMMON_JOURNAL_HPP

#include <filesystem>
#include <string>
#include <vector>

namespace wp::live {

struct CleanupEntry {
    std::string kind;   // "chat" | "project"
    std::string id;     // remote ID
    std::string marker; // unique wp-live-... run marker
};

class CleanupJournal {
public:
    CleanupJournal(std::filesystem::path dir, std::string provider);

    bool load(std::string &err);
    [[nodiscard]] bool has_pending() const noexcept { return !entries_.empty(); }
    [[nodiscard]] const std::vector<CleanupEntry> &entries() const noexcept { return entries_; }
    [[nodiscard]] const std::filesystem::path &path() const noexcept { return file_; }

    bool record(const std::string &kind, const std::string &id, const std::string &marker, std::string &err);
    bool remove(const std::string &kind, const std::string &id, std::string &err);
    bool save(std::string &err) const;

private:
    std::filesystem::path dir_;
    std::string provider_;
    std::filesystem::path file_;
    std::vector<CleanupEntry> entries_;
};

}  // namespace wp::live

#endif  // WP_LIVE_COMMON_JOURNAL_HPP
