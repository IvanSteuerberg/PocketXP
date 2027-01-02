// SPDX-License-Identifier: MIT
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "pocketxp/audio/audio_state.hpp"
#include "pocketxp/pal/audio.hpp"

namespace pocketxp::host {

// Deterministic headless IAudioBackend for host builds and automated CI tests.
// Tracks BGM/BGS/ME/SE state, pitch-scaled sample positions, linear fade curves,
// ME-ducks-BGM state machine, and SE cache metadata without audio hardware.
class AudioHeadless final : public pal::IAudioBackend {
public:
    AudioHeadless() = default;
    ~AudioHeadless() override = default;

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

    // Test / inspection helpers.
    void register_virtual_stream(const std::string& path,
                                 std::uint32_t sample_rate,
                                 std::uint32_t total_samples,
                                 std::uint32_t loop_start = 0,
                                 std::uint32_t loop_length = 0);
    bool is_initialized() const noexcept { return initialized_; }
    bool is_paused() const noexcept { return global_paused_; }
    bool is_bgm_ducked() const noexcept { return tracks_[0].ducked_by_me; }
    std::string active_path(pal::AudioTrackKind track) const;
    float effective_gain(pal::AudioTrackKind track) const;
    int track_volume(pal::AudioTrackKind track) const;
    int track_pitch(pal::AudioTrackKind track) const;
    std::size_t se_voice_count() const noexcept { return se_voices_.size(); }
    bool is_se_cached(const std::string& path) const;
    std::size_t se_cache_size() const noexcept { return se_cache_.size(); }
    std::size_t cached_se_hit_count() const noexcept { return cached_se_hit_count_; }

private:
    struct VirtualStreamInfo {
        std::uint32_t sample_rate = 44100;
        std::uint32_t total_samples = 0;
        std::uint32_t loop_start = 0;
        std::uint32_t loop_length = 0;
    };

    struct SeVoice {
        std::string path;
        audio::StreamTrackState state{};
    };

    bool resolve_stream_metadata(const std::string& path, VirtualStreamInfo& out_info) const;
    void start_track_internal(pal::AudioTrackKind track,
                              const std::string& path,
                              const VirtualStreamInfo& info,
                              const pal::AudioPlayParams& params);
    void advance_stream(pal::AudioTrackKind track, double delta_seconds);
    void resume_bgm_if_ducked();

    static std::size_t track_index(pal::AudioTrackKind track) noexcept {
        return static_cast<std::size_t>(track);
    }

    bool initialized_ = false;
    bool global_paused_ = false;
    audio::StreamTrackState tracks_[3]{};  // BGM, BGS, ME
    std::string track_paths_[3]{};
    std::vector<SeVoice> se_voices_;
    std::unordered_map<std::string, VirtualStreamInfo> virtual_streams_;
    std::unordered_map<std::string, VirtualStreamInfo> se_cache_;
    std::size_t cached_se_hit_count_ = 0;
};

}  // namespace pocketxp::host
