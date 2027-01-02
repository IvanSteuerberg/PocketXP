// SPDX-License-Identifier: MIT
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

#include "pocketxp/pal/audio.hpp"

namespace pocketxp::platform3ds {

// Nintendo 3DS libctru ndsp audio backend.
// Runs streaming and decoding on a dedicated Core 2 worker thread on New 3DS
// (falling back cleanly to Core 1 / Core 0 on Old 3DS or restricted exheaders).
// Voice layout across all 24 ndsp hardware voices:
//   ch 0..1  : BGM (paired stereo L/R)
//   ch 2..3  : BGS (paired stereo L/R)
//   ch 4..5  : ME  (paired stereo L/R; ducks/pauses BGM while active)
//   ch 6..23 : SE  (18 polyphonic voices, LRU steal, linearAlloc cache)
class AudioNdsp final : public pal::IAudioBackend {
public:
    AudioNdsp();
    ~AudioNdsp() override;

    AudioNdsp(const AudioNdsp&) = delete;
    AudioNdsp& operator=(const AudioNdsp&) = delete;

    bool init() override;
    void shutdown() override;
    void update(double delta_seconds) override;

    bool play_stream(pal::AudioTrackKind track,
                     const std::string& path,
                     const pal::AudioPlayParams& params) override;
    bool play_adpcm_stream(pal::AudioTrackKind track,
                           const pal::AdpcmStreamHeader& header,
                           const void* data,
                           std::size_t data_size,
                           const pal::AudioPlayParams& params) override;

    void stop(pal::AudioTrackKind track) override;
    void fade(pal::AudioTrackKind track, std::uint32_t duration_ms) override;
    void set_volume(pal::AudioTrackKind track, int volume) override;
    void set_pitch(pal::AudioTrackKind track, int pitch) override;

    std::uint64_t position_samples(pal::AudioTrackKind track) const override;
    bool is_playing(pal::AudioTrackKind track) const override;

    void stop_all_se() override;
    void pause_all() override;
    void resume_all() override;

    bool load_se_cache(const std::string& path) override;
    void clear_se_cache() override;
    bool play_cached_se(const std::string& cache_key,
                        const pal::AudioPlayParams& params) override;

    bool is_hardware_ready() const noexcept;
    int worker_core_id() const noexcept;
    std::size_t se_cache_bytes_used() const noexcept;
    std::size_t se_cache_budget_bytes() const noexcept;
    std::uint32_t active_se_voices() const noexcept;
    std::uint64_t cached_se_miss_count() const noexcept;
    bool any_stream_playing() const noexcept;

private:
    struct Impl;
    Impl* impl_ = nullptr;
};

}  // namespace pocketxp::platform3ds
