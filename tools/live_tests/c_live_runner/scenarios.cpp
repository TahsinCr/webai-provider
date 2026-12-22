#include "scenarios.hpp"

#include <chrono>
#include <cstring>
#include <fstream>
#include <sstream>
#include <thread>

#include "../common/fs_util.hpp"
#include "json/json.hpp"
#include "transport/tap_recorder.hpp"
#include "webaiprovider/webaiprovider.h"

namespace wp::live {

namespace {

wp_str_view_t sv(std::string_view s) noexcept {
    return wp_str_view_t{s.data(), s.size()};
}

std::string owned_to_str(wp_owned_str_t &s) {
    std::string out(s.data ? s.data : "", s.len);
    wp_owned_str_free(&s);
    return out;
}

uint64_t elapsed_ms(std::chrono::steady_clock::time_point t0) {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0
        )
        .count()
    );
}

ResultStatus classify_status(wp_status_t rc) noexcept {
    if (rc == WP_OK) return ResultStatus::Passed;
    if (rc == WP_ERR_RATE_LIMITED) return ResultStatus::RateLimited;
    if (rc == WP_ERR_UNSUPPORTED_OPERATION || rc == WP_ERR_FEATURE_UNAVAILABLE) {
        return ResultStatus::Unsupported;
    }
    return ResultStatus::Failed;
}

std::string extract_err_note(wp_status_t rc, wp_error_t &err) {
    std::string out;
    if (err.http_status > 0) out += "HTTP " + std::to_string(err.http_status) + " ";
    if (err.message != nullptr && err.message[0] != '\0') out += err.message;
    else out += "status=" + std::to_string(static_cast<int>(rc));
    wp_error_reset(&err);
    return out;
}

bool wants_scenario(const LiveRunnerOptions &opts, const std::string &name) {
    if (opts.scenarios.empty()) return true;
    for (const auto &s : opts.scenarios) {
        if (s == name) return true;
    }
    return false;
}

std::string extract_chat_id(const std::string &raw) {
    auto doc = wp::core::json::JsonDoc::parse(raw, nullptr);
    if (!doc.has_value() || !yyjson_is_obj(doc->root())) return {};
    for (const char *key : {"id", "chat_id", "conversation_id"}) {
        if (auto s = wp::core::json::JsonDoc::as_str(yyjson_obj_get(doc->root(), key))) {
            if (!s->empty()) return std::string(*s);
        }
    }
    return {};
}

std::string extract_project_id(const std::string &raw) {
    auto doc = wp::core::json::JsonDoc::parse(raw, nullptr);
    if (!doc.has_value()) return {};
    yyjson_val *r = doc->root();
    if (auto s = wp::core::json::JsonDoc::as_str(yyjson_obj_get(r, "id"))) return std::string(*s);
    if (auto s = wp::core::json::JsonDoc::as_str(yyjson_obj_get(r, "uuid"))) return std::string(*s);
    if (auto s = wp::core::json::JsonDoc::as_str(yyjson_obj_get(r, "workspaceId"))) return std::string(*s);
    yyjson_val *gizmo = yyjson_obj_get(r, "gizmo");
    if (yyjson_is_obj(gizmo)) {
        if (auto s = wp::core::json::JsonDoc::as_str(yyjson_obj_get(gizmo, "id"))) return std::string(*s);
    }
    return {};
}

std::string extract_attachment_id(const std::string &raw) {
    auto doc = wp::core::json::JsonDoc::parse(raw, nullptr);
    if (!doc.has_value()) return {};
    yyjson_val *r = doc->root();
    for (const char *k : {"id", "uuid", "file_id", "assetId", "file_uuid", "file_metadata_id"}) {
        if (auto s = wp::core::json::JsonDoc::as_str(yyjson_obj_get(r, k))) {
            if (!s->empty()) return std::string(*s);
        }
    }
    return {};
}

size_t count_attachments(const std::string &raw, std::string &first_id) {
    auto doc = wp::core::json::JsonDoc::parse(raw, nullptr);
    if (!doc.has_value()) return 0;
    yyjson_val *r = doc->root();
    yyjson_val *arr = nullptr;
    for (const char *k : {"files", "docs", "items"}) {
        yyjson_val *cand = yyjson_obj_get(r, k);
        if (yyjson_is_arr(cand) && yyjson_arr_size(cand) > 0) {
            arr = cand;
            break;
        }
    }
    if (!arr && yyjson_is_arr(r)) arr = r;
    if (!arr) return 0;
    size_t idx = 0, max = 0, count = 0;
    yyjson_val *el = nullptr;
    yyjson_arr_foreach(arr, idx, max, el) {
        if (!yyjson_is_obj(el)) continue;
        ++count;
        if (first_id.empty()) {
            for (const char *k : {"id", "uuid", "file_id", "assetId"}) {
                if (auto s = wp::core::json::JsonDoc::as_str(yyjson_obj_get(el, k))) {
                    if (!s->empty()) {
                        first_id.assign(*s);
                        break;
                    }
                }
            }
        }
    }
    return count;
}

std::vector<uint8_t> read_binary_file(const std::filesystem::path &path) {
    std::ifstream in(path, std::ios::binary);
    if (!in.is_open()) return {};
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(in), {});
}

struct StreamCapture {
    std::string chat_id;
    std::string last_message_id;
    std::string text;
    size_t deltas = 0;
    bool got_terminal = false;
    bool got_error = false;
    std::string error_msg;
};

int on_stream_event(const wp_stream_event_t *ev, void *ud) {
    auto *cap = static_cast<StreamCapture *>(ud);
    if (ev->kind == WP_EVENT_OUTPUT_DELTA || ev->kind == WP_EVENT_THINKING_DELTA) {
        ++cap->deltas;
        if (ev->text.data && ev->text.len > 0 && ev->kind == WP_EVENT_OUTPUT_DELTA) {
            cap->text.append(ev->text.data, ev->text.len);
        }
    } else if (ev->kind == WP_EVENT_GENERATION_END || ev->kind == WP_EVENT_STATUS_TERMINAL) {
        cap->got_terminal = true;
    }
    if (ev->metadata_json.data && ev->metadata_json.len > 0) {
        auto doc = wp::core::json::JsonDoc::parse(
            std::string_view(ev->metadata_json.data, ev->metadata_json.len), nullptr
        );
        if (doc.has_value() && doc->root()) {
            if (cap->chat_id.empty()) {
                if (auto cid = wp::core::json::JsonDoc::as_str(yyjson_obj_get(doc->root(), "conversation_id"))) {
                    if (!cid->empty()) cap->chat_id.assign(*cid);
                } else if (auto cid2 = wp::core::json::JsonDoc::as_str(yyjson_obj_get(doc->root(), "chat_id"))) {
                    if (!cid2->empty()) cap->chat_id.assign(*cid2);
                }
            }
            if (auto mid = wp::core::json::JsonDoc::as_str(yyjson_obj_get(doc->root(), "message_id"))) {
                if (!mid->empty()) cap->last_message_id.assign(*mid);
            }
        }
    }
    return 0;
}

void on_audio_event(const wp_transcription_event_t *ev, void *ud) {
    auto *count = static_cast<size_t *>(ud);
    if (ev != nullptr) ++(*count);
}

wp_client_t *create_and_open_client(
    wp_runtime_t *rt, const LiveAccount &acc, wp_account_t **out_acc, wp_error_t *err
) {
    std::vector<wp_kv_t> kvs;
    kvs.reserve(acc.cookies.size());
    for (const auto &[k, v] : acc.cookies) {
        kvs.push_back(wp_kv_t{sv(k), sv(v)});
    }
    wp_account_options_t aopts{};
    wp_account_options_init(&aopts);
    aopts.provider = acc.provider_type();
    aopts.id = sv(acc.alias);
    aopts.name = sv(acc.alias);
    aopts.cookies = wp_kv_list_t{kvs.data(), kvs.size()};
    aopts.is_active = 1;
    if (wp_account_create(rt, &aopts, out_acc, err) != WP_OK) return nullptr;

    wp_client_options_t copts{};
    wp_client_options_init(&copts);
    copts.transport.connect_timeout_ms = 20000;
    copts.transport.read_timeout_ms = 60000;
    wp_client_t *client = nullptr;
    if (wp_client_create(rt, *out_acc, &copts, &client, err) != WP_OK) {
        wp_account_destroy(*out_acc);
        *out_acc = nullptr;
        return nullptr;
    }
    if (wp_client_open(client, err) != WP_OK) {
        wp_client_destroy(client);
        wp_account_destroy(*out_acc);
        *out_acc = nullptr;
        return nullptr;
    }
    return client;
}

void recover_pending(
    wp_client_t *client,
    const std::string &provider,
    CleanupJournal &journal,
    PacingGate &gate,
    LiveReport &report
) {
    auto snapshot = journal.entries();
    for (const auto &entry : snapshot) {
        std::string gerr;
        if (!gate.tick("recover." + entry.kind, gerr)) {
            report.push({"live", "core", "sync", provider, "cleanup", "recover." + entry.kind, ResultStatus::Skipped, 0, gerr});
            continue;
        }
        auto t0 = std::chrono::steady_clock::now();
        wp_error_t werr{};
        wp_error_init(&werr);
        wp_status_t rc = WP_OK;
        wp_owned_str_t body{};
        if (entry.kind == "chat") {
            rc = wp_chats_get(client, sv(entry.id), &body, &werr);
            if (rc == WP_OK) {
                std::string raw = owned_to_str(body);
                if (!entry.marker.empty() && raw.find(entry.marker) == std::string::npos) {
                    report.push({"live", "core", "sync", provider, "cleanup", "recover.chat", ResultStatus::Failed, elapsed_ms(t0), "Marker mismatch; refusing to delete"});
                    continue;
                }
                wp_error_reset(&werr);
                rc = wp_chats_delete(client, sv(entry.id), &werr);
            } else if (rc == WP_ERR_REMOTE_NOT_FOUND) {
                wp_error_reset(&werr);
                rc = WP_OK;
            }
        } else if (entry.kind == "project") {
            rc = wp_projects_get(client, sv(entry.id), &body, &werr);
            if (rc == WP_OK) {
                std::string raw = owned_to_str(body);
                if (!entry.marker.empty() && raw.find(entry.marker) == std::string::npos) {
                    report.push({"live", "core", "sync", provider, "cleanup", "recover.project", ResultStatus::Failed, elapsed_ms(t0), "Marker mismatch; refusing to delete"});
                    continue;
                }
                wp_error_reset(&werr);
                rc = wp_projects_delete(client, sv(entry.id), &werr);
            } else if (rc == WP_ERR_REMOTE_NOT_FOUND) {
                wp_error_reset(&werr);
                rc = WP_OK;
            }
        }
        if (rc == WP_OK) {
            std::string jerr;
            (void)journal.remove(entry.kind, entry.id, jerr);
            report.push({"live", "core", "sync", provider, "cleanup", "recover." + entry.kind, ResultStatus::Passed, elapsed_ms(t0), "deleted"});
        } else {
            report.push({"live", "core", "sync", provider, "cleanup", "recover." + entry.kind, classify_status(rc), elapsed_ms(t0), extract_err_note(rc, werr)});
        }
    }
}

}  // namespace

ProviderRunOutcome run_provider_live(
    const std::string &provider,
    const LiveRunnerOptions &opts,
    CredentialStore &creds,
    LiveReport &report,
    std::atomic<bool> &interrupted
) {
    ProviderRunOutcome outcome;
    CleanupJournal journal(opts.journal_dir, provider);
    std::string jerr;
    if (!journal.load(jerr)) {
        report.push({"live", "core", "sync", provider, "cleanup", "journal.load", ResultStatus::Failed, 0, jerr});
        outcome.had_failure = true;
        return outcome;
    }
    if (!opts.recover_only && journal.has_pending()) {
        report.push({
            "live", "core", "sync", provider, "cleanup", "journal.blocked",
            ResultStatus::Skipped, 0,
            "Pending cleanup entries exist; run --recover --provider " + provider
        });
        outcome.blocked_by_journal = true;
        outcome.cleanup_remaining = journal.entries().size();
        return outcome;
    }

    LiveAccount acc;
    std::string cerr;
    if (!creds.select_for_provider(provider, opts.account_alias, true, opts.browser_name, acc, cerr)) {
        report.push({"live", "core", "sync", provider, "sessions", "credentials", ResultStatus::Skipped, 0, cerr});
        return outcome;
    }

    wp_runtime_options_t ropts{};
    wp_runtime_options_init(&ropts);
    wp_runtime_t *rt = nullptr;
    wp_error_t werr{};
    wp_error_init(&werr);
    if (wp_runtime_create(&ropts, &rt, &werr) != WP_OK) {
        report.push({"live", "core", "sync", provider, "sessions", "runtime.create", ResultStatus::Failed, 0, extract_err_note(WP_ERR_INVALID_STATE, werr)});
        outcome.had_failure = true;
        return outcome;
    }

    // Install VCR tap recorder to a staging path so a failed run never overwrites a good tape.
    std::filesystem::path tape_path;
    std::filesystem::path tape_tmp_path;
    std::unique_ptr<wp::core::transport::TapRecorder> recorder;
    if (opts.record_tapes && !opts.recover_only) {
        tape_path = opts.recordings_dir / (provider + ".tape.jsonl");
        tape_tmp_path = opts.recordings_dir / (provider + ".tape.jsonl.tmp");
        recorder = std::make_unique<wp::core::transport::TapRecorder>(tape_tmp_path.string());
    }
    wp::core::transport::TapRecorderScope rec_scope(recorder.get());

    PacingGate gate(opts.min_interval_ms, opts.max_actions, &interrupted);
    std::string run_id = make_run_id();

    auto t_open = std::chrono::steady_clock::now();
    wp_account_t *wp_acc = nullptr;
    wp_client_t *client = create_and_open_client(rt, acc, &wp_acc, &werr);
    if (client == nullptr && acc.alias == "default-browser" &&
        (werr.status == WP_ERR_AUTH || werr.status == WP_ERR_ACCOUNT_PAUSED)) {
        LiveAccount fresh;
        std::string rerr;
        if (creds.refresh_default_browser(provider, opts.browser_name, fresh, rerr) &&
            fresh.cookies != acc.cookies) {
            wp_error_reset(&werr);
            acc = std::move(fresh);
            client = create_and_open_client(rt, acc, &wp_acc, &werr);
        }
    }
    if (client == nullptr) {
        wp_status_t st = werr.status != WP_OK ? werr.status : WP_ERR_AUTH;
        report.push({"live", "core", "sync", provider, "sessions", "client.open", classify_status(st), elapsed_ms(t_open), extract_err_note(st, werr)});
        outcome.had_failure = (classify_status(st) == ResultStatus::Failed);
        wp_runtime_destroy(rt);
        return outcome;
    }

    if (opts.recover_only) {
        recover_pending(client, provider, journal, gate, report);
        outcome.cleanup_remaining = journal.entries().size();
        wp_client_close(client, nullptr);
        wp_client_destroy(client);
        wp_account_destroy(wp_acc);
        wp_runtime_destroy(rt);
        report.set_provider_tape(provider, 0, 0, outcome.cleanup_remaining);
        return outcome;
    }

    wp_capability_mask_t caps = wp_client_capabilities(client);
    report.push({
        "live", "core", "sync", provider, "sessions", "client.open",
        ResultStatus::Passed, elapsed_ms(t_open),
        "caps_mask=" + std::to_string(caps)
    });

    auto has_cap = [client](wp_capability_t c) { return wp_client_has_capability(client, c) != 0; };

    // 1. Models
    std::string first_model_id;
    std::string first_model_effort;
    std::string alt_model_id;
    if (wants_scenario(opts, "models") && has_cap(WP_CAP_MODELS)) {
        wp::core::transport::TapScenarioScope sc("models");
        std::string gerr;
        if (gate.tick("models.list", gerr)) {
            auto t0 = std::chrono::steady_clock::now();
            wp_owned_str_t out{};
            wp_status_t rc = wp_models_list(client, 1, &out, &werr);
            if ((rc == WP_ERR_AUTH || rc == WP_ERR_ACCOUNT_PAUSED) &&
                acc.alias == "default-browser") {
                LiveAccount fresh;
                std::string rerr;
                if (creds.refresh_default_browser(provider, opts.browser_name, fresh, rerr) &&
                    fresh.cookies != acc.cookies) {
                    wp_error_reset(&werr);
                    wp_client_close(client, nullptr);
                    wp_client_destroy(client);
                    wp_account_destroy(wp_acc);
                    wp_acc = nullptr;
                    acc = std::move(fresh);
                    client = create_and_open_client(rt, acc, &wp_acc, &werr);
                    if (client != nullptr) {
                        caps = wp_client_capabilities(client);
                        out = wp_owned_str_t{};
                        rc = wp_models_list(client, 1, &out, &werr);
                    } else {
                        wp_status_t st = werr.status != WP_OK ? werr.status : WP_ERR_AUTH;
                        report.push({"live", "core", "sync", provider, "models", "models.list", classify_status(st), elapsed_ms(t0), extract_err_note(st, werr)});
                        outcome.had_failure = (classify_status(st) == ResultStatus::Failed);
                        wp_error_reset(&werr);
                        wp_runtime_destroy(rt);
                        return outcome;
                    }
                }
            }
            if (rc == WP_OK) {
                std::string raw = owned_to_str(out);
                auto doc = wp::core::json::JsonDoc::parse(raw, nullptr);
                size_t count = 0;
                if (doc.has_value()) {
                    yyjson_val *arr = yyjson_obj_get(doc->root(), "models");
                    if (!yyjson_is_arr(arr)) arr = yyjson_obj_get(doc->root(), "items");
                    if (yyjson_is_arr(arr)) {
                        count = yyjson_arr_size(arr);
                        size_t idx = 0, max = count;
                        yyjson_val *m = nullptr;
                        auto is_auto_model = [](std::string_view id, std::string_view name) {
                            auto has_auto = [](std::string_view s) {
                                std::string low;
                                low.reserve(s.size());
                                for (char ch : s) low.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
                                return low == "auto" || low.find("-auto") != std::string::npos ||
                                       low.find("auto ") != std::string::npos;
                            };
                            return has_auto(id) || has_auto(name);
                        };
                        std::string fallback_id;
                        bool first_is_auto = false;
                        yyjson_arr_foreach(arr, idx, max, m) {
                            if (!yyjson_is_obj(m)) continue;
                            auto id = wp::core::json::JsonDoc::as_str(yyjson_obj_get(m, "id"));
                            if (!id || id->empty()) continue;
                            auto name = wp::core::json::JsonDoc::as_str(yyjson_obj_get(m, "name")).value_or("");
                            auto title = wp::core::json::JsonDoc::as_str(yyjson_obj_get(m, "title")).value_or(name);
                            if (fallback_id.empty()) fallback_id.assign(*id);
                            if (id->find("-wm") != std::string_view::npos) continue;
                            // Skip dynamic "Auto" routers (e.g. Gemini Auto) to avoid unpredictable 40-60s thinking routes.
                            if (is_auto_model(*id, title)) {
                                if (first_model_id.empty()) {
                                    first_model_id.assign(*id);
                                    first_is_auto = true;
                                }
                                continue;
                            }
                            if (first_model_id.empty() || first_is_auto) {
                                first_model_id.assign(*id);
                                first_is_auto = false;
                                first_model_effort.clear();
                                yyjson_val *effs = yyjson_obj_get(m, "thinking_efforts");
                                if (!yyjson_is_arr(effs)) effs = yyjson_obj_get(m, "efforts");
                                if (yyjson_is_arr(effs)) {
                                    auto effort_rank = [](std::string_view eid) -> int {
                                        if (eid == "low") return 0;
                                        if (eid == "standard") return 1;
                                        if (eid == "minimal") return 2;
                                        if (eid == "none") return 3;
                                        return 10;
                                    };
                                    int best_rank = 999;
                                    size_t ei = 0, em = yyjson_arr_size(effs);
                                    yyjson_val *ev = nullptr;
                                    yyjson_arr_foreach(effs, ei, em, ev) {
                                        std::string_view eid;
                                        if (auto s = wp::core::json::JsonDoc::as_str(ev)) eid = *s;
                                        else if (yyjson_is_obj(ev)) {
                                            if (auto s = wp::core::json::JsonDoc::as_str(yyjson_obj_get(ev, "id"))) eid = *s;
                                        }
                                        if (eid.empty()) continue;
                                        int rk = effort_rank(eid);
                                        if (rk < best_rank) {
                                            best_rank = rk;
                                            first_model_effort.assign(eid);
                                        }
                                    }
                                }
                            } else if (alt_model_id.empty() && *id != first_model_id) {
                                alt_model_id.assign(*id);
                                break;
                            }
                        }
                        if (first_model_id.empty()) first_model_id = fallback_id;
                    }
                }
                std::string mnote = "count=" + std::to_string(count);
                if (!first_model_id.empty()) mnote += " model=" + first_model_id;
                if (!first_model_effort.empty()) mnote += " effort=" + first_model_effort;
                report.push({"live", "core", "sync", provider, "models", "models.list", ResultStatus::Passed, elapsed_ms(t0), mnote});
            } else {
                if (rc == WP_ERR_RATE_LIMITED) gate.backoff_on_rate_limit();
                report.push({"live", "core", "sync", provider, "models", "models.list", classify_status(rc), elapsed_ms(t0), extract_err_note(rc, werr)});
            }
        }
        if (opts.all_models && !alt_model_id.empty() && has_cap(WP_CAP_TEMPORARY) && gate.tick("models.execute_alt", gerr)) {
            auto t0 = std::chrono::steady_clock::now();
            std::string prompt = "Reply with exactly ALT_OK";
            wp_chat_send_options_t sopts{};
            wp_chat_send_options_init(&sopts);
            sopts.prompt = sv(prompt);
            sopts.model = sv(alt_model_id);
            sopts.temporary = 1;
            StreamCapture cap;
            wp_status_t rc = wp_chats_send_stream(client, &sopts, on_stream_event, &cap, nullptr, &werr);
            report.push({"live", "core", "sync", provider, "models", "models.execute_alt", classify_status(rc), elapsed_ms(t0), rc == WP_OK ? ("model=" + alt_model_id) : extract_err_note(rc, werr)});
        }
    }

    // 2. Chats list metadata
    if (wants_scenario(opts, "chats") && has_cap(WP_CAP_HISTORY)) {
        wp::core::transport::TapScenarioScope sc("chats");
        std::string gerr;
        if (gate.tick("chats.list", gerr)) {
            auto t0 = std::chrono::steady_clock::now();
            wp_owned_str_t out{};
            wp_status_t rc = wp_chats_list_page(client, sv(""), 10, &out, &werr);
            if (rc == WP_OK) {
                std::string raw = owned_to_str(out);
                auto doc = wp::core::json::JsonDoc::parse(raw, nullptr);
                size_t count = 0;
                if (doc.has_value()) {
                    yyjson_val *arr = yyjson_obj_get(doc->root(), "items");
                    if (!yyjson_is_arr(arr)) arr = yyjson_obj_get(doc->root(), "chats");
                    if (yyjson_is_arr(arr)) count = yyjson_arr_size(arr);
                }
                report.push({"live", "core", "sync", provider, "chats", "chats.list_page", ResultStatus::Passed, elapsed_ms(t0), "count=" + std::to_string(count)});
            } else {
                if (rc == WP_ERR_RATE_LIMITED) gate.backoff_on_rate_limit();
                report.push({"live", "core", "sync", provider, "chats", "chats.list_page", classify_status(rc), elapsed_ms(t0), extract_err_note(rc, werr)});
            }
        }
    }

    // 3. Messages: temporary chat + persistent stream + follow-up + retry + edit + get + rename + delete
    std::string live_chat_id;
    std::string last_msg_id;
    size_t consec_rate_limits = 0;
    auto note_gen_rc = [&](wp_status_t rc) {
        if (rc == WP_ERR_RATE_LIMITED) {
            ++consec_rate_limits;
            gate.backoff_on_rate_limit();
        } else if (rc == WP_OK) {
            consec_rate_limits = 0;
        }
    };
    if (wants_scenario(opts, "messages")) {
        wp::core::transport::TapScenarioScope sc("messages");
        std::string gerr;
        if (has_cap(WP_CAP_TEMPORARY) && gate.tick("messages.temp_send", gerr)) {
            auto t0 = std::chrono::steady_clock::now();
            wp_chat_send_options_t sopts{};
            wp_chat_send_options_init(&sopts);
            sopts.prompt = sv("Reply with exactly TEMP_OK");
            sopts.temporary = 1;
            if (!first_model_id.empty()) sopts.model = sv(first_model_id);
            if (!first_model_effort.empty()) sopts.effort = sv(first_model_effort);
            StreamCapture cap;
            wp_status_t rc = wp_chats_send_stream(client, &sopts, on_stream_event, &cap, nullptr, &werr);
            note_gen_rc(rc);
            if (rc == WP_OK && cap.got_terminal) {
                report.push({"live", "core", "sync", provider, "messages", "send.temporary", ResultStatus::Passed, elapsed_ms(t0), "deltas=" + std::to_string(cap.deltas)});
                if (has_cap(WP_CAP_TEMPORARY_MULTI_TURN) && !cap.chat_id.empty() &&
                    gate.tick("messages.temp_multi_turn", gerr)) {
                    auto tmt = std::chrono::steady_clock::now();
                    std::string code = "TMPCTX_" + std::to_string(
                        std::chrono::steady_clock::now().time_since_epoch().count() % 1000000
                    );
                    wp_chat_send_options_t t1{};
                    wp_chat_send_options_init(&t1);
                    std::string p1 = "Remember this exact token and reply only OK: " + code;
                    t1.prompt = sv(p1);
                    t1.temporary = 1;
                    if (!first_model_id.empty()) t1.model = sv(first_model_id);
                    if (!first_model_effort.empty()) t1.effort = sv(first_model_effort);
                    StreamCapture c1;
                    wp_status_t r1 = wp_chats_send_stream(client, &t1, on_stream_event, &c1, nullptr, &werr);
                    note_gen_rc(r1);
                    if (r1 == WP_OK && c1.got_terminal && !c1.chat_id.empty()) {
                        wp_chat_send_options_t t2{};
                        wp_chat_send_options_init(&t2);
                        t2.chat_id = sv(c1.chat_id);
                        t2.prompt = sv("What exact token did I just ask you to remember? Reply with only that token.");
                        t2.temporary = 1;
                        if (!first_model_id.empty()) t2.model = sv(first_model_id);
                        if (!first_model_effort.empty()) t2.effort = sv(first_model_effort);
                        StreamCapture c2;
                        wp_status_t r2 = wp_chats_send_stream(client, &t2, on_stream_event, &c2, nullptr, &werr);
                        note_gen_rc(r2);
                        bool ok = (r2 == WP_OK && c2.got_terminal && c2.text.find(code) != std::string::npos);
                        std::string note = ok
                            ? "context_preserved"
                            : (r2 != WP_OK ? extract_err_note(r2, werr) : "token not recalled in temp follow-up");
                        report.push({"live", "core", "sync", provider, "messages", "send.temporary_multi_turn", ok ? ResultStatus::Passed : classify_status(r2 != WP_OK ? r2 : WP_ERR_PROVIDER), elapsed_ms(tmt), note});
                    } else {
                        std::string note = r1 != WP_OK ? extract_err_note(r1, werr) : "turn 1 missing chat_id";
                        report.push({"live", "core", "sync", provider, "messages", "send.temporary_multi_turn", classify_status(r1 != WP_OK ? r1 : WP_ERR_PROVIDER), elapsed_ms(tmt), note});
                    }
                }
            } else {
                std::string note = rc != WP_OK ? extract_err_note(rc, werr) : (cap.error_msg.empty() ? "missing terminal event" : cap.error_msg);
                report.push({"live", "core", "sync", provider, "messages", "send.temporary", classify_status(rc != WP_OK ? rc : WP_ERR_PROVIDER), elapsed_ms(t0), note});
            }
        }

        if (consec_rate_limits >= 2) {
            report.push({"live", "core", "sync", provider, "messages", "send.stream", ResultStatus::RateLimited, 0, "skipped: provider rate limit active"});
        } else if (gate.tick("messages.persistent_send", gerr)) {
            auto t0 = std::chrono::steady_clock::now();
            std::string prompt_text = run_id + " Reply with exactly LIVE_OK";
            wp_chat_send_options_t sopts{};
            wp_chat_send_options_init(&sopts);
            sopts.prompt = sv(prompt_text);
            if (!first_model_id.empty()) sopts.model = sv(first_model_id);
            if (!first_model_effort.empty()) sopts.effort = sv(first_model_effort);
            StreamCapture cap;
            wp_status_t rc = wp_chats_send_stream(client, &sopts, on_stream_event, &cap, nullptr, &werr);
            note_gen_rc(rc);
            if (!cap.chat_id.empty()) {
                live_chat_id = cap.chat_id;
                (void)journal.record("chat", live_chat_id, run_id, jerr);
            }
            if (!cap.last_message_id.empty()) last_msg_id = cap.last_message_id;
            if (rc == WP_OK && !live_chat_id.empty()) {
                report.push({"live", "core", "sync", provider, "messages", "send.stream", ResultStatus::Passed, elapsed_ms(t0), "deltas=" + std::to_string(cap.deltas)});
            } else {
                std::string note = rc != WP_OK ? extract_err_note(rc, werr) : "missing conversation_id";
                report.push({"live", "core", "sync", provider, "messages", "send.stream", classify_status(rc != WP_OK ? rc : WP_ERR_PROVIDER), elapsed_ms(t0), note});
            }
        }

        if (!live_chat_id.empty() && gate.tick("chats.get", gerr)) {
            auto t0 = std::chrono::steady_clock::now();
            wp_owned_str_t body{};
            wp_status_t rc = wp_chats_get(client, sv(live_chat_id), &body, &werr);
            size_t bytes = body.len;
            if (rc == WP_OK) wp_owned_str_free(&body);
            report.push({"live", "core", "sync", provider, "chats", "chats.get", classify_status(rc), elapsed_ms(t0), rc == WP_OK ? ("bytes=" + std::to_string(bytes)) : extract_err_note(rc, werr)});
        }

        if (!live_chat_id.empty() && has_cap(WP_CAP_RENAME) && gate.tick("chats.rename", gerr)) {
            auto t0 = std::chrono::steady_clock::now();
            std::string new_title = run_id + "-chat";
            wp_status_t rc = wp_chats_rename(client, sv(live_chat_id), sv(new_title), &werr);
            report.push({"live", "core", "sync", provider, "chats", "chats.rename", classify_status(rc), elapsed_ms(t0), rc == WP_OK ? "" : extract_err_note(rc, werr)});
        }

        if (!live_chat_id.empty() && gate.tick("messages.follow_up", gerr)) {
            auto t0 = std::chrono::steady_clock::now();
            std::string follow_prompt = "Reply with exactly FOLLOW_OK";
            wp_chat_send_options_t sopts{};
            wp_chat_send_options_init(&sopts);
            sopts.chat_id = sv(live_chat_id);
            sopts.prompt = sv(follow_prompt);
            if (!first_model_id.empty()) sopts.model = sv(first_model_id);
            if (!first_model_effort.empty()) sopts.effort = sv(first_model_effort);
            StreamCapture cap;
            wp_status_t rc = wp_chats_send_stream(client, &sopts, on_stream_event, &cap, nullptr, &werr);
            if (!cap.last_message_id.empty()) last_msg_id = cap.last_message_id;
            if (rc == WP_OK && cap.got_terminal) {
                report.push({"live", "core", "sync", provider, "messages", "send.follow_up", ResultStatus::Passed, elapsed_ms(t0), "deltas=" + std::to_string(cap.deltas)});
            } else {
                if (rc == WP_ERR_RATE_LIMITED) gate.backoff_on_rate_limit();
                report.push({"live", "core", "sync", provider, "messages", "send.follow_up", classify_status(rc != WP_OK ? rc : WP_ERR_PROVIDER), elapsed_ms(t0), rc != WP_OK ? extract_err_note(rc, werr) : "missing terminal event"});
            }
        }

        if (!live_chat_id.empty() && !last_msg_id.empty() && has_cap(WP_CAP_MESSAGE_RETRY) && gate.tick("messages.retry", gerr)) {
            auto t0 = std::chrono::steady_clock::now();
            wp_chat_send_options_t sopts{};
            wp_chat_send_options_init(&sopts);
            sopts.chat_id = sv(live_chat_id);
            sopts.action = WP_ACTION_RETRY;
            sopts.target_message_id = sv(last_msg_id);
            if (!first_model_id.empty()) sopts.model = sv(first_model_id);
            if (!first_model_effort.empty()) sopts.effort = sv(first_model_effort);
            StreamCapture cap;
            wp_status_t rc = wp_chats_send_stream(client, &sopts, on_stream_event, &cap, nullptr, &werr);
            if (!cap.last_message_id.empty()) last_msg_id = cap.last_message_id;
            report.push({"live", "core", "sync", provider, "messages", "message.retry", classify_status(rc), elapsed_ms(t0), rc == WP_OK ? ("deltas=" + std::to_string(cap.deltas)) : extract_err_note(rc, werr)});
        }

        if (!live_chat_id.empty() && !last_msg_id.empty() && has_cap(WP_CAP_MESSAGE_EDIT) && gate.tick("messages.edit", gerr)) {
            auto t0 = std::chrono::steady_clock::now();
            std::string edited_prompt = "Reply with exactly EDIT_OK";
            wp_chat_send_options_t sopts{};
            wp_chat_send_options_init(&sopts);
            sopts.chat_id = sv(live_chat_id);
            sopts.action = WP_ACTION_EDIT;
            sopts.target_message_id = sv(last_msg_id);
            sopts.prompt = sv(edited_prompt);
            if (!first_model_id.empty()) sopts.model = sv(first_model_id);
            if (!first_model_effort.empty()) sopts.effort = sv(first_model_effort);
            StreamCapture cap;
            wp_status_t rc = wp_chats_send_stream(client, &sopts, on_stream_event, &cap, nullptr, &werr);
            if (!cap.last_message_id.empty()) last_msg_id = cap.last_message_id;
            report.push({"live", "core", "sync", provider, "messages", "message.edit", classify_status(rc), elapsed_ms(t0), rc == WP_OK ? ("deltas=" + std::to_string(cap.deltas)) : extract_err_note(rc, werr)});
        }

        if (!live_chat_id.empty() && !last_msg_id.empty() && has_cap(WP_CAP_CHAT_BRANCH) && gate.tick("chats.branch", gerr)) {
            auto t0 = std::chrono::steady_clock::now();
            wp_owned_str_t bout{};
            wp_status_t rc = wp_chats_branch(client, sv(live_chat_id), sv(last_msg_id), &bout, &werr);
            std::string branch_id;
            if (rc == WP_OK) {
                std::string raw_id = extract_chat_id(owned_to_str(bout));
                // ChatGPT returns a local `pending-branch-*` placeholder until the first branched turn is sent.
                if (!raw_id.empty() && !raw_id.starts_with("pending-")) {
                    branch_id = std::move(raw_id);
                    (void)journal.record("chat", branch_id, run_id, jerr);
                }
            }
            report.push({"live", "core", "sync", provider, "chats", "chats.branch", classify_status(rc), elapsed_ms(t0), rc == WP_OK ? (branch_id.empty() ? "branched" : "branched+cleanup") : extract_err_note(rc, werr)});
            if (!branch_id.empty()) {
                wp_status_t drc = wp_chats_delete(client, sv(branch_id), &werr);
                if (drc == WP_OK || drc == WP_ERR_REMOTE_NOT_FOUND) (void)journal.remove("chat", branch_id, jerr);
            }
        }
    }

    // 3b. Tools (web search, image generation, and deep research plan-then-cancel by default; full execute with --deep-research)
    if (wants_scenario(opts, "tools")) {
        wp::core::transport::TapScenarioScope sc("tools");
        std::string gerr;
        if (has_cap(WP_CAP_WEB_SEARCH) && has_cap(WP_CAP_TEMPORARY)) {
            if (consec_rate_limits >= 2) {
                report.push({"live", "core", "sync", provider, "tools", "tool.web_search", ResultStatus::RateLimited, 0, "skipped: provider rate limit active"});
            } else if (gate.tick("tools.web_search", gerr)) {
                auto t0 = std::chrono::steady_clock::now();
                std::string prompt = "What is the capital of France? One word.";
                wp_chat_send_options_t sopts{};
                wp_chat_send_options_init(&sopts);
                sopts.prompt = sv(prompt);
                sopts.temporary = 1;
                sopts.tool = WP_TOOL_WEB_SEARCH;
                if (!first_model_id.empty()) sopts.model = sv(first_model_id);
                if (!first_model_effort.empty()) sopts.effort = sv(first_model_effort);
                StreamCapture cap;
                wp_status_t rc = wp_chats_send_stream(client, &sopts, on_stream_event, &cap, nullptr, &werr);
                note_gen_rc(rc);
                report.push({"live", "core", "sync", provider, "tools", "tool.web_search", classify_status(rc), elapsed_ms(t0), rc == WP_OK ? ("deltas=" + std::to_string(cap.deltas)) : extract_err_note(rc, werr)});
            }
        }

        if (has_cap(WP_CAP_IMAGE_GENERATION) && has_cap(WP_CAP_TEMPORARY)) {
            if (consec_rate_limits >= 2) {
                report.push({"live", "core", "sync", provider, "tools", "tool.image_gen", ResultStatus::RateLimited, 0, "skipped: provider rate limit active"});
            } else if (gate.tick("tools.image_gen", gerr)) {
                auto t0 = std::chrono::steady_clock::now();
                std::string prompt = "Generate a minimal solid blue square icon.";
                wp_chat_send_options_t sopts{};
                wp_chat_send_options_init(&sopts);
                sopts.prompt = sv(prompt);
                sopts.temporary = 1;
                sopts.tool = WP_TOOL_IMAGE_GENERATION;
                if (!first_model_id.empty()) sopts.model = sv(first_model_id);
                if (!first_model_effort.empty()) sopts.effort = sv(first_model_effort);
                StreamCapture cap;
                wp_status_t rc = wp_chats_send_stream(client, &sopts, on_stream_event, &cap, nullptr, &werr);
                note_gen_rc(rc);
                report.push({"live", "core", "sync", provider, "tools", "tool.image_gen", classify_status(rc), elapsed_ms(t0), rc == WP_OK ? ("deltas=" + std::to_string(cap.deltas)) : extract_err_note(rc, werr)});
            }
        }

        if (has_cap(WP_CAP_DEEP_RESEARCH) && gate.tick("tools.deep_research.plan", gerr)) {
            auto t0 = std::chrono::steady_clock::now();
            std::string prompt = run_id + " Outline PEP 8 rules in 3 bullets.";
            wp_owned_str_t out{};
            // Plan without executing unless --deep-research is explicitly set.
            wp_status_t rc = wp_research_start(client, sv(prompt), sv(""), sv(first_model_id), nullptr, &out, &werr);
            std::string session_id;
            std::string dr_chat_id;
            if (rc == WP_OK) {
                std::string raw = owned_to_str(out);
                if (auto doc = wp::core::json::JsonDoc::parse(raw, nullptr); doc.has_value()) {
                    if (auto sid = wp::core::json::JsonDoc::as_str(yyjson_obj_get(doc->root(), "session_id"))) {
                        session_id.assign(*sid);
                    }
                    if (auto cid = wp::core::json::JsonDoc::as_str(yyjson_obj_get(doc->root(), "conversation_id"))) {
                        dr_chat_id.assign(*cid);
                    }
                }
                if (!dr_chat_id.empty()) (void)journal.record("chat", dr_chat_id, run_id, jerr);
            }
            report.push({
                "live", "core", "sync", provider, "tools", "tool.deep_research.plan",
                classify_status(rc), elapsed_ms(t0),
                rc == WP_OK ? (opts.deep_research ? "planned" : "planned+cancel") : extract_err_note(rc, werr)
            });

            if (rc == WP_OK && !session_id.empty()) {
                if (opts.deep_research) {
                    auto t1 = std::chrono::steady_clock::now();
                    wp_owned_str_t aout{};
                    wp_status_t arc = wp_research_approve(client, sv(session_id), sv(dr_chat_id), nullptr, &aout, &werr);
                    wp_owned_str_free(&aout);
                    report.push({"live", "core", "sync", provider, "tools", "tool.deep_research.exec", classify_status(arc), elapsed_ms(t1), arc == WP_OK ? "approved" : extract_err_note(arc, werr)});
                } else {
                    auto t1 = std::chrono::steady_clock::now();
                    wp_status_t crc = wp_research_cancel(client, sv(session_id), &werr);
                    report.push({"live", "core", "sync", provider, "tools", "tool.deep_research.cancel", classify_status(crc), elapsed_ms(t1), crc == WP_OK ? "cancelled" : extract_err_note(crc, werr)});
                }
            } else if (!opts.deep_research && rc == WP_OK) {
                report.push({"live", "core", "sync", provider, "tools", "tool.deep_research.cancel", ResultStatus::Skipped, 0, "no session_id returned"});
            }

            if (!dr_chat_id.empty()) {
                wp_status_t drc = wp_chats_delete(client, sv(dr_chat_id), &werr);
                if (drc == WP_OK || drc == WP_ERR_REMOTE_NOT_FOUND) (void)journal.remove("chat", dr_chat_id, jerr);
            }
        }
    }

    // 4. Projects lifecycle (exercises list_attachments 404->metadata fallback live!)
    if (wants_scenario(opts, "projects") && has_cap(WP_CAP_PROJECT_CREATE)) {
        wp::core::transport::TapScenarioScope sc("projects");
        std::string gerr;
        std::string proj_id;
        if (gate.tick("projects.list_page", gerr)) {
            auto t0 = std::chrono::steady_clock::now();
            wp_owned_str_t out{};
            wp_status_t rc = wp_projects_list_page(client, sv(""), 10, &out, &werr);
            if (rc == WP_ERR_TIMEOUT) {
                wp_error_reset(&werr);
                rc = wp_projects_list_page(client, sv(""), 10, &out, &werr);
            }
            size_t bytes = out.len;
            if (rc == WP_OK) wp_owned_str_free(&out);
            if (classify_status(rc) == ResultStatus::Failed) outcome.had_failure = true;
            report.push({"live", "core", "sync", provider, "projects", "projects.list_page", classify_status(rc), elapsed_ms(t0), rc == WP_OK ? ("bytes=" + std::to_string(bytes)) : extract_err_note(rc, werr)});
        }
        if (gate.tick("projects.create", gerr)) {
            auto t0 = std::chrono::steady_clock::now();
            wp_owned_str_t out{};
            std::string pname = run_id + "-proj";
            wp_status_t rc = wp_projects_create(client, sv(pname), sv("live test"), &out, &werr);
            if (rc == WP_OK) {
                std::string raw = owned_to_str(out);
                proj_id = extract_project_id(raw);
                if (!proj_id.empty()) (void)journal.record("project", proj_id, run_id, jerr);
                report.push({"live", "core", "sync", provider, "projects", "projects.create", proj_id.empty() ? ResultStatus::Failed : ResultStatus::Passed, elapsed_ms(t0), proj_id.empty() ? "empty project id" : ""});
            } else {
                if (rc == WP_ERR_RATE_LIMITED) gate.backoff_on_rate_limit();
                report.push({"live", "core", "sync", provider, "projects", "projects.create", classify_status(rc), elapsed_ms(t0), extract_err_note(rc, werr)});
            }
        }
        if (!proj_id.empty()) {
            if (gate.tick("projects.get", gerr)) {
                auto t0 = std::chrono::steady_clock::now();
                wp_owned_str_t out{};
                wp_status_t rc = wp_projects_get(client, sv(proj_id), &out, &werr);
                if (rc == WP_OK) wp_owned_str_free(&out);
                report.push({"live", "core", "sync", provider, "projects", "projects.get", classify_status(rc), elapsed_ms(t0), rc == WP_OK ? "" : extract_err_note(rc, werr)});
            }
            if (gate.tick("projects.list_chats", gerr)) {
                auto t0 = std::chrono::steady_clock::now();
                wp_owned_str_t out{};
                wp_status_t rc = wp_projects_list_chats(client, sv(proj_id), 10, sv(""), &out, &werr);
                if (rc == WP_OK) wp_owned_str_free(&out);
                report.push({"live", "core", "sync", provider, "projects", "projects.list_chats", classify_status(rc), elapsed_ms(t0), rc == WP_OK ? "" : extract_err_note(rc, werr)});
            }
            if (gate.tick("projects.update", gerr)) {
                auto t0 = std::chrono::steady_clock::now();
                wp_owned_str_t out{};
                std::string pname = run_id + "-proj-r";
                wp_status_t rc = wp_projects_update(client, sv(proj_id), sv(pname), sv("updated"), &out, &werr);
                if (rc == WP_OK) wp_owned_str_free(&out);
                report.push({"live", "core", "sync", provider, "projects", "projects.update", classify_status(rc), elapsed_ms(t0), rc == WP_OK ? "" : extract_err_note(rc, werr)});
            }
            std::string att_id;
            if (gate.tick("projects.attachments.upload", gerr)) {
                auto t0 = std::chrono::steady_clock::now();
                static constexpr const char kTxt[] = "webai-provider live test attachment\n";
                wp_owned_str_t out{};
                std::string fname = run_id + ".txt";
                wp_bytes_view_t fdata{reinterpret_cast<const uint8_t *>(kTxt), std::strlen(kTxt)};
                wp_status_t rc = wp_projects_attachments_upload(
                    client, sv(proj_id), sv(fname), sv("text/plain"), fdata, &out, &werr
                );
                if (rc == WP_OK) {
                    att_id = extract_attachment_id(owned_to_str(out));
                    report.push({"live", "core", "sync", provider, "projects", "projects.att.upload", ResultStatus::Passed, elapsed_ms(t0), ""});
                } else {
                    report.push({"live", "core", "sync", provider, "projects", "projects.att.upload", classify_status(rc), elapsed_ms(t0), extract_err_note(rc, werr)});
                }
            }
            if (gate.tick("projects.attachments.list", gerr)) {
                auto t0 = std::chrono::steady_clock::now();
                wp_owned_str_t out{};
                wp_status_t rc = wp_projects_attachments_list(client, sv(proj_id), &out, &werr);
                if (rc == WP_OK) {
                    size_t n = count_attachments(owned_to_str(out), att_id);
                    report.push({"live", "core", "sync", provider, "projects", "projects.att.list", ResultStatus::Passed, elapsed_ms(t0), "count=" + std::to_string(n)});
                } else {
                    report.push({"live", "core", "sync", provider, "projects", "projects.att.list", classify_status(rc), elapsed_ms(t0), extract_err_note(rc, werr)});
                }
            }
            if (!att_id.empty() && gate.tick("projects.attachments.delete", gerr)) {
                auto t0 = std::chrono::steady_clock::now();
                wp_status_t rc = wp_projects_attachments_delete(client, sv(proj_id), sv(att_id), &werr);
                report.push({"live", "core", "sync", provider, "projects", "projects.att.delete", classify_status(rc), elapsed_ms(t0), rc == WP_OK ? "" : extract_err_note(rc, werr)});
            }
            if (!live_chat_id.empty() && has_cap(WP_CAP_PROJECT_MEMBERSHIP) && gate.tick("chats.move_to_project", gerr)) {
                auto t0 = std::chrono::steady_clock::now();
                wp_status_t rc = wp_chats_move_to_project(client, sv(live_chat_id), sv(proj_id), &werr);
                if (rc == WP_OK) {
                    (void)wp_chats_move_to_project(client, sv(live_chat_id), sv(""), nullptr);
                }
                report.push({"live", "core", "sync", provider, "projects", "chats.move_to_project", classify_status(rc), elapsed_ms(t0), rc == WP_OK ? "moved+restored" : extract_err_note(rc, werr)});
            }
            if (gate.tick("projects.delete", gerr)) {
                auto t0 = std::chrono::steady_clock::now();
                wp_status_t rc = wp_projects_delete(client, sv(proj_id), &werr);
                if (rc == WP_OK) (void)journal.remove("project", proj_id, jerr);
                report.push({"live", "core", "sync", provider, "projects", "projects.delete", classify_status(rc), elapsed_ms(t0), rc == WP_OK ? "" : extract_err_note(rc, werr)});
            }
        }
    }

    // 5. Audio (reuses existing fixtures/audio/sample_en.wav untouched)
    if (wants_scenario(opts, "audio") && has_cap(WP_CAP_TRANSCRIBE)) {
        wp::core::transport::TapScenarioScope sc("audio");
        std::string gerr;
        auto t0 = std::chrono::steady_clock::now();
        wp_owned_str_t lim_out{};
        wp_status_t lrc = wp_audio_limits(client, &lim_out, &werr);
        if (lrc == WP_OK) wp_owned_str_free(&lim_out);
        report.push({"live", "core", "sync", provider, "audio", "audio.limits", classify_status(lrc), elapsed_ms(t0), lrc == WP_OK ? "" : extract_err_note(lrc, werr)});

        auto wav_path = opts.repo_root / "fixtures/audio/sample_en.wav";
        auto wav = read_binary_file(wav_path);
        if (!wav.empty()) {
            auto ti = std::chrono::steady_clock::now();
            wp_owned_str_t info{};
            wp_status_t irc = wp_audio_inspect(wav.data(), wav.size(), sv("sample_en.wav"), WP_AUDIO_WAV, 16000, 1, &info, &werr);
            size_t ibytes = info.len;
            if (irc == WP_OK) wp_owned_str_free(&info);
            report.push({"live", "core", "sync", provider, "audio", "audio.inspect", classify_status(irc), elapsed_ms(ti), irc == WP_OK ? ("bytes=" + std::to_string(ibytes)) : extract_err_note(irc, werr)});
        }
        if (!wav.empty() && gate.tick("audio.transcribe", gerr)) {
            auto t1 = std::chrono::steady_clock::now();
            wp_audio_config_t acfg{};
            acfg.format = WP_AUDIO_WAV;
            acfg.sample_rate_hz = 16000;
            acfg.channels = 1;
            acfg.bits_per_sample = 16;
            wp_owned_str_t tr_out{};
            wp_status_t rc = wp_audio_transcribe(client, wav.data(), wav.size(), &acfg, nullptr, &tr_out, &werr);
            std::string note;
            if (rc == WP_OK) note = "bytes=" + std::to_string(tr_out.len);
            wp_owned_str_free(&tr_out);
            report.push({"live", "core", "sync", provider, "audio", "audio.transcribe", classify_status(rc), elapsed_ms(t1), rc == WP_OK ? note : extract_err_note(rc, werr)});
        }
        if (!wav.empty() && gate.tick("audio.transcribe_stream", gerr)) {
            auto t1s = std::chrono::steady_clock::now();
            wp_audio_config_t acfg{};
            acfg.format = WP_AUDIO_WAV;
            acfg.sample_rate_hz = 16000;
            acfg.channels = 1;
            acfg.bits_per_sample = 16;
            size_t ev_count = 0;
            wp_owned_str_t tr_out{};
            wp_status_t rc = wp_audio_transcribe_stream(client, wav.data(), wav.size(), &acfg, on_audio_event, &ev_count, nullptr, &tr_out, &werr);
            wp_owned_str_free(&tr_out);
            report.push({"live", "core", "sync", provider, "audio", "audio.transcribe_stream", classify_status(rc), elapsed_ms(t1s), rc == WP_OK ? ("events=" + std::to_string(ev_count)) : extract_err_note(rc, werr)});
        }

        if (gate.tick("audio.stream", gerr)) {
            auto t2 = std::chrono::steady_clock::now();
            wp_audio_config_t acfg{};
            acfg.format = WP_AUDIO_PCM16;
            acfg.sample_rate_hz = 16000;
            acfg.channels = 1;
            acfg.bits_per_sample = 16;
            size_t ev_count = 0;
            wp_audio_stream_t *stream = nullptr;
            wp_status_t rc = wp_audio_open_stream(client, &acfg, on_audio_event, &ev_count, nullptr, &stream, &werr);
            if (rc == WP_OK && stream != nullptr) {
                std::vector<uint8_t> pcm(960, 0);
                for (int i = 0; i < 4; ++i) {
                    (void)wp_audio_stream_push(stream, pcm.data(), pcm.size(), nullptr);
                }
                wp_owned_str_t fin{};
                rc = wp_audio_stream_finish(stream, &fin, &werr);
                wp_owned_str_free(&fin);
                wp_audio_stream_destroy(stream);
            }
            report.push({"live", "core", "sync", provider, "audio", "audio.session", classify_status(rc), elapsed_ms(t2), rc == WP_OK ? ("events=" + std::to_string(ev_count)) : extract_err_note(rc, werr)});
        }

        if (gate.tick("audio.cancel", gerr)) {
            auto t3 = std::chrono::steady_clock::now();
            wp_audio_config_t acfg{};
            acfg.format = WP_AUDIO_PCM16;
            acfg.sample_rate_hz = 16000;
            acfg.channels = 1;
            acfg.bits_per_sample = 16;
            size_t ev_count = 0;
            wp_audio_stream_t *stream = nullptr;
            wp_status_t rc = wp_audio_open_stream(client, &acfg, on_audio_event, &ev_count, nullptr, &stream, &werr);
            if (rc == WP_OK && stream != nullptr) {
                std::vector<uint8_t> pcm(960, 0);
                (void)wp_audio_stream_push(stream, pcm.data(), pcm.size(), nullptr);
                rc = wp_audio_stream_cancel(stream, &werr);
                wp_audio_stream_destroy(stream);
            }
            report.push({"live", "core", "sync", provider, "audio", "audio.session_cancel", classify_status(rc), elapsed_ms(t3), rc == WP_OK ? "cancelled" : extract_err_note(rc, werr)});
        }

        if (opts.probe_audio_limits && provider == "chatgpt" && gate.tick("audio.probe_limits", gerr)) {
            struct ProbeState {
                std::atomic<int64_t> expires_at_ms{-1};
                std::atomic<bool> saw_server_stop{false};
                std::atomic<bool> saw_expired{false};
                std::atomic<bool> saw_disconnected{false};
                std::atomic<size_t> events{0};
            } pstate;
            auto on_probe = [](const wp_transcription_event_t *ev, void *ud) {
                if (ev == nullptr) return;
                auto *st = static_cast<ProbeState *>(ud);
                st->events.fetch_add(1, std::memory_order_relaxed);
                if (ev->session_expires_at_ms >= 0) {
                    st->expires_at_ms.store(ev->session_expires_at_ms, std::memory_order_release);
                }
                if (ev->kind == WP_TRANSCRIBE_SERVER_STOP_REQUESTED) st->saw_server_stop.store(true);
                if (ev->kind == WP_TRANSCRIBE_SESSION_EXPIRED) st->saw_expired.store(true);
                if (ev->kind == WP_TRANSCRIBE_DISCONNECTED) st->saw_disconnected.store(true);
            };
            auto tp = std::chrono::steady_clock::now();
            wp_audio_config_t pcfg{};
            wp_audio_config_init(&pcfg);
            pcfg.timeout_ms = 15000;
            wp_audio_stream_t *ps = nullptr;
            wp_status_t prc = wp_audio_open_stream(client, &pcfg, on_probe, &pstate, nullptr, &ps, &werr);
            std::string note;
            if (prc == WP_OK && ps != nullptr) {
                // Push 1s chunks up to 31s worth of silence? Better: push >4 MiB in 64 KiB chunks quickly to observe buffer cap.
                std::vector<uint8_t> chunk(64 * 1024, 0);
                size_t pushed = 0;
                wp_status_t push_rc = WP_OK;
                for (int i = 0; i < 66; ++i) {
                    push_rc = wp_audio_stream_push(ps, chunk.data(), chunk.size(), &werr);
                    if (push_rc != WP_OK) break;
                    pushed += chunk.size();
                    if (pstate.saw_server_stop.load() || pstate.saw_expired.load() || pstate.saw_disconnected.load()) break;
                }
                wp_owned_str_t fin{};
                wp_status_t frc = wp_audio_stream_finish(ps, &fin, &werr);
                wp_owned_str_free(&fin);
                wp_audio_stream_destroy(ps);
                note = "pushed=" + std::to_string(pushed) +
                       " expires_at_ms=" + std::to_string(pstate.expires_at_ms.load()) +
                       " server_stop=" + (pstate.saw_server_stop.load() ? "1" : "0") +
                       " expired=" + (pstate.saw_expired.load() ? "1" : "0") +
                       " disconnected=" + (pstate.saw_disconnected.load() ? "1" : "0") +
                       " push_rc=" + std::to_string(push_rc) +
                       " fin_rc=" + std::to_string(frc);
                prc = WP_OK;
            } else {
                note = extract_err_note(prc, werr);
            }
            report.push({"live", "core", "sync", provider, "audio", "audio.probe_limits", classify_status(prc), elapsed_ms(tp), note});
        }
    }

    // 6. Guaranteed cleanup of created chat (and any remaining journal items)
    if (!live_chat_id.empty()) {
        std::string gerr;
        if (gate.tick("cleanup.chat", gerr)) {
            auto t0 = std::chrono::steady_clock::now();
            wp_status_t rc = wp_chats_delete(client, sv(live_chat_id), &werr);
            if (rc == WP_OK || rc == WP_ERR_REMOTE_NOT_FOUND) {
                (void)journal.remove("chat", live_chat_id, jerr);
                report.push({"live", "core", "sync", provider, "cleanup", "chats.delete", ResultStatus::Passed, elapsed_ms(t0), ""});
            } else {
                report.push({"live", "core", "sync", provider, "cleanup", "chats.delete", classify_status(rc), elapsed_ms(t0), extract_err_note(rc, werr)});
            }
        }
    }

    if (recorder) {
        recorder->flush_all_ws();
        outcome.tape_records = recorder->recorded_count();
        outcome.tape_bytes = recorder->bytes_written();
        recorder.reset();
        std::error_code ec;
        if (!outcome.had_failure || !std::filesystem::exists(tape_path, ec)) {
            std::filesystem::rename(tape_tmp_path, tape_path, ec);
        } else {
            std::filesystem::remove(tape_tmp_path, ec);
        }
    }
    outcome.cleanup_remaining = journal.entries().size();
    report.set_provider_tape(provider, outcome.tape_records, outcome.tape_bytes, outcome.cleanup_remaining);

    wp_client_close(client, nullptr);
    wp_client_destroy(client);
    wp_account_destroy(wp_acc);
    wp_runtime_destroy(rt);
    return outcome;
}

}  // namespace wp::live
