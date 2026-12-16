#include <arpa/inet.h>
#include <netinet/in.h>
#include <openssl/evp.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <functional>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "core/audio/audio_pcm.hpp"
#include "core/audio/s3_protobuf.hpp"
#include "core/audio/speech_engines.hpp"
#include "core/sentinel/sentinel.h"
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
    acfg.format = WP_AUDIO_PCM16;
    acfg.sample_rate_hz = 16000;
    acfg.channels = 1;
    std::vector<uint8_t> pcm_bytes(64, 0);
    int event_count = 0;
    std::string out_json;
    wp_error_t err{};
    wp_error_init(&err);
    assert(transcribe_audio_bytes(
        gpt_auth,
        pcm_bytes.data(),
        pcm_bytes.size(),
        &acfg,
        [](const wp_transcription_event_t *, void *ud) { ++(*static_cast<int *>(ud)); },
        &event_count,
        nullptr,
        out_json,
        &err
    ) == WP_OK);
    assert(out_json.find("merhaba") != std::string::npos);
    assert(event_count >= 2);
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

}  // namespace

int main() {
    test_audio_pcm_operations();
    test_s3_protobuf_and_webchannel();
    test_loopback_ws_speech_engines();
    std::cout << "All native audio & speech engine tests passed." << std::endl;
    return 0;
}
