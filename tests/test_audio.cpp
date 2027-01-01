#include <arpa/inet.h>
#include <netinet/in.h>
#include <openssl/evp.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <cassert>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <functional>
#include <iostream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "audio/audio_pcm.hpp"
#include "audio/s3_protobuf.hpp"
#include "audio/speech_engines.hpp"
#include "sentinel/sentinel.h"
#include "webaiprovider/webaiprovider.hpp"

namespace {

using namespace wp::core::audio;

std::string b64_enc(const uint8_t *data, size_t len) {
    size_t cap = sentinel_b64_encoded_size(len) + 1;
    std::string out(cap, '\0');
    size_t written = 0;
    assert(sentinel_b64_encode(data, len, out.data(), cap, &written) == SENTINEL_OK);
    out.resize(written);
    return out;
}

std::string ws_accept_key(const std::string &key) {
    static constexpr const char *kMagic = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    std::string comb = key + kMagic;
    unsigned char sha1[EVP_MAX_MD_SIZE]{};
    unsigned int slen = 0;
    EVP_Digest(comb.data(), comb.size(), sha1, &slen, EVP_sha1(), nullptr);
    return b64_enc(sha1, slen);
}

std::vector<uint8_t> build_ws_frame(uint8_t opcode, std::string_view payload) {
    std::vector<uint8_t> f;
    f.push_back(static_cast<uint8_t>(0x80U | (opcode & 0x0FU)));
    if (payload.size() < 126) {
        f.push_back(static_cast<uint8_t>(payload.size()));
    } else {
        f.push_back(126);
        f.push_back(static_cast<uint8_t>((payload.size() >> 8) & 0xFF));
        f.push_back(static_cast<uint8_t>(payload.size() & 0xFF));
    }
    f.insert(f.end(), payload.begin(), payload.end());
    return f;
}

bool read_client_ws_frame(int fd, uint8_t &out_opcode, std::string &out_payload) {
    uint8_t hdr[2]{};
    if (::recv(fd, hdr, 2, MSG_WAITALL) != 2) return false;
    out_opcode = static_cast<uint8_t>(hdr[0] & 0x0FU);
    bool masked = (hdr[1] & 0x80U) != 0;
    uint64_t len = static_cast<uint64_t>(hdr[1] & 0x7FU);
    if (len == 126) {
        uint8_t ext[2]{};
        if (::recv(fd, ext, 2, MSG_WAITALL) != 2) return false;
        len = (static_cast<uint64_t>(ext[0]) << 8) | ext[1];
    } else if (len == 127) {
        uint8_t ext[8]{};
        if (::recv(fd, ext, 8, MSG_WAITALL) != 8) return false;
        len = 0;
        for (int i = 0; i < 8; ++i) len = (len << 8) | ext[i];
    }
    uint8_t mask[4]{};
    if (masked && ::recv(fd, mask, 4, MSG_WAITALL) != 4) return false;
    out_payload.resize(static_cast<size_t>(len));
    if (len > 0 && ::recv(fd, out_payload.data(), static_cast<size_t>(len), MSG_WAITALL) !=
                       static_cast<ssize_t>(len)) {
        return false;
    }
    if (masked) {
        for (size_t i = 0; i < out_payload.size(); ++i) {
            out_payload[i] = static_cast<char>(static_cast<uint8_t>(out_payload[i]) ^ mask[i % 4]);
        }
    }
    return true;
}

class LoopbackWsServer {
public:
    using SessionFn = std::function<void(int fd, const std::string &req_head)>;

    explicit LoopbackWsServer(SessionFn fn) : fn_(std::move(fn)) {
        listen_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
        assert(listen_fd_ >= 0);
        int yes = 1;
        ::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        assert(::bind(listen_fd_, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) == 0);
        assert(::listen(listen_fd_, 8) == 0);
        socklen_t alen = sizeof(addr);
        assert(::getsockname(listen_fd_, reinterpret_cast<sockaddr *>(&addr), &alen) == 0);
        port_ = ntohs(addr.sin_port);
        th_ = std::thread([this]() { run(); });
    }

    ~LoopbackWsServer() {
        stop_ = true;
        int w = ::socket(AF_INET, SOCK_STREAM, 0);
        if (w >= 0) {
            sockaddr_in addr{};
            addr.sin_family = AF_INET;
            addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            addr.sin_port = htons(port_);
            ::connect(w, reinterpret_cast<sockaddr *>(&addr), sizeof(addr));
            ::close(w);
        }
        if (th_.joinable()) th_.join();
        if (listen_fd_ >= 0) ::close(listen_fd_);
    }

    std::string origin() const { return "http://127.0.0.1:" + std::to_string(port_); }

private:
    void run() {
        while (!stop_) {
            int cfd = ::accept(listen_fd_, nullptr, nullptr);
            if (cfd < 0) continue;
            if (stop_) {
                ::close(cfd);
                break;
            }
            std::string raw;
            char buf[4096];
            while (raw.find("\r\n\r\n") == std::string::npos) {
                ssize_t n = ::recv(cfd, buf, sizeof(buf), 0);
                if (n <= 0) break;
                raw.append(buf, static_cast<size_t>(n));
            }
            if (!raw.empty()) {
                fn_(cfd, raw);
            }
            ::close(cfd);
        }
    }

    SessionFn fn_;
    int listen_fd_ = -1;
    uint16_t port_ = 0;
    std::atomic<bool> stop_{false};
    std::thread th_;
};

void upgrade_ws(int fd, const std::string &req_head) {
    std::string key;
    std::istringstream iss(req_head);
    std::string line;
    while (std::getline(iss, line)) {
        if (line.rfind("Sec-WebSocket-Key:", 0) == 0 ||
            line.rfind("sec-websocket-key:", 0) == 0) {
            key = line.substr(18);
            while (!key.empty() && (key.front() == ' ' || key.back() == '\r')) {
                if (key.front() == ' ') key.erase(key.begin());
                if (!key.empty() && key.back() == '\r') key.pop_back();
            }
            break;
        }
    }
    std::string resp = "HTTP/1.1 101 Switching Protocols\r\n"
                       "Upgrade: websocket\r\n"
                       "Connection: Upgrade\r\n"
                       "Sec-WebSocket-Accept: " + ws_accept_key(key) + "\r\n\r\n";
    ::send(fd, resp.data(), resp.size(), 0);
}

void send_ws_text(int fd, std::string_view text) {
    auto f = build_ws_frame(1, text);
    ::send(fd, f.data(), f.size(), 0);
}

void test_audio_pcm_operations() {
    // Construct 4-frame stereo 48kHz PCM16, encode WAV, inspect, downmix & resample to 16kHz mono
    std::vector<uint8_t> stereo_48k;
    for (int i = 0; i < 6; ++i) {
        int16_t l = static_cast<int16_t>(1000 * (i + 1));
        int16_t r = static_cast<int16_t>(1000 * (i + 1));
        stereo_48k.push_back(static_cast<uint8_t>(l & 0xFF));
        stereo_48k.push_back(static_cast<uint8_t>((l >> 8) & 0xFF));
        stereo_48k.push_back(static_cast<uint8_t>(r & 0xFF));
        stereo_48k.push_back(static_cast<uint8_t>((r >> 8) & 0xFF));
    }
    auto wav = encode_wav_pcm16(stereo_48k.data(), stereo_48k.size(), 48000, 2);
    wp_error_t err{};
    wp_error_init(&err);
    auto info = inspect_audio_bytes(wav.data(), wav.size(), "sample.wav", WP_AUDIO_WAV, false, 0, 0, &err);
    assert(info.has_value());
    assert(info->format == WP_AUDIO_WAV);
    assert(info->sample_rate_hz == 48000);
    assert(info->channels == 2);

    std::vector<uint8_t> out_pcm;
    uint32_t out_rate = 0;
    uint16_t out_ch = 0;
    assert(prepare_pcm16(
        wav.data(), wav.size(), WP_AUDIO_WAV, 48000, 2, 16000, 1, 16000, out_pcm, out_rate, out_ch, &err
    ));
    assert(out_rate == 16000 && out_ch == 1);
    assert(out_pcm.size() == 4);  // 6 frames / 3 = 2 mono frames = 4 bytes

    auto shdr = streaming_wav_header(16000, 1);
    assert(shdr.size() == 44 && std::memcmp(shdr.data(), "RIFF", 4) == 0);
    wp_error_reset(&err);
}

void test_s3_protobuf_and_webchannel() {
    wp_error_t err{};
    wp_error_init(&err);
    auto init = encode_s3_init_request("zh-TW", WP_AUDIO_WAV, 16000, 1, {}, kGeminiS3Service, kGeminiS3AppId, &err);
    assert(init.has_value() && !init->empty());
    assert(normalize_gemini_language("zh-TW") == "cmn-Hant-TW");
    assert(normalize_gemini_language("zh-HK") == "yue-Hant-HK");

    auto chunk = encode_s3_audio_chunk(reinterpret_cast<const uint8_t *>("abc"), 3);
    auto eod = encode_s3_end_of_data();
    assert(!chunk.empty() && !eod.empty());

    // Build a synthetic S3Response with status=1 and final text "hello world"
    // S3Response: field 1=1, field 1253625 -> { field 1 -> { field 2=0, field 3 -> { field 3 -> { field 1="hello world" } } } }
    std::vector<uint8_t> hyp = {0x0A, 0x0B};
    hyp.insert(hyp.end(), {'h', 'e', 'l', 'l', 'o', ' ', 'w', 'o', 'r', 'l', 'd'});
    std::vector<uint8_t> fin_c = {0x1A, static_cast<uint8_t>(hyp.size())};
    fin_c.insert(fin_c.end(), hyp.begin(), hyp.end());
    std::vector<uint8_t> bgn = {0x10, 0x00, 0x1A, static_cast<uint8_t>(fin_c.size())};
    bgn.insert(bgn.end(), fin_c.begin(), fin_c.end());
    std::vector<uint8_t> recog = {0x0A, static_cast<uint8_t>(bgn.size())};
    recog.insert(recog.end(), bgn.begin(), bgn.end());
    // Tag (1253625 << 3) | 2 = 10029002 -> varint
    std::vector<uint8_t> s3_resp = {0x08, 0x01, 0xCA, 0x8F, 0xE4, 0x04, static_cast<uint8_t>(recog.size())};
    s3_resp.insert(s3_resp.end(), recog.begin(), recog.end());

    auto dec = decode_s3_response(s3_resp.data(), s3_resp.size(), &err);
    assert(dec.has_value());
    assert(dec->status == 1);
    assert(dec->has_event && dec->event_kind == WP_TRANSCRIBE_FINAL);
    assert(dec->text == "hello world");

    auto sap = build_sapisidhash({{"SAPISID", "secret-sid"}}, "https://gemini.google.com", 1700000000LL);
    assert(sap.has_value() && sap->starts_with("SAPISIDHASH 1700000000_"));

    WebChannelFrameDecoder wc;
    std::string b64s3 = b64_enc(s3_resp.data(), s3_resp.size());
    std::string frame_json = "[[1,[\"" + b64s3 + "\"]]]";
    std::string stream_chunk = std::to_string(frame_json.size()) + "\n" + frame_json;
    auto frames = wc.feed(stream_chunk);
    assert(frames.size() == 1);
    auto payloads = extract_s3_payloads_from_webchannel_json(frames[0]);
    assert(payloads.size() == 1 && payloads[0] == s3_resp);
    wp_error_reset(&err);
}

void test_loopback_ws_speech_engines() {
    // 1. ChatGPT Dictation WS
    LoopbackWsServer gpt_srv([](int fd, const std::string &req) {
        assert(req.find("/backend-api/dictation/v2/stream") != std::string::npos);
        upgrade_ws(fd, req);
        uint8_t op = 0;
        std::string msg;
        assert(read_client_ws_frame(fd, op, msg));
        assert(msg.find("session.start") != std::string::npos);
        send_ws_text(fd, R"({"type":"session.started"})");
        while (read_client_ws_frame(fd, op, msg)) {
            if (op == 8) break;
            if (msg.find("audio.append") != std::string::npos) {
                send_ws_text(fd, R"({"type":"transcript.segment","utterance_id":"u1","revision":1,"text":"mer"})");
            } else if (msg.find("session.close") != std::string::npos) {
                send_ws_text(fd, R"({"type":"transcript.final","utterance_id":"u1","revision":2,"text":"merhaba"})");
                send_ws_text(fd, R"({"type":"session.done"})");
                break;
            }
        }
    });

    SpeechAuthContext gpt_auth;
    gpt_auth.provider = WP_PROVIDER_CHATGPT;
    gpt_auth.origin = gpt_srv.origin();
    gpt_auth.access_token = "tok-gpt";
    wp_transport_config_init(&gpt_auth.transport_cfg);
    gpt_auth.transport_cfg.allow_private_ips = 1;

    wp_audio_config_t acfg{};
    wp_audio_config_init(&acfg);
    assert(acfg.struct_size == sizeof(wp_audio_config_t));
    acfg.format = WP_AUDIO_PCM16;
    acfg.sample_rate_hz = 16000;
    acfg.channels = 1;
    std::vector<uint8_t> pcm_bytes(64, 0);
    struct Cap {
        int count = 0;
        int64_t last_rev = -1;
        int64_t expires_at_ms = -1;
        bool saw_struct_size = false;
    } cap;
    std::string out_json;
    wp_error_t err{};
    wp_error_init(&err);
    assert(transcribe_audio_bytes(
        gpt_auth,
        pcm_bytes.data(),
        pcm_bytes.size(),
        &acfg,
        [](const wp_transcription_event_t *ev, void *ud) {
            auto *c = static_cast<Cap *>(ud);
            ++c->count;
            if (ev->struct_size == sizeof(wp_transcription_event_t)) c->saw_struct_size = true;
            if (ev->revision >= 0) c->last_rev = ev->revision;
            if (ev->session_expires_at_ms >= 0) c->expires_at_ms = ev->session_expires_at_ms;
        },
        &cap,
        nullptr,
        out_json,
        &err
    ) == WP_OK);
    assert(cap.saw_struct_size);
    assert(cap.last_rev == 2);
    assert(out_json.find("merhaba") != std::string::npos);
    assert(cap.count >= 2);
    wp_error_reset(&err);

    // 2. Grok STT WS
    LoopbackWsServer grok_srv([](int fd, const std::string &req) {
        assert(req.find("/ws/v1/stt") != std::string::npos);
        upgrade_ws(fd, req);
        send_ws_text(fd, R"({"type":"transcript.created"})");
        uint8_t op = 0;
        std::string msg;
        while (read_client_ws_frame(fd, op, msg)) {
            if (op == 8) break;
            if (op == 2) {
                send_ws_text(fd, R"({"type":"transcript.partial","text":"selam","is_final":false})");
            } else if (msg.find("audio.done") != std::string::npos) {
                send_ws_text(fd, R"({"type":"transcript.done","text":"selam dunya"})");
                break;
            }
        }
    });

    SpeechAuthContext grok_auth;
    grok_auth.provider = WP_PROVIDER_GROK;
    grok_auth.origin = grok_srv.origin();
    wp_transport_config_init(&grok_auth.transport_cfg);
    grok_auth.transport_cfg.allow_private_ips = 1;
    out_json.clear();
    assert(transcribe_audio_bytes(
        grok_auth, pcm_bytes.data(), pcm_bytes.size(), &acfg, nullptr, nullptr, nullptr, out_json, &err
    ) == WP_OK);
    assert(out_json.find("selam dunya") != std::string::npos);
    wp_error_reset(&err);
}

void test_audio_limits_validate_and_lifecycle_events() {
    wp_owned_str_t lim{};
    wp_error_t err{};
    wp_error_init(&err);
    assert(wp_audio_limits_for_provider(WP_PROVIDER_CHATGPT, &lim, &err) == WP_OK);
    std::string raw(lim.data, lim.len);
    wp_owned_str_free(&lim);
    assert(raw.find("\"max_buffer_bytes\":4194304") != std::string::npos);
    assert(raw.find("\"session_ttl_ms\":300000") != std::string::npos);
    assert(raw.find("\"file\":{") != std::string::npos);
    assert(raw.find("\"stream\":{") != std::string::npos);
    assert(raw.find("\"limit_kinds\":{") != std::string::npos);
    assert(raw.find("\"supported_languages\":null") != std::string::npos);
    assert(raw.find("\"supports_auto_language\":true") != std::string::npos);
    assert(std::string(wp_capability_name(WP_CAP_TEMPORARY_MULTI_TURN)) == "temporary_multi_turn");

    // Validate rejects unsupported format (opus) on ChatGPT, accepts valid PCM16.
    std::vector<uint8_t> pcm(64, 0);
    wp_owned_str_t info{};
    assert(wp_audio_validate_for_provider(
        WP_PROVIDER_CHATGPT, pcm.data(), pcm.size(), wp_str_view_t{"a.pcm", 5}, WP_AUDIO_PCM16,
        16000, 1, &info, &err
    ) == WP_OK);
    wp_owned_str_free(&info);
    assert(wp_audio_validate_for_provider(
        WP_PROVIDER_CHATGPT, pcm.data(), pcm.size(), wp_str_view_t{"a.opus", 6}, WP_AUDIO_OPUS,
        16000, 1, &info, &err
    ) == WP_ERR_AUDIO_VALIDATION);
    wp_owned_str_free(&info);
    wp_error_reset(&err);

    // ChatGPT server.stop_requested + session.expires_at_ms
    LoopbackWsServer stop_srv([](int fd, const std::string &req) {
        upgrade_ws(fd, req);
        uint8_t op = 0;
        std::string msg;
        while (read_client_ws_frame(fd, op, msg)) {
            if (op == 8) break;
            if (msg.find("session.start") != std::string::npos) {
                send_ws_text(fd, R"({"type":"session.started","session":{"expires_at_ms":1900000000000}})");
            } else if (msg.find("session.close") != std::string::npos) {
                send_ws_text(fd, R"({"type":"server.stop_requested"})");
                break;
            }
        }
    });
    SpeechAuthContext gpt_auth;
    gpt_auth.provider = WP_PROVIDER_CHATGPT;
    gpt_auth.origin = stop_srv.origin();
    gpt_auth.access_token = "tok-stop";
    wp_transport_config_init(&gpt_auth.transport_cfg);
    gpt_auth.transport_cfg.allow_private_ips = 1;
    wp_audio_config_t acfg{};
    wp_audio_config_init(&acfg);
    acfg.timeout_ms = 5000;
    struct StopCap {
        int64_t exp = -1;
        bool saw_stop = false;
    } scap;
    std::string out_json;
    assert(transcribe_audio_bytes(
        gpt_auth, pcm.data(), pcm.size(), &acfg,
        [](const wp_transcription_event_t *ev, void *ud) {
            auto *c = static_cast<StopCap *>(ud);
            if (ev->session_expires_at_ms >= 0) c->exp = ev->session_expires_at_ms;
            if (ev->kind == WP_TRANSCRIBE_SERVER_STOP_REQUESTED) c->saw_stop = true;
        },
        &scap, nullptr, out_json, &err
    ) == WP_OK);
    assert(scap.exp == 1900000000000LL);
    assert(scap.saw_stop);

    // Grok timestamps + detected language
    LoopbackWsServer grok_ts_srv([](int fd, const std::string &req) {
        upgrade_ws(fd, req);
        send_ws_text(fd, R"({"type":"transcript.created"})");
        uint8_t op = 0;
        std::string msg;
        while (read_client_ws_frame(fd, op, msg)) {
            if (op == 8) break;
            if (op == 2) {
                send_ws_text(fd, R"({"type":"transcript.partial","text":"merhaba","start":1.25,"duration":0.5,"language":"tr","is_final":true,"speech_final":true})");
            } else if (msg.find("audio.done") != std::string::npos) {
                send_ws_text(fd, R"({"type":"transcript.done","text":"merhaba","duration":1.75})");
                break;
            }
        }
    });
    SpeechAuthContext grok_auth;
    grok_auth.provider = WP_PROVIDER_GROK;
    grok_auth.origin = grok_ts_srv.origin();
    wp_transport_config_init(&grok_auth.transport_cfg);
    grok_auth.transport_cfg.allow_private_ips = 1;
    struct GrokCap {
        int64_t start_ms = -1;
        int64_t dur_ms = -1;
        std::string lang;
    } gcap;
    out_json.clear();
    assert(transcribe_audio_bytes(
        grok_auth, pcm.data(), pcm.size(), &acfg,
        [](const wp_transcription_event_t *ev, void *ud) {
            auto *c = static_cast<GrokCap *>(ud);
            if (ev->audio_start_ms >= 0) c->start_ms = ev->audio_start_ms;
            if (ev->audio_duration_ms >= 0) c->dur_ms = ev->audio_duration_ms;
            if (ev->language.data && ev->language.len > 0) c->lang.assign(ev->language.data, ev->language.len);
        },
        &gcap, nullptr, out_json, &err
    ) == WP_OK);
    assert(gcap.start_ms == 1250);
    assert(gcap.dur_ms == 1750);
    assert(gcap.lang == "tr");

    // Unexpected close before finish emits WP_TRANSCRIBE_DISCONNECTED
    LoopbackWsServer drop_srv([](int fd, const std::string &req) {
        upgrade_ws(fd, req);
        uint8_t op = 0;
        std::string msg;
        if (read_client_ws_frame(fd, op, msg)) {
            send_ws_text(fd, R"({"type":"session.started"})");
            uint8_t close_frame[2] = {0x88, 0x00};
            ::send(fd, close_frame, 2, 0);
        }
    });
    SpeechAuthContext drop_auth = gpt_auth;
    drop_auth.origin = drop_srv.origin();
    bool saw_disc = false;
    auto sess = create_speech_session(
        drop_auth, &acfg,
        [](const wp_transcription_event_t *ev, void *ud) {
            if (ev->kind == WP_TRANSCRIBE_DISCONNECTED) *static_cast<bool *>(ud) = true;
        },
        &saw_disc, nullptr, &err
    );
    assert(sess != nullptr);
    std::string ignored;
    assert(sess->finish(ignored, &err) != WP_OK);
    assert(saw_disc);
    wp_error_reset(&err);
}

void test_client_audio_limits_parity_and_grok_speech_final() {
    auto rt = wp::Runtime::create().value();
    const wp_provider_type_t providers[] = {
        WP_PROVIDER_CHATGPT,
        WP_PROVIDER_CLAUDE,
        WP_PROVIDER_GEMINI,
        WP_PROVIDER_GROK,
    };
    for (wp_provider_type_t p : providers) {
        std::vector<std::pair<std::string_view, std::string_view>> cookies;
        if (p == WP_PROVIDER_CHATGPT) cookies.emplace_back("__Secure-next-auth.session-token", "tok");
        else if (p == WP_PROVIDER_CLAUDE) cookies.emplace_back("sessionKey", "sk-ant-sid");
        else if (p == WP_PROVIDER_GEMINI) cookies.emplace_back("__Secure-1PSID", "psid");
        else cookies.emplace_back("sso", "sso-tok");

        wp_transport_vtable_t vtable{};
        vtable.struct_size = sizeof(vtable);
        vtable.request_buffered = [](void *, const wp_http_request_t *, wp_http_response_t *out, wp_error_t *) -> wp_status_t {
            static constexpr const char kBody[] = R"({"accessToken":"tok"})";
            auto *buf = static_cast<uint8_t *>(std::malloc(sizeof(kBody)));
            std::memcpy(buf, kBody, sizeof(kBody));
            out->status_code = 200;
            out->body.data = buf;
            out->body.len = sizeof(kBody) - 1;
            out->body.free_fn_ = [](void *, void *ptr) { std::free(ptr); };
            return WP_OK;
        };
        wp_client_options_t copts{};
        wp_client_options_init(&copts);
        copts.custom_transport = &vtable;
        auto acc = wp::Account::from_cookies(rt, p, cookies).value();
        auto cli = wp::WebAIProvider<>::create(rt, acc, &copts).value();
        // Verify wp_audio_limits(client) returns the full v3.3.0 structured limits JSON
        // matching wp_audio_limits_for_provider(p), even before remote open for Gemini/Claude/Grok.
        if (p == WP_PROVIDER_CHATGPT) {
            assert(cli.open().has_value());
            wp_owned_str_t c_lim{}, p_lim{};
            wp_error_t err{};
            wp_error_init(&err);
            assert(wp_audio_limits(cli.raw(), &c_lim, &err) == WP_OK);
            assert(wp_audio_limits_for_provider(p, &p_lim, &err) == WP_OK);
            std::string_view cs(c_lim.data, c_lim.len);
            std::string_view ps(p_lim.data, p_lim.len);
            assert(cs == ps);
            assert(cs.find("\"limit_kinds\"") != std::string_view::npos);
            assert(cs.find("\"session_ttl_ms\"") != std::string_view::npos);
            wp_owned_str_free(&c_lim);
            wp_owned_str_free(&p_lim);
            wp_error_reset(&err);
            assert(cli.close().has_value());
        } else {
            wp_owned_str_t p_lim{};
            wp_error_t err{};
            wp_error_init(&err);
            assert(wp_audio_limits_for_provider(p, &p_lim, &err) == WP_OK);
            std::string_view ps(p_lim.data, p_lim.len);
            assert(ps.find("\"limit_kinds\"") != std::string_view::npos);
            wp_owned_str_free(&p_lim);
            wp_error_reset(&err);
        }
    }

    // Grok multi-chunk is_final=true, speech_final=false followed by speech_final=true
    // must preserve chunk_ text instead of discarding it.
    LoopbackWsServer grok_srv([](int fd, const std::string &req) {
        upgrade_ws(fd, req);
        send_ws_text(fd, R"({"type":"transcript.created"})");
        send_ws_text(fd, R"({"type":"transcript.partial","text":"first part","is_final":true,"speech_final":false})");
        send_ws_text(fd, R"({"type":"transcript.partial","text":"second part","is_final":true,"speech_final":true})");
        send_ws_text(fd, R"({"type":"transcript.done","text":""})");
        uint8_t op = 0;
        std::string msg;
        while (read_client_ws_frame(fd, op, msg)) {
            if (op == 8 || msg.find("audio.done") != std::string::npos) break;
        }
    });
    wp_audio_config_t acfg{};
    wp_audio_config_init(&acfg);
    SpeechAuthContext gauth{};
    gauth.provider = WP_PROVIDER_GROK;
    gauth.origin = grok_srv.origin();
    wp_transport_config_init(&gauth.transport_cfg);
    gauth.transport_cfg.allow_private_ips = 1;
    wp_error_t err{};
    wp_error_init(&err);
    auto gsess = create_speech_session(gauth, &acfg, nullptr, nullptr, nullptr, &err);
    assert(gsess != nullptr);
    std::string gres;
    assert(gsess->finish(gres, &err) == WP_OK);
    assert(gres.find("first part second part") != std::string::npos);
    wp_error_reset(&err);

    // Grok duplicate is_final=true + speech_final=true with identical/cumulative text
    // must not duplicate the utterance.
    LoopbackWsServer grok_dup_srv([](int fd, const std::string &req) {
        upgrade_ws(fd, req);
        send_ws_text(fd, R"({"type":"transcript.created"})");
        send_ws_text(fd, R"({"type":"transcript.partial","text":"Hello world, audio test","is_final":true,"speech_final":false})");
        send_ws_text(fd, R"({"type":"transcript.partial","text":"Hello world, audio test","is_final":true,"speech_final":true})");
        send_ws_text(fd, R"({"type":"transcript.done","text":""})");
        uint8_t op = 0;
        std::string msg;
        while (read_client_ws_frame(fd, op, msg)) {
            if (op == 8 || msg.find("audio.done") != std::string::npos) break;
        }
    });
    gauth.origin = grok_dup_srv.origin();
    auto gsess2 = create_speech_session(gauth, &acfg, nullptr, nullptr, nullptr, &err);
    assert(gsess2 != nullptr);
    std::string gres2;
    assert(gsess2->finish(gres2, &err) == WP_OK);
    assert(gres2.find("\"text\":\"Hello world, audio test\"") != std::string::npos);
    wp_error_reset(&err);

    // Claude progressive TranscriptText revisions within one utterance replace the prior prefix
    // (including UTF-8 Turkish/Cyrillic case changes), while non-prefix words and a new utterance
    // after TranscriptEndpoint append cleanly.
    LoopbackWsServer claude_prog_srv([](int fd, const std::string &req) {
        upgrade_ws(fd, req);
        send_ws_text(fd, R"({"type":"TranscriptText","text":"Hello"})");
        send_ws_text(fd, R"({"type":"TranscriptText","text":"Hello World,"})");
        send_ws_text(fd, R"({"type":"TranscriptText","text":"Hello World, audio test."})");
        send_ws_text(fd, R"({"type":"TranscriptEndpoint"})");
        send_ws_text(fd, "{\"type\":\"TranscriptText\",\"text\":\"istanbul \\u015fehrinde\"}");
        send_ws_text(fd, "{\"type\":\"TranscriptText\",\"text\":\"\\u0130stanbul \\u015fehrinde, g\\u00fczel.\"}");
        send_ws_text(fd, R"({"type":"TranscriptEndpoint"})");
        send_ws_text(fd, "{\"type\":\"TranscriptText\",\"text\":\"\\u043f\\u0440\\u0438\\u0432\\u0435\\u0442\"}");
        send_ws_text(fd, "{\"type\":\"TranscriptText\",\"text\":\"\\u041f\\u0440\\u0438\\u0432\\u0435\\u0442, \\u043c\\u0438\\u0440!\"}");
        send_ws_text(fd, R"({"type":"TranscriptEndpoint"})");
        send_ws_text(fd, R"({"type":"TranscriptText","text":"car"})");
        send_ws_text(fd, R"({"type":"TranscriptText","text":"carpet"})");
        send_ws_text(fd, R"({"type":"TranscriptStreamEnd","outcome":"completed"})");
        uint8_t op = 0;
        std::string msg;
        while (read_client_ws_frame(fd, op, msg)) {
            if (op == 8 || msg.find("CloseStream") != std::string::npos) break;
        }
    });
    SpeechAuthContext cauth{};
    cauth.provider = WP_PROVIDER_CLAUDE;
    cauth.origin = claude_prog_srv.origin();
    wp_transport_config_init(&cauth.transport_cfg);
    cauth.transport_cfg.allow_private_ips = 1;
    auto csess = create_speech_session(cauth, &acfg, nullptr, nullptr, nullptr, &err);
    assert(csess != nullptr);
    std::string cres;
    assert(csess->finish(cres, &err) == WP_OK);
    const std::string expected_claude =
        "\"text\":\"Hello World, audio test. "
        "\xC4\xB0stanbul \xC5\x9F" "ehrinde, g\xC3\xBCzel. "
        "\xD0\x9F\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1\x82, \xD0\xBC\xD0\xB8\xD1\x80! "
        "car carpet\"";
    assert(cres.find(expected_claude) != std::string::npos);
    wp_error_reset(&err);
}

void test_gemini_uplink_batching_cap() {
    // Minimal multi-connection loopback HTTP server for WebChannel v8.
    int lfd = ::socket(AF_INET, SOCK_STREAM, 0);
    assert(lfd >= 0);
    int yes = 1;
    ::setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    assert(::bind(lfd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) == 0);
    assert(::listen(lfd, 16) == 0);
    socklen_t alen = sizeof(addr);
    assert(::getsockname(lfd, reinterpret_cast<sockaddr *>(&addr), &alen) == 0);
    const std::string origin = "http://127.0.0.1:" + std::to_string(ntohs(addr.sin_port));

    // Build synthetic S3Response: status=1, final="batched ok"
    std::vector<uint8_t> hyp = {0x0A, 0x0A};
    hyp.insert(hyp.end(), {'b', 'a', 't', 'c', 'h', 'e', 'd', ' ', 'o', 'k'});
    std::vector<uint8_t> fin_c = {0x1A, static_cast<uint8_t>(hyp.size())};
    fin_c.insert(fin_c.end(), hyp.begin(), hyp.end());
    std::vector<uint8_t> bgn = {0x10, 0x00, 0x1A, static_cast<uint8_t>(fin_c.size())};
    bgn.insert(bgn.end(), fin_c.begin(), fin_c.end());
    std::vector<uint8_t> recog = {0x0A, static_cast<uint8_t>(bgn.size())};
    recog.insert(recog.end(), bgn.begin(), bgn.end());
    std::vector<uint8_t> s3_resp = {
        0x08, 0x01, 0xCA, 0x8F, 0xE4, 0x04, static_cast<uint8_t>(recog.size())
    };
    s3_resp.insert(s3_resp.end(), recog.begin(), recog.end());
    const std::string dl_json = "[[1,[\"" + b64_enc(s3_resp.data(), s3_resp.size()) + "\"]]]";
    const std::string dl_payload = std::to_string(dl_json.size()) + "\n" + dl_json;

    // 700 KiB raw PCM16 -> 11 chunks of 64 KiB + 1 end-of-data = 12 frames after init(2) => 14 total.
    constexpr size_t kPcmBytes = 700u * 1024u;
    constexpr int kExpectedTotalFrames = 14;

    std::atomic<bool> stop{false};
    std::mutex mu;
    std::condition_variable cv;
    int total_frames = 0;
    std::vector<std::pair<int, int>> batches;  // (ofs, count)

    auto parse_int_param = [](const std::string &body, const std::string &key) -> int {
        const std::string needle = key + "=";
        size_t pos = body.find(needle);
        while (pos != std::string::npos) {
            if (pos == 0 || body[pos - 1] == '&') break;
            pos = body.find(needle, pos + 1);
        }
        if (pos == std::string::npos) return -1;
        pos += needle.size();
        size_t end = body.find('&', pos);
        return std::stoi(body.substr(pos, end == std::string::npos ? end : end - pos));
    };

    auto send_all = [](int fd, const std::string &s) {
        size_t off = 0;
        while (off < s.size()) {
            ssize_t n = ::send(fd, s.data() + off, s.size() - off, MSG_NOSIGNAL);
            if (n <= 0) break;
            off += static_cast<size_t>(n);
        }
    };

    std::vector<std::thread> workers;
    std::thread accept_thr([&]() {
        while (!stop.load(std::memory_order_acquire)) {
            int cfd = ::accept(lfd, nullptr, nullptr);
            if (cfd < 0) break;
            workers.emplace_back([&, cfd]() {
                std::string buf;
                char tmp[4096];
                size_t hdr_end = std::string::npos;
                while ((hdr_end = buf.find("\r\n\r\n")) == std::string::npos) {
                    ssize_t n = ::recv(cfd, tmp, sizeof(tmp), 0);
                    if (n <= 0) {
                        ::close(cfd);
                        return;
                    }
                    buf.append(tmp, static_cast<size_t>(n));
                }
                const std::string head = buf.substr(0, hdr_end);
                std::string head_lo = head;
                for (char &ch : head_lo) {
                    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                }
                if (head_lo.find("expect: 100-continue") != std::string::npos) {
                    send_all(cfd, "HTTP/1.1 100 Continue\r\n\r\n");
                }
                size_t clen = 0;
                size_t cl_pos = head_lo.find("content-length:");
                if (cl_pos != std::string::npos) {
                    cl_pos += 15;
                    while (cl_pos < head_lo.size() && head_lo[cl_pos] == ' ') ++cl_pos;
                    clen = std::stoul(head_lo.substr(cl_pos));
                }
                std::string body = buf.substr(hdr_end + 4);
                while (body.size() < clen) {
                    ssize_t n = ::recv(cfd, tmp, sizeof(tmp), 0);
                    if (n <= 0) break;
                    body.append(tmp, static_cast<size_t>(n));
                }

                if (head.rfind("GET ", 0) == 0) {
                    {
                        std::unique_lock<std::mutex> lk(mu);
                        cv.wait_for(lk, std::chrono::seconds(5), [&]() {
                            return stop.load() || total_frames >= kExpectedTotalFrames;
                        });
                    }
                    std::string resp =
                        "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\n"
                        "Content-Length: " + std::to_string(dl_payload.size()) +
                        "\r\nConnection: close\r\n\r\n" + dl_payload;
                    send_all(cfd, resp);
                } else if (body.find("count=0") != std::string::npos) {
                    const std::string hs_json = R"([[0,["c","sid123","",8]]])";
                    const std::string hs_body = std::to_string(hs_json.size()) + "\n" + hs_json;
                    std::string resp =
                        "HTTP/1.1 200 OK\r\nx-http-session-id: gsid123\r\n"
                        "Content-Length: " + std::to_string(hs_body.size()) +
                        "\r\nConnection: close\r\n\r\n" + hs_body;
                    send_all(cfd, resp);
                } else {
                    const int cnt = parse_int_param(body, "count");
                    const int ofs = parse_int_param(body, "ofs");
                    {
                        std::lock_guard<std::mutex> lk(mu);
                        batches.emplace_back(ofs, cnt);
                        total_frames += cnt;
                    }
                    cv.notify_all();
                    const std::string ack = "1\n1\n";
                    std::string resp =
                        "HTTP/1.1 200 OK\r\nContent-Length: " + std::to_string(ack.size()) +
                        "\r\nConnection: close\r\n\r\n" + ack;
                    send_all(cfd, resp);
                }
                ::close(cfd);
            });
        }
    });

    std::vector<uint8_t> pcm(kPcmBytes, 0);
    SpeechAuthContext auth;
    auth.provider = WP_PROVIDER_GEMINI;
    auth.origin = origin;
    auth.cookies = {{"SAPISID", "sid-test"}};
    wp_transport_config_init(&auth.transport_cfg);
    auth.transport_cfg.allow_private_ips = 1;

    wp_audio_config_t acfg{};
    wp_audio_config_init(&acfg);
    acfg.format = WP_AUDIO_PCM16;
    acfg.sample_rate_hz = 16000;
    acfg.channels = 1;
    acfg.timeout_ms = 5000;

    wp_error_t err{};
    wp_error_init(&err);
    std::string out_json;
    wp_status_t rc = transcribe_audio_bytes(
        auth, pcm.data(), pcm.size(), &acfg, nullptr, nullptr, nullptr, out_json, &err
    );
    stop.store(true, std::memory_order_release);
    cv.notify_all();
    ::shutdown(lfd, SHUT_RDWR);
    ::close(lfd);
    accept_thr.join();
    for (auto &t : workers) t.join();

    assert(rc == WP_OK);
    assert(out_json.find("batched ok") != std::string::npos);
    // Init batch (2 frames) + at least 4 bounded audio batches (700 KiB / <=256 KiB per POST).
    assert(batches.size() >= 5);
    assert(total_frames == kExpectedTotalFrames);
    int expected_ofs = 0;
    for (const auto &[ofs, cnt] : batches) {
        assert(ofs == expected_ofs);
        assert(cnt >= 1 && cnt <= 16);
        expected_ofs += cnt;
    }
    assert(expected_ofs == kExpectedTotalFrames);
    wp_error_reset(&err);
}

}  // namespace

int main() {
    test_audio_pcm_operations();
    test_s3_protobuf_and_webchannel();
    test_loopback_ws_speech_engines();
    test_audio_limits_validate_and_lifecycle_events();
    test_client_audio_limits_parity_and_grok_speech_final();
    test_gemini_uplink_batching_cap();
    std::cout << "All native audio & speech engine tests passed." << std::endl;
    return 0;
}
