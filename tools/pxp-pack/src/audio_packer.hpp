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
    // True when a .mid/.midi input was converted to AUD_ADPCM.
    bool midi_rendered = false;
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

// Linearly resamples PCM in place to at most max_sample_rate Hz, scaling
// total_frames and loop_start/loop_length proportionally. No-op if max_sample_rate
// is 0 or the input is already at/below the target rate.
void downsample_pcm_linear(PcmAudio& pcm, std::uint32_t max_sample_rate);

// Packs WAV (via WavDecoder), OGG (via libvorbisfile if compiled or ffmpeg fallback,
// always preserving native LOOPSTART/LOOPLENGTH comment parsing), MP3 (via ffmpeg
// subprocess if installed on PATH), or MIDI (rendered offline through fluidsynth
// when `soundfont_path` is set, with ffmpeg fallback). `max_sample_rate` > 0
// downsamples decoded PCM before DSP-ADPCM encoding (loop points are scaled
// proportionally). Falls back cleanly to raw bytes with a warning if decoding is
// unavailable.
bool pack_audio_asset(const std::uint8_t* data,
                      std::size_t size,
                      std::string_view ext,
                      AudioModeOption mode,
                      AudioPackResult& out,
                      std::string* out_error = nullptr,
                      std::uint32_t max_sample_rate = 0,
                      const std::string& soundfont_path = {});

// Renders a Standard MIDI File buffer to PCM16 WAV using the external `fluidsynth`
// subprocess on PATH:
//   fluidsynth -ni -F <out.wav> -r <sample_rate> <soundfont_path> <in.mid>
// Uses unique temporary files in the system temp directory with RAII cleanup.
// Returns false with a descriptive out_error when soundfont_path is empty or
// missing, fluidsynth is not on PATH, or the rendered output is not a RIFF WAV.
bool render_midi_to_wav_fluidsynth(const std::uint8_t* data,
                                   std::size_t size,
                                   const std::string& soundfont_path,
                                   std::uint32_t sample_rate,
                                   std::vector<std::uint8_t>& out_wav,
                                   std::string* out_error = nullptr);

// Attempts to transcode an MP3 buffer to Ogg Vorbis via
// `ffmpeg -y -v error -i <in.mp3> -c:a libvorbis -q:a 4 <out.ogg>`.
// Returns true and fills out_ogg on success. Returns false (leaving out_ogg
// empty and out_error descriptive) when ffmpeg is unavailable, lacks libvorbis,
// or fails to produce a valid Ogg stream, allowing callers to fall back cleanly.
bool transcode_mp3_to_ogg_ffmpeg(const std::uint8_t* data,
                                 std::size_t size,
                                 std::vector<std::uint8_t>& out_ogg,
                                 std::string* out_error = nullptr);

}  // namespace pxp_pack
