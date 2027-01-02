// SPDX-License-Identifier: MIT
#include "pocketxp/audio/wav_decoder.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <utility>

namespace pocketxp::audio {
namespace {

std::uint16_t read_u16_le(const std::uint8_t* p) noexcept {
    return static_cast<std::uint16_t>(p[0]) |
           static_cast<std::uint16_t>(static_cast<std::uint16_t>(p[1]) << 8);
}

std::uint32_t read_u32_le(const std::uint8_t* p) noexcept {
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) |
           (static_cast<std::uint32_t>(p[3]) << 24);
}

std::int16_t read_i16_le(const std::uint8_t* p) noexcept {
    const std::uint16_t bits = read_u16_le(p);
    std::int16_t val = 0;
    std::memcpy(&val, &bits, sizeof(val));
    return val;
}

// KSDATAFORMAT_SUBTYPE_PCM GUID in little-endian wire order.
constexpr std::array<std::uint8_t, 16> kPcmSubFormatGuid = {
    0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00,
    0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71,
};

}  // namespace

WavDecoder::~WavDecoder() {
    close();
}

WavDecoder::WavDecoder(WavDecoder&& other) noexcept
    : file_(other.file_),
      memory_(std::move(other.memory_)),
      memory_pos_(other.memory_pos_),
      stream_size_(other.stream_size_),
      data_offset_(other.data_offset_),
      data_size_(other.data_size_),
      current_frame_(other.current_frame_),
      info_(other.info_),
      open_(other.open_),
      last_error_(std::move(other.last_error_)) {
    other.file_ = nullptr;
    other.memory_pos_ = 0;
    other.stream_size_ = 0;
    other.data_offset_ = 0;
    other.data_size_ = 0;
    other.current_frame_ = 0;
    other.info_ = {};
    other.open_ = false;
}

WavDecoder& WavDecoder::operator=(WavDecoder&& other) noexcept {
    if (this != &other) {
        close();
        file_ = other.file_;
        memory_ = std::move(other.memory_);
        memory_pos_ = other.memory_pos_;
        stream_size_ = other.stream_size_;
        data_offset_ = other.data_offset_;
        data_size_ = other.data_size_;
        current_frame_ = other.current_frame_;
        info_ = other.info_;
        open_ = other.open_;
        last_error_ = std::move(other.last_error_);

        other.file_ = nullptr;
        other.memory_pos_ = 0;
        other.stream_size_ = 0;
        other.data_offset_ = 0;
        other.data_size_ = 0;
        other.current_frame_ = 0;
        other.info_ = {};
        other.open_ = false;
    }
    return *this;
}

void WavDecoder::reset_state() {
    if (file_ != nullptr) {
        std::fclose(file_);
        file_ = nullptr;
    }
    memory_.clear();
    memory_pos_ = 0;
    stream_size_ = 0;
    data_offset_ = 0;
    data_size_ = 0;
    current_frame_ = 0;
    info_ = {};
    open_ = false;
}

void WavDecoder::close() {
    reset_state();
    last_error_.clear();
}

bool WavDecoder::open_file(const std::string& path) {
    close();
    file_ = std::fopen(path.c_str(), "rb");
    if (file_ == nullptr) {
        last_error_ = "failed to open WAV file";
        return false;
    }
    if (std::fseek(file_, 0, SEEK_END) != 0) {
        reset_state();
        last_error_ = "failed to seek WAV file";
        return false;
    }
    const long size = std::ftell(file_);
    if (size < 12 || std::fseek(file_, 0, SEEK_SET) != 0) {
        reset_state();
        last_error_ = "invalid WAV file size";
        return false;
    }
    stream_size_ = static_cast<std::uint64_t>(size);
    if (!parse_stream()) {
        reset_state();
        return false;
    }
    open_ = true;
    return true;
}

bool WavDecoder::open_memory(const std::uint8_t* data, std::size_t size) {
    close();
    if (data == nullptr || size < 12) {
        last_error_ = "invalid WAV memory buffer";
        return false;
    }
    memory_.assign(data, data + size);
    memory_pos_ = 0;
    stream_size_ = static_cast<std::uint64_t>(size);
    if (!parse_stream()) {
        reset_state();
        return false;
    }
    open_ = true;
    return true;
}

bool WavDecoder::read_bytes(void* dst, std::size_t count) {
    if (count == 0) {
        return true;
    }
    if (file_ != nullptr) {
        return std::fread(dst, 1, count, file_) == count;
    }
    if (count > memory_.size() - memory_pos_) {
        return false;
    }
    std::memcpy(dst, memory_.data() + memory_pos_, count);
    memory_pos_ += count;
    return true;
}

bool WavDecoder::seek_abs(std::uint64_t offset) {
    if (offset > stream_size_) {
        return false;
    }
    if (file_ != nullptr) {
        if (offset > static_cast<std::uint64_t>(std::numeric_limits<long>::max())) {
            return false;
        }
        return std::fseek(file_, static_cast<long>(offset), SEEK_SET) == 0;
    }
    memory_pos_ = static_cast<std::size_t>(offset);
    return true;
}

bool WavDecoder::parse_stream() {
    std::uint8_t riff_header[12]{};
    if (!read_bytes(riff_header, sizeof(riff_header))) {
        last_error_ = "truncated RIFF header";
        return false;
    }
    if (std::memcmp(riff_header, "RIFF", 4) != 0 ||
        std::memcmp(riff_header + 8, "WAVE", 4) != 0) {
        last_error_ = "not a RIFF/WAVE stream";
        return false;
    }

    const std::uint64_t riff_end = std::min<std::uint64_t>(
        stream_size_, 8ULL + static_cast<std::uint64_t>(read_u32_le(riff_header + 4)));

    bool has_fmt = false;
    bool has_data = false;
    bool has_smpl = false;
    std::uint32_t raw_loop_start = 0;
    std::uint32_t raw_loop_end = 0;
    std::uint16_t block_align = 0;

    std::uint64_t pos = 12;
    while (pos + 8 <= riff_end) {
        if (!seek_abs(pos)) {
            last_error_ = "seek failed while parsing WAV chunks";
            return false;
        }
        std::uint8_t chunk_hdr[8]{};
        if (!read_bytes(chunk_hdr, sizeof(chunk_hdr))) {
            break;
        }
        const std::uint32_t chunk_size = read_u32_le(chunk_hdr + 4);
        const std::uint64_t chunk_data_pos = pos + 8;
        if (chunk_data_pos + chunk_size > stream_size_) {
            last_error_ = "WAV chunk exceeds stream bounds";
            return false;
        }

        if (std::memcmp(chunk_hdr, "fmt ", 4) == 0) {
            if (chunk_size < 16) {
                last_error_ = "WAV fmt chunk too small";
                return false;
            }
            std::vector<std::uint8_t> fmt(chunk_size);
            if (!read_bytes(fmt.data(), chunk_size)) {
                last_error_ = "failed to read WAV fmt chunk";
                return false;
            }
            std::uint16_t audio_format = read_u16_le(fmt.data());
            const std::uint16_t channels = read_u16_le(fmt.data() + 2);
            const std::uint32_t sample_rate = read_u32_le(fmt.data() + 4);
            block_align = read_u16_le(fmt.data() + 12);
            const std::uint16_t bits_per_sample = read_u16_le(fmt.data() + 14);

            if (audio_format == 0xFFFE && chunk_size >= 40) {
                if (std::memcmp(fmt.data() + 24, kPcmSubFormatGuid.data(),
                                kPcmSubFormatGuid.size()) == 0) {
                    audio_format = 1;
                }
            }
            if (audio_format != 1) {
                last_error_ = "unsupported WAV format (PCM only)";
                return false;
            }
            if (channels < 1 || channels > 2) {
                last_error_ = "unsupported WAV channel count (mono/stereo only)";
                return false;
            }
            if (bits_per_sample != 8 && bits_per_sample != 16) {
                last_error_ = "unsupported WAV bit depth (8/16-bit PCM only)";
                return false;
            }
            if (sample_rate == 0) {
                last_error_ = "invalid WAV sample rate";
                return false;
            }
            const std::uint16_t expected_align =
                static_cast<std::uint16_t>(channels * (bits_per_sample / 8));
            if (block_align != expected_align) {
                last_error_ = "invalid WAV block alignment";
                return false;
            }

            info_.channels = channels;
            info_.sample_rate = sample_rate;
            info_.bits_per_sample = bits_per_sample;
            has_fmt = true;
        } else if (std::memcmp(chunk_hdr, "data", 4) == 0) {
            data_offset_ = chunk_data_pos;
            data_size_ = chunk_size;
            has_data = true;
        } else if (std::memcmp(chunk_hdr, "smpl", 4) == 0 && chunk_size >= 60) {
            std::uint8_t smpl_hdr[36]{};
            if (read_bytes(smpl_hdr, sizeof(smpl_hdr))) {
                const std::uint32_t num_loops = read_u32_le(smpl_hdr + 28);
                if (num_loops > 0 && chunk_size >= 36 + 24) {
                    std::uint8_t loop_entry[24]{};
                    if (read_bytes(loop_entry, sizeof(loop_entry))) {
                        raw_loop_start = read_u32_le(loop_entry + 8);
                        raw_loop_end = read_u32_le(loop_entry + 12);
                        has_smpl = true;
                    }
                }
            }
        }

        const std::uint64_t padded_size =
            static_cast<std::uint64_t>(chunk_size) + (chunk_size & 1u);
        pos = chunk_data_pos + padded_size;
    }

    if (!has_fmt || !has_data) {
        last_error_ = "WAV missing required fmt or data chunk";
        return false;
    }

    const std::uint64_t frame_bytes = block_align;
    info_.total_frames = data_size_ / frame_bytes;
    data_size_ = info_.total_frames * frame_bytes;

    if (has_smpl && info_.total_frames > 0 && raw_loop_start < info_.total_frames &&
        raw_loop_end >= raw_loop_start) {
        const std::uint64_t clamped_end =
            std::min<std::uint64_t>(raw_loop_end, info_.total_frames - 1);
        info_.loop_start = raw_loop_start;
        info_.loop_length = static_cast<std::uint32_t>(clamped_end - raw_loop_start + 1);
        info_.has_loop = info_.loop_length > 0;
    }

    current_frame_ = 0;
    return seek_abs(data_offset_);
}

void WavDecoder::set_loop_points(std::uint32_t loop_start, std::uint32_t loop_length) {
    if (!open_ || loop_length == 0 || loop_start >= info_.total_frames) {
        info_.loop_start = 0;
        info_.loop_length = 0;
        info_.has_loop = false;
        return;
    }
    const std::uint64_t max_len = info_.total_frames - loop_start;
    info_.loop_start = loop_start;
    info_.loop_length = static_cast<std::uint32_t>(std::min<std::uint64_t>(loop_length, max_len));
    info_.has_loop = info_.loop_length > 0;
}

bool WavDecoder::seek_frame(std::uint64_t frame) {
    if (!open_) {
        return false;
    }
    if (frame > info_.total_frames) {
        frame = info_.total_frames;
    }
    const std::uint64_t frame_bytes =
        static_cast<std::uint64_t>(info_.channels) * (info_.bits_per_sample / 8);
    if (!seek_abs(data_offset_ + frame * frame_bytes)) {
        return false;
    }
    current_frame_ = frame;
    return true;
}

std::size_t WavDecoder::read_pcm16(std::int16_t* dst, std::size_t max_frames, bool loop) {
    if (!open_ || dst == nullptr || max_frames == 0 || info_.total_frames == 0) {
        return 0;
    }

    const std::size_t channels = info_.channels;
    const std::size_t bytes_per_sample = info_.bits_per_sample / 8;
    const std::size_t bytes_per_frame = channels * bytes_per_sample;
    std::uint8_t scratch[1024]{};
    const std::size_t scratch_max_frames = sizeof(scratch) / bytes_per_frame;

    const bool use_loop = loop && info_.has_loop && info_.loop_length > 0;
    const std::uint64_t loop_end =
        use_loop ? (static_cast<std::uint64_t>(info_.loop_start) + info_.loop_length)
                 : info_.total_frames;

    std::size_t written = 0;
    while (written < max_frames) {
        if (current_frame_ >= loop_end) {
            if (use_loop) {
                if (!seek_frame(info_.loop_start)) {
                    break;
                }
            } else {
                break;
            }
        }

        const std::uint64_t remaining_frames = loop_end - current_frame_;
        const std::size_t batch_frames = static_cast<std::size_t>(std::min<std::uint64_t>(
            remaining_frames,
            std::min<std::size_t>(max_frames - written, scratch_max_frames)));
        if (batch_frames == 0) {
            break;
        }

        const std::size_t batch_bytes = batch_frames * bytes_per_frame;
        if (!read_bytes(scratch, batch_bytes)) {
            break;
        }

        std::int16_t* out = dst + written * channels;
        const std::size_t sample_count = batch_frames * channels;
        if (info_.bits_per_sample == 16) {
            for (std::size_t i = 0; i < sample_count; ++i) {
                out[i] = read_i16_le(scratch + i * 2);
            }
        } else {
            for (std::size_t i = 0; i < sample_count; ++i) {
                const int centered = static_cast<int>(scratch[i]) - 128;
                out[i] = static_cast<std::int16_t>(centered * 256);
            }
        }

        written += batch_frames;
        current_frame_ += batch_frames;
    }

    return written;
}

}  // namespace pocketxp::audio
