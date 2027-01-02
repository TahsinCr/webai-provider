#include "providers/chatgpt_provider.hpp"

#include <chrono>
#include <unordered_map>
#include <unordered_set>

#include "audio/speech_engines.hpp"
#include "error.hpp"
#include "frames/sse_decoder.hpp"
#include "json/json.hpp"

namespace wp::core::providers {

namespace {

bool decode_base64url(std::string_view input, std::string &out) {
    out.clear();
    out.reserve((input.size() * 3) / 4);
    int val = 0;
    int valb = -8;
    for (unsigned char c : input) {
        int d = -1;
        if (c >= 'A' && c <= 'Z') d = c - 'A';
        else if (c >= 'a' && c <= 'z') d = c - 'a' + 26;
        else if (c >= '0' && c <= '9') d = c - '0' + 52;
        else if (c == '-' || c == '+') d = 62;
        else if (c == '_' || c == '/') d = 63;
        else if (c == '=') break;
        else return false;
        val = (val << 6) | d;
        valb += 6;
        if (valb >= 0) {
            out.push_back(static_cast<char>((val >> valb) & 0xFF));
            valb -= 8;
        }
    }
    return true;
}

bool jwt_is_expired(std::string_view token) {
    const size_t dot1 = token.find('.');
    if (dot1 == std::string_view::npos) return false;
    const size_t dot2 = token.find('.', dot1 + 1);
    if (dot2 == std::string_view::npos || token.find('.', dot2 + 1) != std::string_view::npos) {
        return false;
    }
    std::string payload;
    if (!decode_base64url(token.substr(dot1 + 1, dot2 - dot1 - 1), payload) || payload.empty()) {
        return false;
    }
    auto pdoc = json::JsonDoc::parse(payload, nullptr);
    if (!pdoc.has_value()) return false;
    auto exp = json::JsonDoc::as_i64(pdoc->ptr("/exp"));
    if (!exp.has_value() || *exp <= 0) return false;
    const auto now_s = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()
    ).count();
    return *exp <= static_cast<std::int64_t>(now_s);
}

wp_status_t validate_chatgpt_session_doc(
    const json::JsonDoc &doc, std::string &out_token, wp_error_t *err
) {
    if (auto sess_err = json::JsonDoc::as_str(doc.ptr("/error"));
        sess_err.has_value() && !sess_err->empty()) {
        return set_error(
            err,
            WP_ERR_ACCOUNT_PAUSED,
            "ChatGPT session expired (" + std::string(*sess_err) + "); sign in again to refresh cookies",
            "chatgpt"
        );
    }
    auto token = json::JsonDoc::as_str(doc.ptr("/accessToken"));
    if (!token.has_value() || token->empty()) {
        return set_error(
            err, WP_ERR_ACCOUNT_PAUSED, "ChatGPT session could not be verified", "chatgpt"
        );
    }
    if (jwt_is_expired(*token)) {
        return set_error(
            err,
            WP_ERR_ACCOUNT_PAUSED,
            "ChatGPT access token is expired; sign in again to refresh cookies",
            "chatgpt"
        );
    }
    out_token.assign(*token);
    return WP_OK;
}

bool is_wm_model(std::string_view model) noexcept {
    return model.ends_with("-wm");
}

bool is_internal_chatgpt_model_slug(std::string_view slug) noexcept {
    return slug.empty() ||
           slug == "research" ||
           slug == "gpt-instant-fallback" ||
           slug.starts_with("chatgpt_alpha_model_external_access_reserved_");
}

std::string merge_chatgpt_model_catalogs(std::string_view tpp_raw, std::string_view reg_raw) {
    auto tpp_doc = tpp_raw.empty() ? std::nullopt : json::JsonDoc::parse(tpp_raw, nullptr);
    auto reg_doc = reg_raw.empty() ? std::nullopt : json::JsonDoc::parse(reg_raw, nullptr);
    if ((!tpp_doc || !tpp_doc->root()) && (!reg_doc || !reg_doc->root())) {
        return std::string(tpp_raw.empty() ? reg_raw : tpp_raw);
    }

    json::JsonBuilder jb;
    auto *out_root = jb.make_root_obj();
    auto *out_models = jb.new_arr();
    std::unordered_set<std::string> seen;

    auto append_models = [&](yyjson_val *root, bool from_tpp) {
        if (!yyjson_is_obj(root)) return;
        yyjson_val *arr = yyjson_obj_get(root, "models");
        if (!yyjson_is_arr(arr)) return;
        size_t idx = 0, max = 0;
        yyjson_val *entry = nullptr;
        yyjson_arr_foreach(arr, idx, max, entry) {
            if (!yyjson_is_obj(entry)) continue;
            auto slug = json::JsonDoc::as_str(yyjson_obj_get(entry, "slug"));
            if (!slug.has_value() || is_internal_chatgpt_model_slug(*slug)) continue;
            if (!seen.insert(std::string(*slug)).second) continue;

            yyjson_mut_val *copy = yyjson_val_mut_copy(jb.doc(), entry);
            if (!copy) continue;
            const bool wm = from_tpp || is_wm_model(*slug) ||
                            json::JsonDoc::as_bool(yyjson_obj_get(entry, "is_work_mode_model")) == true;
            jb.obj_add_bool(copy, "work_mode", wm);
            jb.obj_add_bool(copy, "supports_temporary", !wm);
            jb.obj_add_bool(copy, "supports_project_only", !wm);
            jb.arr_append(out_models, copy);
        }
    };

    if (tpp_doc && tpp_doc->root()) append_models(tpp_doc->root(), true);
    if (reg_doc && reg_doc->root()) append_models(reg_doc->root(), false);

    jb.obj_add_val(out_root, "models", out_models);
    if (tpp_doc && tpp_doc->root()) {
        if (auto def = json::JsonDoc::as_str(yyjson_obj_get(tpp_doc->root(), "default_model_slug"))) {
            jb.obj_add_str(out_root, "default_model", *def);
        }
    } else if (reg_doc && reg_doc->root()) {
        if (auto def = json::JsonDoc::as_str(yyjson_obj_get(reg_doc->root(), "default_model_slug"))) {
            jb.obj_add_str(out_root, "default_model", *def);
        }
    }
    return jb.dump().value_or(std::string(tpp_raw.empty() ? reg_raw : tpp_raw));
}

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
        {"content-type", "application/json"},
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
        hdrs.emplace_back("x-openai-target-path", "/backend-api/f/conversation");
        hdrs.emplace_back("x-openai-target-route", "/backend-api/f/conversation");
    }
    return hdrs;
}

async::Task<wp_status_t> ChatGPTProviderEngine::open_async(wp_error_t *err) {
    auto doc = co_await http_send_json_async(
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
        co_return err && err->status != WP_OK ? err->status : WP_ERR_ACCOUNT_PAUSED;
    }
    std::string token;
    wp_status_t vrc = validate_chatgpt_session_doc(*doc, token, err);
    if (vrc != WP_OK) {
        co_return vrc;
    }
    {
        std::lock_guard<std::mutex> lock(mu_);
        access_token_ = std::move(token);
    }
    co_return WP_OK;
}

async::Task<wp_status_t> ChatGPTProviderEngine::close_async(wp_error_t *) {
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
    co_return WP_OK;
}

async::Task<wp_status_t> ChatGPTProviderEngine::list_models_async(
    bool force_refresh,
    std::string &out_json,
    wp_error_t *err
) {
    std::string tpp_body;
    std::string reg_body;
    bool fetched_fresh = false;
    bool used_tpp = false;
    wp_status_t rc = co_await catalog_.load_async(
        force_refresh,
        "chatgpt",
        tpp_body,
        err,
        [this, &used_tpp, &fetched_fresh](HttpRespGuard &resp, wp_error_t *error) -> async::Task<wp_status_t> {
            fetched_fresh = true;
            std::vector<std::pair<std::string, std::string>> headers = auth_headers(false);
            std::string empty_body;
            wp_error_t tpp_err{};
            wp_error_init(&tpp_err);
            wp_status_t tpp_rc = co_await http_send_raw_async(
                transport_.handle,
                "GET",
                "/backend-api/tpp/models/?iim=false&include_icons=false",
                headers,
                cookies_,
                empty_body,
                true,
                nullptr,
                resp,
                nullptr,
                &tpp_err
            );
            if (tpp_rc == WP_OK) {
                std::string_view body = resp.text();
                if (body.find("\"models\"") != std::string_view::npos &&
                    body.find("\"slug\"") != std::string_view::npos) {
                    used_tpp = true;
                    wp_error_reset(&tpp_err);
                    co_return WP_OK;
                }
            } else if (tpp_rc == WP_ERR_CANCELLED || tpp_rc == WP_ERR_AUTH ||
                       tpp_rc == WP_ERR_ACCOUNT_PAUSED || tpp_rc == WP_ERR_RATE_LIMITED) {
                if (error != nullptr) {
                    wp_error_reset(error);
                    *error = tpp_err;
                    tpp_err = {};
                    wp_error_init(&tpp_err);
                }
                wp_error_reset(&tpp_err);
                co_return tpp_rc;
            }
            wp_error_reset(&tpp_err);
            wp_http_response_free(&resp.raw);
            resp.raw = {};
            co_return co_await http_send_raw_async(
                transport_.handle,
                "GET",
                "/backend-api/models",
                std::move(headers),
                cookies_,
                empty_body,
                true,
                nullptr,
                resp,
                nullptr,
                error
            );
        }
    );
    if (rc != WP_OK) co_return rc;

    if (!fetched_fresh) {
        std::lock_guard<std::mutex> lock(mu_);
        used_tpp = catalog_used_tpp_;
        if (used_tpp) {
            reg_body = reg_models_cache_;
        }
    } else if (used_tpp) {
        // Also fetch standard (non-wm) models when TPP succeeded so temporary chats and
        // project-only-memory projects have their supported models in the unified catalog.
        HttpRespGuard reg_resp;
        wp_error_t reg_err{};
        wp_error_init(&reg_err);
        wp_status_t reg_rc = co_await http_send_raw_async(
            transport_.handle,
            "GET",
            "/backend-api/models?iim=false&include_icons=false&is_gizmo=false",
            auth_headers(false),
            cookies_,
            {},
            true,
            nullptr,
            reg_resp,
            nullptr,
            &reg_err
        );
        if (reg_rc == WP_OK) {
            std::string_view rb = reg_resp.text();
            if (rb.find("\"models\"") != std::string_view::npos &&
                rb.find("\"slug\"") != std::string_view::npos) {
                reg_body.assign(rb);
            }
        }
        wp_error_reset(&reg_err);
        std::lock_guard<std::mutex> lock(mu_);
        catalog_used_tpp_ = true;
        reg_models_cache_ = reg_body;
    } else {
        std::lock_guard<std::mutex> lock(mu_);
        catalog_used_tpp_ = false;
        reg_models_cache_.clear();
    }

    if (used_tpp) {
        out_json = normalize_models_json(merge_chatgpt_model_catalogs(tpp_body, reg_body));
    } else {
        out_json = normalize_models_json(merge_chatgpt_model_catalogs({}, tpp_body));
    }
    co_return WP_OK;
}

async::Task<wp_status_t> ChatGPTProviderEngine::list_chats_async(
    std::string cursor,
    std::uint32_t limit,
    std::string &out_json,
    wp_error_t *err
) {
    std::uint32_t lim = limit == 0 ? 50u : std::min(limit, 50u);
    std::string offset = cursor.empty() ? "0" : std::move(cursor);
    std::string path =
        "/backend-api/conversations?offset=" + url_encode(offset) +
        "&limit=" + std::to_string(lim) + "&order=updated";
    HttpRespGuard resp;
    wp_status_t rc = co_await http_send_raw_async(
        transport_.handle, "GET", std::move(path), auth_headers(false), cookies_, {}, true, nullptr, resp, nullptr, err
    );
    if (rc != WP_OK) co_return rc;
    out_json = normalize_page_json(resp.text(), false);
    if (auto raw_doc = json::JsonDoc::parse(resp.text()); raw_doc.has_value() && yyjson_is_obj(raw_doc->root())) {
        yyjson_val *root = raw_doc->root();
        yyjson_val *items = yyjson_obj_get(root, "items");
        auto total = json::JsonDoc::as_i64(yyjson_obj_get(root, "total"));
        auto off_val = json::JsonDoc::as_i64(yyjson_obj_get(root, "offset"));
        if (yyjson_is_arr(items) && total.has_value() && off_val.has_value()) {
            const int64_t next_off = *off_val + static_cast<int64_t>(yyjson_arr_size(items));
            if (next_off < *total && yyjson_arr_size(items) > 0) {
                const std::string needle = "\"cursor\":null";
                if (auto pos = out_json.find(needle); pos != std::string::npos) {
                    out_json.replace(pos, needle.size(), "\"cursor\":\"" + std::to_string(next_off) + "\"");
                }
            }
        }
    }
    co_return WP_OK;
}

async::Task<wp_status_t> ChatGPTProviderEngine::get_chat_async(
    std::string chat_id,
    std::string &out_json,
    wp_error_t *err
) {
    if (chat_id.empty()) {
        co_return set_error(err, WP_ERR_INVALID_ARG, "chat_id must not be empty", "chatgpt");
    }
    HttpRespGuard resp;
    wp_status_t rc = co_await http_send_raw_async(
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
    if (rc != WP_OK) co_return rc;
    out_json.assign(resp.text());
    co_return WP_OK;
}

async::Task<wp_status_t> ChatGPTProviderEngine::rename_chat_async(
    std::string chat_id,
    std::string title,
    wp_error_t *err
) {
    if (chat_id.empty() || title.empty()) {
        co_return set_error(err, WP_ERR_INVALID_ARG, "chat_id and title must not be empty", "chatgpt");
    }
    json::JsonBuilder jb;
    auto *root = jb.make_root_obj();
    jb.obj_add_str(root, "title", title);
    auto payload = jb.dump();
    HttpRespGuard resp;
    co_return co_await http_send_raw_async(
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

async::Task<wp_status_t> ChatGPTProviderEngine::delete_chat_async(std::string chat_id, wp_error_t *err) {
    if (chat_id.empty()) {
        co_return set_error(err, WP_ERR_INVALID_ARG, "chat_id must not be empty", "chatgpt");
    }
    json::JsonBuilder jb;
    auto *root = jb.make_root_obj();
    jb.obj_add_bool(root, "is_visible", false);
    auto payload = jb.dump();
    HttpRespGuard resp;
    co_return co_await http_send_raw_async(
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

async::Task<wp_status_t> ChatGPTProviderEngine::branch_chat_async(
    std::string chat_id,
    std::string message_id,
    std::string &out_json,
    wp_error_t *err
) {
    if (chat_id.empty() || message_id.empty()) {
        co_return set_error(
            err, WP_ERR_INVALID_ARG, "chat_id and message_id must not be empty", "chatgpt"
        );
    }
    std::string preview_id = "pending-branch-" + generate_uuid_v4();
    {
        std::lock_guard<std::mutex> lock(mu_);
        pending_branch_ = BranchTarget{chat_id, message_id, preview_id};
    }
    json::JsonBuilder jb;
    auto *root = jb.make_root_obj();
    jb.obj_add_str(root, "id", preview_id);
    jb.obj_add_str(root, "branched_from_conversation_id", chat_id);
    jb.obj_add_str(root, "branched_from_message_id", message_id);
    auto *pb = jb.new_obj();
    jb.obj_add_str(pb, "conversation_id", chat_id);
    jb.obj_add_str(pb, "message_id", message_id);
    jb.obj_add_val(root, "pending_branch", pb);
    out_json = jb.dump().value_or("{}");
    co_return WP_OK;
}

async::Task<wp_status_t> ChatGPTProviderEngine::list_projects_async(
    std::string cursor,
    std::uint32_t,
    std::string &out_json,
    wp_error_t *err
) {
    std::string path = "/backend-api/gizmos/snorlax/sidebar";
    if (!cursor.empty()) {
        path += "?cursor=" + url_encode(cursor);
    }
    HttpRespGuard resp;
    wp_status_t rc = co_await http_send_raw_async(
        transport_.handle, "GET", std::move(path), auth_headers(false), cookies_, {}, true, nullptr, resp, nullptr, err
    );
    if (rc != WP_OK) co_return rc;
    out_json = normalize_page_json(resp.text(), true);
    co_return WP_OK;
}

wp_status_t ChatGPTProviderEngine::audio_limits(std::string &out_json, wp_error_t *) {
    out_json = wp::core::audio::provider_audio_limits_json(WP_PROVIDER_CHATGPT);
    return WP_OK;
}

async::Task<wp_status_t> ChatGPTProviderEngine::research_cancel_async(std::string session_id, wp_error_t *err) {
    if (session_id.empty()) {
        co_return set_error(err, WP_ERR_INVALID_ARG, "session_id must not be empty", "chatgpt");
    }
    co_return set_error(
        err,
        WP_ERR_UNSUPPORTED_OPERATION,
        "ChatGPT deep research async cancel requires an active conversation context",
        "chatgpt"
    );
}

async::Task<wp_status_t> ChatGPTProviderEngine::send_stream_async(
    const wp_chat_send_options_t *opts,
    wp_stream_event_cb on_event,
    transport::BackpressureController *bp,
    void *userdata,
    wp_timing_snapshot_t *out_timing,
    wp_error_t *err
) {
    std::string chat_id(sv_from_c(opts->chat_id));
    std::string prompt(sv_from_c(opts->prompt));
    std::string model(sv_from_c(opts->model));
    std::string effort(sv_from_c(opts->effort));
    std::string target_msg(sv_from_c(opts->target_message_id));
    std::string project_id(sv_from_c(opts->project_id));
    const wp_message_action_t action_val = opts->action;
    const wp_tool_kind_t tool_val = opts->tool;
    const uint8_t temporary_flag = opts->temporary;
    wp_cancel_token_t *cancel_tok = opts->cancel_token;

    if (prompt.empty() && action_val != WP_ACTION_RETRY) {
        co_return set_error(err, WP_ERR_INVALID_ARG, "Prompt must not be empty", "chatgpt");
    }

    std::optional<BranchTarget> branch;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (pending_branch_.has_value() && !chat_id.empty() &&
            chat_id == pending_branch_->preview_id) {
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
                co_return err && err->status != WP_OK ? err->status : WP_ERR_INVALID_ARG;
            }
            bool fallback_404 = false;
            std::string file_id;
            wp_status_t urc = co_await upload_backend_file_async(
                fname,
                fmime,
                std::string{},
                std::move(fbytes),
                cancel_tok,
                false,
                file_id,
                fallback_404,
                err
            );
            if (urc != WP_OK) {
                emitter.emit_terminal_failure(false);
                co_return urc;
            }
            uploaded_attachments.emplace_back(
                file_id.empty() ? generate_uuid_v4() : file_id, fname + "|" + fmime
            );
        }
    }

    json::JsonBuilder jb;
    auto *root = jb.make_root_obj();
    if (action_val == WP_ACTION_RETRY) {
        jb.obj_add_str(root, "action", "variant");
    } else if (action_val == WP_ACTION_EDIT) {
        jb.obj_add_str(root, "action", "next");
    } else {
        jb.obj_add_str(root, "action", "next");
    }

    if (action_val != WP_ACTION_RETRY) {
        auto *msgs = jb.new_arr();
        auto *msg = jb.new_obj();
        jb.obj_add_str(msg, "id", generate_uuid_v4());
        auto *author = jb.new_obj();
        jb.obj_add_str(author, "role", "user");
        jb.obj_add_val(msg, "author", author);
        const double create_time_sec =
            std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch())
                .count();
        yyjson_mut_obj_add_real(jb.doc(), msg, "create_time", create_time_sec);
        auto *content = jb.new_obj();
        jb.obj_add_str(
            content,
            "content_type",
            uploaded_attachments.empty() ? "text" : "multimodal_text"
        );
        auto *parts = jb.new_arr();
        std::string final_prompt(prompt);
        if (tool_val == WP_TOOL_DEEP_RESEARCH) {
            final_prompt = "&#x20;[$derin-ara-t-rma](app://connector_openai_deep_research) " +
                           final_prompt;
        }
        jb.arr_append_str(parts, final_prompt);
        jb.obj_add_val(content, "parts", parts);
        jb.obj_add_val(msg, "content", content);

        auto *meta = jb.new_obj();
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
        jb.obj_add_val(meta, "selected_sources", jb.new_arr());
        auto *ser_meta = jb.new_obj();
        jb.obj_add_val(ser_meta, "custom_symbol_offsets", jb.new_arr());
        jb.obj_add_val(meta, "serialization_metadata", ser_meta);
        jb.obj_add_str(meta, "submission_mode", "manual_send");
        if (tool_val == WP_TOOL_WEB_SEARCH) {
            auto *mhints = jb.new_arr();
            jb.arr_append_str(mhints, "search");
            jb.obj_add_val(meta, "system_hints", mhints);
        } else if (tool_val == WP_TOOL_IMAGE_GENERATION) {
            auto *mhints = jb.new_arr();
            jb.arr_append_str(mhints, "picture_v2");
            jb.obj_add_val(meta, "system_hints", mhints);
        } else if (tool_val == WP_TOOL_DEEP_RESEARCH) {
            auto *mhints = jb.new_arr();
            jb.arr_append_str(mhints, "plugin:connector_openai_deep_research");
            jb.obj_add_val(meta, "system_hints", mhints);
        }
        jb.obj_add_val(msg, "metadata", meta);
        jb.arr_append(msgs, msg);
        jb.obj_add_val(root, "messages", msgs);
    }

    if (branch.has_value()) {
        jb.obj_add_str(root, "branching_from_conversation_id", branch->conversation_id);
        jb.obj_add_str(root, "branching_from_message_id", branch->message_id);
        jb.obj_add_str(root, "parent_message_id", branch->message_id);
    } else if (!chat_id.empty()) {
        std::string resolved_parent = target_msg;
        if (action_val == WP_ACTION_RETRY && !target_msg.empty()) {
            // ChatGPT action="variant" expects parent_message_id to point to the user prompt
            // node whose reply is regenerated; passing the assistant message id returns an
            // empty 200 SSE stream. Resolve up the mapping chain when needed.
            std::string conv_raw;
            wp_error_t gerr{};
            wp_error_init(&gerr);
            if (co_await get_chat_async(chat_id, conv_raw, &gerr) == WP_OK) {
                if (auto doc = json::JsonDoc::parse(conv_raw, nullptr);
                    doc.has_value() && yyjson_is_obj(doc->root())) {
                    yyjson_val *mapping = yyjson_obj_get(doc->root(), "mapping");
                    if (yyjson_is_obj(mapping)) {
                        std::string cur = target_msg;
                        for (int depth = 0; depth < 32 && !cur.empty(); ++depth) {
                            yyjson_val *node = yyjson_obj_get(mapping, cur.c_str());
                            if (!yyjson_is_obj(node)) break;
                            yyjson_val *msg = yyjson_obj_get(node, "message");
                            yyjson_val *author = yyjson_is_obj(msg) ? yyjson_obj_get(msg, "author") : nullptr;
                            auto role = yyjson_is_obj(author)
                                            ? json::JsonDoc::as_str(yyjson_obj_get(author, "role"))
                                            : std::nullopt;
                            if (role == "user") {
                                resolved_parent = cur;
                                break;
                            }
                            auto par = json::JsonDoc::as_str(yyjson_obj_get(node, "parent"));
                            if (!par.has_value() || par->empty() || *par == cur) break;
                            cur.assign(*par);
                        }
                    }
                }
            }
            wp_error_reset(&gerr);
        }
        jb.obj_add_str(root, "conversation_id", chat_id);
        jb.obj_add_str(
            root, "parent_message_id", !resolved_parent.empty() ? resolved_parent : generate_uuid_v4()
        );
    } else {
        jb.obj_add_str(root, "parent_message_id", generate_uuid_v4());
    }

    const bool is_temp = (temporary_flag != 0);
    if (is_temp && is_wm_model(model)) {
        // ChatGPT disables work-mode (-wm) models in temporary chats and returns HTTP 400.
        // Fail fast with a typed error instead of silently substituting another model.
        emitter.emit_terminal_failure(false);
        co_return set_error(
            err,
            WP_ERR_UNSUPPORTED_OPERATION,
            "ChatGPT work-mode (-wm) models are not supported in temporary chats. Select a standard (non-wm) model.",
            "chatgpt",
            0,
            -1,
            WP_TRISTATE_FALSE
        );
    }

    const std::string effective_model = model.empty() ? std::string("auto") : model;
    if (!project_id.empty()) {
        jb.obj_add_str(root, "gizmo_id", project_id);
        auto *cmode = jb.new_obj();
        jb.obj_add_str(cmode, "kind", "gizmo_interaction");
        jb.obj_add_str(cmode, "gizmo_id", project_id);
        jb.obj_add_val(root, "conversation_mode", cmode);
    }
    jb.obj_add_str(root, "model", effective_model);
    if (!effort.empty()) jb.obj_add_str(root, "thinking_effort", effort);
    jb.obj_add_i64(root, "timezone_offset_min", 0);
    jb.obj_add_bool(root, "history_and_training_disabled", is_temp);
    if (is_temp && chat_id.empty()) {
        // ChatGPT rejects temporary_chat_requests_personalization on follow-up turns (HTTP 422).
        jb.obj_add_bool(root, "temporary_chat_requests_personalization", false);
    }
    jb.obj_add_bool(root, "force_paragen", false);
    jb.obj_add_bool(root, "force_rate_limit", false);
    jb.obj_add_bool(root, "reset_rate_limits", false);
    if (tool_val == WP_TOOL_WEB_SEARCH) {
        auto *hints = jb.new_arr();
        jb.arr_append_str(hints, "search");
        jb.obj_add_val(root, "system_hints", hints);
    } else if (tool_val == WP_TOOL_IMAGE_GENERATION) {
        auto *hints = jb.new_arr();
        jb.arr_append_str(hints, "picture_v2");
        jb.obj_add_val(root, "system_hints", hints);
    } else if (tool_val == WP_TOOL_DEEP_RESEARCH) {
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
        co_return set_error(err, WP_ERR_OUT_OF_MEMORY, "Failed to serialize ChatGPT request body");
    }

    std::vector<std::pair<std::string, std::string>> hdrs = auth_headers(true);
    {
        std::shared_ptr<wp::core::sentinel::SentinelRuntime> srt;
        {
            std::lock_guard<std::mutex> slock(sentinel_mu_);
            if (!sentinel_ || sentinel_->is_closed()) {
                sentinel_ = std::make_shared<wp::core::sentinel::SentinelRuntime>();
            }
            srt = sentinel_;
        }
        auto sentinel_bundle = co_await wp::core::sentinel::SentinelRuntime::prepare_turn_async(
            std::move(srt),
            transport_.handle,
            origin_,
            auth_headers(false),
            cookies_,
            {},
            {},
            false,
            cancel_tok,
            err
        );
        if (!sentinel_bundle.has_value()) {
            emitter.emit_terminal_failure(false);
            co_return (err && err->status != WP_OK) ? err->status : WP_ERR_COMPATIBILITY;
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

    struct StreamCtx {
        StreamEventEmitter &emitter;
        wp::core::frames::SseDecoder sse;
        bool prefer_chat_limit = false;
        bool terminal_seen = false;
        bool final_seen = false;
        bool delta_hidden = false;
        bool delta_analysis = false;
        std::string delta_role;
        std::string delta_id{"assistant"};
        std::string last_final_msg_id;
        std::string resolved_conversation_id;
        std::unordered_map<std::string, std::string> rendered;
        std::unordered_set<std::string> seen_sources;
        std::unordered_set<std::string> seen_artifacts;
        wp_status_t frame_rc = WP_OK;
        wp_error_t *out_err = nullptr;
    } sctx{
        emitter,
        wp::core::frames::SseDecoder(),
        !chat_id.empty() && !branch.has_value(),
        false,
        false,
        false,
        false,
        {},
        "assistant",
        {},
        branch.has_value() ? std::string{} : std::string(chat_id),
        {},
        {},
        {},
        WP_OK,
        err,
    };

    auto emit_citation_list = [&](yyjson_val *cites) -> bool {
        auto emit_one = [&](yyjson_val *obj) -> bool {
            if (!yyjson_is_obj(obj)) return true;
            auto u = json::JsonDoc::as_str(yyjson_obj_get(obj, "url"));
            if (!u.has_value() || (!u->starts_with("http://") && !u->starts_with("https://"))) {
                return true;
            }
            if (!sctx.seen_sources.insert(std::string(*u)).second) return true;
            return emitter.emit_source(json::JsonDoc::stringify(obj));
        };
        auto process_node = [&](yyjson_val *node) -> bool {
            if (yyjson_is_obj(node)) {
                if (!emit_one(node)) return false;
                for (const char *subk : {"items", "entries"}) {
                    if (yyjson_val *sub = yyjson_obj_get(node, subk); yyjson_is_arr(sub)) {
                        size_t si = 0, sm = 0;
                        yyjson_val *sv = nullptr;
                        yyjson_arr_foreach(sub, si, sm, sv) {
                            if (!emit_one(sv)) return false;
                        }
                    }
                }
                if (yyjson_val *su = yyjson_obj_get(node, "safe_urls"); yyjson_is_arr(su)) {
                    size_t ui = 0, um = 0;
                    yyjson_val *uv = nullptr;
                    yyjson_arr_foreach(su, ui, um, uv) {
                        if (auto us = json::JsonDoc::as_str(uv);
                            us.has_value() &&
                            (us->starts_with("http://") || us->starts_with("https://")) &&
                            sctx.seen_sources.insert(std::string(*us)).second) {
                            json::JsonBuilder ujb;
                            auto *uo = ujb.make_root_obj();
                            ujb.obj_add_str(uo, "url", *us);
                            if (!emitter.emit_source(ujb.dump().value_or("{}"))) return false;
                        }
                    }
                }
                return true;
            }
            if (yyjson_is_str(node)) {
                if (auto us = json::JsonDoc::as_str(node);
                    us.has_value() && (us->starts_with("http://") || us->starts_with("https://")) &&
                    sctx.seen_sources.insert(std::string(*us)).second) {
                    json::JsonBuilder ujb;
                    auto *uo = ujb.make_root_obj();
                    ujb.obj_add_str(uo, "url", *us);
                    return emitter.emit_source(ujb.dump().value_or("{}"));
                }
            }
            return true;
        };
        if (yyjson_is_arr(cites)) {
            size_t ci = 0, cm = 0;
            yyjson_val *c = nullptr;
            yyjson_arr_foreach(cites, ci, cm, c) {
                if (!process_node(c)) return false;
            }
            return true;
        }
        return process_node(cites);
    };

    auto emit_sandbox_links = [&](std::string_view text, std::string_view msg_id) -> bool {
        if (text.empty()) return true;
        size_t pos = 0;
        while ((pos = text.find("/mnt/data/", pos)) != std::string_view::npos) {
            size_t end = pos + 10;
            while (end < text.size()) {
                char c = text[end];
                if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == ')' || c == '"' ||
                    c == '\'' || c == ']' || c == '>' || c == '`') {
                    break;
                }
                ++end;
            }
            if (end > pos + 10) {
                std::string_view path = text.substr(pos, end - pos);
                std::string uri = "sandbox:" + std::string(path);
                if (sctx.seen_artifacts.insert(uri).second) {
                    size_t sl = path.rfind('/');
                    std::string_view fname =
                        (sl != std::string_view::npos && sl + 1 < path.size()) ? path.substr(sl + 1)
                                                                               : std::string_view("artifact");
                    json::JsonBuilder ajb;
                    auto *ao = ajb.make_root_obj();
                    ajb.obj_add_str(ao, "id", uri);
                    ajb.obj_add_str(ao, "kind", "file");
                    ajb.obj_add_str(ao, "name", fname);
                    ajb.obj_add_str(ao, "remote_url", uri);
                    ajb.obj_add_str(ao, "download_url", uri);
                    ajb.obj_add_str(ao, "url", uri);
                    if (!msg_id.empty() && msg_id != "assistant") {
                        ajb.obj_add_str(ao, "message_id", msg_id);
                    }
                    if (!emitter.emit_artifact("file", fname, ajb.dump().value_or("{}"))) {
                        return false;
                    }
                }
            }
            pos = end;
        }
        return true;
    };

    auto emit_image_parts = [&](yyjson_val *parts, std::string_view msg_id) -> bool {
        if (!yyjson_is_arr(parts)) return true;
        size_t pi = 0, pm = 0;
        yyjson_val *part = nullptr;
        yyjson_arr_foreach(parts, pi, pm, part) {
            if (!yyjson_is_obj(part)) continue;
            auto ptr = json::JsonDoc::as_str(yyjson_obj_get(part, "asset_pointer"));
            if (!ptr.has_value()) continue;
            if (!ptr->starts_with("sediment://") && !ptr->starts_with("file-service://")) continue;
            if (!sctx.seen_artifacts.insert(std::string(*ptr)).second) continue;
            size_t sep = ptr->find("://");
            std::string_view fid = sep == std::string_view::npos ? *ptr : ptr->substr(sep + 3);
            if (fid.empty()) continue;
            std::string mime = "image/png";
            if (auto m = json::JsonDoc::as_str(yyjson_obj_get(part, "mime_type"));
                m.has_value() && !m->empty()) {
                mime = std::string(*m);
            }
            std::string ext = mime.find("png") != std::string::npos ? "png" : "jpg";
            std::string fname = std::string(fid) + "." + ext;
            json::JsonBuilder ajb;
            auto *ao = ajb.make_root_obj();
            ajb.obj_add_str(ao, "id", fid);
            ajb.obj_add_str(ao, "kind", "image");
            ajb.obj_add_str(ao, "name", fname);
            ajb.obj_add_str(ao, "media_type", mime);
            ajb.obj_add_str(ao, "mime_type", mime);
            ajb.obj_add_str(ao, "remote_url", *ptr);
            ajb.obj_add_str(ao, "download_url", *ptr);
            ajb.obj_add_str(ao, "url", *ptr);
            if (!msg_id.empty()) ajb.obj_add_str(ao, "message_id", msg_id);
            if (auto w = json::JsonDoc::as_i64(yyjson_obj_get(part, "width"))) ajb.obj_add_i64(ao, "width", *w);
            if (auto h = json::JsonDoc::as_i64(yyjson_obj_get(part, "height"))) ajb.obj_add_i64(ao, "height", *h);
            if (auto sz = json::JsonDoc::as_i64(yyjson_obj_get(part, "size_bytes"))) {
                ajb.obj_add_i64(ao, "size_bytes", *sz);
            }
            if (!emitter.emit_artifact("image", fname, ajb.dump().value_or("{}"))) return false;
        }
        return true;
    };

    auto handle_message_obj = [&](yyjson_val *msg_v) -> int {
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
        bool hidden = yyjson_is_obj(meta_v) &&
                      json::JsonDoc::as_bool(yyjson_obj_get(meta_v, "is_visually_hidden_from_conversation")) == true;

        std::string id_str = "assistant";
        if (auto mid = json::JsonDoc::as_str(yyjson_obj_get(msg_v, "id"))) {
            if (!mid->empty()) id_str.assign(*mid);
        } else if (auto ch = json::JsonDoc::as_str(yyjson_obj_get(msg_v, "channel"))) {
            if (!ch->empty()) id_str.assign(*ch);
        }

        if (role.has_value()) sctx.delta_role = std::string(*role);
        sctx.delta_id = id_str;
        sctx.delta_hidden = hidden;

        if (ctype == "multimodal_text" && yyjson_is_obj(content_v)) {
            if (!emit_image_parts(yyjson_obj_get(content_v, "parts"), id_str)) return 1;
            if (role == "tool" && !hidden) {
                sctx.final_seen = true;
            }
        }

        if (hidden) return 0;

        if (role == "tool") {
            std::string t = extract_content_text(content_v);
            if (!t.empty() && sctx.rendered.find(id_str) == sctx.rendered.end()) {
                sctx.rendered[id_str] = t;
                if (!emitter.emit_tool(id_str, t, "{}")) return 1;
            }
            return 0;
        }
        if (role.has_value() && *role != "assistant") return 0;
        if (!role.has_value() && sctx.delta_role != "assistant") return 0;
        if (recipient.has_value() && *recipient != "all") return 0;

        auto ch_val = json::JsonDoc::as_str(yyjson_obj_get(msg_v, "channel"));
        bool is_analysis = (ch_val == "analysis") ||
                           (ctype == "thoughts" || ctype == "reasoning_recap" ||
                            ctype == "reasoning_summary");
        sctx.delta_analysis = is_analysis;
        if (!is_analysis) {
            sctx.final_seen = true;
            if (id_str != "assistant") sctx.last_final_msg_id = id_str;
        }

        std::string full_text = extract_content_text(content_v);
        if (!is_analysis && !full_text.empty()) {
            if (!emit_sandbox_links(full_text, id_str)) return 1;
        }
        std::string rkey = is_analysis ? (id_str + ":thinking") : id_str;
        std::string &prev = sctx.rendered[rkey];
        if (!full_text.empty() && full_text != prev) {
            bool is_append = full_text.starts_with(prev);
            std::string_view piece =
                is_append ? std::string_view(full_text).substr(prev.size()) : std::string_view(full_text);
            prev = full_text;
            bool ok = true;
            if (is_analysis) {
                ok = is_append ? emitter.emit_thinking_delta(rkey, piece)
                               : emitter.emit_thinking_replace(rkey, piece);
            } else {
                ok = is_append ? emitter.emit_output_delta(id_str, piece)
                               : emitter.emit_output_replace(id_str, piece);
            }
            if (!ok) return 1;
        }

        if (yyjson_is_obj(meta_v)) {
            for (const char *mk : {"citations", "content_references", "search_result_groups"}) {
                if (yyjson_val *cites = yyjson_obj_get(meta_v, mk)) {
                    if (!emit_citation_list(cites)) return 1;
                }
            }
        }
        return 0;
    };

    auto apply_patch_entry = [&](yyjson_val *entry) -> int {
        if (!yyjson_is_obj(entry)) return 0;
        auto p = json::JsonDoc::as_str(yyjson_obj_get(entry, "p")).value_or("");
        auto op = json::JsonDoc::as_str(yyjson_obj_get(entry, "o")).value_or("");
        yyjson_val *v = yyjson_obj_get(entry, "v");
        if (yyjson_is_obj(v)) {
            if (yyjson_val *mv = yyjson_obj_get(v, "message"); yyjson_is_obj(mv)) {
                return handle_message_obj(mv);
            }
            if (json::JsonDoc::as_str(yyjson_obj_get(v, "asset_pointer")).has_value()) {
                if (auto ptr = json::JsonDoc::as_str(yyjson_obj_get(v, "asset_pointer"));
                    ptr.has_value() &&
                    (ptr->starts_with("sediment://") || ptr->starts_with("file-service://")) &&
                    sctx.seen_artifacts.insert(std::string(*ptr)).second) {
                    size_t sep = ptr->find("://");
                    std::string_view fid = sep == std::string_view::npos ? *ptr : ptr->substr(sep + 3);
                    if (!fid.empty()) {
                        std::string mime = std::string(
                            json::JsonDoc::as_str(yyjson_obj_get(v, "mime_type")).value_or("image/png")
                        );
                        std::string ext = mime.find("png") != std::string::npos ? "png" : "jpg";
                        std::string fname = std::string(fid) + "." + ext;
                        json::JsonBuilder ajb;
                        auto *ao = ajb.make_root_obj();
                        ajb.obj_add_str(ao, "id", fid);
                        ajb.obj_add_str(ao, "kind", "image");
                        ajb.obj_add_str(ao, "name", fname);
                        ajb.obj_add_str(ao, "media_type", mime);
                        ajb.obj_add_str(ao, "mime_type", mime);
                        ajb.obj_add_str(ao, "remote_url", *ptr);
                        ajb.obj_add_str(ao, "download_url", *ptr);
                        ajb.obj_add_str(ao, "url", *ptr);
                        if (!emitter.emit_artifact("image", fname, ajb.dump().value_or("{}"))) return 1;
                        if (!sctx.delta_hidden) sctx.final_seen = true;
                    }
                }
                return 0;
            }
        }
        if (p == "/message/channel") {
            if (auto ch = json::JsonDoc::as_str(v)) sctx.delta_analysis = (*ch == "analysis");
            return 0;
        }
        if (p == "/message/metadata" && yyjson_is_obj(v)) {
            for (const char *mk : {"citations", "content_references", "search_result_groups"}) {
                if (yyjson_val *cites = yyjson_obj_get(v, mk)) {
                    if (!emit_citation_list(cites)) return 1;
                }
            }
            return 0;
        }
        if ((p.find("citations") != std::string_view::npos ||
             p.find("content_references") != std::string_view::npos ||
             p.find("search_result_groups") != std::string_view::npos) &&
            v != nullptr) {
            return emit_citation_list(v) ? 0 : 1;
        }
        if ((p.empty() || p.find("/message/content/") != std::string_view::npos) &&
            !sctx.delta_hidden && (sctx.delta_role.empty() || sctx.delta_role == "assistant")) {
            if (auto sv = json::JsonDoc::as_str(v); sv.has_value() && !sv->empty()) {
                if (!sctx.delta_analysis) sctx.final_seen = true;
                bool is_append = (op != "replace");
                std::string rkey = sctx.delta_analysis ? (sctx.delta_id + ":thinking") : sctx.delta_id;
                std::string &prev = sctx.rendered[rkey];
                if (is_append) prev.append(*sv);
                else prev.assign(*sv);
                bool ok = sctx.delta_analysis
                              ? (is_append ? emitter.emit_thinking_delta(rkey, *sv)
                                           : emitter.emit_thinking_replace(rkey, *sv))
                              : (is_append ? emitter.emit_output_delta(sctx.delta_id, *sv)
                                           : emitter.emit_output_replace(sctx.delta_id, *sv));
                return ok ? 0 : 1;
            }
        }
        return 0;
    };

    auto build_complete_meta = [&]() -> std::string {
        json::JsonBuilder mjb;
        auto *mo = mjb.make_root_obj();
        if (!sctx.resolved_conversation_id.empty()) {
            mjb.obj_add_str(mo, "conversation_id", sctx.resolved_conversation_id);
        }
        std::string_view mid = !sctx.last_final_msg_id.empty()
                                   ? std::string_view(sctx.last_final_msg_id)
                                   : std::string_view(sctx.delta_id);
        if (!mid.empty() && mid != "assistant") {
            mjb.obj_add_str(mo, "message_id", mid);
        }
        return mjb.dump().value_or("{}");
    };

    auto finish_artifacts_and_complete = [&]() -> bool {
        for (const auto &[k, val] : sctx.rendered) {
            if (k.ends_with(":thinking") || val.empty()) continue;
            if (!emit_sandbox_links(val, k)) return false;
        }
        return emitter.emit_complete(build_complete_meta());
    };

    auto process_sse_frame = [&](const wp::core::frames::SseEvent &frame) -> int {
        std::string_view raw = frame.data;
        while (!raw.empty() && (raw.front() == ' ' || raw.front() == '\t')) raw.remove_prefix(1);
        while (!raw.empty() && (raw.back() == ' ' || raw.back() == '\t')) raw.remove_suffix(1);
        if (raw.empty()) return 0;

        if (raw == "[DONE]") {
            sctx.terminal_seen = true;
            if (sctx.final_seen && !emitter.completed()) {
                if (!finish_artifacts_and_complete()) return 1;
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
        if (yyjson_val *err_v = yyjson_obj_get(root_v, "error");
            err_v != nullptr && !yyjson_is_null(err_v)) {
            sctx.frame_rc = classify_chatgpt_stream_error(
                root_v, sctx.prefer_chat_limit, sctx.out_err
            );
            return 1;
        }

        if (auto cid = json::JsonDoc::as_str(yyjson_obj_get(root_v, "conversation_id"))) {
            if (!cid->empty()) sctx.resolved_conversation_id.assign(*cid);
        }

        if (auto typ = json::JsonDoc::as_str(yyjson_obj_get(root_v, "type"));
            typ == "message_stream_complete") {
            sctx.terminal_seen = true;
            if (sctx.final_seen && !emitter.completed()) {
                if (!finish_artifacts_and_complete()) return 1;
            }
            return 0;
        }

        if (yyjson_val *msg_v = yyjson_obj_get(root_v, "message"); yyjson_is_obj(msg_v)) {
            return handle_message_obj(msg_v);
        }

        yyjson_val *v = yyjson_obj_get(root_v, "v");
        if (v != nullptr) {
            if (auto op = json::JsonDoc::as_str(yyjson_obj_get(root_v, "o"));
                op == "patch" && yyjson_is_arr(v)) {
                size_t vi = 0, vm = 0;
                yyjson_val *item = nullptr;
                yyjson_arr_foreach(v, vi, vm, item) {
                    if (apply_patch_entry(item) != 0) return 1;
                }
                return 0;
            }
            return apply_patch_entry(root_v);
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
    wp_status_t tr_rc = co_await http_stream_async(
        transport_.handle,
        "POST",
        "/backend-api/f/conversation",
        std::move(hdrs),
        cookies_,
        std::move(*body_str),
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
        wp_status_t fin_rc = sctx.sse.feed(nullptr, 0, true, process_sse_frame, err);
        if (fin_rc != WP_OK) {
            emitter.emit_terminal_failure(false);
            co_return fin_rc;
        }
        if (sctx.frame_rc != WP_OK) {
            emitter.emit_terminal_failure(false);
            co_return sctx.frame_rc;
        }
    }

    if (!emitter.aborted() && !emitter.completed()) {
        if (!sctx.terminal_seen || !sctx.final_seen) {
            emitter.emit_terminal_failure(false);
            co_return set_error(
                err,
                WP_ERR_STREAM,
                "ChatGPT stream ended before completion",
                "chatgpt",
                0,
                -1,
                WP_TRISTATE_TRUE
            );
        }
        finish_artifacts_and_complete();
    }
    co_return emitter.result(err, "chatgpt");
}

async::Task<wp_status_t> ChatGPTProviderEngine::get_project_async(
    std::string project_id, std::string &out_json, wp_error_t *err
) {
    HttpRespGuard resp;
    std::string path = "/backend-api/gizmos/" + url_encode(project_id);
    wp_status_t rc = co_await http_send_raw_async(
        transport_.handle, "GET", std::move(path), auth_headers(), cookies_, {}, true, nullptr, resp, nullptr, err
    );
    if (rc != WP_OK) co_return rc;
    out_json.assign(resp.text());
    co_return WP_OK;
}

async::Task<wp_status_t> ChatGPTProviderEngine::create_project_async(
    std::string name,
    std::string instructions,
    std::string &out_json,
    wp_error_t *err
) {
    co_return co_await create_project_with_options_async(
        std::move(name), std::move(instructions), true, out_json, err
    );
}

async::Task<wp_status_t> ChatGPTProviderEngine::create_project_with_options_async(
    std::string name,
    std::string instructions,
    bool memory_share,
    std::string &out_json,
    wp_error_t *err
) {
    json::JsonBuilder jb;
    auto *root = jb.make_root_obj();
    jb.obj_add_str(root, "name", name);
    jb.obj_add_str(root, "instructions", instructions);
    jb.obj_add_str(root, "memory_scope", memory_share ? "global" : "project_only");
    HttpRespGuard resp;
    wp_status_t rc = co_await http_send_raw_async(
        transport_.handle,
        "POST",
        "/backend-api/projects",
        auth_headers(),
        cookies_,
        jb.dump().value_or("{}"),
        true,
        nullptr,
        resp,
        nullptr,
        err
    );
    if (rc != WP_OK) co_return rc;
    auto doc = json::JsonDoc::parse(resp.text(), nullptr);
    if (doc.has_value()) {
        if (yyjson_val *res = yyjson_obj_get(doc->root(), "resource"); yyjson_is_obj(res)) {
            out_json = json::JsonDoc::stringify(res);
            co_return WP_OK;
        }
    }
    out_json.assign(resp.text());
    co_return WP_OK;
}

async::Task<wp_status_t> ChatGPTProviderEngine::update_project_async(
    std::string project_id,
    std::string name,
    std::string instructions,
    std::string &out_json,
    wp_error_t *err
) {
    std::string eff_name = std::move(name);
    std::string eff_instr = std::move(instructions);
    std::string cur_emoji;
    std::string cur_theme;
    std::string cur_scope = "global";
    std::string cur_raw;
    if ((co_await get_project_async(project_id, cur_raw, nullptr)) == WP_OK) {
        if (auto cdoc = json::JsonDoc::parse(cur_raw, nullptr)) {
            yyjson_val *r = cdoc->root();
            yyjson_val *gizmo = yyjson_is_obj(r) ? yyjson_obj_get(r, "gizmo") : nullptr;
            yyjson_val *disp = yyjson_is_obj(gizmo) ? yyjson_obj_get(gizmo, "display") : nullptr;
            if (eff_name.empty()) {
                auto cn = json::JsonDoc::as_str(disp ? yyjson_obj_get(disp, "name") : nullptr);
                if (!cn) cn = json::JsonDoc::as_str(gizmo ? yyjson_obj_get(gizmo, "name") : nullptr);
                if (!cn) cn = json::JsonDoc::as_str(yyjson_obj_get(r, "name"));
                if (cn) eff_name.assign(*cn);
            }
            if (eff_instr.empty()) {
                auto ci = json::JsonDoc::as_str(gizmo ? yyjson_obj_get(gizmo, "instructions") : nullptr);
                if (!ci) ci = json::JsonDoc::as_str(yyjson_obj_get(r, "instructions"));
                if (ci) eff_instr.assign(*ci);
            }
            if (auto e = json::JsonDoc::as_str(disp ? yyjson_obj_get(disp, "emoji") : nullptr)) {
                cur_emoji.assign(*e);
            }
            if (auto t = json::JsonDoc::as_str(disp ? yyjson_obj_get(disp, "theme") : nullptr)) {
                cur_theme.assign(*t);
            }
            if (auto ms = json::JsonDoc::as_str(gizmo ? yyjson_obj_get(gizmo, "memory_scope") : nullptr)) {
                cur_scope.assign(*ms);
            } else if (auto ms2 = json::JsonDoc::as_str(yyjson_obj_get(r, "memory_scope"))) {
                cur_scope.assign(*ms2);
            }
        }
    }

    json::JsonBuilder jb;
    auto *root = jb.make_root_obj();
    jb.obj_add_str(root, "name", eff_name);
    jb.obj_add_str(root, "instructions", eff_instr);
    if (cur_emoji.empty()) jb.obj_add_null(root, "emoji");
    else jb.obj_add_str(root, "emoji", cur_emoji);
    if (cur_theme.empty()) jb.obj_add_null(root, "theme");
    else jb.obj_add_str(root, "theme", cur_theme);
    jb.obj_add_str(root, "memory_scope", cur_scope);
    HttpRespGuard resp;
    std::string path = "/backend-api/projects/" + url_encode(project_id);
    wp_status_t rc = co_await http_send_raw_async(
        transport_.handle,
        "PATCH",
        std::move(path),
        auth_headers(),
        cookies_,
        jb.dump().value_or("{}"),
        true,
        nullptr,
        resp,
        nullptr,
        err
    );
    if (rc != WP_OK) co_return rc;
    if (resp.text().empty()) {
        co_return co_await get_project_async(std::move(project_id), out_json, err);
    }
    if (auto pdoc = json::JsonDoc::parse(resp.text(), nullptr)) {
        if (yyjson_val *res = yyjson_obj_get(pdoc->root(), "resource")) {
            out_json = json::JsonDoc::stringify(res);
            co_return WP_OK;
        }
    }
    out_json.assign(resp.text());
    co_return WP_OK;
}

async::Task<wp_status_t> ChatGPTProviderEngine::delete_project_async(std::string project_id, wp_error_t *err) {
    HttpRespGuard resp;
    std::string path = "/backend-api/gizmos/" + url_encode(project_id);
    co_return co_await http_send_raw_async(
        transport_.handle, "DELETE", std::move(path), auth_headers(), cookies_, {}, true, nullptr, resp, nullptr, err
    );
}

async::Task<wp_status_t> ChatGPTProviderEngine::move_chat_to_project_async(
    std::string chat_id, std::string project_id, wp_error_t *err
) {
    json::JsonBuilder jb;
    auto *root = jb.make_root_obj();
    if (project_id.empty()) jb.obj_add_null(root, "gizmo_id");
    else jb.obj_add_str(root, "gizmo_id", project_id);
    HttpRespGuard resp;
    std::string path = "/backend-api/conversation/" + url_encode(chat_id);
    co_return co_await http_send_raw_async(
        transport_.handle,
        "PATCH",
        std::move(path),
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

async::Task<wp_status_t> ChatGPTProviderEngine::list_project_attachments_async(
    std::string project_id, std::string &out_json, wp_error_t *err
) {
    HttpRespGuard resp;
    std::string path = "/backend-api/gizmos/" + url_encode(project_id) + "/files";
    wp_status_t rc = co_await http_send_raw_async(
        transport_.handle, "GET", std::move(path), auth_headers(), cookies_, {}, true, nullptr, resp, nullptr, err
    );
    if (rc == WP_ERR_REMOTE_NOT_FOUND) {
        if (err) wp_error_reset(err);
        co_return co_await get_project_async(std::move(project_id), out_json, err);
    }
    if (rc != WP_OK) co_return rc;
    out_json.assign(resp.text());
    co_return WP_OK;
}

async::Task<wp_status_t> ChatGPTProviderEngine::upload_backend_file_async(
    std::string filename,
    std::string mime_type,
    std::string project_id,
    std::vector<std::uint8_t> data,
    wp_cancel_token_t *cancel,
    bool allow_404_fallback,
    std::string &out_file_id,
    bool &out_fallback_404,
    wp_error_t *err
) {
    out_file_id.clear();
    out_fallback_404 = false;

    json::JsonBuilder sjb;
    auto *sroot = sjb.make_root_obj();
    sjb.obj_add_str(sroot, "file_name", filename);
    sjb.obj_add_i64(sroot, "file_size", static_cast<std::int64_t>(data.size()));
    if (!project_id.empty()) {
        sjb.obj_add_str(sroot, "use_case", "gizmo");
        sjb.obj_add_str(sroot, "gizmo_id", project_id);
        sjb.obj_add_str(
            sroot,
            "mime_type",
            mime_type.empty() ? std::string_view("application/octet-stream") : std::string_view(mime_type)
        );
    } else {
        sjb.obj_add_str(
            sroot, "use_case", mime_type.rfind("image/", 0) == 0 ? "multimodal" : "my_files"
        );
    }

    HttpRespGuard sresp;
    wp_status_t rc = co_await http_send_raw_async(
        transport_.handle,
        "POST",
        "/backend-api/files",
        auth_headers(false),
        cookies_,
        sjb.dump().value_or("{}"),
        !allow_404_fallback,
        cancel,
        sresp,
        nullptr,
        err
    );
    if (rc != WP_OK) co_return rc;
    if (allow_404_fallback && sresp.raw.status_code == 404) {
        out_fallback_404 = true;
        co_return WP_OK;
    }
    if (sresp.raw.status_code < 200 || sresp.raw.status_code >= 300) {
        co_return set_error(
            err, WP_ERR_PROVIDER, "ChatGPT file registration failed", "chatgpt", sresp.raw.status_code
        );
    }

    auto sdoc = json::JsonDoc::parse(sresp.text(), err);
    if (!sdoc.has_value()) {
        co_return err && err->status != WP_OK ? err->status : WP_ERR_PROVIDER;
    }
    std::string file_id = std::string(json::JsonDoc::as_str(sdoc->ptr("/file_id")).value_or(""));
    if (file_id.empty()) {
        file_id = std::string(json::JsonDoc::as_str(sdoc->ptr("/id")).value_or(""));
    }
    std::string upload_url =
        std::string(json::JsonDoc::as_str(sdoc->ptr("/upload_url")).value_or(""));
    if (!upload_url.empty()) {
        HttpRespGuard put_resp;
        std::vector<std::pair<std::string, std::string>> phdrs = {
            {"x-ms-blob-type", "BlockBlob"},
            {"content-type", mime_type},
        };
        wp_transport_t *upload_tr = transport_.handle;
        TransportGuard ext_tr;
        auto up_origin = extract_http_origin(upload_url);
        if (up_origin.has_value() && *up_origin != origin_) {
            wp_transport_config_t ucfg{};
            wp_transport_config_init(&ucfg);
            wp_status_t tr_crc = wp_transport_create(
                nullptr, c_from_sv(*up_origin), &ucfg, nullptr, &ext_tr.handle, err
            );
            if (tr_crc != WP_OK) co_return tr_crc;
            upload_tr = ext_tr.handle;
        }
        std::string payload_str(
            reinterpret_cast<const char *>(data.data()), data.size()
        );
        wp_status_t prc = co_await http_send_raw_async(
            upload_tr, "PUT", std::move(upload_url), std::move(phdrs), {},
            std::move(payload_str), true, cancel, put_resp, nullptr, err
        );
        if (prc != WP_OK) co_return prc;
    }
    if (!file_id.empty()) {
        bool need_uploaded_fallback = project_id.empty();
        if (!project_id.empty()) {
            std::string_view eff_mime =
                mime_type.empty() ? std::string_view("application/octet-stream") : std::string_view(mime_type);
            json::JsonBuilder pjb;
            auto *proot = pjb.make_root_obj();
            pjb.obj_add_str(proot, "entry_surface", "project_sources");
            pjb.obj_add_str(proot, "file_id", file_id);
            pjb.obj_add_str(proot, "file_name", filename);
            pjb.obj_add_str(proot, "gizmo_id", project_id);
            pjb.obj_add_bool(proot, "index_for_retrieval", true);
            pjb.obj_add_str(proot, "mime_type", eff_mime);
            pjb.obj_add_str(proot, "use_case", "gizmo");

            HttpRespGuard presp;
            wp_status_t prc = co_await http_send_raw_async(
                transport_.handle,
                "POST",
                "/backend-api/files/process_upload_stream",
                auth_headers(false),
                cookies_,
                pjb.dump().value_or("{}"),
                false,
                cancel,
                presp,
                nullptr,
                err
            );
            if (prc != WP_OK) co_return prc;
            if (presp.raw.status_code == 404) {
                need_uploaded_fallback = true;
            } else if (presp.raw.status_code < 200 || presp.raw.status_code >= 300) {
                wp_status_t st = WP_ERR_PROVIDER;
                if (presp.raw.status_code == 429) st = WP_ERR_RATE_LIMITED;
                else if (presp.raw.status_code == 401 || presp.raw.status_code == 403)
                    st = WP_ERR_ACCOUNT_PAUSED;
                co_return set_error(
                    err, st, "ChatGPT project upload stream failed", "chatgpt", presp.raw.status_code
                );
            }
        }
        if (need_uploaded_fallback) {
            std::string fpath = "/backend-api/files/" + url_encode(file_id) + "/uploaded";
            HttpRespGuard uresp;
            co_await http_send_raw_async(
                transport_.handle,
                "POST",
                std::move(fpath),
                auth_headers(false),
                cookies_,
                "{}",
                false,
                cancel,
                uresp,
                nullptr,
                nullptr
            );
        }
    }
    out_file_id = std::move(file_id);
    co_return WP_OK;
}

async::Task<wp_status_t> ChatGPTProviderEngine::upload_project_attachment_async(
    std::string project_id,
    std::string filename,
    std::string mime_type,
    std::vector<std::uint8_t> data,
    std::string &out_json,
    wp_error_t *err
) {
    std::string fname = filename.empty() ? std::string("attachment") : filename;
    std::string eff_mime;
    if (!mime_type.empty() && mime_type != "application/octet-stream") {
        eff_mime = mime_type;
    } else if (fname.ends_with(".txt") || fname.ends_with(".md") || fname.ends_with(".csv") ||
               fname.ends_with(".log")) {
        eff_mime = "text/plain";
    } else if (fname.ends_with(".json")) {
        eff_mime = "application/json";
    } else if (fname.ends_with(".pdf")) {
        eff_mime = "application/pdf";
    } else if (fname.ends_with(".png")) {
        eff_mime = "image/png";
    } else if (fname.ends_with(".jpg") || fname.ends_with(".jpeg")) {
        eff_mime = "image/jpeg";
    } else {
        eff_mime = mime_type.empty() ? std::string("application/octet-stream") : mime_type;
    }
    if (eff_mime == "text/plain" && fname.find('.') == std::string::npos) {
        fname += ".txt";
    }

    const size_t data_len = data.size();
    std::string data_copy_for_404;
    if (data_len > 0) {
        data_copy_for_404.assign(reinterpret_cast<const char *>(data.data()), data_len);
    }

    std::string file_id;
    bool fallback_404 = false;
    wp_status_t urc = co_await upload_backend_file_async(
        fname, eff_mime, project_id, std::move(data), nullptr, true, file_id, fallback_404, err
    );
    if (urc != WP_OK) co_return urc;

    json::JsonBuilder jb;
    if (fallback_404) {
        auto *root = jb.make_root_obj();
        jb.obj_add_str(root, "name", fname);
        jb.obj_add_str(root, "mime_type", eff_mime);
        jb.obj_add_i64(root, "size_bytes", static_cast<std::int64_t>(data_len));
        if (!data_copy_for_404.empty()) {
            jb.obj_add_str(root, "content", data_copy_for_404);
        }
    } else {
        if (file_id.empty()) {
            co_return set_error(err, WP_ERR_PROVIDER, "ChatGPT file upload returned no file_id", "chatgpt");
        }
        auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::system_clock::now().time_since_epoch()
        )
                          .count();
        auto *root = jb.make_root_obj();
        auto *farr = jb.new_arr();
        auto *fobj = jb.new_obj();
        jb.obj_add_str(fobj, "file_id", file_id);
        jb.obj_add_i64(fobj, "last_modified", now_ms);
        jb.obj_add_str(fobj, "name", fname);
        jb.obj_add_i64(fobj, "size", static_cast<std::int64_t>(data_len));
        jb.obj_add_str(fobj, "type", eff_mime);
        jb.obj_add_str(fobj, "location", "fs");
        jb.arr_append(farr, fobj);
        jb.obj_add_val(root, "files", farr);
    }
    HttpRespGuard resp;
    std::string path = "/backend-api/projects/" + url_encode(project_id) + "/files";
    wp_status_t rc = co_await http_send_raw_async(
        transport_.handle,
        "POST",
        std::move(path),
        auth_headers(),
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

async::Task<wp_status_t> ChatGPTProviderEngine::delete_project_attachment_async(
    std::string project_id, std::string attachment_id, wp_error_t *err
) {
    HttpRespGuard resp;
    std::string path =
        "/backend-api/projects/" + url_encode(project_id) + "/files/" + url_encode(attachment_id);
    co_return co_await http_send_raw_async(
        transport_.handle, "DELETE", std::move(path), auth_headers(), cookies_, {}, true, nullptr, resp, nullptr, err
    );
}

async::Task<wp_status_t> ChatGPTProviderEngine::download_resource_async(
    std::string chat_id,
    std::string resource_uri,
    std::vector<std::uint8_t> &out_bytes,
    std::string &out_mime_type,
    wp_error_t *err
) {
    std::string fetch_target = resource_uri;
    bool send_cookies = true;
    if (resource_uri.starts_with("sediment://") || resource_uri.starts_with("file-service://")) {
        size_t sep = resource_uri.find("://");
        std::string_view fid = std::string_view(resource_uri).substr(sep + 3);
        if (fid.empty()) {
            co_return set_error(err, WP_ERR_INVALID_ARG, "Empty ChatGPT file resource identifier", "chatgpt");
        }
        std::string dl_meta_path = "/backend-api/files/download/" + url_encode(fid) + "?inline=false";
        if (!chat_id.empty()) {
            dl_meta_path += "&conversation_id=" + url_encode(chat_id);
        }
        auto mdoc = co_await http_send_json_async(
            transport_.handle, "GET", std::move(dl_meta_path), auth_headers(), cookies_, {}, true, nullptr, err
        );
        if (!mdoc.has_value()) {
            co_return (err && err->status != WP_OK) ? err->status : WP_ERR_PROVIDER;
        }
        auto durl = json::JsonDoc::as_str(yyjson_obj_get(mdoc->root(), "download_url"));
        if (!durl.has_value() || durl->empty()) {
            co_return set_error(err, WP_ERR_PROVIDER, "ChatGPT download URL unavailable", "chatgpt");
        }
        fetch_target.assign(*durl);
        send_cookies = false;
    }

    HttpRespGuard resp;
    wp_transport_t *dl_tr = transport_.handle;
    TransportGuard ext_tr;
    std::vector<std::pair<std::string, std::string>> dl_headers;
    std::map<std::string, std::string> dl_cookies;
    auto target_origin = extract_http_origin(fetch_target);
    if (target_origin.has_value() && *target_origin != origin_) {
        wp_transport_config_t dcfg{};
        wp_transport_config_init(&dcfg);
        wp_status_t crc = wp_transport_create(
            nullptr, c_from_sv(*target_origin), &dcfg, nullptr, &ext_tr.handle, err
        );
        if (crc != WP_OK) co_return crc;
        dl_tr = ext_tr.handle;
        dl_headers = {{"accept", "*/*"}};
    } else {
        dl_headers = auth_headers();
        if (send_cookies) dl_cookies = cookies_;
    }

    wp_status_t rc = co_await http_send_raw_async(
        dl_tr,
        "GET",
        std::move(fetch_target),
        std::move(dl_headers),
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

async::Task<wp_status_t> ChatGPTProviderEngine::verify_account_async(std::string &out_json, wp_error_t *err) {
    HttpRespGuard resp;
    wp_status_t rc = co_await http_send_raw_async(
        transport_.handle, "GET", "/api/auth/session", auth_headers(), cookies_, {}, true, nullptr,
        resp, nullptr, err
    );
    if (rc != WP_OK) co_return rc;
    auto doc = json::JsonDoc::parse(resp.text());
    if (!doc.has_value()) {
        co_return set_error(
            err, WP_ERR_ACCOUNT_PAUSED, "ChatGPT session could not be verified", "chatgpt"
        );
    }
    std::string token;
    wp_status_t vrc = validate_chatgpt_session_doc(*doc, token, err);
    if (vrc != WP_OK) {
        co_return vrc;
    }
    {
        std::lock_guard<std::mutex> lock(mu_);
        access_token_ = std::move(token);
    }
    out_json.assign(resp.text());
    co_return WP_OK;
}

async::Task<wp_status_t> ChatGPTProviderEngine::list_project_chats_async(
    std::string project_id,
    std::uint32_t limit,
    std::string cursor,
    std::string &out_json,
    wp_error_t *err
) {
    std::uint32_t lim = limit == 0 ? 50u : std::min(limit, 50u);
    std::string path = "/backend-api/gizmos/" + url_encode(project_id) + "/conversations?cursor=" +
                       url_encode(cursor) + "&limit=" +
                       std::to_string(lim);
    HttpRespGuard resp;
    wp_status_t rc = co_await http_send_raw_async(
        transport_.handle, "GET", std::move(path), auth_headers(), cookies_, {}, true, nullptr, resp, nullptr,
        err
    );
    if (rc != WP_OK) co_return rc;
    out_json = normalize_page_json(resp.text(), false);
    if (auto raw_doc = json::JsonDoc::parse(resp.text()); raw_doc.has_value() && yyjson_is_obj(raw_doc->root())) {
        yyjson_val *root = raw_doc->root();
        yyjson_val *items = yyjson_obj_get(root, "items");
        auto total = json::JsonDoc::as_i64(yyjson_obj_get(root, "total"));
        auto off_val = json::JsonDoc::as_i64(yyjson_obj_get(root, "offset"));
        if (yyjson_is_arr(items) && total.has_value() && off_val.has_value()) {
            const int64_t next_off = *off_val + static_cast<int64_t>(yyjson_arr_size(items));
            if (next_off < *total && yyjson_arr_size(items) > 0) {
                const std::string needle = "\"cursor\":null";
                if (auto pos = out_json.find(needle); pos != std::string::npos) {
                    out_json.replace(pos, needle.size(), "\"cursor\":\"" + std::to_string(next_off) + "\"");
                }
            }
        }
    }
    co_return WP_OK;
}

async::Task<wp_status_t> ChatGPTProviderEngine::project_options_async(std::string &out_json, wp_error_t *) {
    out_json =
        R"({"fields":["name","instructions"],"sources":[{"id":"text","title":"Text"},{"id":"file","title":"File","accept":"*/*"}],"remove_sources":true})";
    co_return WP_OK;
}

async::Task<wp_status_t> ChatGPTProviderEngine::research_start_async(
    std::string prompt,
    std::string chat_id,
    std::string model_id,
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
    cap.conv_id = chat_id;

    auto cb = [](const wp_stream_event_t *ev, void *ud) -> int {
        auto *c = static_cast<StateCapture *>(ud);
        if (ev->text.data && ev->text.len > 0) {
            if (ev->kind == WP_EVENT_OUTPUT_DELTA) {
                c->text.append(ev->text.data, ev->text.len);
            } else if (ev->kind == WP_EVENT_OUTPUT_REPLACE) {
                c->text.assign(ev->text.data, ev->text.len);
            }
        }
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

    wp_status_t rc = co_await send_stream_async(&opts, cb, nullptr, &cap, nullptr, err);
    if (rc != WP_OK) co_return rc;

    json::JsonBuilder jb;
    auto *root = jb.make_root_obj();
    jb.obj_add_str(root, "status", "waiting_for_approval");
    jb.obj_add_str(root, "session_id", !cap.session_id.empty() ? cap.session_id : cap.conv_id);
    jb.obj_add_str(root, "conversation_id", cap.conv_id);
    jb.obj_add_str(root, "text", cap.text);
    out_json = jb.dump().value_or("{}");
    co_return WP_OK;
}

async::Task<wp_status_t> ChatGPTProviderEngine::research_approve_async(
    std::string session_id,
    std::string chat_id,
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
    wp_status_t rc = co_await http_send_raw_async(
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
    if (rc != WP_OK) co_return rc;
    out_json.assign(resp.text());
    co_return WP_OK;
}

async::Task<wp_status_t> ChatGPTProviderEngine::research_poll_async(
    std::string session_id,
    std::string chat_id,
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
    wp_status_t rc = co_await http_send_raw_async(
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
    if (rc != WP_OK) co_return rc;
    out_json.assign(resp.text());
    co_return WP_OK;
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
