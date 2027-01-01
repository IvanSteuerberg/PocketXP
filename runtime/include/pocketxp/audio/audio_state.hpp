// SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>

#include "pocketxp/pal/audio.hpp"

namespace pocketxp::audio {

// Clamps RGSS1 Audio volume to [0, 100].
int clamp_audio_volume(int volume) noexcept;

// Clamps RGSS1 Audio pitch to [50, 150].
int clamp_audio_pitch(int pitch) noexcept;

// Converts [0, 100] volume to linear gain [0.0f, 1.0f].
float volume_to_gain(int volume) noexcept;

// Shared RGSS1 playback state machine for a single stream track (BGM, BGS, or ME).
struct StreamTrackState {
    bool active = false;
    bool paused_by_global = false;
    bool ducked_by_me = false;
    bool fading = false;

    int volume = 100;          // [0, 100]
    int pitch = 100;           // [50, 150]
    float fade_gain = 1.0f;    // [0.0f, 1.0f]
    float fade_rate_per_sec = 0.0f;

    std::uint32_t sample_rate = 44100;
    std::uint32_t total_samples = 0;
    std::uint32_t loop_start = 0;
    std::uint32_t loop_length = 0;
    std::uint64_t position_samples = 0;

    bool is_effectively_paused() const noexcept {
        return paused_by_global || ducked_by_me;
    }

    float effective_gain() const noexcept {
        if (!active || is_effectively_paused()) {
            return 0.0f;
        }
        return volume_to_gain(volume) * fade_gain;
    }

    void start(const pal::AudioPlayParams& params,
               std::uint32_t rate,
               std::uint32_t total,
               std::uint32_t default_loop_start,
               std::uint32_t default_loop_length);
    void stop();
    void begin_fade(std::uint32_t duration_ms);

    // Advances fade envelope by `delta_seconds`. Returns true if the fade
    // completed and stopped the track.
    bool update_fade(double delta_seconds);
};

}  // namespace pocketxp::audio
