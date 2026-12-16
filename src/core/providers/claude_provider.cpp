#include "core/providers/claude_provider.hpp"

#include <unordered_map>

#include "core/error.hpp"
#include "core/frames/sse_decoder.hpp"
#include "core/json/json.hpp"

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

wp_status_t ClaudeProviderEngine::open(wp_error_t *err) {
    auto doc = http_send_json(
        transport_.handle, "GET", "/api/bootstrap", default_headers(false), cookies_, {}, true, nullptr, err
    );
    if (!doc.has_value()) {
        return err && err->status != WP_OK ? err->status : WP_ERR_ACCOUNT_PAUSED;
    }

    yyjson_val *account = doc->ptr("/account");
    yyjson_val *memberships = yyjson_is_obj(account) ? yyjson_obj_get(account, "memberships") : nullptr;
    if (!yyjson_is_arr(memberships)) {
        return set_error(err, WP_ERR_ACCOUNT_PAUSED, "Claude session could not be verified", "claude");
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
            return set_error(
                err, WP_ERR_ACCOUNT_PAUSED, "Claude workspace selection is invalid", "claude"
            );
        }
    }

    std::lock_guard<std::mutex> lock(mu_);
    org_uuid_ = std::move(matched);
    return WP_OK;
}

wp_status_t ClaudeProviderEngine::close(wp_error_t *) {
    {
        std::lock_guard<std::mutex> lock(mu_);
        org_uuid_.clear();
    }
    catalog_.clear();
    continuations_.clear();
    return WP_OK;
}

wp_status_t ClaudeProviderEngine::list_models(
    bool force_refresh,
    std::string &out_json,
    wp_error_t *err
) {
    return catalog_.load(force_refresh, "claude", out_json, err, [&](HttpRespGuard &resp, wp_error_t *error) {
        const auto base = org_base(error);
        if (base.empty()) return WP_ERR_ACCOUNT_PAUSED;
        return http_send_raw(
            transport_.handle, "GET", base + "/model_selector/chat", default_headers(false),
            cookies_, {}, true, nullptr, resp, nullptr, error
        );
    });
}

wp_status_t ClaudeProviderEngine::list_chats(
    std::string_view cursor,
    std::uint32_t limit,
    std::string &out_json,
    wp_error_t *err
) {
    std::string base = org_base(err);
    if (base.empty()) return WP_ERR_ACCOUNT_PAUSED;
    std::uint32_t lim = limit == 0 ? 50u : limit;
    std::string off = cursor.empty() ? "0" : std::string(cursor);
    std::string path = base + "/chat_conversations?limit=" + std::to_string(lim) + "&offset=" + url_encode(off);
    HttpRespGuard resp;
    wp_status_t rc = http_send_raw(
        transport_.handle, "GET", path, default_headers(false), cookies_, {}, true, nullptr, resp, nullptr, err
    );
    if (rc != WP_OK) return rc;
    out_json.assign(resp.text());
    return WP_OK;
}

wp_status_t ClaudeProviderEngine::get_chat(
    std::string_view chat_id,
    std::string &out_json,
    wp_error_t *err
) {
    std::string base = org_base(err);
    if (base.empty()) return WP_ERR_ACCOUNT_PAUSED;
    if (chat_id.empty()) {
        return set_error(err, WP_ERR_INVALID_ARG, "chat_id must not be empty", "claude");
    }
    std::string path =
        base + "/chat_conversations/" + url_encode(chat_id) +
        "?tree=True&rendering_mode=messages&render_all_tools=true";
    HttpRespGuard resp;
    wp_status_t rc = http_send_raw(
        transport_.handle, "GET", path, default_headers(false), cookies_, {}, true, nullptr, resp, nullptr, err
    );
    if (rc != WP_OK) return rc;
    out_json.assign(resp.text());
    return WP_OK;
}

wp_status_t ClaudeProviderEngine::rename_chat(
    std::string_view chat_id,
    std::string_view title,
    wp_error_t *err
) {
    std::string base = org_base(err);
    if (base.empty()) return WP_ERR_ACCOUNT_PAUSED;
    if (chat_id.empty() || title.empty()) {
        return set_error(err, WP_ERR_INVALID_ARG, "chat_id and title must not be empty", "claude");
    }
    json::JsonBuilder jb;
    auto *root = jb.make_root_obj();
    jb.obj_add_str(root, "name", title);
    auto payload = jb.dump();
    HttpRespGuard resp;
    return http_send_raw(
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

wp_status_t ClaudeProviderEngine::delete_chat(std::string_view chat_id, wp_error_t *err) {
    std::string base = org_base(err);
    if (base.empty()) return WP_ERR_ACCOUNT_PAUSED;
    if (chat_id.empty()) {
        return set_error(err, WP_ERR_INVALID_ARG, "chat_id must not be empty", "claude");
    }
    continuations_.invalidate(std::string(chat_id));
    HttpRespGuard resp;
    return http_send_raw(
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

wp_status_t ClaudeProviderEngine::list_projects(
    std::string_view,
    std::uint32_t,
    std::string &out_json,
    wp_error_t *err
) {
    std::string base = org_base(err);
    if (base.empty()) return WP_ERR_ACCOUNT_PAUSED;
    HttpRespGuard resp;
    wp_status_t rc = http_send_raw(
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
    if (rc != WP_OK) return rc;
    out_json.assign(resp.text());
    return WP_OK;
}

wp_status_t ClaudeProviderEngine::audio_limits(std::string &out_json, wp_error_t *) {
    out_json =
        R"({"provider":"claude","supported_formats":["pcm16","wav"],"default_sample_rate":16000,"default_channels":1,"supports_live_stream":true})";
    return WP_OK;
}

wp_status_t ClaudeProviderEngine::send_stream(
    const wp_chat_send_options_t *opts,
    wp_stream_event_cb on_event,
    void *userdata,
    wp_timing_snapshot_t *out_timing,
    wp_error_t *err
) {
    std::string base = org_base(err);
    if (base.empty()) return WP_ERR_ACCOUNT_PAUSED;

    std::string_view prompt = sv_from_c(opts->prompt);
    if (prompt.empty() && opts->action != WP_ACTION_RETRY) {
        return set_error(err, WP_ERR_INVALID_ARG, "Prompt must not be empty", "claude");
    }

    StreamEventEmitter emitter(on_event, userdata);
    emitter.mark_preparing();

    std::string cid = sv_from_c(opts->chat_id).empty() ? generate_uuid_v4() : std::string(sv_from_c(opts->chat_id));
    std::string parent_uuid;
    std::string_view project_id = sv_from_c(opts->project_id);

    if (sv_from_c(opts->chat_id).empty()) {
        json::JsonBuilder cjb;
        auto *croot = cjb.make_root_obj();
        cjb.obj_add_str(croot, "uuid", cid);
        cjb.obj_add_str(croot, "name", "");
        cjb.obj_add_bool(croot, "is_temporary", opts->temporary != 0);
        if (!project_id.empty()) cjb.obj_add_str(croot, "project_uuid", project_id);
        auto cbody = cjb.dump();
        auto created = http_send_json(
            transport_.handle,
            "POST",
            base + "/chat_conversations",
            default_headers(false),
            cookies_,
            *cbody,
            true,
            opts->cancel_token,
            err
        );
        if (!created.has_value()) {
            emitter.emit_terminal_failure(false);
            return err && err->status != WP_OK ? err->status : WP_ERR_REQUEST_NOT_SENT;
        }
        if (auto p = json::JsonDoc::as_str(created->ptr("/current_leaf_message_uuid"))) {
            parent_uuid.assign(*p);
        }
    } else if (!sv_from_c(opts->target_message_id).empty()) {
        parent_uuid.assign(sv_from_c(opts->target_message_id));
    } else if (auto cached = continuations_.get(cid)) {
        parent_uuid = std::move(*cached);
    }

    std::vector<std::string> uploaded_file_uuids;
    if (opts->attachment_count > 0 && opts->attachments != nullptr) {
        for (size_t i = 0; i < opts->attachment_count; ++i) {
            std::string fname;
            std::string fmime;
            std::vector<std::uint8_t> fbytes;
            if (!read_attachment_input(opts->attachments[i], fname, fmime, fbytes, err)) {
                emitter.emit_terminal_failure(false);
                return err && err->status != WP_OK ? err->status : WP_ERR_INVALID_ARG;
            }
            std::string boundary;
            std::string mbody = build_multipart_form_data(
                "file", fname, fmime, fbytes.data(), fbytes.size(), boundary
            );
            auto uhdrs = default_headers(false);
            uhdrs.emplace_back("content-type", "multipart/form-data; boundary=" + boundary);
            auto udoc = http_send_json(
                transport_.handle,
                "POST",
                base + "/convert_document",
                uhdrs,
                cookies_,
                mbody,
                true,
                opts->cancel_token,
                err
            );
            if (!udoc.has_value()) {
                emitter.emit_terminal_failure(false);
                return err && err->status != WP_OK ? err->status : WP_ERR_REQUEST_NOT_SENT;
            }
            if (auto u = json::JsonDoc::as_str(udoc->ptr("/file_uuid"))) {
                uploaded_file_uuids.emplace_back(*u);
            } else if (auto id = json::JsonDoc::as_str(udoc->ptr("/id"))) {
                uploaded_file_uuids.emplace_back(*id);
            }
        }
    }

    json::JsonBuilder jb;
    auto *root = jb.make_root_obj();
    jb.obj_add_str(root, "prompt", prompt);
    if (!sv_from_c(opts->model).empty()) jb.obj_add_str(root, "model", sv_from_c(opts->model));
    jb.obj_add_str(root, "timezone", "UTC");
    jb.obj_add_val(root, "attachments", jb.new_arr());
    auto *files_arr = jb.new_arr();
    for (const auto &fid : uploaded_file_uuids) jb.arr_append_str(files_arr, fid);
    jb.obj_add_val(root, "files", files_arr);
    jb.obj_add_str(root, "rendering_mode", "messages");
    if (!parent_uuid.empty()) jb.obj_add_str(root, "parent_message_uuid", parent_uuid);
    if (!sv_from_c(opts->effort).empty()) jb.obj_add_str(root, "thinking_mode", sv_from_c(opts->effort));

    auto body_str = jb.dump();
    const auto hdrs = default_headers(true);
    std::vector<wp_kv_t> hkv;
    for (const auto &[k, v] : hdrs) hkv.push_back(wp_kv_t{c_from_sv(k), c_from_sv(v)});
    std::vector<wp_kv_t> ckv;
    for (const auto &[k, v] : cookies_) ckv.push_back(wp_kv_t{c_from_sv(k), c_from_sv(v)});

    std::string comp_url = base + "/chat_conversations/" + url_encode(cid) + "/completion";
    wp_http_request_t req{};
    wp_http_request_init(&req);
    req.method = c_from_sv("POST");
    req.url = c_from_sv(comp_url);
    req.headers = wp_kv_list_t{hkv.data(), hkv.size()};
    req.cookies = wp_kv_list_t{ckv.empty() ? nullptr : ckv.data(), ckv.size()};
    req.body = wp_bytes_view_t{reinterpret_cast<const uint8_t *>(body_str->data()), body_str->size()};
    req.check_status = 1;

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
        if (kind == "error" || yyjson_obj_get(root_v, "error") != nullptr) {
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
                    if (!emitter.emit_source(json::JsonDoc::stringify(c))) return 1;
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
                if (yyjson_val *cit = yyjson_obj_get(delta, "citation")) {
                    if (!emitter.emit_source(json::JsonDoc::stringify(cit))) return 1;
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
                emitter.emit_artifact(part_id, "present_files", it->second);
                sctx.tool_json.erase(it);
            }
            return 0;
        }
        if (kind == "message_stop") {
            sctx.completed = true;
            std::string meta = "{\"conversation_id\":\"" + sctx.conversation_id + "\"}";
            emitter.emit_complete(meta);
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
    wp_status_t tr_rc = wp_transport_stream(
        transport_.handle, &req, opts->cancel_token, nullptr, stream_cb, &wrap, out_timing, err
    );
    if (sctx.frame_rc != WP_OK) {
        emitter.emit_terminal_failure(false);
        return sctx.frame_rc;
    }
    if (tr_rc != WP_OK) {
        emitter.emit_terminal_failure(tr_rc == WP_ERR_CANCELLED);
        return tr_rc;
    }
    if (!emitter.aborted()) {
        wp_status_t fin_rc = sctx.sse.feed(nullptr, 0, true, process_frame, err);
        if (fin_rc != WP_OK) {
            emitter.emit_terminal_failure(false);
            return fin_rc;
        }
        if (sctx.frame_rc != WP_OK) {
            emitter.emit_terminal_failure(false);
            return sctx.frame_rc;
        }
    }
    if (!emitter.aborted() && !sctx.completed) {
        emitter.emit_terminal_failure(false);
        return set_error(err, WP_ERR_STREAM, "Claude stream ended before completion", "claude");
    }
    if (sctx.completed && !sctx.response_id.empty()) {
        continuations_.put(cid, sctx.response_id, sctx.response_id.size());
    }
    return emitter.result(err, "claude");
}

wp_status_t ClaudeProviderEngine::get_project(
    std::string_view project_id, std::string &out_json, wp_error_t *err
) {
    std::string base = org_base(err);
    if (base.empty()) return WP_ERR_ACCOUNT_PAUSED;
    HttpRespGuard resp;
    std::string path = base + "/projects/" + url_encode(project_id);
    wp_status_t rc = http_send_raw(
        transport_.handle, "GET", path, default_headers(), cookies_, {}, true, nullptr, resp, nullptr, err
    );
    if (rc != WP_OK) return rc;
    out_json.assign(resp.text());
    return WP_OK;
}

wp_status_t ClaudeProviderEngine::create_project(
    std::string_view name,
    std::string_view instructions,
    std::string &out_json,
    wp_error_t *err
) {
    std::string base = org_base(err);
    if (base.empty()) return WP_ERR_ACCOUNT_PAUSED;
    json::JsonBuilder jb;
    auto *root = jb.make_root_obj();
    jb.obj_add_str(root, "name", name);
    jb.obj_add_str(root, "prompt_template", instructions);
    HttpRespGuard resp;
    wp_status_t rc = http_send_raw(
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
    if (rc != WP_OK) return rc;
    out_json.assign(resp.text());
    return WP_OK;
}

wp_status_t ClaudeProviderEngine::update_project(
    std::string_view project_id,
    std::string_view name,
    std::string_view instructions,
    std::string &out_json,
    wp_error_t *err
) {
    std::string base = org_base(err);
    if (base.empty()) return WP_ERR_ACCOUNT_PAUSED;
    json::JsonBuilder jb;
    auto *root = jb.make_root_obj();
    if (!name.empty()) jb.obj_add_str(root, "name", name);
    if (!instructions.empty()) jb.obj_add_str(root, "prompt_template", instructions);
    HttpRespGuard resp;
    std::string path = base + "/projects/" + url_encode(project_id);
    wp_status_t rc = http_send_raw(
        transport_.handle,
        "PUT",
        path,
        default_headers(),
        cookies_,
        jb.dump().value_or("{}"),
        true,
        nullptr,
        resp,
        nullptr,
        err
    );
    if (rc != WP_OK) return rc;
    out_json.assign(resp.text());
    return WP_OK;
}

wp_status_t ClaudeProviderEngine::delete_project(std::string_view project_id, wp_error_t *err) {
    std::string base = org_base(err);
    if (base.empty()) return WP_ERR_ACCOUNT_PAUSED;
    HttpRespGuard resp;
    std::string path = base + "/projects/" + url_encode(project_id);
    return http_send_raw(
        transport_.handle, "DELETE", path, default_headers(), cookies_, {}, true, nullptr, resp, nullptr, err
    );
}

wp_status_t ClaudeProviderEngine::move_chat_to_project(
    std::string_view chat_id, std::string_view project_id, wp_error_t *err
) {
    std::string base = org_base(err);
    if (base.empty()) return WP_ERR_ACCOUNT_PAUSED;
    json::JsonBuilder jb;
    auto *root = jb.make_root_obj();
    if (project_id.empty()) jb.obj_add_null(root, "project_uuid");
    else jb.obj_add_str(root, "project_uuid", project_id);
    HttpRespGuard resp;
    std::string path = base + "/chat_conversations/" + url_encode(chat_id);
    return http_send_raw(
        transport_.handle,
        "PUT",
        path,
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

wp_status_t ClaudeProviderEngine::list_project_attachments(
    std::string_view project_id, std::string &out_json, wp_error_t *err
) {
    std::string base = org_base(err);
    if (base.empty()) return WP_ERR_ACCOUNT_PAUSED;
    HttpRespGuard resp;
    std::string path = base + "/projects/" + url_encode(project_id) + "/docs";
    wp_status_t rc = http_send_raw(
        transport_.handle, "GET", path, default_headers(), cookies_, {}, true, nullptr, resp, nullptr, err
    );
    if (rc != WP_OK) return rc;
    out_json.assign(resp.text());
    return WP_OK;
}

wp_status_t ClaudeProviderEngine::upload_project_attachment(
    std::string_view project_id,
    std::string_view filename,
    std::string_view,
    const std::uint8_t *data,
    size_t len,
    std::string &out_json,
    wp_error_t *err
) {
    std::string base = org_base(err);
    if (base.empty()) return WP_ERR_ACCOUNT_PAUSED;
    json::JsonBuilder jb;
    auto *root = jb.make_root_obj();
    jb.obj_add_str(root, "file_name", filename);
    jb.obj_add_str(
        root,
        "content",
        (data && len > 0) ? std::string_view(reinterpret_cast<const char *>(data), len)
                          : std::string_view{}
    );
    HttpRespGuard resp;
    std::string path = base + "/projects/" + url_encode(project_id) + "/docs";
    wp_status_t rc = http_send_raw(
        transport_.handle,
        "POST",
        path,
        default_headers(),
        cookies_,
        jb.dump().value_or("{}"),
        true,
        nullptr,
        resp,
        nullptr,
        err
    );
    if (rc != WP_OK) return rc;
    out_json.assign(resp.text());
    return WP_OK;
}

wp_status_t ClaudeProviderEngine::delete_project_attachment(
    std::string_view project_id, std::string_view attachment_id, wp_error_t *err
) {
    std::string base = org_base(err);
    if (base.empty()) return WP_ERR_ACCOUNT_PAUSED;
    HttpRespGuard resp;
    std::string path =
        base + "/projects/" + url_encode(project_id) + "/docs/" + url_encode(attachment_id);
    return http_send_raw(
        transport_.handle, "DELETE", path, default_headers(), cookies_, {}, true, nullptr, resp, nullptr, err
    );
}

wp_status_t ClaudeProviderEngine::download_resource(
    std::string_view,
    std::string_view resource_uri,
    std::vector<std::uint8_t> &out_bytes,
    std::string &out_mime_type,
    wp_error_t *err
) {
    HttpRespGuard resp;
    wp_status_t rc = http_send_raw(
        transport_.handle,
        "GET",
        resource_uri,
        default_headers(),
        cookies_,
        {},
        true,
        nullptr,
        resp,
        nullptr,
        err
    );
    if (rc != WP_OK) return rc;
    if (resp.raw.body.data && resp.raw.body.len > 0) {
        out_bytes.assign(resp.raw.body.data, resp.raw.body.data + resp.raw.body.len);
    }
    wp_str_view_t ct = wp_http_response_header(&resp.raw, c_from_sv("content-type"));
    out_mime_type = (ct.data && ct.len > 0) ? std::string(ct.data, ct.len)
                                            : std::string("application/octet-stream");
    return WP_OK;
}

wp_status_t ClaudeProviderEngine::verify_account(std::string &out_json, wp_error_t *err) {
    HttpRespGuard resp;
    wp_status_t rc = http_send_raw(
        transport_.handle, "GET", "/api/organizations", default_headers(), cookies_, {}, true,
        nullptr, resp, nullptr, err
    );
    if (rc != WP_OK) return rc;
    out_json.assign(resp.text());
    return WP_OK;
}

wp_status_t ClaudeProviderEngine::list_project_chats(
    std::string_view project_id,
    std::uint32_t limit,
    std::string_view cursor,
    std::string &out_json,
    wp_error_t *err
) {
    std::string base = org_base(err);
    if (base.empty()) return WP_ERR_ACCOUNT_PAUSED;
    std::string path = base + "/projects/" + url_encode(project_id) + "/conversations_v2?limit=" +
                       std::to_string(limit > 0 ? limit : 50u);
    if (!cursor.empty()) path += "&cursor=" + url_encode(cursor);
    HttpRespGuard resp;
    wp_status_t rc = http_send_raw(
        transport_.handle, "GET", path, default_headers(), cookies_, {}, true, nullptr, resp, nullptr,
        err
    );
    if (rc != WP_OK) return rc;
    out_json.assign(resp.text());
    return WP_OK;
}

wp_status_t ClaudeProviderEngine::project_options(std::string &out_json, wp_error_t *) {
    out_json =
        R"({"fields":["name","instructions"],"sources":[{"id":"text","title":"Text"},{"id":"file","title":"File","accept":"*/*"}],"remove_sources":true})";
    return WP_OK;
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
