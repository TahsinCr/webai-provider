#include "providers/claude_provider.hpp"

#include <unordered_map>
#include <unordered_set>

#include "error.hpp"
#include "frames/sse_decoder.hpp"
#include "json/json.hpp"

namespace wp::core::providers {

namespace {

wp_status_t classify_claude_stream_error(yyjson_val *root, wp_error_t *err) {
    yyjson_val *err_v = yyjson_obj_get(root, "error");
    std::string err_type;
    std::string msg;
    if (yyjson_is_obj(err_v)) {
        if (auto t = json::JsonDoc::as_str(yyjson_obj_get(err_v, "type"))) err_type = ascii_lower(*t);
        else if (auto c = json::JsonDoc::as_str(yyjson_obj_get(err_v, "code"))) err_type = ascii_lower(*c);
        if (auto m = json::JsonDoc::as_str(yyjson_obj_get(err_v, "message"))) msg.assign(*m);
    } else if (auto s = json::JsonDoc::as_str(err_v)) {
        msg.assign(*s);
    } else if (auto msg_v = json::JsonDoc::as_str(yyjson_obj_get(root, "message"))) {
        msg.assign(*msg_v);
    }
    std::string low = ascii_lower(msg);

    if (err_type == "prompt_too_long" || err_type == "message_too_long" ||
        low.find("prompt is too long") != std::string::npos ||
        low.find("message is too long") != std::string::npos ||
        low.find("exceeds the maximum prompt length") != std::string::npos) {
        return set_error(
            err,
            WP_ERR_PROMPT_TOO_LONG,
            "Claude prompt exceeds the maximum allowed length.",
            "Claude",
            0,
            -1,
            WP_TRISTATE_FALSE
        );
    }
    if (low.find("length limit for this chat") != std::string::npos ||
        low.find("maximum length for this conversation") != std::string::npos ||
        low.find("exceed the length limit") != std::string::npos) {
        return set_error(
            err,
            WP_ERR_CHAT_RATE_LIMIT,
            "Claude chat limit reached. Start a new chat to continue.",
            "Claude",
            0,
            -1,
            WP_TRISTATE_FALSE
        );
    }
    if (err_type == "rate_limit_error" || err_type == "overloaded_error" ||
        low.find("rate limit") != std::string::npos ||
        low.find("usage limit") != std::string::npos ||
        low.find("too many requests") != std::string::npos) {
        return set_error(
            err, WP_ERR_RATE_LIMITED, "Claude rate limit reached.", "Claude", 0, -1, WP_TRISTATE_FALSE
        );
    }
    return set_error(err, WP_ERR_STREAM, "Claude stream failed; the request was not retried", "claude");
}

std::string normalize_claude_model_catalog(std::string_view raw) {
    auto doc = json::JsonDoc::parse(raw, nullptr);
    if (!doc.has_value() || !yyjson_is_obj(doc->root())) return std::string(raw);
    yyjson_val *root = doc->root();
    yyjson_val *sel_cfg = yyjson_obj_get(root, "model_selector_config");
    if (!yyjson_is_arr(sel_cfg)) return std::string(raw);

    auto non_empty_str = [](yyjson_val *obj, const char *k1, const char *k2 = nullptr,
                            const char *k3 = nullptr) -> std::string_view {
        for (const char *k : {k1, k2, k3}) {
            if (!k) continue;
            if (auto s = json::JsonDoc::as_str(yyjson_obj_get(obj, k)); s && !s->empty()) {
                return *s;
            }
        }
        return {};
    };
    auto is_truthy = [](yyjson_val *v) -> bool {
        if (!v || yyjson_is_null(v)) return false;
        if (yyjson_is_bool(v)) return yyjson_get_bool(v);
        if (yyjson_is_str(v)) return yyjson_get_len(v) > 0;
        if (yyjson_is_int(v)) return yyjson_get_sint(v) != 0;
        return true;
    };

    yyjson_val *chat_cfg = nullptr;
    {
        size_t i = 0, m = 0;
        yyjson_val *entry = nullptr;
        yyjson_arr_foreach(sel_cfg, i, m, entry) {
            if (!yyjson_is_obj(entry)) continue;
            if (!chat_cfg) chat_cfg = entry;
            if (json::JsonDoc::as_str(yyjson_obj_get(entry, "id")) == "chat") {
                chat_cfg = entry;
                break;
            }
        }
    }

    yyjson_val *chat_state = nullptr;
    if (yyjson_val *sel_state = yyjson_obj_get(root, "model_selector_state");
        yyjson_is_arr(sel_state)) {
        size_t i = 0, m = 0;
        yyjson_val *entry = nullptr;
        yyjson_arr_foreach(sel_state, i, m, entry) {
            if (!yyjson_is_obj(entry)) continue;
            if (json::JsonDoc::as_str(yyjson_obj_get(entry, "id")) == "chat") {
                chat_state = entry;
                break;
            }
        }
    }

    std::string_view default_model =
        chat_state ? non_empty_str(chat_state, "model") : std::string_view{};
    if (default_model.empty()) {
        default_model = non_empty_str(root, "default_model", "default");
    }

    std::string_view state_effort;
    std::string_view state_mode;
    if (chat_state) {
        if (yyjson_val *sth = yyjson_obj_get(chat_state, "thinking"); yyjson_is_obj(sth)) {
            state_effort = non_empty_str(sth, "effort");
            state_mode = non_empty_str(sth, "mode");
        }
    }

    struct ThinkingOption {
        std::string_view id;
        std::string_view title;
        bool recommended = false;
    };
    auto collect_options = [&](yyjson_val *arr) {
        std::vector<ThinkingOption> opts;
        if (!yyjson_is_arr(arr)) return opts;
        size_t i = 0, m = 0;
        yyjson_val *v = nullptr;
        yyjson_arr_foreach(arr, i, m, v) {
            if (!yyjson_is_obj(v)) continue;
            if (json::JsonDoc::as_bool(yyjson_obj_get(v, "disabled")).value_or(false)) continue;
            std::string_view oid = non_empty_str(v, "id");
            if (oid.empty()) continue;
            std::string_view otitle = non_empty_str(v, "name", "title");
            if (otitle.empty()) otitle = oid;
            bool rec = json::JsonDoc::as_bool(yyjson_obj_get(v, "recommended")).value_or(false);
            opts.push_back({oid, otitle, rec});
        }
        return opts;
    };

    json::JsonBuilder jb;
    auto *out_root = jb.make_root_obj();
    if (!default_model.empty()) jb.obj_add_str(out_root, "default_model", default_model);
    auto *models_arr = jb.new_arr();
    jb.obj_add_val(out_root, "models", models_arr);

    yyjson_val *raw_models = chat_cfg ? yyjson_obj_get(chat_cfg, "models") : nullptr;
    if (yyjson_is_arr(raw_models)) {
        size_t i = 0, m = 0;
        yyjson_val *entry = nullptr;
        yyjson_arr_foreach(raw_models, i, m, entry) {
            if (!yyjson_is_obj(entry)) continue;
            if (is_truthy(yyjson_obj_get(entry, "disabled_reason"))) continue;
            if (json::JsonDoc::as_bool(yyjson_obj_get(entry, "inactive")).value_or(false)) continue;
            std::string_view mid = non_empty_str(entry, "id", "model", "slug");
            if (mid.empty()) continue;
            std::string_view mtitle = non_empty_str(entry, "name", "title");
            if (mtitle.empty()) mtitle = mid;

            auto *mobj = jb.new_obj();
            jb.obj_add_str(mobj, "id", mid);
            jb.obj_add_str(mobj, "title", mtitle);
            if (std::string_view desc = non_empty_str(entry, "description"); !desc.empty()) {
                jb.obj_add_str(mobj, "description", desc);
            }

            yyjson_val *thinking = yyjson_obj_get(entry, "thinking");
            yyjson_val *existing_efforts = yyjson_obj_get(entry, "thinking_efforts");
            if (yyjson_is_obj(thinking) && !yyjson_is_arr(existing_efforts)) {
                auto effort_opts = collect_options(yyjson_obj_get(thinking, "effort_options"));
                auto mode_opts = collect_options(yyjson_obj_get(thinking, "mode_options"));
                if (!effort_opts.empty() || !mode_opts.empty()) {
                    auto *eff_arr = jb.new_arr();
                    const size_t e_count = effort_opts.empty() ? 1 : effort_opts.size();
                    const size_t m_count = mode_opts.empty() ? 1 : mode_opts.size();
                    for (size_t ei = 0; ei < e_count; ++ei) {
                        const ThinkingOption *opt = effort_opts.empty() ? nullptr : &effort_opts[ei];
                        for (size_t mi = 0; mi < m_count; ++mi) {
                            const ThinkingOption *mopt = mode_opts.empty() ? nullptr : &mode_opts[mi];
                            std::string_view eid = opt ? opt->id : std::string_view{};
                            std::string_view mode_id = mopt ? mopt->id : std::string_view{};
                            std::string ident;
                            if (!eid.empty() && mode_opts.size() <= 1) {
                                ident.assign(eid);
                            } else if (!eid.empty()) {
                                ident.assign(eid);
                                ident.push_back(':');
                                ident.append(mode_id);
                            } else {
                                ident.assign(mode_id);
                            }
                            std::string etitle(opt ? opt->title : mopt->title);
                            if (opt && mopt && mode_opts.size() > 1) {
                                etitle.append(" (");
                                etitle.append(mopt->title);
                                etitle.push_back(')');
                            }
                            bool is_def = (opt && opt->recommended) || (mopt && mopt->recommended);
                            if (!is_def && !state_effort.empty() && !eid.empty() && eid == state_effort &&
                                (mode_opts.empty() || state_mode.empty() || mode_id == state_mode)) {
                                is_def = true;
                            }
                            if (!is_def && !opt && !state_mode.empty() && mode_id == state_mode) {
                                is_def = true;
                            }
                            auto *eobj = jb.new_obj();
                            jb.obj_add_str(eobj, "id", ident);
                            jb.obj_add_str(eobj, "title", etitle);
                            if (is_def) jb.obj_add_bool(eobj, "default", true);
                            jb.arr_append(eff_arr, eobj);
                        }
                    }
                    jb.obj_add_val(mobj, "thinking_efforts", eff_arr);
                }
            } else if (yyjson_is_arr(existing_efforts)) {
                if (yyjson_mut_val *cp = yyjson_val_mut_copy(jb.doc(), existing_efforts)) {
                    jb.obj_add_val(mobj, "thinking_efforts", cp);
                }
            }
            jb.arr_append(models_arr, mobj);
        }
    }

    return jb.dump().value_or(std::string(raw));
}

}  // namespace

ClaudeProviderEngine::ClaudeProviderEngine(
    std::string origin,
    std::map<std::string, std::string> cookies,
    wp_transport_t *transport
)
    : origin_(std::move(origin)),
      cookies_(std::move(cookies)),
      transport_(transport),
      continuations_(128, 64 * 1024, std::chrono::seconds(300)) {}

std::vector<std::pair<std::string, std::string>> ClaudeProviderEngine::default_headers(bool sse) const {
    return {
        {"accept", sse ? "text/event-stream" : "application/json"},
        {"content-type", "application/json"},
        {"origin", "https://claude.ai"},
        {"referer", "https://claude.ai/"},
    };
}

std::string ClaudeProviderEngine::org_base(wp_error_t *err) const {
    std::lock_guard<std::mutex> lock(mu_);
    if (org_uuid_.empty()) {
        set_error(err, WP_ERR_ACCOUNT_PAUSED, "Claude organization is not initialized", "claude");
        return {};
    }
    return "/api/organizations/" + url_encode(org_uuid_);
}

async::Task<wp_status_t> ClaudeProviderEngine::open_async(wp_error_t *err) {
    auto doc = co_await http_send_json_async(
        transport_.handle, "GET", "/api/bootstrap", default_headers(false), cookies_, {}, true, nullptr, err
    );
    if (!doc.has_value()) {
        co_return err && err->status != WP_OK ? err->status : WP_ERR_ACCOUNT_PAUSED;
    }

    yyjson_val *account = doc->ptr("/account");
    yyjson_val *memberships = yyjson_is_obj(account) ? yyjson_obj_get(account, "memberships") : nullptr;
    if (!yyjson_is_arr(memberships)) {
        co_return set_error(err, WP_ERR_ACCOUNT_PAUSED, "Claude session could not be verified", "claude");
    }

    std::string selected_pref;
    if (auto it = cookies_.find("lastActiveOrg"); it != cookies_.end()) {
        selected_pref = it->second;
    }

    std::vector<std::string> chat_orgs;
    std::string matched;
    size_t idx = 0;
    size_t max = 0;
    yyjson_val *mem = nullptr;
    yyjson_arr_foreach(memberships, idx, max, mem) {
        yyjson_val *org = yyjson_is_obj(mem) ? yyjson_obj_get(mem, "organization") : nullptr;
        if (!yyjson_is_obj(org)) continue;
        yyjson_val *caps = yyjson_obj_get(org, "capabilities");
        bool has_chat = false;
        size_t ci = 0;
        size_t cm = 0;
        yyjson_val *cap = nullptr;
        yyjson_arr_foreach(caps, ci, cm, cap) {
            if (json::JsonDoc::as_str(cap) == "chat") {
                has_chat = true;
                break;
            }
        }
        if (!has_chat) continue;
        auto uuid = json::JsonDoc::as_str(yyjson_obj_get(org, "uuid"));
        if (uuid.has_value() && !uuid->empty()) {
            chat_orgs.emplace_back(*uuid);
            if (!selected_pref.empty() && *uuid == selected_pref) {
                matched = std::string(*uuid);
            }
        }
    }

    if (matched.empty()) {
        if (selected_pref.empty() && chat_orgs.size() == 1) {
            matched = chat_orgs.front();
        } else {
            co_return set_error(
                err, WP_ERR_ACCOUNT_PAUSED, "Claude workspace selection is invalid", "claude"
            );
        }
    }

    {
        std::lock_guard<std::mutex> lock(mu_);
        org_uuid_ = std::move(matched);
    }
    co_return WP_OK;
}

async::Task<wp_status_t> ClaudeProviderEngine::close_async(wp_error_t *) {
    {
        std::lock_guard<std::mutex> lock(mu_);
        org_uuid_.clear();
    }
    catalog_.clear();
    continuations_.clear();
    co_return WP_OK;
}

async::Task<wp_status_t> ClaudeProviderEngine::list_models_async(
    bool force_refresh,
    std::string &out_json,
    wp_error_t *err
) {
    wp_status_t rc = co_await catalog_.load_async(
        force_refresh,
        "claude",
        out_json,
        err,
        [this](HttpRespGuard &resp, wp_error_t *error) -> async::Task<wp_status_t> {
            const auto base = org_base(error);
            if (base.empty()) co_return WP_ERR_ACCOUNT_PAUSED;
            co_return co_await http_send_raw_async(
                transport_.handle,
                "GET",
                base + "/model_selector/chat",
                default_headers(false),
                cookies_,
                {},
                true,
                nullptr,
                resp,
                nullptr,
                error
            );
        }
    );
    if (rc == WP_OK) {
        out_json = normalize_claude_model_catalog(out_json);
    }
    co_return rc;
}

async::Task<wp_status_t> ClaudeProviderEngine::list_chats_async(
    std::string cursor,
    std::uint32_t limit,
    std::string &out_json,
    wp_error_t *err
) {
    std::string base = org_base(err);
    if (base.empty()) co_return WP_ERR_ACCOUNT_PAUSED;
    std::uint32_t lim = limit == 0 ? 50u : limit;
    std::string off = cursor.empty() ? "0" : std::move(cursor);
    std::string path = base + "/chat_conversations?limit=" + std::to_string(lim) + "&offset=" + url_encode(off);
    HttpRespGuard resp;
    wp_status_t rc = co_await http_send_raw_async(
        transport_.handle, "GET", std::move(path), default_headers(false), cookies_, {}, true, nullptr, resp, nullptr, err
    );
    if (rc != WP_OK) co_return rc;
    out_json = normalize_page_json(resp.text(), false);
    co_return WP_OK;
}

async::Task<wp_status_t> ClaudeProviderEngine::get_chat_async(
    std::string chat_id,
    std::string &out_json,
    wp_error_t *err
) {
    std::string base = org_base(err);
    if (base.empty()) co_return WP_ERR_ACCOUNT_PAUSED;
    if (chat_id.empty()) {
        co_return set_error(err, WP_ERR_INVALID_ARG, "chat_id must not be empty", "claude");
    }
    std::string path =
        base + "/chat_conversations/" + url_encode(chat_id) +
        "?tree=True&rendering_mode=messages&render_all_tools=true";
    HttpRespGuard resp;
    wp_status_t rc = co_await http_send_raw_async(
        transport_.handle, "GET", std::move(path), default_headers(false), cookies_, {}, true, nullptr, resp, nullptr, err
    );
    if (rc != WP_OK) co_return rc;
    out_json.assign(resp.text());
    co_return WP_OK;
}

async::Task<wp_status_t> ClaudeProviderEngine::rename_chat_async(
    std::string chat_id,
    std::string title,
    wp_error_t *err
) {
    std::string base = org_base(err);
    if (base.empty()) co_return WP_ERR_ACCOUNT_PAUSED;
    if (chat_id.empty() || title.empty()) {
        co_return set_error(err, WP_ERR_INVALID_ARG, "chat_id and title must not be empty", "claude");
    }
    json::JsonBuilder jb;
    auto *root = jb.make_root_obj();
    jb.obj_add_str(root, "name", title);
    auto payload = jb.dump();
    HttpRespGuard resp;
    co_return co_await http_send_raw_async(
        transport_.handle,
        "PUT",
        base + "/chat_conversations/" + url_encode(chat_id),
        default_headers(false),
        cookies_,
        *payload,
        true,
        nullptr,
        resp,
        nullptr,
        err
    );
}

async::Task<wp_status_t> ClaudeProviderEngine::delete_chat_async(std::string chat_id, wp_error_t *err) {
    std::string base = org_base(err);
    if (base.empty()) co_return WP_ERR_ACCOUNT_PAUSED;
    if (chat_id.empty()) {
        co_return set_error(err, WP_ERR_INVALID_ARG, "chat_id must not be empty", "claude");
    }
    continuations_.invalidate(chat_id);
    HttpRespGuard resp;
    co_return co_await http_send_raw_async(
        transport_.handle,
        "DELETE",
        base + "/chat_conversations/" + url_encode(chat_id),
        default_headers(false),
        cookies_,
        {},
        true,
        nullptr,
        resp,
        nullptr,
        err
    );
}

async::Task<wp_status_t> ClaudeProviderEngine::list_projects_async(
    std::string,
    std::uint32_t,
    std::string &out_json,
    wp_error_t *err
) {
    std::string base = org_base(err);
    if (base.empty()) co_return WP_ERR_ACCOUNT_PAUSED;
    HttpRespGuard resp;
    wp_status_t rc = co_await http_send_raw_async(
        transport_.handle,
        "GET",
        base + "/projects",
        default_headers(false),
        cookies_,
        {},
        true,
        nullptr,
        resp,
        nullptr,
        err
    );
    if (rc != WP_OK) co_return rc;
    out_json = normalize_page_json(resp.text(), true);
    co_return WP_OK;
}

wp_status_t ClaudeProviderEngine::audio_limits(std::string &out_json, wp_error_t *) {
    out_json =
        R"({"provider":"claude","supported_formats":["pcm16","wav"],"default_sample_rate":16000,"default_channels":1,"supports_live_stream":true})";
    return WP_OK;
}

async::Task<wp_status_t> ClaudeProviderEngine::send_stream_async(
    const wp_chat_send_options_t *opts,
    wp_stream_event_cb on_event,
    transport::BackpressureController *bp,
    void *userdata,
    wp_timing_snapshot_t *out_timing,
    wp_error_t *err
) {
    std::string base = org_base(err);
    if (base.empty()) co_return WP_ERR_ACCOUNT_PAUSED;

    std::string prompt(sv_from_c(opts->prompt));
    if (prompt.empty() && opts->action != WP_ACTION_RETRY) {
        co_return set_error(err, WP_ERR_INVALID_ARG, "Prompt must not be empty", "claude");
    }

    StreamEventEmitter emitter(on_event, userdata);
    emitter.mark_preparing();

    std::string req_chat_id(sv_from_c(opts->chat_id));
    std::string cid = req_chat_id.empty() ? generate_uuid_v4() : req_chat_id;
    std::string parent_uuid;
    std::string project_id(sv_from_c(opts->project_id));
    std::string target_message_id(sv_from_c(opts->target_message_id));
    std::string model_str(sv_from_c(opts->model));
    std::string effort_str(sv_from_c(opts->effort));
    wp_cancel_token_t *cancel_tok = opts->cancel_token;

    if (req_chat_id.empty()) {
        json::JsonBuilder cjb;
        auto *croot = cjb.make_root_obj();
        cjb.obj_add_str(croot, "uuid", cid);
        cjb.obj_add_str(croot, "name", "");
        cjb.obj_add_bool(croot, "is_temporary", opts->temporary != 0);
        if (!project_id.empty()) cjb.obj_add_str(croot, "project_uuid", project_id);
        auto cbody = cjb.dump();
        auto created = co_await http_send_json_async(
            transport_.handle,
            "POST",
            base + "/chat_conversations",
            default_headers(false),
            cookies_,
            *cbody,
            true,
            cancel_tok,
            err
        );
        if (!created.has_value()) {
            emitter.emit_terminal_failure(false);
            co_return err && err->status != WP_OK ? err->status : WP_ERR_REQUEST_NOT_SENT;
        }
        if (auto p = json::JsonDoc::as_str(created->ptr("/current_leaf_message_uuid"))) {
            parent_uuid.assign(*p);
        }
    } else if (opts->action == WP_ACTION_RETRY && prompt.empty()) {
        // Resolve the target (or latest) human prompt + parent UUID so Claude does not reject an empty prompt (HTTP 400).
        std::string chat_json;
        wp_error_t gerr{};
        wp_error_init(&gerr);
        if (co_await get_chat_async(cid, chat_json, &gerr) == WP_OK) {
            if (auto doc = json::JsonDoc::parse(chat_json, nullptr); doc.has_value()) {
                yyjson_val *msgs = yyjson_obj_get(doc->root(), "chat_messages");
                if (yyjson_is_arr(msgs)) {
                    size_t idx = 0, max = yyjson_arr_size(msgs);
                    yyjson_val *m = nullptr;
                    std::string last_human_text;
                    std::string last_human_parent;
                    std::string matched_text;
                    std::string matched_parent;
                    auto extract_msg_text = [](yyjson_val *msg) -> std::string {
                        if (auto t = json::JsonDoc::as_str(yyjson_obj_get(msg, "text")); t && !t->empty()) {
                            return std::string(*t);
                        }
                        std::string out;
                        yyjson_val *content = yyjson_obj_get(msg, "content");
                        if (yyjson_is_arr(content)) {
                            size_t cidx = 0, cmax = yyjson_arr_size(content);
                            yyjson_val *blk = nullptr;
                            yyjson_arr_foreach(content, cidx, cmax, blk) {
                                if (!yyjson_is_obj(blk)) continue;
                                auto ctype = json::JsonDoc::as_str(yyjson_obj_get(blk, "type")).value_or("text");
                                if (ctype != "text") continue;
                                if (auto bt = json::JsonDoc::as_str(yyjson_obj_get(blk, "text")); bt && !bt->empty()) {
                                    if (!out.empty()) out.push_back('\n');
                                    out.append(*bt);
                                }
                            }
                        }
                        return out;
                    };
                    yyjson_arr_foreach(msgs, idx, max, m) {
                        if (!yyjson_is_obj(m)) continue;
                        auto sender = json::JsonDoc::as_str(yyjson_obj_get(m, "sender")).value_or("");
                        auto uuid = json::JsonDoc::as_str(yyjson_obj_get(m, "uuid")).value_or("");
                        std::string text = extract_msg_text(m);
                        auto p_uuid = json::JsonDoc::as_str(yyjson_obj_get(m, "parent_message_uuid")).value_or("");
                        if (sender == "human" && !text.empty()) {
                            last_human_text = text;
                            last_human_parent.assign(p_uuid);
                        }
                        if (!target_message_id.empty() && uuid == target_message_id) {
                            if (sender == "human" && !text.empty()) {
                                matched_text = std::move(text);
                                matched_parent.assign(p_uuid);
                            } else if (!last_human_text.empty()) {
                                matched_text = last_human_text;
                                matched_parent = last_human_parent;
                            }
                            break;
                        }
                    }
                    if (!matched_text.empty()) {
                        prompt = std::move(matched_text);
                        parent_uuid = std::move(matched_parent);
                    } else if (!last_human_text.empty()) {
                        prompt = std::move(last_human_text);
                        parent_uuid = std::move(last_human_parent);
                    }
                }
            }
        }
        wp_error_reset(&gerr);
        if (parent_uuid.empty() && !target_message_id.empty()) {
            parent_uuid = std::move(target_message_id);
        }
    } else if (!target_message_id.empty()) {
        parent_uuid = std::move(target_message_id);
    } else if (auto cached = continuations_.get(cid)) {
        parent_uuid = std::move(*cached);
    }

    struct InlineDoc {
        std::string file_name;
        std::string file_type;
        std::int64_t file_size = 0;
        std::string extracted_content;
    };
    std::vector<InlineDoc> inline_docs;
    std::vector<std::string> uploaded_file_uuids;
    if (opts->attachment_count > 0 && opts->attachments != nullptr) {
        for (size_t i = 0; i < opts->attachment_count; ++i) {
            std::string fname;
            std::string fmime;
            std::vector<std::uint8_t> fbytes;
            if (!read_attachment_input(opts->attachments[i], fname, fmime, fbytes, err)) {
                emitter.emit_terminal_failure(false);
                co_return err && err->status != WP_OK ? err->status : WP_ERR_INVALID_ARG;
            }
            std::string boundary;
            std::string mbody = build_multipart_form_data(
                "file", fname, fmime, fbytes.data(), fbytes.size(), boundary
            );
            std::vector<std::pair<std::string, std::string>> uhdrs = {
                {"accept", "application/json"},
                {"origin", "https://claude.ai"},
                {"referer", "https://claude.ai/"},
                {"content-type", "multipart/form-data; boundary=" + boundary},
            };
            auto udoc = co_await http_send_json_async(
                transport_.handle,
                "POST",
                base + "/convert_document",
                std::move(uhdrs),
                cookies_,
                std::move(mbody),
                true,
                cancel_tok,
                err
            );
            if (!udoc.has_value()) {
                emitter.emit_terminal_failure(false);
                co_return err && err->status != WP_OK ? err->status : WP_ERR_REQUEST_NOT_SENT;
            }
            if (auto u = json::JsonDoc::as_str(udoc->ptr("/file_uuid"))) {
                uploaded_file_uuids.emplace_back(*u);
            } else if (auto uuid = json::JsonDoc::as_str(udoc->ptr("/uuid"))) {
                uploaded_file_uuids.emplace_back(*uuid);
            } else if (auto id = json::JsonDoc::as_str(udoc->ptr("/id"))) {
                uploaded_file_uuids.emplace_back(*id);
            } else if (auto ext = json::JsonDoc::as_str(udoc->ptr("/extracted_content"))) {
                InlineDoc doc;
                doc.file_name = std::string(
                    json::JsonDoc::as_str(udoc->ptr("/file_name")).value_or(fname)
                );
                doc.file_type = std::string(
                    json::JsonDoc::as_str(udoc->ptr("/file_type")).value_or(fmime)
                );
                doc.file_size = json::JsonDoc::as_i64(udoc->ptr("/file_size"))
                                    .value_or(static_cast<std::int64_t>(fbytes.size()));
                doc.extracted_content = std::string(*ext);
                inline_docs.emplace_back(std::move(doc));
            }
        }
    }

    json::JsonBuilder jb;
    auto *root = jb.make_root_obj();
    jb.obj_add_str(root, "prompt", prompt);
    if (!model_str.empty()) jb.obj_add_str(root, "model", model_str);
    jb.obj_add_str(root, "timezone", "UTC");
    auto *atts_arr = jb.new_arr();
    for (const auto &doc : inline_docs) {
        auto *dobj = jb.new_obj();
        jb.obj_add_str(dobj, "file_name", doc.file_name);
        jb.obj_add_str(dobj, "file_type", doc.file_type);
        jb.obj_add_i64(dobj, "file_size", doc.file_size);
        jb.obj_add_str(dobj, "extracted_content", doc.extracted_content);
        jb.arr_append(atts_arr, dobj);
    }
    jb.obj_add_val(root, "attachments", atts_arr);
    auto *files_arr = jb.new_arr();
    for (const auto &fid : uploaded_file_uuids) jb.arr_append_str(files_arr, fid);
    jb.obj_add_val(root, "files", files_arr);
    jb.obj_add_str(root, "rendering_mode", "messages");
    auto *tools_arr = jb.new_arr();
    auto *ws_tool = jb.new_obj();
    jb.obj_add_str(ws_tool, "type", "web_search_v0");
    jb.obj_add_str(ws_tool, "name", "web_search");
    jb.arr_append(tools_arr, ws_tool);
    jb.obj_add_val(root, "tools", tools_arr);
    if (!parent_uuid.empty()) jb.obj_add_str(root, "parent_message_uuid", parent_uuid);
    std::string_view effort(effort_str);
    if (!effort.empty()) {
        size_t colon = effort.find(':');
        if (colon != std::string_view::npos) {
            jb.obj_add_str(root, "effort", effort.substr(0, colon));
            jb.obj_add_str(root, "thinking_mode", effort.substr(colon + 1));
        } else if (effort == "low" || effort == "medium" || effort == "high" ||
                   effort == "xhigh" || effort == "max") {
            jb.obj_add_str(root, "effort", effort);
        } else {
            jb.obj_add_str(root, "thinking_mode", effort);
        }
    }

    auto body_str = jb.dump();
    std::string comp_url = base + "/chat_conversations/" + url_encode(cid) + "/completion";

    struct StreamCtx {
        StreamEventEmitter &emitter;
        wp::core::frames::SseDecoder sse;
        std::string conversation_id;
        std::string response_id;
        std::unordered_map<std::int64_t, std::string> block_types;
        std::unordered_map<std::int64_t, std::string> tool_json;
        bool completed = false;
        wp_status_t frame_rc = WP_OK;
        wp_error_t *out_err = nullptr;
        std::unordered_set<std::string> seen_sources;
    } sctx{
        emitter,
        wp::core::frames::SseDecoder(),
        cid,
        {},
        {},
        {},
        false,
        WP_OK,
        err,
        {},
    };

    auto process_frame = [&](const wp::core::frames::SseEvent &frame) -> int {
        std::string_view raw = frame.data;
        if (raw.empty() || raw == "[DONE]") return 0;

        auto doc = json::JsonDoc::parse(raw, nullptr);
        if (!doc.has_value() || !yyjson_is_obj(doc->root())) {
            sctx.frame_rc = set_error(
                sctx.out_err, WP_ERR_COMPATIBILITY, "Claude returned an invalid SSE event", "claude"
            );
            return 1;
        }
        yyjson_val *root_v = doc->root();
        auto kind = json::JsonDoc::as_str(yyjson_obj_get(root_v, "type"));
        yyjson_val *err_v = yyjson_obj_get(root_v, "error");
        if (kind == "error" || (err_v != nullptr && !yyjson_is_null(err_v))) {
            sctx.frame_rc = classify_claude_stream_error(root_v, sctx.out_err);
            return 1;
        }
        if (kind == "message_start") {
            yyjson_val *msg_v = yyjson_obj_get(root_v, "message");
            if (yyjson_is_obj(msg_v)) {
                auto rid = json::JsonDoc::as_str(yyjson_obj_get(msg_v, "uuid"));
                if (!rid.has_value() || rid->empty()) {
                    rid = json::JsonDoc::as_str(yyjson_obj_get(msg_v, "id"));
                }
                if (rid.has_value() && !rid->empty()) sctx.response_id.assign(*rid);
            }
            return 0;
        }
        if (kind == "content_block_start") {
            std::int64_t index = json::JsonDoc::as_i64(yyjson_obj_get(root_v, "index")).value_or(0);
            yyjson_val *block = yyjson_obj_get(root_v, "content_block");
            if (!yyjson_is_obj(block)) return 0;
            auto btype = json::JsonDoc::as_str(yyjson_obj_get(block, "type")).value_or("");
            sctx.block_types[index] = std::string(btype);
            std::string part_id =
                sctx.response_id.empty() ? std::to_string(index) : (sctx.response_id + ":" + std::to_string(index));

            if (btype == "tool_use" && json::JsonDoc::as_str(yyjson_obj_get(block, "name")) == "present_files") {
                sctx.tool_json[index] = {};
            } else if (btype == "web_search_tool_result" ||
                       (btype == "tool_result" &&
                        json::JsonDoc::as_str(yyjson_obj_get(block, "name")) == "web_search")) {
                if (yyjson_val *c = yyjson_obj_get(block, "content"); yyjson_is_arr(c) && yyjson_arr_size(c) > 0) {
                    size_t idx = 0, max = 0;
                    yyjson_val *item = nullptr;
                    yyjson_arr_foreach(c, idx, max, item) {
                        if (!yyjson_is_obj(item)) continue;
                        std::string_view u = json::JsonDoc::as_str(yyjson_obj_get(item, "url")).value_or("");
                        if (u.empty()) continue;
                        if (sctx.seen_sources.emplace(u).second) {
                            if (!emitter.emit_source(json::JsonDoc::stringify(item))) return 1;
                        }
                    }
                }
            } else if (btype == "text") {
                if (auto t = json::JsonDoc::as_str(yyjson_obj_get(block, "text")); t.has_value() && !t->empty()) {
                    if (!emitter.emit_output_delta(part_id, *t)) return 1;
                }
            } else if (btype == "thinking") {
                if (auto t = json::JsonDoc::as_str(yyjson_obj_get(block, "thinking")); t.has_value() && !t->empty()) {
                    if (!emitter.emit_thinking_delta(part_id, *t)) return 1;
                }
            }
            return 0;
        }
        if (kind == "content_block_delta") {
            std::int64_t index = json::JsonDoc::as_i64(yyjson_obj_get(root_v, "index")).value_or(0);
            yyjson_val *delta = yyjson_obj_get(root_v, "delta");
            if (!yyjson_is_obj(delta)) return 0;
            auto dtype = json::JsonDoc::as_str(yyjson_obj_get(delta, "type")).value_or("");
            std::string part_id =
                sctx.response_id.empty() ? std::to_string(index) : (sctx.response_id + ":" + std::to_string(index));

            if (dtype == "input_json_delta") {
                auto it = sctx.tool_json.find(index);
                if (it != sctx.tool_json.end()) {
                    if (auto pj = json::JsonDoc::as_str(yyjson_obj_get(delta, "partial_json"))) {
                        if (it->second.size() + pj->size() <= 65536) {
                            it->second.append(*pj);
                        } else {
                            sctx.tool_json.erase(it);
                        }
                    }
                }
            } else if (dtype == "citations_delta" || dtype == "citation_start_delta") {
                if (yyjson_val *cit = yyjson_obj_get(delta, "citation"); yyjson_is_obj(cit)) {
                    std::string_view u = json::JsonDoc::as_str(yyjson_obj_get(cit, "url")).value_or("");
                    if (!u.empty() ? sctx.seen_sources.emplace(u).second : true) {
                        if (!emitter.emit_source(json::JsonDoc::stringify(cit))) return 1;
                    }
                }
            } else if (dtype == "thinking_delta" && sctx.block_types[index] == "thinking") {
                if (auto t = json::JsonDoc::as_str(yyjson_obj_get(delta, "thinking")); t.has_value() && !t->empty()) {
                    if (!emitter.emit_thinking_delta(part_id, *t)) return 1;
                }
            } else if (dtype == "text_delta" && sctx.block_types[index] == "text") {
                if (auto t = json::JsonDoc::as_str(yyjson_obj_get(delta, "text")); t.has_value() && !t->empty()) {
                    if (!emitter.emit_output_delta(part_id, *t)) return 1;
                }
            }
            return 0;
        }
        if (kind == "content_block_stop") {
            std::int64_t index = json::JsonDoc::as_i64(yyjson_obj_get(root_v, "index")).value_or(0);
            auto it = sctx.tool_json.find(index);
            if (it != sctx.tool_json.end() && !it->second.empty()) {
                std::string part_id =
                    sctx.response_id.empty() ? std::to_string(index) : (sctx.response_id + ":" + std::to_string(index));
                bool emitted_any = false;
                if (auto pdoc = json::JsonDoc::parse(it->second, nullptr);
                    pdoc.has_value() && yyjson_is_obj(pdoc->root())) {
                    if (yyjson_val *fps = yyjson_obj_get(pdoc->root(), "filepaths"); yyjson_is_arr(fps)) {
                        size_t fi = 0, fm = 0;
                        yyjson_val *fpv = nullptr;
                        yyjson_arr_foreach(fps, fi, fm, fpv) {
                            auto fpsv = json::JsonDoc::as_str(fpv);
                            if (!fpsv.has_value() || fpsv->empty()) continue;
                            std::string dl_url = origin_ + base + "/conversations/" +
                                                 url_encode(sctx.conversation_id) +
                                                 "/wiggle/download-file?path=" + url_encode(*fpsv);
                            size_t sl = fpsv->rfind('/');
                            std::string_view fname =
                                sl == std::string_view::npos ? *fpsv : fpsv->substr(sl + 1);
                            if (fname.empty()) fname = "artifact";
                            json::JsonBuilder ajb;
                            auto *ao = ajb.make_root_obj();
                            ajb.obj_add_str(ao, "id", *fpsv);
                            ajb.obj_add_str(ao, "kind", "document");
                            ajb.obj_add_str(ao, "name", fname);
                            ajb.obj_add_str(ao, "path", *fpsv);
                            ajb.obj_add_str(ao, "url", dl_url);
                            ajb.obj_add_str(ao, "remote_url", dl_url);
                            ajb.obj_add_str(ao, "download_url", dl_url);
                            emitter.emit_artifact(part_id, std::string(fname), ajb.dump().value_or("{}"));
                            emitted_any = true;
                        }
                    }
                }
                if (!emitted_any) {
                    emitter.emit_artifact(part_id, "present_files", it->second);
                }
                sctx.tool_json.erase(it);
            }
            return 0;
        }
        if (kind == "message_stop") {
            sctx.completed = true;
            json::JsonBuilder mjb;
            auto *mobj = mjb.make_root_obj();
            if (!sctx.conversation_id.empty()) {
                mjb.obj_add_str(mobj, "conversation_id", sctx.conversation_id);
            }
            if (!sctx.response_id.empty()) {
                std::string mid = sctx.conversation_id.empty()
                                      ? sctx.response_id
                                      : (sctx.conversation_id + ":" + sctx.response_id);
                mjb.obj_add_str(mobj, "message_id", mid);
            }
            emitter.emit_complete(mjb.dump().value_or("{}"));
        }
        return 0;
    };

    struct Wrap {
        StreamCtx *ctx;
        decltype(process_frame) *fn;
    } wrap{&sctx, &process_frame};

    auto stream_cb = [](wp_bytes_view_t bytes, void *ud) -> int {
        auto *w = static_cast<Wrap *>(ud);
        wp_status_t frc = w->ctx->sse.feed(bytes.data, bytes.len, false, *(w->fn), w->ctx->out_err);
        if (frc != WP_OK) {
            w->ctx->frame_rc = frc;
            return 1;
        }
        return (w->ctx->frame_rc != WP_OK || w->ctx->emitter.aborted()) ? 1 : 0;
    };

    emitter.mark_sending();
    wp_status_t tr_rc = co_await http_stream_async(
        transport_.handle,
        "POST",
        std::move(comp_url),
        default_headers(true),
        cookies_,
        body_str.value_or("{}"),
        true,
        cancel_tok,
        nullptr,
        stream_cb,
        bp,
        &wrap,
        out_timing,
        err
    );
    if (sctx.frame_rc != WP_OK) {
        emitter.emit_terminal_failure(false);
        co_return sctx.frame_rc;
    }
    if (tr_rc != WP_OK) {
        emitter.emit_terminal_failure(tr_rc == WP_ERR_CANCELLED);
        co_return tr_rc;
    }
    if (!emitter.aborted()) {
        wp_status_t fin_rc = sctx.sse.feed(nullptr, 0, true, process_frame, err);
        if (fin_rc != WP_OK) {
            emitter.emit_terminal_failure(false);
            co_return fin_rc;
        }
        if (sctx.frame_rc != WP_OK) {
            emitter.emit_terminal_failure(false);
            co_return sctx.frame_rc;
        }
    }
    if (!emitter.aborted() && !sctx.completed) {
        emitter.emit_terminal_failure(false);
        co_return set_error(err, WP_ERR_STREAM, "Claude stream ended before completion", "claude");
    }
    if (sctx.completed && !sctx.response_id.empty()) {
        continuations_.put(cid, sctx.response_id, sctx.response_id.size());
    }
    co_return emitter.result(err, "claude");
}

async::Task<wp_status_t> ClaudeProviderEngine::get_project_async(
    std::string project_id, std::string &out_json, wp_error_t *err
) {
    std::string base = org_base(err);
    if (base.empty()) co_return WP_ERR_ACCOUNT_PAUSED;
    HttpRespGuard resp;
    std::string pbase = base + "/projects/" + url_encode(project_id);
    wp_status_t rc = co_await http_send_raw_async(
        transport_.handle, "GET", pbase, default_headers(), cookies_, {}, true, nullptr, resp, nullptr, err
    );
    if (rc != WP_OK) co_return rc;
    out_json.assign(resp.text());

    auto pdoc = json::JsonDoc::parse(out_json, nullptr);
    if (pdoc.has_value() && yyjson_is_obj(pdoc->root()) &&
        yyjson_obj_get(pdoc->root(), "docs") == nullptr &&
        yyjson_obj_get(pdoc->root(), "files") == nullptr) {
        HttpRespGuard dresp;
        HttpRespGuard fresp;
        std::string docs_json = "[]";
        std::string files_json = "[]";
        if ((co_await http_send_raw_async(transport_.handle, "GET", pbase + "/docs", default_headers(), cookies_, {},
                                          false, nullptr, dresp, nullptr, nullptr)) == WP_OK &&
            dresp.raw.status_code >= 200 && dresp.raw.status_code < 300) {
            auto ddoc = json::JsonDoc::parse(dresp.text(), nullptr);
            if (ddoc.has_value() && yyjson_is_arr(ddoc->root())) docs_json.assign(dresp.text());
        }
        if ((co_await http_send_raw_async(transport_.handle, "GET", pbase + "/files", default_headers(), cookies_, {},
                                          false, nullptr, fresp, nullptr, nullptr)) == WP_OK &&
            fresp.raw.status_code >= 200 && fresp.raw.status_code < 300) {
            auto fdoc = json::JsonDoc::parse(fresp.text(), nullptr);
            if (fdoc.has_value() && yyjson_is_arr(fdoc->root())) files_json.assign(fresp.text());
        }
        if (out_json.size() >= 2 && out_json.back() == '}') {
            out_json.pop_back();
            out_json += ",\"docs\":" + docs_json + ",\"files\":" + files_json + "}";
        }
    }
    co_return WP_OK;
}

async::Task<wp_status_t> ClaudeProviderEngine::create_project_async(
    std::string name,
    std::string instructions,
    std::string &out_json,
    wp_error_t *err
) {
    std::string base = org_base(err);
    if (base.empty()) co_return WP_ERR_ACCOUNT_PAUSED;
    json::JsonBuilder jb;
    auto *root = jb.make_root_obj();
    jb.obj_add_str(root, "name", name);
    jb.obj_add_str(root, "description", "");
    jb.obj_add_bool(root, "is_private", true);
    jb.obj_add_str(root, "prompt_template", instructions);
    HttpRespGuard resp;
    wp_status_t rc = co_await http_send_raw_async(
        transport_.handle,
        "POST",
        base + "/projects",
        default_headers(),
        cookies_,
        jb.dump().value_or("{}"),
        true,
        nullptr,
        resp,
        nullptr,
        err
    );
    if (rc != WP_OK) co_return rc;
    out_json.assign(resp.text());
    co_return WP_OK;
}

async::Task<wp_status_t> ClaudeProviderEngine::update_project_async(
    std::string project_id,
    std::string name,
    std::string instructions,
    std::string &out_json,
    wp_error_t *err
) {
    std::string base = org_base(err);
    if (base.empty()) co_return WP_ERR_ACCOUNT_PAUSED;
    json::JsonBuilder jb;
    auto *root = jb.make_root_obj();
    if (!name.empty()) jb.obj_add_str(root, "name", name);
    if (!instructions.empty()) jb.obj_add_str(root, "prompt_template", instructions);
    HttpRespGuard resp;
    std::string path = base + "/projects/" + url_encode(project_id);
    wp_status_t rc = co_await http_send_raw_async(
        transport_.handle,
        "PUT",
        std::move(path),
        default_headers(),
        cookies_,
        jb.dump().value_or("{}"),
        true,
        nullptr,
        resp,
        nullptr,
        err
    );
    if (rc != WP_OK) co_return rc;
    out_json.assign(resp.text());
    co_return WP_OK;
}

async::Task<wp_status_t> ClaudeProviderEngine::delete_project_async(std::string project_id, wp_error_t *err) {
    std::string base = org_base(err);
    if (base.empty()) co_return WP_ERR_ACCOUNT_PAUSED;
    HttpRespGuard resp;
    std::string path = base + "/projects/" + url_encode(project_id);
    co_return co_await http_send_raw_async(
        transport_.handle, "DELETE", std::move(path), default_headers(), cookies_, {}, true, nullptr, resp, nullptr, err
    );
}

async::Task<wp_status_t> ClaudeProviderEngine::move_chat_to_project_async(
    std::string chat_id, std::string project_id, wp_error_t *err
) {
    std::string base = org_base(err);
    if (base.empty()) co_return WP_ERR_ACCOUNT_PAUSED;
    {
        json::JsonBuilder mjb;
        auto *mroot = mjb.make_root_obj();
        auto *uuids = mjb.new_arr();
        mjb.arr_append_str(uuids, chat_id);
        mjb.obj_add_val(mroot, "conversation_uuids", uuids);
        if (project_id.empty()) mjb.obj_add_null(mroot, "project_uuid");
        else mjb.obj_add_str(mroot, "project_uuid", project_id);
        HttpRespGuard mresp;
        wp_status_t mrc = co_await http_send_raw_async(
            transport_.handle,
            "POST",
            base + "/chat_conversations/move_many",
            default_headers(),
            cookies_,
            mjb.dump().value_or("{}"),
            false,
            nullptr,
            mresp,
            nullptr,
            err
        );
        if (mrc == WP_OK && mresp.raw.status_code >= 200 && mresp.raw.status_code < 300) {
            co_return WP_OK;
        }
        if (mrc != WP_OK || (mresp.raw.status_code != 404 && mresp.raw.status_code != 405)) {
            if (mrc != WP_OK) co_return mrc;
            wp_status_t st = WP_ERR_PROVIDER;
            if (mresp.raw.status_code == 401 || mresp.raw.status_code == 403) st = WP_ERR_ACCOUNT_PAUSED;
            else if (mresp.raw.status_code == 404) st = WP_ERR_REMOTE_NOT_FOUND;
            else if (mresp.raw.status_code == 429) st = WP_ERR_RATE_LIMITED;
            co_return set_error(
                err, st, "Claude move_chat_to_project failed", "claude", mresp.raw.status_code
            );
        }
    }
    json::JsonBuilder jb;
    auto *root = jb.make_root_obj();
    if (project_id.empty()) jb.obj_add_null(root, "project_uuid");
    else jb.obj_add_str(root, "project_uuid", project_id);
    HttpRespGuard resp;
    std::string path = base + "/chat_conversations/" + url_encode(chat_id);
    co_return co_await http_send_raw_async(
        transport_.handle,
        "PUT",
        std::move(path),
        default_headers(),
        cookies_,
        jb.dump().value_or("{}"),
        true,
        nullptr,
        resp,
        nullptr,
        err
    );
}

async::Task<wp_status_t> ClaudeProviderEngine::list_project_attachments_async(
    std::string project_id, std::string &out_json, wp_error_t *err
) {
    std::string base = org_base(err);
    if (base.empty()) co_return WP_ERR_ACCOUNT_PAUSED;
    std::string pbase = base + "/projects/" + url_encode(project_id);
    HttpRespGuard dresp;
    wp_status_t rc = co_await http_send_raw_async(
        transport_.handle, "GET", pbase + "/docs", default_headers(), cookies_, {}, true, nullptr, dresp, nullptr, err
    );
    if (rc != WP_OK) co_return rc;

    json::JsonBuilder jb;
    auto *arr = jb.make_root_arr();
    auto append_from = [&](std::string_view raw) {
        auto doc = json::JsonDoc::parse(raw, nullptr);
        if (!doc.has_value() || !yyjson_is_arr(doc->root())) return;
        size_t idx = 0, max = 0;
        yyjson_val *item = nullptr;
        yyjson_arr_foreach(doc->root(), idx, max, item) {
            if (yyjson_mut_val *cp = yyjson_val_mut_copy(jb.doc(), item)) jb.arr_append(arr, cp);
        }
    };
    append_from(dresp.text());

    HttpRespGuard fresp;
    if ((co_await http_send_raw_async(transport_.handle, "GET", pbase + "/files", default_headers(), cookies_, {},
                                      false, nullptr, fresp, nullptr, nullptr)) == WP_OK &&
        fresp.raw.status_code >= 200 && fresp.raw.status_code < 300) {
        append_from(fresp.text());
    }
    if (yyjson_mut_arr_size(arr) == 0 || fresp.raw.status_code < 200 || fresp.raw.status_code >= 300) {
        HttpRespGuard presp;
        if ((co_await http_send_raw_async(transport_.handle, "GET", pbase, default_headers(), cookies_, {},
                                          false, nullptr, presp, nullptr, nullptr)) == WP_OK &&
            presp.raw.status_code >= 200 && presp.raw.status_code < 300) {
            if (auto pdoc = json::JsonDoc::parse(presp.text(), nullptr);
                pdoc.has_value() && yyjson_is_obj(pdoc->root())) {
                for (const char *k : {"files", "docs"}) {
                    if (yyjson_val *sub = yyjson_obj_get(pdoc->root(), k); yyjson_is_arr(sub)) {
                        size_t si = 0, sm = 0;
                        yyjson_val *sv = nullptr;
                        yyjson_arr_foreach(sub, si, sm, sv) {
                            if (yyjson_mut_val *cp = yyjson_val_mut_copy(jb.doc(), sv)) jb.arr_append(arr, cp);
                        }
                    }
                }
            }
        }
    }
    out_json = jb.dump().value_or("[]");
    co_return WP_OK;
}

async::Task<wp_status_t> ClaudeProviderEngine::upload_project_attachment_async(
    std::string project_id,
    std::string filename,
    std::string mime_type,
    std::vector<std::uint8_t> data,
    std::string &out_json,
    wp_error_t *err
) {
    std::string base = org_base(err);
    if (base.empty()) co_return WP_ERR_ACCOUNT_PAUSED;
    std::string eff_mime = mime_type.empty() ? std::string("application/octet-stream") : mime_type;
    if ((mime_type.empty() || mime_type == "application/octet-stream") &&
        (filename.ends_with(".txt") || filename.ends_with(".md") || filename.ends_with(".csv") ||
         filename.ends_with(".log"))) {
        eff_mime = "text/plain";
    }
    HttpRespGuard resp;
    if (eff_mime == "text/plain") {
        json::JsonBuilder jb;
        auto *root = jb.make_root_obj();
        jb.obj_add_str(root, "file_name", filename);
        jb.obj_add_str(
            root,
            "content",
            !data.empty() ? std::string_view(reinterpret_cast<const char *>(data.data()), data.size())
                          : std::string_view{}
        );
        std::string path = base + "/projects/" + url_encode(project_id) + "/docs";
        wp_status_t rc = co_await http_send_raw_async(
            transport_.handle,
            "POST",
            std::move(path),
            default_headers(),
            cookies_,
            jb.dump().value_or("{}"),
            true,
            nullptr,
            resp,
            nullptr,
            err
        );
        if (rc != WP_OK) co_return rc;
        out_json.assign(resp.text());
        co_return WP_OK;
    }

    std::string boundary;
    std::string eff_name = filename.empty() ? std::string("attachment.bin") : filename;
    std::string mbody =
        build_multipart_form_data("file", eff_name, eff_mime, data.data(), data.size(), boundary);
    std::vector<std::pair<std::string, std::string>> uhdrs = {
        {"accept", "application/json"},
        {"origin", "https://claude.ai"},
        {"referer", "https://claude.ai/"},
        {"content-type", "multipart/form-data; boundary=" + boundary},
    };
    std::string path = base + "/projects/" + url_encode(project_id) + "/upload";
    wp_status_t rc = co_await http_send_raw_async(
        transport_.handle, "POST", std::move(path), std::move(uhdrs), cookies_, std::move(mbody), true, nullptr, resp, nullptr, err
    );
    if (rc != WP_OK) co_return rc;
    out_json.assign(resp.text());
    co_return WP_OK;
}

async::Task<wp_status_t> ClaudeProviderEngine::delete_project_attachment_async(
    std::string project_id, std::string attachment_id, wp_error_t *err
) {
    std::string base = org_base(err);
    if (base.empty()) co_return WP_ERR_ACCOUNT_PAUSED;
    std::string pbase = base + "/projects/" + url_encode(project_id);
    HttpRespGuard resp;
    wp_status_t rc = co_await http_send_raw_async(
        transport_.handle,
        "DELETE",
        pbase + "/docs/" + url_encode(attachment_id),
        default_headers(),
        cookies_,
        {},
        false,
        nullptr,
        resp,
        nullptr,
        err
    );
    if (rc == WP_OK && resp.raw.status_code >= 200 && resp.raw.status_code < 300) co_return WP_OK;

    std::string target_file_uuid(attachment_id);
    HttpRespGuard list_resp;
    if ((co_await http_send_raw_async(
            transport_.handle,
            "GET",
            pbase + "/files",
            default_headers(),
            cookies_,
            {},
            false,
            nullptr,
            list_resp,
            nullptr,
            nullptr
        )) == WP_OK &&
        list_resp.raw.status_code >= 200 && list_resp.raw.status_code < 300) {
        if (auto fdoc = json::JsonDoc::parse(list_resp.text(), nullptr);
            fdoc.has_value() && yyjson_is_arr(fdoc->root())) {
            size_t i = 0, m = 0;
            yyjson_val *item = nullptr;
            yyjson_arr_foreach(fdoc->root(), i, m, item) {
                if (!yyjson_is_obj(item)) continue;
                auto uuid = json::JsonDoc::as_str(yyjson_obj_get(item, "uuid"));
                auto id = json::JsonDoc::as_str(yyjson_obj_get(item, "id"));
                auto fuuid = json::JsonDoc::as_str(yyjson_obj_get(item, "file_uuid"));
                if ((uuid && *uuid == attachment_id) || (id && *id == attachment_id) ||
                    (fuuid && *fuuid == attachment_id)) {
                    if (fuuid && !fuuid->empty()) {
                        target_file_uuid = std::string(*fuuid);
                    }
                    break;
                }
            }
        }
    }

    json::JsonBuilder jb;
    auto *root = jb.make_root_obj();
    auto *uuids = jb.new_arr();
    jb.arr_append_str(uuids, target_file_uuid);
    jb.obj_add_val(root, "file_uuids", uuids);
    HttpRespGuard dm_resp;
    wp_status_t dm_rc = co_await http_send_raw_async(
        transport_.handle,
        "POST",
        pbase + "/files/delete_many",
        default_headers(),
        cookies_,
        jb.dump().value_or("{}"),
        false,
        nullptr,
        dm_resp,
        nullptr,
        nullptr
    );
    if (dm_rc == WP_OK && dm_resp.raw.status_code >= 200 && dm_resp.raw.status_code < 300) {
        co_return WP_OK;
    }

    HttpRespGuard fresp;
    co_return co_await http_send_raw_async(
        transport_.handle,
        "DELETE",
        pbase + "/files/" + url_encode(attachment_id),
        default_headers(),
        cookies_,
        {},
        true,
        nullptr,
        fresp,
        nullptr,
        err
    );
}

async::Task<wp_status_t> ClaudeProviderEngine::download_resource_async(
    std::string chat_id,
    std::string resource_uri,
    std::vector<std::uint8_t> &out_bytes,
    std::string &out_mime_type,
    wp_error_t *err
) {
    std::string resolved_uri = std::move(resource_uri);
    if (resolved_uri.starts_with("sandbox:") || resolved_uri.starts_with("computer:")) {
        size_t c = resolved_uri.find(':');
        resolved_uri = resolved_uri.substr(c + 1);
    }
    if (resolved_uri.starts_with("/mnt/user-data/") && !chat_id.empty()) {
        std::string base = org_base(err);
        if (base.empty()) co_return WP_ERR_ACCOUNT_PAUSED;
        resolved_uri = origin_ + base + "/conversations/" + url_encode(chat_id) +
                       "/wiggle/download-file?path=" + url_encode(resolved_uri);
    }

    HttpRespGuard resp;
    wp_transport_t *dl_tr = transport_.handle;
    TransportGuard ext_tr;
    std::vector<std::pair<std::string, std::string>> dl_hdrs = default_headers();
    std::map<std::string, std::string> dl_cookies = cookies_;
    auto target_origin = extract_http_origin(resolved_uri);
    if (target_origin.has_value() && *target_origin != origin_) {
        wp_transport_config_t dcfg{};
        wp_transport_config_init(&dcfg);
        wp_status_t crc = wp_transport_create(
            nullptr, c_from_sv(*target_origin), &dcfg, nullptr, &ext_tr.handle, err
        );
        if (crc != WP_OK) co_return crc;
        dl_tr = ext_tr.handle;
        dl_hdrs = {{"accept", "*/*"}};
        dl_cookies.clear();
    }
    wp_status_t rc = co_await http_send_raw_async(
        dl_tr,
        "GET",
        std::move(resolved_uri),
        std::move(dl_hdrs),
        std::move(dl_cookies),
        {},
        true,
        nullptr,
        resp,
        nullptr,
        err
    );
    if (rc != WP_OK) co_return rc;
    if (resp.raw.body.data && resp.raw.body.len > 0) {
        out_bytes.assign(resp.raw.body.data, resp.raw.body.data + resp.raw.body.len);
    }
    wp_str_view_t ct = wp_http_response_header(&resp.raw, c_from_sv("content-type"));
    out_mime_type = (ct.data && ct.len > 0) ? std::string(ct.data, ct.len)
                                            : std::string("application/octet-stream");
    co_return WP_OK;
}

async::Task<wp_status_t> ClaudeProviderEngine::verify_account_async(std::string &out_json, wp_error_t *err) {
    HttpRespGuard resp;
    wp_status_t rc = co_await http_send_raw_async(
        transport_.handle, "GET", "/api/organizations", default_headers(), cookies_, {}, true,
        nullptr, resp, nullptr, err
    );
    if (rc != WP_OK) co_return rc;
    out_json.assign(resp.text());
    co_return WP_OK;
}

async::Task<wp_status_t> ClaudeProviderEngine::list_project_chats_async(
    std::string project_id,
    std::uint32_t limit,
    std::string cursor,
    std::string &out_json,
    wp_error_t *err
) {
    std::string base = org_base(err);
    if (base.empty()) co_return WP_ERR_ACCOUNT_PAUSED;
    std::string pbase = base + "/projects/" + url_encode(project_id);
    HttpRespGuard resp;
    wp_status_t rc = co_await http_send_raw_async(
        transport_.handle,
        "GET",
        pbase + "/conversations",
        default_headers(),
        cookies_,
        {},
        false,
        nullptr,
        resp,
        nullptr,
        err
    );
    if (rc == WP_OK && resp.raw.status_code >= 200 && resp.raw.status_code < 300) {
        out_json = normalize_page_json(resp.text(), false);
        co_return WP_OK;
    }
    if (rc != WP_OK || resp.raw.status_code != 404) {
        if (rc != WP_OK) co_return rc;
        wp_status_t st = WP_ERR_PROVIDER;
        if (resp.raw.status_code == 401 || resp.raw.status_code == 403) st = WP_ERR_ACCOUNT_PAUSED;
        else if (resp.raw.status_code == 429) st = WP_ERR_RATE_LIMITED;
        co_return set_error(err, st, "Claude list_project_chats failed", "claude", resp.raw.status_code);
    }
    std::string path =
        pbase + "/conversations_v2?limit=" + std::to_string(limit > 0 ? limit : 50u);
    if (!cursor.empty()) path += "&cursor=" + url_encode(cursor);
    HttpRespGuard v2_resp;
    rc = co_await http_send_raw_async(
        transport_.handle, "GET", std::move(path), default_headers(), cookies_, {}, true, nullptr, v2_resp, nullptr,
        err
    );
    if (rc != WP_OK) co_return rc;
    out_json = normalize_page_json(v2_resp.text(), false);
    co_return WP_OK;
}

async::Task<wp_status_t> ClaudeProviderEngine::project_options_async(std::string &out_json, wp_error_t *) {
    out_json =
        R"({"fields":["name","instructions"],"sources":[{"id":"text","title":"Text"},{"id":"file","title":"File","accept":"*/*"}],"remove_sources":true})";
    co_return WP_OK;
}

wp_status_t ClaudeProviderEngine::speech_auth_context(
    wp::core::audio::SpeechAuthContext &out, wp_error_t *err
) {
    std::string org;
    {
        std::lock_guard<std::mutex> lock(mu_);
        org = org_uuid_;
    }
    if (org.empty()) {
        std::string b = org_base(err);
        if (b.empty()) return WP_ERR_ACCOUNT_PAUSED;
        std::lock_guard<std::mutex> lock(mu_);
        org = org_uuid_;
    }
    out.provider = WP_PROVIDER_CLAUDE;
    out.origin = origin_;
    out.organization_uuid = org;
    out.cookies = cookies_;
    out.transport = transport_.handle;
    wp_transport_config_init(&out.transport_cfg);
    return WP_OK;
}

}  // namespace wp::core::providers
