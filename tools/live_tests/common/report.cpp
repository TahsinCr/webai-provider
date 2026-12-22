#include "report.hpp"

#include <cstdio>

#include "fs_util.hpp"
#include "json/json.hpp"

namespace wp::live {

namespace {

std::string sanitize_note(std::string_view input) {
    std::string out;
    out.reserve(std::min<size_t>(input.size(), 160));
    for (char c : input) {
        if (out.size() >= 157) {
            out += "...";
            break;
        }
        out.push_back((c == '\n' || c == '\r') ? ' ' : c);
    }
    return out;
}

ProviderSummary &ensure_summary(std::vector<ProviderSummary> &list, const std::string &provider) {
    for (auto &s : list) {
        if (s.provider == provider) return s;
    }
    list.push_back(ProviderSummary{provider});
    return list.back();
}

}  // namespace

void LiveReport::push(ScenarioResult rec) {
    rec.note = sanitize_note(rec.note);
    std::lock_guard<std::mutex> lock(mu_);
    auto &sum = ensure_summary(summaries_, rec.provider);
    switch (rec.status) {
        case ResultStatus::Passed: ++sum.passed; break;
        case ResultStatus::Partial: ++sum.partial; break;
        case ResultStatus::Skipped: ++sum.skipped; break;
        case ResultStatus::Unsupported: ++sum.unsupported; break;
        case ResultStatus::RateLimited: ++sum.rate_limited; break;
        case ResultStatus::Failed: ++sum.failed; break;
    }
    if (!rec.note.empty()) {
        std::printf(
            "[%s] %-6s %-8s %-10s %-30s (%llu ms) (%s)\n",
            result_status_tag(rec.status),
            rec.stage.c_str(),
            rec.binding.c_str(),
            rec.provider.c_str(),
            rec.name.c_str(),
            static_cast<unsigned long long>(rec.elapsed_ms),
            rec.note.c_str()
        );
    } else {
        std::printf(
            "[%s] %-6s %-8s %-10s %-30s (%llu ms)\n",
            result_status_tag(rec.status),
            rec.stage.c_str(),
            rec.binding.c_str(),
            rec.provider.c_str(),
            rec.name.c_str(),
            static_cast<unsigned long long>(rec.elapsed_ms)
        );
    }
    std::fflush(stdout);
    results_.push_back(std::move(rec));
}

void LiveReport::set_provider_tape(
    const std::string &provider, uint64_t records, uint64_t bytes, size_t cleanup_left
) {
    std::lock_guard<std::mutex> lock(mu_);
    auto &sum = ensure_summary(summaries_, provider);
    sum.tape_records = records;
    sum.tape_bytes = bytes;
    sum.cleanup_remaining = cleanup_left;
}

size_t LiveReport::total_failed() const noexcept {
    std::lock_guard<std::mutex> lock(mu_);
    size_t n = 0;
    for (const auto &s : summaries_) n += s.failed;
    return n;
}

size_t LiveReport::total_cleanup_remaining() const noexcept {
    std::lock_guard<std::mutex> lock(mu_);
    size_t n = 0;
    for (const auto &s : summaries_) n += s.cleanup_remaining;
    return n;
}

void LiveReport::print_summary() const {
    std::lock_guard<std::mutex> lock(mu_);
    std::printf("\n=== Stage 1: Native C++ Live Provider Truth ===\n");
    for (const auto &s : summaries_) {
        std::printf(
            "  %-8s : passed=%zu partial=%zu skipped=%zu unsupported=%zu rate_limited=%zu failed=%zu cleanup_remaining=%zu  (tape: %llu ops, %.1f KB)\n",
            s.provider.c_str(),
            s.passed,
            s.partial,
            s.skipped,
            s.unsupported,
            s.rate_limited,
            s.failed,
            s.cleanup_remaining,
            static_cast<unsigned long long>(s.tape_records),
            static_cast<double>(s.tape_bytes) / 1024.0
        );
    }
}

bool LiveReport::write_json(
    const std::filesystem::path &path, const std::string &run_id, std::string &err
) const {
    std::lock_guard<std::mutex> lock(mu_);
    wp::core::json::JsonBuilder jb;
    auto *root = jb.make_root_obj();
    jb.obj_add_i64(root, "version", 1);
    jb.obj_add_str(root, "run_id", run_id);

    auto *sums = jb.new_arr();
    for (const auto &s : summaries_) {
        auto *o = jb.new_obj();
        jb.obj_add_str(o, "provider", s.provider);
        jb.obj_add_i64(o, "passed", static_cast<int64_t>(s.passed));
        jb.obj_add_i64(o, "partial", static_cast<int64_t>(s.partial));
        jb.obj_add_i64(o, "skipped", static_cast<int64_t>(s.skipped));
        jb.obj_add_i64(o, "unsupported", static_cast<int64_t>(s.unsupported));
        jb.obj_add_i64(o, "rate_limited", static_cast<int64_t>(s.rate_limited));
        jb.obj_add_i64(o, "failed", static_cast<int64_t>(s.failed));
        jb.obj_add_i64(o, "cleanup_remaining", static_cast<int64_t>(s.cleanup_remaining));
        jb.obj_add_i64(o, "tape_records", static_cast<int64_t>(s.tape_records));
        jb.obj_add_i64(o, "tape_bytes", static_cast<int64_t>(s.tape_bytes));
        jb.arr_append(sums, o);
    }
    jb.obj_add_val(root, "summaries", sums);

    auto *checks = jb.new_arr();
    for (const auto &r : results_) {
        auto *o = jb.new_obj();
        jb.obj_add_str(o, "stage", r.stage);
        jb.obj_add_str(o, "binding", r.binding);
        jb.obj_add_str(o, "api_mode", r.api_mode);
        jb.obj_add_str(o, "provider", r.provider);
        jb.obj_add_str(o, "scenario", r.scenario);
        jb.obj_add_str(o, "name", r.name);
        jb.obj_add_str(o, "status", result_status_str(r.status));
        jb.obj_add_i64(o, "elapsed_ms", static_cast<int64_t>(r.elapsed_ms));
        if (!r.note.empty()) jb.obj_add_str(o, "note", r.note);
        jb.arr_append(checks, o);
    }
    jb.obj_add_val(root, "checks", checks);

    auto dumped = jb.dump();
    if (!dumped.has_value()) {
        err = "Failed to serialize live report JSON";
        return false;
    }
    return write_private_file_atomic(path, *dumped + "\n", err);
}

}  // namespace wp::live
