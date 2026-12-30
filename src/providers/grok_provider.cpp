#include "providers/grok_provider.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <unordered_set>

#include "audio/speech_engines.hpp"
#include "error.hpp"
#include "json/json.hpp"

namespace wp::core::providers {

namespace {

constexpr std::string_view kToolOpen = "<xai:tool_usage_card";
constexpr std::string_view kToolClose = "</xai:tool_usage_card>";
constexpr std::string_view kRenderOpen = "<grok:render";
constexpr std::string_view kRenderClose = "</grok:render>";
constexpr size_t kMaxMarkerLen = 22;  // len("</xai:tool_usage_card>")
constexpr std::string_view kLocaleBody = R"({"locale":"en"})";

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

std::string resolve_grok_asset_url(std::string_view raw) {
    if (raw.empty()) return {};
    if (raw.starts_with("http://") || raw.starts_with("https://")) return std::string(raw);
    if (raw.front() == '/') return "https://assets.grok.com" + std::string(raw);
    return "https://assets.grok.com/" + std::string(raw);
}

std::string guess_grok_image_name(std::string_view url) {
    size_t slash = url.rfind('/');
    std::string_view tail = slash == std::string_view::npos ? url : url.substr(slash + 1);
    size_t q = tail.find_first_of("?#");
    if (q != std::string_view::npos) tail = tail.substr(0, q);
    return tail.empty() ? std::string("generated-image.png") : std::string(tail);
}

std::string guess_grok_image_mime(std::string_view name) {
    std::string low = ascii_lower(name);
    if (low.ends_with(".webp")) return "image/webp";
    if (low.ends_with(".jpg") || low.ends_with(".jpeg")) return "image/jpeg";
    if (low.ends_with(".gif")) return "image/gif";
    return "image/png";
}

std::string strip_dots(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (char ch : s) {
        if (ch != '.') out.push_back(ch);
    }
    return out;
}

std::optional<std::string> fallback_grok_mode(std::string_view id) {
    std::string low = ascii_lower(id);
    if (low == "auto") return "MODEL_MODE_AUTO";
    if (low == "fast") return "MODEL_MODE_FAST";
    if (low == "expert") return "MODEL_MODE_EXPERT";
    if (low == "heavy") return "MODEL_MODE_HEAVY";
    return std::nullopt;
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

async::Task<wp_status_t> GrokProviderEngine::open_async(wp_error_t *err) {
    auto doc = co_await http_send_json_async(
        transport_.handle, "GET", "/rest/user-settings", default_headers(false), cookies_, {}, true, nullptr, err
    );
    if (!doc.has_value()) {
        co_return err && err->status != WP_OK ? err->status : WP_ERR_ACCOUNT_PAUSED;
    }
    co_return WP_OK;
}

async::Task<wp_status_t> GrokProviderEngine::close_async(wp_error_t *) {
    continuations_.clear();
    std::lock_guard<std::mutex> lock(models_mu_);
    cached_models_json_.clear();
    default_model_id_.clear();
    mode_specs_.clear();
    models_expiry_ = {};
    co_return WP_OK;
}

void GrokProviderEngine::resolve_model_spec(
    std::string_view requested,
    std::string &out_mode,
    std::string &out_name
) const {
    out_mode.clear();
    out_name.clear();
    std::string key(requested);
    {
        std::lock_guard<std::mutex> lock(models_mu_);
        if (key.empty()) key = default_model_id_;
        if (!key.empty()) {
            auto it = mode_specs_.find(key);
            if (it != mode_specs_.end()) {
                out_mode = it->second.model_mode;
                out_name = it->second.model_name;
                return;
            }
        }
    }
    if (key.empty()) {
        out_mode = "MODEL_MODE_AUTO";
        return;
    }
    if (auto fm = fallback_grok_mode(key)) {
        out_mode = *fm;
        if (ascii_lower(key) == "fast") out_name = "grok-3";
        return;
    }
    out_name = key;
}

async::Task<wp_status_t> GrokProviderEngine::list_models_async(
    bool force_refresh,
    std::string &out_json,
    wp_error_t *err
) {
    {
        std::lock_guard<std::mutex> lock(models_mu_);
        if (!force_refresh && !cached_models_json_.empty() &&
            std::chrono::steady_clock::now() < models_expiry_) {
            out_json = cached_models_json_;
            co_return WP_OK;
        }
    }

    auto modes_doc = co_await http_send_json_async(
        transport_.handle, "POST", "/rest/modes", default_headers(false), cookies_,
        std::string(kLocaleBody), true, nullptr, err
    );
    if (!modes_doc.has_value()) {
        co_return (err && err->status != WP_OK) ? err->status : WP_ERR_PROVIDER;
    }
    auto models_doc = co_await http_send_json_async(
        transport_.handle, "POST", "/rest/models", default_headers(false), cookies_,
        std::string(kLocaleBody), true, nullptr, err
    );
    if (!models_doc.has_value()) {
        co_return (err && err->status != WP_OK) ? err->status : WP_ERR_PROVIDER;
    }

    yyjson_val *modes_arr = yyjson_obj_get(modes_doc->root(), "modes");
    yyjson_val *details_arr = yyjson_obj_get(models_doc->root(), "models");
    if (!yyjson_is_arr(modes_arr) || !yyjson_is_arr(details_arr)) {
        co_return set_error(
            err, WP_ERR_COMPATIBILITY, "Grok model catalog response contract changed", "grok"
        );
    }

    struct DetailInfo {
        std::string model_id;
        std::string model_mode;
        std::string name;
    };
    std::unordered_map<std::string, std::unordered_map<std::string, DetailInfo>> by_mode;
    std::unordered_map<std::string, DetailInfo> by_id;
    size_t di = 0, dm = 0;
    yyjson_val *ditem = nullptr;
    yyjson_arr_foreach(details_arr, di, dm, ditem) {
        if (!yyjson_is_obj(ditem)) continue;
        auto mid = json::JsonDoc::as_str(yyjson_obj_get(ditem, "modelId"));
        auto mmode = json::JsonDoc::as_str(yyjson_obj_get(ditem, "modelMode"));
        if (!mid.has_value() || mid->empty() || !mmode.has_value() || mmode->empty()) continue;
        DetailInfo info;
        info.model_id = std::string(*mid);
        info.model_mode = std::string(*mmode);
        if (auto n = json::JsonDoc::as_str(yyjson_obj_get(ditem, "name"))) info.name = std::string(*n);
        by_mode[info.model_mode][info.model_id] = info;
        by_id[info.model_id] = info;
        by_id.try_emplace(strip_dots(info.model_id), info);
    }

    json::JsonBuilder jb;
    auto *root = jb.make_root_obj();
    auto *out_arr = jb.new_arr();
    std::unordered_map<std::string, ModeSpec> new_specs;
    std::string first_id;
    std::string chosen_default;
    auto requested_default = json::JsonDoc::as_str(yyjson_obj_get(modes_doc->root(), "defaultModeId"));

    size_t mi = 0, mm = 0;
    yyjson_val *mitem = nullptr;
    yyjson_arr_foreach(modes_arr, mi, mm, mitem) {
        if (!yyjson_is_obj(mitem)) continue;
        auto id_sv = json::JsonDoc::as_str(yyjson_obj_get(mitem, "id"));
        if (!id_sv.has_value() || id_sv->empty()) continue;
        if (*id_sv == "build" || *id_sv == "imagine" || *id_sv == "voice") continue;

        yyjson_val *avail = yyjson_obj_get(mitem, "availability");
        if (!yyjson_is_obj(avail) || !yyjson_is_obj(yyjson_obj_get(avail, "available"))) continue;
        if ((yyjson_obj_get(avail, "requiresUpgrade") != nullptr &&
             !yyjson_is_null(yyjson_obj_get(avail, "requiresUpgrade"))) ||
            (yyjson_obj_get(avail, "unavailable") != nullptr &&
             !yyjson_is_null(yyjson_obj_get(avail, "unavailable"))) ||
            (yyjson_obj_get(avail, "comingSoon") != nullptr &&
             !yyjson_is_null(yyjson_obj_get(avail, "comingSoon")))) {
            continue;
        }

        std::string model_id(*id_sv);
        std::string title = model_id;
        if (auto t = json::JsonDoc::as_str(yyjson_obj_get(mitem, "title")); t.has_value() && !t->empty()) {
            title = std::string(*t);
        }

        std::string model_mode;
        if (auto mm_sv = json::JsonDoc::as_str(yyjson_obj_get(mitem, "modelMode"));
            mm_sv.has_value() && !mm_sv->empty()) {
            model_mode = std::string(*mm_sv);
        } else if (auto fm = fallback_grok_mode(model_id)) {
            model_mode = *fm;
        } else {
            auto bit = by_id.find(model_id);
            if (bit == by_id.end()) bit = by_id.find(strip_dots(model_id));
            if (bit != by_id.end()) model_mode = bit->second.model_mode;
        }

        std::string model_name;
        auto mode_it = by_mode.find(model_mode);
        if (mode_it != by_mode.end()) {
            const auto &matches = mode_it->second;
            auto dit = matches.find(model_id);
            if (dit == matches.end()) dit = matches.find(strip_dots(model_id));
            if (dit == matches.end() && matches.size() == 1) dit = matches.begin();
            if (dit != matches.end()) {
                model_name = dit->second.model_id;
                if (!dit->second.name.empty()) title = dit->second.name;
            }
        }

        auto *entry = jb.new_obj();
        jb.obj_add_str(entry, "id", model_id);
        jb.obj_add_str(entry, "name", title);
        if (!model_mode.empty()) jb.obj_add_str(entry, "modelMode", model_mode);
        if (!model_name.empty()) jb.obj_add_str(entry, "modelName", model_name);
        jb.arr_append(out_arr, entry);

        new_specs[model_id] = ModeSpec{model_mode, model_name};
        if (first_id.empty()) first_id = model_id;
        if (requested_default.has_value() && *requested_default == model_id) {
            chosen_default = model_id;
        }
    }

    if (chosen_default.empty()) chosen_default = first_id;
    if (!chosen_default.empty()) jb.obj_add_str(root, "default_model", chosen_default);
    jb.obj_add_val(root, "models", out_arr);
    auto serialized = jb.dump();
    if (!serialized.has_value()) {
        co_return set_error(err, WP_ERR_OUT_OF_MEMORY, "Failed to serialize Grok model catalog");
    }

    {
        std::lock_guard<std::mutex> lock(models_mu_);
        cached_models_json_ = *serialized;
        default_model_id_ = chosen_default;
        mode_specs_ = std::move(new_specs);
        models_expiry_ = std::chrono::steady_clock::now() + std::chrono::seconds(300);
    }
    out_json = std::move(*serialized);
    co_return WP_OK;
}

async::Task<wp_status_t> GrokProviderEngine::list_chats_async(
    std::string cursor,
    std::uint32_t limit,
    std::string &out_json,
    wp_error_t *err
) {
    std::uint32_t lim = limit == 0 ? 50u : limit;
    std::string path = "/rest/app-chat/conversations?pageSize=" + std::to_string(lim);
    if (!cursor.empty()) path += "&cursor=" + url_encode(cursor);
    HttpRespGuard resp;
    wp_status_t rc = co_await http_send_raw_async(
        transport_.handle, "GET", std::move(path), default_headers(false), cookies_, {}, true, nullptr, resp, nullptr, err
    );
    if (rc != WP_OK) co_return rc;
    out_json = normalize_page_json(resp.text(), false);
    co_return WP_OK;
}

async::Task<wp_status_t> GrokProviderEngine::get_chat_async(
    std::string chat_id,
    std::string &out_json,
    wp_error_t *err
) {
    if (chat_id.empty()) {
        co_return set_error(err, WP_ERR_INVALID_ARG, "chat_id must not be empty", "grok");
    }
    HttpRespGuard resp;
    wp_status_t rc = co_await http_send_raw_async(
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
    if (rc != WP_OK) co_return rc;
    out_json.assign(resp.text());
    co_return WP_OK;
}

async::Task<wp_status_t> GrokProviderEngine::rename_chat_async(
    std::string chat_id,
    std::string title,
    wp_error_t *err
) {
    if (chat_id.empty() || title.empty()) {
        co_return set_error(err, WP_ERR_INVALID_ARG, "chat_id and title must not be empty", "grok");
    }
    json::JsonBuilder jb;
    auto *root = jb.make_root_obj();
    jb.obj_add_str(root, "title", title);
    auto payload = jb.dump();
    HttpRespGuard resp;
    co_return co_await http_send_raw_async(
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

async::Task<wp_status_t> GrokProviderEngine::delete_chat_async(std::string chat_id, wp_error_t *err) {
    if (chat_id.empty()) {
        co_return set_error(err, WP_ERR_INVALID_ARG, "chat_id must not be empty", "grok");
    }
    continuations_.invalidate(chat_id);
    HttpRespGuard resp;
    co_return co_await http_send_raw_async(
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

async::Task<wp_status_t> GrokProviderEngine::list_projects_async(
    std::string cursor,
    std::uint32_t,
    std::string &out_json,
    wp_error_t *err
) {
    std::string path = "/rest/workspaces";
    if (!cursor.empty()) path += "?cursor=" + url_encode(cursor);
    HttpRespGuard resp;
    wp_status_t rc = co_await http_send_raw_async(
        transport_.handle, "GET", std::move(path), default_headers(false), cookies_, {}, true, nullptr, resp, nullptr, err
    );
    if (rc != WP_OK) co_return rc;
    out_json = normalize_page_json(resp.text(), true);
    co_return WP_OK;
}

wp_status_t GrokProviderEngine::audio_limits(std::string &out_json, wp_error_t *) {
    out_json = wp::core::audio::provider_audio_limits_json(WP_PROVIDER_GROK);
    return WP_OK;
}

async::Task<wp_status_t> GrokProviderEngine::send_stream_async(
    const wp_chat_send_options_t *opts,
    wp_stream_event_cb on_event,
    transport::BackpressureController *bp,
    void *userdata,
    wp_timing_snapshot_t *out_timing,
    wp_error_t *err
) {
    std::string chat_id(sv_from_c(opts->chat_id));
    std::string prompt(sv_from_c(opts->prompt));
    std::string model_req(sv_from_c(opts->model));
    std::string project_id(sv_from_c(opts->project_id));
    std::string target_msg(sv_from_c(opts->target_message_id));
    wp_tool_kind_t tool = opts->tool;
    uint8_t temporary = opts->temporary;
    wp_message_action_t action = opts->action;
    wp_cancel_token_t *cancel_tok = opts->cancel_token;

    if (prompt.empty() && action != WP_ACTION_RETRY) {
        co_return set_error(err, WP_ERR_INVALID_ARG, "Prompt must not be empty", "grok");
    }

    StreamEventEmitter emitter(on_event, userdata);
    emitter.mark_preparing();

    std::string parent_id;
    if (!target_msg.empty()) {
        parent_id = target_msg;
    } else if (!chat_id.empty()) {
        if (auto cached = continuations_.get(chat_id)) {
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
                co_return err && err->status != WP_OK ? err->status : WP_ERR_INVALID_ARG;
            }
            json::JsonBuilder ujb;
            auto *uroot = ujb.make_root_obj();
            auto *du = ujb.new_obj();
            ujb.obj_add_str(du, "fileData", base64_encode_bytes(fbytes.data(), fbytes.size()));
            ujb.obj_add_str(du, "fileName", fname);
            ujb.obj_add_str(du, "fileMimeType", fmime);
            ujb.obj_add_str(du, "fileSource", "SELF_UPLOAD_FILE_SOURCE");
            ujb.obj_add_val(uroot, "directUpload", du);
            auto udoc = co_await http_send_json_async(
                transport_.handle,
                "POST",
                "/rest/app-chat/upload-file-v2/complete",
                default_headers(false),
                cookies_,
                ujb.dump().value_or("{}"),
                true,
                cancel_tok,
                err
            );
            if (!udoc.has_value()) {
                emitter.emit_terminal_failure(false);
                co_return err && err->status != WP_OK ? err->status : WP_ERR_REQUEST_NOT_SENT;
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
    jb.obj_add_bool(root, "temporary", temporary != 0);
    jb.obj_add_bool(root, "isRegenRequest", action == WP_ACTION_RETRY);
    if (!project_id.empty()) {
        auto *warr = jb.new_arr();
        jb.arr_append_str(warr, project_id);
        jb.obj_add_val(root, "workspaceIds", warr);
    }
    if (tool == WP_TOOL_IMAGE_GENERATION) {
        jb.obj_add_bool(root, "enableImageGeneration", true);
    }
    std::string model_mode;
    std::string model_name;
    resolve_model_spec(model_req, model_mode, model_name);
    if (!model_mode.empty()) jb.obj_add_str(root, "modelMode", model_mode);
    if (!model_name.empty()) jb.obj_add_str(root, "modelName", model_name);
    else if (model_mode.empty()) jb.obj_add_str(root, "modelName", "grok-3");

    std::string path = chat_id.empty()
                           ? "/rest/app-chat/conversations/new"
                           : ("/rest/app-chat/conversations/" + url_encode(chat_id) + "/responses");
    auto body_str = jb.dump();

    struct StreamCtx {
        StreamEventEmitter &emitter;
        std::string line_buf;
        GrokTextFilter text_filter;
        GrokTextFilter analysis_filter;
        std::string conversation_id;
        std::string response_id;
        std::unordered_set<std::string> seen_sources;
        std::unordered_set<std::string> seen_artifacts;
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
        {},
        {},
        false,
        WP_OK,
        err,
    };

    auto emit_meta_from_obj = [&](yyjson_val *obj) -> bool {
        if (!yyjson_is_obj(obj)) return true;
        if (yyjson_val *ws = yyjson_obj_get(obj, "webSearchResults"); yyjson_is_arr(ws)) {
            size_t wi = 0, wm = 0;
            yyjson_val *item = nullptr;
            yyjson_arr_foreach(ws, wi, wm, item) {
                if (yyjson_is_obj(item)) {
                    std::string key;
                    if (auto u = json::JsonDoc::as_str(yyjson_obj_get(item, "url"))) key = std::string(*u);
                    else if (auto t = json::JsonDoc::as_str(yyjson_obj_get(item, "title"))) key = std::string(*t);
                    if (!key.empty() && !sctx.seen_sources.insert(key).second) continue;
                    if (!emitter.emit_source(json::JsonDoc::stringify(item))) return false;
                } else if (auto u = json::JsonDoc::as_str(item); u.has_value() && !u->empty()) {
                    std::string key(*u);
                    if (!sctx.seen_sources.insert(key).second) continue;
                    json::JsonBuilder sjb;
                    auto *so = sjb.make_root_obj();
                    sjb.obj_add_str(so, "url", *u);
                    if (!emitter.emit_source(sjb.dump().value_or("{}"))) return false;
                }
            }
        }
        if (yyjson_val *imgs = yyjson_obj_get(obj, "generatedImageUrls"); yyjson_is_arr(imgs)) {
            size_t ii = 0, im = 0;
            yyjson_val *img = nullptr;
            yyjson_arr_foreach(imgs, ii, im, img) {
                std::string_view raw_url;
                if (auto s = json::JsonDoc::as_str(img)) raw_url = *s;
                else if (yyjson_is_obj(img)) {
                    if (auto u = json::JsonDoc::as_str(yyjson_obj_get(img, "url"))) raw_url = *u;
                    else if (auto iu = json::JsonDoc::as_str(yyjson_obj_get(img, "imageUrl"))) raw_url = *iu;
                }
                if (raw_url.empty()) continue;
                std::string full_url = resolve_grok_asset_url(raw_url);
                if (!sctx.seen_artifacts.insert(full_url).second) continue;
                std::string name = guess_grok_image_name(full_url);
                std::string mime = guess_grok_image_mime(name);
                json::JsonBuilder ajb;
                auto *ao = ajb.make_root_obj();
                ajb.obj_add_str(ao, "kind", "image");
                ajb.obj_add_str(ao, "name", name);
                ajb.obj_add_str(ao, "url", full_url);
                ajb.obj_add_str(ao, "download_url", full_url);
                ajb.obj_add_str(ao, "mime_type", mime);
                if (!emitter.emit_artifact("image", name, ajb.dump().value_or("{}"))) return false;
            }
        }
        return true;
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

        if (yyjson_val *err_v = yyjson_obj_get(response, "error");
            err_v != nullptr && !yyjson_is_null(err_v)) {
            sctx.frame_rc = classify_grok_stream_error(err_v, sctx.out_err);
            return 1;
        }
        if (yyjson_val *err_v = yyjson_obj_get(result, "error");
            err_v != nullptr && !yyjson_is_null(err_v)) {
            sctx.frame_rc = classify_grok_stream_error(err_v, sctx.out_err);
            return 1;
        }

        if (!emit_meta_from_obj(response)) return 1;
        if (yyjson_val *native = yyjson_obj_get(response, "modelResponse"); yyjson_is_obj(native)) {
            if (auto rid = json::JsonDoc::as_str(yyjson_obj_get(native, "responseId"));
                rid.has_value() && !rid->empty()) {
                sctx.response_id.assign(*rid);
            }
            if (!emit_meta_from_obj(native)) return 1;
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
    wp_status_t tr_rc = co_await http_stream_async(
        transport_.handle,
        "POST",
        std::move(path),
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

    if (!sctx.line_buf.empty() && !emitter.aborted()) {
        if (process_line(sctx.line_buf) != 0 && sctx.frame_rc != WP_OK) {
            emitter.emit_terminal_failure(false);
            co_return sctx.frame_rc;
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
            co_return set_error(err, WP_ERR_PROVIDER, "Grok did not return a conversation ID", "grok");
        }
        if (!sctx.complete) {
            emitter.emit_terminal_failure(false);
            co_return set_error(err, WP_ERR_STREAM, "Grok stream ended before response completion", "grok");
        }
        if (!sctx.response_id.empty()) {
            continuations_.put(sctx.conversation_id, sctx.response_id, sctx.response_id.size());
        }
        emitter.emit_complete("{\"conversation_id\":\"" + sctx.conversation_id + "\"}");
    }
    co_return emitter.result(err, "grok");
}

async::Task<wp_status_t> GrokProviderEngine::get_project_async(
    std::string project_id, std::string &out_json, wp_error_t *err
) {
    HttpRespGuard resp;
    std::string path = "/rest/workspaces/" + url_encode(project_id);
    wp_status_t rc = co_await http_send_raw_async(
        transport_.handle, "GET", std::move(path), default_headers(), cookies_, {}, true, nullptr, resp, nullptr, err
    );
    if (rc != WP_OK) co_return rc;
    out_json.assign(resp.text());

    auto pdoc = json::JsonDoc::parse(out_json, nullptr);
    if (pdoc.has_value() && yyjson_is_obj(pdoc->root()) &&
        yyjson_obj_get(pdoc->root(), "files") == nullptr) {
        std::string files_json;
        if ((co_await list_project_attachments_async(project_id, files_json, nullptr)) == WP_OK) {
            auto fdoc = json::JsonDoc::parse(files_json, nullptr);
            yyjson_val *farr = nullptr;
            if (fdoc.has_value()) {
                if (yyjson_is_arr(fdoc->root())) farr = fdoc->root();
                else if (yyjson_is_obj(fdoc->root())) {
                    farr = yyjson_obj_get(fdoc->root(), "files");
                    if (!farr) farr = yyjson_obj_get(fdoc->root(), "items");
                }
            }
            if (farr != nullptr && yyjson_is_arr(farr) && out_json.size() >= 2 && out_json.back() == '}') {
                out_json.pop_back();
                out_json += ",\"files\":" + json::JsonDoc::stringify(farr) + "}";
            }
        }
    }
    co_return WP_OK;
}

async::Task<wp_status_t> GrokProviderEngine::create_project_async(
    std::string name,
    std::string instructions,
    std::string &out_json,
    wp_error_t *err
) {
    json::JsonBuilder jb;
    auto *root = jb.make_root_obj();
    jb.obj_add_str(root, "name", name);
    jb.obj_add_str(root, "customPersonality", instructions);
    HttpRespGuard resp;
    wp_status_t rc = co_await http_send_raw_async(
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
    if (rc != WP_OK) co_return rc;
    out_json.assign(resp.text());
    co_return WP_OK;
}

async::Task<wp_status_t> GrokProviderEngine::update_project_async(
    std::string project_id,
    std::string name,
    std::string instructions,
    std::string &out_json,
    wp_error_t *err
) {
    json::JsonBuilder jb;
    auto *root = jb.make_root_obj();
    if (!name.empty()) jb.obj_add_str(root, "name", name);
    if (!instructions.empty()) jb.obj_add_str(root, "customPersonality", instructions);
    HttpRespGuard resp;
    std::string path = "/rest/workspaces/" + url_encode(project_id);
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

async::Task<wp_status_t> GrokProviderEngine::delete_project_async(std::string project_id, wp_error_t *err) {
    HttpRespGuard resp;
    std::string path = "/rest/workspaces/" + url_encode(project_id);
    co_return co_await http_send_raw_async(
        transport_.handle, "DELETE", std::move(path), default_headers(), cookies_, {}, true, nullptr, resp, nullptr, err
    );
}

async::Task<wp_status_t> GrokProviderEngine::move_chat_to_project_async(
    std::string chat_id, std::string project_id, wp_error_t *err
) {
    if (!project_id.empty()) {
        json::JsonBuilder jb;
        auto *root = jb.make_root_obj();
        jb.obj_add_str(root, "conversationId", chat_id);
        HttpRespGuard resp;
        std::string path = "/rest/workspaces/" + url_encode(project_id) + "/conversations";
        co_return co_await http_send_raw_async(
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
    }
    json::JsonBuilder jb;
    auto *root = jb.make_root_obj();
    jb.obj_add_null(root, "workspaceId");
    HttpRespGuard resp;
    std::string path = "/rest/app-chat/conversations/" + url_encode(chat_id);
    co_return co_await http_send_raw_async(
        transport_.handle,
        "PATCH",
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

async::Task<wp_status_t> GrokProviderEngine::list_project_attachments_async(
    std::string project_id, std::string &out_json, wp_error_t *err
) {
    HttpRespGuard resp;
    std::string path = "/rest/workspaces/" + url_encode(project_id) + "/files?recursive=true";
    wp_status_t rc = co_await http_send_raw_async(
        transport_.handle, "GET", std::move(path), default_headers(), cookies_, {}, true, nullptr, resp, nullptr, err
    );
    if (rc != WP_OK) co_return rc;
    out_json.assign(resp.text());
    co_return WP_OK;
}

async::Task<wp_status_t> GrokProviderEngine::upload_project_attachment_async(
    std::string project_id,
    std::string filename,
    std::string mime_type,
    std::vector<std::uint8_t> data,
    std::string &out_json,
    wp_error_t *err
) {
    json::JsonBuilder jb;
    auto *root = jb.make_root_obj();
    jb.obj_add_str(root, "fileName", filename);
    jb.obj_add_str(
        root, "mimeType", mime_type.empty() ? std::string_view("text/plain") : std::string_view(mime_type)
    );
    std::string b64 = !data.empty() ? base64_encode_bytes(data.data(), data.size()) : std::string{};
    jb.obj_add_str(root, "content", b64);
    HttpRespGuard resp;
    std::string path = "/rest/workspaces/" + url_encode(project_id) + "/files/upload";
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
    if (auto doc = json::JsonDoc::parse(resp.text(), nullptr);
        doc.has_value() && yyjson_is_obj(doc->root())) {
        if (yyjson_val *file_obj = yyjson_obj_get(doc->root(), "file"); yyjson_is_obj(file_obj)) {
            out_json = json::JsonDoc::stringify(file_obj);
            co_return WP_OK;
        }
    }
    out_json.assign(resp.text());
    co_return WP_OK;
}

async::Task<wp_status_t> GrokProviderEngine::delete_project_attachment_async(
    std::string project_id, std::string attachment_id, wp_error_t *err
) {
    std::string base = "/rest/workspaces/" + url_encode(project_id);
    std::string list_json;
    std::string path;
    if ((co_await list_project_attachments_async(project_id, list_json, nullptr)) == WP_OK) {
        if (auto doc = json::JsonDoc::parse(list_json, nullptr)) {
            yyjson_val *items = yyjson_is_arr(doc->root())
                                    ? doc->root()
                                    : yyjson_obj_get(doc->root(), "files");
            if (!items && yyjson_is_obj(doc->root())) items = yyjson_obj_get(doc->root(), "items");
            if (yyjson_is_arr(items)) {
                size_t idx = 0, max = 0;
                yyjson_val *it = nullptr;
                yyjson_arr_foreach(items, idx, max, it) {
                    auto fpath = json::JsonDoc::as_str(yyjson_obj_get(it, "path")).value_or("");
                    auto aid = json::JsonDoc::as_str(yyjson_obj_get(it, "assetId")).value_or("");
                    auto fid = json::JsonDoc::as_str(yyjson_obj_get(it, "id")).value_or("");
                    auto name = json::JsonDoc::as_str(yyjson_obj_get(it, "name")).value_or("");
                    if (attachment_id == fpath || attachment_id == aid || attachment_id == fid ||
                        attachment_id == name) {
                        if (!fpath.empty()) {
                            path = base + "/files?path=" + url_encode(fpath) + "&recursive=false";
                        } else if (!aid.empty()) {
                            path = base + "/assets/" + url_encode(aid);
                        }
                        break;
                    }
                }
            }
        }
    }
    if (path.empty()) {
        if (attachment_id.find('/') != std::string::npos ||
            attachment_id.find('.') != std::string::npos) {
            path = base + "/files?path=" + url_encode(attachment_id) + "&recursive=false";
        } else {
            path = base + "/assets/" + url_encode(attachment_id);
        }
    }
    HttpRespGuard resp;
    co_return co_await http_send_raw_async(
        transport_.handle, "DELETE", std::move(path), default_headers(), cookies_, {}, true, nullptr, resp, nullptr, err
    );
}

async::Task<wp_status_t> GrokProviderEngine::download_resource_async(
    std::string,
    std::string resource_uri,
    std::vector<std::uint8_t> &out_bytes,
    std::string &out_mime_type,
    wp_error_t *err
) {
    HttpRespGuard resp;
    wp_status_t rc = WP_OK;
    static constexpr std::string_view kAssetOrigin = "https://assets.grok.com";
    if (resource_uri.starts_with(kAssetOrigin) ||
        (resource_uri.find("://") == std::string::npos && !resource_uri.starts_with("/rest/"))) {
        std::string full_url = resolve_grok_asset_url(resource_uri);
        TransportGuard asset_tr;
        wp_transport_config_t cfg{};
        wp_transport_config_init(&cfg);
        rc = wp_transport_create(nullptr, c_from_sv(kAssetOrigin), &cfg, nullptr, &asset_tr.handle, err);
        if (rc != WP_OK) co_return rc;
        std::vector<std::pair<std::string, std::string>> asset_headers{
            {"accept", "*/*"},
            {"origin", "https://grok.com"},
            {"referer", "https://grok.com/"},
        };
        std::string empty_body;
        rc = co_await http_send_raw_async(
            asset_tr.handle,
            "GET",
            std::move(full_url),
            std::move(asset_headers),
            cookies_,
            empty_body,
            true,
            nullptr,
            resp,
            nullptr,
            err
        );
    } else {
        std::vector<std::pair<std::string, std::string>> req_headers = default_headers();
        std::string empty_body;
        rc = co_await http_send_raw_async(
            transport_.handle,
            "GET",
            std::move(resource_uri),
            std::move(req_headers),
            cookies_,
            empty_body,
            true,
            nullptr,
            resp,
            nullptr,
            err
        );
    }
    if (rc != WP_OK) co_return rc;
    if (resp.raw.body.data && resp.raw.body.len > 0) {
        out_bytes.assign(resp.raw.body.data, resp.raw.body.data + resp.raw.body.len);
    }
    wp_str_view_t ct = wp_http_response_header(&resp.raw, c_from_sv("content-type"));
    out_mime_type = (ct.data && ct.len > 0) ? std::string(ct.data, ct.len)
                                            : std::string("application/octet-stream");
    co_return WP_OK;
}

async::Task<wp_status_t> GrokProviderEngine::verify_account_async(std::string &out_json, wp_error_t *err) {
    HttpRespGuard resp;
    wp_status_t rc = co_await http_send_raw_async(
        transport_.handle,
        "POST",
        "/rest/modes",
        default_headers(false),
        cookies_,
        std::string(kLocaleBody),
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

async::Task<wp_status_t> GrokProviderEngine::list_project_chats_async(
    std::string project_id,
    std::uint32_t limit,
    std::string cursor,
    std::string &out_json,
    wp_error_t *err
) {
    std::string path = "/rest/workspaces/" + url_encode(project_id) + "/conversations?pageSize=" +
                       std::to_string(limit > 0 ? limit : 50u);
    if (!cursor.empty()) {
        path += "&pageToken=" + url_encode(cursor);
    }
    HttpRespGuard resp;
    wp_status_t rc = co_await http_send_raw_async(
        transport_.handle, "GET", std::move(path), default_headers(), cookies_, {}, true, nullptr, resp,
        nullptr, err
    );
    if (rc != WP_OK) co_return rc;
    out_json = normalize_page_json(resp.text(), false);
    co_return WP_OK;
}

async::Task<wp_status_t> GrokProviderEngine::project_options_async(std::string &out_json, wp_error_t *) {
    out_json =
        R"({"fields":["name","instructions"],"sources":[{"id":"text","title":"Text"},{"id":"file","title":"File","accept":"*/*"}],"remove_sources":true})";
    co_return WP_OK;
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
