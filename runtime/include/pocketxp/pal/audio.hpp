// SPDX-License-Identifier: MIT
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

namespace pocketxp::pal {

enum class AudioTrackKind : std::uint8_t {
    BGM = 0,
    BGS = 1,
    ME = 2,
    SE = 3,
};

struct AdpcmChannelCoefs {
    std::array<std::int16_t, 16> coefs{};
    std::uint16_t initial_predictor_scale = 0;
    std::int16_t initial_hist1 = 0;
    std::int16_t initial_hist2 = 0;
    std::uint16_t loop_predictor_scale = 0;
    std::int16_t loop_hist1 = 0;
    std::int16_t loop_hist2 = 0;
};

struct AdpcmStreamHeader {
    std::uint32_t sample_rate = 0;
    std::uint8_t channels = 0;
    std::uint8_t flags = 0;
    std::uint16_t block_size = 0;
    std::uint32_t total_samples = 0;
    std::uint32_t loop_start = 0;
    std::uint32_t loop_length = 0;
    std::array<AdpcmChannelCoefs, 2> channel_coefs{};
};

struct AudioPlayParams {
    int volume = 100;             // [0, 100]
    int pitch = 100;              // [50, 150]
    std::uint32_t loop_start = 0;
    std::uint32_t loop_length = 0;
    std::uint64_t start_pos_samples = 0;
    // Optional stable key for cached SE playback (e.g. resolved VFS path).
    std::string cache_key;
};

class IAudioBackend {
public:
    virtual ~IAudioBackend() = default;

    virtual bool init() = 0;
    virtual void shutdown() = 0;
    virtual void update(double delta_seconds) = 0;

    virtual bool play_stream(AudioTrackKind track,
                             const std::string& path,
                             const AudioPlayParams& params) = 0;
    virtual bool play_adpcm_stream(AudioTrackKind track,
                                   const AdpcmStreamHeader& header,
                                   const void* data,
                                   std::size_t data_size,
                                   const AudioPlayParams& params) = 0;

    virtual void stop(AudioTrackKind track) = 0;
    virtual void fade(AudioTrackKind track, std::uint32_t duration_ms) = 0;
    virtual void set_volume(AudioTrackKind track, int volume) = 0;
    virtual void set_pitch(AudioTrackKind track, int pitch) = 0;

    virtual std::uint64_t position_samples(AudioTrackKind track) const = 0;
    virtual bool is_playing(AudioTrackKind track) const = 0;

    virtual void stop_all_se() = 0;
    virtual void pause_all() = 0;
    virtual void resume_all() = 0;

    virtual bool load_se_cache(const std::string& path) = 0;
    virtual void clear_se_cache() = 0;

    // Plays a previously cached SE identified by `cache_key`. Backends that do
    // not implement keyed SE caching return false so callers can load and play.
    virtual bool play_cached_se(const std::string& cache_key,
                                const AudioPlayParams& params) {
        (void)cache_key;
        (void)params;
        return false;
    }
};

}  // namespace pocketxp::pal
