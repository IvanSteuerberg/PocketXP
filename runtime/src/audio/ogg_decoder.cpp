// SPDX-License-Identifier: MIT
#include "pocketxp/audio/ogg_decoder.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string_view>

#if defined(__3DS__) && !defined(POCKETXP_HAVE_TREMOR)
#define POCKETXP_HAVE_TREMOR 1
#endif

#ifdef POCKETXP_HAVE_TREMOR
#include <tremor/ivorbisfile.h>
#endif

namespace pocketxp::audio {
namespace {

std::uint32_t read_u32_le(const std::uint8_t* p) noexcept {
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) |
           (static_cast<std::uint32_t>(p[3]) << 24);
}

bool ascii_iequals(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

bool parse_u32_strict(std::string_view s, std::uint32_t& out_value) noexcept {
    if (s.empty()) {
        return false;
    }
    std::uint64_t val = 0;
    for (char ch : s) {
        if (ch < '0' || ch > '9') {
            return false;
        }
        val = val * 10u + static_cast<std::uint64_t>(ch - '0');
        if (val > std::numeric_limits<std::uint32_t>::max()) {
            return false;
        }
    }
    out_value = static_cast<std::uint32_t>(val);
    return true;
}

#ifdef POCKETXP_HAVE_TREMOR
struct MemoryStream {
    std::vector<std::uint8_t> data;
    std::size_t pos = 0;
};

std::size_t mem_read(void* ptr, std::size_t size, std::size_t nmemb, void* datasource) {
    auto* ms = static_cast<MemoryStream*>(datasource);
    if (ms == nullptr || size == 0 || nmemb == 0) {
        return 0;
    }
    const std::size_t remaining = ms->data.size() - ms->pos;
    const std::size_t avail_items = remaining / size;
    const std::size_t items = std::min(avail_items, nmemb);
    const std::size_t bytes = items * size;
    if (bytes > 0) {
        std::memcpy(ptr, ms->data.data() + ms->pos, bytes);
        ms->pos += bytes;
    }
    return items;
}

int mem_seek(void* datasource, ogg_int64_t offset, int whence) {
    auto* ms = static_cast<MemoryStream*>(datasource);
    if (ms == nullptr) {
        return -1;
    }
    std::int64_t base = 0;
    if (whence == SEEK_SET) {
        base = 0;
    } else if (whence == SEEK_CUR) {
        base = static_cast<std::int64_t>(ms->pos);
    } else if (whence == SEEK_END) {
        base = static_cast<std::int64_t>(ms->data.size());
    } else {
        return -1;
    }
    const std::int64_t target = base + static_cast<std::int64_t>(offset);
    if (target < 0 || static_cast<std::uint64_t>(target) > ms->data.size()) {
        return -1;
    }
    ms->pos = static_cast<std::size_t>(target);
    return 0;
}

int mem_close(void* /*datasource*/) {
    return 0;
}

long mem_tell(void* datasource) {
    auto* ms = static_cast<MemoryStream*>(datasource);
    return (ms != nullptr) ? static_cast<long>(ms->pos) : -1L;
}

std::size_t file_read_cb(void* ptr, std::size_t size, std::size_t nmemb, void* datasource) {
    return std::fread(ptr, size, nmemb, static_cast<std::FILE*>(datasource));
}

int file_seek_cb(void* datasource, ogg_int64_t offset, int whence) {
    return std::fseek(static_cast<std::FILE*>(datasource), static_cast<long>(offset), whence);
}

int file_close_cb(void* datasource) {
    return std::fclose(static_cast<std::FILE*>(datasource));
}

long file_tell_cb(void* datasource) {
    return std::ftell(static_cast<std::FILE*>(datasource));
}
#endif

}  // namespace

bool parse_vorbis_comment_loop_tags(const std::vector<std::string>& comments,
                                    std::uint32_t& out_loop_start,
                                    std::uint32_t& out_loop_length,
                                    bool& out_has_loop) {
    bool found_start = false;
    bool found_length = false;
    std::uint32_t start = 0;
    std::uint32_t length = 0;

    for (const std::string& entry : comments) {
        const std::size_t eq = entry.find('=');
        if (eq == std::string::npos) {
            continue;
        }
        const std::string_view key(entry.data(), eq);
        const std::string_view val(entry.data() + eq + 1, entry.size() - eq - 1);
        std::uint32_t parsed = 0;
        if (ascii_iequals(key, "LOOPSTART") && parse_u32_strict(val, parsed)) {
            start = parsed;
            found_start = true;
        } else if (ascii_iequals(key, "LOOPLENGTH") && parse_u32_strict(val, parsed)) {
            length = parsed;
            found_length = true;
        }
    }

    if (!found_start) {
        out_loop_start = 0;
        out_loop_length = 0;
        out_has_loop = false;
        return false;
    }

    out_loop_start = start;
    out_loop_length = found_length ? length : 0;
    out_has_loop = (out_loop_length > 0) || !found_length;
    return true;
}

bool parse_ogg_vorbis_headers_from_memory(const std::uint8_t* data,
                                          std::size_t size,
                                          std::uint32_t& out_sample_rate,
                                          std::uint16_t& out_channels,
                                          std::vector<std::string>& out_comments,
                                          std::string* out_error) {
    out_sample_rate = 0;
    out_channels = 0;
    out_comments.clear();

    if (data == nullptr || size < 27) {
        if (out_error) {
            *out_error = "truncated OGG stream";
        }
        return false;
    }

    bool got_id = false;
    bool got_comment = false;
    bool serial_locked = false;
    std::uint32_t target_serial = 0;
    std::vector<std::uint8_t> packet_buf;

    auto process_packet = [&](const std::vector<std::uint8_t>& pkt) -> bool {
        if (pkt.size() < 7 || std::memcmp(pkt.data() + 1, "vorbis", 6) != 0) {
            return true;
        }
        const std::uint8_t pkt_type = pkt[0];
        if (pkt_type == 0x01 && !got_id) {
            if (pkt.size() < 16) {
                if (out_error) {
                    *out_error = "truncated Vorbis identification header";
                }
                return false;
            }
            const std::uint32_t version = read_u32_le(pkt.data() + 7);
            if (version != 0) {
                if (out_error) {
                    *out_error = "unsupported Vorbis stream version";
                }
                return false;
            }
            out_channels = pkt[11];
            out_sample_rate = read_u32_le(pkt.data() + 12);
            if (out_channels == 0 || out_sample_rate == 0) {
                if (out_error) {
                    *out_error = "invalid Vorbis audio parameters";
                }
                return false;
            }
            got_id = true;
        } else if (pkt_type == 0x03 && !got_comment) {
            std::size_t off = 7;
            if (pkt.size() - off < 4) {
                if (out_error) {
                    *out_error = "truncated Vorbis vendor length";
                }
                return false;
            }
            const std::uint32_t vendor_len = read_u32_le(pkt.data() + off);
            off += 4;
            if (vendor_len > pkt.size() - off) {
                if (out_error) {
                    *out_error = "truncated Vorbis vendor string";
                }
                return false;
            }
            off += vendor_len;
            if (pkt.size() - off < 4) {
                if (out_error) {
                    *out_error = "truncated Vorbis comment count";
                }
                return false;
            }
            const std::uint32_t comment_count = read_u32_le(pkt.data() + off);
            off += 4;
            for (std::uint32_t i = 0; i < comment_count; ++i) {
                if (pkt.size() - off < 4) {
                    if (out_error) {
                        *out_error = "truncated Vorbis comment length";
                    }
                    return false;
                }
                const std::uint32_t len = read_u32_le(pkt.data() + off);
                off += 4;
                if (len > pkt.size() - off) {
                    if (out_error) {
                        *out_error = "truncated Vorbis comment payload";
                    }
                    return false;
                }
                out_comments.emplace_back(
                    reinterpret_cast<const char*>(pkt.data() + off), len);
                off += len;
            }
            got_comment = true;
        }
        return true;
    };

    std::size_t pos = 0;
    while (pos < size && !(got_id && got_comment)) {
        if (size - pos < 27 || std::memcmp(data + pos, "OggS", 4) != 0) {
            if (out_error) {
                *out_error = "invalid OggS page capture pattern";
            }
            return false;
        }
        if (data[pos + 4] != 0) {
            if (out_error) {
                *out_error = "unsupported OGG structure version";
            }
            return false;
        }
        const std::uint8_t header_type = data[pos + 5];
        const std::uint32_t serial = read_u32_le(data + pos + 14);
        const std::uint8_t seg_count = data[pos + 26];
        if (size - pos < static_cast<std::size_t>(27) + seg_count) {
            if (out_error) {
                *out_error = "truncated OGG segment table";
            }
            return false;
        }

        const std::uint8_t* lacing = data + pos + 27;
        std::size_t payload_size = 0;
        for (std::uint8_t i = 0; i < seg_count; ++i) {
            payload_size += lacing[i];
        }
        const std::size_t payload_off = pos + 27 + seg_count;
        if (payload_size > size - payload_off) {
            if (out_error) {
                *out_error = "truncated OGG page payload";
            }
            return false;
        }

        if (!serial_locked) {
            target_serial = serial;
            serial_locked = true;
        }
        if (serial == target_serial) {
            if ((header_type & 0x01u) == 0 && !packet_buf.empty()) {
                packet_buf.clear();
            }
            std::size_t seg_off = payload_off;
            for (std::uint8_t i = 0; i < seg_count; ++i) {
                const std::uint8_t seg_len = lacing[i];
                packet_buf.insert(packet_buf.end(), data + seg_off, data + seg_off + seg_len);
                seg_off += seg_len;
                if (seg_len < 255) {
                    if (!process_packet(packet_buf)) {
                        return false;
                    }
                    packet_buf.clear();
                    if (got_id && got_comment) {
                        break;
                    }
                }
            }
        }

        pos = payload_off + payload_size;
    }

    if (!got_id) {
        if (out_error) {
            *out_error = "OGG stream missing Vorbis identification header";
        }
        return false;
    }
    return true;
}

struct OggDecoder::Impl {
#ifdef POCKETXP_HAVE_TREMOR
    OggVorbis_File vf{};
    bool vf_open = false;
    MemoryStream mem_stream{};
#endif
};

OggDecoder::OggDecoder() : impl_(new Impl()) {}

OggDecoder::~OggDecoder() {
    close();
    delete impl_;
    impl_ = nullptr;
}

void OggDecoder::close() {
#ifdef POCKETXP_HAVE_TREMOR
    if (impl_ != nullptr && impl_->vf_open) {
        ov_clear(&impl_->vf);
        impl_->vf_open = false;
    }
    if (impl_ != nullptr) {
        impl_->mem_stream.data.clear();
        impl_->mem_stream.pos = 0;
    }
#endif
    info_ = {};
    current_frame_ = 0;
    open_ = false;
    last_error_.clear();
}

bool OggDecoder::open_file(const std::string& path) {
    close();
#ifdef POCKETXP_HAVE_TREMOR
    std::FILE* fp = std::fopen(path.c_str(), "rb");
    if (fp == nullptr) {
        last_error_ = "failed to open OGG file";
        return false;
    }
    ov_callbacks cbs{};
    cbs.read_func = file_read_cb;
    cbs.seek_func = file_seek_cb;
    cbs.close_func = file_close_cb;
    cbs.tell_func = file_tell_cb;

    if (ov_open_callbacks(fp, &impl_->vf, nullptr, 0, cbs) != 0) {
        std::fclose(fp);
        last_error_ = "ov_open_callbacks failed for OGG file";
        return false;
    }
    impl_->vf_open = true;

    vorbis_info* vi = ov_info(&impl_->vf, -1);
    if (vi == nullptr || vi->channels < 1 || vi->channels > 2 || vi->rate <= 0) {
        close();
        last_error_ = "unsupported OGG Vorbis stream parameters";
        return false;
    }
    info_.sample_rate = static_cast<std::uint32_t>(vi->rate);
    info_.channels = static_cast<std::uint16_t>(vi->channels);
    const ogg_int64_t total = ov_pcm_total(&impl_->vf, -1);
    info_.total_frames = (total > 0) ? static_cast<std::uint64_t>(total) : 0;
    info_.using_tremor = true;

    vorbis_comment* vc = ov_comment(&impl_->vf, -1);
    if (vc != nullptr) {
        std::vector<std::string> comments;
        comments.reserve(static_cast<std::size_t>(std::max(0, vc->comments)));
        for (int i = 0; i < vc->comments; ++i) {
            if (vc->user_comments[i] != nullptr && vc->comment_lengths[i] > 0) {
                comments.emplace_back(vc->user_comments[i],
                                      static_cast<std::size_t>(vc->comment_lengths[i]));
            }
        }
        std::uint32_t loop_start = 0;
        std::uint32_t loop_length = 0;
        bool has_loop = false;
        if (parse_vorbis_comment_loop_tags(comments, loop_start, loop_length, has_loop) && has_loop) {
            if (loop_length == 0 && info_.total_frames > loop_start) {
                loop_length = static_cast<std::uint32_t>(info_.total_frames - loop_start);
            } else if (info_.total_frames > 0 &&
                       static_cast<std::uint64_t>(loop_start) + loop_length > info_.total_frames) {
                loop_length = (loop_start < info_.total_frames)
                                  ? static_cast<std::uint32_t>(info_.total_frames - loop_start)
                                  : 0;
            }
            if (info_.total_frames == 0 ||
                (loop_start < info_.total_frames && loop_length > 0)) {
                info_.loop_start = loop_start;
                info_.loop_length = loop_length;
                info_.has_loop = true;
            }
        }
    }

    current_frame_ = 0;
    open_ = true;
    return true;
#else
    std::FILE* fp = std::fopen(path.c_str(), "rb");
    if (fp == nullptr) {
        last_error_ = "failed to open OGG file";
        return false;
    }
    if (std::fseek(fp, 0, SEEK_END) != 0) {
        std::fclose(fp);
        last_error_ = "failed to seek OGG file";
        return false;
    }
    const long file_size = std::ftell(fp);
    if (file_size <= 0 || std::fseek(fp, 0, SEEK_SET) != 0) {
        std::fclose(fp);
        last_error_ = "invalid OGG file size";
        return false;
    }
    const std::size_t header_read = std::min<std::size_t>(static_cast<std::size_t>(file_size), 65536);
    std::vector<std::uint8_t> buf(header_read);
    const std::size_t got = std::fread(buf.data(), 1, header_read, fp);
    std::fclose(fp);
    return open_memory(buf.data(), got);
#endif
}

bool OggDecoder::open_memory(const std::uint8_t* data, std::size_t size) {
    close();
    if (data == nullptr || size == 0) {
        last_error_ = "invalid OGG memory buffer";
        return false;
    }
#ifdef POCKETXP_HAVE_TREMOR
    impl_->mem_stream.data.assign(data, data + size);
    impl_->mem_stream.pos = 0;
    ov_callbacks cbs{};
    cbs.read_func = mem_read;
    cbs.seek_func = mem_seek;
    cbs.close_func = mem_close;
    cbs.tell_func = mem_tell;

    if (ov_open_callbacks(&impl_->mem_stream, &impl_->vf, nullptr, 0, cbs) != 0) {
        impl_->mem_stream.data.clear();
        last_error_ = "ov_open_callbacks failed for OGG memory buffer";
        return false;
    }
    impl_->vf_open = true;

    vorbis_info* vi = ov_info(&impl_->vf, -1);
    if (vi == nullptr || vi->channels < 1 || vi->channels > 2 || vi->rate <= 0) {
        close();
        last_error_ = "unsupported OGG Vorbis stream parameters";
        return false;
    }
    info_.sample_rate = static_cast<std::uint32_t>(vi->rate);
    info_.channels = static_cast<std::uint16_t>(vi->channels);
    const ogg_int64_t total = ov_pcm_total(&impl_->vf, -1);
    info_.total_frames = (total > 0) ? static_cast<std::uint64_t>(total) : 0;
    info_.using_tremor = true;

    vorbis_comment* vc = ov_comment(&impl_->vf, -1);
    if (vc != nullptr) {
        std::vector<std::string> comments;
        comments.reserve(static_cast<std::size_t>(std::max(0, vc->comments)));
        for (int i = 0; i < vc->comments; ++i) {
            if (vc->user_comments[i] != nullptr && vc->comment_lengths[i] > 0) {
                comments.emplace_back(vc->user_comments[i],
                                      static_cast<std::size_t>(vc->comment_lengths[i]));
            }
        }
        std::uint32_t loop_start = 0;
        std::uint32_t loop_length = 0;
        bool has_loop = false;
        if (parse_vorbis_comment_loop_tags(comments, loop_start, loop_length, has_loop) && has_loop) {
            if (loop_length == 0 && info_.total_frames > loop_start) {
                loop_length = static_cast<std::uint32_t>(info_.total_frames - loop_start);
            } else if (info_.total_frames > 0 &&
                       static_cast<std::uint64_t>(loop_start) + loop_length > info_.total_frames) {
                loop_length = (loop_start < info_.total_frames)
                                  ? static_cast<std::uint32_t>(info_.total_frames - loop_start)
                                  : 0;
            }
            if (info_.total_frames == 0 ||
                (loop_start < info_.total_frames && loop_length > 0)) {
                info_.loop_start = loop_start;
                info_.loop_length = loop_length;
                info_.has_loop = true;
            }
        }
    }

    current_frame_ = 0;
    open_ = true;
    return true;
#else
    std::vector<std::string> comments;
    std::uint32_t rate = 0;
    std::uint16_t channels = 0;
    std::string err;
    if (!parse_ogg_vorbis_headers_from_memory(data, size, rate, channels, comments, &err)) {
        last_error_ = err;
        return false;
    }
    if (channels < 1 || channels > 2) {
        last_error_ = "unsupported OGG channel count (mono/stereo only)";
        return false;
    }
    info_.sample_rate = rate;
    info_.channels = channels;
    info_.using_tremor = false;

    std::uint32_t loop_start = 0;
    std::uint32_t loop_length = 0;
    bool has_loop = false;
    if (parse_vorbis_comment_loop_tags(comments, loop_start, loop_length, has_loop) && has_loop) {
        info_.loop_start = loop_start;
        info_.loop_length = loop_length;
        info_.has_loop = true;
    }
    current_frame_ = 0;
    open_ = true;
    return true;
#endif
}

void OggDecoder::set_loop_points(std::uint32_t loop_start, std::uint32_t loop_length) {
    if (!open_ || loop_length == 0) {
        info_.loop_start = 0;
        info_.loop_length = 0;
        info_.has_loop = false;
        return;
    }
    if (info_.total_frames > 0 && loop_start >= info_.total_frames) {
        info_.loop_start = 0;
        info_.loop_length = 0;
        info_.has_loop = false;
        return;
    }
    info_.loop_start = loop_start;
    if (info_.total_frames > 0 &&
        static_cast<std::uint64_t>(loop_start) + static_cast<std::uint64_t>(loop_length) >
            info_.total_frames) {
        info_.loop_length = static_cast<std::uint32_t>(info_.total_frames - loop_start);
    } else {
        info_.loop_length = loop_length;
    }
    info_.has_loop = info_.loop_length > 0;
}

bool OggDecoder::seek_frame(std::uint64_t frame) {
    if (!open_) {
        return false;
    }
#ifdef POCKETXP_HAVE_TREMOR
    if (info_.total_frames > 0 && frame > info_.total_frames) {
        frame = info_.total_frames;
    }
    if (ov_pcm_seek(&impl_->vf, static_cast<ogg_int64_t>(frame)) != 0) {
        last_error_ = "ov_pcm_seek failed";
        return false;
    }
    current_frame_ = frame;
    return true;
#else
    current_frame_ = frame;
    return true;
#endif
}

std::size_t OggDecoder::read_pcm16(std::int16_t* dst, std::size_t max_frames, bool loop) {
    if (!open_ || dst == nullptr || max_frames == 0) {
        return 0;
    }
#ifdef POCKETXP_HAVE_TREMOR
    const std::size_t frame_bytes = static_cast<std::size_t>(info_.channels) * sizeof(std::int16_t);
    const bool use_loop = loop && info_.has_loop && info_.loop_length > 0;
    const std::uint64_t loop_end =
        use_loop ? (static_cast<std::uint64_t>(info_.loop_start) + info_.loop_length)
                 : info_.total_frames;

    std::size_t written = 0;
    int bitstream = 0;
    int hole_retries = 0;
    while (written < max_frames) {
        if (use_loop && current_frame_ >= loop_end) {
            if (!seek_frame(info_.loop_start)) {
                break;
            }
        }
        std::size_t request_frames = max_frames - written;
        if (use_loop && current_frame_ < loop_end) {
            request_frames = static_cast<std::size_t>(
                std::min<std::uint64_t>(request_frames, loop_end - current_frame_));
        }
        const int request_bytes = static_cast<int>(
            std::min<std::size_t>(request_frames * frame_bytes, 65536));
        if (request_bytes <= 0) {
            break;
        }
        char* out = reinterpret_cast<char*>(dst + written * info_.channels);
        const long ret = ov_read(&impl_->vf, out, request_bytes, &bitstream);
        if (ret == 0) {
            if (use_loop) {
                if (!seek_frame(info_.loop_start)) {
                    break;
                }
                continue;
            }
            break;
        }
        if (ret < 0) {
            if (ret == OV_HOLE && ++hole_retries <= 8) {
                continue;
            }
            last_error_ = "ov_read failed";
            break;
        }
        hole_retries = 0;
        const std::size_t frames_got = static_cast<std::size_t>(ret) / frame_bytes;
        written += frames_got;
        current_frame_ += frames_got;
    }
    return written;
#else
    (void)loop;
    last_error_ = "OGG PCM decoding requires Tremor (libvorbisidec)";
    return 0;
#endif
}

}  // namespace pocketxp::audio
