// SPDX-License-Identifier: MIT
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace pocketxp::audio {

struct WavInfo {
    std::uint32_t sample_rate = 0;
    std::uint16_t channels = 0;
    std::uint16_t bits_per_sample = 0;
    std::uint64_t total_frames = 0;
    std::uint32_t loop_start = 0;
    std::uint32_t loop_length = 0;
    bool has_loop = false;
};

// Clean-room streaming WAV reader supporting PCM8 (unsigned) and PCM16
// (signed little-endian), mono or stereo, with optional RIFF `smpl` loop points.
class WavDecoder {
public:
    WavDecoder() = default;
    ~WavDecoder();

    WavDecoder(const WavDecoder&) = delete;
    WavDecoder& operator=(const WavDecoder&) = delete;
    WavDecoder(WavDecoder&& other) noexcept;
    WavDecoder& operator=(WavDecoder&& other) noexcept;

    bool open_file(const std::string& path);
    bool open_memory(const std::uint8_t* data, std::size_t size);
    void close();

    bool is_open() const noexcept { return open_; }
    const WavInfo& info() const noexcept { return info_; }
    const std::string& last_error() const noexcept { return last_error_; }

    void set_loop_points(std::uint32_t loop_start, std::uint32_t loop_length);
    bool seek_frame(std::uint64_t frame);
    std::uint64_t tell_frame() const noexcept { return current_frame_; }

    // Decodes up to `max_frames` interleaved PCM16 frames into `dst`.
    // `dst` must hold at least `max_frames * info().channels` samples.
    // Returns the number of frames decoded.
    std::size_t read_pcm16(std::int16_t* dst, std::size_t max_frames, bool loop);

private:
    bool parse_stream();
    bool read_bytes(void* dst, std::size_t count);
    bool seek_abs(std::uint64_t offset);
    std::uint64_t stream_size() const noexcept { return stream_size_; }
    void reset_state();

    std::FILE* file_ = nullptr;
    std::vector<std::uint8_t> memory_;
    std::size_t memory_pos_ = 0;
    std::uint64_t stream_size_ = 0;

    std::uint64_t data_offset_ = 0;
    std::uint64_t data_size_ = 0;
    std::uint64_t current_frame_ = 0;
    WavInfo info_{};
    bool open_ = false;
    std::string last_error_;
};

}  // namespace pocketxp::audio
