#include "core/audio/audio_pcm.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>

#include "core/error.hpp"

namespace wp::core::audio {

namespace {

std::uint16_t read_u16_le(const std::uint8_t *p) noexcept {
    return static_cast<std::uint16_t>(p[0]) | (static_cast<std::uint16_t>(p[1]) << 8U);
}

std::int16_t read_i16_le(const std::uint8_t *p) noexcept {
    return static_cast<std::int16_t>(read_u16_le(p));
}

std::uint32_t read_u32_le(const std::uint8_t *p) noexcept {
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8U) |
           (static_cast<std::uint32_t>(p[2]) << 16U) |
           (static_cast<std::uint32_t>(p[3]) << 24U);
}

std::int32_t read_i32_le(const std::uint8_t *p) noexcept {
    return static_cast<std::int32_t>(read_u32_le(p));
}

void write_u16_le(std::vector<std::uint8_t> &dst, std::uint16_t v) {
    dst.push_back(static_cast<std::uint8_t>(v & 0xFFU));
    dst.push_back(static_cast<std::uint8_t>((v >> 8U) & 0xFFU));
}

void write_i16_le(std::vector<std::uint8_t> &dst, std::int16_t v) {
    write_u16_le(dst, static_cast<std::uint16_t>(v));
}

void write_u32_le(std::vector<std::uint8_t> &dst, std::uint32_t v) {
    dst.push_back(static_cast<std::uint8_t>(v & 0xFFU));
    dst.push_back(static_cast<std::uint8_t>((v >> 8U) & 0xFFU));
    dst.push_back(static_cast<std::uint8_t>((v >> 16U) & 0xFFU));
    dst.push_back(static_cast<std::uint8_t>((v >> 24U) & 0xFFU));
}

std::string lower_ext(std::string_view filename) {
    auto dot = filename.rfind('.');
    if (dot == std::string_view::npos) return {};
    std::string out(filename.substr(dot));
    for (char &c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

bool parse_wav_chunks(
    const std::uint8_t *data,
    std::size_t len,
    std::uint16_t &out_channels,
    std::uint16_t &out_sample_width,
    std::uint32_t &out_sample_rate,
    std::uint32_t &out_nframes,
    const std::uint8_t *&out_frames,
    std::size_t &out_frames_len,
    wp_error_t *err
) {
    if (data == nullptr || len < 12) {
        wp::core::set_error(err, WP_ERR_AUDIO_VALIDATION, "Invalid WAV audio: too small");
        return false;
    }
    if (std::memcmp(data, "RIFF", 4) != 0 || std::memcmp(data + 8, "WAVE", 4) != 0) {
        wp::core::set_error(err, WP_ERR_AUDIO_VALIDATION, "Invalid WAV audio: missing RIFF/WAVE header");
        return false;
    }

    bool found_fmt = false;
    bool found_data = false;
    std::uint16_t audio_format = 0;
    std::uint16_t bits_per_sample = 0;
    out_channels = 0;
    out_sample_rate = 0;
    out_frames = nullptr;
    out_frames_len = 0;

    std::size_t pos = 12;
    while (pos + 8 <= len) {
        const std::uint8_t *cid = data + pos;
        std::uint32_t csize = read_u32_le(data + pos + 4);
        pos += 8;
        if (pos + csize > len) {
            // Allow clamped data chunk if RIFF header is streaming-sized
            if (std::memcmp(cid, "data", 4) == 0) {
                out_frames = data + pos;
                out_frames_len = len - pos;
                found_data = true;
                break;
            }
            wp::core::set_error(err, WP_ERR_AUDIO_VALIDATION, "Invalid WAV audio: truncated chunk");
            return false;
        }
        if (std::memcmp(cid, "fmt ", 4) == 0) {
            if (csize < 16) {
                wp::core::set_error(err, WP_ERR_AUDIO_VALIDATION, "Invalid WAV fmt chunk");
                return false;
            }
            audio_format = read_u16_le(data + pos);
            out_channels = read_u16_le(data + pos + 2);
            out_sample_rate = read_u32_le(data + pos + 4);
            bits_per_sample = read_u16_le(data + pos + 14);
            found_fmt = true;
        } else if (std::memcmp(cid, "data", 4) == 0) {
            out_frames = data + pos;
            out_frames_len = csize;
            found_data = true;
            if (found_fmt) break;
        }
        pos += csize;
        if (csize & 1U) ++pos;  // RIFF word padding
    }

    if (!found_fmt || !found_data) {
        wp::core::set_error(err, WP_ERR_AUDIO_VALIDATION, "Invalid WAV audio: missing fmt or data chunk");
        return false;
    }
    if (audio_format != 1) {
        wp::core::set_error(err, WP_ERR_AUDIO_VALIDATION, "Compressed WAV codecs are not supported");
        return false;
    }
    if (bits_per_sample != 8 && bits_per_sample != 16 && bits_per_sample != 24 &&
        bits_per_sample != 32) {
        wp::core::set_error(err, WP_ERR_AUDIO_VALIDATION, "Unsupported WAV sample bit depth");
        return false;
    }
    out_sample_width = static_cast<std::uint16_t>(bits_per_sample / 8U);
    if (out_channels == 0 || out_sample_rate == 0 || out_frames_len == 0) {
        wp::core::set_error(err, WP_ERR_AUDIO_VALIDATION, "WAV audio header is invalid or empty");
        return false;
    }
    const std::size_t frame_step =
        static_cast<std::size_t>(out_channels) * static_cast<std::size_t>(out_sample_width);
    if (out_frames_len % frame_step != 0) {
        wp::core::set_error(
            err, WP_ERR_AUDIO_VALIDATION, "WAV audio frames are truncated or misaligned"
        );
        return false;
    }
    out_nframes = static_cast<std::uint32_t>(out_frames_len / frame_step);
    return true;
}

}  // namespace

const char *audio_format_name(wp_audio_format_t fmt) noexcept {
    switch (fmt) {
        case WP_AUDIO_PCM16: return "pcm16";
        case WP_AUDIO_WAV: return "wav";
        case WP_AUDIO_OPUS: return "opus";
        case WP_AUDIO_WEBM_OPUS: return "webm_opus";
        case WP_AUDIO_OGG_VORBIS: return "ogg_vorbis";
        case WP_AUDIO_MP4_AAC: return "mp4_aac";
        default: return "pcm16";
    }
}

wp_audio_format_t detect_audio_format(
    const std::uint8_t *data,
    std::size_t len,
    std::string_view filename,
    wp_audio_format_t hint,
    bool has_explicit_hint
) {
    if (has_explicit_hint) return hint;
    if (data != nullptr) {
        if (len >= 12 && std::memcmp(data, "RIFF", 4) == 0 &&
            std::memcmp(data + 8, "WAVE", 4) == 0) {
            return WP_AUDIO_WAV;
        }
        if (len >= 4 && data[0] == 0x1AU && data[1] == 0x45U && data[2] == 0xDFU &&
            data[3] == 0xA3U) {
            return WP_AUDIO_WEBM_OPUS;
        }
        if (len >= 4 && std::memcmp(data, "OggS", 4) == 0) {
            std::size_t scan = std::min<std::size_t>(len, 128);
            std::string_view prefix(reinterpret_cast<const char *>(data), scan);
            if (prefix.find("OpusHead") != std::string_view::npos) return WP_AUDIO_OPUS;
            return WP_AUDIO_OGG_VORBIS;
        }
        if (len >= 8 && std::memcmp(data + 4, "ftyp", 4) == 0) {
            return WP_AUDIO_MP4_AAC;
        }
    }
    std::string ext = lower_ext(filename);
    if (ext == ".wav" || ext == ".wave") return WP_AUDIO_WAV;
    if (ext == ".pcm" || ext == ".s16le" || ext == ".raw") return WP_AUDIO_PCM16;
    if (ext == ".opus") return WP_AUDIO_OPUS;
    if (ext == ".webm") return WP_AUDIO_WEBM_OPUS;
    if (ext == ".ogg" || ext == ".oga") return WP_AUDIO_OGG_VORBIS;
    if (ext == ".m4a" || ext == ".mp4" || ext == ".aac") return WP_AUDIO_MP4_AAC;
    return WP_AUDIO_PCM16;
}

std::optional<AudioInfo> inspect_audio_bytes(
    const std::uint8_t *data,
    std::size_t len,
    std::string_view filename,
    wp_audio_format_t hint,
    bool has_explicit_hint,
    std::uint32_t sample_rate_hz,
    std::uint16_t channels,
    wp_error_t *err
) {
    if (data == nullptr || len == 0) {
        wp::core::set_error(err, WP_ERR_AUDIO_VALIDATION, "Audio input is empty");
        return std::nullopt;
    }

    wp_audio_format_t fmt =
        detect_audio_format(data, len, filename, hint, has_explicit_hint);
    AudioInfo info;
    info.format = fmt;
    info.size_bytes = len;

    if (fmt == WP_AUDIO_WAV) {
        std::uint16_t ch = 0;
        std::uint16_t sw = 0;
        std::uint32_t rate = 0;
        std::uint32_t nframes = 0;
        const std::uint8_t *frames = nullptr;
        std::size_t flen = 0;
        if (!parse_wav_chunks(data, len, ch, sw, rate, nframes, frames, flen, err)) {
            return std::nullopt;
        }
        info.sample_rate_hz = rate;
        info.channels = ch;
        info.sample_width = sw;
        info.duration_seconds = static_cast<double>(nframes) / static_cast<double>(rate);
        return info;
    }

    if (fmt == WP_AUDIO_PCM16) {
        if (len < 2 || (len % 2U) != 0U) {
            wp::core::set_error(
                err, WP_ERR_AUDIO_VALIDATION, "PCM16 audio must contain an even non-zero number of bytes"
            );
            return std::nullopt;
        }
        std::uint16_t resolved_ch = channels > 0 ? channels : 1;
        std::size_t frame_bytes = static_cast<std::size_t>(resolved_ch) * 2U;
        if ((len % frame_bytes) != 0U) {
            wp::core::set_error(
                err, WP_ERR_AUDIO_VALIDATION, "PCM16 byte length is not aligned to channel count"
            );
            return std::nullopt;
        }
        info.sample_rate_hz = sample_rate_hz;
        info.channels = resolved_ch;
        info.sample_width = 2;
        if (sample_rate_hz > 0) {
            info.duration_seconds =
                static_cast<double>(len) /
                (static_cast<double>(sample_rate_hz) * static_cast<double>(frame_bytes));
        }
        return info;
    }

    info.sample_rate_hz = sample_rate_hz;
    info.channels = channels;
    return info;
}

bool extract_wav_pcm16(
    const std::uint8_t *data,
    std::size_t len,
    std::vector<std::uint8_t> &out_pcm,
    std::uint32_t &out_sample_rate,
    std::uint16_t &out_channels,
    wp_error_t *err
) {
    out_pcm.clear();
    std::uint16_t sample_width = 0;
    std::uint32_t nframes = 0;
    const std::uint8_t *frames = nullptr;
    std::size_t flen = 0;
    if (!parse_wav_chunks(
            data, len, out_channels, sample_width, out_sample_rate, nframes, frames, flen, err
        )) {
        return false;
    }

    if (sample_width == 2) {
        out_pcm.assign(frames, frames + flen);
        return true;
    }
    if (sample_width == 1) {
        out_pcm.reserve(flen * 2U);
        for (std::size_t i = 0; i < flen; ++i) {
            auto s16 = static_cast<std::int16_t>((static_cast<int>(frames[i]) - 128) << 8);
            write_i16_le(out_pcm, s16);
        }
        return true;
    }
    if (sample_width == 3) {
        std::size_t count = flen / 3U;
        out_pcm.reserve(count * 2U);
        for (std::size_t i = 0; i < count; ++i) {
            out_pcm.push_back(frames[i * 3U + 1U]);
            out_pcm.push_back(frames[i * 3U + 2U]);
        }
        return true;
    }
    if (sample_width == 4) {
        std::size_t count = flen / 4U;
        out_pcm.reserve(count * 2U);
        for (std::size_t i = 0; i < count; ++i) {
            std::int32_t s32 = read_i32_le(frames + i * 4U);
            auto s16 = static_cast<std::int16_t>(s32 >> 16);
            write_i16_le(out_pcm, s16);
        }
        return true;
    }
    wp::core::set_error(err, WP_ERR_AUDIO_VALIDATION, "Unsupported WAV sample width");
    return false;
}

bool downmix_pcm16_to_mono(
    const std::uint8_t *pcm,
    std::size_t len,
    std::uint16_t channels,
    std::vector<std::uint8_t> &out_mono,
    wp_error_t *err
) {
    out_mono.clear();
    if (channels == 0) {
        wp::core::set_error(err, WP_ERR_AUDIO_VALIDATION, "channels must be at least 1");
        return false;
    }
    if (len == 0) return true;
    if (channels == 1) {
        if ((len % 2U) != 0U) {
            wp::core::set_error(err, WP_ERR_AUDIO_VALIDATION, "PCM16 byte length must be even");
            return false;
        }
        out_mono.assign(pcm, pcm + len);
        return true;
    }
    const std::size_t step = static_cast<std::size_t>(channels) * 2U;
    if ((len % step) != 0U) {
        wp::core::set_error(
            err, WP_ERR_AUDIO_VALIDATION, "PCM16 byte length is not aligned to channel count"
        );
        return false;
    }
    const std::size_t nframes = len / step;
    out_mono.reserve(nframes * 2U);
    if (channels == 2) {
        for (std::size_t i = 0; i < nframes; ++i) {
            std::int32_t l = read_i16_le(pcm + i * 4U);
            std::int32_t r = read_i16_le(pcm + i * 4U + 2U);
            write_i16_le(out_mono, static_cast<std::int16_t>((l + r) >> 1));
        }
        return true;
    }
    for (std::size_t i = 0; i < nframes; ++i) {
        std::int64_t sum = 0;
        for (std::uint16_t ch = 0; ch < channels; ++ch) {
            sum += read_i16_le(pcm + (i * channels + ch) * 2U);
        }
        std::int64_t avg = sum / channels;
        if (avg > 32767) avg = 32767;
        if (avg < -32768) avg = -32768;
        write_i16_le(out_mono, static_cast<std::int16_t>(avg));
    }
    return true;
}

bool resample_pcm16(
    const std::uint8_t *pcm,
    std::size_t len,
    std::uint32_t src_rate,
    std::uint32_t dst_rate,
    std::vector<std::uint8_t> &out_pcm,
    wp_error_t *err
) {
    out_pcm.clear();
    if (src_rate == 0 || dst_rate == 0) {
        wp::core::set_error(err, WP_ERR_AUDIO_VALIDATION, "Sample rates must be positive integers");
        return false;
    }
    if (len == 0) return true;
    if ((len % 2U) != 0U) {
        wp::core::set_error(err, WP_ERR_AUDIO_VALIDATION, "PCM16 byte length must be even");
        return false;
    }
    if (src_rate == dst_rate) {
        out_pcm.assign(pcm, pcm + len);
        return true;
    }
    const std::size_t src_len = len / 2U;
    if (src_rate > dst_rate && (src_rate % dst_rate) == 0U) {
        const std::size_t step = src_rate / dst_rate;
        out_pcm.reserve(((src_len + step - 1U) / step) * 2U);
        for (std::size_t i = 0; i < src_len; i += step) {
            out_pcm.push_back(pcm[i * 2U]);
            out_pcm.push_back(pcm[i * 2U + 1U]);
        }
        return true;
    }

    const std::size_t dst_len = std::max<std::size_t>(
        1U,
        static_cast<std::size_t>(std::llround(
            static_cast<double>(src_len) *
            (static_cast<double>(dst_rate) / static_cast<double>(src_rate))
        ))
    );
    out_pcm.reserve(dst_len * 2U);
    if (src_len == 1) {
        std::int16_t s0 = read_i16_le(pcm);
        for (std::size_t i = 0; i < dst_len; ++i) write_i16_le(out_pcm, s0);
        return true;
    }

    const double ratio = static_cast<double>(src_rate) / static_cast<double>(dst_rate);
    const std::size_t last_idx = src_len - 1U;
    for (std::size_t i = 0; i < dst_len; ++i) {
        double pos = static_cast<double>(i) * ratio;
        auto idx = static_cast<std::size_t>(pos);
        if (idx >= last_idx) {
            write_i16_le(out_pcm, read_i16_le(pcm + last_idx * 2U));
        } else {
            double frac = pos - static_cast<double>(idx);
            std::int16_t s0 = read_i16_le(pcm + idx * 2U);
            std::int16_t s1 = read_i16_le(pcm + (idx + 1U) * 2U);
            long long val = std::llround(
                static_cast<double>(s0) + static_cast<double>(s1 - s0) * frac
            );
            if (val > 32767) val = 32767;
            if (val < -32768) val = -32768;
            write_i16_le(out_pcm, static_cast<std::int16_t>(val));
        }
    }
    return true;
}

bool prepare_pcm16(
    const std::uint8_t *data,
    std::size_t len,
    wp_audio_format_t detected_format,
    std::uint32_t input_sample_rate,
    std::uint16_t input_channels,
    std::uint32_t target_sample_rate,
    std::uint16_t target_channels,
    std::uint32_t default_sample_rate,
    std::vector<std::uint8_t> &out_pcm,
    std::uint32_t &out_sample_rate,
    std::uint16_t &out_channels,
    wp_error_t *err
) {
    out_pcm.clear();
    std::vector<std::uint8_t> work;
    std::uint32_t rate = input_sample_rate > 0 ? input_sample_rate : default_sample_rate;
    std::uint16_t ch = input_channels > 0 ? input_channels : 1;

    if (detected_format == WP_AUDIO_WAV) {
        if (!extract_wav_pcm16(data, len, work, rate, ch, err)) return false;
    } else if (detected_format == WP_AUDIO_PCM16) {
        if (data == nullptr || len < 2 || (len % 2U) != 0U) {
            wp::core::set_error(
                err, WP_ERR_AUDIO_VALIDATION, "PCM16 audio must contain an even non-zero number of bytes"
            );
            return false;
        }
        work.assign(data, data + len);
    } else {
        wp::core::set_error(
            err, WP_ERR_UNSUPPORTED_OPERATION, "Non-PCM audio container cannot be resampled natively"
        );
        return false;
    }

    if (target_channels == 1 && ch > 1) {
        std::vector<std::uint8_t> mono;
        if (!downmix_pcm16_to_mono(work.data(), work.size(), ch, mono, err)) return false;
        work = std::move(mono);
        ch = 1;
    }

    std::uint32_t desired_rate = target_sample_rate > 0 ? target_sample_rate : rate;
    if (desired_rate != rate && ch == 1) {
        std::vector<std::uint8_t> resampled;
        if (!resample_pcm16(work.data(), work.size(), rate, desired_rate, resampled, err)) {
            return false;
        }
        work = std::move(resampled);
        rate = desired_rate;
    }

    out_pcm = std::move(work);
    out_sample_rate = rate;
    out_channels = ch;
    return true;
}

std::vector<std::uint8_t> encode_wav_pcm16(
    const std::uint8_t *pcm,
    std::size_t len,
    std::uint32_t sample_rate,
    std::uint16_t channels
) {
    std::vector<std::uint8_t> out;
    out.reserve(44 + len);
    const std::uint32_t data_size = static_cast<std::uint32_t>(len);
    const std::uint32_t riff_size = data_size + 36U;
    const std::uint32_t byte_rate = sample_rate * static_cast<std::uint32_t>(channels) * 2U;
    const std::uint16_t block_align = static_cast<std::uint16_t>(channels * 2U);

    out.insert(out.end(), {'R', 'I', 'F', 'F'});
    write_u32_le(out, riff_size);
    out.insert(out.end(), {'W', 'A', 'V', 'E'});
    out.insert(out.end(), {'f', 'm', 't', ' '});
    write_u32_le(out, 16U);
    write_u16_le(out, 1U);
    write_u16_le(out, channels);
    write_u32_le(out, sample_rate);
    write_u32_le(out, byte_rate);
    write_u16_le(out, block_align);
    write_u16_le(out, 16U);
    out.insert(out.end(), {'d', 'a', 't', 'a'});
    write_u32_le(out, data_size);
    if (pcm != nullptr && len > 0) {
        out.insert(out.end(), pcm, pcm + len);
    }
    return out;
}

std::vector<std::uint8_t> streaming_wav_header(
    std::uint32_t sample_rate,
    std::uint16_t channels
) {
    std::vector<std::uint8_t> out;
    out.reserve(44);
    const std::uint32_t data_size = 0x7FFF0000U;
    const std::uint32_t riff_size = data_size + 36U;
    const std::uint32_t byte_rate = sample_rate * static_cast<std::uint32_t>(channels) * 2U;
    const std::uint16_t block_align = static_cast<std::uint16_t>(channels * 2U);

    out.insert(out.end(), {'R', 'I', 'F', 'F'});
    write_u32_le(out, riff_size);
    out.insert(out.end(), {'W', 'A', 'V', 'E'});
    out.insert(out.end(), {'f', 'm', 't', ' '});
    write_u32_le(out, 16U);
    write_u16_le(out, 1U);
    write_u16_le(out, channels);
    write_u32_le(out, sample_rate);
    write_u32_le(out, byte_rate);
    write_u16_le(out, block_align);
    write_u16_le(out, 16U);
    out.insert(out.end(), {'d', 'a', 't', 'a'});
    write_u32_le(out, data_size);
    return out;
}

}  // namespace wp::core::audio
