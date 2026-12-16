#include "core/audio/s3_protobuf.hpp"

#include <openssl/sha.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

#include "core/error.hpp"
#include "core/json/json.hpp"
#include "core/sentinel/sentinel.h"

namespace wp::core::audio {

namespace {

void pb_append_varint(std::vector<std::uint8_t> &out, std::uint64_t val) {
    while (true) {
        auto byte = static_cast<std::uint8_t>(val & 0x7FU);
        val >>= 7U;
        if (val != 0) {
            out.push_back(static_cast<std::uint8_t>(byte | 0x80U));
        } else {
            out.push_back(byte);
            break;
        }
    }
}

void pb_append_tag(std::vector<std::uint8_t> &out, std::uint32_t field, std::uint32_t wire) {
    pb_append_varint(out, (static_cast<std::uint64_t>(field) << 3U) | wire);
}

void pb_append_uint(std::vector<std::uint8_t> &out, std::uint32_t field, std::uint64_t val) {
    pb_append_tag(out, field, 0U);
    pb_append_varint(out, val);
}

void pb_append_bytes(
    std::vector<std::uint8_t> &out,
    std::uint32_t field,
    const std::uint8_t *payload,
    std::size_t len
) {
    pb_append_tag(out, field, 2U);
    pb_append_varint(out, len);
    if (payload != nullptr && len > 0) {
        out.insert(out.end(), payload, payload + len);
    }
}

void pb_append_vec(
    std::vector<std::uint8_t> &out, std::uint32_t field, const std::vector<std::uint8_t> &payload
) {
    pb_append_bytes(out, field, payload.data(), payload.size());
}

void pb_append_str(std::vector<std::uint8_t> &out, std::uint32_t field, std::string_view text) {
    pb_append_bytes(out, field, reinterpret_cast<const std::uint8_t *>(text.data()), text.size());
}

void pb_append_float(std::vector<std::uint8_t> &out, std::uint32_t field, float value) {
    pb_append_tag(out, field, 5U);
    std::uint32_t bits = 0;
    static_assert(sizeof(bits) == sizeof(value));
    std::memcpy(&bits, &value, sizeof(bits));
    out.push_back(static_cast<std::uint8_t>(bits & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((bits >> 8U) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((bits >> 16U) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((bits >> 24U) & 0xFFU));
}

struct PbField {
    std::uint32_t field_no = 0;
    std::uint8_t wire_type = 0;
    std::uint64_t int_val = 0;
    const std::uint8_t *ptr = nullptr;
    std::size_t len = 0;
};

bool pb_read_varint(
    const std::uint8_t *buf, std::size_t len, std::size_t &pos, std::uint64_t &out, wp_error_t *err
) {
    std::uint64_t result = 0;
    int shift = 0;
    while (pos < len) {
        std::uint8_t byte = buf[pos++];
        result |= static_cast<std::uint64_t>(byte & 0x7FU) << shift;
        if ((byte & 0x80U) == 0U) {
            out = result;
            return true;
        }
        shift += 7;
        if (shift >= 70) break;
    }
    wp::core::set_error(
        err, WP_ERR_TRANSCRIPTION, "Truncated protobuf varint in Gemini speech response", "gemini"
    );
    return false;
}

bool pb_parse(
    const std::uint8_t *buf, std::size_t len, std::vector<PbField> &fields, wp_error_t *err
) {
    fields.clear();
    std::size_t pos = 0;
    while (pos < len) {
        std::uint64_t tag = 0;
        if (!pb_read_varint(buf, len, pos, tag, err)) return false;
        PbField f;
        f.field_no = static_cast<std::uint32_t>(tag >> 3U);
        f.wire_type = static_cast<std::uint8_t>(tag & 0x07U);
        if (f.wire_type == 0) {
            if (!pb_read_varint(buf, len, pos, f.int_val, err)) return false;
        } else if (f.wire_type == 1) {
            if (pos + 8 > len) {
                wp::core::set_error(
                    err, WP_ERR_TRANSCRIPTION, "Truncated fixed64 field in Gemini speech response", "gemini"
                );
                return false;
            }
            f.ptr = buf + pos;
            f.len = 8;
            pos += 8;
        } else if (f.wire_type == 2) {
            std::uint64_t sz = 0;
            if (!pb_read_varint(buf, len, pos, sz, err)) return false;
            if (pos + sz > len) {
                wp::core::set_error(
                    err, WP_ERR_TRANSCRIPTION,
                    "Truncated length-delimited field in Gemini speech response", "gemini"
                );
                return false;
            }
            f.ptr = buf + pos;
            f.len = static_cast<std::size_t>(sz);
            pos += static_cast<std::size_t>(sz);
        } else if (f.wire_type == 5) {
            if (pos + 4 > len) {
                wp::core::set_error(
                    err, WP_ERR_TRANSCRIPTION, "Truncated fixed32 field in Gemini speech response", "gemini"
                );
                return false;
            }
            f.ptr = buf + pos;
            f.len = 4;
            pos += 4;
        } else {
            wp::core::set_error(
                err, WP_ERR_TRANSCRIPTION, "Unsupported protobuf wire type in Gemini speech response",
                "gemini"
            );
            return false;
        }
        fields.push_back(f);
    }
    return true;
}

std::string trim_copy(std::string_view s) {
    std::size_t b = 0;
    while (b < s.size() && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    std::size_t e = s.size();
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
    return std::string(s.substr(b, e - b));
}

bool extract_hypothesis_texts(
    const std::uint8_t *buf,
    std::size_t len,
    std::uint32_t list_field,
    std::vector<std::string> &out,
    wp_error_t *err
) {
    std::vector<PbField> container;
    if (!pb_parse(buf, len, container, err)) return false;
    for (const auto &f : container) {
        if (f.field_no == list_field && f.wire_type == 2) {
            std::vector<PbField> inner;
            if (!pb_parse(f.ptr, f.len, inner, err)) return false;
            for (const auto &tf : inner) {
                if (tf.field_no == 1 && tf.wire_type == 2) {
                    out.emplace_back(reinterpret_cast<const char *>(tf.ptr), tf.len);
                }
            }
        }
    }
    return true;
}

std::optional<std::uint32_t> s3_format_enum(wp_audio_format_t fmt) noexcept {
    switch (fmt) {
        case WP_AUDIO_PCM16:
        case WP_AUDIO_WAV: return 0U;
        case WP_AUDIO_OGG_VORBIS: return 7U;
        case WP_AUDIO_WEBM_OPUS: return 11U;
        case WP_AUDIO_MP4_AAC: return 13U;
        default: return std::nullopt;
    }
}

bool is_printable_text(std::string_view s) noexcept {
    for (unsigned char c : s) {
        if (c < 32 && c != '\t' && c != '\n' && c != '\r') return false;
    }
    return true;
}

}  // namespace

std::string normalize_gemini_language(std::string_view language, std::string_view fallback) {
    std::string raw = trim_copy(language);
    if (raw.empty()) raw = trim_copy(fallback);
    if (raw.empty()) return "en-US";
    std::string low = raw;
    for (char &c : low) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (low == "zh-tw") return "cmn-Hant-TW";
    if (low == "zh-hk") return "yue-Hant-HK";
    return raw;
}

std::optional<std::vector<std::uint8_t>> encode_s3_init_request(
    std::string_view language,
    wp_audio_format_t audio_format,
    std::uint32_t sample_rate_hz,
    std::uint16_t channels,
    std::string_view locale,
    std::string_view service,
    std::string_view app_id,
    wp_error_t *err
) {
    auto fmt_enum = s3_format_enum(audio_format);
    if (!fmt_enum.has_value()) {
        wp::core::set_error(err, WP_ERR_INVALID_ARG, "Unsupported Gemini audio format", "gemini");
        return std::nullopt;
    }
    std::string resolved_lang = normalize_gemini_language(language);
    std::string resolved_locale = normalize_gemini_language(locale.empty() ? resolved_lang : locale);

    std::vector<std::uint8_t> client_info;
    pb_append_str(client_info, 2U, app_id);
    pb_append_str(client_info, 8U, "Web");

    std::vector<std::uint8_t> audio_info;
    pb_append_float(audio_info, 2U, static_cast<float>(sample_rate_hz));
    pb_append_uint(audio_info, 3U, *fmt_enum);
    pb_append_uint(audio_info, 4U, channels);

    std::vector<std::uint8_t> lang_msg;
    pb_append_str(lang_msg, 10U, resolved_lang);

    std::vector<std::uint8_t> recognizer_info;
    pb_append_vec(recognizer_info, 1U, lang_msg);
    pb_append_uint(recognizer_info, 5U, 1U);
    pb_append_uint(recognizer_info, 40U, 1U);
    pb_append_uint(recognizer_info, 41U, 1U);
    pb_append_uint(recognizer_info, 52U, 1U);

    std::vector<std::uint8_t> locale_msg;
    pb_append_str(locale_msg, 1U, resolved_locale);
    std::vector<std::uint8_t> user_info;
    pb_append_vec(user_info, 2U, locale_msg);

    std::vector<std::uint8_t> out;
    pb_append_str(out, 1U, service);
    pb_append_uint(out, 2U, 0U);
    pb_append_vec(out, 293000U, user_info);
    pb_append_vec(out, 293100U, audio_info);
    pb_append_vec(out, 294000U, client_info);
    pb_append_vec(out, 294500U, recognizer_info);
    return out;
}

std::vector<std::uint8_t> encode_s3_audio_chunk(const std::uint8_t *data, std::size_t len) {
    std::vector<std::uint8_t> inner;
    pb_append_bytes(inner, 1U, data, len);
    std::vector<std::uint8_t> out;
    pb_append_vec(out, 293101U, inner);
    return out;
}

std::vector<std::uint8_t> encode_s3_end_of_data() {
    std::vector<std::uint8_t> out;
    pb_append_uint(out, 3U, 1U);
    return out;
}

std::optional<DecodedS3Response> decode_s3_response(
    const std::uint8_t *payload, std::size_t len, wp_error_t *err
) {
    DecodedS3Response res;
    std::vector<PbField> top;
    if (!pb_parse(payload, len, top, err)) return std::nullopt;

    for (const auto &f : top) {
        if (f.field_no == 1 && f.wire_type == 0) {
            res.status = static_cast<int>(f.int_val);
        } else if (f.field_no == 6 && f.wire_type == 2) {
            std::vector<PbField> err_fields;
            if (!pb_parse(f.ptr, f.len, err_fields, err)) return std::nullopt;
            for (const auto &ef : err_fields) {
                if (ef.field_no == 1 && ef.wire_type == 0 && !res.error_code.has_value()) {
                    res.error_code = static_cast<int>(ef.int_val);
                } else if (ef.wire_type == 2 && res.error_message.empty()) {
                    std::string cand = trim_copy(
                        std::string_view(reinterpret_cast<const char *>(ef.ptr), ef.len)
                    );
                    if (!cand.empty() && is_printable_text(cand)) {
                        res.error_message = std::move(cand);
                    }
                }
            }
        } else if (f.field_no == 1253625 && f.wire_type == 2) {
            std::vector<PbField> recog_fields;
            if (!pb_parse(f.ptr, f.len, recog_fields, err)) return std::nullopt;
            for (const auto &rf : recog_fields) {
                if (rf.field_no == 1 && rf.wire_type == 2) {
                    std::optional<int> bgn_status;
                    const std::uint8_t *final_ptr = nullptr;
                    std::size_t final_len = 0;
                    std::vector<std::pair<const std::uint8_t *, std::size_t>> partials;

                    std::vector<PbField> bfields;
                    if (!pb_parse(rf.ptr, rf.len, bfields, err)) return std::nullopt;
                    for (const auto &bf : bfields) {
                        if (bf.field_no == 2 && bf.wire_type == 0) {
                            bgn_status = static_cast<int>(bf.int_val);
                        } else if (bf.field_no == 3 && bf.wire_type == 2) {
                            final_ptr = bf.ptr;
                            final_len = bf.len;
                        } else if (bf.field_no == 4 && bf.wire_type == 2) {
                            partials.emplace_back(bf.ptr, bf.len);
                        }
                    }

                    if (!bgn_status.has_value() || *bgn_status == 0) {
                        if (final_ptr != nullptr) {
                            std::vector<std::string> finals;
                            if (!extract_hypothesis_texts(final_ptr, final_len, 3U, finals, err)) {
                                return std::nullopt;
                            }
                            if (!finals.empty() && !finals[0].empty()) {
                                res.has_event = true;
                                res.event_kind = WP_TRANSCRIBE_FINAL;
                                res.text = trim_copy(finals[0]);
                            }
                        } else if (!partials.empty()) {
                            std::vector<std::string> p14;
                            if (!extract_hypothesis_texts(
                                    partials[0].first, partials[0].second, 14U, p14, err
                                )) {
                                return std::nullopt;
                            }
                            if (!p14.empty() && !p14[0].empty()) {
                                res.has_event = true;
                                res.event_kind = WP_TRANSCRIBE_PARTIAL;
                                res.text = trim_copy(p14[0]);
                            } else {
                                std::string joined;
                                for (const auto &[pptr, plen] : partials) {
                                    std::vector<std::string> items;
                                    if (!extract_hypothesis_texts(pptr, plen, 1U, items, err)) {
                                        return std::nullopt;
                                    }
                                    for (const auto &it : items) joined.append(it);
                                }
                                std::string trimmed = trim_copy(joined);
                                if (!trimmed.empty()) {
                                    res.has_event = true;
                                    res.event_kind = WP_TRANSCRIBE_PARTIAL;
                                    res.text = std::move(trimmed);
                                }
                            }
                        }
                    }
                } else if (rf.field_no == 2 && rf.wire_type == 2 && !res.has_event) {
                    std::vector<PbField> ofields;
                    if (!pb_parse(rf.ptr, rf.len, ofields, err)) return std::nullopt;
                    for (const auto &of : ofields) {
                        if (of.field_no == 1 && of.wire_type == 0 && of.int_val == 0) {
                            res.has_event = true;
                            res.event_kind = WP_TRANSCRIBE_SPEECH_STARTED;
                            break;
                        }
                    }
                }
            }
        }
    }
    return res;
}

std::optional<std::string> build_sapisidhash(
    const std::map<std::string, std::string> &cookies,
    std::string_view origin,
    std::optional<std::int64_t> timestamp
) {
    std::string sapisid;
    for (const char *key : {"SAPISID", "__Secure-3PAPISID", "__Secure-1PAPISID"}) {
        auto it = cookies.find(key);
        if (it != cookies.end()) {
            std::string trimmed = trim_copy(it->second);
            if (!trimmed.empty()) {
                sapisid = std::move(trimmed);
                break;
            }
        }
    }
    if (sapisid.empty()) return std::nullopt;

    std::int64_t ts = timestamp.has_value() ? *timestamp : static_cast<std::int64_t>(std::time(nullptr));
    std::string input = std::to_string(ts) + " " + sapisid + " " + std::string(origin);

    unsigned char digest[SHA_DIGEST_LENGTH]{};
    SHA1(reinterpret_cast<const unsigned char *>(input.data()), input.size(), digest);
    char hex[SHA_DIGEST_LENGTH * 2 + 1]{};
    for (int i = 0; i < SHA_DIGEST_LENGTH; ++i) {
        std::snprintf(hex + i * 2, 3, "%02x", digest[i]);
    }
    return "SAPISIDHASH " + std::to_string(ts) + "_" + std::string(hex, SHA_DIGEST_LENGTH * 2);
}

std::vector<std::string> WebChannelFrameDecoder::feed(std::string_view chunk) {
    std::vector<std::string> frames;
    if (chunk.empty()) return frames;
    buf_.append(chunk);
    std::size_t pos = 0;
    const std::size_t n = buf_.size();

    while (pos < n) {
        while (pos < n && (buf_[pos] == '\r' || buf_[pos] == '\n' || buf_[pos] == ' ')) ++pos;
        if (pos >= n) break;
        std::size_t nl = buf_.find('\n', pos);
        if (nl == std::string::npos) break;

        std::string len_str = trim_copy(std::string_view(buf_.data() + pos, nl - pos));
        bool all_digits = !len_str.empty() &&
                          std::all_of(len_str.begin(), len_str.end(), [](unsigned char c) {
                              return c >= '0' && c <= '9';
                          });
        if (!all_digits) {
            if (buf_[pos] == '[') {
                frames.emplace_back(buf_.data() + pos, n - pos);
                pos = n;
            } else {
                pos = nl + 1;
            }
            break;
        }
        std::size_t frame_len = std::strtoull(len_str.c_str(), nullptr, 10);
        std::size_t body_start = nl + 1;
        std::size_t body_end = body_start + frame_len;
        if (n < body_end) break;
        frames.emplace_back(buf_.data() + body_start, frame_len);
        pos = body_end;
    }

    if (pos >= n) {
        buf_.clear();
    } else if (pos > 0) {
        buf_.erase(0, pos);
    }
    return frames;
}

std::optional<std::string> extract_sid_from_webchannel_json(std::string_view frame_json) {
    auto doc = json::JsonDoc::parse(frame_json);
    if (!doc.has_value() || !yyjson_is_arr(doc->root())) return std::nullopt;
    yyjson_arr_iter it = yyjson_arr_iter_with(doc->root());
    yyjson_val *item = nullptr;
    while ((item = yyjson_arr_iter_next(&it)) != nullptr) {
        if (!yyjson_is_arr(item) || yyjson_arr_size(item) < 2) continue;
        yyjson_val *inner = yyjson_arr_get(item, 1);
        if (!yyjson_is_arr(inner) || yyjson_arr_size(inner) < 2) continue;
        auto tag = json::JsonDoc::as_str(yyjson_arr_get(inner, 0));
        auto sid = json::JsonDoc::as_str(yyjson_arr_get(inner, 1));
        if (tag.has_value() && *tag == "c" && sid.has_value() && !sid->empty()) {
            return std::string(*sid);
        }
    }
    return std::nullopt;
}

std::vector<std::vector<std::uint8_t>> extract_s3_payloads_from_webchannel_json(
    std::string_view frame_json
) {
    std::vector<std::vector<std::uint8_t>> payloads;
    auto doc = json::JsonDoc::parse(frame_json);
    if (!doc.has_value() || !yyjson_is_arr(doc->root())) return payloads;
    yyjson_arr_iter it = yyjson_arr_iter_with(doc->root());
    yyjson_val *item = nullptr;
    while ((item = yyjson_arr_iter_next(&it)) != nullptr) {
        if (!yyjson_is_arr(item) || yyjson_arr_size(item) < 2) continue;
        yyjson_val *inner = yyjson_arr_get(item, 1);
        if (!yyjson_is_arr(inner)) continue;
        yyjson_arr_iter eit = yyjson_arr_iter_with(inner);
        yyjson_val *entry = nullptr;
        while ((entry = yyjson_arr_iter_next(&eit)) != nullptr) {
            auto b64 = json::JsonDoc::as_str(entry);
            if (!b64.has_value() || b64->empty() || *b64 == "noop") continue;
            std::string cleaned(*b64);
            // URL-safe -> standard base64 if needed
            for (char &ch : cleaned) {
                if (ch == '-') ch = '+';
                else if (ch == '_') ch = '/';
            }
            while ((cleaned.size() % 4U) != 0U) cleaned.push_back('=');
            std::size_t cap = sentinel_b64_decoded_bound(cleaned.size());
            std::vector<std::uint8_t> decoded(cap > 0 ? cap : 1);
            std::size_t written = 0;
            if (sentinel_b64_decode(
                    cleaned.data(), cleaned.size(), decoded.data(), decoded.size(), &written
                ) == SENTINEL_OK &&
                written > 0) {
                decoded.resize(written);
                payloads.push_back(std::move(decoded));
            }
        }
    }
    return payloads;
}

}  // namespace wp::core::audio
