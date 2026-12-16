#include "core/providers/grok_provider.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>

#include "core/error.hpp"
#include "core/json/json.hpp"

namespace wp::core::providers {

namespace {

constexpr std::string_view kToolOpen = "<xai:tool_usage_card";
constexpr std::string_view kToolClose = "</xai:tool_usage_card>";
constexpr std::string_view kRenderOpen = "<grok:render";
constexpr std::string_view kRenderClose = "</grok:render>";
constexpr size_t kMaxMarkerLen = 22;  // len("</xai:tool_usage_card>")

bool starts_with_marker_prefix(std::string_view tail) noexcept {
    static constexpr std::string_view kMarkers[] = {
        kToolOpen, kToolClose, kRenderOpen, kRenderClose
    };
    for (std::string_view m : kMarkers) {
        if (m.starts_with(tail)) return true;
    }
    return false;
}

wp_status_t classify_grok_stream_error(yyjson_val *err_val, wp_error_t *err) {
    std::string code;
    std::string msg;
    std::int64_t retry_ms = -1;
    if (yyjson_is_obj(err_val)) {
        if (auto c = json::JsonDoc::as_str(yyjson_obj_get(err_val, "code"))) {
            code = *c;
            for (char &ch : code) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
        }
        if (auto m = json::JsonDoc::as_str(yyjson_obj_get(err_val, "message"))) msg.assign(*m);
        if (auto ra = json::JsonDoc::as_num(yyjson_obj_get(err_val, "retryAfter"))) {
            if (std::isfinite(*ra) && *ra >= 0.0) {
                retry_ms = static_cast<std::int64_t>(std::llround(*ra * 1000.0));
            }
        }
    } else if (auto s = json::JsonDoc::as_str(err_val)) {
        msg.assign(*s);
    }
    std::string low = ascii_lower(msg);

    if (code == "UNAUTHORIZED" || code == "AUTH_REQUIRED") {
        return set_error(
            err, WP_ERR_ACCOUNT_PAUSED, "Grok session expired; verify the account again", "grok"
        );
    }
    if (code.find("PROMPT_TOO_LONG") != std::string::npos ||
        code.find("MESSAGE_TOO_LONG") != std::string::npos ||
        low.find("prompt is too long") != std::string::npos ||
        low.find("message is too long") != std::string::npos) {
        return set_error(
            err,
            WP_ERR_PROMPT_TOO_LONG,
            "Grok prompt exceeds the maximum allowed length.",
            "Grok",
            0,
            -1,
            WP_TRISTATE_FALSE
        );
    }
    if (code.find("CONTEXT_LENGTH") != std::string::npos ||
        code.find("CONVERSATION_LIMIT") != std::string::npos ||
        low.find("conversation is too long") != std::string::npos ||
        low.find("maximum length") != std::string::npos) {
        return set_error(
            err,
            WP_ERR_CHAT_RATE_LIMIT,
            "Grok chat limit reached. Start a new chat to continue.",
            "Grok",
            0,
            -1,
            WP_TRISTATE_FALSE
        );
    }
    if (code.find("RATE_LIMIT") != std::string::npos ||
        code.find("QUOTA") != std::string::npos ||
        code.find("TOO_MANY_REQUESTS") != std::string::npos ||
        low.find("rate limit") != std::string::npos ||
        low.find("too many requests") != std::string::npos) {
        return set_error(
            err,
            WP_ERR_RATE_LIMITED,
            "Grok rate limit reached.",
            "Grok",
            0,
            retry_ms,
            WP_TRISTATE_FALSE
        );
    }
    return set_error(
        err, WP_ERR_STREAM, "Grok stream reported an error; the request was not resent", "grok"
    );
}

}  // namespace

size_t GrokTextFilter::safe_end(std::string_view text) noexcept {
    size_t search_from = text.size() > kMaxMarkerLen ? text.size() - kMaxMarkerLen : 0;
    size_t lt = text.rfind('<', std::string_view::npos);
    if (lt != std::string_view::npos && lt >= search_from && starts_with_marker_prefix(text.substr(lt))) {
        return lt;
    }
    return text.size();
}

std::ptrdiff_t GrokTextFilter::find_tag_end(std::string_view text) noexcept {
    char quote = '\0';
    for (size_t i = 0; i < text.size(); ++i) {
        char c = text[i];
        if (quote != '\0') {
            if (c == quote) quote = '\0';
        } else if (c == '"' || c == '\'') {
            quote = c;
        } else if (c == '>') {
            return static_cast<std::ptrdiff_t>(i);
        }
    }
    return -1;
}

std::string GrokTextFilter::visible_piece(std::string_view s) {
    if (!started_) {
        while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) {
            s.remove_prefix(1);
        }
        started_ = !s.empty();
    }
    return std::string(s);
}

std::string GrokTextFilter::feed(std::string_view text, bool final) {
    if (pending_.empty() && !inside_tool_card_ && text.find('<') == std::string_view::npos) {
        return visible_piece(text);
    }
    pending_.append(text);
    std::string out;

    while (!pending_.empty()) {
        if (inside_tool_card_) {
            size_t end = pending_.find(kToolClose);
            if (end == std::string::npos) {
                if (final) {
                    pending_.clear();
                } else {
                    size_t se = safe_end(pending_);
                    pending_.erase(0, se);
                }
                break;
            }
            pending_.erase(0, end + kToolClose.size());
            inside_tool_card_ = false;
            continue;
        }

        size_t pos_tool = pending_.find(kToolOpen);
        size_t pos_ro = pending_.find(kRenderOpen);
        size_t pos_rc = pending_.find(kRenderClose);
        size_t next_pos = std::min({pos_tool, pos_ro, pos_rc});

        if (next_pos == std::string::npos) {
            size_t cut = final ? pending_.size() : safe_end(pending_);
            if (cut > 0) {
                out.append(visible_piece(std::string_view(pending_).substr(0, cut)));
                pending_.erase(0, cut);
            }
            break;
        }

        if (next_pos > 0) {
            out.append(visible_piece(std::string_view(pending_).substr(0, next_pos)));
            pending_.erase(0, next_pos);
            continue;
        }

        std::ptrdiff_t tag_end = find_tag_end(pending_);
        if (tag_end < 0) {
            if (final) pending_.clear();
            break;
        }
        if (pending_.starts_with(kToolOpen)) {
            inside_tool_card_ = true;
        }
        pending_.erase(0, static_cast<size_t>(tag_end) + 1);
    }
    return out;
}

GrokProviderEngine::GrokProviderEngine(
    std::string origin,
    std::map<std::string, std::string> cookies,
    wp_transport_t *transport
)
    : origin_(std::move(origin)),
      cookies_(std::move(cookies)),
      transport_(transport),
      continuations_(128, 64 * 1024, std::chrono::seconds(300)) {}

std::vector<std::pair<std::string, std::string>> GrokProviderEngine::default_headers(bool stream) const {
    return {
        {"accept", stream ? "application/x-ndjson, text/event-stream" : "application/json"},
        {"content-type", "application/json"},
        {"origin", "https://grok.com"},
        {"referer", "https://grok.com/"},
    };
}

wp_status_t GrokProviderEngine::open(wp_error_t *err) {
    auto doc = http_send_json(
        transport_.handle, "GET", "/rest/user-settings", default_headers(false), cookies_, {}, true, nullptr, err
    );
    if (!doc.has_value()) {
        return err && err->status != WP_OK ? err->status : WP_ERR_ACCOUNT_PAUSED;
    }
    return WP_OK;
}

wp_status_t GrokProviderEngine::close(wp_error_t *) {
    continuations_.clear();
    return WP_OK;
}

wp_status_t GrokProviderEngine::list_models(
    bool,
    std::string &out_json,
    wp_error_t *
) {
    out_json = R"({"default_model":"grok-3","models":[{"id":"grok-3","name":"Grok 3"},{"id":"grok-3-mini","name":"Grok 3 Mini"}]})";
    return WP_OK;
}

wp_status_t GrokProviderEngine::list_chats(
    std::string_view cursor,
    std::uint32_t limit,
    std::string &out_json,
    wp_error_t *err
) {
    std::uint32_t lim = limit == 0 ? 50u : limit;
    std::string path = "/rest/app-chat/conversations?pageSize=" + std::to_string(lim);
    if (!cursor.empty()) path += "&cursor=" + url_encode(cursor);
    HttpRespGuard resp;
    wp_status_t rc = http_send_raw(
        transport_.handle, "GET", path, default_headers(false), cookies_, {}, true, nullptr, resp, nullptr, err
    );
    if (rc != WP_OK) return rc;
    out_json.assign(resp.text());
    return WP_OK;
}

wp_status_t GrokProviderEngine::get_chat(
    std::string_view chat_id,
    std::string &out_json,
    wp_error_t *err
) {
    if (chat_id.empty()) {
        return set_error(err, WP_ERR_INVALID_ARG, "chat_id must not be empty", "grok");
    }
    HttpRespGuard resp;
    wp_status_t rc = http_send_raw(
        transport_.handle,
        "GET",
        "/rest/app-chat/conversations/" + url_encode(chat_id),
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

wp_status_t GrokProviderEngine::rename_chat(
    std::string_view chat_id,
    std::string_view title,
    wp_error_t *err
) {
    if (chat_id.empty() || title.empty()) {
        return set_error(err, WP_ERR_INVALID_ARG, "chat_id and title must not be empty", "grok");
    }
    json::JsonBuilder jb;
    auto *root = jb.make_root_obj();
    jb.obj_add_str(root, "title", title);
    auto payload = jb.dump();
    HttpRespGuard resp;
    return http_send_raw(
        transport_.handle,
        "PATCH",
        "/rest/app-chat/conversations/" + url_encode(chat_id),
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

wp_status_t GrokProviderEngine::delete_chat(std::string_view chat_id, wp_error_t *err) {
    if (chat_id.empty()) {
        return set_error(err, WP_ERR_INVALID_ARG, "chat_id must not be empty", "grok");
    }
    continuations_.invalidate(std::string(chat_id));
    HttpRespGuard resp;
    return http_send_raw(
        transport_.handle,
        "DELETE",
        "/rest/app-chat/conversations/" + url_encode(chat_id),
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

wp_status_t GrokProviderEngine::list_projects(
    std::string_view cursor,
    std::uint32_t,
    std::string &out_json,
    wp_error_t *err
) {
    std::string path = "/rest/workspaces";
    if (!cursor.empty()) path += "?cursor=" + url_encode(cursor);
    HttpRespGuard resp;
    wp_status_t rc = http_send_raw(
        transport_.handle, "GET", path, default_headers(false), cookies_, {}, true, nullptr, resp, nullptr, err
    );
    if (rc != WP_OK) return rc;
    out_json.assign(resp.text());
    return WP_OK;
}

wp_status_t GrokProviderEngine::audio_limits(std::string &out_json, wp_error_t *) {
    out_json =
        R"({"provider":"grok","supported_formats":["pcm16","wav"],"default_sample_rate":16000,"default_channels":1,"supports_live_stream":true})";
    return WP_OK;
}

wp_status_t GrokProviderEngine::send_stream(
    const wp_chat_send_options_t *opts,
    wp_stream_event_cb on_event,
    void *userdata,
    wp_timing_snapshot_t *out_timing,
    wp_error_t *err
) {
    std::string_view chat_id = sv_from_c(opts->chat_id);
    std::string_view prompt = sv_from_c(opts->prompt);
    if (prompt.empty() && opts->action != WP_ACTION_RETRY) {
        return set_error(err, WP_ERR_INVALID_ARG, "Prompt must not be empty", "grok");
    }

    StreamEventEmitter emitter(on_event, userdata);
    emitter.mark_preparing();

    std::string parent_id;
    std::string_view target_msg = sv_from_c(opts->target_message_id);
    if (!target_msg.empty()) {
        parent_id.assign(target_msg);
    } else if (!chat_id.empty()) {
        if (auto cached = continuations_.get(std::string(chat_id))) {
            parent_id = std::move(*cached);
        }
    }

    std::vector<std::string> uploaded_file_ids;
    std::vector<std::string> uploaded_image_ids;
    if (opts->attachment_count > 0 && opts->attachments != nullptr) {
        for (size_t i = 0; i < opts->attachment_count; ++i) {
            std::string fname;
            std::string fmime;
            std::vector<std::uint8_t> fbytes;
            if (!read_attachment_input(opts->attachments[i], fname, fmime, fbytes, err)) {
                emitter.emit_terminal_failure(false);
                return err && err->status != WP_OK ? err->status : WP_ERR_INVALID_ARG;
            }
            json::JsonBuilder ujb;
            auto *uroot = ujb.make_root_obj();
            auto *du = ujb.new_obj();
            ujb.obj_add_str(du, "fileData", base64_encode_bytes(fbytes.data(), fbytes.size()));
            ujb.obj_add_str(du, "fileName", fname);
            ujb.obj_add_str(du, "fileMimeType", fmime);
            ujb.obj_add_str(du, "fileSource", "SELF_UPLOAD_FILE_SOURCE");
            ujb.obj_add_val(uroot, "directUpload", du);
            auto udoc = http_send_json(
                transport_.handle,
                "POST",
                "/rest/app-chat/upload-file-v2/complete",
                default_headers(false),
                cookies_,
                ujb.dump().value_or("{}"),
                true,
                opts->cancel_token,
                err
            );
            if (!udoc.has_value()) {
                emitter.emit_terminal_failure(false);
                return err && err->status != WP_OK ? err->status : WP_ERR_REQUEST_NOT_SENT;
            }
            std::string asset_id;
            if (auto a = json::JsonDoc::as_str(udoc->ptr("/fileMetadata/assetId"))) asset_id.assign(*a);
            else if (auto b = json::JsonDoc::as_str(udoc->ptr("/fileMetadata/fileMetadataId"))) {
                asset_id.assign(*b);
            }
            if (!asset_id.empty()) {
                if (fmime.rfind("image/", 0) == 0) uploaded_image_ids.push_back(asset_id);
                else uploaded_file_ids.push_back(asset_id);
            }
        }
    }

    json::JsonBuilder jb;
    auto *root = jb.make_root_obj();
    jb.obj_add_str(root, "message", prompt);
    jb.obj_add_str(root, "parentResponseId", parent_id);
    auto *farr = jb.new_arr();
    for (const auto &id : uploaded_file_ids) jb.arr_append_str(farr, id);
    jb.obj_add_val(root, "fileAttachments", farr);
    auto *iarr = jb.new_arr();
    for (const auto &id : uploaded_image_ids) jb.arr_append_str(iarr, id);
    jb.obj_add_val(root, "imageAttachments", iarr);
    jb.obj_add_bool(root, "disableSearch", false);
    jb.obj_add_bool(root, "temporary", opts->temporary != 0);
    jb.obj_add_bool(root, "isRegenRequest", opts->action == WP_ACTION_RETRY);
    if (!sv_from_c(opts->project_id).empty()) {
        jb.obj_add_str(root, "workspaceId", sv_from_c(opts->project_id));
    }
    if (opts->tool == WP_TOOL_IMAGE_GENERATION) {
        jb.obj_add_bool(root, "enableImageGeneration", true);
    }
    jb.obj_add_str(root, "modelName", sv_from_c(opts->model).empty() ? "grok-3" : sv_from_c(opts->model));

    std::string path = chat_id.empty()
                           ? "/rest/app-chat/conversations/new"
                           : ("/rest/app-chat/conversations/" + url_encode(chat_id) + "/responses");
    auto body_str = jb.dump();
    const auto hdrs = default_headers(true);
    std::vector<wp_kv_t> hkv;
    for (const auto &[k, v] : hdrs) hkv.push_back(wp_kv_t{c_from_sv(k), c_from_sv(v)});
    std::vector<wp_kv_t> ckv;
    for (const auto &[k, v] : cookies_) ckv.push_back(wp_kv_t{c_from_sv(k), c_from_sv(v)});

    wp_http_request_t req{};
    wp_http_request_init(&req);
    req.method = c_from_sv("POST");
    req.url = c_from_sv(path);
    req.headers = wp_kv_list_t{hkv.data(), hkv.size()};
    req.cookies = wp_kv_list_t{ckv.empty() ? nullptr : ckv.data(), ckv.size()};
    req.body = wp_bytes_view_t{reinterpret_cast<const uint8_t *>(body_str->data()), body_str->size()};
    req.check_status = 1;

    struct StreamCtx {
        StreamEventEmitter &emitter;
        std::string line_buf;
        GrokTextFilter text_filter;
        GrokTextFilter analysis_filter;
        std::string conversation_id;
        std::string response_id;
        bool complete = false;
        wp_status_t frame_rc = WP_OK;
        wp_error_t *out_err = nullptr;
    } sctx{
        emitter,
        {},
        {},
        {},
        std::string(chat_id),
        {},
        false,
        WP_OK,
        err,
    };

    auto process_json_line = [&](std::string_view json_str) -> int {
        while (!json_str.empty() && std::isspace(static_cast<unsigned char>(json_str.front()))) {
            json_str.remove_prefix(1);
        }
        while (!json_str.empty() && std::isspace(static_cast<unsigned char>(json_str.back()))) {
            json_str.remove_suffix(1);
        }
        if (json_str.empty() || json_str == "[DONE]") return 0;

        auto doc = json::JsonDoc::parse(json_str, nullptr);
        if (!doc.has_value() || !yyjson_is_obj(doc->root())) {
            sctx.frame_rc = set_error(
                sctx.out_err, WP_ERR_COMPATIBILITY, "Grok stream JSON format changed", "grok"
            );
            return 1;
        }
        yyjson_val *chunk = doc->root();
        yyjson_val *result = yyjson_obj_get(chunk, "result");
        if (!yyjson_is_obj(result)) result = chunk;
        yyjson_val *response = yyjson_obj_get(result, "response");
        if (!yyjson_is_obj(response)) response = result;

        yyjson_val *conv = yyjson_obj_get(result, "conversation");
        if (yyjson_is_obj(conv)) {
            if (auto cid = json::JsonDoc::as_str(yyjson_obj_get(conv, "conversationId"));
                cid.has_value() && !cid->empty()) {
                sctx.conversation_id.assign(*cid);
            }
        }
        if (sctx.conversation_id.empty()) {
            if (auto cid = json::JsonDoc::as_str(yyjson_obj_get(result, "conversationId"));
                cid.has_value() && !cid->empty()) {
                sctx.conversation_id.assign(*cid);
            } else if (auto cid2 = json::JsonDoc::as_str(yyjson_obj_get(response, "conversationId"));
                       cid2.has_value() && !cid2->empty()) {
                sctx.conversation_id.assign(*cid2);
            }
        }

        if (yyjson_val *err_v = yyjson_obj_get(response, "error")) {
            sctx.frame_rc = classify_grok_stream_error(err_v, sctx.out_err);
            return 1;
        }
        if (yyjson_val *err_v = yyjson_obj_get(result, "error")) {
            sctx.frame_rc = classify_grok_stream_error(err_v, sctx.out_err);
            return 1;
        }

        if (yyjson_val *native = yyjson_obj_get(response, "modelResponse"); yyjson_is_obj(native)) {
            if (auto rid = json::JsonDoc::as_str(yyjson_obj_get(native, "responseId"));
                rid.has_value() && !rid->empty()) {
                sctx.response_id.assign(*rid);
            }
            if (yyjson_val *ws = yyjson_obj_get(native, "webSearchResults");
                yyjson_is_arr(ws) && yyjson_arr_size(ws) > 0) {
                if (!emitter.emit_source(json::JsonDoc::stringify(ws))) return 1;
            }
            if (yyjson_val *imgs = yyjson_obj_get(native, "generatedImageUrls");
                yyjson_is_arr(imgs) && yyjson_arr_size(imgs) > 0) {
                if (!emitter.emit_artifact("image", "generated-image", json::JsonDoc::stringify(imgs))) {
                    return 1;
                }
            }
            if (json::JsonDoc::as_bool(yyjson_obj_get(native, "partial")) == false) {
                sctx.complete = true;
            }
        }

        if (auto tok = json::JsonDoc::as_str(yyjson_obj_get(response, "token"));
            tok.has_value() && !tok->empty()) {
            bool analysis = json::JsonDoc::as_bool(yyjson_obj_get(response, "isThinking")) == true;
            if (!analysis) {
                auto tag = json::JsonDoc::as_str(yyjson_obj_get(response, "messageTag"));
                analysis = (tag == "header" || tag == "summary");
            }
            std::string vis =
                analysis ? sctx.analysis_filter.feed(*tok, false) : sctx.text_filter.feed(*tok, false);
            if (!vis.empty()) {
                bool ok = analysis ? emitter.emit_thinking_delta("analysis", vis)
                                   : emitter.emit_output_delta("final", vis);
                if (!ok) return 1;
            }
        }

        if (sctx.response_id.empty()) {
            if (auto rid = json::JsonDoc::as_str(yyjson_obj_get(response, "responseId"));
                rid.has_value() && !rid->empty()) {
                sctx.response_id.assign(*rid);
            }
        }
        if (json::JsonDoc::as_bool(yyjson_obj_get(response, "done")) == true ||
            json::JsonDoc::as_bool(yyjson_obj_get(response, "finished")) == true) {
            sctx.complete = true;
        }
        return 0;
    };

    auto process_line = [&](std::string_view line) -> int {
        while (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        if (line.empty() || line.front() == ':' || line.starts_with("event:") ||
            line.starts_with("id:") || line.starts_with("retry:")) {
            return 0;
        }
        if (line.starts_with("data:")) {
            line.remove_prefix(5);
            if (!line.empty() && line.front() == ' ') line.remove_prefix(1);
        }
        return process_json_line(line);
    };

    struct Wrap {
        StreamCtx *ctx;
        decltype(process_line) *fn;
    } wrap{&sctx, &process_line};

    auto stream_cb = [](wp_bytes_view_t bytes, void *ud) -> int {
        auto *w = static_cast<Wrap *>(ud);
        auto &buffer = w->ctx->line_buf;
        const size_t start = buffer.size();
        buffer.append(reinterpret_cast<const char *>(bytes.data), bytes.len);
        size_t pos = 0;
        for (size_t nl = buffer.find('\n', start); nl != std::string::npos; nl = buffer.find('\n', pos)) {
            if ((*(w->fn))(std::string_view(buffer).substr(pos, nl - pos)) != 0) return 1;
            pos = nl + 1;
        }
        if (pos > 0) buffer.erase(0, pos);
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

    if (!sctx.line_buf.empty() && !emitter.aborted()) {
        if (process_line(sctx.line_buf) != 0 && sctx.frame_rc != WP_OK) {
            emitter.emit_terminal_failure(false);
            return sctx.frame_rc;
        }
        sctx.line_buf.clear();
    }

    // Flush any remaining tail buffered in text/analysis filters.
    if (!emitter.aborted()) {
        std::string tail_a = sctx.analysis_filter.feed({}, true);
        if (!tail_a.empty()) emitter.emit_thinking_delta("analysis", tail_a);
        std::string tail_t = sctx.text_filter.feed({}, true);
        if (!tail_t.empty()) emitter.emit_output_delta("final", tail_t);
    }

    if (!emitter.aborted()) {
        if (sctx.conversation_id.empty()) {
            emitter.emit_terminal_failure(false);
            return set_error(err, WP_ERR_PROVIDER, "Grok did not return a conversation ID", "grok");
        }
        if (!sctx.complete) {
            emitter.emit_terminal_failure(false);
            return set_error(err, WP_ERR_STREAM, "Grok stream ended before response completion", "grok");
        }
        if (!sctx.response_id.empty()) {
            continuations_.put(sctx.conversation_id, sctx.response_id, sctx.response_id.size());
        }
        emitter.emit_complete("{\"conversation_id\":\"" + sctx.conversation_id + "\"}");
    }
    return emitter.result(err, "grok");
}

wp_status_t GrokProviderEngine::get_project(
    std::string_view project_id, std::string &out_json, wp_error_t *err
) {
    HttpRespGuard resp;
    std::string path = "/rest/workspaces/" + url_encode(project_id);
    wp_status_t rc = http_send_raw(
        transport_.handle, "GET", path, default_headers(), cookies_, {}, true, nullptr, resp, nullptr, err
    );
    if (rc != WP_OK) return rc;
    out_json.assign(resp.text());
    return WP_OK;
}

wp_status_t GrokProviderEngine::create_project(
    std::string_view name,
    std::string_view instructions,
    std::string &out_json,
    wp_error_t *err
) {
    json::JsonBuilder jb;
    auto *root = jb.make_root_obj();
    jb.obj_add_str(root, "name", name);
    jb.obj_add_str(root, "customInstructions", instructions);
    HttpRespGuard resp;
    wp_status_t rc = http_send_raw(
        transport_.handle,
        "POST",
        "/rest/workspaces",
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

wp_status_t GrokProviderEngine::update_project(
    std::string_view project_id,
    std::string_view name,
    std::string_view instructions,
    std::string &out_json,
    wp_error_t *err
) {
    json::JsonBuilder jb;
    auto *root = jb.make_root_obj();
    if (!name.empty()) jb.obj_add_str(root, "name", name);
    if (!instructions.empty()) jb.obj_add_str(root, "customInstructions", instructions);
    HttpRespGuard resp;
    std::string path = "/rest/workspaces/" + url_encode(project_id);
    wp_status_t rc = http_send_raw(
        transport_.handle,
        "PATCH",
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

wp_status_t GrokProviderEngine::delete_project(std::string_view project_id, wp_error_t *err) {
    HttpRespGuard resp;
    std::string path = "/rest/workspaces/" + url_encode(project_id);
    return http_send_raw(
        transport_.handle, "DELETE", path, default_headers(), cookies_, {}, true, nullptr, resp, nullptr, err
    );
}

wp_status_t GrokProviderEngine::move_chat_to_project(
    std::string_view chat_id, std::string_view project_id, wp_error_t *err
) {
    json::JsonBuilder jb;
    auto *root = jb.make_root_obj();
    if (project_id.empty()) jb.obj_add_null(root, "workspaceId");
    else jb.obj_add_str(root, "workspaceId", project_id);
    HttpRespGuard resp;
    std::string path = "/rest/app-chat/conversations/" + url_encode(chat_id);
    return http_send_raw(
        transport_.handle,
        "PATCH",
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

wp_status_t GrokProviderEngine::list_project_attachments(
    std::string_view project_id, std::string &out_json, wp_error_t *err
) {
    HttpRespGuard resp;
    std::string path = "/rest/workspaces/" + url_encode(project_id) + "/files";
    wp_status_t rc = http_send_raw(
        transport_.handle, "GET", path, default_headers(), cookies_, {}, true, nullptr, resp, nullptr, err
    );
    if (rc != WP_OK) return rc;
    out_json.assign(resp.text());
    return WP_OK;
}

wp_status_t GrokProviderEngine::upload_project_attachment(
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
    jb.obj_add_str(root, "fileName", filename);
    jb.obj_add_str(root, "mimeType", mime_type);
    if (data && len > 0) {
        jb.obj_add_str(root, "content", std::string_view(reinterpret_cast<const char *>(data), len));
    }
    HttpRespGuard resp;
    std::string path = "/rest/workspaces/" + url_encode(project_id) + "/files";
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

wp_status_t GrokProviderEngine::delete_project_attachment(
    std::string_view project_id, std::string_view attachment_id, wp_error_t *err
) {
    HttpRespGuard resp;
    std::string path =
        "/rest/workspaces/" + url_encode(project_id) + "/files/" + url_encode(attachment_id);
    return http_send_raw(
        transport_.handle, "DELETE", path, default_headers(), cookies_, {}, true, nullptr, resp, nullptr, err
    );
}

wp_status_t GrokProviderEngine::download_resource(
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

wp_status_t GrokProviderEngine::verify_account(std::string &out_json, wp_error_t *err) {
    HttpRespGuard resp;
    wp_status_t rc = http_send_raw(
        transport_.handle, "GET", "/rest/app-chat/models", default_headers(), cookies_, {}, true,
        nullptr, resp, nullptr, err
    );
    if (rc != WP_OK) return rc;
    out_json.assign(resp.text());
    return WP_OK;
}

wp_status_t GrokProviderEngine::list_project_chats(
    std::string_view project_id,
    std::uint32_t limit,
    std::string_view,
    std::string &out_json,
    wp_error_t *err
) {
    std::string path = "/rest/workspaces/" + url_encode(project_id) + "/conversations?pageSize=" +
                       std::to_string(limit > 0 ? limit : 50u);
    HttpRespGuard resp;
    wp_status_t rc = http_send_raw(
        transport_.handle, "GET", path, default_headers(), cookies_, {}, true, nullptr, resp,
        nullptr, err
    );
    if (rc != WP_OK) return rc;
    out_json.assign(resp.text());
    return WP_OK;
}

wp_status_t GrokProviderEngine::project_options(std::string &out_json, wp_error_t *) {
    out_json =
        R"({"fields":["name","instructions"],"sources":[{"id":"text","title":"Text"},{"id":"file","title":"File","accept":"*/*"}],"remove_sources":true})";
    return WP_OK;
}

wp_status_t GrokProviderEngine::speech_auth_context(
    wp::core::audio::SpeechAuthContext &out, wp_error_t *
) {
    out.provider = WP_PROVIDER_GROK;
    out.origin = origin_;
    out.cookies = cookies_;
    out.transport = transport_.handle;
    wp_transport_config_init(&out.transport_cfg);
    return WP_OK;
}

}  // namespace wp::core::providers
