#include <arpa/inet.h>
#include <netinet/in.h>
#include <openssl/evp.h>
#include <sqlite3.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "webaiprovider/browser_auth.h"
#include "webaiprovider/webaiprovider.h"

namespace fs = std::filesystem;

namespace {

std::string make_chromium_v10_blob(
    std::string_view plain,
    bool with_v24_digest_prefix,
    std::string_view host_key = ".chatgpt.com"
) {
    static constexpr const unsigned char kSalt[] = "saltysalt";
    uint8_t key[16]{};
    assert(PKCS5_PBKDF2_HMAC("peanuts", 7, kSalt, 9, 1, EVP_sha1(), 16, key) == 1);
    static constexpr uint8_t kIv[16] = {
        ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' '
    };

    std::string input;
    if (with_v24_digest_prefix) {
        unsigned char digest[32]{};
        unsigned int dlen = 0;
        assert(EVP_Digest(host_key.data(), host_key.size(), digest, &dlen, EVP_sha256(), nullptr) == 1);
        assert(dlen == 32);
        input.append(reinterpret_cast<const char *>(digest), 32);
    }
    input.append(plain);

    EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
    assert(ctx != nullptr);
    std::vector<uint8_t> cipher(input.size() + 32);
    int l1 = 0, l2 = 0;
    assert(EVP_EncryptInit_ex(ctx, EVP_aes_128_cbc(), nullptr, key, kIv) == 1);
    assert(EVP_EncryptUpdate(
               ctx, cipher.data(), &l1, reinterpret_cast<const uint8_t *>(input.data()),
               static_cast<int>(input.size())
           ) == 1);
    assert(EVP_EncryptFinal_ex(ctx, cipher.data() + l1, &l2) == 1);
    EVP_CIPHER_CTX_free(ctx);

    std::string out = "v10";
    out.append(reinterpret_cast<const char *>(cipher.data()), static_cast<size_t>(l1 + l2));
    return out;
}

void exec_sql(const fs::path &db_path, const std::vector<std::string> &stmts) {
    sqlite3 *db = nullptr;
    assert(sqlite3_open(db_path.string().c_str(), &db) == SQLITE_OK);
    for (const auto &sql : stmts) {
        char *err = nullptr;
        int rc = sqlite3_exec(db, sql.c_str(), nullptr, nullptr, &err);
        if (rc != SQLITE_OK) {
            std::cerr << "SQLite err: " << (err ? err : "unknown") << "\n";
            sqlite3_free(err);
            assert(false);
        }
    }
    sqlite3_close(db);
}

void insert_chromium_encrypted_cookie(
    const fs::path &db_path,
    const char *name,
    const std::string &blob,
    const char *host
) {
    sqlite3 *db = nullptr;
    assert(sqlite3_open(db_path.string().c_str(), &db) == SQLITE_OK);
    sqlite3_stmt *stmt = nullptr;
    const char *sql =
        "INSERT INTO cookies(name, value, encrypted_value, host_key, path, expires_utc, is_secure) "
        "VALUES (?, '', ?, ?, '/', 13500000000000000, 1)";
    assert(sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr) == SQLITE_OK);
    sqlite3_bind_text(stmt, 1, name, -1, SQLITE_STATIC);
    sqlite3_bind_blob(stmt, 2, blob.data(), static_cast<int>(blob.size()), SQLITE_STATIC);
    sqlite3_bind_text(stmt, 3, host, -1, SQLITE_STATIC);
    assert(sqlite3_step(stmt) == SQLITE_DONE);
    sqlite3_finalize(stmt);
    sqlite3_close(db);
}

std::string compute_ws_accept(const std::string &key) {
    static constexpr const char *kMagic = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    std::string combined = key + kMagic;
    unsigned char sha1[EVP_MAX_MD_SIZE]{};
    unsigned int slen = 0;
    EVP_Digest(combined.data(), combined.size(), sha1, &slen, EVP_sha1(), nullptr);
    char b64[64]{};
    int olen = EVP_EncodeBlock(reinterpret_cast<unsigned char *>(b64), sha1, static_cast<int>(slen));
    return std::string(b64, static_cast<size_t>(olen));
}

void send_ws_text_frame(int fd, std::string_view payload) {
    std::vector<uint8_t> frame;
    frame.push_back(0x81);
    if (payload.size() < 126) {
        frame.push_back(static_cast<uint8_t>(payload.size()));
    } else {
        frame.push_back(126);
        frame.push_back(static_cast<uint8_t>((payload.size() >> 8) & 0xff));
        frame.push_back(static_cast<uint8_t>(payload.size() & 0xff));
    }
    frame.insert(frame.end(), payload.begin(), payload.end());
    ::send(fd, frame.data(), frame.size(), MSG_NOSIGNAL);
}

void test_profiles_and_sqlite_extraction() {
    assert(wp_browser_auth_abi_version() == WP_BROWSER_AUTH_ABI_VERSION);

    fs::path tmp_home = fs::temp_directory_path() / "wp_browser_auth_test_home";
    std::error_code ec;
    fs::remove_all(tmp_home, ec);

    // 1. Setup Chromium fixture under HOME/.config/chromium
    fs::path chrom_dir = tmp_home / ".config/chromium";
    fs::create_directories(chrom_dir / "Default/Network");
    {
        std::ofstream ls(chrom_dir / "Local State");
        ls << R"({"profile":{"info_cache":{"Default":{"name":"Work Profile"}}}})";
    }
    fs::path chrom_db = chrom_dir / "Default/Network/Cookies";
    exec_sql(
        chrom_db,
        {
            "CREATE TABLE meta(key TEXT PRIMARY KEY, value TEXT);",
            "INSERT INTO meta(key, value) VALUES('version', '24');",
            "CREATE TABLE cookies(name TEXT, value TEXT, encrypted_value BLOB, host_key TEXT, path TEXT, expires_utc INTEGER, is_secure INTEGER);",
            "INSERT INTO cookies VALUES('unrelated', 'ignore', X'', '.other.example', '/', 0, 1);",
        }
    );
    insert_chromium_encrypted_cookie(
        chrom_db,
        "__Secure-next-auth.session-token",
        make_chromium_v10_blob("gpt-v10-secret", true, ".chatgpt.com"),
        ".chatgpt.com"
    );
    // Wrong host_key digest must be rejected cleanly instead of returning garbage bytes.
    insert_chromium_encrypted_cookie(
        chrom_db,
        "corrupt-hash-cookie",
        make_chromium_v10_blob("bad-secret", true, ".wrong.example"),
        ".chatgpt.com"
    );

    // 2. Setup Firefox fixture under HOME/.mozilla/firefox
    fs::path ff_dir = tmp_home / ".mozilla/firefox";
    fs::create_directories(ff_dir / "abc.default-release");
    {
        std::ofstream ini(ff_dir / "profiles.ini");
        ini << "[Profile0]\nName=dev-ff\nIsRelative=1\nPath=abc.default-release\nDefault=1\n";
    }
    fs::path ff_db = ff_dir / "abc.default-release/cookies.sqlite";
    exec_sql(
        ff_db,
        {
            "CREATE TABLE moz_cookies(name TEXT, value TEXT, host TEXT, path TEXT, expiry INTEGER, isSecure INTEGER);",
            "INSERT INTO moz_cookies VALUES('__Secure-1PSID', 'gem-ff-val', '.google.com', '/', 1893456000, 1);",
            "INSERT INTO moz_cookies VALUES('OSID', 'gem-osid-specific', 'gemini.google.com', '/', 1893456000, 1);",
            "INSERT INTO moz_cookies VALUES('OSID', 'gem-osid-parent', '.google.com', '/', 1993456000, 1);",
            "INSERT INTO moz_cookies VALUES('OSID', 'ogs-sibling-ignore', 'ogs.google.com', '/', 1993456000, 1);",
            "INSERT INTO moz_cookies VALUES('SIBLING_ONLY', 'mail-ignore', 'mail.google.com', '/', 1893456000, 1);",
            "INSERT INTO moz_cookies VALUES('noise', 'skip-me', '.mozilla.org', '/', 1893456000, 1);",
        }
    );

    setenv("WP_BROWSER_AUTH_HOME", tmp_home.c_str(), 1);

    wp_error_t err;
    wp_error_init(&err);

    wp_browser_profile_list_t plist{};
    assert(wp_browser_list_profiles(wp_str_view_t{nullptr, 0}, nullptr, &plist, &err) == WP_OK);
    assert(plist.count == 2);
    wp_browser_profile_list_free(&plist);

    wp_browser_cookie_list_t gpt_cookies{};
    wp_str_view_t sel_chrom{"chromium", 8};
    assert(
        wp_browser_extract_cookies(
            WP_PROVIDER_CHATGPT, sel_chrom, wp_str_view_t{nullptr, 0}, nullptr, &gpt_cookies, &err
        ) == WP_OK
    );
    assert(gpt_cookies.count == 1);
    assert(std::string_view(gpt_cookies.items[0].name.data, gpt_cookies.items[0].name.len) ==
           "__Secure-next-auth.session-token");
    assert(std::string_view(gpt_cookies.items[0].value.data, gpt_cookies.items[0].value.len) ==
           "gpt-v10-secret");
    wp_browser_cookie_list_free(&gpt_cookies);

    wp_browser_cookie_list_t ff_cookies{};
    wp_str_view_t sel_ff{"firefox", 7};
    assert(
        wp_browser_extract_cookies(
            WP_PROVIDER_GEMINI, sel_ff, wp_str_view_t{nullptr, 0}, nullptr, &ff_cookies, &err
        ) == WP_OK
    );
    assert(ff_cookies.count == 2);
    bool saw_psid = false;
    bool saw_osid = false;
    for (size_t i = 0; i < ff_cookies.count; ++i) {
        std::string_view n(ff_cookies.items[i].name.data, ff_cookies.items[i].name.len);
        std::string_view v(ff_cookies.items[i].value.data, ff_cookies.items[i].value.len);
        if (n == "__Secure-1PSID") {
            assert(v == "gem-ff-val");
            saw_psid = true;
        } else if (n == "OSID") {
            assert(v == "gem-osid-specific");
            saw_osid = true;
        }
    }
    assert(saw_psid && saw_osid);
    wp_browser_cookie_list_free(&ff_cookies);

    // Auto-detect fallback: with empty browser/profile, skip Chromium (no Gemini cookies)
    // and extract valid Gemini cookies from Firefox.
    wp_browser_cookie_list_t auto_gem{};
    assert(
        wp_browser_extract_cookies(
            WP_PROVIDER_GEMINI,
            wp_str_view_t{nullptr, 0},
            wp_str_view_t{nullptr, 0},
            nullptr,
            &auto_gem,
            &err
        ) == WP_OK
    );
    assert(auto_gem.count == 2);
    wp_browser_cookie_list_free(&auto_gem);

    // Direct profile extraction
    std::string db_str = ff_db.string();
    wp_browser_cookie_list_t direct{};
    assert(
        wp_browser_extract_cookies_from_profile(
            WP_PROVIDER_GEMINI,
            sel_ff,
            wp_str_view_t{db_str.data(), db_str.size()},
            wp_str_view_t{nullptr, 0},
            nullptr,
            &direct,
            &err
        ) == WP_OK
    );
    assert(direct.count == 2);
    wp_browser_cookie_list_free(&direct);

    // Missing profile check
    wp_browser_cookie_list_t missing{};
    assert(
        wp_browser_extract_cookies(
            WP_PROVIDER_CHATGPT,
            wp_str_view_t{"vivaldi", 7},
            wp_str_view_t{nullptr, 0},
            nullptr,
            &missing,
            &err
        ) == WP_ERR_PROFILE_NOT_FOUND
    );

    wp_error_reset(&err);
    unsetenv("WP_BROWSER_AUTH_HOME");
    fs::remove_all(tmp_home, ec);
}

void test_cdp_extraction() {
    int lfd = ::socket(AF_INET, SOCK_STREAM, 0);
    assert(lfd >= 0);
    int yes = 1;
    ::setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    assert(::bind(lfd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) == 0);
    assert(::listen(lfd, 8) == 0);
    socklen_t len = sizeof(addr);
    assert(::getsockname(lfd, reinterpret_cast<sockaddr *>(&addr), &len) == 0);
    uint16_t port = ntohs(addr.sin_port);

    std::thread srv([lfd, port]() {
        for (int round = 0; round < 2; ++round) {
            // 1. HTTP /json/version
            {
                int fd = ::accept(lfd, nullptr, nullptr);
                char buf[2048]{};
                ::recv(fd, buf, sizeof(buf), 0);
                std::string body = R"({"webSocketDebuggerUrl":"ws://127.0.0.1:)" + std::to_string(port) +
                                   R"(/devtools/browser/1"})";
                std::string resp = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " +
                                   std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
                ::send(fd, resp.data(), resp.size(), MSG_NOSIGNAL);
                ::close(fd);
            }
            // 2. WebSocket handshake + single CDP response frame
            {
                int fd = ::accept(lfd, nullptr, nullptr);
                std::string hdrs;
                char tmp[1024];
                while (hdrs.find("\r\n\r\n") == std::string::npos) {
                    ssize_t n = ::recv(fd, tmp, sizeof(tmp), 0);
                    if (n <= 0) break;
                    hdrs.append(tmp, static_cast<size_t>(n));
                }
                size_t kpos = hdrs.find("Sec-WebSocket-Key: ");
                assert(kpos != std::string::npos);
                kpos += 19;
                size_t kend = hdrs.find("\r\n", kpos);
                std::string key = hdrs.substr(kpos, kend - kpos);
                std::string upg = "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: " +
                                  compute_ws_accept(key) + "\r\n\r\n";
                ::send(fd, upg.data(), upg.size(), MSG_NOSIGNAL);

                // Read masked client request frame header + mask + payload
                uint8_t rbuf[512]{};
                ::recv(fd, rbuf, sizeof(rbuf), 0);

                send_ws_text_frame(
                    fd,
                    R"({"id":1,"result":{"cookies":[{"name":"sessionKey","value":"sk-cdp-1","domain":".claude.ai","path":"/","expires":1893456000,"secure":true},{"name":"x","value":"y","domain":".other.org"}]}})"
                );
                // Wait briefly for close or recv cleanly
                ::recv(fd, rbuf, sizeof(rbuf), 0);
                ::close(fd);
            }
        }
    });

    wp_runtime_t *rt = nullptr;
    wp_error_t err;
    wp_error_init(&err);
    assert(wp_runtime_create(nullptr, &rt, &err) == WP_OK);

    // Reject non-loopback CDP URL
    wp_browser_cookie_list_t bad{};
    assert(
        wp_browser_cdp_extract_cookies(
            rt,
            WP_PROVIDER_CLAUDE,
            wp_str_view_t{"https://evil.example.com", 24},
            2000,
            nullptr,
            nullptr,
            &bad,
            &err
        ) == WP_ERR_INVALID_ARG
    );

    std::string cdp_url = "http://127.0.0.1:" + std::to_string(port);
    wp_browser_cookie_list_t cdp_cookies{};
    assert(
        wp_browser_cdp_extract_cookies(
            rt,
            WP_PROVIDER_CLAUDE,
            wp_str_view_t{cdp_url.data(), cdp_url.size()},
            5000,
            nullptr,
            nullptr,
            &cdp_cookies,
            &err
        ) == WP_OK
    );
    assert(cdp_cookies.count == 1);
    assert(std::string_view(cdp_cookies.items[0].name.data, cdp_cookies.items[0].name.len) ==
           "sessionKey");
    assert(std::string_view(cdp_cookies.items[0].value.data, cdp_cookies.items[0].value.len) ==
           "sk-cdp-1");
    wp_browser_cookie_list_free(&cdp_cookies);

    wp_account_t *cdp_acc = nullptr;
    assert(
        wp_browser_account_from_cdp(
            rt, WP_PROVIDER_CLAUDE, wp_str_view_t{cdp_url.data(), cdp_url.size()}, 5000, nullptr,
            nullptr, &cdp_acc, &err
        ) == WP_OK
    );
    assert(cdp_acc != nullptr);
    assert(wp_account_provider(cdp_acc) == WP_PROVIDER_CLAUDE);
    wp_account_destroy(cdp_acc);

    wp_account_t *bad_acc = nullptr;
    assert(
        wp_browser_account_from_browser(
            rt, WP_PROVIDER_CHATGPT, wp_str_view_t{"__nonexistent_browser__", 23}, {nullptr, 0},
            nullptr, &bad_acc, &err
        ) != WP_OK
    );
    assert(bad_acc == nullptr);

    wp_runtime_destroy(rt);
    wp_error_reset(&err);
    srv.join();
    ::close(lfd);
}

void test_interactive_login_guards() {
    wp_runtime_t *rt = nullptr;
    wp_error_t err{};
    wp_error_init(&err);
    assert(wp_runtime_create(nullptr, &rt, &err) == WP_OK);

    // 1. Null out_cookies rejected
    assert(
        wp_browser_login_interactive(
            rt, WP_PROVIDER_CHATGPT, {nullptr, 0}, {nullptr, 0}, 500, 1, nullptr, nullptr, nullptr,
            &err
        ) == WP_ERR_INVALID_ARG
    );

    // 2. Pre-cancelled token rejected immediately
    wp_cancel_token_t *tok = nullptr;
    assert(wp_cancel_token_create(nullptr, &tok, &err) == WP_OK);
    wp_cancel_token_cancel(tok);
    wp_browser_cookie_list_t out{};
    assert(
        wp_browser_login_interactive(
            rt, WP_PROVIDER_CHATGPT, {nullptr, 0}, {nullptr, 0}, 500, 1, tok, nullptr, &out, &err
        ) == WP_ERR_CANCELLED
    );
    wp_cancel_token_destroy(tok);

    // 3. Unknown non-existent browser binary -> WP_ERR_PROFILE_DEPENDENCY
    wp_str_view_t bad_browser{"__nonexistent_wp_browser__", 26};
    assert(
        wp_browser_login_interactive(
            rt, WP_PROVIDER_CHATGPT, bad_browser, {nullptr, 0}, 500, 1, nullptr, nullptr, &out, &err
        ) == WP_ERR_PROFILE_DEPENDENCY
    );

    // 4. End-to-end interactive login with chunked ChatGPT session cookies (.0 + .1)
    //    via a stub WP_BROWSER_BIN script that serves a loopback CDP endpoint.
    const fs::path stub_dir = fs::temp_directory_path() / "wp_login_chunked_test";
    fs::remove_all(stub_dir);
    fs::create_directories(stub_dir);
    const fs::path stub_bin = stub_dir / "fake_browser.py";
    {
        std::ofstream f(stub_bin);
        f << R"(#!/usr/bin/env python3
import base64, hashlib, json, sys
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

port = 0
for a in sys.argv[1:]:
    if a.startswith("--remote-debugging-port="):
        port = int(a.split("=", 1)[1])

MAGIC = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"
polls = {"n": 0}

def ws_frame(payload: bytes) -> bytes:
    n = len(payload)
    if n < 126:
        return bytes([0x81, n]) + payload
    return bytes([0x81, 126, (n >> 8) & 0xFF, n & 0xFF]) + payload

class H(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    def log_message(self, *args): pass
    def do_GET(self):
        if self.path == "/json/version":
            body = json.dumps({"webSocketDebuggerUrl": f"ws://127.0.0.1:{port}/devtools/browser/1"}).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.write(body)
            return
        key = self.headers.get("Sec-WebSocket-Key", "")
        acc = base64.b64encode(hashlib.sha1((key + MAGIC).encode()).digest()).decode()
        self.wfile.write(
            f"HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: {acc}\r\n\r\n".encode()
        )
        self.wfile.flush()
        raw = self.connection.recv(2048)
        if b"Browser.close" in raw:
            self.server._stop = True
            return
        polls["n"] += 1
        cookies = []
        if polls["n"] >= 2:
            cookies = [
                {"name": "__Secure-next-auth.session-token.0", "value": "chunk0-tok", "domain": ".chatgpt.com", "path": "/", "expires": 1893456000, "secure": True},
                {"name": "__Secure-next-auth.session-token.1", "value": "chunk1-tok", "domain": ".chatgpt.com", "path": "/", "expires": 1893456000, "secure": True},
                {"name": "oai-did", "value": "did-123", "domain": ".chatgpt.com", "path": "/", "expires": 1893456000, "secure": True},
            ]
        msg = json.dumps({"id": 1, "result": {"cookies": cookies}}).encode()
        self.connection.sendall(ws_frame(msg))
        try:
            self.connection.recv(256)
        except OSError:
            pass

srv = ThreadingHTTPServer(("127.0.0.1", port), H)
srv.timeout = 0.2
srv._stop = False
while not srv._stop:
    srv.handle_request()
)";
    }
    fs::permissions(
        stub_bin,
        fs::perms::owner_read | fs::perms::owner_write | fs::perms::owner_exec,
        fs::perm_options::replace
    );

    const char *prev_bin = std::getenv("WP_BROWSER_BIN");
    std::string saved_bin = prev_bin ? std::string(prev_bin) : std::string();
    setenv("WP_BROWSER_BIN", stub_bin.c_str(), 1);
    wp_browser_cookie_list_t chunked_out{};
    wp_status_t st = wp_browser_login_interactive(
        rt, WP_PROVIDER_CHATGPT, {nullptr, 0}, {nullptr, 0}, 8000, 1, nullptr, nullptr,
        &chunked_out, &err
    );
    if (prev_bin) setenv("WP_BROWSER_BIN", saved_bin.c_str(), 1);
    else unsetenv("WP_BROWSER_BIN");
    fs::remove_all(stub_dir);

    assert(st == WP_OK);
    assert(chunked_out.count == 3);
    bool saw0 = false, saw1 = false, saw_did = false;
    for (size_t i = 0; i < chunked_out.count; ++i) {
        std::string_view n(chunked_out.items[i].name.data, chunked_out.items[i].name.len);
        std::string_view v(chunked_out.items[i].value.data, chunked_out.items[i].value.len);
        if (n == "__Secure-next-auth.session-token.0" && v == "chunk0-tok") saw0 = true;
        if (n == "__Secure-next-auth.session-token.1" && v == "chunk1-tok") saw1 = true;
        if (n == "oai-did" && v == "did-123") saw_did = true;
    }
    assert(saw0 && saw1 && saw_did);
    wp_browser_cookie_list_free(&chunked_out);

    wp_runtime_destroy(rt);
    wp_error_reset(&err);
}

}  // namespace

int main() {
    test_profiles_and_sqlite_extraction();
    test_cdp_extraction();
    test_interactive_login_guards();
    std::cout << "All browser_auth addon tests passed." << std::endl;
    return 0;
}
