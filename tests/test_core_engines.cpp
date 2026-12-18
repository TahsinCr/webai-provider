#include "webaiprovider/webaiprovider.h"

#include <cassert>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#if !defined(_WIN32)
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "json/json.hpp"

namespace {

using wp::core::json::JsonDoc;

wp_str_view_t sv(const std::string &s) noexcept {
    return wp_str_view_t{s.data(), s.size()};
}

wp_str_view_t csv(const char *s) noexcept {
    return wp_str_view_t{s, s ? std::strlen(s) : 0};
}

struct OwnedStr {
    wp_owned_str_t raw{};
    ~OwnedStr() { wp_owned_str_free(&raw); }
    std::string str() const {
        return (raw.data && raw.len > 0) ? std::string(raw.data, raw.len) : std::string();
    }
};

void test_markdown_and_details() {
    wp_error_t err{};
    wp_error_init(&err);

    // 1. Markdown scanning: skips code spans & fenced blocks, handles nested brackets,
    //    escaped punctuation, balanced parens up to 16, malformed destination recovery,
    //    Unicode truncation, and rejects credentialed / non-HTTP URLs.
    std::string md =
        "```\n[ignored](https://example.com/in-fence)\n```\n"
        "Inline `[ignored](https://example.com/in-code)` here.\n"
        "Bad [broken](https://user:pass@evil.example/x) [scheme](javascript:alert(1)) "
        "[ctrl](https://example.com/\x01" "bad) [unbalanced](https://example.com/a(b)\n"
        "Valid [Nested \\[Bracket\\]](https://example.com/a(b(c)) \"Title\") "
        "![ImgAlt](<https://cdn.example.com/a b>)\n";
    // Note space in <https://cdn.example.com/a b> fails valid_web_link whitespace check; test valid angle link next:
    md += "[Angle](<https://example.com/angle>) ";
    md += "[Sandbox](sandbox:/mnt/data/dir/report%201.csv) ";
    // Unicode truncation: 205 'ğ' characters (2 bytes each in UTF-8)
    std::string long_label;
    for (int i = 0; i < 205; ++i) long_label += "\xc4\x9f";
    md += "[" + long_label + "](https://example.com/uni)";

    {
        OwnedStr out;
        assert(wp_markdown_scan_links(sv(md), 0, 200, &out.raw, &err) == WP_OK);
        auto doc = JsonDoc::parse(out.str(), nullptr);
        assert(doc && yyjson_is_arr(doc->root()));
        assert(yyjson_arr_size(doc->root()) == 4);

        yyjson_val *r0 = yyjson_arr_get(doc->root(), 0);
        assert(JsonDoc::as_str(yyjson_obj_get(r0, "url")) == "https://example.com/a(b(c))");
        assert(JsonDoc::as_str(yyjson_obj_get(r0, "label")) == "Nested [Bracket]");
        assert(JsonDoc::as_bool(yyjson_obj_get(r0, "is_image")) == false);

        yyjson_val *r1 = yyjson_arr_get(doc->root(), 1);
        assert(JsonDoc::as_str(yyjson_obj_get(r1, "url")) == "https://example.com/angle");

        yyjson_val *r2 = yyjson_arr_get(doc->root(), 2);
        assert(JsonDoc::as_str(yyjson_obj_get(r2, "url")) == "sandbox:/mnt/data/dir/report%201.csv");

        yyjson_val *r3 = yyjson_arr_get(doc->root(), 3);
        auto lbl = JsonDoc::as_str(yyjson_obj_get(r3, "label")).value();
        assert(lbl.size() == 200 * 2);  // 200 two-byte UTF-8 codepoints, never mid-rune split
    }

    // Reject > 16 nested parens
    {
        std::string deep_parens = "[deep](https://example.com/";
        for (int i = 0; i < 17; ++i) deep_parens.push_back('(');
        for (int i = 0; i < 17; ++i) deep_parens.push_back(')');
        deep_parens.push_back(')');
        OwnedStr out;
        assert(wp_markdown_scan_links(sv(deep_parens), 0, 200, &out.raw, &err) == WP_OK);
        assert(out.str() == "[]");
    }

    // 2. Details extraction: sources (structured precedence + dedup + grounding_chunks),
    //    artifacts (inline + remote + sandbox:/mnt/data), and file_references.
    std::string events = R"json([
        {
            "kind": 12,
            "text": "",
            "metadata_json": "{\"citations\":[{\"url\":\"https://example.com/one\",\"title\":\"First\",\"snippet\":\"Alpha\"}],\"groundingMetadata\":{\"groundingChunks\":[{\"web\":{\"uri\":\"https://example.com/two\",\"title\":\"Two\"}}]}}"
        },
        {
            "kind": 13,
            "text": "pic.png",
            "metadata_json": "{\"id\":\"art-1\",\"kind\":\"image\",\"name\":\"pic.png\",\"mime_type\":\"image/png\",\"download_url\":\"https://files.example.com/pic.png\",\"width\":640,\"height\":480,\"message_id\":\"m-1\",\"size_bytes\":1234}"
        },
        {
            "kind": 11,
            "text": "",
            "metadata_json": "{\"metadata\":{\"native\":{\"files\":[{\"download_url\":\"https://files.example.com/pic.png\",\"name\":\"dup\"},{\"download_url\":\"https://files.example.com/doc.pdf\",\"mime_type\":\"application/pdf\",\"size_bytes\":55}]}}}"
        }
    ])json";
    std::string final_text =
        "See [Dup](https://example.com/one), [MdThree](https://example.com/three), "
        "and [DataCSV](sandbox:/mnt/data/sub/out.csv) plus [Bad](sandbox:/mnt/data/../secret).";

    {
        OwnedStr srcs;
        assert(wp_details_extract_sources(sv(events), sv(final_text), 1, &srcs.raw, &err) == WP_OK);
        auto doc = JsonDoc::parse(srcs.str(), nullptr);
        assert(doc && yyjson_arr_size(doc->root()) == 3);
        assert(JsonDoc::as_str(yyjson_obj_get(yyjson_arr_get(doc->root(), 0), "title")) == "First");
        assert(JsonDoc::as_str(yyjson_obj_get(yyjson_arr_get(doc->root(), 1), "url")) == "https://example.com/two");
        assert(JsonDoc::as_str(yyjson_obj_get(yyjson_arr_get(doc->root(), 2), "title")) == "MdThree");
    }
    {
        OwnedStr arts;
        assert(wp_details_extract_artifacts(sv(events), sv(final_text), 1, &arts.raw, &err) == WP_OK);
        auto doc = JsonDoc::parse(arts.str(), nullptr);
        assert(doc && yyjson_arr_size(doc->root()) == 3);
        yyjson_val *a0 = yyjson_arr_get(doc->root(), 0);
        assert(JsonDoc::as_i64(yyjson_obj_get(a0, "width")) == 640);
        yyjson_val *a2 = yyjson_arr_get(doc->root(), 2);
        assert(JsonDoc::as_str(yyjson_obj_get(a2, "name")) == "DataCSV");
        assert(JsonDoc::as_str(yyjson_obj_get(a2, "download_url")) == "sandbox:/mnt/data/sub/out.csv");
    }
    {
        OwnedStr frefs;
        assert(wp_details_extract_file_references(sv(events), &frefs.raw, &err) == WP_OK);
        auto doc = JsonDoc::parse(frefs.str(), nullptr);
        assert(doc && yyjson_arr_size(doc->root()) == 2);
        yyjson_val *f0 = yyjson_arr_get(doc->root(), 0);
        assert(JsonDoc::as_str(yyjson_obj_get(f0, "message_id")) == "m-1");
        assert(JsonDoc::as_i64(yyjson_obj_get(f0, "size_bytes")) == 1234);
    }
    wp_error_reset(&err);
}

void test_models_resolver() {
    wp_error_t err{};
    wp_error_init(&err);

    std::string catalog = R"json({
        "default_model": "gpt-6-2",
        "models": [
            {"id": "gpt-6-2", "title": "GPT-6.2 Auto"},
            {"id": "gpt-6-2-thinking", "title": "GPT-6.2 Thinking", "thinking_efforts": [
                {"id": "standard", "title": "Medium", "rank": 0},
                {"id": "extended", "title": "High", "rank": 1, "default": true}
            ]},
            {"id": "gpt-6-thinking", "title": "GPT-6 Thinking"}
        ]
    })json";

    {
        OwnedStr m;
        assert(wp_models_search(sv(catalog), csv("gpt-6-2"), WP_MATCH_STARTS_WITH, 0, &m.raw, &err) == WP_OK);
        auto doc = JsonDoc::parse(m.str(), nullptr);
        assert(doc && yyjson_arr_size(doc->root()) == 2);
    }
    {
        OwnedStr m;
        assert(wp_models_search(sv(catalog), csv("gpt-6-2"), WP_MATCH_STARTS_WITH, 1, &m.raw, &err) == WP_ERR_AMBIGUOUS_MATCH);
        wp_error_reset(&err);
    }
    {
        OwnedStr m;
        assert(wp_models_search(sv(catalog), csv("GPT-6.2 Auto"), WP_MATCH_EXACT, 1, &m.raw, &err) == WP_OK);
        auto doc = JsonDoc::parse(m.str(), nullptr);
        assert(doc && yyjson_arr_size(doc->root()) == 1);
    }
    {
        OwnedStr m;
        assert(wp_models_search(sv(catalog), csv("Thinking"), WP_MATCH_ENDS_WITH, 0, &m.raw, &err) == WP_OK);
        auto doc = JsonDoc::parse(m.str(), nullptr);
        assert(doc && yyjson_arr_size(doc->root()) == 2);
    }
    {
        OwnedStr sel;
        assert(wp_models_resolve_selection(
                   sv(catalog), csv("gpt-6-2-thinking"), csv(""), csv(""), &sel.raw, &err
               ) == WP_OK);
        auto doc = JsonDoc::parse(sel.str(), nullptr);
        assert(JsonDoc::as_str(doc->ptr("/model_id")) == "gpt-6-2-thinking");
        assert(JsonDoc::as_str(doc->ptr("/effort_id")) == "extended");
        assert(JsonDoc::as_bool(doc->ptr("/from_catalog")) == true);
    }
    {
        std::string fallback = R"json([
            {"id": "claude-haiku-5-5", "title": "Claude Haiku 5.5", "thinking_efforts": [
                {"id": "low", "title": "Low", "rank": 0}
            ]}
        ])json";
        OwnedStr sel;
        assert(wp_models_resolve_selection(
                   csv("{}"), csv("claude-haiku-5-5"), csv(""), sv(fallback), &sel.raw, &err
               ) == WP_OK);
        auto doc = JsonDoc::parse(sel.str(), nullptr);
        assert(JsonDoc::as_str(doc->ptr("/model_id")) == "claude-haiku-5-5");
        assert(JsonDoc::as_str(doc->ptr("/effort_id")) == "low");
        assert(JsonDoc::as_bool(doc->ptr("/from_catalog")) == false);
    }
    wp_error_reset(&err);
}

void test_store_memory_and_file() {
    wp_error_t err{};
    wp_error_init(&err);

    wp_runtime_t *rt = nullptr;
    assert(wp_runtime_create(nullptr, &rt, &err) == WP_OK);

    // 1. Memory store
    {
        wp_store_t *st = nullptr;
        assert(wp_store_create_memory(rt, &st, &err) == WP_OK);
        assert(wp_store_save(st, csv("acc-b"), csv(R"({"provider":"grok"})"), &err) == WP_OK);
        assert(wp_store_save(st, csv("acc-a"), csv(R"({"provider":"claude"})"), &err) == WP_OK);
        OwnedStr keys;
        assert(wp_store_list_keys(st, &keys.raw, &err) == WP_OK);
        assert(keys.str() == R"(["acc-a","acc-b"])");

        OwnedStr loaded;
        assert(wp_store_load(st, csv("acc-a"), &loaded.raw, &err) == WP_OK);
        assert(loaded.str().find("claude") != std::string::npos);

        assert(wp_store_delete(st, csv("acc-a"), &err) == WP_OK);
        OwnedStr missing;
        assert(wp_store_load(st, csv("acc-a"), &missing.raw, &err) == WP_ERR_REMOTE_NOT_FOUND);
        wp_error_reset(&err);
        wp_store_destroy(st);
    }

    // 2. File store: persistence, atomic 0600, symlink rejection, concurrent saves
    auto tmp_dir = std::filesystem::temp_directory_path() /
                   ("wp_store_test_" + std::to_string(static_cast<unsigned long>(::getpid())));
    std::filesystem::remove_all(tmp_dir);
    std::filesystem::create_directories(tmp_dir);
    auto store_path = tmp_dir / "creds.json";
    std::string store_path_s = store_path.string();

    {
        wp_store_t *st = nullptr;
        assert(wp_store_create_file(rt, sv(store_path_s), &st, &err) == WP_OK);

        std::vector<std::thread> threads;
        for (int t = 0; t < 4; ++t) {
            threads.emplace_back([&, t]() {
                wp_error_t terr{};
                wp_error_init(&terr);
                for (int i = 0; i < 5; ++i) {
                    std::string k = "k-" + std::to_string(t) + "-" + std::to_string(i);
                    std::string p = R"({"idx":)" + std::to_string(i) + "}";
                    assert(wp_store_save(st, sv(k), sv(p), &terr) == WP_OK);
                }
                wp_error_reset(&terr);
            });
        }
        for (auto &th : threads) th.join();

        OwnedStr keys;
        assert(wp_store_list_keys(st, &keys.raw, &err) == WP_OK);
        auto doc = JsonDoc::parse(keys.str(), nullptr);
        assert(doc && yyjson_arr_size(doc->root()) == 20);
        wp_store_destroy(st);

        // Reload with a second handle
        wp_store_t *st2 = nullptr;
        assert(wp_store_create_file(rt, sv(store_path_s), &st2, &err) == WP_OK);
        OwnedStr val;
        assert(wp_store_load(st2, csv("k-2-3"), &val.raw, &err) == WP_OK);
        assert(val.str() == R"({"idx":3})");
        wp_store_destroy(st2);

#if !defined(_WIN32)
        struct stat sb{};
        assert(::stat(store_path_s.c_str(), &sb) == 0);
        assert((sb.st_mode & 0777) == 0600);

        auto link_path = tmp_dir / "link.json";
        std::filesystem::create_symlink(store_path, link_path);
        std::string link_s = link_path.string();
        wp_store_t *st_link = nullptr;
        assert(wp_store_create_file(rt, sv(link_s), &st_link, &err) == WP_ERR_CONFIGURATION);
        assert(st_link == nullptr);
        wp_error_reset(&err);
#endif
    }

    std::filesystem::remove_all(tmp_dir);
    wp_runtime_destroy(rt);
    wp_error_reset(&err);
}

void test_pager_and_aggregation() {
    wp_error_t err{};
    wp_error_init(&err);

    // 1. wp_query_items_json
    std::string items = R"([
        {"id":"c-1","title":"Report Alpha"},
        {"id":"c-2","title":"Report Beta"},
        {"id":"c-3","title":"Draft"}
    ])";
    {
        OwnedStr q;
        assert(wp_query_items_json(sv(items), csv("Report"), WP_MATCH_STARTS_WITH, 0, 10, &q.raw, &err) == WP_OK);
        auto doc = JsonDoc::parse(q.str(), nullptr);
        assert(doc && yyjson_arr_size(doc->root()) == 2);
    }
    {
        OwnedStr q;
        assert(wp_query_items_json(sv(items), csv("Report"), WP_MATCH_STARTS_WITH, 1, 10, &q.raw, &err) == WP_ERR_AMBIGUOUS_MATCH);
        wp_error_reset(&err);
    }

    // 2. wp_chats_list_all_with_projects using custom transport vtable (no sockets required)
    struct MockState {
        bool repeat_cursor = false;
    } mstate;

    wp_transport_vtable_t vtable{};
    vtable.struct_size = sizeof(vtable);
    vtable.ctx = &mstate;
    vtable.request_buffered = [](
        void *ctx,
        const wp_http_request_t *req,
        wp_http_response_t *out_resp,
        wp_error_t *
    ) -> wp_status_t {
        auto *st = static_cast<MockState *>(ctx);
        std::string url(req->url.data, req->url.len);
        std::string body = "{}";
        if (url.find("/api/auth/session") != std::string::npos) {
            body = R"({"accessToken":"tok-pager"})";
        } else if (url.find("/backend-api/conversations") != std::string::npos) {
            if (url.find("offset=0") != std::string::npos) {
                body = st->repeat_cursor
                           ? R"({"items":[{"id":"c-1","title":"One"}],"cursor":"loop"})"
                           : R"({"items":[{"id":"c-1","title":"One"},{"id":"c-2","title":"Two"}],"cursor":"p2"})";
            } else if (url.find("offset=loop") != std::string::npos) {
                body = R"({"items":[{"id":"c-99","title":"Loop"}],"cursor":"loop"})";
            } else {
                body = R"({"items":[{"id":"c-3","title":"Three"}]})";
            }
        } else if (url.find("/backend-api/gizmos/snorlax/sidebar") != std::string::npos) {
            body = R"({"items":[{"gizmo":{"gizmo":{"id":"proj-1","display":{"name":"Alpha"}}}}]})";
        } else if (url.find("/backend-api/gizmos/proj-1/conversations") != std::string::npos) {
            body = R"({"items":[{"id":"c-2","title":"Two"},{"id":"c-4","title":"Four"}]})";
        }
        out_resp->status_code = 200;
        out_resp->body.len = body.size();
        out_resp->body.data = static_cast<uint8_t *>(std::malloc(body.size()));
        std::memcpy(out_resp->body.data, body.data(), body.size());
        return WP_OK;
    };

    wp_runtime_t *rt = nullptr;
    assert(wp_runtime_create(nullptr, &rt, &err) == WP_OK);

    wp_kv_t ck{
        wp_str_view_t{"__Secure-next-auth.session-token", 32},
        wp_str_view_t{"test-sess", 9},
    };
    wp_account_options_t aopts{};
    wp_account_options_init(&aopts);
    aopts.provider = WP_PROVIDER_CHATGPT;
    aopts.cookies = {&ck, 1};
    wp_account_t *acc = nullptr;
    assert(wp_account_create(rt, &aopts, &acc, &err) == WP_OK);

    wp_client_options_t copts{};
    wp_client_options_init(&copts);
    copts.custom_transport = &vtable;
    wp_client_t *cli = nullptr;
    assert(wp_client_create(rt, acc, &copts, &cli, &err) == WP_OK);
    assert(wp_client_open(cli, &err) == WP_OK);

    {
        OwnedStr agg;
        assert(wp_chats_list_all_with_projects(cli, 10, 5, 2, 20, nullptr, &agg.raw, &err) == WP_OK);
        auto doc = JsonDoc::parse(agg.str(), nullptr);
        assert(doc && yyjson_arr_size(doc->root()) == 4);
        assert(JsonDoc::as_str(yyjson_obj_get(yyjson_arr_get(doc->root(), 0), "id")) == "c-1");
        yyjson_val *c2 = yyjson_arr_get(doc->root(), 1);
        assert(JsonDoc::as_str(yyjson_obj_get(c2, "id")) == "c-2");
        assert(JsonDoc::as_str(yyjson_obj_get(c2, "project_id")) == "proj-1");
        yyjson_val *c4 = yyjson_arr_get(doc->root(), 3);
        assert(JsonDoc::as_str(yyjson_obj_get(c4, "id")) == "c-4");
        assert(JsonDoc::as_str(yyjson_obj_get(c4, "project_id")) == "proj-1");
    }

    // Cycle detection
    mstate.repeat_cursor = true;
    {
        OwnedStr agg;
        assert(wp_chats_list_all_with_projects(cli, 10, 0, 1, 20, nullptr, &agg.raw, &err) == WP_ERR_INVALID_STATE);
        wp_error_reset(&err);
    }

    // Cancellation
    wp_cancel_token_t *cancel = nullptr;
    assert(wp_cancel_token_create(nullptr, &cancel, &err) == WP_OK);
    wp_cancel_token_cancel(cancel);
    {
        OwnedStr agg;
        assert(wp_chats_list_all_with_projects(cli, 10, 0, 1, 20, cancel, &agg.raw, &err) == WP_ERR_CANCELLED);
        wp_error_reset(&err);
    }
    wp_cancel_token_destroy(cancel);

    assert(wp_client_close(cli, &err) == WP_OK);
    wp_client_destroy(cli);
    wp_account_destroy(acc);
    wp_runtime_destroy(rt);
    wp_error_reset(&err);
}

void test_audio_inspect() {
    wp_error_t err{};
    wp_error_init(&err);

    std::filesystem::path wav_path =
        std::filesystem::path(WP_FIXTURES_DIR) / "audio" / "sample_en.wav";
    std::ifstream in(wav_path, std::ios::binary);
    assert(in.good());
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    assert(!bytes.empty());

    OwnedStr info;
    assert(wp_audio_inspect(
               bytes.data(), bytes.size(), csv("sample_en.wav"), WP_AUDIO_UNKNOWN, 0, 0, &info.raw, &err
           ) == WP_OK);
    auto doc = JsonDoc::parse(info.str(), nullptr);
    assert(doc);
    assert(JsonDoc::as_str(doc->ptr("/format")) == "wav");
    assert(JsonDoc::as_i64(doc->ptr("/sample_rate_hz")).value_or(0) > 0);
    assert(JsonDoc::as_i64(doc->ptr("/channels")).value_or(0) >= 1);

    // Invalid empty input
    OwnedStr bad;
    assert(wp_audio_inspect(nullptr, 0, csv(""), WP_AUDIO_UNKNOWN, 0, 0, &bad.raw, &err) == WP_ERR_AUDIO_VALIDATION);
    wp_error_reset(&err);
}

}  // namespace

int main() {
    test_markdown_and_details();
    test_models_resolver();
    test_store_memory_and_file();
    test_pager_and_aggregation();
    test_audio_inspect();
    std::cout << "All C/C++ Phase 1 core engine tests passed." << std::endl;
    return 0;
}
