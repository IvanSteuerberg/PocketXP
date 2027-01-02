// SPDX-License-Identifier: MIT
#include "pocketxp/audio/adpcm_stream.hpp"

#include <algorithm>
#include <cstring>

namespace pocketxp::audio {
namespace {

void write_u16_le(std::uint8_t* p, std::uint16_t v) noexcept {
    p[0] = static_cast<std::uint8_t>(v & 0xFFu);
    p[1] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
}

void write_i16_le(std::uint8_t* p, std::int16_t v) noexcept {
    std::uint16_t bits = 0;
    std::memcpy(&bits, &v, sizeof(bits));
    write_u16_le(p, bits);
}

void write_u32_le(std::uint8_t* p, std::uint32_t v) noexcept {
    p[0] = static_cast<std::uint8_t>(v & 0xFFu);
    p[1] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
    p[2] = static_cast<std::uint8_t>((v >> 16) & 0xFFu);
    p[3] = static_cast<std::uint8_t>((v >> 24) & 0xFFu);
}

std::uint16_t read_u16_le(const std::uint8_t* p) noexcept {
    return static_cast<std::uint16_t>(p[0]) |
           static_cast<std::uint16_t>(static_cast<std::uint16_t>(p[1]) << 8);
}

std::int16_t read_i16_le(const std::uint8_t* p) noexcept {
    const std::uint16_t bits = read_u16_le(p);
    std::int16_t v = 0;
    std::memcpy(&v, &bits, sizeof(v));
    return v;
}

std::uint32_t read_u32_le(const std::uint8_t* p) noexcept {
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) |
           (static_cast<std::uint32_t>(p[3]) << 24);
}

std::int16_t clamp_pcm16(std::int32_t value) noexcept {
    return static_cast<std::int16_t>(std::clamp<std::int32_t>(value, -32768, 32767));
}

}  // namespace

std::vector<std::uint8_t> serialize_adpcm_header(const pal::AdpcmStreamHeader& header) {
    const std::uint8_t ch_count = header.channels;
    std::vector<std::uint8_t> out(adpcm_header_size(ch_count), 0);

    write_u32_le(out.data() + 0x00, header.sample_rate);
    out[0x04] = header.channels;
    out[0x05] = header.flags;
    write_u16_le(out.data() + 0x06, header.block_size);
    write_u32_le(out.data() + 0x08, header.total_samples);
    write_u32_le(out.data() + 0x0C, header.loop_start);
    write_u32_le(out.data() + 0x10, header.loop_length);

    std::size_t off = kAdpcmBaseHeaderSize;
    for (std::uint8_t c = 0; c < ch_count && c < 2; ++c) {
        const auto& cc = header.channel_coefs[c];
        for (std::size_t i = 0; i < 16; ++i) {
            write_i16_le(out.data() + off + i * 2, cc.coefs[i]);
        }
        write_u16_le(out.data() + off + 0x20, cc.initial_predictor_scale);
        write_i16_le(out.data() + off + 0x22, cc.initial_hist1);
        write_i16_le(out.data() + off + 0x24, cc.initial_hist2);
        write_u16_le(out.data() + off + 0x26, cc.loop_predictor_scale);
        write_i16_le(out.data() + off + 0x28, cc.loop_hist1);
        write_i16_le(out.data() + off + 0x2A, cc.loop_hist2);
        off += kAdpcmChannelHeaderSize;
    }

    return out;
}

bool validate_adpcm_payload(const pal::AdpcmStreamHeader& header,
                            std::size_t data_size,
                            std::string* out_error) {
    if (header.sample_rate == 0) {
        if (out_error) {
            *out_error = "AUD_ADPCM invalid sample_rate (0)";
        }
        return false;
    }
    if (header.channels < 1 || header.channels > 2) {
        if (out_error) {
            *out_error = "AUD_ADPCM invalid channel count (must be 1 or 2)";
        }
        return false;
    }
    if (header.block_size == 0 || (header.block_size % kAdpcmFrameBytes) != 0) {
        if (out_error) {
            *out_error = "AUD_ADPCM block_size must be a non-zero multiple of 8 bytes";
        }
        return false;
    }
    if (header.total_samples == 0) {
        if (out_error) {
            *out_error = "AUD_ADPCM total_samples is 0";
        }
        return false;
    }
    if (header.loop_length > 0 &&
        (header.loop_start >= header.total_samples ||
         header.loop_length > header.total_samples - header.loop_start)) {
        if (out_error) {
            *out_error = "AUD_ADPCM loop range exceeds total_samples";
        }
        return false;
    }

    const std::size_t bytes_per_ch = adpcm_bytes_for_samples(header.total_samples);
    const std::size_t samples_per_block =
        (static_cast<std::size_t>(header.block_size) / kAdpcmFrameBytes) * kAdpcmSamplesPerFrame;
    const std::size_t blocks_needed =
        (static_cast<std::size_t>(header.total_samples) + samples_per_block - 1) /
        samples_per_block;
    const std::size_t required_bytes =
        blocks_needed * static_cast<std::size_t>(header.block_size) * header.channels;
    const std::size_t tight_bytes = bytes_per_ch * header.channels;

    if (data_size < tight_bytes || data_size < required_bytes) {
        if (out_error) {
            *out_error = "AUD_ADPCM payload truncated relative to header blocks";
        }
        return false;
    }
    return true;
}

bool parse_adpcm_stream(const std::uint8_t* data,
                        std::size_t size,
                        pal::AdpcmStreamHeader& out_header,
                        std::size_t& out_data_offset,
                        std::string* out_error) {
    out_header = {};
    out_data_offset = 0;

    if (data == nullptr || size < kAdpcmBaseHeaderSize) {
        if (out_error) {
            *out_error = "AUD_ADPCM stream truncated before base header";
        }
        return false;
    }

    pal::AdpcmStreamHeader header{};
    header.sample_rate = read_u32_le(data + 0x00);
    header.channels = data[0x04];
    header.flags = data[0x05];
    header.block_size = read_u16_le(data + 0x06);
    header.total_samples = read_u32_le(data + 0x08);
    header.loop_start = read_u32_le(data + 0x0C);
    header.loop_length = read_u32_le(data + 0x10);

    if (header.channels < 1 || header.channels > 2) {
        if (out_error) {
            *out_error = "AUD_ADPCM invalid channel count (must be 1 or 2)";
        }
        return false;
    }

    const std::size_t hdr_size = adpcm_header_size(header.channels);
    if (size < hdr_size) {
        if (out_error) {
            *out_error = "AUD_ADPCM stream truncated in channel coefficients";
        }
        return false;
    }

    std::size_t off = kAdpcmBaseHeaderSize;
    for (std::uint8_t c = 0; c < header.channels; ++c) {
        auto& cc = header.channel_coefs[c];
        for (std::size_t i = 0; i < 16; ++i) {
            cc.coefs[i] = read_i16_le(data + off + i * 2);
        }
        cc.initial_predictor_scale = read_u16_le(data + off + 0x20);
        cc.initial_hist1 = read_i16_le(data + off + 0x22);
        cc.initial_hist2 = read_i16_le(data + off + 0x24);
        cc.loop_predictor_scale = read_u16_le(data + off + 0x26);
        cc.loop_hist1 = read_i16_le(data + off + 0x28);
        cc.loop_hist2 = read_i16_le(data + off + 0x2A);
        off += kAdpcmChannelHeaderSize;
    }

    if (!validate_adpcm_payload(header, size - hdr_size, out_error)) {
        return false;
    }

    out_header = header;
    out_data_offset = hdr_size;
    return true;
}

std::size_t decode_adpcm_channel(const std::uint8_t* adpcm_data,
                                 std::size_t adpcm_bytes,
                                 const std::array<std::int16_t, 16>& coefs,
                                 AdpcmDecodeState& state,
                                 std::size_t start_sample,
                                 std::size_t sample_count,
                                 std::int16_t* dst) {
    if (adpcm_data == nullptr || dst == nullptr || sample_count == 0) {
        return 0;
    }
    const std::size_t total_frames = adpcm_bytes / kAdpcmFrameBytes;
    const std::size_t total_available = total_frames * kAdpcmSamplesPerFrame;
    if (start_sample >= total_available) {
        return 0;
    }

    std::size_t frame_idx = start_sample / kAdpcmSamplesPerFrame;
    std::size_t nibble_idx = start_sample % kAdpcmSamplesPerFrame;
    std::size_t written = 0;

    while (written < sample_count && frame_idx < total_frames) {
        const std::uint8_t* frame = adpcm_data + frame_idx * kAdpcmFrameBytes;
        const std::uint8_t hdr = frame[0];
        const std::int32_t scale = 1 << (hdr & 0x0Fu);
        const std::size_t pred_idx = static_cast<std::size_t>((hdr >> 4) & 0x07u);
        const std::int32_t coef1 = coefs[pred_idx * 2];
        const std::int32_t coef2 = coefs[pred_idx * 2 + 1];
        state.predictor_scale = hdr;

        for (; nibble_idx < kAdpcmSamplesPerFrame && written < sample_count; ++nibble_idx) {
            const std::uint8_t packed = frame[1 + (nibble_idx / 2)];
            int nibble = ((nibble_idx & 1u) == 0) ? ((packed >> 4) & 0x0Fu) : (packed & 0x0Fu);
            if (nibble >= 8) {
                nibble -= 16;
            }
            const std::int64_t delta =
                static_cast<std::int64_t>(nibble) * static_cast<std::int64_t>(scale) * 2048LL;
            const std::int64_t predicted =
                static_cast<std::int64_t>(coef1) * static_cast<std::int64_t>(state.hist1) +
                static_cast<std::int64_t>(coef2) * static_cast<std::int64_t>(state.hist2);
            const std::int64_t combined = delta + predicted + 1024LL;
            const std::int64_t shifted = (combined >= 0) ? (combined / 2048LL)
                                                         : -((-combined + 2047LL) / 2048LL);
            const std::int16_t sample = clamp_pcm16(
                static_cast<std::int32_t>(std::clamp<std::int64_t>(shifted, -32768LL, 32767LL)));
            state.hist2 = state.hist1;
            state.hist1 = sample;
            dst[written++] = sample;
        }

        nibble_idx = 0;
        ++frame_idx;
    }

    return written;
}

bool AdpcmBlockStreamer::open_memory(const std::uint8_t* stream_bytes, std::size_t size) {
    close();
    pal::AdpcmStreamHeader hdr{};
    std::size_t data_offset = 0;
    std::string err;
    if (!parse_adpcm_stream(stream_bytes, size, hdr, data_offset, &err)) {
        last_error_ = err;
        return false;
    }
    return open_split(hdr, stream_bytes + data_offset, size - data_offset);
}

bool AdpcmBlockStreamer::open_split(const pal::AdpcmStreamHeader& header,
                                    const std::uint8_t* payload_data,
                                    std::size_t payload_size) {
    close();
    if (payload_data == nullptr) {
        last_error_ = "AUD_ADPCM payload pointer is null";
        return false;
    }
    std::string err;
    if (!validate_adpcm_payload(header, payload_size, &err)) {
        last_error_ = err;
        return false;
    }

    header_ = header;
    payload_.assign(payload_data, payload_data + payload_size);
    loop_start_ = header.loop_start;
    loop_length_ = header.loop_length;
    open_ = true;
    reset();
    return true;
}

void AdpcmBlockStreamer::close() {
    header_ = {};
    payload_.clear();
    state_ = {};
    current_sample_ = 0;
    loop_start_ = 0;
    loop_length_ = 0;
    need_adpcm_seed_ = true;
    open_ = false;
    last_error_.clear();
}

void AdpcmBlockStreamer::set_loop_points(std::uint32_t loop_start, std::uint32_t loop_length) {
    if (!open_ || loop_length == 0 || loop_start >= header_.total_samples) {
        loop_start_ = 0;
        loop_length_ = 0;
        return;
    }
    loop_start_ = loop_start;
    loop_length_ = std::min(loop_length, header_.total_samples - loop_start);
}

void AdpcmBlockStreamer::reset() {
    current_sample_ = 0;
    need_adpcm_seed_ = true;
    for (std::uint8_t c = 0; c < header_.channels && c < 2; ++c) {
        state_[c].predictor_scale = header_.channel_coefs[c].initial_predictor_scale;
        state_[c].hist1 = header_.channel_coefs[c].initial_hist1;
        state_[c].hist2 = header_.channel_coefs[c].initial_hist2;
    }
}

bool AdpcmBlockStreamer::seek_sample(std::uint32_t target_sample, bool align_to_frame) {
    if (!open_) {
        return false;
    }
    std::uint32_t clamped = std::min(target_sample, header_.total_samples);
    if (align_to_frame && clamped < header_.total_samples) {
        clamped -= static_cast<std::uint32_t>(clamped % kAdpcmSamplesPerFrame);
    }
    return seek_decode_state(clamped);
}

std::size_t AdpcmBlockStreamer::channel_byte_offset(std::uint32_t block_index,
                                                    std::uint8_t channel,
                                                    std::size_t offset_in_block) const noexcept {
    const std::size_t block_stride =
        static_cast<std::size_t>(header_.block_size) * header_.channels;
    return static_cast<std::size_t>(block_index) * block_stride +
           static_cast<std::size_t>(channel) * header_.block_size + offset_in_block;
}

std::uint32_t AdpcmBlockStreamer::active_end_sample(bool loop) const noexcept {
    if (loop && loop_length_ > 0) {
        return loop_start_ + loop_length_;
    }
    return header_.total_samples;
}

bool AdpcmBlockStreamer::seek_decode_state(std::uint32_t target_sample) {
    current_sample_ = target_sample;
    need_adpcm_seed_ = true;
    if (target_sample == 0) {
        for (std::uint8_t c = 0; c < header_.channels && c < 2; ++c) {
            state_[c].predictor_scale = header_.channel_coefs[c].initial_predictor_scale;
            state_[c].hist1 = header_.channel_coefs[c].initial_hist1;
            state_[c].hist2 = header_.channel_coefs[c].initial_hist2;
        }
        return true;
    }
    if (loop_length_ > 0 && target_sample == loop_start_ &&
        header_.loop_start == loop_start_) {
        for (std::uint8_t c = 0; c < header_.channels && c < 2; ++c) {
            state_[c].predictor_scale = header_.channel_coefs[c].loop_predictor_scale;
            state_[c].hist1 = header_.channel_coefs[c].loop_hist1;
            state_[c].hist2 = header_.channel_coefs[c].loop_hist2;
        }
        return true;
    }
    // Arbitrary seek: decode forward from sample 0 using initial state.
    for (std::uint8_t c = 0; c < header_.channels && c < 2; ++c) {
        state_[c].predictor_scale = header_.channel_coefs[c].initial_predictor_scale;
        state_[c].hist1 = header_.channel_coefs[c].initial_hist1;
        state_[c].hist2 = header_.channel_coefs[c].initial_hist2;
    }
    const std::size_t samples_per_block =
        (static_cast<std::size_t>(header_.block_size) / kAdpcmFrameBytes) * kAdpcmSamplesPerFrame;
    std::vector<std::int16_t> discard(256);
    std::uint32_t pos = 0;
    while (pos < target_sample) {
        const std::uint32_t block_idx = static_cast<std::uint32_t>(pos / samples_per_block);
        const std::size_t sample_in_block = pos % samples_per_block;
        const std::size_t chunk = std::min<std::size_t>({
            static_cast<std::size_t>(target_sample - pos),
            samples_per_block - sample_in_block,
            discard.size(),
        });
        for (std::uint8_t c = 0; c < header_.channels && c < 2; ++c) {
            const std::size_t off = channel_byte_offset(block_idx, c, 0);
            decode_adpcm_channel(payload_.data() + off, header_.block_size,
                                 header_.channel_coefs[c].coefs, state_[c],
                                 sample_in_block, chunk, discard.data());
        }
        pos += static_cast<std::uint32_t>(chunk);
    }
    return true;
}

std::size_t AdpcmBlockStreamer::read_adpcm_chunk(std::uint8_t* const channel_dst[2],
                                                 std::size_t max_bytes_per_channel,
                                                 bool loop,
                                                 AdpcmDecodeState out_state[2],
                                                 bool& out_is_start_or_loop) {
    out_is_start_or_loop = false;
    if (!open_ || max_bytes_per_channel < kAdpcmFrameBytes) {
        return 0;
    }

    const std::uint32_t end_sample = active_end_sample(loop);
    if (current_sample_ >= end_sample) {
        if (loop && loop_length_ > 0) {
            seek_decode_state(loop_start_);
        } else {
            return 0;
        }
    }

    const std::size_t frames_per_block =
        static_cast<std::size_t>(header_.block_size) / kAdpcmFrameBytes;
    const std::size_t samples_per_block = frames_per_block * kAdpcmSamplesPerFrame;

    const std::uint32_t block_idx =
        static_cast<std::uint32_t>(current_sample_ / samples_per_block);
    const std::size_t sample_in_block = current_sample_ % samples_per_block;
    const std::size_t frame_in_block = sample_in_block / kAdpcmSamplesPerFrame;
    const std::size_t byte_in_block = frame_in_block * kAdpcmFrameBytes;

    const std::size_t max_frames_out = max_bytes_per_channel / kAdpcmFrameBytes;
    const std::size_t block_frames_left = frames_per_block - frame_in_block;
    const std::size_t samples_left_in_region = end_sample - current_sample_;
    const std::size_t frames_needed =
        (samples_left_in_region + kAdpcmSamplesPerFrame - 1) / kAdpcmSamplesPerFrame;
    const std::size_t frames_to_copy =
        std::min({max_frames_out, block_frames_left, frames_needed});
    if (frames_to_copy == 0) {
        return 0;
    }

    const std::size_t bytes_to_copy = frames_to_copy * kAdpcmFrameBytes;
    for (std::uint8_t c = 0; c < header_.channels && c < 2; ++c) {
        if (channel_dst[c] != nullptr) {
            const std::size_t src_off = channel_byte_offset(block_idx, c, byte_in_block);
            std::memcpy(channel_dst[c], payload_.data() + src_off, bytes_to_copy);
        }
        out_state[c] = state_[c];
    }

    out_is_start_or_loop = need_adpcm_seed_;
    need_adpcm_seed_ = false;

    const std::size_t raw_samples = frames_to_copy * kAdpcmSamplesPerFrame;
    const std::size_t sub_offset = sample_in_block % kAdpcmSamplesPerFrame;
    const std::size_t valid_samples =
        std::min(raw_samples - sub_offset, samples_left_in_region);
    current_sample_ += static_cast<std::uint32_t>(valid_samples);
    return valid_samples;
}

std::size_t AdpcmBlockStreamer::read_pcm16(std::int16_t* dst,
                                           std::size_t max_frames,
                                           bool loop) {
    if (!open_ || dst == nullptr || max_frames == 0) {
        return 0;
    }

    const std::uint8_t ch_count = header_.channels;
    const std::size_t samples_per_block =
        (static_cast<std::size_t>(header_.block_size) / kAdpcmFrameBytes) * kAdpcmSamplesPerFrame;
    const bool use_loop = loop && loop_length_ > 0;
    const std::uint32_t end_sample = active_end_sample(loop);

    std::int16_t ch_buf[2][128]{};
    std::size_t written = 0;

    while (written < max_frames) {
        if (current_sample_ >= end_sample) {
            if (use_loop) {
                seek_decode_state(loop_start_);
            } else {
                break;
            }
        }

        const std::uint32_t block_idx =
            static_cast<std::uint32_t>(current_sample_ / samples_per_block);
        const std::size_t sample_in_block = current_sample_ % samples_per_block;
        const std::size_t batch = std::min<std::size_t>({
            max_frames - written,
            static_cast<std::size_t>(end_sample - current_sample_),
            samples_per_block - sample_in_block,
            128,
        });
        if (batch == 0) {
            break;
        }

        for (std::uint8_t c = 0; c < ch_count; ++c) {
            const std::size_t src_off = channel_byte_offset(block_idx, c, 0);
            decode_adpcm_channel(payload_.data() + src_off, header_.block_size,
                                 header_.channel_coefs[c].coefs, state_[c],
                                 sample_in_block, batch, ch_buf[c]);
        }

        std::int16_t* out = dst + written * ch_count;
        if (ch_count == 1) {
            std::memcpy(out, ch_buf[0], batch * sizeof(std::int16_t));
        } else {
            for (std::size_t i = 0; i < batch; ++i) {
                out[i * 2] = ch_buf[0][i];
                out[i * 2 + 1] = ch_buf[1][i];
            }
        }

        written += batch;
        current_sample_ += static_cast<std::uint32_t>(batch);
    }

    return written;
}

}  // namespace pocketxp::audio
