#include "core/providers/gemini_provider.hpp"

#include "core/error.hpp"
#include "core/frames/jspb_decoder.hpp"
#include "core/json/json.hpp"

namespace wp::core::providers {

namespace {

std::optional<std::string> extract_html_config_value(std::string_view html, std::string_view key) {
    std::string needle = "\"" + std::string(key) + "\":\"";
    size_t pos = html.find(needle);
    if (pos == std::string_view::npos) return std::nullopt;
    pos += needle.size();
    size_t end = html.find('"', pos);
    if (end == std::string_view::npos) return std::nullopt;
    return std::string(html.substr(pos, end - pos));
}

yyjson_val *arr_idx(yyjson_val *v, size_t idx) noexcept {
    return yyjson_is_arr(v) ? yyjson_arr_get(v, idx) : nullptr;
}

template <typename... Indices>
yyjson_val *rpc_path(yyjson_val *v, size_t first, Indices... rest) noexcept {
    yyjson_val *next = arr_idx(v, first);
    if constexpr (sizeof...(rest) == 0) {
        return next;
    } else {
        return next ? rpc_path(next, rest...) : nullptr;
    }
}

std::optional<std::string> decode_wrb_fr_first(
    std::string_view text,
    std::string_view rpc_id,
    bool allow_empty,
    wp_error_t *err
) {
    size_t pos = 0;
    while (pos < text.size()) {
        size_t eol = text.find('\n', pos);
        std::string_view line =
            eol == std::string_view::npos ? text.substr(pos) : text.substr(pos, eol - pos);
        pos = eol == std::string_view::npos ? text.size() : eol + 1;
        while (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        if (!line.starts_with("[[")) continue;

        auto doc = json::JsonDoc::parse(line, nullptr);
        if (!doc.has_value() || !yyjson_is_arr(doc->root())) continue;

        size_t idx = 0;
        size_t max = 0;
        yyjson_val *row = nullptr;
        yyjson_arr_foreach(doc->root(), idx, max, row) {
            if (!yyjson_is_arr(row) || yyjson_arr_size(row) < 3) continue;
            if (json::JsonDoc::as_str(yyjson_arr_get(row, 0)) == "wrb.fr" &&
                json::JsonDoc::as_str(yyjson_arr_get(row, 1)) == rpc_id) {
                yyjson_val *body_val = yyjson_arr_get(row, 2);
                if (yyjson_is_null(body_val)) {
                    if (allow_empty) return std::string("[]");
                    set_error(
                        err,
                        WP_ERR_PROVIDER,
                        "Gemini denied permission or the RPC contract changed.",
                        "gemini"
                    );
                    return std::nullopt;
                }
                if (auto s = json::JsonDoc::as_str(body_val)) {
                    return std::string(*s);
                }
                return json::JsonDoc::stringify(body_val);
            }
        }
    }
    if (allow_empty) return std::string("[]");
    set_error(err, WP_ERR_COMPATIBILITY, "Gemini RPC response format has changed", "gemini");
    return std::nullopt;
}

}  // namespace

GeminiProviderEngine::GeminiProviderEngine(
    std::string origin,
    std::map<std::string, std::string> cookies,
    wp_transport_t *transport
)
    : origin_(std::move(origin)),
      cookies_(std::move(cookies)),
      transport_(transport),
      metadata_(128, 128 * 1024, std::chrono::seconds(1800)) {}

std::vector<std::pair<std::string, std::string>> GeminiProviderEngine::default_headers() const {
    return {
        {"origin", "https://gemini.google.com"},
        {"referer", "https://gemini.google.com/"},
        {"x-same-domain", "1"},
    };
}

wp_status_t GeminiProviderEngine::open(wp_error_t *err) {
    HttpRespGuard resp;
    wp_status_t rc = http_send_raw(
        transport_.handle, "GET", "/app", default_headers(), cookies_, {}, true, nullptr, resp, nullptr, err
    );
    if (rc != WP_OK) return rc;

    std::string_view html = resp.text();
    auto tok = extract_html_config_value(html, "SNlM0e");
    if (!tok.has_value() || tok->empty()) {
        return set_error(
            err, WP_ERR_ACCOUNT_PAUSED, "Gemini session expired or missing SNlM0e token", "gemini"
        );
    }

    std::lock_guard<std::mutex> lock(mu_);
    token_ = std::move(*tok);
    bl_ = extract_html_config_value(html, "cfb2h").value_or("boq_assistant-bard-web-server_20250101.00_p0");
    sid_ = extract_html_config_value(html, "FdrFJe").value_or("0");
    return WP_OK;
}

wp_status_t GeminiProviderEngine::close(wp_error_t *) {
    {
        std::lock_guard<std::mutex> lock(mu_);
        token_.clear();
        bl_.clear();
        sid_.clear();
    }
    metadata_.clear();
    return WP_OK;
}

wp_status_t GeminiProviderEngine::call_batchexecute(
    std::string_view rpc_id,
    std::string_view args_json,
    std::string_view source_path,
    bool allow_empty,
    std::string &out_payload_json,
    wp_error_t *err
) {
    std::string tok;
    std::string bl;
    std::string sid;
    std::uint64_t reqid = 0;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (token_.empty()) {
            return set_error(err, WP_ERR_ACCOUNT_PAUSED, "Gemini session is not initialized", "gemini");
        }
        tok = token_;
        bl = bl_;
        sid = sid_;
        reqid = reqid_;
        reqid_ += 100000;
    }

    json::JsonBuilder fjb;
    auto *outer = fjb.make_root_arr();
    auto *inner_list = fjb.new_arr();
    auto *rpc_item = fjb.new_arr();
    fjb.arr_append_str(rpc_item, rpc_id);
    fjb.arr_append_str(rpc_item, args_json);
    fjb.arr_append_null(rpc_item);
    fjb.arr_append_str(rpc_item, "generic");
    fjb.arr_append(inner_list, rpc_item);
    fjb.arr_append(outer, inner_list);
    std::string freq = fjb.dump().value_or("[]");

    std::string form = "at=" + url_encode(tok) + "&f.req=" + url_encode(freq);
    std::string path =
        "/_/BardChatUi/data/batchexecute?rpcids=" + url_encode(rpc_id) +
        "&source-path=" + url_encode(source_path) +
        "&bl=" + url_encode(bl) +
        "&f.sid=" + url_encode(sid) +
        "&hl=en&_reqid=" + std::to_string(reqid) + "&rt=c";

    auto hdrs = default_headers();
    hdrs.emplace_back("content-type", "application/x-www-form-urlencoded;charset=utf-8");

    HttpRespGuard resp;
    wp_status_t rc = http_send_raw(
        transport_.handle, "POST", path, hdrs, cookies_, form, true, nullptr, resp, nullptr, err
    );
    if (rc != WP_OK) return rc;

    auto decoded = decode_wrb_fr_first(resp.text(), rpc_id, allow_empty, err);
    if (!decoded.has_value()) {
        return err && err->status != WP_OK ? err->status : WP_ERR_COMPATIBILITY;
    }
    out_payload_json = std::move(*decoded);
    return WP_OK;
}

wp_status_t GeminiProviderEngine::list_models(
    bool,
    std::string &out_json,
    wp_error_t *
) {
    out_json = R"({"default_model":"gemini-2.5-flash","models":[{"id":"gemini-2.5-flash","name":"Gemini 2.5 Flash"},{"id":"gemini-2.5-pro","name":"Gemini 2.5 Pro"},{"id":"gemini-2.0-flash","name":"Gemini 2.0 Flash"}]})";
    return WP_OK;
}

wp_status_t GeminiProviderEngine::list_chats(
    std::string_view cursor,
    std::uint32_t limit,
    std::string &out_json,
    wp_error_t *err
) {
    std::uint32_t lim = limit == 0 ? 50u : limit;
    json::JsonBuilder jb;
    auto *arr = jb.make_root_arr();
    jb.arr_append_i64(arr, static_cast<std::int64_t>(lim));
    if (cursor.empty()) jb.arr_append_null(arr);
    else jb.arr_append_str(arr, cursor);
    auto *inner = jb.new_arr();
    jb.arr_append_i64(inner, 0);
    jb.arr_append_null(inner);
    jb.arr_append_i64(inner, 1);
    jb.arr_append(arr, inner);
    return call_batchexecute("MaZiqc", jb.dump().value_or("[]"), "/app", true, out_json, err);
}

wp_status_t GeminiProviderEngine::get_chat(
    std::string_view chat_id,
    std::string &out_json,
    wp_error_t *err
) {
    if (chat_id.empty()) {
        return set_error(err, WP_ERR_INVALID_ARG, "chat_id must not be empty", "gemini");
    }
    json::JsonBuilder jb;
    auto *arr = jb.make_root_arr();
    jb.arr_append_str(arr, chat_id);
    jb.arr_append_i64(arr, 10);
    jb.arr_append_null(arr);
    jb.arr_append_i64(arr, 1);
    return call_batchexecute("hNvQHb", jb.dump().value_or("[]"), "/app", false, out_json, err);
}

wp_status_t GeminiProviderEngine::rename_chat(
    std::string_view chat_id,
    std::string_view title,
    wp_error_t *err
) {
    if (chat_id.empty() || title.empty()) {
        return set_error(err, WP_ERR_INVALID_ARG, "chat_id and title must not be empty", "gemini");
    }
    json::JsonBuilder jb;
    auto *arr = jb.make_root_arr();
    jb.arr_append_null(arr);
    auto *outer_fields = jb.new_arr();
    auto *f = jb.new_arr();
    jb.arr_append_str(f, "title");
    jb.arr_append(outer_fields, f);
    jb.arr_append(arr, outer_fields);
    auto *target = jb.new_arr();
    jb.arr_append_str(target, chat_id);
    jb.arr_append_str(target, title);
    jb.arr_append(arr, target);

    std::string payload;
    wp_status_t rc =
        call_batchexecute("MUAZcd", jb.dump().value_or("[]"), "/app", false, payload, err);
    if (rc != WP_OK) return rc;

    auto doc = json::JsonDoc::parse(payload, err);
    if (!doc.has_value()) return WP_ERR_COMPATIBILITY;
    yyjson_val *row = rpc_path(doc->root(), 1);
    if (json::JsonDoc::as_str(arr_idx(row, 0)) != chat_id ||
        json::JsonDoc::as_str(arr_idx(row, 1)) != title) {
        return set_error(
            err,
            WP_ERR_PROVIDER,
            "Gemini conversation rename could not be confirmed by the server",
            "gemini"
        );
    }
    return WP_OK;
}

wp_status_t GeminiProviderEngine::delete_chat(std::string_view chat_id, wp_error_t *err) {
    if (chat_id.empty()) {
        return set_error(err, WP_ERR_INVALID_ARG, "chat_id must not be empty", "gemini");
    }
    metadata_.invalidate(std::string(chat_id));
    json::JsonBuilder jb;
    auto *arr = jb.make_root_arr();
    jb.arr_append_str(arr, chat_id);
    std::string ignored;
    return call_batchexecute("GzXR5e", jb.dump().value_or("[]"), "/app", true, ignored, err);
}

wp_status_t GeminiProviderEngine::list_projects(
    std::string_view,
    std::uint32_t,
    std::string &out_json,
    wp_error_t *err
) {
    std::string args = R"([2,["en"],0,null,[2]])";
    return call_batchexecute("CNgdBe", args, "/notebooks/view", true, out_json, err);
}

wp_status_t GeminiProviderEngine::audio_limits(std::string &out_json, wp_error_t *) {
    out_json =
        R"({"provider":"gemini","supported_formats":["pcm16","wav"],"default_sample_rate":16000,"default_channels":1,"supports_live_stream":true})";
    return WP_OK;
}

wp_status_t GeminiProviderEngine::send_stream(
    const wp_chat_send_options_t *opts,
    wp_stream_event_cb on_event,
    void *userdata,
    wp_timing_snapshot_t *out_timing,
    wp_error_t *err
) {
    std::string_view prompt = sv_from_c(opts->prompt);
    if (prompt.empty() && opts->action != WP_ACTION_RETRY) {
        return set_error(err, WP_ERR_INVALID_ARG, "Prompt must not be empty", "gemini");
    }

    std::string tok;
    std::string bl;
    std::string sid;
    std::uint64_t reqid = 0;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (token_.empty()) {
            return set_error(err, WP_ERR_ACCOUNT_PAUSED, "Gemini session is not initialized", "gemini");
        }
        tok = token_;
        bl = bl_;
        sid = sid_;
        reqid = reqid_;
        reqid_ += 100000;
    }

    StreamEventEmitter emitter(on_event, userdata);
    emitter.mark_preparing();

    std::string_view chat_id = sv_from_c(opts->chat_id);
    std::string_view target_msg = sv_from_c(opts->target_message_id);
    std::array<std::string, 3> meta_ctx{};
    if (!chat_id.empty()) {
        if (auto cached = metadata_.get(std::string(chat_id))) {
            meta_ctx = std::move(*cached);
        } else {
            meta_ctx[0] = std::string(chat_id);
        }
    }
    if (!target_msg.empty()) {
        meta_ctx[1] = std::string(target_msg);
    }

    std::vector<std::pair<std::string, std::string>> uploaded_files;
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
            std::vector<std::pair<std::string, std::string>> uhdrs = {
                {"Origin", "https://gemini.google.com"},
                {"Referer", "https://gemini.google.com/"},
                {"X-Tenant-Id", "bard-storage"},
                {"Push-ID", "feeds/mcudyrk2a4khkz"},
                {"content-type", "multipart/form-data; boundary=" + boundary},
            };
            HttpRespGuard uresp;
            std::string upload_url =
                (origin_.find("127.0.0.1") != std::string::npos ||
                 origin_.find("localhost") != std::string::npos)
                    ? "/upload"
                    : "https://content-push.googleapis.com/upload";
            wp_status_t urc = http_send_raw(
                transport_.handle,
                "POST",
                upload_url,
                uhdrs,
                cookies_,
                mbody,
                true,
                opts->cancel_token,
                uresp,
                nullptr,
                err
            );
            if (urc != WP_OK) {
                emitter.emit_terminal_failure(false);
                return urc;
            }
            uploaded_files.emplace_back(std::string(uresp.text()), fname + "|" + fmime);
        }
    }

    // Build [null, json.dumps(body[0..80])] matching Gemini StreamGenerate JSPB schema
    json::JsonBuilder bjb;
    auto *b = bjb.make_root_arr();
    auto *prompt_blk = bjb.new_arr();
    bjb.arr_append_str(prompt_blk, prompt);
    bjb.arr_append_i64(prompt_blk, 0);
    bjb.arr_append_null(prompt_blk);
    if (!uploaded_files.empty()) {
        auto *farr = bjb.new_arr();
        for (const auto &[ref, nm] : uploaded_files) {
            auto bar = nm.find('|');
            std::string fn = bar == std::string::npos ? nm : nm.substr(0, bar);
            auto *entry = bjb.new_arr();
            auto *inner = bjb.new_arr();
            bjb.arr_append_str(inner, ref);
            bjb.arr_append_i64(inner, 1);
            bjb.arr_append(entry, inner);
            bjb.arr_append_str(entry, fn);
            bjb.arr_append(farr, entry);
        }
        bjb.arr_append(prompt_blk, farr);
    } else {
        bjb.arr_append_null(prompt_blk);
    }
    bjb.arr_append_null(prompt_blk);
    bjb.arr_append_null(prompt_blk);
    bjb.arr_append_i64(prompt_blk, 0);

    auto *langs = bjb.new_arr();
    bjb.arr_append_str(langs, "en");

    auto *ctx_arr = bjb.new_arr();
    for (const auto &s : meta_ctx) {
        if (s.empty()) bjb.arr_append_null(ctx_arr);
        else bjb.arr_append_str(ctx_arr, s);
    }

    for (size_t idx = 0; idx <= 80; ++idx) {
        if (idx == 0) bjb.arr_append(b, prompt_blk);
        else if (idx == 1) bjb.arr_append(b, langs);
        else if (idx == 2) bjb.arr_append(b, ctx_arr);
        else if (idx == 17) {
            auto *outer17 = bjb.new_arr();
            auto *inner17 = bjb.new_arr();
            bjb.arr_append_i64(inner17, opts->tool == WP_TOOL_IMAGE_GENERATION ? 2 : 0);
            bjb.arr_append(outer17, inner17);
            bjb.arr_append(b, outer17);
        } else if (idx == 45 && opts->temporary != 0) {
            bjb.arr_append_i64(b, 1);
        } else if (idx == 49 && opts->tool != WP_TOOL_NONE) {
            if (opts->tool == WP_TOOL_WEB_SEARCH) bjb.arr_append_i64(b, 13);
            else if (opts->tool == WP_TOOL_IMAGE_GENERATION) bjb.arr_append_i64(b, 0);
            else if (opts->tool == WP_TOOL_DEEP_RESEARCH) bjb.arr_append_i64(b, 1);
            else bjb.arr_append_null(b);
        } else {
            bjb.arr_append_null(b);
        }
    }
    std::string inner_json = bjb.dump().value_or("[]");

    json::JsonBuilder ojb;
    auto *oroot = ojb.make_root_arr();
    ojb.arr_append_null(oroot);
    ojb.arr_append_str(oroot, inner_json);
    std::string freq = ojb.dump().value_or("[]");
    std::string form = "at=" + url_encode(tok) + "&f.req=" + url_encode(freq);

    std::string stream_path =
        "/_/BardChatUi/data/assistant.lamda.BardFrontendService/StreamGenerate?bl=" +
        url_encode(bl) + "&f.sid=" + url_encode(sid) +
        "&hl=en&_reqid=" + std::to_string(reqid) + "&rt=c";

    std::string req_id_hdr = "[\"" + generate_uuid_v4() + "\",1]";
    auto hdrs = default_headers();
    hdrs.emplace_back("content-type", "application/x-www-form-urlencoded;charset=utf-8");
    hdrs.emplace_back("x-goog-ext-525005358-jspb", req_id_hdr);
    hdrs.emplace_back("x-goog-ext-73010989-jspb", "[0]");
    hdrs.emplace_back("x-goog-ext-73010990-jspb", "[0,0,0]");

    std::vector<wp_kv_t> hkv;
    for (const auto &[k, v] : hdrs) hkv.push_back(wp_kv_t{c_from_sv(k), c_from_sv(v)});
    std::vector<wp_kv_t> ckv;
    for (const auto &[k, v] : cookies_) ckv.push_back(wp_kv_t{c_from_sv(k), c_from_sv(v)});

    wp_http_request_t req{};
    wp_http_request_init(&req);
    req.method = c_from_sv("POST");
    req.url = c_from_sv(stream_path);
    req.headers = wp_kv_list_t{hkv.data(), hkv.size()};
    req.cookies = wp_kv_list_t{ckv.empty() ? nullptr : ckv.data(), ckv.size()};
    req.body = wp_bytes_view_t{reinterpret_cast<const uint8_t *>(form.data()), form.size()};
    req.check_status = 1;

    struct StreamCtx {
        StreamEventEmitter &emitter;
        wp::core::frames::JspbDecoder jspb;
        std::array<std::string, 3> meta;
        std::string last_text;
        std::string last_thoughts;
        bool completed = false;
        wp_status_t frame_rc = WP_OK;
        wp_error_t *out_err = nullptr;
    } sctx{
        emitter,
        wp::core::frames::JspbDecoder(")]}'\n\n", 8u * 1024u * 1024u, true),
        meta_ctx,
        {},
        {},
        false,
        WP_OK,
        err,
    };

    auto handle_single_frame = [&](yyjson_val *frame) -> int {
        yyjson_val *rej = rpc_path(frame, 5, 2, 0, 1, 0);
        if (rej != nullptr && !yyjson_is_null(rej)) {
            std::string code_str;
            if (auto s = json::JsonDoc::as_str(rej)) code_str.assign(*s);
            else if (auto n = json::JsonDoc::as_i64(rej)) code_str = std::to_string(*n);
            if (code_str == "1037") {
                sctx.frame_rc = set_error(
                    sctx.out_err,
                    WP_ERR_RATE_LIMITED,
                    "Gemini rate limit reached.",
                    "Gemini",
                    0,
                    -1,
                    WP_TRISTATE_FALSE
                );
                return 1;
            }
            if (!code_str.empty()) {
                sctx.frame_rc = set_error(
                    sctx.out_err,
                    WP_ERR_PROVIDER,
                    "Gemini rejected the generation request (code=" + code_str + ")",
                    "gemini"
                );
                return 1;
            }
        }

        auto payload = json::JsonDoc::as_str(arr_idx(frame, 2));
        if (!payload.has_value() || payload->empty()) return 0;

        auto bdoc = json::JsonDoc::parse(*payload, nullptr);
        if (!bdoc.has_value() || !yyjson_is_arr(bdoc->root())) {
            sctx.frame_rc = set_error(
                sctx.out_err, WP_ERR_COMPATIBILITY, "Gemini response body format has changed", "gemini"
            );
            return 1;
        }
        yyjson_val *body = bdoc->root();

        if (yyjson_val *ret = arr_idx(body, 1); yyjson_is_arr(ret)) {
            for (size_t i = 0; i < 3; ++i) {
                if (auto v = json::JsonDoc::as_str(arr_idx(ret, i)); v.has_value() && !v->empty()) {
                    sctx.meta[i].assign(*v);
                }
            }
        }
        if (json::JsonDoc::as_str(arr_idx(body, 25)).has_value()) {
            sctx.completed = true;
        }

        yyjson_val *cands = arr_idx(body, 4);
        size_t cidx = 0;
        size_t cmax = 0;
        yyjson_val *cand = nullptr;
        yyjson_arr_foreach(cands, cidx, cmax, cand) {
            auto rcid = json::JsonDoc::as_str(arr_idx(cand, 0));
            if (!rcid.has_value() || rcid->empty()) continue;
            sctx.meta[2].assign(*rcid);

            if (json::JsonDoc::as_i64(rpc_path(cand, 8, 0)) == 2) {
                sctx.completed = true;
            }

            // Thoughts at candidate[37][0][0]
            if (auto thoughts = json::JsonDoc::as_str(rpc_path(cand, 37, 0, 0));
                thoughts.has_value() && !thoughts->empty() && *thoughts != sctx.last_thoughts) {
                bool is_append = thoughts->starts_with(sctx.last_thoughts);
                std::string_view piece = is_append ? thoughts->substr(sctx.last_thoughts.size()) : *thoughts;
                sctx.last_thoughts.assign(*thoughts);
                if (is_append ? !emitter.emit_thinking_delta(*rcid, piece)
                              : !emitter.emit_thinking_replace(*rcid, piece)) {
                    return 1;
                }
            }

            // Text at candidate[1][0] with card_content fallback candidate[22][0]
            auto text = json::JsonDoc::as_str(rpc_path(cand, 1, 0));
            if (text.has_value() &&
                (text->starts_with("http://googleusercontent.com/card_content/") ||
                 text->starts_with("https://googleusercontent.com/card_content/"))) {
                if (auto fb = json::JsonDoc::as_str(rpc_path(cand, 22, 0)); fb.has_value() && !fb->empty()) {
                    text = fb;
                }
            }
            if (text.has_value() && !text->empty() && *text != sctx.last_text) {
                bool is_append = text->starts_with(sctx.last_text);
                std::string_view piece = is_append ? text->substr(sctx.last_text.size()) : *text;
                sctx.last_text.assign(*text);
                if (is_append ? !emitter.emit_output_delta(*rcid, piece)
                              : !emitter.emit_output_replace(*rcid, piece)) {
                    return 1;
                }
            }
        }
        return 0;
    };

    auto process_packet = [&](std::string_view packet_json) -> int {
        auto pdoc = json::JsonDoc::parse(packet_json, nullptr);
        if (!pdoc.has_value()) {
            sctx.frame_rc = set_error(
                sctx.out_err, WP_ERR_COMPATIBILITY, "Gemini JSPB packet format changed", "gemini"
            );
            return 1;
        }
        yyjson_val *root_v = pdoc->root();
        if (yyjson_is_arr(root_v)) {
            // Check whether elements are nested frames [[ "wrb.fr", ... ]] or a single frame.
            yyjson_val *first = yyjson_arr_get_first(root_v);
            if (yyjson_is_arr(first)) {
                size_t idx = 0;
                size_t max = 0;
                yyjson_val *sub = nullptr;
                yyjson_arr_foreach(root_v, idx, max, sub) {
                    if (handle_single_frame(sub) != 0) return 1;
                }
                return 0;
            }
        }
        return handle_single_frame(root_v);
    };

    struct Wrap {
        StreamCtx *ctx;
        decltype(process_packet) *fn;
    } wrap{&sctx, &process_packet};

    auto stream_cb = [](wp_bytes_view_t bytes, void *ud) -> int {
        auto *w = static_cast<Wrap *>(ud);
        wp_status_t frc = w->ctx->jspb.feed(bytes.data, bytes.len, false, *(w->fn), w->ctx->out_err);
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
        wp_status_t fin_rc = sctx.jspb.feed(nullptr, 0, true, process_packet, err);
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
        return set_error(err, WP_ERR_STREAM, "Gemini stream ended before completion", "gemini");
    }
    if (sctx.completed && !sctx.meta[0].empty()) {
        const auto &meta = sctx.meta;
        const size_t bytes = sizeof(meta) + meta[0].size() + meta[1].size() + meta[2].size();
        metadata_.put(meta[0], meta, bytes);
    }
    if (!emitter.aborted()) {
        std::string complete_meta =
            sctx.meta[0].empty() ? std::string{} : ("{\"conversation_id\":\"" + sctx.meta[0] + "\"}");
        emitter.emit_complete(complete_meta);
    }
    return emitter.result(err, "gemini");
}

wp_status_t GeminiProviderEngine::get_project(
    std::string_view project_id, std::string &out_json, wp_error_t *err
) {
    json::JsonBuilder jb;
    auto *arr = jb.make_root_arr();
    jb.arr_append_str(arr, project_id);
    return call_batchexecute("CNgdBe", jb.dump().value_or("[]"), "/app", false, out_json, err);
}

wp_status_t GeminiProviderEngine::create_project(
    std::string_view name,
    std::string_view instructions,
    std::string &out_json,
    wp_error_t *err
) {
    json::JsonBuilder jb;
    auto *arr = jb.make_root_arr();
    jb.arr_append_str(arr, name);
    jb.arr_append_str(arr, instructions);
    return call_batchexecute("o30O0e", jb.dump().value_or("[]"), "/app", false, out_json, err);
}

wp_status_t GeminiProviderEngine::update_project(
    std::string_view project_id,
    std::string_view name,
    std::string_view instructions,
    std::string &out_json,
    wp_error_t *err
) {
    json::JsonBuilder jb;
    auto *arr = jb.make_root_arr();
    jb.arr_append_str(arr, project_id);
    jb.arr_append_str(arr, name);
    jb.arr_append_str(arr, instructions);
    return call_batchexecute("kHv0Hc", jb.dump().value_or("[]"), "/app", false, out_json, err);
}

wp_status_t GeminiProviderEngine::delete_project(std::string_view project_id, wp_error_t *err) {
    json::JsonBuilder jb;
    auto *arr = jb.make_root_arr();
    jb.arr_append_str(arr, project_id);
    std::string ignored;
    return call_batchexecute("GHsKob", jb.dump().value_or("[]"), "/app", true, ignored, err);
}

wp_status_t GeminiProviderEngine::list_project_attachments(
    std::string_view project_id, std::string &out_json, wp_error_t *err
) {
    json::JsonBuilder jb;
    auto *arr = jb.make_root_arr();
    jb.arr_append_str(arr, project_id);
    return call_batchexecute("CNgdBe", jb.dump().value_or("[]"), "/app", false, out_json, err);
}

wp_status_t GeminiProviderEngine::upload_project_attachment(
    std::string_view project_id,
    std::string_view filename,
    std::string_view mime_type,
    const std::uint8_t *data,
    size_t len,
    std::string &out_json,
    wp_error_t *err
) {
    json::JsonBuilder jb;
    auto *arr = jb.make_root_arr();
    jb.arr_append_str(arr, project_id);
    jb.arr_append_str(arr, filename);
    jb.arr_append_str(arr, mime_type);
    jb.arr_append_str(
        arr,
        (data && len > 0) ? std::string_view(reinterpret_cast<const char *>(data), len)
                          : std::string_view{}
    );
    return call_batchexecute("kHv0Hc", jb.dump().value_or("[]"), "/app", false, out_json, err);
}

wp_status_t GeminiProviderEngine::delete_project_attachment(
    std::string_view project_id, std::string_view attachment_id, wp_error_t *err
) {
    json::JsonBuilder jb;
    auto *arr = jb.make_root_arr();
    jb.arr_append_str(arr, project_id);
    jb.arr_append_str(arr, attachment_id);
    std::string ignored;
    return call_batchexecute("kHv0Hc", jb.dump().value_or("[]"), "/app", true, ignored, err);
}

wp_status_t GeminiProviderEngine::download_resource(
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

wp_status_t GeminiProviderEngine::verify_account(std::string &out_json, wp_error_t *err) {
    wp_status_t rc = open(err);
    if (rc != WP_OK) return rc;
    out_json = R"({"authenticated":true,"provider":"gemini"})";
    return WP_OK;
}

wp_status_t GeminiProviderEngine::list_project_chats(
    std::string_view,
    std::uint32_t,
    std::string_view,
    std::string &out_json,
    wp_error_t *
) {
    out_json = R"({"items":[],"next_cursor":null})";
    return WP_OK;
}

wp_status_t GeminiProviderEngine::project_options(std::string &out_json, wp_error_t *) {
    out_json =
        R"({"fields":["name","instructions"],"sources":[{"id":"text","title":"Text"},{"id":"file","title":"File","accept":"*/*"}],"remove_sources":true})";
    return WP_OK;
}

wp_status_t GeminiProviderEngine::research_start(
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

    struct Cap {
        std::string conv_id;
        std::string text;
    } cap{std::string(chat_id), {}};

    auto cb = [](const wp_stream_event_t *ev, void *ud) -> int {
        auto *c = static_cast<Cap *>(ud);
        if (ev->text.data && ev->text.len > 0) c->text.append(ev->text.data, ev->text.len);
        if (ev->metadata_json.data && ev->metadata_json.len > 0) {
            auto doc = json::JsonDoc::parse(std::string_view(ev->metadata_json.data, ev->metadata_json.len));
            if (doc.has_value() && doc->root()) {
                if (auto cid = json::JsonDoc::as_str(yyjson_obj_get(doc->root(), "conversation_id"))) {
                    c->conv_id.assign(*cid);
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
    jb.obj_add_str(root, "session_id", cap.conv_id);
    jb.obj_add_str(root, "conversation_id", cap.conv_id);
    jb.obj_add_str(root, "text", cap.text);
    out_json = jb.dump().value_or("{}");
    return WP_OK;
}

wp_status_t GeminiProviderEngine::research_approve(
    std::string_view session_id,
    std::string_view chat_id,
    std::string &out_json,
    wp_error_t *err
) {
    std::string_view cid = !chat_id.empty() ? chat_id : session_id;
    wp_chat_send_options_t opts{};
    wp_chat_send_options_init(&opts);
    opts.chat_id = c_from_sv(cid);
    opts.prompt = c_from_sv("Start research");
    opts.tool = WP_TOOL_DEEP_RESEARCH;

    auto cb = [](const wp_stream_event_t *, void *) -> int { return 0; };
    wp_status_t rc = send_stream(&opts, cb, nullptr, nullptr, err);
    if (rc != WP_OK) return rc;

    json::JsonBuilder jb;
    auto *root = jb.make_root_obj();
    jb.obj_add_str(root, "status", "running");
    jb.obj_add_str(root, "session_id", session_id);
    jb.obj_add_str(root, "conversation_id", cid);
    out_json = jb.dump().value_or("{}");
    return WP_OK;
}

wp_status_t GeminiProviderEngine::research_poll(
    std::string_view session_id,
    std::string_view chat_id,
    std::string &out_json,
    wp_error_t *err
) {
    std::string_view cid = !chat_id.empty() ? chat_id : session_id;
    json::JsonBuilder jb;
    auto *arr = jb.make_root_arr();
    jb.arr_append_str(arr, cid);
    jb.arr_append_i64(arr, 10);
    jb.arr_append_null(arr);
    jb.arr_append_i64(arr, 1);
    std::string payload;
    wp_status_t rc = call_batchexecute("hNvQHb", jb.dump().value_or("[]"), "/app", false, payload, err);
    if (rc != WP_OK) return rc;

    json::JsonBuilder outjb;
    auto *root = outjb.make_root_obj();
    outjb.obj_add_str(root, "status", "completed");
    outjb.obj_add_str(root, "session_id", session_id);
    outjb.obj_add_str(root, "conversation_id", cid);
    outjb.obj_add_str(root, "raw_payload", payload);
    out_json = outjb.dump().value_or("{}");
    return WP_OK;
}

wp_status_t GeminiProviderEngine::speech_auth_context(
    wp::core::audio::SpeechAuthContext &out, wp_error_t *
) {
    out.provider = WP_PROVIDER_GEMINI;
    out.origin = origin_;
    out.cookies = cookies_;
    out.auth_user = "0";
    out.language = "en-US";
    out.transport = transport_.handle;
    wp_transport_config_init(&out.transport_cfg);
    return WP_OK;
}

}  // namespace wp::core::providers
