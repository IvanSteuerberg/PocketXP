// SPDX-License-Identifier: MIT
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "pocketxp/pal/audio.hpp"

namespace pocketxp::audio {

// Nintendo DSP-ADPCM framing constants.
// Each 8-byte frame holds 1 predictor/scale header byte + 7 bytes (14 signed 4-bit nibbles).
inline constexpr std::size_t kAdpcmFrameBytes = 8;
inline constexpr std::size_t kAdpcmSamplesPerFrame = 14;

// Serialized AUD_ADPCM payload header layout (little-endian):
//   Base header (20 bytes):
//     0x00: uint32 sample_rate
//     0x04: uint8  channels (1 or 2)
//     0x05: uint8  flags
//     0x06: uint16 block_size (bytes per channel per block, non-zero multiple of 8)
//     0x08: uint32 total_samples
//     0x0C: uint32 loop_start
//     0x10: uint32 loop_length
//   Per-channel state (channels * 44 bytes):
//     0x00: 16 * int16 coefs (32 bytes)
//     0x20: uint16 initial_predictor_scale
//     0x22: int16  initial_hist1
//     0x24: int16  initial_hist2
//     0x26: uint16 loop_predictor_scale
//     0x28: int16  loop_hist1
//     0x2A: int16  loop_hist2
//   Payload:
//     Interleaved blocks of `block_size` bytes per channel.
inline constexpr std::size_t kAdpcmBaseHeaderSize = 20;
inline constexpr std::size_t kAdpcmChannelHeaderSize = 44;

inline constexpr std::size_t adpcm_header_size(std::uint8_t channels) noexcept {
    return kAdpcmBaseHeaderSize + static_cast<std::size_t>(channels) * kAdpcmChannelHeaderSize;
}

inline constexpr std::size_t adpcm_bytes_for_samples(std::uint32_t samples) noexcept {
    const std::size_t full_frames = static_cast<std::size_t>(samples) / kAdpcmSamplesPerFrame;
    const std::size_t rem_samples = static_cast<std::size_t>(samples) % kAdpcmSamplesPerFrame;
    if (rem_samples == 0) {
        return full_frames * kAdpcmFrameBytes;
    }
    return (full_frames + 1) * kAdpcmFrameBytes;
}

// Per-channel predictor/history state for Nintendo DSP-ADPCM decoding.
struct AdpcmDecodeState {
    std::uint16_t predictor_scale = 0;
    std::int16_t hist1 = 0;
    std::int16_t hist2 = 0;
};

// Serializes an AdpcmStreamHeader to canonical little-endian AUD_ADPCM bytes.
std::vector<std::uint8_t> serialize_adpcm_header(const pal::AdpcmStreamHeader& header);

// Validates and parses an AUD_ADPCM header + checks payload bounds.
bool parse_adpcm_stream(const std::uint8_t* data,
                        std::size_t size,
                        pal::AdpcmStreamHeader& out_header,
                        std::size_t& out_data_offset,
                        std::string* out_error = nullptr);

// Validates an externally supplied header against raw interleaved block data.
bool validate_adpcm_payload(const pal::AdpcmStreamHeader& header,
                            std::size_t data_size,
                            std::string* out_error = nullptr);

// Clean-room MIT Nintendo DSP-ADPCM reference decoder.
// Decodes up to `sample_count` samples from a contiguous single-channel ADPCM
// buffer starting at `start_sample` (relative to `adpcm_data`), updating `state`.
// Returns the number of PCM16 samples written to `dst`.
std::size_t decode_adpcm_channel(const std::uint8_t* adpcm_data,
                                 std::size_t adpcm_bytes,
                                 const std::array<std::int16_t, 16>& coefs,
                                 AdpcmDecodeState& state,
                                 std::size_t start_sample,
                                 std::size_t sample_count,
                                 std::int16_t* dst);

// Streams interleaved AUD_ADPCM blocks either as raw per-channel DSP-ADPCM bytes
// (for 3DS hardware `NDSP_FORMAT_MONO_ADPCM`) or as decoded interleaved PCM16
// (for host verification tests).
class AdpcmBlockStreamer {
public:
    bool open_memory(const std::uint8_t* stream_bytes, std::size_t size);
    bool open_split(const pal::AdpcmStreamHeader& header,
                    const std::uint8_t* payload_data,
                    std::size_t payload_size);
    void close();

    bool is_open() const noexcept { return open_; }
    const pal::AdpcmStreamHeader& header() const noexcept { return header_; }
    const std::string& last_error() const noexcept { return last_error_; }

    void set_loop_points(std::uint32_t loop_start, std::uint32_t loop_length);
    void reset();
    // Seeks to `target_sample` (clamped to `total_samples`). When `align_to_frame`
    // is true, aligns down to a 14-sample DSP-ADPCM frame boundary for hardware chunks.
    bool seek_sample(std::uint32_t target_sample, bool align_to_frame = false);

    std::uint32_t tell_sample() const noexcept { return current_sample_; }
    bool has_loop() const noexcept { return loop_length_ > 0; }
    std::uint32_t loop_start() const noexcept { return loop_start_; }
    std::uint32_t loop_length() const noexcept { return loop_length_; }

    // Reads the next contiguous per-channel DSP-ADPCM block slice for hardware playback.
    // `channel_dst[c]` receives up to `header.block_size` bytes for channel `c`.
    // Returns number of valid samples in this chunk (0 at EOF when not looping).
    // `out_is_start_or_loop` is set true when `out_state[c]` should be loaded into
    // `ndspWaveBuf.adpcm_data` (start of stream or loop wrap).
    std::size_t read_adpcm_chunk(std::uint8_t* const channel_dst[2],
                                 std::size_t max_bytes_per_channel,
                                 bool loop,
                                 AdpcmDecodeState out_state[2],
                                 bool& out_is_start_or_loop);

    // Reference helper: decodes up to `max_frames` interleaved PCM16 frames.
    std::size_t read_pcm16(std::int16_t* dst, std::size_t max_frames, bool loop);

private:
    bool seek_decode_state(std::uint32_t target_sample);
    std::size_t channel_byte_offset(std::uint32_t block_index,
                                    std::uint8_t channel,
                                    std::size_t offset_in_block) const noexcept;
    std::uint32_t active_end_sample(bool loop) const noexcept;

    pal::AdpcmStreamHeader header_{};
    std::vector<std::uint8_t> payload_;
    std::array<AdpcmDecodeState, 2> state_{};
    std::uint32_t current_sample_ = 0;
    std::uint32_t loop_start_ = 0;
    std::uint32_t loop_length_ = 0;
    bool need_adpcm_seed_ = true;
    bool open_ = false;
    std::string last_error_;
};

}  // namespace pocketxp::audio
