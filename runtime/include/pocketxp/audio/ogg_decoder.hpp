// SPDX-License-Identifier: MIT
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace pocketxp::audio {

struct OggInfo {
    std::uint32_t sample_rate = 0;
    std::uint16_t channels = 0;
    std::uint64_t total_frames = 0;
    std::uint32_t loop_start = 0;
    std::uint32_t loop_length = 0;
    bool has_loop = false;
    bool using_tremor = false;
};

// Parses case-insensitive Vorbis comment entries for LOOPSTART and LOOPLENGTH.
// Returns true if a valid LOOPSTART tag was found.
bool parse_vorbis_comment_loop_tags(const std::vector<std::string>& comments,
                                    std::uint32_t& out_loop_start,
                                    std::uint32_t& out_loop_length,
                                    bool& out_has_loop);

// Extracts Vorbis comment strings (packet type 0x03, "vorbis") and optional
// identification header rate/channels (packet type 0x01, "vorbis") from raw OGG
// container bytes. Works on both host and 3DS without external libraries.
bool parse_ogg_vorbis_headers_from_memory(const std::uint8_t* data,
                                          std::size_t size,
                                          std::uint32_t& out_sample_rate,
                                          std::uint16_t& out_channels,
                                          std::vector<std::string>& out_comments,
                                          std::string* out_error = nullptr);

// Streaming OGG Vorbis decoder.
// Uses integer-only libvorbisidec (Tremor) when compiled with POCKETXP_HAVE_TREMOR
// or on Nintendo 3DS (__3DS__). On host builds without Tremor, still parses OGG
// identification and Vorbis comment loop tags cleanly for metadata validation.
class OggDecoder {
public:
    OggDecoder();
    ~OggDecoder();

    OggDecoder(const OggDecoder&) = delete;
    OggDecoder& operator=(const OggDecoder&) = delete;

    bool open_file(const std::string& path);
    bool open_memory(const std::uint8_t* data, std::size_t size);
    void close();

    bool is_open() const noexcept { return open_; }
    const OggInfo& info() const noexcept { return info_; }
    const std::string& last_error() const noexcept { return last_error_; }

    void set_loop_points(std::uint32_t loop_start, std::uint32_t loop_length);
    bool seek_frame(std::uint64_t frame);
    std::uint64_t tell_frame() const noexcept { return current_frame_; }

    // Decodes up to `max_frames` interleaved PCM16 frames into `dst`.
    // Returns 0 when EOF is reached or when Tremor decoding is unavailable.
    std::size_t read_pcm16(std::int16_t* dst, std::size_t max_frames, bool loop);

private:
    struct Impl;
    Impl* impl_ = nullptr;
    OggInfo info_{};
    std::uint64_t current_frame_ = 0;
    bool open_ = false;
    std::string last_error_;
};

}  // namespace pocketxp::audio
