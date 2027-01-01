// SPDX-License-Identifier: MIT
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "common.hpp"
#include "pocketxp/pal/audio.hpp"

namespace pxp_pack {

struct PcmAudio {
    std::uint32_t sample_rate = 0;
    std::uint8_t channels = 0;  // 1 or 2
    std::uint32_t total_frames = 0;
    std::uint32_t loop_start = 0;
    std::uint32_t loop_length = 0;
    // Deinterleaved PCM16 samples: channel_samples[c].size() == total_frames.
    std::vector<std::int16_t> channel_samples[2];
};

struct AudioPackResult {
    bool converted_to_adpcm = false;
    std::vector<std::uint8_t> payload;
    std::uint16_t asset_flags = 0;
    std::uint32_t sample_rate = 0;
    std::uint8_t channels = 0;
    std::uint32_t loop_start = 0;
    std::uint32_t loop_length = 0;
    std::string warning;
};

// Clean-room MIT Nintendo DSP-ADPCM encoder producing canonical AUD_ADPCM bytes
// compatible with pocketxp::audio::parse_adpcm_stream and AdpcmBlockStreamer.
bool encode_dsp_adpcm(const PcmAudio& pcm,
                      std::vector<std::uint8_t>& out_payload,
                      std::uint16_t& out_asset_flags,
                      std::string* out_error = nullptr);

// Packs WAV (via WavDecoder), OGG (via libvorbisfile if compiled or ffmpeg fallback,
// always preserving native LOOPSTART/LOOPLENGTH comment parsing), or MP3/MID
// (via ffmpeg subprocess if installed on PATH). Falls back cleanly to raw bytes with
// a warning if decoding is unavailable.
bool pack_audio_asset(const std::uint8_t* data,
                      std::size_t size,
                      std::string_view ext,
                      AudioModeOption mode,
                      AudioPackResult& out,
                      std::string* out_error = nullptr);

}  // namespace pxp_pack
