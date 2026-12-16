#include "core/providers/chatgpt_provider.hpp"

#include <unordered_map>

#include "core/error.hpp"
#include "core/frames/sse_decoder.hpp"
#include "core/json/json.hpp"

namespace wp::core::providers {

namespace {

wp_status_t classify_chatgpt_stream_error(
    yyjson_val *root,
    bool prefer_chat_limit,
    wp_error_t *err
) {
    yyjson_val *err_val = yyjson_obj_get(root, "error");
    yyjson_val *detail_val = yyjson_is_obj(err_val) ? yyjson_obj_get(err_val, "detail") : nullptr;
    if (detail_val == nullptr) detail_val = yyjson_obj_get(root, "detail");

    std::string code;
    if (yyjson_is_obj(err_val)) {
        if (auto c = json::JsonDoc::as_str(yyjson_obj_get(err_val, "code"))) code = ascii_lower(*c);
    }
    if (code.empty() && yyjson_is_obj(detail_val)) {
        if (auto c = json::JsonDoc::as_str(yyjson_obj_get(detail_val, "code"))) code = ascii_lower(*c);
    }
    if (code.empty()) {
        if (auto c = json::JsonDoc::as_str(yyjson_obj_get(root, "code"))) code = ascii_lower(*c);
    }

    std::string msg;
    auto append_msg = [&](yyjson_val *v) {
        if (auto s = json::JsonDoc::as_str(v)) {
            if (!s->empty()) {
                if (!msg.empty()) msg.push_back(' ');
                msg.append(*s);
            }
        }
    };
    if (yyjson_is_str(err_val)) append_msg(err_val);
    else if (yyjson_is_obj(err_val)) append_msg(yyjson_obj_get(err_val, "message"));
    if (yyjson_is_str(detail_val)) append_msg(detail_val);
    else if (yyjson_is_obj(detail_val)) append_msg(yyjson_obj_get(detail_val, "message"));
    append_msg(yyjson_obj_get(root, "message"));
    std::string low_msg = ascii_lower(msg);

    if (code == "context_length_exceeded" || code == "conversation_limit" ||
        code == "conversation_length_limit" || code == "max_conversation_length" ||
        low_msg.find("context length exceeded") != std::string::npos ||
        low_msg.find("maximum length") != std::string::npos ||
        low_msg.find("conversation is too long") != std::string::npos ||
        low_msg.find("conversation has reached") != std::string::npos ||
        low_msg.find("start a new conversation") != std::string::npos ||
        low_msg.find("start a new chat") != std::string::npos) {
        return set_error(
            err,
            WP_ERR_CHAT_RATE_LIMIT,
            "ChatGPT chat limit reached. Start a new chat to continue.",
            "ChatGPT",
            0,
            -1,
            WP_TRISTATE_FALSE
        );
    }
    if (code == "message_length_exceeds_limit" ||
        low_msg.find("message you submitted was too long") != std::string::npos) {
        if (prefer_chat_limit) {
            return set_error(
                err,
                WP_ERR_CHAT_RATE_LIMIT,
                "ChatGPT chat limit reached. Start a new chat to continue.",
                "ChatGPT",
                0,
                -1,
                WP_TRISTATE_FALSE
            );
        }
        return set_error(
            err,
            WP_ERR_PROMPT_TOO_LONG,
            "ChatGPT prompt exceeds the maximum allowed length.",
            "ChatGPT",
            0,
            -1,
            WP_TRISTATE_FALSE
        );
    }
    if (code == "prompt_too_long" || code == "message_too_long" ||
        low_msg.find("message is too long") != std::string::npos ||
        low_msg.find("prompt is too long") != std::string::npos) {
        return set_error(
            err,
            WP_ERR_PROMPT_TOO_LONG,
            "ChatGPT prompt exceeds the maximum allowed length.",
            "ChatGPT",
            0,
            -1,
            WP_TRISTATE_FALSE
        );
    }
    if (code.find("rate_limit") != std::string::npos ||
        code.find("model_rate_limit") != std::string::npos ||
        code.find("too_many_requests") != std::string::npos ||
        code.find("message_cap") != std::string::npos ||
        low_msg.find("usage cap") != std::string::npos ||
        low_msg.find("rate limit") != std::string::npos ||
        low_msg.find("too many requests") != std::string::npos ||
        low_msg.find("message cap") != std::string::npos) {
        return set_error(
            err,
            WP_ERR_RATE_LIMITED,
            "ChatGPT rate limit reached.",
            "ChatGPT",
            0,
            -1,
            WP_TRISTATE_FALSE
        );
    }
    return set_error(
        err,
        WP_ERR_STREAM,
        "ChatGPT stream failed; request not retried",
        "chatgpt",
        0,
        -1,
        WP_TRISTATE_UNKNOWN
    );
}

std::string extract_content_text(yyjson_val *content) {
    if (!yyjson_is_obj(content)) return {};
    auto ctype = json::JsonDoc::as_str(yyjson_obj_get(content, "content_type"));
    std::string out;
    if (ctype == "thoughts") {
        yyjson_val *thoughts = yyjson_obj_get(content, "thoughts");
        size_t idx = 0;
        size_t max = 0;
        yyjson_val *item = nullptr;
        yyjson_arr_foreach(thoughts, idx, max, item) {
            if (!yyjson_is_obj(item)) continue;
            auto s = json::JsonDoc::as_str(yyjson_obj_get(item, "summary"));
            if (!s.has_value() || s->empty()) {
                s = json::JsonDoc::as_str(yyjson_obj_get(item, "content"));
            }
            if (s.has_value() && !s->empty()) {
                if (!out.empty()) out.push_back('\n');
                out.append(*s);
            }
        }
        return out;
    }
    if (ctype == "reasoning_recap" || ctype == "reasoning_summary") {
        auto s = json::JsonDoc::as_str(yyjson_obj_get(content, "content"));
        if (!s.has_value() || s->empty()) s = json::JsonDoc::as_str(yyjson_obj_get(content, "text"));
        return s.has_value() ? std::string(*s) : std::string();
    }

    yyjson_val *parts = yyjson_obj_get(content, "parts");
    size_t idx = 0;
    size_t max = 0;
    yyjson_val *part = nullptr;
    yyjson_arr_foreach(parts, idx, max, part) {
        if (auto s = json::JsonDoc::as_str(part)) {
            if (!out.empty()) out.push_back('\n');
            out.append(*s);
        } else if (yyjson_is_obj(part)) {
            if (json::JsonDoc::as_str(yyjson_obj_get(part, "asset_pointer")).has_value()) continue;
            if (auto t = json::JsonDoc::as_str(yyjson_obj_get(part, "text"))) {
                if (!out.empty()) out.push_back('\n');
                out.append(*t);
            }
        }
    }
    return out;
}

}  // namespace

ChatGPTProviderEngine::ChatGPTProviderEngine(
    std::string origin,
    std::map<std::string, std::string> cookies,
    wp_transport_t *transport
)
    : origin_(std::move(origin)),
      cookies_(std::move(cookies)),
      transport_(transport) {}

std::vector<std::pair<std::string, std::string>> ChatGPTProviderEngine::auth_headers(bool sse) const {
    std::vector<std::pair<std::string, std::string>> hdrs = {
        {"accept", sse ? "text/event-stream" : "application/json"},
        {"origin", "https://chatgpt.com"},
        {"referer", "https://chatgpt.com/"},
    };
    auto did = cookies_.find("oai-did");
    if (did != cookies_.end() && !did->second.empty()) {
        hdrs.emplace_back("oai-device-id", did->second);
    }
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (!access_token_.empty()) {
            hdrs.emplace_back("authorization", "Bearer " + access_token_);
        }
    }
    if (sse) {
        hdrs.emplace_back("content-type", "application/json");
        hdrs.emplace_back("x-openai-target-path", "/backend-api/f/conversation");
        hdrs.emplace_back("x-openai-target-route", "/backend-api/f/conversation");
    }
    return hdrs;
}

wp_status_t ChatGPTProviderEngine::open(wp_error_t *err) {
    auto doc = http_send_json(
        transport_.handle,
        "GET",
        "/api/auth/session",
        auth_headers(false),
        cookies_,
        {},
        /*check_status=*/true,
        nullptr,
        err
    );
    if (!doc.has_value()) {
        return err && err->status != WP_OK ? err->status : WP_ERR_ACCOUNT_PAUSED;
    }
    auto token = json::JsonDoc::as_str(doc->ptr("/accessToken"));
    if (!token.has_value() || token->empty()) {
        return set_error(
            err, WP_ERR_ACCOUNT_PAUSED, "ChatGPT session could not be verified", "chatgpt"
        );
    }
    std::lock_guard<std::mutex> lock(mu_);
    access_token_.assign(*token);
    return WP_OK;
}

wp_status_t ChatGPTProviderEngine::close(wp_error_t *) {
    {
        std::lock_guard<std::mutex> lock(mu_);
        access_token_.clear();
        pending_branch_.reset();
    }
    {
        std::lock_guard<std::mutex> slock(sentinel_mu_);
        if (sentinel_) {
            sentinel_->close();
            sentinel_.reset();
        }
    }
    catalog_.clear();
    return WP_OK;
}

wp_status_t ChatGPTProviderEngine::list_models(
    bool force_refresh,
    std::string &out_json,
    wp_error_t *err
) {
    return catalog_.load(force_refresh, "chatgpt", out_json, err, [&](HttpRespGuard &resp, wp_error_t *error) {
        return http_send_raw(
            transport_.handle, "GET", "/backend-api/models", auth_headers(false),
            cookies_, {}, true, nullptr, resp, nullptr, error
        );
    });
}

wp_status_t ChatGPTProviderEngine::list_chats(
    std::string_view cursor,
    std::uint32_t limit,
    std::string &out_json,
    wp_error_t *err
) {
    std::uint32_t lim = limit == 0 ? 50u : limit;
    std::string offset = cursor.empty() ? "0" : std::string(cursor);
    std::string path =
        "/backend-api/conversations?offset=" + url_encode(offset) +
        "&limit=" + std::to_string(lim) + "&order=updated";
    HttpRespGuard resp;
    wp_status_t rc = http_send_raw(
        transport_.handle, "GET", path, auth_headers(false), cookies_, {}, true, nullptr, resp, nullptr, err
    );
    if (rc != WP_OK) return rc;
    out_json.assign(resp.text());
    return WP_OK;
}

wp_status_t ChatGPTProviderEngine::get_chat(
    std::string_view chat_id,
    std::string &out_json,
    wp_error_t *err
) {
    if (chat_id.empty()) {
        return set_error(err, WP_ERR_INVALID_ARG, "chat_id must not be empty", "chatgpt");
    }
    HttpRespGuard resp;
    wp_status_t rc = http_send_raw(
        transport_.handle,
        "GET",
        "/backend-api/conversation/" + url_encode(chat_id),
        auth_headers(false),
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

wp_status_t ChatGPTProviderEngine::rename_chat(
    std::string_view chat_id,
    std::string_view title,
    wp_error_t *err
) {
    if (chat_id.empty() || title.empty()) {
        return set_error(err, WP_ERR_INVALID_ARG, "chat_id and title must not be empty", "chatgpt");
    }
    json::JsonBuilder jb;
    auto *root = jb.make_root_obj();
    jb.obj_add_str(root, "title", title);
    auto payload = jb.dump();
    HttpRespGuard resp;
    return http_send_raw(
        transport_.handle,
        "PATCH",
        "/backend-api/conversation/" + url_encode(chat_id),
        auth_headers(false),
        cookies_,
        *payload,
        true,
        nullptr,
        resp,
        nullptr,
        err
    );
}

wp_status_t ChatGPTProviderEngine::delete_chat(std::string_view chat_id, wp_error_t *err) {
    if (chat_id.empty()) {
        return set_error(err, WP_ERR_INVALID_ARG, "chat_id must not be empty", "chatgpt");
    }
    json::JsonBuilder jb;
    auto *root = jb.make_root_obj();
    jb.obj_add_bool(root, "is_visible", false);
    auto payload = jb.dump();
    HttpRespGuard resp;
    return http_send_raw(
        transport_.handle,
        "PATCH",
        "/backend-api/conversation/" + url_encode(chat_id),
        auth_headers(false),
        cookies_,
        *payload,
        true,
        nullptr,
        resp,
        nullptr,
        err
    );
}

wp_status_t ChatGPTProviderEngine::branch_chat(
    std::string_view chat_id,
    std::string_view message_id,
    std::string &out_json,
    wp_error_t *err
) {
    if (chat_id.empty() || message_id.empty()) {
        return set_error(
            err, WP_ERR_INVALID_ARG, "chat_id and message_id must not be empty", "chatgpt"
        );
    }
    {
        std::lock_guard<std::mutex> lock(mu_);
        pending_branch_ = BranchTarget{std::string(chat_id), std::string(message_id)};
    }
    json::JsonBuilder jb;
    auto *root = jb.make_root_obj();
    jb.obj_add_str(root, "branched_from_conversation_id", chat_id);
    jb.obj_add_str(root, "branched_from_message_id", message_id);
    out_json = jb.dump().value_or("{}");
    return WP_OK;
}

wp_status_t ChatGPTProviderEngine::list_projects(
    std::string_view cursor,
    std::uint32_t,
    std::string &out_json,
    wp_error_t *err
) {
    std::string path = "/backend-api/gizmos/snorlax/sidebar";
    if (!cursor.empty()) {
        path += "?cursor=" + url_encode(cursor);
    }
    HttpRespGuard resp;
    wp_status_t rc = http_send_raw(
        transport_.handle, "GET", path, auth_headers(false), cookies_, {}, true, nullptr, resp, nullptr, err
    );
    if (rc != WP_OK) return rc;
    out_json.assign(resp.text());
    return WP_OK;
}

wp_status_t ChatGPTProviderEngine::audio_limits(std::string &out_json, wp_error_t *) {
    out_json =
        R"({"provider":"chatgpt","supported_formats":["pcm16","wav","webm_opus","mp4_aac"],"default_sample_rate":24000,"default_channels":1,"supports_live_stream":true})";
    return WP_OK;
}

wp_status_t ChatGPTProviderEngine::research_cancel(std::string_view session_id, wp_error_t *err) {
    if (session_id.empty()) {
        return set_error(err, WP_ERR_INVALID_ARG, "session_id must not be empty", "chatgpt");
    }
    return set_error(
        err,
        WP_ERR_UNSUPPORTED_OPERATION,
        "ChatGPT deep research async cancel requires an active conversation context",
        "chatgpt"
    );
}

wp_status_t ChatGPTProviderEngine::send_stream(
    const wp_chat_send_options_t *opts,
    wp_stream_event_cb on_event,
    void *userdata,
    wp_timing_snapshot_t *out_timing,
    wp_error_t *err
) {
    std::string_view chat_id = sv_from_c(opts->chat_id);
    std::string_view prompt = sv_from_c(opts->prompt);
    std::string_view model = sv_from_c(opts->model);
    std::string_view effort = sv_from_c(opts->effort);
    if (prompt.empty() && opts->action != WP_ACTION_RETRY) {
        return set_error(err, WP_ERR_INVALID_ARG, "Prompt must not be empty", "chatgpt");
    }

    std::optional<BranchTarget> branch;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (pending_branch_.has_value()) {
            branch = *pending_branch_;
            pending_branch_.reset();
        }
    }

    StreamEventEmitter emitter(on_event, userdata);
    emitter.mark_preparing();

    std::vector<std::pair<std::string, std::string>> uploaded_attachments;
    if (opts->attachment_count > 0 && opts->attachments != nullptr) {
        for (size_t i = 0; i < opts->attachment_count; ++i) {
            std::string fname;
            std::string fmime;
            std::vector<std::uint8_t> fbytes;
            if (!read_attachment_input(opts->attachments[i], fname, fmime, fbytes, err)) {
                emitter.emit_terminal_failure(false);
                return err && err->status != WP_OK ? err->status : WP_ERR_INVALID_ARG;
            }
            json::JsonBuilder sjb;
            auto *sroot = sjb.make_root_obj();
            sjb.obj_add_str(sroot, "file_name", fname);
            sjb.obj_add_i64(sroot, "file_size", static_cast<std::int64_t>(fbytes.size()));
            sjb.obj_add_str(
                sroot,
                "use_case",
                fmime.rfind("image/", 0) == 0 ? "multimodal" : "my_files"
            );
            auto sdoc = http_send_json(
                transport_.handle,
                "POST",
                "/backend-api/files",
                auth_headers(false),
                cookies_,
                sjb.dump().value_or("{}"),
                true,
                opts->cancel_token,
                err
            );
            if (!sdoc.has_value()) {
                emitter.emit_terminal_failure(false);
                return err && err->status != WP_OK ? err->status : WP_ERR_REQUEST_NOT_SENT;
            }
            std::string file_id =
                std::string(json::JsonDoc::as_str(sdoc->ptr("/file_id")).value_or(""));
            std::string upload_url =
                std::string(json::JsonDoc::as_str(sdoc->ptr("/upload_url")).value_or(""));
            if (!upload_url.empty()) {
                HttpRespGuard put_resp;
                std::vector<std::pair<std::string, std::string>> phdrs = {
                    {"x-ms-blob-type", "BlockBlob"},
                    {"content-type", fmime},
                };
                wp_status_t prc = http_send_raw(
                    transport_.handle,
                    "PUT",
                    upload_url,
                    phdrs,
                    {},
                    std::string_view(reinterpret_cast<const char *>(fbytes.data()), fbytes.size()),
                    true,
                    opts->cancel_token,
                    put_resp,
                    nullptr,
                    err
                );
                if (prc != WP_OK) {
                    emitter.emit_terminal_failure(false);
                    return prc;
                }
            }
            if (!file_id.empty()) {
                std::string fpath = "/backend-api/files/" + url_encode(file_id) + "/uploaded";
                HttpRespGuard uresp;
                http_send_raw(
                    transport_.handle,
                    "POST",
                    fpath,
                    auth_headers(false),
                    cookies_,
                    "{}",
                    false,
                    opts->cancel_token,
                    uresp,
                    nullptr,
                    nullptr
                );
            }
            uploaded_attachments.emplace_back(
                file_id.empty() ? generate_uuid_v4() : file_id, fname + "|" + fmime
            );
        }
    }

    json::JsonBuilder jb;
    auto *root = jb.make_root_obj();
    const std::string_view target_msg = sv_from_c(opts->target_message_id);
    const std::string_view project_id = sv_from_c(opts->project_id);
    if (opts->action == WP_ACTION_RETRY) {
        jb.obj_add_str(root, "action", "variant");
    } else if (opts->action == WP_ACTION_EDIT) {
        jb.obj_add_str(root, "action", "next");
    } else {
        jb.obj_add_str(root, "action", "next");
    }

    if (opts->action != WP_ACTION_RETRY) {
        auto *msgs = jb.new_arr();
        auto *msg = jb.new_obj();
        jb.obj_add_str(msg, "id", generate_uuid_v4());
        auto *author = jb.new_obj();
        jb.obj_add_str(author, "role", "user");
        jb.obj_add_val(msg, "author", author);
        auto *content = jb.new_obj();
        jb.obj_add_str(
            content,
            "content_type",
            uploaded_attachments.empty() ? "text" : "multimodal_text"
        );
        auto *parts = jb.new_arr();
        std::string final_prompt(prompt);
        if (opts->tool == WP_TOOL_DEEP_RESEARCH) {
            final_prompt = "&#x20;[$derin-ara-t-rma](app://connector_openai_deep_research) " +
                           final_prompt;
        }
        jb.arr_append_str(parts, final_prompt);
        jb.obj_add_val(content, "parts", parts);
        jb.obj_add_val(msg, "content", content);
        if (!uploaded_attachments.empty() || opts->tool != WP_TOOL_NONE) {
            auto *meta = jb.new_obj();
            if (!uploaded_attachments.empty()) {
                auto *atts = jb.new_arr();
                for (const auto &[fid, nm] : uploaded_attachments) {
                    auto bar = nm.find('|');
                    std::string fn = bar == std::string::npos ? nm : nm.substr(0, bar);
                    std::string fm = bar == std::string::npos ? "application/octet-stream"
                                                              : nm.substr(bar + 1);
                    auto *aobj = jb.new_obj();
                    jb.obj_add_str(aobj, "id", fid);
                    jb.obj_add_str(aobj, "name", fn);
                    jb.obj_add_str(aobj, "mime_type", fm);
                    jb.arr_append(atts, aobj);
                }
                jb.obj_add_val(meta, "attachments", atts);
            }
            if (opts->tool == WP_TOOL_WEB_SEARCH) {
                auto *mhints = jb.new_arr();
                jb.arr_append_str(mhints, "search");
                jb.obj_add_val(meta, "system_hints", mhints);
            } else if (opts->tool == WP_TOOL_IMAGE_GENERATION) {
                auto *mhints = jb.new_arr();
                jb.arr_append_str(mhints, "picture_v2");
                jb.obj_add_val(meta, "system_hints", mhints);
            } else if (opts->tool == WP_TOOL_DEEP_RESEARCH) {
                auto *mhints = jb.new_arr();
                jb.arr_append_str(mhints, "plugin:connector_openai_deep_research");
                jb.obj_add_val(meta, "system_hints", mhints);
            }
            jb.obj_add_val(msg, "metadata", meta);
        }
        jb.arr_append(msgs, msg);
        jb.obj_add_val(root, "messages", msgs);
    }

    if (branch.has_value()) {
        jb.obj_add_str(root, "branching_from_conversation_id", branch->conversation_id);
        jb.obj_add_str(root, "branching_from_message_id", branch->message_id);
        jb.obj_add_str(root, "parent_message_id", branch->message_id);
    } else if (!chat_id.empty()) {
        jb.obj_add_str(root, "conversation_id", chat_id);
        jb.obj_add_str(
            root, "parent_message_id", !target_msg.empty() ? target_msg : generate_uuid_v4()
        );
    } else {
        jb.obj_add_str(root, "parent_message_id", generate_uuid_v4());
    }

    if (!project_id.empty()) {
        jb.obj_add_str(root, "gizmo_id", project_id);
        auto *cmode = jb.new_obj();
        jb.obj_add_str(cmode, "kind", "gizmo_interaction");
        jb.obj_add_str(cmode, "gizmo_id", project_id);
        jb.obj_add_val(root, "conversation_mode", cmode);
    }
    if (!model.empty()) jb.obj_add_str(root, "model", model);
    if (!effort.empty()) jb.obj_add_str(root, "thinking_effort", effort);
    jb.obj_add_bool(root, "history_and_training_disabled", opts->temporary != 0);
    if (opts->tool == WP_TOOL_WEB_SEARCH) {
        auto *hints = jb.new_arr();
        jb.arr_append_str(hints, "search");
        jb.obj_add_val(root, "system_hints", hints);
    } else if (opts->tool == WP_TOOL_IMAGE_GENERATION) {
        auto *hints = jb.new_arr();
        jb.arr_append_str(hints, "picture_v2");
        jb.obj_add_val(root, "system_hints", hints);
    } else if (opts->tool == WP_TOOL_DEEP_RESEARCH) {
        auto *hints = jb.new_arr();
        jb.arr_append_str(hints, "plugin:connector_openai_deep_research");
        jb.obj_add_val(root, "system_hints", hints);
        auto *contracts = jb.new_arr();
        auto *cobj = jb.new_obj();
        jb.obj_add_str(cobj, "id", "web.mica.v1");
        jb.arr_append(contracts, cobj);
        jb.obj_add_val(root, "model_response_contracts", contracts);
    }
    jb.obj_add_val(root, "supported_encodings", jb.new_arr());
    jb.obj_add_bool(root, "supports_buffering", false);

    auto body_str = jb.dump();
    if (!body_str.has_value()) {
        return set_error(err, WP_ERR_OUT_OF_MEMORY, "Failed to serialize ChatGPT request body");
    }

    std::vector<std::pair<std::string, std::string>> hdrs = auth_headers(true);
    {
        std::lock_guard<std::mutex> slock(sentinel_mu_);
        if (!sentinel_ || sentinel_->is_closed()) {
            sentinel_ = std::make_unique<wp::core::sentinel::SentinelRuntime>();
        }
        auto sentinel_bundle = sentinel_->prepare_turn(
            transport_.handle,
            origin_,
            auth_headers(false),
            cookies_,
            "chatgpt-send",
            {},
            false,
            nullptr,
            err
        );
        if (!sentinel_bundle.has_value()) {
            return (err && err->status != WP_OK) ? err->status : WP_ERR_COMPATIBILITY;
        }
        hdrs.emplace_back(
            "openai-sentinel-chat-requirements-prepare-token", sentinel_bundle->prepare_token
        );
        hdrs.emplace_back("openai-sentinel-proof-token", sentinel_bundle->proof_token);
        if (sentinel_bundle->turnstile_token.has_value() &&
            !sentinel_bundle->turnstile_token->empty()) {
            hdrs.emplace_back(
                "openai-sentinel-turnstile-token", *sentinel_bundle->turnstile_token
            );
        }
        if (sentinel_bundle->so_token.has_value() && !sentinel_bundle->so_token->empty()) {
            hdrs.emplace_back("openai-sentinel-so-token", *sentinel_bundle->so_token);
        }
    }
    std::vector<wp_kv_t> hkv;
    hkv.reserve(hdrs.size());
    for (const auto &[k, v] : hdrs) hkv.push_back(wp_kv_t{c_from_sv(k), c_from_sv(v)});

    std::vector<wp_kv_t> ckv;
    ckv.reserve(cookies_.size());
    for (const auto &[k, v] : cookies_) ckv.push_back(wp_kv_t{c_from_sv(k), c_from_sv(v)});

    wp_http_request_t req{};
    wp_http_request_init(&req);
    req.method = c_from_sv("POST");
    req.url = c_from_sv("/backend-api/f/conversation");
    req.headers = wp_kv_list_t{hkv.data(), hkv.size()};
    req.cookies = wp_kv_list_t{ckv.empty() ? nullptr : ckv.data(), ckv.size()};
    req.body = wp_bytes_view_t{reinterpret_cast<const uint8_t *>(body_str->data()), body_str->size()};
    req.check_status = 1;

    struct StreamCtx {
        StreamEventEmitter &emitter;
        wp::core::frames::SseDecoder sse;
        bool prefer_chat_limit = false;
        bool terminal_seen = false;
        bool final_seen = false;
        std::string resolved_conversation_id;
        std::unordered_map<std::string, std::string> rendered;
        wp_status_t frame_rc = WP_OK;
        wp_error_t *out_err = nullptr;
    } sctx{
        emitter,
        wp::core::frames::SseDecoder(),
        !chat_id.empty(),
        false,
        false,
        std::string(chat_id),
        {},
        WP_OK,
        err,
    };

    auto process_sse_frame = [&](const wp::core::frames::SseEvent &frame) -> int {
        std::string_view raw = frame.data;
        while (!raw.empty() && (raw.front() == ' ' || raw.front() == '\t')) raw.remove_prefix(1);
        while (!raw.empty() && (raw.back() == ' ' || raw.back() == '\t')) raw.remove_suffix(1);
        if (raw.empty()) return 0;

        if (raw == "[DONE]") {
            sctx.terminal_seen = true;
            std::string meta =
                sctx.resolved_conversation_id.empty()
                    ? std::string{}
                    : ("{\"conversation_id\":\"" + sctx.resolved_conversation_id + "\"}");
            if (sctx.final_seen && !emitter.completed()) {
                if (!emitter.emit_complete(meta)) return 1;
            }
            return 0;
        }

        auto doc = json::JsonDoc::parse(raw, nullptr);
        if (!doc.has_value() || !yyjson_is_obj(doc->root())) {
            sctx.frame_rc = set_error(
                sctx.out_err,
                WP_ERR_PROVIDER,
                "ChatGPT stream protocol changed; request not retried",
                "chatgpt"
            );
            return 1;
        }

        yyjson_val *root_v = doc->root();
        if (yyjson_obj_get(root_v, "error") != nullptr) {
            sctx.frame_rc = classify_chatgpt_stream_error(
                root_v, sctx.prefer_chat_limit, sctx.out_err
            );
            return 1;
        }

        if (auto cid = json::JsonDoc::as_str(yyjson_obj_get(root_v, "conversation_id"))) {
            if (!cid->empty()) sctx.resolved_conversation_id.assign(*cid);
        }

        yyjson_val *msg_v = yyjson_obj_get(root_v, "message");
        if (!yyjson_is_obj(msg_v)) return 0;

        yyjson_val *author_v = yyjson_obj_get(msg_v, "author");
        auto role = yyjson_is_obj(author_v)
                        ? json::JsonDoc::as_str(yyjson_obj_get(author_v, "role"))
                        : std::nullopt;
        yyjson_val *content_v = yyjson_obj_get(msg_v, "content");
        auto recipient = json::JsonDoc::as_str(yyjson_obj_get(msg_v, "recipient"));
        auto ctype = yyjson_is_obj(content_v)
                         ? json::JsonDoc::as_str(yyjson_obj_get(content_v, "content_type"))
                         : std::nullopt;
        yyjson_val *meta_v = yyjson_obj_get(msg_v, "metadata");
        if (yyjson_is_obj(meta_v) &&
            json::JsonDoc::as_bool(yyjson_obj_get(meta_v, "is_visually_hidden_from_conversation")) == true) {
            return 0;
        }

        std::string id_str = "assistant";
        if (auto mid = json::JsonDoc::as_str(yyjson_obj_get(msg_v, "id"))) {
            if (!mid->empty()) id_str.assign(*mid);
        } else if (auto ch = json::JsonDoc::as_str(yyjson_obj_get(msg_v, "channel"))) {
            if (!ch->empty()) id_str.assign(*ch);
        }

        if (role == "tool") {
            std::string t = extract_content_text(content_v);
            if (!t.empty() && sctx.rendered.find(id_str) == sctx.rendered.end()) {
                sctx.rendered[id_str] = t;
                if (!emitter.emit_tool(id_str, t, "{}")) return 1;
            }
            return 0;
        }
        if (role != "assistant") return 0;
        if (recipient.has_value() && *recipient != "all") return 0;

        auto ch_val = json::JsonDoc::as_str(yyjson_obj_get(msg_v, "channel"));
        bool is_analysis = (ch_val == "analysis") ||
                           (ctype == "thoughts" || ctype == "reasoning_recap" ||
                            ctype == "reasoning_summary");
        if (!is_analysis) sctx.final_seen = true;

        std::string full_text = extract_content_text(content_v);
        std::string &prev = sctx.rendered[id_str];
        if (!full_text.empty() && full_text != prev) {
            bool is_append = full_text.starts_with(prev);
            std::string_view piece =
                is_append ? std::string_view(full_text).substr(prev.size()) : std::string_view(full_text);
            prev = full_text;
            bool ok = true;
            if (is_analysis) {
                ok = is_append ? emitter.emit_thinking_delta(id_str, piece)
                               : emitter.emit_thinking_replace(id_str, piece);
            } else {
                ok = is_append ? emitter.emit_output_delta(id_str, piece)
                               : emitter.emit_output_replace(id_str, piece);
            }
            if (!ok) return 1;
        }

        if (yyjson_is_obj(meta_v)) {
            if (yyjson_val *cites = yyjson_obj_get(meta_v, "citations")) {
                if (yyjson_is_arr(cites) && yyjson_arr_size(cites) > 0) {
                    if (!emitter.emit_source(json::JsonDoc::stringify(cites))) return 1;
                }
            }
        }
        return 0;
    };

    struct CallbackWrap {
        StreamCtx *ctx;
        decltype(process_sse_frame) *fn;
    } wrap{&sctx, &process_sse_frame};

    auto stream_cb = [](wp_bytes_view_t bytes, void *ud) -> int {
        auto *w = static_cast<CallbackWrap *>(ud);
        wp_status_t feed_rc = w->ctx->sse.feed(
            bytes.data,
            bytes.len,
            false,
            *(w->fn),
            w->ctx->out_err
        );
        if (feed_rc != WP_OK) {
            w->ctx->frame_rc = feed_rc;
            return 1;
        }
        if (w->ctx->frame_rc != WP_OK || w->ctx->emitter.aborted()) {
            return 1;
        }
        return 0;
    };

    emitter.mark_sending();
    wp_status_t tr_rc = wp_transport_stream(
        transport_.handle,
        &req,
        opts->cancel_token,
        nullptr,
        stream_cb,
        &wrap,
        out_timing,
        err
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
        wp_status_t fin_rc = sctx.sse.feed(nullptr, 0, true, process_sse_frame, err);
        if (fin_rc != WP_OK) {
            emitter.emit_terminal_failure(false);
            return fin_rc;
        }
        if (sctx.frame_rc != WP_OK) {
            emitter.emit_terminal_failure(false);
            return sctx.frame_rc;
        }
    }

    if (!emitter.aborted() && !emitter.completed()) {
        if (!sctx.terminal_seen || !sctx.final_seen) {
            emitter.emit_terminal_failure(false);
            return set_error(
                err,
                WP_ERR_STREAM,
                "ChatGPT stream ended before completion",
                "chatgpt",
                0,
                -1,
                WP_TRISTATE_TRUE
            );
        }
        emitter.emit_complete();
    }
    return emitter.result(err, "chatgpt");
}

wp_status_t ChatGPTProviderEngine::get_project(
    std::string_view project_id, std::string &out_json, wp_error_t *err
) {
    HttpRespGuard resp;
    std::string path = "/backend-api/gizmos/" + url_encode(project_id);
    wp_status_t rc = http_send_raw(
        transport_.handle, "GET", path, auth_headers(), cookies_, {}, true, nullptr, resp, nullptr, err
    );
    if (rc != WP_OK) return rc;
    out_json.assign(resp.text());
    return WP_OK;
}

wp_status_t ChatGPTProviderEngine::create_project(
    std::string_view name,
    std::string_view instructions,
    std::string &out_json,
    wp_error_t *err
) {
    json::JsonBuilder jb;
    auto *root = jb.make_root_obj();
    auto *display = jb.new_obj();
    jb.obj_add_str(display, "name", name);
    jb.obj_add_val(root, "display", display);
    jb.obj_add_str(root, "instructions", instructions);
    jb.obj_add_str(root, "gizmo_type", "snorlax");
    HttpRespGuard resp;
    wp_status_t rc = http_send_raw(
        transport_.handle,
        "POST",
        "/backend-api/gizmos",
        auth_headers(),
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

wp_status_t ChatGPTProviderEngine::update_project(
    std::string_view project_id,
    std::string_view name,
    std::string_view instructions,
    std::string &out_json,
    wp_error_t *err
) {
    json::JsonBuilder jb;
    auto *root = jb.make_root_obj();
    if (!name.empty()) jb.obj_add_str(root, "name", name);
    if (!instructions.empty()) jb.obj_add_str(root, "instructions", instructions);
    HttpRespGuard resp;
    std::string path = "/backend-api/gizmos/" + url_encode(project_id);
    wp_status_t rc = http_send_raw(
        transport_.handle,
        "PATCH",
        path,
        auth_headers(),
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

wp_status_t ChatGPTProviderEngine::delete_project(std::string_view project_id, wp_error_t *err) {
    HttpRespGuard resp;
    std::string path = "/backend-api/gizmos/" + url_encode(project_id);
    return http_send_raw(
        transport_.handle, "DELETE", path, auth_headers(), cookies_, {}, true, nullptr, resp, nullptr, err
    );
}

wp_status_t ChatGPTProviderEngine::move_chat_to_project(
    std::string_view chat_id, std::string_view project_id, wp_error_t *err
) {
    json::JsonBuilder jb;
    auto *root = jb.make_root_obj();
    if (project_id.empty()) jb.obj_add_null(root, "gizmo_id");
    else jb.obj_add_str(root, "gizmo_id", project_id);
    HttpRespGuard resp;
    std::string path = "/backend-api/conversation/" + url_encode(chat_id);
    return http_send_raw(
        transport_.handle,
        "PATCH",
        path,
        auth_headers(),
        cookies_,
        jb.dump().value_or("{}"),
        true,
        nullptr,
        resp,
        nullptr,
        err
    );
}

wp_status_t ChatGPTProviderEngine::list_project_attachments(
    std::string_view project_id, std::string &out_json, wp_error_t *err
) {
    HttpRespGuard resp;
    std::string path = "/backend-api/gizmos/" + url_encode(project_id) + "/files";
    wp_status_t rc = http_send_raw(
        transport_.handle, "GET", path, auth_headers(), cookies_, {}, true, nullptr, resp, nullptr, err
    );
    if (rc != WP_OK) return rc;
    out_json.assign(resp.text());
    return WP_OK;
}

wp_status_t ChatGPTProviderEngine::upload_project_attachment(
    std::string_view project_id,
    std::string_view filename,
    std::string_view mime_type,
    const std::uint8_t *data,
    size_t len,
    std::string &out_json,
    wp_error_t *err
) {
    json::JsonBuilder jb;
    auto *root = jb.make_root_obj();
    jb.obj_add_str(root, "name", filename);
    jb.obj_add_str(root, "mime_type", mime_type);
    jb.obj_add_i64(root, "size_bytes", static_cast<std::int64_t>(len));
    if (data && len > 0) {
        jb.obj_add_str(root, "content", std::string_view(reinterpret_cast<const char *>(data), len));
    }
    HttpRespGuard resp;
    std::string path = "/backend-api/gizmos/" + url_encode(project_id) + "/files";
    wp_status_t rc = http_send_raw(
        transport_.handle,
        "POST",
        path,
        auth_headers(),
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

wp_status_t ChatGPTProviderEngine::delete_project_attachment(
    std::string_view project_id, std::string_view attachment_id, wp_error_t *err
) {
    HttpRespGuard resp;
    std::string path =
        "/backend-api/gizmos/" + url_encode(project_id) + "/files/" + url_encode(attachment_id);
    return http_send_raw(
        transport_.handle, "DELETE", path, auth_headers(), cookies_, {}, true, nullptr, resp, nullptr, err
    );
}

wp_status_t ChatGPTProviderEngine::download_resource(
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
        auth_headers(),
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

wp_status_t ChatGPTProviderEngine::verify_account(std::string &out_json, wp_error_t *err) {
    HttpRespGuard resp;
    wp_status_t rc = http_send_raw(
        transport_.handle, "GET", "/api/auth/session", auth_headers(), cookies_, {}, true, nullptr,
        resp, nullptr, err
    );
    if (rc != WP_OK) return rc;
    out_json.assign(resp.text());
    return WP_OK;
}

wp_status_t ChatGPTProviderEngine::list_project_chats(
    std::string_view project_id,
    std::uint32_t limit,
    std::string_view cursor,
    std::string &out_json,
    wp_error_t *err
) {
    std::string path = "/backend-api/gizmos/" + url_encode(project_id) + "/conversations?cursor=" +
                       url_encode(cursor) + "&limit=" +
                       std::to_string(limit > 0 ? limit : 50u);
    HttpRespGuard resp;
    wp_status_t rc = http_send_raw(
        transport_.handle, "GET", path, auth_headers(), cookies_, {}, true, nullptr, resp, nullptr,
        err
    );
    if (rc != WP_OK) return rc;
    out_json.assign(resp.text());
    return WP_OK;
}

wp_status_t ChatGPTProviderEngine::project_options(std::string &out_json, wp_error_t *) {
    out_json =
        R"({"fields":["name","instructions"],"sources":[{"id":"text","title":"Text"},{"id":"file","title":"File","accept":"*/*"}],"remove_sources":true})";
    return WP_OK;
}

wp_status_t ChatGPTProviderEngine::research_start(
    std::string_view prompt,
    std::string_view chat_id,
    std::string_view model_id,
    std::string &out_json,
    wp_error_t *err
) {
    wp_chat_send_options_t opts{};
    wp_chat_send_options_init(&opts);
    opts.prompt = c_from_sv(prompt);
    opts.chat_id = c_from_sv(chat_id);
    opts.model = c_from_sv(model_id);
    opts.tool = WP_TOOL_DEEP_RESEARCH;

    struct StateCapture {
        std::string session_id;
        std::string conv_id;
        std::string text;
    } cap;
    cap.conv_id = std::string(chat_id);

    auto cb = [](const wp_stream_event_t *ev, void *ud) -> int {
        auto *c = static_cast<StateCapture *>(ud);
        if (ev->text.data && ev->text.len > 0) c->text.append(ev->text.data, ev->text.len);
        if (ev->metadata_json.data && ev->metadata_json.len > 0) {
            auto doc = json::JsonDoc::parse(std::string_view(ev->metadata_json.data, ev->metadata_json.len));
            if (doc.has_value() && doc->root()) {
                if (auto cid = json::JsonDoc::as_str(yyjson_obj_get(doc->root(), "conversation_id"))) {
                    c->conv_id.assign(*cid);
                }
                if (auto sid = json::JsonDoc::as_str(yyjson_obj_get(doc->root(), "session_id"))) {
                    c->session_id.assign(*sid);
                }
            }
        }
        return 0;
    };

    wp_status_t rc = send_stream(&opts, cb, &cap, nullptr, err);
    if (rc != WP_OK) return rc;

    json::JsonBuilder jb;
    auto *root = jb.make_root_obj();
    jb.obj_add_str(root, "status", "waiting_for_approval");
    jb.obj_add_str(root, "session_id", !cap.session_id.empty() ? cap.session_id : cap.conv_id);
    jb.obj_add_str(root, "conversation_id", cap.conv_id);
    jb.obj_add_str(root, "text", cap.text);
    out_json = jb.dump().value_or("{}");
    return WP_OK;
}

wp_status_t ChatGPTProviderEngine::research_approve(
    std::string_view session_id,
    std::string_view chat_id,
    std::string &out_json,
    wp_error_t *err
) {
    json::JsonBuilder jb;
    auto *root = jb.make_root_obj();
    jb.obj_add_str(root, "app_uri", "connectors://connector_openai_deep_research");
    if (!chat_id.empty()) jb.obj_add_str(root, "conversation_id", chat_id);
    jb.obj_add_str(root, "launcher_host", "chatgpt");
    jb.obj_add_str(root, "method", "tools/call");
    auto *params = jb.new_obj();
    jb.obj_add_str(params, "name", "start_task");
    auto *args = jb.new_obj();
    jb.obj_add_str(args, "session_id", session_id);
    jb.obj_add_val(params, "arguments", args);
    jb.obj_add_val(root, "params", params);

    HttpRespGuard resp;
    wp_status_t rc = http_send_raw(
        transport_.handle,
        "POST",
        "/backend-api/ecosystem/call_mcp",
        auth_headers(false),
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

wp_status_t ChatGPTProviderEngine::research_poll(
    std::string_view session_id,
    std::string_view chat_id,
    std::string &out_json,
    wp_error_t *err
) {
    json::JsonBuilder jb;
    auto *root = jb.make_root_obj();
    jb.obj_add_str(root, "app_uri", "connectors://connector_openai_deep_research");
    if (!chat_id.empty()) jb.obj_add_str(root, "conversation_id", chat_id);
    jb.obj_add_str(root, "launcher_host", "chatgpt");
    jb.obj_add_str(root, "method", "tools/call");
    auto *params = jb.new_obj();
    jb.obj_add_str(params, "name", "get_state");
    auto *args = jb.new_obj();
    jb.obj_add_str(args, "session_id", session_id);
    jb.obj_add_val(params, "arguments", args);
    jb.obj_add_val(root, "params", params);

    HttpRespGuard resp;
    wp_status_t rc = http_send_raw(
        transport_.handle,
        "POST",
        "/backend-api/ecosystem/call_mcp",
        auth_headers(false),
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

wp_status_t ChatGPTProviderEngine::speech_auth_context(
    wp::core::audio::SpeechAuthContext &out, wp_error_t *
) {
    std::lock_guard<std::mutex> lock(mu_);
    out.provider = WP_PROVIDER_CHATGPT;
    out.origin = origin_;
    out.access_token = access_token_;
    out.cookies = cookies_;
    out.transport = transport_.handle;
    wp_transport_config_init(&out.transport_cfg);
    return WP_OK;
}

}  // namespace wp::core::providers
