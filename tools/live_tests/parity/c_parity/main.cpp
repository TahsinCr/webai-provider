#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

#include "../common/credentials.hpp"
#include "../common/fs_util.hpp"
#include "json/json.hpp"
#include "webaiprovider/webaiprovider.h"

namespace {

wp_str_view_t sv(std::string_view s) noexcept { return wp_str_view_t{s.data(), s.size()}; }

uint64_t ms_since(std::chrono::steady_clock::time_point t0) {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0
        )
        .count()
    );
}

struct Check {
    std::string name;
    bool ok;
    uint64_t ms;
    std::string note;
};

}  // namespace

int main(int argc, char **argv) {
    std::string origin;
    std::string provider = "chatgpt";
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--origin" && i + 1 < argc) origin = argv[++i];
        else if (a == "--provider" && i + 1 < argc) provider = argv[++i];
    }
    if (origin.empty()) {
        std::fprintf(stderr, "Usage: wp_api_parity_c --origin http://127.0.0.1:<port> [--provider chatgpt]\n");
        return 2;
    }

    wp_provider_type_t ptype = wp::live::parse_provider_name(provider);
    if (ptype == WP_PROVIDER_UNKNOWN) ptype = WP_PROVIDER_CHATGPT;

    std::vector<Check> checks;
    int passed = 0, failed = 0;
    auto record = [&](const std::string &name, bool ok, uint64_t ms, std::string note = {}) {
        if (ok) ++passed;
        else ++failed;
        checks.push_back(Check{name, ok, ms, std::move(note)});
    };

    wp_runtime_options_t ropts{};
    wp_runtime_options_init(&ropts);
    wp_runtime_t *rt = nullptr;
    wp_error_t err{};
    wp_error_init(&err);
    if (wp_runtime_create(&ropts, &rt, &err) != WP_OK) {
        record("runtime.create", false, 0, err.message ? err.message : "failed");
    } else {
        wp_kv_t cookie{sv("__Secure-next-auth.session-token"), sv("parity_dummy_cookie")};
        if (ptype == WP_PROVIDER_CLAUDE) cookie = wp_kv_t{sv("sessionKey"), sv("sk-ant-parity-dummy")};
        if (ptype == WP_PROVIDER_GEMINI) cookie = wp_kv_t{sv("__Secure-1PSID"), sv("parity_dummy_psid")};
        if (ptype == WP_PROVIDER_GROK) cookie = wp_kv_t{sv("sso"), sv("parity_dummy_sso")};

        wp_account_options_t aopts{};
        wp_account_options_init(&aopts);
        aopts.provider = ptype;
        aopts.id = sv("parity");
        aopts.name = sv("parity");
        aopts.cookies = wp_kv_list_t{&cookie, 1};
        aopts.is_active = 1;
        wp_account_t *acc = nullptr;
        wp_status_t rc = wp_account_create(rt, &aopts, &acc, &err);

        wp_client_options_t copts{};
        wp_client_options_init(&copts);
        copts.origin_override = sv(origin);
        copts.transport.allow_private_ips = 1;
        copts.transport.verify_tls = 0;
        wp_client_t *client = nullptr;
        auto t0 = std::chrono::steady_clock::now();
        if (rc == WP_OK) rc = wp_client_create(rt, acc, &copts, &client, &err);
        if (rc == WP_OK) rc = wp_client_open(client, &err);
        record("client.open", rc == WP_OK && wp_client_capabilities(client) != 0, ms_since(t0),
               rc == WP_OK ? "" : (err.message ? err.message : "open failed"));
        wp_error_reset(&err);

        if (client != nullptr) {
            auto t1 = std::chrono::steady_clock::now();
            wp_owned_str_t models{};
            wp_status_t mrc = wp_models_list(client, 0, &models, &err);
            bool mok = (mrc == WP_OK && models.len > 2);
            wp_owned_str_free(&models);
            record("models.list", mok, ms_since(t1), mrc == WP_OK ? "" : (err.message ? err.message : "err"));
            wp_error_reset(&err);

            auto t2 = std::chrono::steady_clock::now();
            wp_owned_str_t chats{};
            wp_status_t crc = wp_chats_list_page(client, sv(""), 10, &chats, &err);
            wp_owned_str_free(&chats);
            record("chats.list", crc == WP_OK, ms_since(t2), crc == WP_OK ? "" : (err.message ? err.message : "err"));
            wp_error_reset(&err);

            auto t2p = std::chrono::steady_clock::now();
            wp_owned_str_t projs{};
            wp_status_t prc = wp_projects_list_page(client, sv(""), 10, &projs, &err);
            wp_owned_str_free(&projs);
            record("projects.list", prc == WP_OK, ms_since(t2p), prc == WP_OK ? "" : (err.message ? err.message : "err"));
            wp_error_reset(&err);

            auto t2a = std::chrono::steady_clock::now();
            wp_owned_str_t lim{};
            wp_status_t alrc = wp_audio_limits(client, &lim, &err);
            bool a_ok = (alrc == WP_OK && lim.len > 2);
            wp_owned_str_free(&lim);
            record("audio.limits", a_ok, ms_since(t2a), a_ok ? "" : (err.message ? err.message : "err"));
            wp_error_reset(&err);

            auto t2ai = std::chrono::steady_clock::now();
            auto wav_path = wp::live::find_repo_root() / "fixtures/audio/sample_en.wav";
            std::vector<uint8_t> wav;
            if (std::ifstream ifs(wav_path, std::ios::binary); ifs.is_open()) {
                wav.assign(std::istreambuf_iterator<char>(ifs), std::istreambuf_iterator<char>());
            }
            wp_owned_str_t ainfo{};
            wp_status_t airc = wav.empty()
                ? WP_ERR_INVALID_ARG
                : wp_audio_inspect(wav.data(), wav.size(), sv("sample_en.wav"), WP_AUDIO_WAV, 16000, 1, &ainfo, &err);
            std::string airaw(ainfo.data ? ainfo.data : "", ainfo.len);
            wp_owned_str_free(&ainfo);
            bool ai_ok = (airc == WP_OK && airaw.find("wav") != std::string::npos);
            record("audio.inspect", ai_ok, ms_since(t2ai), ai_ok ? "" : (err.message ? err.message : "inspect failed"));
            wp_error_reset(&err);

            auto t2av = std::chrono::steady_clock::now();
            wp_owned_str_t avinfo{};
            wp_status_t avrc = wav.empty()
                ? WP_ERR_INVALID_ARG
                : wp_audio_validate(client, wav.data(), wav.size(), sv("sample_en.wav"), WP_AUDIO_WAV, 16000, 1, &avinfo, &err);
            std::string avraw(avinfo.data ? avinfo.data : "", avinfo.len);
            wp_owned_str_free(&avinfo);
            bool av_ok = (avrc == WP_OK && avraw.find("wav") != std::string::npos);
            record("audio.validate", av_ok, ms_since(t2av), av_ok ? "" : (err.message ? err.message : "validate failed"));
            wp_error_reset(&err);

            auto t2s = std::chrono::steady_clock::now();
            struct StreamCap {
                std::string text;
                bool done = false;
            } scap;
            auto scb = [](const wp_stream_event_t *ev, void *ud) -> int {
                auto *c = static_cast<StreamCap *>(ud);
                if (ev->kind == WP_EVENT_OUTPUT_DELTA && ev->text.data && ev->text.len > 0) {
                    c->text.append(ev->text.data, ev->text.len);
                } else if (ev->kind == WP_EVENT_GENERATION_END || ev->kind == WP_EVENT_STATUS_TERMINAL) {
                    c->done = true;
                }
                return 0;
            };
            wp_chat_send_options_t sopts{};
            wp_chat_send_options_init(&sopts);
            sopts.prompt = sv("parity stream");
            sopts.temporary = 1;
            wp_status_t src = wp_chats_send_stream(client, &sopts, scb, &scap, nullptr, &err);
            bool s_ok = (src == WP_OK && scap.done && !scap.text.empty());
            record("messages.send_stream", s_ok, ms_since(t2s),
                   s_ok ? "" : (err.message ? err.message : "empty/incomplete stream"));
            wp_error_reset(&err);

            if (ptype == WP_PROVIDER_CHATGPT) {
                auto t3 = std::chrono::steady_clock::now();
                wp_owned_str_t atts{};
                wp_status_t arc = wp_projects_attachments_list(client, sv("proj_fb"), &atts, &err);
                std::string raw(atts.data ? atts.data : "", atts.len);
                wp_owned_str_free(&atts);
                bool aok = (arc == WP_OK && raw.find("file_fb_1") != std::string::npos);
                record("projects.att_404_fallback", aok, ms_since(t3),
                       aok ? "" : (err.message ? err.message : "missing file_fb_1"));
                wp_error_reset(&err);
            }

            auto t4 = std::chrono::steady_clock::now();
            wp_owned_str_t nf{};
            wp_status_t nrc = wp_projects_get(client, sv("fault_404"), &nf, &err);
            wp_owned_str_free(&nf);
            record("errors.not_found", nrc == WP_ERR_REMOTE_NOT_FOUND, ms_since(t4),
                   nrc == WP_ERR_REMOTE_NOT_FOUND ? "" : ("status=" + std::to_string(static_cast<int>(nrc))));
            wp_error_reset(&err);

            auto t5 = std::chrono::steady_clock::now();
            wp_owned_str_t un{};
            wp_status_t urc = wp_projects_get(client, sv("fault_501"), &un, &err);
            wp_owned_str_free(&un);
            record("errors.unsupported_501", urc == WP_ERR_UNSUPPORTED_OPERATION, ms_since(t5),
                   urc == WP_ERR_UNSUPPORTED_OPERATION ? "" : ("status=" + std::to_string(static_cast<int>(urc))));
            wp_error_reset(&err);

            wp_client_close(client, nullptr);
            wp_client_destroy(client);
            record("client.close", true, 0);
        }
        if (acc) wp_account_destroy(acc);
        wp_runtime_destroy(rt);
    }

    wp::core::json::JsonBuilder jb;
    auto *root = jb.make_root_obj();
    jb.obj_add_str(root, "binding", "c");
    jb.obj_add_str(root, "provider", provider);
    jb.obj_add_i64(root, "passed", passed);
    jb.obj_add_i64(root, "failed", failed);
    auto *arr = jb.new_arr();
    for (const auto &c : checks) {
        auto *o = jb.new_obj();
        jb.obj_add_str(o, "name", c.name);
        jb.obj_add_bool(o, "ok", c.ok);
        jb.obj_add_i64(o, "ms", static_cast<int64_t>(c.ms));
        if (!c.note.empty()) jb.obj_add_str(o, "note", c.note);
        jb.arr_append(arr, o);
    }
    jb.obj_add_val(root, "checks", arr);
    auto out = jb.dump().value_or("{}");
    std::printf("%s\n", out.c_str());
    return failed == 0 ? 0 : 1;
}
