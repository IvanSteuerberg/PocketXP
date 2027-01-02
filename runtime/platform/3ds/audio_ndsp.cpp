// SPDX-License-Identifier: MIT
#include "audio_ndsp.hpp"

#ifdef __3DS__

#include <3ds.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <list>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "pocketxp/audio/adpcm_stream.hpp"
#include "pocketxp/audio/audio_state.hpp"
#include "pocketxp/audio/ogg_decoder.hpp"
#include "pocketxp/audio/wav_decoder.hpp"

namespace pocketxp::platform3ds {
namespace {

constexpr int kBgmLeftCh = 0;
constexpr int kBgsLeftCh = 2;
constexpr int kMeLeftCh = 4;
constexpr int kSeFirstCh = 6;
constexpr int kSeVoiceCount = 18;
constexpr int kTotalVoices = 24;

constexpr std::size_t kWorkerStackBytes = 64 * 1024;
constexpr std::size_t kPcmBufFrames = 2048;
constexpr std::size_t kPcmBufBytes = kPcmBufFrames * 2 * sizeof(std::int16_t);
constexpr std::size_t kAdpcmBufBytes = 8192;
constexpr std::size_t kSeCacheBudgetNew3ds = 4 * 1024 * 1024;
constexpr std::size_t kSeCacheBudgetOld3ds = 2 * 1024 * 1024;
constexpr std::size_t kMaxSingleSeBytes = 1024 * 1024;
constexpr std::size_t kMaxAdpcmPayloadBytes = 16 * 1024 * 1024;
constexpr std::size_t kLinearAudioFloorBytes = 2 * 1024 * 1024;

std::string lower_extension(const std::string& path) {
    const std::size_t dot = path.find_last_of('.');
    if (dot == std::string::npos) {
        return {};
    }
    std::string ext = path.substr(dot);
    for (char& ch : ext) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return ext;
}

void set_channel_stereo_mix(int ch, float left, float right) {
    float mix[12]{};
    mix[0] = left;
    mix[1] = right;
    ndspChnSetMix(ch, mix);
}

void set_adpcm_coefs_from_i16(int ch, const std::array<std::int16_t, 16>& src) {
    u16 dst[16]{};
    std::memcpy(dst, src.data(), sizeof(dst));
    ndspChnSetAdpcmCoefs(ch, dst);
}

// Unified SE cache entry: either PCM16 (WAV/OGG) or mono DSP-ADPCM data, both
// stored in linearAlloc memory under the shared SE cache budget.
struct CachedSeEntry {
    std::string path;
    bool is_adpcm = false;
    std::uint32_t sample_rate = 0;
    std::uint16_t channels = 0;
    std::uint32_t total_samples = 0;
    std::size_t byte_size = 0;
    void* linear_buf = nullptr;
    std::array<std::int16_t, 16> adpcm_coefs{};
    std::uint16_t initial_predictor_scale = 0;
    std::int16_t initial_hist1 = 0;
    std::int16_t initial_hist2 = 0;
};

enum class StreamFormat : std::uint8_t {
    None = 0,
    WavPcm16 = 1,
    OggPcm16 = 2,
    Adpcm = 3,
};

struct StreamSlot {
    int base_ch = 0;
    StreamFormat format = StreamFormat::None;
    audio::StreamTrackState state{};
    audio::WavDecoder wav{};
    audio::OggDecoder ogg{};
    audio::AdpcmBlockStreamer adpcm{};

    // Double buffers in linearAlloc (ch 0 and ch 1 for stereo paired ADPCM).
    void* pcm_bufs[2]{};
    void* adpcm_bufs[2][2]{};
    ndspWaveBuf wave_bufs[2][2]{};
    ndspAdpcmData adpcm_state[2][2]{};
    std::uint64_t buf_base_sample[2]{};
    std::uint32_t buf_sample_count[2]{};
    std::uint16_t buf_seq_id[2]{};
    bool buf_active[2]{};
    bool eof_reached = false;

    std::atomic<std::uint64_t> atomic_pos{0};
    std::atomic<bool> atomic_playing{false};
};

struct SeVoiceSlot {
    int ch = kSeFirstCh;
    bool active = false;
    bool paused = false;
    bool fading = false;
    int volume = 100;
    int pitch = 100;
    float fade_gain = 1.0f;
    float fade_rate = 0.0f;
    std::uint32_t sample_rate = 44100;
    std::uint64_t started_tick = 0;
    void* owned_linear_buf = nullptr;
    const void* borrowed_linear_buf = nullptr;
    ndspWaveBuf wave_buf{};
    ndspAdpcmData adpcm_state{};
};

enum class CmdType : std::uint8_t {
    PlayFile = 0,
    PlayAdpcm = 1,
    Stop = 2,
    Fade = 3,
    SetVolume = 4,
    SetPitch = 5,
    StopAllSe = 6,
    PauseAll = 7,
    ResumeAll = 8,
    LoadSeCache = 9,
    ClearSeCache = 10,
    PlayCachedSe = 11,
};

struct AudioCommand {
    CmdType type = CmdType::Stop;
    pal::AudioTrackKind track = pal::AudioTrackKind::BGM;
    std::string path;
    pal::AudioPlayParams params{};
    pal::AdpcmStreamHeader adpcm_header{};
    std::vector<std::uint8_t> adpcm_data;
    std::uint32_t fade_ms = 0;
    int value = 100;
};

}  // namespace

struct AudioNdsp::Impl {
    bool initialized = false;
    bool hw_ready = false;
    bool is_new3ds = false;
    int core_id = -1;
    std::size_t se_cache_budget = kSeCacheBudgetOld3ds;
    std::size_t se_cache_used = 0;
    bool global_paused = false;

    LightLock cmd_lock{};
    LightEvent wake_event{};
    std::vector<AudioCommand> cmd_queue;
    Thread worker_thread = nullptr;
    std::atomic<bool> stop_requested{false};
    std::atomic<bool> any_se_playing{false};
    std::atomic<std::size_t> atomic_se_cache_used{0};
    std::atomic<std::uint32_t> atomic_active_se_voices{0};
    std::atomic<std::uint64_t> atomic_cached_se_misses{0};
    std::atomic<bool> atomic_any_stream_playing{false};
    std::uint64_t last_tick_ms = 0;
    std::uint64_t se_birth_counter = 0;

    StreamSlot streams[3]{};  // BGM, BGS, ME
    SeVoiceSlot se_voices[kSeVoiceCount]{};

    struct DeferredLinearFree {
        void* buf = nullptr;
        std::uint64_t ready_ms = 0;
    };

    std::list<CachedSeEntry> se_lru;
    std::unordered_map<std::string, std::list<CachedSeEntry>::iterator> se_map;
    std::vector<DeferredLinearFree> deferred_se_frees;

    // Mirror of se_map keys for lock-free (guarded) lookup from Core 0 via
    // play_cached_se before a command is enqueued to the worker thread.
    LightLock cached_se_lock{};
    std::unordered_set<std::string> cached_se_keys;

    void mark_se_key_cached(const std::string& key) {
        LightLock_Lock(&cached_se_lock);
        cached_se_keys.insert(key);
        LightLock_Unlock(&cached_se_lock);
    }

    void unmark_se_key_cached(const std::string& key) {
        LightLock_Lock(&cached_se_lock);
        const auto it = cached_se_keys.find(key);
        if (it != cached_se_keys.end()) {
            cached_se_keys.erase(it);
        }
        LightLock_Unlock(&cached_se_lock);
    }

    void drain_deferred_se_frees(bool force) {
        if (deferred_se_frees.empty()) {
            return;
        }
        const std::uint64_t now_ms = osGetTime();
        std::size_t write_idx = 0;
        for (std::size_t i = 0; i < deferred_se_frees.size(); ++i) {
            auto& item = deferred_se_frees[i];
            if (force || now_ms >= item.ready_ms) {
                if (item.buf != nullptr) {
                    linearFree(item.buf);
                }
            } else {
                deferred_se_frees[write_idx++] = item;
            }
        }
        deferred_se_frees.resize(write_idx);
    }

    static void dsp_callback(void* userdata) {
        auto* self = static_cast<Impl*>(userdata);
        if (self != nullptr) {
            LightEvent_Signal(&self->wake_event);
        }
    }

    static void worker_entry(void* userdata) {
        auto* self = static_cast<Impl*>(userdata);
        if (self != nullptr) {
            self->worker_loop();
        }
    }

    bool alloc_stream_buffers() {
        const int base_channels[3] = {kBgmLeftCh, kBgsLeftCh, kMeLeftCh};
        for (int s = 0; s < 3; ++s) {
            StreamSlot& slot = streams[s];
            slot.base_ch = base_channels[s];
            for (int b = 0; b < 2; ++b) {
                slot.pcm_bufs[b] = linearAlloc(kPcmBufBytes);
                if (slot.pcm_bufs[b] == nullptr) {
                    return false;
                }
                for (int c = 0; c < 2; ++c) {
                    slot.adpcm_bufs[c][b] = linearAlloc(kAdpcmBufBytes);
                    if (slot.adpcm_bufs[c][b] == nullptr) {
                        return false;
                    }
                }
            }
        }
        return true;
    }

    void free_stream_buffers() {
        for (int s = 0; s < 3; ++s) {
            StreamSlot& slot = streams[s];
            for (int b = 0; b < 2; ++b) {
                if (slot.pcm_bufs[b] != nullptr) {
                    linearFree(slot.pcm_bufs[b]);
                    slot.pcm_bufs[b] = nullptr;
                }
                for (int c = 0; c < 2; ++c) {
                    if (slot.adpcm_bufs[c][b] != nullptr) {
                        linearFree(slot.adpcm_bufs[c][b]);
                        slot.adpcm_bufs[c][b] = nullptr;
                    }
                }
            }
        }
    }

    void enqueue(AudioCommand cmd) {
        if (!hw_ready) {
            return;
        }
        LightLock_Lock(&cmd_lock);
        cmd_queue.push_back(std::move(cmd));
        LightLock_Unlock(&cmd_lock);
        LightEvent_Signal(&wake_event);
    }

    void stop_stream_slot(int idx, bool resume_bgm_if_me) {
        StreamSlot& slot = streams[idx];
        ndspChnWaveBufClear(slot.base_ch);
        ndspChnWaveBufClear(slot.base_ch + 1);
        slot.wav.close();
        slot.ogg.close();
        slot.adpcm.close();
        slot.format = StreamFormat::None;
        slot.eof_reached = false;
        for (int b = 0; b < 2; ++b) {
            slot.buf_active[b] = false;
            slot.buf_sample_count[b] = 0;
            slot.buf_base_sample[b] = 0;
            slot.buf_seq_id[b] = 0;
            std::memset(&slot.wave_bufs[0][b], 0, sizeof(ndspWaveBuf));
            std::memset(&slot.wave_bufs[1][b], 0, sizeof(ndspWaveBuf));
        }
        slot.state.stop();
        slot.atomic_pos.store(0, std::memory_order_release);
        slot.atomic_playing.store(false, std::memory_order_release);

        if (resume_bgm_if_me && idx == 2) {
            StreamSlot& bgm = streams[0];
            if (bgm.state.active && bgm.state.ducked_by_me) {
                bgm.state.ducked_by_me = false;
                apply_stream_pause_and_mix(0);
            }
        }
    }

    void apply_stream_pause_and_mix(int idx) {
        StreamSlot& slot = streams[idx];
        const bool paused = slot.state.is_effectively_paused();
        ndspChnSetPaused(slot.base_ch, paused);
        if (slot.format == StreamFormat::Adpcm && slot.adpcm.header().channels == 2) {
            ndspChnSetPaused(slot.base_ch + 1, paused);
            const float gain = slot.state.effective_gain();
            set_channel_stereo_mix(slot.base_ch, gain, 0.0f);
            set_channel_stereo_mix(slot.base_ch + 1, 0.0f, gain);
        } else {
            const float gain = slot.state.effective_gain();
            set_channel_stereo_mix(slot.base_ch, gain, gain);
        }
    }

    void apply_stream_rate(int idx) {
        StreamSlot& slot = streams[idx];
        const float rate = static_cast<float>(slot.state.sample_rate) *
                           (static_cast<float>(slot.state.pitch) / 100.0f);
        ndspChnSetRate(slot.base_ch, rate);
        if (slot.format == StreamFormat::Adpcm && slot.adpcm.header().channels == 2) {
            ndspChnSetRate(slot.base_ch + 1, rate);
        }
    }

    void fill_and_queue_buffer(int idx, int buf_idx) {
        StreamSlot& slot = streams[idx];
        if (!slot.state.active || slot.eof_reached) {
            return;
        }
        const bool should_loop = (idx != 2);  // ME never loops.

        if (slot.format == StreamFormat::WavPcm16 || slot.format == StreamFormat::OggPcm16) {
            auto* dst = static_cast<std::int16_t*>(slot.pcm_bufs[buf_idx]);
            const std::uint16_t channels =
                (slot.format == StreamFormat::WavPcm16) ? slot.wav.info().channels
                                                        : slot.ogg.info().channels;
            const std::size_t max_frames =
                (channels == 2) ? kPcmBufFrames : (kPcmBufBytes / sizeof(std::int16_t));
            const std::uint64_t base_sample =
                (slot.format == StreamFormat::WavPcm16) ? slot.wav.tell_frame()
                                                        : slot.ogg.tell_frame();
            const std::size_t got = (slot.format == StreamFormat::WavPcm16)
                                        ? slot.wav.read_pcm16(dst, max_frames, should_loop)
                                        : slot.ogg.read_pcm16(dst, max_frames, should_loop);
            if (got == 0) {
                slot.eof_reached = true;
                return;
            }
            const std::size_t bytes = got * channels * sizeof(std::int16_t);
            DSP_FlushDataCache(dst, static_cast<u32>(bytes));

            ndspWaveBuf& wb = slot.wave_bufs[0][buf_idx];
            std::memset(&wb, 0, sizeof(wb));
            wb.data_pcm16 = dst;
            wb.nsamples = static_cast<u32>(got);
            wb.looping = false;
            wb.status = NDSP_WBUF_FREE;
            ndspChnWaveBufAdd(slot.base_ch, &wb);

            slot.buf_base_sample[buf_idx] = base_sample;
            slot.buf_sample_count[buf_idx] = static_cast<std::uint32_t>(got);
            slot.buf_seq_id[buf_idx] = wb.sequence_id;
            slot.buf_active[buf_idx] = true;
            return;
        }

        if (slot.format == StreamFormat::Adpcm) {
            const std::uint8_t ch_count = slot.adpcm.header().channels;
            std::uint8_t* dst_ptrs[2] = {
                static_cast<std::uint8_t*>(slot.adpcm_bufs[0][buf_idx]),
                (ch_count == 2) ? static_cast<std::uint8_t*>(slot.adpcm_bufs[1][buf_idx])
                                : nullptr,
            };
            audio::AdpcmDecodeState out_state[2]{};
            bool is_seed = false;
            const std::uint64_t base_sample = slot.adpcm.tell_sample();
            const std::size_t got_samples =
                slot.adpcm.read_adpcm_chunk(dst_ptrs, kAdpcmBufBytes, should_loop,
                                            out_state, is_seed);
            if (got_samples == 0) {
                slot.eof_reached = true;
                return;
            }

            const std::size_t flush_bytes =
                std::min(kAdpcmBufBytes,
                         audio::adpcm_bytes_for_samples(
                             static_cast<std::uint32_t>(got_samples) +
                             static_cast<std::uint32_t>(audio::kAdpcmSamplesPerFrame - 1)));
            for (std::uint8_t c = 0; c < ch_count; ++c) {
                DSP_FlushDataCache(dst_ptrs[c], static_cast<u32>(flush_bytes));
                ndspWaveBuf& wb = slot.wave_bufs[c][buf_idx];
                std::memset(&wb, 0, sizeof(wb));
                wb.data_adpcm = dst_ptrs[c];
                wb.nsamples = static_cast<u32>(got_samples);
                wb.looping = false;
                wb.status = NDSP_WBUF_FREE;
                if (is_seed) {
                    slot.adpcm_state[c][buf_idx].index = out_state[c].predictor_scale;
                    slot.adpcm_state[c][buf_idx].history0 = out_state[c].hist1;
                    slot.adpcm_state[c][buf_idx].history1 = out_state[c].hist2;
                    wb.adpcm_data = &slot.adpcm_state[c][buf_idx];
                }
                ndspChnWaveBufAdd(slot.base_ch + c, &wb);
            }

            slot.buf_base_sample[buf_idx] = base_sample;
            slot.buf_sample_count[buf_idx] = static_cast<std::uint32_t>(got_samples);
            slot.buf_seq_id[buf_idx] = slot.wave_bufs[0][buf_idx].sequence_id;
            slot.buf_active[buf_idx] = true;
        }
    }

    void start_stream_file(int idx, const std::string& path, const pal::AudioPlayParams& params) {
        stop_stream_slot(idx, false);
        auto resume_bgm_if_me_failed = [&]() {
            if (idx == 2 && streams[0].state.active && streams[0].state.ducked_by_me) {
                streams[0].state.ducked_by_me = false;
                apply_stream_pause_and_mix(0);
            }
        };
        StreamSlot& slot = streams[idx];
        const std::string ext = lower_extension(path);

        if (ext == ".wav") {
            if (!slot.wav.open_file(path)) {
                resume_bgm_if_me_failed();
                return;
            }
            if (params.loop_length > 0) {
                slot.wav.set_loop_points(params.loop_start, params.loop_length);
            }
            if (params.start_pos_samples > 0) {
                slot.wav.seek_frame(params.start_pos_samples);
            }
            slot.format = StreamFormat::WavPcm16;
            slot.state.start(params, slot.wav.info().sample_rate,
                             static_cast<std::uint32_t>(slot.wav.info().total_frames),
                             slot.wav.info().loop_start, slot.wav.info().loop_length);
            ndspChnReset(slot.base_ch);
            ndspChnInitParams(slot.base_ch);
            ndspChnSetInterp(slot.base_ch, NDSP_INTERP_LINEAR);
            ndspChnSetFormat(slot.base_ch,
                             (slot.wav.info().channels == 2) ? NDSP_FORMAT_STEREO_PCM16
                                                             : NDSP_FORMAT_MONO_PCM16);
        } else if (ext == ".ogg") {
            if (!slot.ogg.open_file(path)) {
                resume_bgm_if_me_failed();
                return;
            }
            if (params.loop_length > 0) {
                slot.ogg.set_loop_points(params.loop_start, params.loop_length);
            }
            if (params.start_pos_samples > 0) {
                slot.ogg.seek_frame(params.start_pos_samples);
            }
            slot.format = StreamFormat::OggPcm16;
            slot.state.start(params, slot.ogg.info().sample_rate,
                             static_cast<std::uint32_t>(slot.ogg.info().total_frames),
                             slot.ogg.info().loop_start, slot.ogg.info().loop_length);
            ndspChnReset(slot.base_ch);
            ndspChnInitParams(slot.base_ch);
            ndspChnSetInterp(slot.base_ch, NDSP_INTERP_LINEAR);
            ndspChnSetFormat(slot.base_ch,
                             (slot.ogg.info().channels == 2) ? NDSP_FORMAT_STEREO_PCM16
                                                             : NDSP_FORMAT_MONO_PCM16);
        } else {
            resume_bgm_if_me_failed();
            return;
        }

        slot.state.paused_by_global = global_paused;
        if (idx == 2) {
            slot.state.loop_start = 0;
            slot.state.loop_length = 0;
            if (streams[0].state.active) {
                streams[0].state.ducked_by_me = true;
                apply_stream_pause_and_mix(0);
            }
        } else if (idx == 0 && streams[2].state.active) {
            slot.state.ducked_by_me = true;
        }

        apply_stream_rate(idx);
        apply_stream_pause_and_mix(idx);
        slot.atomic_playing.store(true, std::memory_order_release);
        slot.atomic_pos.store(slot.state.position_samples, std::memory_order_release);
        fill_and_queue_buffer(idx, 0);
        fill_and_queue_buffer(idx, 1);
    }

    void start_stream_adpcm(int idx,
                            const pal::AdpcmStreamHeader& hdr,
                            const std::vector<std::uint8_t>& payload,
                            const pal::AudioPlayParams& params) {
        stop_stream_slot(idx, false);
        StreamSlot& slot = streams[idx];
        if (!slot.adpcm.open_split(hdr, payload.data(), payload.size())) {
            if (idx == 2 && streams[0].state.active && streams[0].state.ducked_by_me) {
                streams[0].state.ducked_by_me = false;
                apply_stream_pause_and_mix(0);
            }
            return;
        }
        if (params.loop_length > 0) {
            slot.adpcm.set_loop_points(params.loop_start, params.loop_length);
        }
        if (params.start_pos_samples > 0) {
            const std::uint32_t target = static_cast<std::uint32_t>(
                std::min<std::uint64_t>(params.start_pos_samples, hdr.total_samples));
            slot.adpcm.seek_sample(target, true);
        }
        slot.format = StreamFormat::Adpcm;
        slot.state.start(params, hdr.sample_rate, hdr.total_samples,
                         hdr.loop_start, hdr.loop_length);
        slot.state.position_samples = slot.adpcm.tell_sample();

        for (std::uint8_t c = 0; c < hdr.channels && c < 2; ++c) {
            const int ch = slot.base_ch + c;
            ndspChnReset(ch);
            ndspChnInitParams(ch);
            ndspChnSetInterp(ch, NDSP_INTERP_LINEAR);
            ndspChnSetFormat(ch, NDSP_FORMAT_MONO_ADPCM);
            set_adpcm_coefs_from_i16(ch, hdr.channel_coefs[c].coefs);
        }

        slot.state.paused_by_global = global_paused;
        if (idx == 2) {
            slot.state.loop_start = 0;
            slot.state.loop_length = 0;
            if (streams[0].state.active) {
                streams[0].state.ducked_by_me = true;
                apply_stream_pause_and_mix(0);
            }
        } else if (idx == 0 && streams[2].state.active) {
            slot.state.ducked_by_me = true;
        }

        apply_stream_rate(idx);
        apply_stream_pause_and_mix(idx);
        slot.atomic_playing.store(true, std::memory_order_release);
        slot.atomic_pos.store(slot.state.position_samples, std::memory_order_release);
        fill_and_queue_buffer(idx, 0);
        fill_and_queue_buffer(idx, 1);
    }

    bool stop_voices_borrowing(const void* linear_buf) {
        if (linear_buf == nullptr) {
            return false;
        }
        bool stopped = false;
        for (int i = 0; i < kSeVoiceCount; ++i) {
            if (se_voices[i].active && se_voices[i].borrowed_linear_buf == linear_buf) {
                stop_se_voice(i);
                stopped = true;
            }
        }
        return stopped;
    }

    void remove_se_cache_entry(std::list<CachedSeEntry>::iterator it) {
        CachedSeEntry& entry = *it;
        if (entry.linear_buf != nullptr) {
            // Stop any active DSP voice referencing this cache buffer; defer
            // linearFree by 15 ms (~3 DSP frames) if a voice was actively reading it.
            if (stop_voices_borrowing(entry.linear_buf)) {
                deferred_se_frees.push_back({entry.linear_buf, osGetTime() + 15ULL});
            } else {
                linearFree(entry.linear_buf);
            }
        }
        se_cache_used =
            (entry.byte_size <= se_cache_used) ? (se_cache_used - entry.byte_size) : 0;
        unmark_se_key_cached(entry.path);
        se_map.erase(entry.path);
        se_lru.erase(it);
        atomic_se_cache_used.store(se_cache_used, std::memory_order_release);
    }

    void evict_se_cache_for(std::size_t needed_bytes) {
        drain_deferred_se_frees(false);
        while (!se_lru.empty() &&
               (se_cache_used + needed_bytes > se_cache_budget ||
                static_cast<std::size_t>(linearSpaceFree()) < needed_bytes + kLinearAudioFloorBytes)) {
            remove_se_cache_entry(std::prev(se_lru.end()));
        }
        atomic_se_cache_used.store(se_cache_used, std::memory_order_release);
    }

    void clear_se_cache_internal() {
        for (auto& entry : se_lru) {
            if (entry.linear_buf != nullptr) {
                if (stop_voices_borrowing(entry.linear_buf)) {
                    deferred_se_frees.push_back({entry.linear_buf, osGetTime() + 15ULL});
                } else {
                    linearFree(entry.linear_buf);
                }
            }
        }
        se_lru.clear();
        se_map.clear();
        {
            LightLock_Lock(&cached_se_lock);
            cached_se_keys.clear();
            LightLock_Unlock(&cached_se_lock);
        }
        se_cache_used = 0;
        atomic_se_cache_used.store(0, std::memory_order_release);
    }

    CachedSeEntry* load_or_get_se_cache(const std::string& path) {
        auto it = se_map.find(path);
        if (it != se_map.end()) {
            se_lru.splice(se_lru.begin(), se_lru, it->second);
            return &(*it->second);
        }

        const std::size_t max_se_bytes = std::min(se_cache_budget, kMaxSingleSeBytes);
        const std::string ext = lower_extension(path);
        std::vector<std::int16_t> pcm;
        CachedSeEntry entry{};
        entry.path = path;

        if (ext == ".wav") {
            audio::WavDecoder wav;
            if (!wav.open_file(path) || wav.info().total_frames == 0) {
                return nullptr;
            }
            entry.sample_rate = wav.info().sample_rate;
            entry.channels = wav.info().channels;
            const std::uint64_t expected_bytes =
                wav.info().total_frames * static_cast<std::uint64_t>(entry.channels) *
                sizeof(std::int16_t);
            if (expected_bytes == 0 || expected_bytes > max_se_bytes) {
                return nullptr;
            }
            entry.total_samples = static_cast<std::uint32_t>(wav.info().total_frames);
            pcm.resize(static_cast<std::size_t>(wav.info().total_frames) * entry.channels);
            const std::size_t got = wav.read_pcm16(pcm.data(), wav.info().total_frames, false);
            entry.total_samples = static_cast<std::uint32_t>(got);
            entry.byte_size = got * entry.channels * sizeof(std::int16_t);
        } else if (ext == ".ogg") {
            audio::OggDecoder ogg;
            if (!ogg.open_file(path)) {
                return nullptr;
            }
            entry.sample_rate = ogg.info().sample_rate;
            entry.channels = ogg.info().channels;
            std::int16_t chunk[1024];
            const std::size_t max_frames = 1024 / std::max<std::uint16_t>(1, entry.channels);
            while (true) {
                const std::size_t got = ogg.read_pcm16(chunk, max_frames, false);
                if (got == 0) {
                    break;
                }
                pcm.insert(pcm.end(), chunk, chunk + got * entry.channels);
                if (pcm.size() * sizeof(std::int16_t) > max_se_bytes) {
                    return nullptr;
                }
            }
            if (pcm.empty()) {
                return nullptr;
            }
            entry.total_samples = static_cast<std::uint32_t>(pcm.size() / entry.channels);
            entry.byte_size = pcm.size() * sizeof(std::int16_t);
        } else {
            return nullptr;
        }

        if (entry.byte_size == 0 || entry.byte_size > max_se_bytes) {
            return nullptr;
        }
        evict_se_cache_for(entry.byte_size);
        if (static_cast<std::size_t>(linearSpaceFree()) < entry.byte_size + kLinearAudioFloorBytes) {
            return nullptr;
        }
        entry.linear_buf = linearAlloc(entry.byte_size);
        if (entry.linear_buf == nullptr) {
            return nullptr;
        }
        std::memcpy(entry.linear_buf, pcm.data(), entry.byte_size);
        DSP_FlushDataCache(entry.linear_buf, static_cast<u32>(entry.byte_size));

        se_lru.push_front(std::move(entry));
        se_map[path] = se_lru.begin();
        se_cache_used += se_lru.front().byte_size;
        atomic_se_cache_used.store(se_cache_used, std::memory_order_release);
        mark_se_key_cached(path);
        return &se_lru.front();
    }

    int alloc_se_voice_index() {
        for (int i = 0; i < kSeVoiceCount; ++i) {
            if (!se_voices[i].active) {
                return i;
            }
        }
        // Steal oldest playing voice (LRU).
        int oldest = 0;
        std::uint64_t oldest_tick = se_voices[0].started_tick;
        for (int i = 1; i < kSeVoiceCount; ++i) {
            if (se_voices[i].started_tick < oldest_tick) {
                oldest_tick = se_voices[i].started_tick;
                oldest = i;
            }
        }
        return oldest;
    }

    void stop_se_voice(int i) {
        SeVoiceSlot& v = se_voices[i];
        const bool maybe_dma_active =
            (v.active && v.wave_buf.status != NDSP_WBUF_DONE) || ndspChnIsPlaying(v.ch);
        ndspChnWaveBufClear(v.ch);
        if (v.owned_linear_buf != nullptr) {
            if (maybe_dma_active) {
                deferred_se_frees.push_back({v.owned_linear_buf, osGetTime() + 15ULL});
            } else {
                linearFree(v.owned_linear_buf);
            }
            v.owned_linear_buf = nullptr;
        }
        v.borrowed_linear_buf = nullptr;
        v.active = false;
        v.fading = false;
        v.fade_gain = 1.0f;
        std::memset(&v.wave_buf, 0, sizeof(v.wave_buf));
    }

    void play_se_cached_entry(CachedSeEntry& cached, const pal::AudioPlayParams& params) {
        const int idx = alloc_se_voice_index();
        stop_se_voice(idx);
        SeVoiceSlot& v = se_voices[idx];
        v.borrowed_linear_buf = cached.linear_buf;
        v.active = true;
        v.paused = global_paused;
        v.fading = false;
        v.volume = audio::clamp_audio_volume(params.volume);
        v.pitch = audio::clamp_audio_pitch(params.pitch);
        v.fade_gain = 1.0f;
        v.sample_rate = cached.sample_rate;
        v.started_tick = ++se_birth_counter;

        ndspChnReset(v.ch);
        ndspChnInitParams(v.ch);
        ndspChnSetInterp(v.ch, NDSP_INTERP_LINEAR);
        if (cached.is_adpcm) {
            ndspChnSetFormat(v.ch, NDSP_FORMAT_MONO_ADPCM);
            set_adpcm_coefs_from_i16(v.ch, cached.adpcm_coefs);
        } else {
            ndspChnSetFormat(v.ch, (cached.channels == 2) ? NDSP_FORMAT_STEREO_PCM16
                                                          : NDSP_FORMAT_MONO_PCM16);
        }
        ndspChnSetRate(v.ch, static_cast<float>(v.sample_rate) *
                                 (static_cast<float>(v.pitch) / 100.0f));
        const float gain = v.paused ? 0.0f : audio::volume_to_gain(v.volume);
        set_channel_stereo_mix(v.ch, gain, gain);
        ndspChnSetPaused(v.ch, v.paused);

        if (cached.is_adpcm) {
            v.adpcm_state.index = cached.initial_predictor_scale;
            v.adpcm_state.history0 = cached.initial_hist1;
            v.adpcm_state.history1 = cached.initial_hist2;
            v.wave_buf.data_adpcm = static_cast<u8*>(cached.linear_buf);
            v.wave_buf.nsamples = static_cast<u32>(cached.total_samples);
            v.wave_buf.adpcm_data = &v.adpcm_state;
        } else {
            v.wave_buf.data_pcm16 = static_cast<s16*>(cached.linear_buf);
            v.wave_buf.nsamples = static_cast<u32>(cached.total_samples);
        }
        v.wave_buf.looping = false;
        v.wave_buf.status = NDSP_WBUF_FREE;
        ndspChnWaveBufAdd(v.ch, &v.wave_buf);
        any_se_playing.store(true, std::memory_order_release);
    }

    void play_se_file(const std::string& path, const pal::AudioPlayParams& params) {
        CachedSeEntry* cached = load_or_get_se_cache(path);
        if (cached == nullptr) {
            return;
        }
        play_se_cached_entry(*cached, params);
    }

    void play_se_cached_key(const std::string& key, const pal::AudioPlayParams& params) {
        auto it = se_map.find(key);
        if (it == se_map.end()) {
            // Entry was evicted between Core 0 key check and worker dequeue.
            // Try path-based file reload if key is a file path; otherwise count the miss.
            if (CachedSeEntry* reloaded = load_or_get_se_cache(key)) {
                play_se_cached_entry(*reloaded, params);
            } else {
                atomic_cached_se_misses.fetch_add(1, std::memory_order_relaxed);
            }
            return;
        }
        se_lru.splice(se_lru.begin(), se_lru, it->second);
        play_se_cached_entry(*it->second, params);
    }

    void play_se_adpcm(const pal::AdpcmStreamHeader& hdr,
                       const std::vector<std::uint8_t>& payload,
                       const pal::AudioPlayParams& params) {
        if (!audio::validate_adpcm_payload(hdr, payload.size(), nullptr)) {
            return;
        }
        const bool want_cache = !params.cache_key.empty();
        if (want_cache) {
            auto it = se_map.find(params.cache_key);
            if (it != se_map.end()) {
                se_lru.splice(se_lru.begin(), se_lru, it->second);
                play_se_cached_entry(*it->second, params);
                return;
            }
        }
        const std::size_t ch0_bytes = audio::adpcm_bytes_for_samples(hdr.total_samples);
        const std::size_t max_cache_bytes = std::min(se_cache_budget, kMaxSingleSeBytes);
        const bool cache_entry = want_cache && ch0_bytes > 0 && ch0_bytes <= max_cache_bytes;
        if (cache_entry) {
            evict_se_cache_for(ch0_bytes);
        } else {
            drain_deferred_se_frees(false);
        }
        if (ch0_bytes == 0 || ch0_bytes > kMaxSingleSeBytes ||
            static_cast<std::size_t>(linearSpaceFree()) < ch0_bytes + kLinearAudioFloorBytes) {
            return;
        }
        void* linear = linearAlloc(ch0_bytes);
        if (linear == nullptr) {
            return;
        }
        std::memset(linear, 0, ch0_bytes);
        auto* dst = static_cast<std::uint8_t*>(linear);
        const std::size_t block_stride =
            static_cast<std::size_t>(hdr.block_size) * hdr.channels;
        std::size_t copied = 0;
        std::uint32_t block_idx = 0;
        while (copied < ch0_bytes) {
            const std::size_t src_off = static_cast<std::size_t>(block_idx) * block_stride;
            if (src_off >= payload.size()) {
                break;
            }
            const std::size_t take = std::min({
                static_cast<std::size_t>(hdr.block_size),
                ch0_bytes - copied,
                payload.size() - src_off,
            });
            std::memcpy(dst + copied, payload.data() + src_off, take);
            copied += take;
            ++block_idx;
        }
        DSP_FlushDataCache(linear, static_cast<u32>(ch0_bytes));

        if (cache_entry) {
            CachedSeEntry entry{};
            entry.path = params.cache_key;
            entry.is_adpcm = true;
            entry.sample_rate = hdr.sample_rate;
            entry.channels = 1;
            entry.total_samples = hdr.total_samples;
            entry.byte_size = ch0_bytes;
            entry.linear_buf = linear;
            entry.adpcm_coefs = hdr.channel_coefs[0].coefs;
            entry.initial_predictor_scale = hdr.channel_coefs[0].initial_predictor_scale;
            entry.initial_hist1 = hdr.channel_coefs[0].initial_hist1;
            entry.initial_hist2 = hdr.channel_coefs[0].initial_hist2;
            se_lru.push_front(std::move(entry));
            se_map[params.cache_key] = se_lru.begin();
            se_cache_used += ch0_bytes;
            atomic_se_cache_used.store(se_cache_used, std::memory_order_release);
            mark_se_key_cached(params.cache_key);
            play_se_cached_entry(se_lru.front(), params);
            return;
        }

        const int idx = alloc_se_voice_index();
        stop_se_voice(idx);
        SeVoiceSlot& v = se_voices[idx];
        v.owned_linear_buf = linear;
        v.active = true;
        v.paused = global_paused;
        v.fading = false;
        v.volume = audio::clamp_audio_volume(params.volume);
        v.pitch = audio::clamp_audio_pitch(params.pitch);
        v.fade_gain = 1.0f;
        v.sample_rate = hdr.sample_rate;
        v.started_tick = ++se_birth_counter;

        ndspChnReset(v.ch);
        ndspChnInitParams(v.ch);
        ndspChnSetInterp(v.ch, NDSP_INTERP_LINEAR);
        ndspChnSetFormat(v.ch, NDSP_FORMAT_MONO_ADPCM);
        set_adpcm_coefs_from_i16(v.ch, hdr.channel_coefs[0].coefs);
        ndspChnSetRate(v.ch, static_cast<float>(v.sample_rate) *
                                 (static_cast<float>(v.pitch) / 100.0f));
        const float gain = v.paused ? 0.0f : audio::volume_to_gain(v.volume);
        set_channel_stereo_mix(v.ch, gain, gain);
        ndspChnSetPaused(v.ch, v.paused);

        v.adpcm_state.index = hdr.channel_coefs[0].initial_predictor_scale;
        v.adpcm_state.history0 = hdr.channel_coefs[0].initial_hist1;
        v.adpcm_state.history1 = hdr.channel_coefs[0].initial_hist2;
        v.wave_buf.data_adpcm = static_cast<u8*>(linear);
        v.wave_buf.nsamples = static_cast<u32>(hdr.total_samples);
        v.wave_buf.adpcm_data = &v.adpcm_state;
        v.wave_buf.looping = false;
        v.wave_buf.status = NDSP_WBUF_FREE;
        ndspChnWaveBufAdd(v.ch, &v.wave_buf);
        any_se_playing.store(true, std::memory_order_release);
    }

    void process_commands() {
        std::vector<AudioCommand> local;
        LightLock_Lock(&cmd_lock);
        local.swap(cmd_queue);
        LightLock_Unlock(&cmd_lock);

        for (auto& cmd : local) {
            switch (cmd.type) {
                case CmdType::PlayFile:
                    if (cmd.track == pal::AudioTrackKind::SE) {
                        play_se_file(cmd.path, cmd.params);
                    } else {
                        start_stream_file(static_cast<int>(cmd.track), cmd.path, cmd.params);
                    }
                    break;
                case CmdType::PlayAdpcm:
                    if (cmd.track == pal::AudioTrackKind::SE) {
                        play_se_adpcm(cmd.adpcm_header, cmd.adpcm_data, cmd.params);
                    } else {
                        start_stream_adpcm(static_cast<int>(cmd.track), cmd.adpcm_header,
                                           cmd.adpcm_data, cmd.params);
                    }
                    std::vector<std::uint8_t>().swap(cmd.adpcm_data);
                    break;
                case CmdType::Stop:
                    if (cmd.track == pal::AudioTrackKind::SE) {
                        for (int i = 0; i < kSeVoiceCount; ++i) {
                            stop_se_voice(i);
                        }
                        any_se_playing.store(false, std::memory_order_release);
                    } else {
                        stop_stream_slot(static_cast<int>(cmd.track), true);
                    }
                    break;
                case CmdType::Fade:
                    if (cmd.track == pal::AudioTrackKind::SE) {
                        if (cmd.fade_ms == 0) {
                            for (int i = 0; i < kSeVoiceCount; ++i) {
                                stop_se_voice(i);
                            }
                            any_se_playing.store(false, std::memory_order_release);
                        } else {
                            for (int i = 0; i < kSeVoiceCount; ++i) {
                                if (se_voices[i].active) {
                                    se_voices[i].fading = true;
                                    se_voices[i].fade_rate =
                                        se_voices[i].fade_gain /
                                        (static_cast<float>(cmd.fade_ms) / 1000.0f);
                                }
                            }
                        }
                    } else {
                        const int idx = static_cast<int>(cmd.track);
                        streams[idx].state.begin_fade(cmd.fade_ms);
                        if (!streams[idx].state.active) {
                            stop_stream_slot(idx, true);
                        }
                    }
                    break;
                case CmdType::SetVolume:
                    if (cmd.track == pal::AudioTrackKind::SE) {
                        const int vol = audio::clamp_audio_volume(cmd.value);
                        for (int i = 0; i < kSeVoiceCount; ++i) {
                            if (se_voices[i].active) {
                                se_voices[i].volume = vol;
                                const float gain = se_voices[i].paused
                                                       ? 0.0f
                                                       : audio::volume_to_gain(vol) *
                                                             se_voices[i].fade_gain;
                                set_channel_stereo_mix(se_voices[i].ch, gain, gain);
                            }
                        }
                    } else {
                        const int idx = static_cast<int>(cmd.track);
                        streams[idx].state.volume = audio::clamp_audio_volume(cmd.value);
                        apply_stream_pause_and_mix(idx);
                    }
                    break;
                case CmdType::SetPitch:
                    if (cmd.track == pal::AudioTrackKind::SE) {
                        const int p = audio::clamp_audio_pitch(cmd.value);
                        for (int i = 0; i < kSeVoiceCount; ++i) {
                            if (se_voices[i].active) {
                                se_voices[i].pitch = p;
                                ndspChnSetRate(se_voices[i].ch,
                                               static_cast<float>(se_voices[i].sample_rate) *
                                                   (static_cast<float>(p) / 100.0f));
                            }
                        }
                    } else {
                        const int idx = static_cast<int>(cmd.track);
                        streams[idx].state.pitch = audio::clamp_audio_pitch(cmd.value);
                        apply_stream_rate(idx);
                    }
                    break;
                case CmdType::StopAllSe:
                    for (int i = 0; i < kSeVoiceCount; ++i) {
                        stop_se_voice(i);
                    }
                    any_se_playing.store(false, std::memory_order_release);
                    break;
                case CmdType::PauseAll:
                    global_paused = true;
                    for (int s = 0; s < 3; ++s) {
                        streams[s].state.paused_by_global = true;
                        apply_stream_pause_and_mix(s);
                    }
                    for (int i = 0; i < kSeVoiceCount; ++i) {
                        if (se_voices[i].active) {
                            se_voices[i].paused = true;
                            ndspChnSetPaused(se_voices[i].ch, true);
                        }
                    }
                    break;
                case CmdType::ResumeAll:
                    global_paused = false;
                    for (int s = 0; s < 3; ++s) {
                        streams[s].state.paused_by_global = false;
                        apply_stream_pause_and_mix(s);
                    }
                    for (int i = 0; i < kSeVoiceCount; ++i) {
                        if (se_voices[i].active) {
                            se_voices[i].paused = false;
                            ndspChnSetPaused(se_voices[i].ch, false);
                        }
                    }
                    break;
                case CmdType::LoadSeCache:
                    load_or_get_se_cache(cmd.path);
                    break;
                case CmdType::ClearSeCache:
                    clear_se_cache_internal();
                    break;
                case CmdType::PlayCachedSe:
                    play_se_cached_key(cmd.path, cmd.params);
                    break;
            }
        }
    }

    void service_streams(double dt_sec) {
        for (int s = 0; s < 3; ++s) {
            StreamSlot& slot = streams[s];
            if (!slot.state.active) {
                continue;
            }
            if (slot.state.update_fade(dt_sec)) {
                stop_stream_slot(s, true);
                continue;
            }
            if (slot.state.fading) {
                apply_stream_pause_and_mix(s);
            }

            const u16 active_seq = ndspChnGetWaveBufSeq(slot.base_ch);
            const u32 ch_pos = ndspChnGetSamplePos(slot.base_ch);
            bool any_buf_live = false;

            for (int b = 0; b < 2; ++b) {
                if (slot.buf_active[b]) {
                    const u8 st0 = slot.wave_bufs[0][b].status;
                    const bool stereo_adpcm =
                        (slot.format == StreamFormat::Adpcm && slot.adpcm.header().channels == 2);
                    const u8 st1 =
                        stereo_adpcm ? slot.wave_bufs[1][b].status : static_cast<u8>(NDSP_WBUF_DONE);
                    const bool done0 = (st0 == NDSP_WBUF_DONE || st0 == NDSP_WBUF_FREE);
                    const bool done1 = (st1 == NDSP_WBUF_DONE || st1 == NDSP_WBUF_FREE);
                    if (done0 && done1) {
                        slot.buf_active[b] = false;
                        fill_and_queue_buffer(s, b);
                    }
                } else if (!slot.eof_reached) {
                    fill_and_queue_buffer(s, b);
                }

                if (slot.buf_active[b]) {
                    any_buf_live = true;
                    if (slot.buf_seq_id[b] == active_seq) {
                        const std::uint64_t pos =
                            slot.buf_base_sample[b] +
                            std::min<std::uint64_t>(ch_pos, slot.buf_sample_count[b]);
                        slot.state.position_samples = pos;
                        slot.atomic_pos.store(pos, std::memory_order_release);
                    }
                }
            }

            if (!any_buf_live && slot.eof_reached && !ndspChnIsPlaying(slot.base_ch)) {
                stop_stream_slot(s, true);
            }
        }

        bool se_live = false;
        std::uint32_t active_se = 0;
        for (int i = 0; i < kSeVoiceCount; ++i) {
            SeVoiceSlot& v = se_voices[i];
            if (!v.active) {
                continue;
            }
            if (v.fading && !v.paused) {
                v.fade_gain -= v.fade_rate * static_cast<float>(dt_sec);
                if (v.fade_gain <= 0.0f) {
                    stop_se_voice(i);
                    continue;
                }
                const float gain = audio::volume_to_gain(v.volume) * v.fade_gain;
                set_channel_stereo_mix(v.ch, gain, gain);
            }
            if (v.wave_buf.status == NDSP_WBUF_DONE && !ndspChnIsPlaying(v.ch)) {
                stop_se_voice(i);
            } else {
                se_live = true;
                ++active_se;
            }
        }
        any_se_playing.store(se_live, std::memory_order_release);
        atomic_active_se_voices.store(active_se, std::memory_order_release);
        const bool any_stream = streams[0].state.active || streams[1].state.active ||
                                streams[2].state.active;
        atomic_any_stream_playing.store(any_stream, std::memory_order_release);
    }

    void worker_loop() {
        last_tick_ms = osGetTime();
        while (!stop_requested.load(std::memory_order_acquire)) {
            process_commands();

            const std::uint64_t now_ms = osGetTime();
            const std::uint64_t delta_ms = (now_ms >= last_tick_ms) ? (now_ms - last_tick_ms) : 0;
            last_tick_ms = now_ms;
            const double dt_sec = std::min(static_cast<double>(delta_ms) / 1000.0, 0.1);

            service_streams(dt_sec);
            drain_deferred_se_frees(false);

            // Wake on DSP frame callback, command enqueue, or 5 ms fallback tick.
            LightEvent_WaitTimeout(&wake_event, 5000000LL);
        }
    }
};

AudioNdsp::AudioNdsp() : impl_(new Impl()) {
    for (int i = 0; i < kSeVoiceCount; ++i) {
        impl_->se_voices[i].ch = kSeFirstCh + i;
    }
}

AudioNdsp::~AudioNdsp() {
    shutdown();
    delete impl_;
    impl_ = nullptr;
}

bool AudioNdsp::init() {
    if (impl_->initialized) {
        return true;
    }
    impl_->initialized = true;
    LightLock_Init(&impl_->cmd_lock);
    LightLock_Init(&impl_->cached_se_lock);
    LightEvent_Init(&impl_->wake_event, RESET_ONESHOT);

    const Result res = ndspInit();
    if (R_FAILED(res)) {
        char dbg[96];
        const int n = std::snprintf(dbg, sizeof(dbg),
                                    "[pocketxp:audio] ndspInit failed (0x%08lx); running silent\n",
                                    static_cast<unsigned long>(res));
        if (n > 0) {
            const s32 clamped = static_cast<s32>(
                std::min<std::size_t>(static_cast<std::size_t>(n), sizeof(dbg) - 1));
            svcOutputDebugString(dbg, clamped);
        }
        std::fprintf(stderr, "%s", dbg);
        impl_->hw_ready = false;
        return true;
    }

    bool new3ds = false;
    APT_CheckNew3DS(&new3ds);
    impl_->is_new3ds = new3ds;
    impl_->se_cache_budget = new3ds ? kSeCacheBudgetNew3ds : kSeCacheBudgetOld3ds;

    ndspSetOutputMode(NDSP_OUTPUT_STEREO);
    ndspSetMasterVol(1.0f);
    for (int ch = 0; ch < kTotalVoices; ++ch) {
        ndspChnReset(ch);
        ndspChnInitParams(ch);
    }

    if (!impl_->alloc_stream_buffers()) {
        std::fprintf(stderr, "[pocketxp:audio] linearAlloc failed for stream buffers; running silent\n");
        impl_->free_stream_buffers();
        ndspExit();
        impl_->hw_ready = false;
        return true;
    }

    impl_->stop_requested.store(false, std::memory_order_release);
    ndspSetCallback(&Impl::dsp_callback, impl_);

    s32 main_prio = 0x30;
    svcGetThreadPriority(&main_prio, CUR_THREAD_HANDLE);
    const int worker_prio = std::clamp<int>(static_cast<int>(main_prio) - 1, 0x18, 0x3F);

    if (new3ds) {
        impl_->worker_thread = threadCreate(
            &Impl::worker_entry, impl_, kWorkerStackBytes, worker_prio, 2, false);
        if (impl_->worker_thread != nullptr) {
            impl_->core_id = 2;
        }
    }
    if (impl_->worker_thread == nullptr) {
        impl_->worker_thread = threadCreate(
            &Impl::worker_entry, impl_, kWorkerStackBytes, worker_prio, 1, false);
        if (impl_->worker_thread != nullptr) {
            impl_->core_id = 1;
        }
    }
    if (impl_->worker_thread == nullptr) {
        impl_->worker_thread = threadCreate(
            &Impl::worker_entry, impl_, kWorkerStackBytes, worker_prio, 0, false);
        if (impl_->worker_thread != nullptr) {
            impl_->core_id = 0;
        }
    }

    if (impl_->worker_thread == nullptr) {
        std::fprintf(stderr, "[pocketxp:audio] failed to create audio worker thread; running silent\n");
        ndspSetCallback(nullptr, nullptr);
        impl_->free_stream_buffers();
        ndspExit();
        impl_->hw_ready = false;
        return true;
    }

    impl_->hw_ready = true;
    return true;
}

void AudioNdsp::shutdown() {
    if (!impl_ || !impl_->initialized) {
        return;
    }
    if (impl_->hw_ready) {
        impl_->stop_requested.store(true, std::memory_order_release);
        LightEvent_Signal(&impl_->wake_event);
        if (impl_->worker_thread != nullptr) {
            threadJoin(impl_->worker_thread, U64_MAX);
            threadFree(impl_->worker_thread);
            impl_->worker_thread = nullptr;
        }
        ndspSetCallback(nullptr, nullptr);
        for (int ch = 0; ch < kTotalVoices; ++ch) {
            ndspChnWaveBufClear(ch);
            ndspChnReset(ch);
        }
        for (int s = 0; s < 3; ++s) {
            impl_->streams[s].wav.close();
            impl_->streams[s].ogg.close();
            impl_->streams[s].adpcm.close();
            impl_->streams[s].atomic_playing.store(false, std::memory_order_release);
            impl_->streams[s].atomic_pos.store(0, std::memory_order_release);
        }
        for (int i = 0; i < kSeVoiceCount; ++i) {
            if (impl_->se_voices[i].owned_linear_buf != nullptr) {
                linearFree(impl_->se_voices[i].owned_linear_buf);
                impl_->se_voices[i].owned_linear_buf = nullptr;
            }
            impl_->se_voices[i].active = false;
        }
        impl_->clear_se_cache_internal();
        impl_->free_stream_buffers();
        ndspExit();
        impl_->drain_deferred_se_frees(true);
        impl_->hw_ready = false;
    }
    impl_->core_id = -1;
    impl_->initialized = false;
}

void AudioNdsp::update(double /*delta_seconds*/) {
    if (impl_->hw_ready) {
        LightEvent_Signal(&impl_->wake_event);
    }
}

bool AudioNdsp::play_stream(pal::AudioTrackKind track,
                            const std::string& path,
                            const pal::AudioPlayParams& params) {
    if (!impl_->hw_ready || path.empty()) {
        return false;
    }
    AudioCommand cmd{};
    cmd.type = CmdType::PlayFile;
    cmd.track = track;
    cmd.path = path;
    cmd.params = params;
    impl_->enqueue(std::move(cmd));
    return true;
}

bool AudioNdsp::play_adpcm_stream(pal::AudioTrackKind track,
                                  const pal::AdpcmStreamHeader& header,
                                  const void* data,
                                  std::size_t data_size,
                                  const pal::AudioPlayParams& params) {
    if (!impl_->hw_ready || data == nullptr || data_size > kMaxAdpcmPayloadBytes ||
        !audio::validate_adpcm_payload(header, data_size, nullptr)) {
        return false;
    }
    AudioCommand cmd{};
    cmd.type = CmdType::PlayAdpcm;
    cmd.track = track;
    cmd.adpcm_header = header;
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    cmd.adpcm_data.assign(bytes, bytes + data_size);
    cmd.params = params;
    impl_->enqueue(std::move(cmd));
    return true;
}

void AudioNdsp::stop(pal::AudioTrackKind track) {
    AudioCommand cmd{};
    cmd.type = CmdType::Stop;
    cmd.track = track;
    impl_->enqueue(std::move(cmd));
}

void AudioNdsp::fade(pal::AudioTrackKind track, std::uint32_t duration_ms) {
    AudioCommand cmd{};
    cmd.type = CmdType::Fade;
    cmd.track = track;
    cmd.fade_ms = duration_ms;
    impl_->enqueue(std::move(cmd));
}

void AudioNdsp::set_volume(pal::AudioTrackKind track, int volume) {
    AudioCommand cmd{};
    cmd.type = CmdType::SetVolume;
    cmd.track = track;
    cmd.value = audio::clamp_audio_volume(volume);
    impl_->enqueue(std::move(cmd));
}

void AudioNdsp::set_pitch(pal::AudioTrackKind track, int pitch) {
    AudioCommand cmd{};
    cmd.type = CmdType::SetPitch;
    cmd.track = track;
    cmd.value = audio::clamp_audio_pitch(pitch);
    impl_->enqueue(std::move(cmd));
}

std::uint64_t AudioNdsp::position_samples(pal::AudioTrackKind track) const {
    if (!impl_->hw_ready || track == pal::AudioTrackKind::SE) {
        return 0;
    }
    return impl_->streams[static_cast<int>(track)].atomic_pos.load(std::memory_order_acquire);
}

bool AudioNdsp::is_playing(pal::AudioTrackKind track) const {
    if (!impl_->hw_ready) {
        return false;
    }
    if (track == pal::AudioTrackKind::SE) {
        return impl_->any_se_playing.load(std::memory_order_acquire);
    }
    return impl_->streams[static_cast<int>(track)].atomic_playing.load(std::memory_order_acquire);
}

void AudioNdsp::stop_all_se() {
    AudioCommand cmd{};
    cmd.type = CmdType::StopAllSe;
    impl_->enqueue(std::move(cmd));
}

void AudioNdsp::pause_all() {
    AudioCommand cmd{};
    cmd.type = CmdType::PauseAll;
    impl_->enqueue(std::move(cmd));
}

void AudioNdsp::resume_all() {
    AudioCommand cmd{};
    cmd.type = CmdType::ResumeAll;
    impl_->enqueue(std::move(cmd));
}

bool AudioNdsp::load_se_cache(const std::string& path) {
    if (!impl_->hw_ready || path.empty()) {
        return false;
    }
    AudioCommand cmd{};
    cmd.type = CmdType::LoadSeCache;
    cmd.path = path;
    impl_->enqueue(std::move(cmd));
    return true;
}

void AudioNdsp::clear_se_cache() {
    AudioCommand cmd{};
    cmd.type = CmdType::ClearSeCache;
    impl_->enqueue(std::move(cmd));
}

bool AudioNdsp::play_cached_se(const std::string& cache_key,
                               const pal::AudioPlayParams& params) {
    if (!impl_->hw_ready || cache_key.empty()) {
        return false;
    }
    bool found = false;
    LightLock_Lock(&impl_->cached_se_lock);
    found = (impl_->cached_se_keys.find(cache_key) != impl_->cached_se_keys.end());
    LightLock_Unlock(&impl_->cached_se_lock);
    if (!found) {
        return false;
    }
    AudioCommand cmd{};
    cmd.type = CmdType::PlayCachedSe;
    cmd.track = pal::AudioTrackKind::SE;
    cmd.path = cache_key;
    cmd.params = params;
    impl_->enqueue(std::move(cmd));
    return true;
}

bool AudioNdsp::is_hardware_ready() const noexcept {
    return impl_ != nullptr && impl_->hw_ready;
}

int AudioNdsp::worker_core_id() const noexcept {
    return (impl_ != nullptr) ? impl_->core_id : -1;
}

std::size_t AudioNdsp::se_cache_bytes_used() const noexcept {
    return (impl_ != nullptr) ? impl_->atomic_se_cache_used.load(std::memory_order_acquire) : 0;
}

std::size_t AudioNdsp::se_cache_budget_bytes() const noexcept {
    return (impl_ != nullptr) ? impl_->se_cache_budget : 0;
}

std::uint32_t AudioNdsp::active_se_voices() const noexcept {
    return (impl_ != nullptr) ? impl_->atomic_active_se_voices.load(std::memory_order_acquire) : 0;
}

std::uint64_t AudioNdsp::cached_se_miss_count() const noexcept {
    return (impl_ != nullptr) ? impl_->atomic_cached_se_misses.load(std::memory_order_relaxed) : 0;
}

bool AudioNdsp::any_stream_playing() const noexcept {
    return (impl_ != nullptr) && impl_->atomic_any_stream_playing.load(std::memory_order_acquire);
}

}  // namespace pocketxp::platform3ds

#endif  // __3DS__
