#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cassert>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <functional>
#include <future>
#include <iostream>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "webaiprovider/webaiprovider.hpp"

namespace {

std::string read_fixture(const std::string &rel) {
    std::string full = std::string(WP_FIXTURES_DIR) + "/" + rel;
    std::ifstream in(full, std::ios::binary);
    assert(in.is_open());
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

std::string ascii_lower(std::string_view sv) {
    std::string out(sv);
    for (char &ch : out) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return out;
}

std::string make_batchexecute_response(const std::string &rpc_id, const std::string &inner_json) {
    auto json_escape = [](const std::string &s) {
        std::string out;
        out.reserve(s.size() + 16);
        for (char c : s) {
            if (c == '\\') out += "\\\\";
            else if (c == '"') out += "\\\"";
            else if (c == '\n') out += "\\n";
            else out.push_back(c);
        }
        return out;
    };
    return ")]}'\n\n[[\"wrb.fr\",\"" + rpc_id + "\",\"" + json_escape(inner_json) + "\"]]\n";
}

struct MockRequest {
    std::string method;
    std::string path;
    std::map<std::string, std::string> headers;
    std::string body;
};

struct MockResponse {
    int status = 200;
    std::string content_type = "application/json";
    std::string body;
};

class LoopbackServer {
public:
    using Handler = std::function<MockResponse(const MockRequest &)>;

    explicit LoopbackServer(Handler handler) : handler_(std::move(handler)) {
        listen_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
        assert(listen_fd_ >= 0);

        int yes = 1;
        ::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        assert(::bind(listen_fd_, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) == 0);
        assert(::listen(listen_fd_, 32) == 0);

        socklen_t len = sizeof(addr);
        assert(::getsockname(listen_fd_, reinterpret_cast<sockaddr *>(&addr), &len) == 0);
        port_ = ntohs(addr.sin_port);

        worker_ = std::thread([this]() { serve_loop(); });
    }

    ~LoopbackServer() {
        stop_ = true;
        // Wake up accept() by connecting to localhost
        int wake = ::socket(AF_INET, SOCK_STREAM, 0);
        if (wake >= 0) {
            sockaddr_in addr{};
            addr.sin_family = AF_INET;
            addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            addr.sin_port = htons(port_);
            ::connect(wake, reinterpret_cast<sockaddr *>(&addr), sizeof(addr));
            ::close(wake);
        }
        if (worker_.joinable()) worker_.join();
        if (listen_fd_ >= 0) ::close(listen_fd_);
    }

    [[nodiscard]] std::string base_url() const {
        return "http://127.0.0.1:" + std::to_string(port_);
    }

private:
    void serve_loop() {
        while (!stop_) {
            sockaddr_in peer{};
            socklen_t plen = sizeof(peer);
            int fd = ::accept(listen_fd_, reinterpret_cast<sockaddr *>(&peer), &plen);
            if (fd < 0) continue;
            if (stop_) {
                ::close(fd);
                break;
            }
            handle_conn(fd);
            ::close(fd);
        }
    }

    static bool read_all_request(int fd, MockRequest &out) {
        std::string buf;
        char tmp[4096];
        size_t hdr_end = std::string::npos;
        while ((hdr_end = buf.find("\r\n\r\n")) == std::string::npos) {
            ssize_t n = ::recv(fd, tmp, sizeof(tmp), 0);
            if (n <= 0) return false;
            buf.append(tmp, static_cast<size_t>(n));
            if (buf.size() > 1048576) return false;
        }
        size_t line_end = buf.find("\r\n");
        std::string req_line = buf.substr(0, line_end);
        size_t sp1 = req_line.find(' ');
        size_t sp2 = sp1 == std::string::npos ? std::string::npos : req_line.find(' ', sp1 + 1);
        if (sp1 == std::string::npos || sp2 == std::string::npos) return false;
        out.method = req_line.substr(0, sp1);
        out.path = req_line.substr(sp1 + 1, sp2 - sp1 - 1);

        size_t content_len = 0;
        size_t pos = line_end + 2;
        while (pos < hdr_end) {
            size_t eol = buf.find("\r\n", pos);
            if (eol == std::string::npos || eol > hdr_end) eol = hdr_end;
            std::string line = buf.substr(pos, eol - pos);
            pos = eol + 2;
            size_t colon = line.find(':');
            if (colon == std::string::npos) continue;
            std::string k = ascii_lower(line.substr(0, colon));
            std::string v = line.substr(colon + 1);
            size_t first = v.find_first_not_of(" \t");
            v = first == std::string::npos ? std::string() : v.substr(first);
            out.headers[k] = v;
            if (k == "content-length") {
                content_len = static_cast<size_t>(std::stoul(v));
            }
        }
        size_t body_start = hdr_end + 4;
        while (buf.size() - body_start < content_len) {
            ssize_t n = ::recv(fd, tmp, sizeof(tmp), 0);
            if (n <= 0) break;
            buf.append(tmp, static_cast<size_t>(n));
        }
        if (buf.size() >= body_start + content_len) {
            out.body = buf.substr(body_start, content_len);
        } else {
            out.body = buf.substr(body_start);
        }
        return true;
    }

    void handle_conn(int fd) {
        MockRequest req;
        if (!read_all_request(fd, req)) return;
        MockResponse resp = handler_(req);

        std::string raw = "HTTP/1.1 " + std::to_string(resp.status) + " OK\r\n" +
                          "Content-Type: " + resp.content_type + "\r\n" +
                          "Content-Length: " + std::to_string(resp.body.size()) + "\r\n" +
                          "Connection: close\r\n\r\n" + resp.body;
        size_t sent = 0;
        while (sent < raw.size()) {
            ssize_t n = ::send(fd, raw.data() + sent, raw.size() - sent, MSG_NOSIGNAL);
            if (n <= 0) break;
            sent += static_cast<size_t>(n);
        }
    }

    Handler handler_;
    int listen_fd_ = -1;
    uint16_t port_ = 0;
    std::atomic<bool> stop_{false};
    std::thread worker_;
};

wp_client_options_t make_loopback_opts(const std::string &origin) {
    wp_client_options_t opts{};
    wp_client_options_init(&opts);
    opts.transport.allow_private_ips = 1;
    opts.transport.verify_tls = 0;
    opts.origin_override = wp_str_view_t{origin.data(), origin.size()};
    return opts;
}

void test_chatgpt_provider(const wp::Runtime &rt) {
    const std::string sse_fixture = read_fixture("providers/chatgpt_stream.sse");
    std::atomic<int> models_hits{0};
    std::atomic<bool> use_selector_config{false};
    std::mutex mode_mu;
    std::string stream_mode = "normal";

    LoopbackServer srv([&](const MockRequest &req) -> MockResponse {
        if (req.method == "GET" && req.path == "/api/auth/session") {
            return {200, "application/json", R"({"accessToken":"tok-gpt"})"};
        }
        if (req.method == "GET" && req.path == "/backend-api/models") {
            if (++models_hits == 3) return {429, "application/json", "{}"};
            assert(req.headers.count("authorization") &&
                   req.headers.at("authorization") == "Bearer tok-gpt");
            return {200, "application/json", R"({"models":[{"slug":"gpt-5","title":"GPT-5"}]})"};
        }
        if (req.method == "GET" && req.path.starts_with("/backend-api/conversations")) {
            return {200, "application/json", R"({"items":[{"id":"gpt-c1","title":"Chat 1"}]})"};
        }
        if (req.method == "GET" && req.path == "/backend-api/conversation/gpt-c1") {
            return {200, "application/json", R"({"conversation_id":"gpt-c1","title":"Chat 1"})"};
        }
        if (req.method == "PATCH" && req.path == "/backend-api/conversation/gpt-c1") {
            return {200, "application/json", R"({"success":true})"};
        }
        if (req.method == "DELETE" && req.path == "/backend-api/conversation/gpt-c1") {
            return {200, "application/json", R"({"success":true})"};
        }
        if (req.method == "GET" && req.path.starts_with("/backend-api/gizmos/snorlax/sidebar")) {
            return {200, "application/json", R"({"items":[{"gizmo":{"gizmo":{"id":"proj-1","display":{"name":"Workspace"},"memory_scope":"project_only"}}}]})"};
        }
        if (req.method == "POST" && req.path == "/backend-api/projects") {
            if (req.body.find("\"name\":\"Private Project\"") != std::string::npos) {
                assert(req.body.find("\"memory_scope\":\"project_only\"") != std::string::npos);
                return {200, "application/json", R"({"resource":{"id":"proj-priv","name":"Private Project"}})"};
            }
            assert(req.body.find("\"memory_scope\":\"global\"") != std::string::npos);
            return {200, "application/json", R"({"resource":{"id":"proj-new","name":"Created Project"}})"};
        }
        if (req.method == "GET" && req.path == "/backend-api/gizmos/proj-new") {
            return {200, "application/json", R"({"id":"proj-new","name":"Created Project"})"};
        }
        if (req.method == "PATCH" && req.path == "/backend-api/projects/proj-new") {
            return {200, "application/json", R"({"id":"proj-new","name":"Updated Project"})"};
        }
        if (req.method == "DELETE" && req.path == "/backend-api/gizmos/proj-new") {
            return {204, "application/json", ""};
        }
        if (req.method == "GET" && req.path == "/backend-api/gizmos/proj-new/files") {
            return {200, "application/json", R"({"files":[{"id":"att-1","name":"notes.txt"}]})"};
        }
        if (req.method == "POST" && req.path == "/backend-api/projects/proj-new/files") {
            return {200, "application/json", R"({"id":"att-1","name":"notes.txt"})"};
        }
        if (req.method == "DELETE" && req.path == "/backend-api/projects/proj-new/files/att-1") {
            return {204, "application/json", ""};
        }
        if (req.method == "GET" && req.path == "/backend-api/files/res-1/download") {
            return {200, "text/plain", "downloaded-payload"};
        }
        if (req.method == "POST" && req.path == "/backend-api/sentinel/chat-requirements/prepare") {
            return {
                200,
                "application/json",
                R"({"prepare_token":"prep-gpt-1","proofofwork":{"required":true,"seed":"0.5","difficulty":"0"},"turnstile":{"required":false}})"
            };
        }
        if (req.method == "POST" && req.path == "/backend-api/files") {
            std::string host = req.headers.count("host") ? req.headers.at("host") : "127.0.0.1";
            return {
                200,
                "application/json",
                std::string(R"({"file_id":"f-att-1","upload_url":"http://)") + host +
                    R"(/upload-blob"})"
            };
        }
        if (req.method == "PUT" && req.path == "/upload-blob") {
            return {201, "text/plain", ""};
        }
        if (req.method == "POST" && req.path == "/backend-api/files/f-att-1/uploaded") {
            return {200, "application/json", R"({"status":"success"})"};
        }
        if (req.method == "GET" && req.path.starts_with("/backend-api/gizmos/proj-1/conversations")) {
            assert(req.path.find("limit=100") == std::string::npos);
            return {200, "application/json", R"({"items":[{"id":"gpt-c1","title":"Proj Chat"}]})"};
        }
        if (req.method == "POST" && req.path == "/backend-api/ecosystem/call_mcp") {
            if (req.body.find("start_task") != std::string::npos) {
                return {200, "application/json", R"({"status":"running"})"};
            }
            return {200, "application/json", R"({"_meta":{"deep_research_widget_messages":[]}})"};
        }
        if (req.method == "POST" && req.path == "/backend-api/f/conversation") {
            assert(req.headers.count("authorization") &&
                   req.headers.at("authorization") == "Bearer tok-gpt");
            assert(req.headers.count("oai-device-id") && !req.headers.at("oai-device-id").empty());
            assert(req.headers.count("openai-sentinel-chat-requirements-prepare-token") &&
                   req.headers.at("openai-sentinel-chat-requirements-prepare-token") == "prep-gpt-1");
            assert(req.headers.count("openai-sentinel-proof-token") &&
                   req.headers.at("openai-sentinel-proof-token").starts_with("gAAAAAB"));
            std::lock_guard<std::mutex> lk(mode_mu);
            if (stream_mode == "edit") {
                assert(req.body.find("\"parent_message_id\":\"msg-u1\"") != std::string::npos);
                assert(req.body.find("Edited prompt") != std::string::npos);
                return {200, "text/event-stream", sse_fixture};
            }
            if (stream_mode == "retry") {
                assert(req.body.find("\"action\":\"variant\"") != std::string::npos);
                assert(req.body.find("\"parent_message_id\":\"msg-a1\"") != std::string::npos);
                return {200, "text/event-stream", sse_fixture};
            }
            if (stream_mode == "web_search") {
                assert(req.body.find("\"system_hints\"") != std::string::npos);
                assert(req.body.find("\"search\"") != std::string::npos);
                return {200, "text/event-stream", sse_fixture};
            }
            if (stream_mode == "context_limit") {
                return {
                    200,
                    "text/event-stream",
                    "data: {\"error\":{\"code\":\"context_length_exceeded\",\"message\":\"Maximum context length exceeded\"}}\n\ndata: [DONE]\n\n"
                };
            }
            if (stream_mode == "prompt_too_long") {
                return {
                    200,
                    "text/event-stream",
                    "data: {\"error\":{\"code\":\"message_length_exceeds_limit\",\"message\":\"The message you submitted was too long.\"}}\n\ndata: [DONE]\n\n"
                };
            }
            if (stream_mode == "rate_limit") {
                return {
                    200,
                    "text/event-stream",
                    "data: {\"error\":{\"code\":\"rate_limit\",\"message\":\"Rate limit reached\"}}\n\ndata: [DONE]\n\n"
                };
            }
            return {200, "text/event-stream", sse_fixture};
        }
        return {404, "application/json", R"({"error":"not found"})"};
    });

    auto acc = wp::Account::from_cookies(
                   rt,
                   WP_PROVIDER_CHATGPT,
                   {{"__Secure-next-auth.session-token", "sess-gpt"}, {"oai-did", "dev-gpt-1"}}
    )
                   .value();
    std::string origin = srv.base_url();
    wp_client_options_t opts = make_loopback_opts(origin);
    auto cli = wp::ChatGPTWebAIProvider::create(rt, acc, &opts).value();
    std::vector<std::string> observed_events;
    auto sub = cli.events().subscribe([&](const wp::EventEnvelope &env) {
        observed_events.push_back(env.event);
    });
    assert(cli.has_capability(WP_CAP_CHAT));
    assert(cli.has_capability(WP_CAP_CHAT_BRANCH));
    assert(cli.has_capability(WP_CAP_WEB_SEARCH));
    assert(cli.has_capability(WP_CAP_IMAGE_GENERATION));
    assert(cli.has_capability(WP_CAP_DEEP_RESEARCH));
    assert(cli.has_capability(WP_CAP_TRANSCRIBE));
    assert(cli.open().has_value());

    // Cache + SingleFlight + ModelCatalog queries
    auto m1 = cli.models().list_json(false).value();
    assert(m1.find("gpt-5") != std::string::npos);
    assert(models_hits.load() == 1);
    auto m2 = cli.models().list_json(false).value();
    assert(m2 == m1);
    assert(models_hits.load() == 1);
    auto mlist = cli.models().list(false).value();
    assert(!mlist.empty() && mlist[0].id == "gpt-5");
    assert(cli.models().find("gpt-5").value().has_value());
    assert(cli.models().resolve(wp::ChatGPTModels::GPT_6_2_THINKING).value().model_id == "gpt-6-2-thinking");
    auto m3 = cli.models().list_json(true).value();
    assert(models_hits.load() == 2);
    auto failed = cli.models().list_json(true);
    assert(!failed.has_value() && failed.error().status == WP_ERR_RATE_LIMITED);
    assert(failed.error().http_status == 429 && failed.error().message_submitted == WP_TRISTATE_FALSE);
    assert(cli.models().list_json(false).value() == m3 && models_hits.load() == 3);

    // CRUD + Branch + Projects (including memory_share=false) + Audio Limits + list_with_projects
    assert(cli.chats().list_page().value().raw_json.find("gpt-c1") != std::string::npos);
    assert(cli.chats().find("Chat 1").value().has_value());
    auto with_proj = cli.chats().list_with_projects().value();
    assert(!with_proj.empty());
    assert(cli.chats().get("gpt-c1").value().title() == "Chat 1");
    assert(cli.chats().rename("gpt-c1", "Renamed").has_value());
    assert(cli.chats().remove("gpt-c1").has_value());
    assert(cli.chats().branch("gpt-c1", "msg-99").value().raw_json().find("msg-99") != std::string::npos);
    const std::string proj_page_raw = cli.projects().list_page().value().raw_json;
    assert(proj_page_raw.find("\"id\":\"proj-1\"") != std::string::npos);
    assert(proj_page_raw.find("\"name\":\"Workspace\"") != std::string::npos);
    assert(proj_page_raw.find("\"memory_scope\":\"project_only\"") != std::string::npos);
    assert(cli.projects().create("Created Project", "Be concise").value().id() == "proj-new");
    assert(cli.projects().create("Private Project", "Secret", false).value().id() == "proj-priv");
    assert(cli.projects().get("proj-new").value().name() == "Created Project");
    assert(cli.projects().update("proj-new", "Updated Project").value().name() == "Updated Project");
    assert(cli.chats().move_to_project("gpt-c1", "proj-new").has_value());
    const std::string att_data = "hello-attachment";
    assert(
        cli.projects()
            .upload_attachment(
                "proj-new",
                "notes.txt",
                "text/plain",
                std::span<const std::uint8_t>(
                    reinterpret_cast<const std::uint8_t *>(att_data.data()), att_data.size()
                )
            )
            .value()
            .find("att-1") != std::string::npos
    );
    assert(cli.projects().list_attachments("proj-new").value().find("notes.txt") != std::string::npos);
    assert(cli.projects().delete_attachment("proj-new", "att-1").has_value());
    assert(cli.projects().remove("proj-new").has_value());
    auto dl = cli.chats().download_resource("gpt-c1", "/backend-api/files/res-1/download");
    assert(dl.has_value());
    assert(std::string(dl.value().bytes.begin(), dl.value().bytes.end()) == "downloaded-payload");
    assert(dl.value().mime_type.find("text/plain") != std::string::npos);
    auto audio_lim = cli.audio().limits().value();
    assert(audio_lim.default_sample_rate == 16000);
    assert(cli.audio().limits_json().value().find("16000") != std::string::npos);
    assert(cli.audio().limits_json().value().find("\"limit_kinds\"") != std::string::npos);
    assert(cli.verify_account().value().find("tok-gpt") != std::string::npos);
    assert(cli.chats().prepare("gpt-c1").value().find("gpt-c1") != std::string::npos);
    assert(cli.projects().list_chats("proj-1", 100).value().find("Proj Chat") != std::string::npos);
    assert(cli.projects().options().value().find("instructions") != std::string::npos);

    // Typed blocking ask() via OperationEngine
    auto ask_resp = cli.ask("Hello ChatGPT via ask", {}, "gpt-5").value();
    assert(ask_resp.done);
    assert(ask_resp.thinking == "Let me inspect the query.");
    assert(ask_resp.text == "Hello native world!");
    assert(!ask_resp.parts.empty());
    assert(!ask_resp.sources.empty());

    // Research start / approve / poll
    auto rstart = cli.research().start("Deep topic").value();
    assert(rstart.find("waiting_for_approval") != std::string::npos);
    assert(cli.research().approve("dr-1", "gpt-c1").value().find("running") != std::string::npos);
    assert(cli.research().poll("dr-1", "gpt-c1").value().find("deep_research_widget_messages") != std::string::npos);

    // Attachment + project_id + image tool via send_with_options
    {
        const std::string inline_bytes = "hello-inline";
        wp::AttachmentInput att;
        att.name = "hello.txt";
        att.mime_type = "text/plain";
        att.data.assign(
            reinterpret_cast<const std::uint8_t *>(inline_bytes.data()),
            reinterpret_cast<const std::uint8_t *>(inline_bytes.data()) + inline_bytes.size()
        );

        wp::SendOptions sopts;
        sopts.prompt = "Draw diagram";
        sopts.with_tool(wp::ImageGenerationTool{});
        sopts.project_id = "proj-1";
        sopts.attachments.push_back(std::move(att));
        assert(cli.chats().send_with_options(sopts, [](const wp::StreamEvent &) { return true; }).has_value());
    }

    // Stream replay
    std::string thinking;
    std::string output;
    bool got_tool = false;
    bool got_source = false;
    bool got_complete = false;
    wp_timing_snapshot_t timing{};
    auto sres = cli.chats().send_stream(
        "Hello GPT",
        [&](const wp::StreamEvent &ev) {
            if (ev.kind == WP_EVENT_THINKING_DELTA) thinking += ev.text;
            else if (ev.kind == WP_EVENT_OUTPUT_DELTA) output += ev.text;
            else if (ev.kind == WP_EVENT_TOOL_EVENT) got_tool = true;
            else if (ev.kind == WP_EVENT_SOURCE_DISCOVERED) got_source = true;
            else if (ev.kind == WP_EVENT_STATUS_TERMINAL && ev.operation_state == WP_OP_COMPLETED) {
                got_complete = true;
            }
            return true;
        },
        {},
        "gpt-5",
        {},
        WP_TOOL_NONE,
        false,
        nullptr,
        &timing
    );
    assert(sres.has_value());
    assert(thinking == "Let me inspect the query.");
    assert(output == "Hello native world!");
    assert(got_tool && got_source && got_complete);
    assert(timing.total_ms >= 0.0);

    // Web search tool payload verification
    {
        std::lock_guard<std::mutex> lk(mode_mu);
        stream_mode = "web_search";
    }
    std::string ws_out;
    auto ws_res = cli.chats().send_stream(
        "Search query",
        [&](const wp::StreamEvent &ev) {
            if (ev.kind == WP_EVENT_OUTPUT_DELTA) ws_out += ev.text;
            return true;
        },
        {},
        "gpt-5",
        {},
        WP_TOOL_WEB_SEARCH
    );
    assert(ws_res.has_value());
    assert(ws_out == "Hello native world!");

    // Edit & Retry message actions
    {
        std::lock_guard<std::mutex> lk(mode_mu);
        stream_mode = "edit";
    }
    std::string edit_out;
    assert(cli.chats()
               .edit_stream("gpt-c1", "msg-u1", "Edited prompt", [&](const wp::StreamEvent &ev) {
                   if (ev.kind == WP_EVENT_OUTPUT_DELTA) edit_out += ev.text;
                   return true;
               })
               .has_value());
    assert(edit_out == "Hello native world!");

    {
        std::lock_guard<std::mutex> lk(mode_mu);
        stream_mode = "retry";
    }
    std::string retry_out;
    assert(cli.chats()
               .retry_stream("gpt-c1", "msg-a1", [&](const wp::StreamEvent &ev) {
                   if (ev.kind == WP_EVENT_OUTPUT_DELTA) retry_out += ev.text;
                   return true;
               })
               .has_value());
    assert(retry_out == "Hello native world!");

    // Error classification checks
    {
        std::lock_guard<std::mutex> lk(mode_mu);
        stream_mode = "context_limit";
    }
    auto e_ctx = cli.chats().send_stream("Context overflow", [](const wp::StreamEvent &) { return true; });
    assert(!e_ctx.has_value());
    assert(e_ctx.error().status == WP_ERR_CHAT_RATE_LIMIT);

    {
        std::lock_guard<std::mutex> lk(mode_mu);
        stream_mode = "prompt_too_long";
    }
    auto e_ptl = cli.chats().send_stream("Long prompt", [](const wp::StreamEvent &) { return true; });
    assert(!e_ptl.has_value());
    assert(e_ptl.error().status == WP_ERR_PROMPT_TOO_LONG);

    auto e_crl = cli.chats().send_stream(
        "Long msg on existing chat", [](const wp::StreamEvent &) { return true; }, "gpt-c1"
    );
    assert(!e_crl.has_value());
    assert(e_crl.error().status == WP_ERR_CHAT_RATE_LIMIT);

    {
        std::lock_guard<std::mutex> lk(mode_mu);
        stream_mode = "rate_limit";
    }
    auto e_rl = cli.chats().send_stream("Hit limit", [](const wp::StreamEvent &) { return true; });
    assert(!e_rl.has_value());
    assert(e_rl.error().status == WP_ERR_RATE_LIMITED);

    assert(cli.close().has_value());
    sub.unsubscribe();
    auto has_ev = [&](std::string_view ev) {
        return std::find(observed_events.begin(), observed_events.end(), ev) != observed_events.end();
    };
    assert(has_ev("provider.opened"));
    assert(has_ev("chat.renamed"));
    assert(has_ev("project.created"));
    assert(has_ev("response.completed"));
    assert(has_ev("provider.closed"));
}

void test_claude_provider(const wp::Runtime &rt) {
    const std::string sse_fixture = read_fixture("providers/claude_stream.sse");
    std::atomic<int> models_hits{0};
    std::atomic<bool> use_selector_config{false};
    std::mutex mode_mu;
    std::string stream_mode = "normal";
    const std::string org = "11111111-1111-1111-1111-111111111111";
    const std::string org_base = "/api/organizations/" + org;

    LoopbackServer srv([&](const MockRequest &req) -> MockResponse {
        if (req.method == "GET" && req.path == "/api/bootstrap") {
            return {
                200,
                "application/json",
                R"({"account":{"memberships":[{"organization":{"uuid":")" + org +
                    R"(","capabilities":["chat"]}}]}})"
            };
        }
        if (req.method == "GET" && req.path == org_base + "/model_selector/chat") {
            models_hits.fetch_add(1);
            if (use_selector_config.load()) {
                return {
                    200,
                    "application/json",
                    R"({"model_selector_config":[{"id":"chat","models":[{"id":"claude-disabled","name":"Disabled","disabled_reason":"plan"},{"id":"claude-inactive","name":"Inactive","inactive":true},{"id":"claude-sonnet-4-6","name":"Claude Sonnet 4.6","thinking":{"effort_options":[{"id":"low","name":"Low"},{"id":"high","name":"High","recommended":true}],"mode_options":[{"id":"auto","name":"Auto"},{"id":"off","name":"Off"}]}}]}],"model_selector_state":[{"id":"chat","model":"claude-sonnet-4-6"}]})"
                };
            }
            return {200, "application/json", R"({"models":[{"id":"claude-sonnet-4-6"}]})"};
        }
        if (req.method == "GET" && req.path.starts_with(org_base + "/chat_conversations")) {
            if (req.path.find("/chat_conversations/cl-c1") != std::string::npos) {
                return {200, "application/json", R"({"uuid":"cl-c1","name":"Claude Chat"})"};
            }
            return {200, "application/json", R"([{"uuid":"cl-c1","name":"Claude Chat"}])"};
        }
        if (req.method == "PUT" && req.path == org_base + "/chat_conversations/cl-c1") {
            return {200, "application/json", R"({"uuid":"cl-c1"})"};
        }
        if (req.method == "DELETE" && req.path == org_base + "/chat_conversations/cl-c1") {
            return {204, "application/json", ""};
        }
        if (req.method == "GET" && req.path == org_base + "/projects") {
            return {200, "application/json", R"([{"uuid":"cl-proj-1"}])"};
        }
        if (req.method == "POST" && req.path == org_base + "/chat_conversations") {
            return {
                200,
                "application/json",
                R"({"uuid":"cl-new-1","current_leaf_message_uuid":"leaf-0"})"
            };
        }
        if (req.method == "POST" && req.path.ends_with("/completion")) {
            std::lock_guard<std::mutex> lk(mode_mu);
            if (stream_mode == "rate_limit") {
                return {
                    200,
                    "text/event-stream",
                    "data: {\"type\":\"error\",\"error\":{\"type\":\"rate_limit_error\",\"message\":\"Rate limit exceeded\"}}\n\n"
                };
            }
            if (stream_mode == "prompt_too_long") {
                return {
                    200,
                    "text/event-stream",
                    "data: {\"type\":\"error\",\"error\":{\"type\":\"prompt_too_long\",\"message\":\"Prompt is too long\"}}\n\n"
                };
            }
            if (stream_mode == "chat_limit") {
                return {
                    200,
                    "text/event-stream",
                    "data: {\"type\":\"error\",\"error\":{\"message\":\"You have reached the length limit for this chat.\"}}\n\n"
                };
            }
            return {200, "text/event-stream", sse_fixture};
        }
        return {404, "application/json", R"({"error":"not found"})"};
    });

    auto acc = wp::Account::from_cookies(
                   rt, WP_PROVIDER_CLAUDE, {{"sessionKey", "sk-ant-sid01-test"}}
    )
                   .value();
    std::string origin = srv.base_url();
    wp_client_options_t opts = make_loopback_opts(origin);
    auto cli = wp::ClaudeWebAIProvider::create(rt, acc, &opts).value();
    assert(cli.has_capability(WP_CAP_WEB_SEARCH));
    assert(!cli.has_capability(WP_CAP_CHAT_BRANCH));
    assert(cli.open().has_value());

    assert(cli.models().list_json(false).value().find("claude-sonnet-4-6") != std::string::npos);
    assert(cli.models().list(false).has_value());
    assert(models_hits.load() == 1);

    use_selector_config.store(true);
    auto sel = cli.models().list_json(true).value();
    assert(sel.find("\"default_model\":\"claude-sonnet-4-6\"") != std::string::npos);
    assert(sel.find("\"id\":\"claude-sonnet-4-6\"") != std::string::npos);
    assert(sel.find("\"id\":\"low:auto\"") != std::string::npos);
    assert(sel.find("\"id\":\"high:auto\"") != std::string::npos);
    assert(sel.find("claude-disabled") == std::string::npos);
    assert(sel.find("claude-inactive") == std::string::npos);

    assert(cli.chats().list_page().value().raw_json.find("cl-c1") != std::string::npos);
    assert(cli.chats().get("cl-c1").value().raw_json().find("Claude Chat") != std::string::npos);
    assert(cli.chats().rename("cl-c1", "Updated Claude").has_value());
    assert(cli.chats().remove("cl-c1").has_value());
    assert(cli.projects().list_page().value().raw_json.find("cl-proj-1") != std::string::npos);
    assert(cli.audio().limits_json().value().find("claude") != std::string::npos);

    std::string thinking;
    std::string output;
    bool got_artifact = false;
    bool got_source = false;
    bool got_complete = false;
    auto sres = cli.chats().send_stream(
        "Hello Claude",
        [&](const wp::StreamEvent &ev) {
            if (ev.kind == WP_EVENT_THINKING_DELTA) thinking += ev.text;
            else if (ev.kind == WP_EVENT_OUTPUT_DELTA) output += ev.text;
            else if (ev.kind == WP_EVENT_ARTIFACT_DISCOVERED) got_artifact = true;
            else if (ev.kind == WP_EVENT_SOURCE_DISCOVERED) got_source = true;
            else if (ev.kind == WP_EVENT_STATUS_TERMINAL && ev.operation_state == WP_OP_COMPLETED) {
                got_complete = true;
            }
            return true;
        }
    );
    assert(sres.has_value());
    assert(thinking == "Checking details.");
    assert(output == "Hi from Claude!");
    assert(got_artifact && got_source && got_complete);

    {
        std::lock_guard<std::mutex> lk(mode_mu);
        stream_mode = "rate_limit";
    }
    auto e_rl = cli.chats().send_stream("Retry", [](const wp::StreamEvent &) { return true; }, "cl-c1");
    assert(!e_rl.has_value() && e_rl.error().status == WP_ERR_RATE_LIMITED);

    {
        std::lock_guard<std::mutex> lk(mode_mu);
        stream_mode = "prompt_too_long";
    }
    auto e_ptl = cli.chats().send_stream("Long", [](const wp::StreamEvent &) { return true; }, "cl-c1");
    assert(!e_ptl.has_value() && e_ptl.error().status == WP_ERR_PROMPT_TOO_LONG);

    {
        std::lock_guard<std::mutex> lk(mode_mu);
        stream_mode = "chat_limit";
    }
    auto e_crl = cli.chats().send_stream("Long chat", [](const wp::StreamEvent &) { return true; }, "cl-c1");
    assert(!e_crl.has_value() && e_crl.error().status == WP_ERR_CHAT_RATE_LIMIT);

    {
        auto gen_cli = wp::WebAIProvider<>::create(rt, acc, &opts).value();
        assert(gen_cli.open().has_value());
        auto e_br = gen_cli.chats().branch("cl-c1", "m-1");
        assert(!e_br.has_value() && e_br.error().status == WP_ERR_FEATURE_UNAVAILABLE);
        assert(gen_cli.close().has_value());
    }

    assert(cli.close().has_value());
}

void test_gemini_provider(const wp::Runtime &rt) {
    const std::string jspb_fixture = read_fixture("providers/gemini_stream.jspb");
    std::mutex mode_mu;
    std::string stream_mode = "normal";
    std::atomic<bool> fail_app_token{false};
    std::atomic<bool> enable_otaq7b{false};
    std::string last_selector_hdr;
    std::string last_stream_body;
    std::atomic<bool> rich_chat_history{false};

    LoopbackServer srv([&](const MockRequest &req) -> MockResponse {
        if (req.method == "GET" && req.path == "/app") {
            if (fail_app_token.load()) {
                return {200, "text/html", "<html>missing token</html>"};
            }
            return {
                200,
                "text/html",
                "<html>\"SNlM0e\":\"sn-tok\",\"cfb2h\":\"bl-1\",\"FdrFJe\":\"sid-1\"</html>"
            };
        }
        if (req.method == "POST" && req.path.find("/_/BardChatUi/data/batchexecute") == 0) {
            if (req.path.find("rpcids=MaZiqc") != std::string::npos) {
                return {200, "text/plain", make_batchexecute_response("MaZiqc", R"([[null,[["c1","Gem Chat"]]]])")};
            }
            if (req.path.find("rpcids=hNvQHb") != std::string::npos) {
                if (rich_chat_history.load()) {
                    return {
                        200,
                        "text/plain",
                        make_batchexecute_response(
                            "hNvQHb",
                            R"([[[["c1","r_2"],null,[["second q"]],[[["rc_2",["second a"]]]]],[["c1","r_1"],null,[["first q"]],[[["rc_1",["first a"]]]]]]])"
                        )
                    };
                }
                return {200, "text/plain", make_batchexecute_response("hNvQHb", R"([[["c1","r1"],"Hello"]])")};
            }
            if (req.path.find("rpcids=MUAZcd") != std::string::npos) {
                return {200, "text/plain", make_batchexecute_response("MUAZcd", R"([null,["c1","Renamed Gem"]])")};
            }
            if (req.path.find("rpcids=GzXR5e") != std::string::npos) {
                return {200, "text/plain", make_batchexecute_response("GzXR5e", R"([])")};
            }
            if (req.path.find("rpcids=CNgdBe") != std::string::npos) {
                return {200, "text/plain", make_batchexecute_response("CNgdBe", R"([["nb-1","Notebook"]])")};
            }
            if (req.path.find("rpcids=otAQ7b") != std::string::npos && enable_otaq7b.load()) {
                std::string ot_body(30, ' ');
                // Build exact minimal otAQ7b payload: [14]=null, [15]=rows, [16]=null, [17]=null, [24]=[null, configs]
                ot_body =
                    R"([null,null,null,null,null,null,null,null,null,null,null,null,null,null,null,)"
                    R"([["8c46e95b1a07cecc","Auto",null,null,null,null,null,null,null,1,null,null,null,null,null,null,null,6],)"
                    R"(["56fdd199312815e2","4 Helium",null,null,null,null,null,null,null,20,null,null,null,null,null,null,null,1]],)"
                    R"(null,null,null,null,null,null,null,null,)"
                    R"([null,[[["",6,false,null,"Auto"],null,1],[["",1,false,null,"4 Helium"],[[1,"Low"],[4,"Medium"],[2,"High"]],null]]]])";
                return {200, "text/plain", make_batchexecute_response("otAQ7b", ot_body)};
            }
        }
        if (req.method == "POST" &&
            req.path.find("/_/BardChatUi/data/assistant.lamda.BardFrontendService/StreamGenerate") == 0) {
            std::lock_guard<std::mutex> lk(mode_mu);
            last_stream_body = req.body;
            auto it_sel = req.headers.find("x-goog-ext-525001261-jspb");
            if (it_sel != req.headers.end()) last_selector_hdr = it_sel->second;
            if (stream_mode == "rate_limit_1037") {
                std::string rej = R"([["wrb.fr",null,null,null,null,[null,null,[[null,[1037]]]]]])";
                std::string body = ")]}'\n\n" + std::to_string(rej.size() + 1) + "\n" + rej + "\n";
                return {200, "text/plain", body};
            }
            if (stream_mode == "with_non_wrb") {
                std::string meta = R"([["e",1,null,null,2]])";
                std::string prefix = ")]}'\n\n" + std::to_string(meta.size() + 1) + "\n" + meta + "\n";
                std::string rest = jspb_fixture;
                if (rest.starts_with(")]}'")) {
                    size_t nl = rest.find('\n');
                    if (nl != std::string::npos) rest = rest.substr(nl + 1);
                }
                return {200, "text/plain", prefix + rest};
            }
            return {200, "text/plain", jspb_fixture};
        }
        return {404, "application/json", R"({"error":"not found"})"};
    });

    auto acc = wp::Account::from_cookies(
                   rt, WP_PROVIDER_GEMINI, {{"__Secure-1PSID", "psid-1"}, {"SID", "sid-1"}}
    )
                   .value();
    std::string origin = srv.base_url();
    wp_client_options_t opts = make_loopback_opts(origin);

    // Missing SNlM0e bootstrap token must surface WP_ERR_ACCOUNT_PAUSED.
    fail_app_token.store(true);
    {
        auto bad_cli = wp::GeminiWebAIProvider::create(rt, acc, &opts).value();
        auto bad_open = bad_cli.open();
        assert(!bad_open.has_value() && bad_open.error().status == WP_ERR_ACCOUNT_PAUSED);
    }
    fail_app_token.store(false);

    auto cli = wp::GeminiWebAIProvider::create(rt, acc, &opts).value();
    assert(cli.has_capability(WP_CAP_CHAT_BRANCH));
    assert(cli.has_capability(WP_CAP_DEEP_RESEARCH));
    assert(cli.has_capability(WP_CAP_IMAGE_GENERATION));
    assert(cli.has_capability(WP_CAP_WEB_SEARCH));
    assert(cli.has_capability(WP_CAP_TRANSCRIBE));
    assert(cli.open().has_value());

    assert(cli.models().list_json(false).value().find("gemini-2.5-flash") != std::string::npos);
    assert(cli.chats().list_page().value().raw_json.find("Gem Chat") != std::string::npos);
    assert(cli.chats().get("c1").value().raw_json().find("Hello") != std::string::npos);
    assert(cli.chats().rename("c1", "Renamed Gem").has_value());
    assert(cli.chats().remove("c1").has_value());
    assert(cli.projects().list_page().value().raw_json.find("nb-1") != std::string::npos);
    auto gem_proj_chats = cli.projects().list_chats("notebooks/nb-1").value();
    assert(gem_proj_chats.find("Gem Chat") != std::string::npos);
    assert(gem_proj_chats.find("\"project_id\":\"notebooks/nb-1\"") != std::string::npos);
    assert(cli.notebooks().list().value().find("nb-1") != std::string::npos);
    assert(cli.audio().limits_json().value().find("gemini") != std::string::npos);

    std::string thinking;
    std::string output;
    bool got_complete = false;
    auto sres = cli.chats().send_stream(
        "Hello Gemini",
        [&](const wp::StreamEvent &ev) {
            if (ev.kind == WP_EVENT_THINKING_DELTA) thinking += ev.text;
            else if (ev.kind == WP_EVENT_OUTPUT_DELTA) output += ev.text;
            else if (ev.kind == WP_EVENT_STATUS_TERMINAL && ev.operation_state == WP_OP_COMPLETED) {
                got_complete = true;
            }
            return true;
        }
    );
    assert(sres.has_value());
    assert(thinking == "Thinking step 2.");
    assert(output == "Hello Gemini!");
    assert(got_complete);

    {
        std::lock_guard<std::mutex> lk(mode_mu);
        stream_mode = "with_non_wrb";
    }
    output.clear();
    got_complete = false;
    auto nw_res = cli.chats().send_stream(
        "Hello Non-WRB",
        [&](const wp::StreamEvent &ev) {
            if (ev.kind == WP_EVENT_OUTPUT_DELTA) output += ev.text;
            else if (ev.kind == WP_EVENT_STATUS_TERMINAL && ev.operation_state == WP_OP_COMPLETED) {
                got_complete = true;
            }
            return true;
        }
    );
    assert(nw_res.has_value());
    assert(output == "Hello Gemini!");
    assert(got_complete);

    {
        std::lock_guard<std::mutex> lk(mode_mu);
        stream_mode = "rate_limit_1037";
    }
    auto e_rl = cli.chats().send_stream("Rate limit test", [](const wp::StreamEvent &) { return true; });
    assert(!e_rl.has_value());
    assert(e_rl.error().status == WP_ERR_RATE_LIMITED);

    // Verify otAQ7b catalog parsing and model/selector/session_id header wiring
    enable_otaq7b.store(true);
    {
        std::lock_guard<std::mutex> lk(mode_mu);
        stream_mode = "normal";
        last_selector_hdr.clear();
    }
    auto real_models = cli.models().list_json(true).value();
    assert(real_models.find("\"default_model\":\"gemini-auto\"") != std::string::npos);
    assert(real_models.find("\"id\":\"gemini-helium\"") != std::string::npos);
    assert(real_models.find("\"extended\"") != std::string::npos);
    auto hres = cli.chats().send_stream(
        "Hello Helium", [](const wp::StreamEvent &) { return true; }, {}, "gemini-helium", "medium"
    );
    assert(hres.has_value());
    {
        std::lock_guard<std::mutex> lk(mode_mu);
        assert(last_selector_hdr.find("\"56fdd199312815e2\"") != std::string::npos);
        assert(last_selector_hdr.find("\"sid-1\"") != std::string::npos);
    }

    // Cold metadata_ cache follow-up must hydrate [c1, r_2, rc_2] via hNvQHb before StreamGenerate.
    rich_chat_history.store(true);
    {
        auto cold = wp::GeminiWebAIProvider::create(rt, acc, &opts).value();
        assert(cold.open().has_value());
        {
            std::lock_guard<std::mutex> lk(mode_mu);
            last_stream_body.clear();
        }
        auto fup = cold.chats().send_stream(
            "Follow up", [](const wp::StreamEvent &) { return true; }, "c1"
        );
        assert(fup.has_value());
        {
            std::lock_guard<std::mutex> lk(mode_mu);
            assert(last_stream_body.find("r_2") != std::string::npos);
            assert(last_stream_body.find("rc_2") != std::string::npos);
        }
        // Retry must match both canonical r_2:model and legacy rc_2 target IDs.
        wp_chat_send_options_t ropts{};
        wp_chat_send_options_init(&ropts);
        ropts.chat_id = wp_str_view_t{"c1", 2};
        ropts.action = WP_ACTION_RETRY;
        ropts.target_message_id = wp_str_view_t{"rc_2", 4};
        wp_error_t rerr{};
        wp_error_init(&rerr);
        auto rcb = [](const wp_stream_event_t *, void *) -> int { return 0; };
        assert(wp_chats_send_stream(cold.raw(), &ropts, rcb, nullptr, nullptr, &rerr) == WP_OK);
        ropts.target_message_id = wp_str_view_t{"r_2:model", 9};
        assert(wp_chats_send_stream(cold.raw(), &ropts, rcb, nullptr, nullptr, &rerr) == WP_OK);
        assert(cold.close().has_value());
    }

    assert(cli.close().has_value());
}

void test_grok_provider(const wp::Runtime &rt) {
    const std::string ndjson_fixture = read_fixture("providers/grok_stream.ndjson");
    std::mutex mode_mu;
    std::string stream_mode = "normal";

    LoopbackServer srv([&](const MockRequest &req) -> MockResponse {
        if (req.method == "GET" && req.path == "/rest/user-settings") {
            return {200, "application/json", R"({"userId":"grok-u1"})"};
        }
        if (req.method == "POST" && req.path == "/rest/modes") {
            return {
                200,
                "application/json",
                R"({"defaultModeId":"auto","modes":[{"id":"auto","title":"Auto","availability":{"available":{}}},{"id":"fast","title":"Fast","modelMode":"MODEL_MODE_FAST","availability":{"available":{}}}]})"
            };
        }
        if (req.method == "POST" && req.path == "/rest/models") {
            return {
                200,
                "application/json",
                R"({"models":[{"modelId":"grok-3","modelMode":"MODEL_MODE_FAST","name":"Grok 3"}]})"
            };
        }
        if (req.method == "GET" && req.path.starts_with("/rest/app-chat/conversations?")) {
            return {200, "application/json", R"({"conversations":[{"conversationId":"grk-1"}]})"};
        }
        if (req.method == "GET" && req.path == "/rest/app-chat/conversations/grk-1") {
            return {200, "application/json", R"({"conversationId":"grk-1","title":"Grok Chat"})"};
        }
        if (req.method == "PATCH" && req.path == "/rest/app-chat/conversations/grk-1") {
            return {200, "application/json", R"({"ok":true})"};
        }
        if (req.method == "DELETE" && req.path == "/rest/app-chat/conversations/grk-1") {
            return {200, "application/json", R"({"ok":true})"};
        }
        if (req.method == "GET" && req.path == "/rest/workspaces") {
            return {200, "application/json", R"({"workspaces":[{"workspaceId":"ws-1"}]})"};
        }
        if (req.method == "PUT" && req.path == "/rest/workspaces/ws-1") {
            assert(req.body.find("customPersonality") != std::string::npos);
            return {200, "application/json", R"({"workspaceId":"ws-1","name":"Renamed Grok WS","customPersonality":"Be brief"})"};
        }
        if (req.method == "POST" && req.path == "/rest/workspaces/ws-1/files/upload") {
            return {
                200,
                "application/json",
                R"({"file":{"path":"/notes.txt","name":"notes.txt","mimeType":"text/plain","assetId":"ast-1"}})"
            };
        }
        if (req.method == "POST" && req.path == "/rest/app-chat/conversations/new") {
            std::lock_guard<std::mutex> lk(mode_mu);
            if (stream_mode == "rate_limit") {
                return {
                    200,
                    "application/x-ndjson",
                    "{\"result\":{\"response\":{\"error\":{\"code\":\"RATE_LIMIT\",\"message\":\"Rate limit reached\",\"retryAfter\":12.5}}}}\n"
                };
            }
            if (stream_mode == "prompt_too_long") {
                return {
                    200,
                    "application/x-ndjson",
                    "{\"result\":{\"response\":{\"error\":{\"code\":\"PROMPT_TOO_LONG\",\"message\":\"Prompt is too long\"}}}}\n"
                };
            }
            if (stream_mode == "chat_limit") {
                return {
                    200,
                    "application/x-ndjson",
                    "{\"result\":{\"response\":{\"error\":{\"code\":\"CONTEXT_LENGTH\",\"message\":\"Conversation is too long\"}}}}\n"
                };
            }
            if (stream_mode == "unauthorized") {
                return {
                    200,
                    "application/x-ndjson",
                    "{\"result\":{\"response\":{\"error\":{\"code\":\"UNAUTHORIZED\",\"message\":\"Session expired\"}}}}\n"
                };
            }
            return {200, "application/x-ndjson", ndjson_fixture};
        }
        return {404, "application/json", R"({"error":"not found"})"};
    });

    auto acc = wp::Account::from_cookies(
                   rt, WP_PROVIDER_GROK, {{"sso", "sso-val"}, {"sso-rw", "sso-rw-val"}}
    )
                   .value();
    std::string origin = srv.base_url();
    wp_client_options_t opts = make_loopback_opts(origin);
    auto cli = wp::GrokWebAIProvider::create(rt, acc, &opts).value();
    assert(cli.has_capability(WP_CAP_WEB_SEARCH));
    assert(cli.has_capability(WP_CAP_IMAGE_GENERATION));
    assert(!cli.has_capability(WP_CAP_CHAT_BRANCH));
    assert(cli.open().has_value());

    assert(cli.verify_account().value().find("defaultModeId") != std::string::npos);
    assert(cli.models().list_json(false).value().find("grok-3") != std::string::npos);
    {
        const std::string g_att = "grok-att";
        auto uploaded = cli.projects()
                            .upload_attachment(
                                "ws-1",
                                "notes.txt",
                                "text/plain",
                                std::span<const std::uint8_t>(
                                    reinterpret_cast<const std::uint8_t *>(g_att.data()), g_att.size()
                                )
                            )
                            .value();
        assert(uploaded.find("\"assetId\":\"ast-1\"") != std::string::npos);
        assert(uploaded.find("\"file\":") == std::string::npos);
    }
    assert(cli.chats().list_page().value().raw_json.find("grk-1") != std::string::npos);
    assert(cli.chats().get("grk-1").value().raw_json().find("Grok Chat") != std::string::npos);
    assert(cli.chats().rename("grk-1", "Renamed Grok").has_value());
    assert(cli.chats().remove("grk-1").has_value());
    assert(cli.projects().list_page().value().raw_json.find("ws-1") != std::string::npos);
    assert(cli.projects().update("ws-1", "Renamed Grok WS", "Be brief").value().raw_json().find("Renamed Grok WS") != std::string::npos);
    assert(cli.audio().limits_json().value().find("grok") != std::string::npos);

    std::string thinking;
    std::string output;
    bool got_source = false;
    bool got_artifact = false;
    bool got_complete = false;
    auto sres = cli.chats().send_stream(
        "Hello Grok",
        [&](const wp::StreamEvent &ev) {
            if (ev.kind == WP_EVENT_THINKING_DELTA) thinking += ev.text;
            else if (ev.kind == WP_EVENT_OUTPUT_DELTA) output += ev.text;
            else if (ev.kind == WP_EVENT_SOURCE_DISCOVERED) got_source = true;
            else if (ev.kind == WP_EVENT_ARTIFACT_DISCOVERED) got_artifact = true;
            else if (ev.kind == WP_EVENT_STATUS_TERMINAL && ev.operation_state == WP_OP_COMPLETED) {
                got_complete = true;
            }
            return true;
        }
    );
    assert(sres.has_value());
    assert(thinking == "Step 1.");
    assert(output == "Answer!");
    assert(got_source && got_artifact && got_complete);

    {
        std::lock_guard<std::mutex> lk(mode_mu);
        stream_mode = "rate_limit";
    }
    auto e_rl = cli.chats().send_stream("Rate limit test", [](const wp::StreamEvent &) { return true; });
    assert(!e_rl.has_value());
    assert(e_rl.error().status == WP_ERR_RATE_LIMITED);
    assert(e_rl.error().retry_after_ms == 12500);

    {
        std::lock_guard<std::mutex> lk(mode_mu);
        stream_mode = "prompt_too_long";
    }
    auto e_ptl = cli.chats().send_stream("Long prompt", [](const wp::StreamEvent &) { return true; });
    assert(!e_ptl.has_value() && e_ptl.error().status == WP_ERR_PROMPT_TOO_LONG);

    {
        std::lock_guard<std::mutex> lk(mode_mu);
        stream_mode = "chat_limit";
    }
    auto e_crl = cli.chats().send_stream("Chat limit", [](const wp::StreamEvent &) { return true; });
    assert(!e_crl.has_value() && e_crl.error().status == WP_ERR_CHAT_RATE_LIMIT);

    {
        std::lock_guard<std::mutex> lk(mode_mu);
        stream_mode = "unauthorized";
    }
    auto e_auth = cli.chats().send_stream("Auth expired", [](const wp::StreamEvent &) { return true; });
    assert(!e_auth.has_value() && e_auth.error().status == WP_ERR_ACCOUNT_PAUSED);

    assert(cli.close().has_value());
}

void test_shared_reactor_async_and_operation(const wp::Runtime &rt) {
    const std::string ndjson_fixture = read_fixture("providers/grok_stream.ndjson");
    LoopbackServer srv([&](const MockRequest &req) -> MockResponse {
        if (req.method == "GET" && req.path == "/rest/user-settings") {
            return {200, "application/json", R"({"userId":"grok-u1"})"};
        }
        if (req.method == "POST" && req.path == "/rest/modes") {
            return {
                200,
                "application/json",
                R"({"defaultModeId":"auto","modes":[{"id":"auto","title":"Auto","availability":{"available":{}}},{"id":"fast","title":"Fast","modelMode":"MODEL_MODE_FAST","availability":{"available":{}}}]})"
            };
        }
        if (req.method == "POST" && req.path == "/rest/models") {
            return {
                200,
                "application/json",
                R"({"models":[{"modelId":"grok-3","modelMode":"MODEL_MODE_FAST","name":"Grok 3"}]})"
            };
        }
        if (req.method == "GET" && req.path.starts_with("/rest/app-chat/conversations?")) {
            return {200, "application/json", R"({"conversations":[{"conversationId":"grk-1"}]})"};
        }
        if (req.method == "POST" && req.path == "/rest/app-chat/conversations/new") {
            return {200, "application/x-ndjson", ndjson_fixture};
        }
        return {404, "application/json", R"({"error":"not found"})"};
    });

    wp_reactor_t *reactor = nullptr;
    wp_error_t err{};
    wp_error_init(&err);
    assert(wp_reactor_create_shared(rt.raw(), &reactor, &err) == WP_OK);
    assert(reactor != nullptr);

    {
        auto acc = wp::Account::from_cookies(
                       rt, WP_PROVIDER_GROK, {{"sso", "sso-val"}, {"sso-rw", "sso-rw-val"}}
        )
                       .value();
        std::string origin = srv.base_url();
        wp_client_options_t opts = make_loopback_opts(origin);
        auto cli = wp::GrokWebAIProvider::create(rt, acc, &opts).value();

        assert(wp_client_attach_reactor(cli.raw(), reactor, &err) == WP_OK);
        assert(wp_client_reactor(cli.raw()) == reactor);

        struct StatusResult {
            wp_status_t status = WP_OK;
        };
        auto on_status = [](wp_status_t status, const wp_error_t *, void *ud) {
            auto *prom = static_cast<std::promise<StatusResult> *>(ud);
            prom->set_value(StatusResult{status});
        };

        struct StrResult {
            wp_status_t status = WP_OK;
            std::string payload;
        };
        auto on_str = [](wp_status_t status, wp_str_view_t res, const wp_error_t *, void *ud) {
            auto *prom = static_cast<std::promise<StrResult> *>(ud);
            std::string s;
            if (res.data != nullptr && res.len > 0) {
                s.assign(res.data, res.len);
            }
            prom->set_value(StrResult{status, std::move(s)});
        };

        std::promise<StatusResult> open_prom;
        auto open_fut = open_prom.get_future();
        assert(wp_client_open_async(cli.raw(), nullptr, on_status, &open_prom, &err) == WP_OK);
        assert(open_fut.get().status == WP_OK);

        std::promise<StrResult> chats_prom;
        auto chats_fut = chats_prom.get_future();
        assert(
            wp_chats_list_async(cli.raw(), nullptr, wp_str_view_t{}, 0, on_str, &chats_prom, &err) ==
            WP_OK
        );
        auto chats_res = chats_fut.get();
        assert(chats_res.status == WP_OK);
        assert(chats_res.payload.find("grk-1") != std::string::npos);

        std::promise<StrResult> models_prom;
        auto models_fut = models_prom.get_future();
        assert(wp_models_list_async(cli.raw(), reactor, 0, on_str, &models_prom, &err) == WP_OK);
        auto models_res = models_fut.get();
        assert(models_res.status == WP_OK);
        assert(models_res.payload.find("grok-3") != std::string::npos);

        // Concurrent fan-out on the single shared C reactor
        constexpr int kConcurrent = 4;
        std::vector<std::promise<StrResult>> fan_proms(kConcurrent);
        std::vector<std::future<StrResult>> fan_futs;
        fan_futs.reserve(kConcurrent);
        for (int i = 0; i < kConcurrent; ++i) {
            fan_futs.push_back(fan_proms[i].get_future());
        }
        for (int i = 0; i < kConcurrent; ++i) {
            assert(
                wp_chats_list_async(
                    cli.raw(), reactor, wp_str_view_t{}, 0, on_str, &fan_proms[i], &err
                ) == WP_OK
            );
        }
        for (int i = 0; i < kConcurrent; ++i) {
            auto r = fan_futs[i].get();
            assert(r.status == WP_OK);
            assert(r.payload.find("grk-1") != std::string::npos);
        }

        // Reactor-bound OperationEngine::start using attached reactor
        std::string prompt = "Hello reactor op";
        wp_chat_send_options_t send_opts{};
        wp_chat_send_options_init(&send_opts);
        send_opts.prompt = wp_str_view_t{prompt.data(), prompt.size()};

        wp_operation_options_t op_opts{};
        wp_operation_options_init(&op_opts);

        wp_operation_t *op = nullptr;
        assert(wp_operation_create(cli.raw(), &send_opts, &op_opts, &op, &err) == WP_OK);
        assert(wp_operation_start(op, nullptr, &err) == WP_OK);

        wp_operation_state_t op_state = WP_OP_PENDING;
        assert(wp_operation_wait_stage(op, WP_OP_COMPLETED, 5000, nullptr, &op_state, &err) == WP_OK);
        assert(op_state == WP_OP_COMPLETED);
        assert(wp_operation_is_done(op) == 1);
        assert(wp_operation_error(op, &err) == WP_OK);

        wp_owned_str_t resp_json{};
        assert(wp_operation_snapshot_response(op, &resp_json, &err) == WP_OK);
        assert(resp_json.data != nullptr);
        assert(std::string_view(resp_json.data, resp_json.len).find("Answer!") != std::string_view::npos);
        wp_owned_str_free(&resp_json);

        wp_owned_str_t ev_json{};
        uint64_t next_seq = 0;
        uint8_t eof = 0;
        assert(wp_operation_poll_events(op, 0, 64, &ev_json, &next_seq, &eof, &err) == WP_OK);
        assert(ev_json.data != nullptr && ev_json.len > 2);
        assert(eof == 1);
        wp_owned_str_free(&ev_json);

        wp_operation_destroy(op);

        std::promise<StatusResult> close_prom;
        auto close_fut = close_prom.get_future();
        assert(wp_client_close_async(cli.raw(), nullptr, on_status, &close_prom, &err) == WP_OK);
        assert(close_fut.get().status == WP_OK);
    }

    wp_reactor_destroy(reactor);
    wp_error_reset(&err);
}

void test_claude_retry_content_blocks_and_http_501(wp::Runtime &rt) {
    std::string captured_retry_body;
    LoopbackServer srv([&](const MockRequest &req) -> MockResponse {
        if (req.method == "GET" && req.path == "/api/bootstrap") {
            return {
                200,
                "application/json",
                R"({"account":{"memberships":[{"organization":{"uuid":"org-retry-1","capabilities":["chat"]}}]}})"
            };
        }
        if (req.path.find("/chat_conversations/cid-retry-1") != std::string::npos &&
            req.method == "GET") {
            return {
                200,
                "application/json",
                R"({"uuid":"cid-retry-1","chat_messages":[{"uuid":"u1","sender":"human","text":"","parent_message_uuid":"00000000-0000-4000-8000-000000000000","content":[{"type":"text","text":"hello retry"}]},{"uuid":"a1","sender":"assistant","text":"","parent_message_uuid":"u1","content":[{"type":"text","text":"old answer"}]}]})"
            };
        }
        if (req.path.find("/chat_conversations/cid-retry-1/completion") != std::string::npos &&
            req.method == "POST") {
            captured_retry_body = req.body;
            return {
                200,
                "text/event-stream",
                "event: message_start\ndata: {\"type\":\"message_start\",\"message\":{\"uuid\":\"a2\"}}\n\n"
                "event: content_block_start\ndata: {\"type\":\"content_block_start\",\"index\":0,\"content_block\":{\"type\":\"text\",\"text\":\"\"}}\n\n"
                "event: content_block_delta\ndata: {\"type\":\"content_block_delta\",\"index\":0,\"delta\":{\"type\":\"text_delta\",\"text\":\"retried!\"}}\n\n"
                "event: content_block_stop\ndata: {\"type\":\"content_block_stop\",\"index\":0}\n\n"
                "event: message_stop\ndata: {\"type\":\"message_stop\"}\n\n"
            };
        }
        if (req.path.find("/projects/proj-501") != std::string::npos) {
            return {501, "application/json", R"({"error":"not_implemented"})"};
        }
        return {404, "application/json", R"({"error":"not found"})"};
    });

    auto acc = wp::Account::from_cookies(
                   rt, WP_PROVIDER_CLAUDE, {{"sessionKey", "sk-ant-retry-test"}}
    )
                   .value();
    std::string origin = srv.base_url();
    wp_client_options_t opts = make_loopback_opts(origin);
    auto cli = wp::ClaudeWebAIProvider::create(rt, acc, &opts).value();
    assert(cli.open().has_value());

    wp_chat_send_options_t sopts{};
    wp_chat_send_options_init(&sopts);
    sopts.chat_id = wp_str_view_t{"cid-retry-1", 11};
    sopts.action = WP_ACTION_RETRY;
    sopts.target_message_id = wp_str_view_t{"a1", 2};
    std::string got;
    auto cb = [](const wp_stream_event_t *ev, void *ud) -> int {
        if (ev->kind == WP_EVENT_OUTPUT_DELTA && ev->text.data && ev->text.len > 0) {
            static_cast<std::string *>(ud)->append(ev->text.data, ev->text.len);
        }
        return 0;
    };
    wp_error_t err{};
    wp_error_init(&err);
    assert(wp_chats_send_stream(cli.raw(), &sopts, cb, &got, nullptr, &err) == WP_OK);
    assert(captured_retry_body.find("\"prompt\":\"hello retry\"") != std::string::npos);
    assert(got == "retried!");

    wp_owned_str_t p501{};
    assert(
        wp_projects_get(cli.raw(), wp_str_view_t{"proj-501", 8}, &p501, &err) ==
        WP_ERR_UNSUPPORTED_OPERATION
    );
    wp_owned_str_free(&p501);
    wp_error_reset(&err);
    assert(cli.close().has_value());
}

void test_chatgpt_models_cache_hit_and_chats_pagination(wp::Runtime &rt) {
    struct State {
        int tpp_hits = 0;
        int reg_hits = 0;
    } st;
    wp_transport_vtable_t vtable{};
    vtable.struct_size = sizeof(vtable);
    vtable.ctx = &st;
    vtable.request_buffered = [](void *ctx, const wp_http_request_t *req, wp_http_response_t *out, wp_error_t *) -> wp_status_t {
        auto *s = static_cast<State *>(ctx);
        std::string_view url(req->url.data, req->url.len);
        std::string body;
        if (url.find("/auth/session") != std::string_view::npos) {
            body = R"({"accessToken":"tok"})";
        } else if (url.find("/tpp/models") != std::string_view::npos) {
            s->tpp_hits++;
            body = R"({"models":[{"slug":"gpt-5-wm","title":"GPT-5 WM"}]})";
        } else if (url.find("/backend-api/models") != std::string_view::npos) {
            s->reg_hits++;
            body = R"({"models":[{"slug":"gpt-5","title":"GPT-5"}]})";
        } else if (url.find("/conversations?offset=0") != std::string_view::npos) {
            body = R"({"items":[{"id":"c1","title":"One"}],"total":2,"limit":1,"offset":0})";
        } else if (url.find("/conversations?offset=1") != std::string_view::npos) {
            body = R"({"items":[{"id":"c2","title":"Two"}],"total":2,"limit":1,"offset":1})";
        } else {
            body = R"({})";
        }
        auto *buf = static_cast<uint8_t *>(std::malloc(body.size()));
        std::memcpy(buf, body.data(), body.size());
        out->status_code = 200;
        out->body.data = buf;
        out->body.len = body.size();
        out->body.free_fn_ = [](void *, void *p) { std::free(p); };
        return WP_OK;
    };
    wp_client_options_t copts{};
    wp_client_options_init(&copts);
    copts.custom_transport = &vtable;
    auto acc = wp::Account::from_cookies(rt, WP_PROVIDER_CHATGPT, {{"__Secure-next-auth.session-token", "tok"}}).value();
    auto cli = wp::ChatGPTWebAIProvider::create(rt, acc, &copts).value();
    assert(cli.open().has_value());

    // First call fetches TPP + regular models; second (warm cache) must still include both.
    auto m1 = cli.models().list_json(false).value();
    auto m2 = cli.models().list_json(false).value();
    assert(st.tpp_hits == 1 && st.reg_hits == 1);
    assert(m1.find("gpt-5-wm") != std::string::npos && m1.find("\"gpt-5\"") != std::string::npos);
    assert(m2.find("gpt-5-wm") != std::string::npos && m2.find("\"gpt-5\"") != std::string::npos);

    // ChatGPT conversations pagination synthesizes cursor="1" when total=2, offset=0, count=1.
    auto p1 = cli.chats().list_page("", 1).value();
    assert(p1.raw_json.find("\"cursor\":\"1\"") != std::string::npos);
    auto p2 = cli.chats().list_page("1", 1).value();
    assert(p2.raw_json.find("\"c2\"") != std::string::npos);
    assert(cli.close().has_value());
}

void test_chatgpt_rejects_refresh_error_and_expired_jwt(wp::Runtime &rt) {
    struct State {
        std::string session_body;
    } st;
    wp_transport_vtable_t vtable{};
    vtable.struct_size = sizeof(vtable);
    vtable.ctx = &st;
    vtable.request_buffered = [](void *ctx, const wp_http_request_t *, wp_http_response_t *out, wp_error_t *) -> wp_status_t {
        auto *s = static_cast<State *>(ctx);
        auto *buf = static_cast<uint8_t *>(std::malloc(s->session_body.size()));
        std::memcpy(buf, s->session_body.data(), s->session_body.size());
        out->status_code = 200;
        out->body.data = buf;
        out->body.len = s->session_body.size();
        out->body.free_fn_ = [](void *, void *p) { std::free(p); };
        return WP_OK;
    };
    wp_client_options_t copts{};
    wp_client_options_init(&copts);
    copts.custom_transport = &vtable;
    auto acc = wp::Account::from_cookies(rt, WP_PROVIDER_CHATGPT, {{"__Secure-next-auth.session-token", "tok"}}).value();

    // 1. RefreshAccessTokenError alongside stale accessToken must fail open() and verify_account().
    {
        st.session_body = R"({"accessToken":"stale-tok","error":"RefreshAccessTokenError"})";
        auto cli = wp::ChatGPTWebAIProvider::create(rt, acc, &copts).value();
        auto ores = cli.open();
        assert(!ores.has_value());
        assert(ores.error().status == WP_ERR_ACCOUNT_PAUSED);
        assert(ores.error().message.find("RefreshAccessTokenError") != std::string::npos);

        // Open with valid token first, then verify_account() after session rotates to RefreshAccessTokenError.
        st.session_body = R"({"accessToken":"valid-tok"})";
        assert(cli.open().has_value());
        st.session_body = R"({"accessToken":"stale-tok","error":"RefreshAccessTokenError"})";
        auto vres = cli.verify_account();
        assert(!vres.has_value());
        assert(vres.error().status == WP_ERR_ACCOUNT_PAUSED);
        assert(vres.error().message.find("RefreshAccessTokenError") != std::string::npos);
        assert(cli.close().has_value());
    }

    // 2. Expired JWT (exp=1) without explicit error field must also fail open() and verify_account().
    // Header {"alg":"none"} = eyJhbGciOiJub25lIn0, Payload {"exp":1} = eyJleHAiOjF9
    {
        st.session_body = R"({"accessToken":"eyJhbGciOiJub25lIn0.eyJleHAiOjF9.sig"})";
        auto cli = wp::ChatGPTWebAIProvider::create(rt, acc, &copts).value();
        auto ores = cli.open();
        assert(!ores.has_value());
        assert(ores.error().status == WP_ERR_ACCOUNT_PAUSED);

        st.session_body = R"({"accessToken":"valid-tok"})";
        assert(cli.open().has_value());
        st.session_body = R"({"accessToken":"eyJhbGciOiJub25lIn0.eyJleHAiOjF9.sig"})";
        auto vres = cli.verify_account();
        assert(!vres.has_value());
        assert(vres.error().status == WP_ERR_ACCOUNT_PAUSED);
        assert(cli.close().has_value());
    }
}

}  // namespace

int main() {
    auto rt = wp::Runtime::create().value();
    test_chatgpt_provider(rt);
    test_chatgpt_models_cache_hit_and_chats_pagination(rt);
    test_chatgpt_rejects_refresh_error_and_expired_jwt(rt);
    test_claude_provider(rt);
    test_claude_retry_content_blocks_and_http_501(rt);
    test_gemini_provider(rt);
    test_grok_provider(rt);
    test_shared_reactor_async_and_operation(rt);
    std::cout << "All C++20 provider engine tests passed." << std::endl;
    return 0;
}
