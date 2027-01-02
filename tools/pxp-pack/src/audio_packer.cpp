// SPDX-License-Identifier: MIT
#include "audio_packer.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>

#include "pocketxp/audio/adpcm_stream.hpp"
#include "pocketxp/audio/ogg_decoder.hpp"
#include "pocketxp/audio/wav_decoder.hpp"

#ifdef PXP_HAVE_VORBISFILE
#include <vorbis/vorbisfile.h>
#endif

#if defined(_WIN32)
#include <process.h>
#else
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace pxp_pack {
namespace {

inline constexpr std::uint16_t kDefaultBlockSize = 4096;  // 512 frames = 7168 samples per channel.
inline constexpr std::size_t kFrameSamples = pocketxp::audio::kAdpcmSamplesPerFrame;
inline constexpr std::size_t kFrameBytes = pocketxp::audio::kAdpcmFrameBytes;

std::int16_t clamp_pcm16(std::int32_t v) noexcept {
    return static_cast<std::int16_t>(std::clamp<std::int32_t>(v, -32768, 32767));
}

struct LpcPair {
    double a1 = 0.0;
    double a2 = 0.0;
    double weight = 0.0;
};

// Trains 8 stable 2nd-order DSP-ADPCM predictor pairs via per-frame autocorrelation,
// Levinson-Durbin recursion, and deterministic weighted k-means clustering.
std::array<std::int16_t, 16> train_adpcm_coefs(const std::vector<std::int16_t>& samples) {
    std::array<std::int16_t, 16> coefs{};
    if (samples.size() < 4) {
        return coefs;
    }

    std::vector<LpcPair> frames;
    frames.reserve(samples.size() / kFrameSamples + 1);

    for (std::size_t base = 0; base < samples.size(); base += kFrameSamples) {
        const std::size_t end = std::min(base + kFrameSamples, samples.size());
        double r0 = 0.0;
        double r1 = 0.0;
        double r2 = 0.0;
        for (std::size_t i = base; i < end; ++i) {
            const double x0 = static_cast<double>(samples[i]);
            const double x1 = (i >= 1) ? static_cast<double>(samples[i - 1]) : 0.0;
            const double x2 = (i >= 2) ? static_cast<double>(samples[i - 2]) : 0.0;
            r0 += x0 * x0;
            r1 += x0 * x1;
            r2 += x0 * x2;
        }
        if (r0 <= 16.0) {
            continue;
        }

        // Exact 2nd-order Levinson-Durbin with tiny ridge regularization.
        const double r0_reg = r0 * 1.0001 + 1.0;
        double k1 = std::clamp(r1 / r0_reg, -0.985, 0.985);
        double e1 = r0_reg * (1.0 - k1 * k1);
        if (e1 <= 1e-6) {
            e1 = 1e-6;
        }
        double k2 = std::clamp((r2 - k1 * r1) / e1, -0.985, 0.985);
        const double a2 = k2;
        const double a1 = k1 * (1.0 - k2);
        frames.push_back({a1, a2, std::sqrt(r0)});
    }

    // Well-spread deterministic seeds spanning pure delta, 1st-order LP, and tonal 2nd-order.
    std::array<std::array<double, 2>, 8> centers = {{
        {0.0, 0.0},
        {0.95, 0.0},
        {1.75, -0.80},
        {1.95, -0.97},
        {1.40, -0.50},
        {0.50, 0.20},
        {-0.50, 0.0},
        {0.80, -0.25},
    }};

    if (!frames.empty()) {
        for (int iter = 0; iter < 6; ++iter) {
            std::array<double, 8> sum1{};
            std::array<double, 8> sum2{};
            std::array<double, 8> wsum{};

            for (const auto& f : frames) {
                std::size_t best_c = 0;
                double best_d = std::numeric_limits<double>::max();
                // Keep center 0 anchored at (0, 0) for silence/transients.
                for (std::size_t c = 0; c < 8; ++c) {
                    const double d1 = f.a1 - centers[c][0];
                    const double d2 = f.a2 - centers[c][1];
                    const double d = d1 * d1 + d2 * d2;
                    if (d < best_d) {
                        best_d = d;
                        best_c = c;
                    }
                }
                sum1[best_c] += f.a1 * f.weight;
                sum2[best_c] += f.a2 * f.weight;
                wsum[best_c] += f.weight;
            }

            for (std::size_t c = 1; c < 8; ++c) {
                if (wsum[c] > 0.0) {
                    centers[c][0] = std::clamp(sum1[c] / wsum[c], -1.98, 1.98);
                    centers[c][1] = std::clamp(sum2[c] / wsum[c], -0.985, 0.985);
                }
            }
        }
    }

    for (std::size_t p = 0; p < 8; ++p) {
        const long c1 = std::lround(centers[p][0] * 2048.0);
        const long c2 = std::lround(centers[p][1] * 2048.0);
        coefs[p * 2 + 0] = static_cast<std::int16_t>(std::clamp<long>(c1, -4096, 4096));
        coefs[p * 2 + 1] = static_cast<std::int16_t>(std::clamp<long>(c2, -4096, 4096));
    }
    return coefs;
}

struct FrameEncodeResult {
    std::uint8_t header = 0;
    std::uint8_t bytes[kFrameBytes]{};
    std::int16_t hist1 = 0;
    std::int16_t hist2 = 0;
    std::int16_t loop_hist1 = 0;
    std::int16_t loop_hist2 = 0;
    std::uint64_t sse = std::numeric_limits<std::uint64_t>::max();
};

FrameEncodeResult encode_one_frame(const std::int16_t* target,
                                   std::size_t valid_count,
                                   const std::array<std::int16_t, 16>& coefs,
                                   std::int16_t init_h1,
                                   std::int16_t init_h2,
                                   std::size_t loop_offset_in_frame) noexcept {
    FrameEncodeResult best{};

    for (std::uint8_t pred = 0; pred < 8; ++pred) {
        const std::int32_t c1 = coefs[pred * 2 + 0];
        const std::int32_t c2 = coefs[pred * 2 + 1];

        // Open-loop estimate of max residual to narrow the scale exponent search.
        std::int32_t est_h1 = init_h1;
        std::int32_t est_h2 = init_h2;
        std::int32_t max_abs_res = 0;
        for (std::size_t i = 0; i < valid_count; ++i) {
            const std::int32_t predicted = (c1 * est_h1 + c2 * est_h2 + 1024) >> 11;
            const std::int32_t res = static_cast<std::int32_t>(target[i]) - predicted;
            const std::int32_t abs_res = res < 0 ? -res : res;
            if (abs_res > max_abs_res) {
                max_abs_res = abs_res;
            }
            est_h2 = est_h1;
            est_h1 = target[i];
        }

        int base_exp = 0;
        while (base_exp < 11 && (7 * (1 << base_exp)) < max_abs_res) {
            ++base_exp;
        }
        const int exp_lo = std::max(0, base_exp - 1);
        const int exp_hi = std::min(11, base_exp + 1);

        for (int exp = exp_lo; exp <= exp_hi; ++exp) {
            const std::int32_t scale = 1 << exp;
            std::int32_t h1 = init_h1;
            std::int32_t h2 = init_h2;
            std::int16_t saved_lh1 = init_h1;
            std::int16_t saved_lh2 = init_h2;
            std::uint8_t nibbles[kFrameSamples]{};
            std::uint64_t sse = 0;

            for (std::size_t i = 0; i < kFrameSamples; ++i) {
                if (i == loop_offset_in_frame) {
                    saved_lh1 = static_cast<std::int16_t>(h1);
                    saved_lh2 = static_cast<std::int16_t>(h2);
                }

                const std::int64_t predicted =
                    static_cast<std::int64_t>(c1) * h1 + static_cast<std::int64_t>(c2) * h2;
                const std::int32_t tgt = (i < valid_count) ? static_cast<std::int32_t>(target[i]) : 0;

                // Ideal nibble rounded to nearest integer in [-8, 7].
                const std::int64_t ideal_scaled =
                    static_cast<std::int64_t>(tgt) * 2048 - predicted;
                const double ideal_f =
                    static_cast<double>(ideal_scaled) / static_cast<double>(scale * 2048);
                int q0 = static_cast<int>(std::clamp<long>(std::lround(ideal_f), -8, 7));

                // Check neighbor nibbles (q0-1, q0, q0+1) to respect exact clamp & rounding.
                int best_q = q0;
                std::int16_t best_s = 0;
                std::uint32_t best_se = std::numeric_limits<std::uint32_t>::max();
                for (int dq = -1; dq <= 1; ++dq) {
                    const int q = q0 + dq;
                    if (q < -8 || q > 7) {
                        continue;
                    }
                    const std::int64_t delta = static_cast<std::int64_t>(q * scale) * 2048;
                    const std::int16_t decoded =
                        clamp_pcm16(static_cast<std::int32_t>((delta + predicted + 1024) >> 11));
                    const std::int32_t err = static_cast<std::int32_t>(decoded) - tgt;
                    const std::uint32_t se = static_cast<std::uint32_t>(err * err);
                    if (se < best_se) {
                        best_se = se;
                        best_q = q;
                        best_s = decoded;
                    }
                }

                nibbles[i] = static_cast<std::uint8_t>(best_q & 0x0Fu);
                if (i < valid_count) {
                    sse += best_se;
                }
                h2 = h1;
                h1 = best_s;
            }

            if (sse < best.sse) {
                best.sse = sse;
                best.header = static_cast<std::uint8_t>((pred << 4) | (exp & 0x0Fu));
                best.bytes[0] = best.header;
                for (std::size_t j = 0; j < 7; ++j) {
                    best.bytes[1 + j] = static_cast<std::uint8_t>(
                        (nibbles[j * 2] << 4) | nibbles[j * 2 + 1]);
                }
                best.hist1 = static_cast<std::int16_t>(h1);
                best.hist2 = static_cast<std::int16_t>(h2);
                best.loop_hist1 = saved_lh1;
                best.loop_hist2 = saved_lh2;
            }
        }
    }

    return best;
}

bool decode_wav_to_pcm(const std::uint8_t* data, std::size_t size, PcmAudio& out, std::string* err) {
    pocketxp::audio::WavDecoder dec;
    if (!dec.open_memory(data, size)) {
        if (err) {
            *err = dec.last_error();
        }
        return false;
    }
    const auto& info = dec.info();
    if (info.total_frames == 0 || info.total_frames > std::numeric_limits<std::uint32_t>::max()) {
        if (err) {
            *err = "WAV frame count empty or exceeds uint32";
        }
        return false;
    }

    out = {};
    out.sample_rate = info.sample_rate;
    out.channels = static_cast<std::uint8_t>(info.channels);
    out.total_frames = static_cast<std::uint32_t>(info.total_frames);
    out.loop_start = info.has_loop ? info.loop_start : 0;
    out.loop_length = info.has_loop ? info.loop_length : 0;
    for (std::uint8_t c = 0; c < out.channels; ++c) {
        out.channel_samples[c].resize(out.total_frames);
    }

    std::vector<std::int16_t> buf(4096 * out.channels);
    std::uint32_t written = 0;
    while (written < out.total_frames) {
        const std::size_t got = dec.read_pcm16(buf.data(), 4096, false);
        if (got == 0) {
            break;
        }
        if (out.channels == 1) {
            std::memcpy(out.channel_samples[0].data() + written, buf.data(), got * sizeof(std::int16_t));
        } else {
            for (std::size_t i = 0; i < got; ++i) {
                out.channel_samples[0][written + i] = buf[i * 2 + 0];
                out.channel_samples[1][written + i] = buf[i * 2 + 1];
            }
        }
        written += static_cast<std::uint32_t>(got);
    }
    if (written == 0) {
        if (err) {
            *err = "WAV contained no decodable PCM frames";
        }
        return false;
    }
    out.total_frames = written;
    for (std::uint8_t c = 0; c < out.channels; ++c) {
        out.channel_samples[c].resize(written);
    }
    if (out.loop_length > 0 && out.loop_start >= out.total_frames) {
        out.loop_start = 0;
        out.loop_length = 0;
    } else if (out.loop_length > out.total_frames - out.loop_start) {
        out.loop_length = out.total_frames - out.loop_start;
    }
    return true;
}

#ifdef PXP_HAVE_VORBISFILE
struct VorbisMem {
    const std::uint8_t* data = nullptr;
    std::size_t size = 0;
    std::size_t pos = 0;
};

std::size_t vf_read(void* ptr, std::size_t size, std::size_t nmemb, void* ds) {
    auto* vm = static_cast<VorbisMem*>(ds);
    if (size == 0 || nmemb == 0) return 0;
    const std::size_t count = std::min((vm->size - vm->pos) / size, nmemb);
    const std::size_t bytes = count * size;
    if (bytes > 0) {
        std::memcpy(ptr, vm->data + vm->pos, bytes);
        vm->pos += bytes;
    }
    return count;
}

int vf_seek(void* ds, ogg_int64_t offset, int whence) {
    auto* vm = static_cast<VorbisMem*>(ds);
    std::int64_t base = 0;
    if (whence == SEEK_CUR) base = static_cast<std::int64_t>(vm->pos);
    else if (whence == SEEK_END) base = static_cast<std::int64_t>(vm->size);
    else if (whence != SEEK_SET) return -1;
    const std::int64_t next = base + static_cast<std::int64_t>(offset);
    if (next < 0 || static_cast<std::uint64_t>(next) > vm->size) return -1;
    vm->pos = static_cast<std::size_t>(next);
    return 0;
}

long vf_tell(void* ds) {
    return static_cast<long>(static_cast<VorbisMem*>(ds)->pos);
}

bool decode_ogg_vorbisfile(const std::uint8_t* data,
                           std::size_t size,
                           std::uint32_t loop_start,
                           std::uint32_t loop_length,
                           bool has_loop,
                           PcmAudio& out,
                           std::string* err) {
    VorbisMem vm{data, size, 0};
    ov_callbacks cbs{vf_read, vf_seek, nullptr, vf_tell};
    OggVorbis_File vf{};
    if (ov_open_callbacks(&vm, &vf, nullptr, 0, cbs) != 0) {
        if (err) *err = "libvorbisfile failed to open OGG stream";
        return false;
    }
    const vorbis_info* vi = ov_info(&vf, -1);
    if (vi == nullptr || vi->channels < 1 || vi->channels > 2 || vi->rate <= 0) {
        ov_clear(&vf);
        if (err) *err = "unsupported OGG channel/sample-rate config";
        return false;
    }

    out = {};
    out.sample_rate = static_cast<std::uint32_t>(vi->rate);
    out.channels = static_cast<std::uint8_t>(vi->channels);

    std::uint8_t buf[8192];
    int bitstream = 0;
    for (;;) {
        const long got = ov_read(&vf, reinterpret_cast<char*>(buf), sizeof(buf), 0, 2, 1, &bitstream);
        if (got == 0) {
            break;
        }
        if (got < 0) {
            continue;
        }
        const std::size_t sample_count = static_cast<std::size_t>(got) / 2;
        const std::size_t frames = sample_count / out.channels;
        for (std::size_t i = 0; i < frames; ++i) {
            for (std::uint8_t c = 0; c < out.channels; ++c) {
                const std::size_t off = (i * out.channels + c) * 2;
                const std::uint16_t bits = static_cast<std::uint16_t>(buf[off]) |
                                           (static_cast<std::uint16_t>(buf[off + 1]) << 8);
                std::int16_t s = 0;
                std::memcpy(&s, &bits, sizeof(s));
                out.channel_samples[c].push_back(s);
            }
        }
    }
    ov_clear(&vf);

    if (out.channel_samples[0].empty()) {
        if (err) *err = "OGG contained no PCM frames";
        return false;
    }
    out.total_frames = static_cast<std::uint32_t>(out.channel_samples[0].size());
    if (has_loop && loop_start < out.total_frames) {
        out.loop_start = loop_start;
        out.loop_length = (loop_length == 0)
                              ? (out.total_frames - loop_start)
                              : std::min(loop_length, out.total_frames - loop_start);
    }
    return true;
}
#endif

bool run_ffmpeg_to_wav(const std::filesystem::path& in_path, const std::filesystem::path& out_path) {
    const std::string in_str = in_path.string();
    const std::string out_str = out_path.string();
#if defined(_WIN32)
    const char* args[] = {
        "ffmpeg", "-y", "-loglevel", "error",
        "-i", in_str.c_str(),
        "-ac", "2",
        "-f", "wav",
        "-acodec", "pcm_s16le",
        out_str.c_str(),
        nullptr,
    };
    const intptr_t rc = _spawnvp(_P_WAIT, "ffmpeg", args);
    return rc == 0;
#else
    const pid_t pid = fork();
    if (pid < 0) {
        return false;
    }
    if (pid == 0) {
        const int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
            close(devnull);
        }
        char* const args[] = {
            const_cast<char*>("ffmpeg"),
            const_cast<char*>("-y"),
            const_cast<char*>("-loglevel"),
            const_cast<char*>("error"),
            const_cast<char*>("-i"),
            const_cast<char*>(in_str.c_str()),
            const_cast<char*>("-f"),
            const_cast<char*>("wav"),
            const_cast<char*>("-acodec"),
            const_cast<char*>("pcm_s16le"),
            const_cast<char*>(out_str.c_str()),
            nullptr,
        };
        execvp("ffmpeg", args);
        _exit(127);
    }
    int status = 0;
    if (waitpid(pid, &status, 0) < 0) {
        return false;
    }
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
#endif
}

bool run_ffmpeg_mp3_to_ogg(const std::filesystem::path& in_path,
                           const std::filesystem::path& out_path) {
    const std::string in_str = in_path.string();
    const std::string out_str = out_path.string();
#if defined(_WIN32)
    const char* args[] = {
        "ffmpeg", "-y", "-v", "error",
        "-i", in_str.c_str(),
        "-c:a", "libvorbis",
        "-q:a", "4",
        out_str.c_str(),
        nullptr,
    };
    const intptr_t rc = _spawnvp(_P_WAIT, "ffmpeg", args);
    return rc == 0;
#else
    const pid_t pid = fork();
    if (pid < 0) {
        return false;
    }
    if (pid == 0) {
        const int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
            close(devnull);
        }
        char* const args[] = {
            const_cast<char*>("ffmpeg"),
            const_cast<char*>("-y"),
            const_cast<char*>("-v"),
            const_cast<char*>("error"),
            const_cast<char*>("-i"),
            const_cast<char*>(in_str.c_str()),
            const_cast<char*>("-c:a"),
            const_cast<char*>("libvorbis"),
            const_cast<char*>("-q:a"),
            const_cast<char*>("4"),
            const_cast<char*>(out_str.c_str()),
            nullptr,
        };
        execvp("ffmpeg", args);
        _exit(127);
    }
    int status = 0;
    if (waitpid(pid, &status, 0) < 0) {
        return false;
    }
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
#endif
}

bool run_fluidsynth_to_wav(const std::filesystem::path& in_path,
                           const std::filesystem::path& out_path,
                           const std::string& soundfont_path,
                           std::uint32_t sample_rate) {
    const std::string in_str = in_path.string();
    const std::string out_str = out_path.string();
    const std::string rate_str = std::to_string(sample_rate);
#if defined(_WIN32)
    const char* args[] = {
        "fluidsynth", "-ni",
        "-F", out_str.c_str(),
        "-r", rate_str.c_str(),
        soundfont_path.c_str(),
        in_str.c_str(),
        nullptr,
    };
    const intptr_t rc = _spawnvp(_P_WAIT, "fluidsynth", args);
    return rc == 0;
#else
    const pid_t pid = fork();
    if (pid < 0) {
        return false;
    }
    if (pid == 0) {
        const int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
            close(devnull);
        }
        char* const args[] = {
            const_cast<char*>("fluidsynth"),
            const_cast<char*>("-ni"),
            const_cast<char*>("-F"),
            const_cast<char*>(out_str.c_str()),
            const_cast<char*>("-r"),
            const_cast<char*>(rate_str.c_str()),
            const_cast<char*>(soundfont_path.c_str()),
            const_cast<char*>(in_str.c_str()),
            nullptr,
        };
        execvp("fluidsynth", args);
        _exit(127);
    }
    int status = 0;
    if (waitpid(pid, &status, 0) < 0) {
        return false;
    }
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
#endif
}

bool decode_via_ffmpeg(const std::uint8_t* data,
                       std::size_t size,
                       std::string_view ext,
                       PcmAudio& out) {
    static std::atomic<std::uint64_t> counter{0};
    const std::uint64_t id = ++counter;
    const auto tmp_dir = std::filesystem::temp_directory_path();
    const auto in_path = tmp_dir / ("pxp_pack_in_" + std::to_string(id) + std::string(ext));
    const auto out_path = tmp_dir / ("pxp_pack_out_" + std::to_string(id) + ".wav");

    struct Cleanup {
        std::filesystem::path a, b;
        ~Cleanup() {
            std::error_code ec;
            std::filesystem::remove(a, ec);
            std::filesystem::remove(b, ec);
        }
    } cleanup{in_path, out_path};

    {
        std::ofstream ofs(in_path, std::ios::binary);
        if (!ofs) return false;
        ofs.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(size));
        if (!ofs) return false;
    }

    if (!run_ffmpeg_to_wav(in_path, out_path)) {
        return false;
    }

    std::ifstream ifs(out_path, std::ios::binary | std::ios::ate);
    if (!ifs) return false;
    const auto wav_size = ifs.tellg();
    if (wav_size <= 0) return false;
    std::vector<std::uint8_t> wav_bytes(static_cast<std::size_t>(wav_size));
    ifs.seekg(0);
    ifs.read(reinterpret_cast<char*>(wav_bytes.data()), wav_size);
    if (!ifs) return false;

    std::string err;
    return decode_wav_to_pcm(wav_bytes.data(), wav_bytes.size(), out, &err);
}

}  // namespace

bool encode_dsp_adpcm(const PcmAudio& pcm,
                      std::vector<std::uint8_t>& out_payload,
                      std::uint16_t& out_asset_flags,
                      std::string* out_error) {
    out_payload.clear();
    out_asset_flags = 0;

    if (pcm.sample_rate == 0 || (pcm.channels != 1 && pcm.channels != 2) || pcm.total_frames == 0) {
        if (out_error) {
            *out_error = "invalid PCM audio parameters for DSP-ADPCM encode";
        }
        return false;
    }
    for (std::uint8_t c = 0; c < pcm.channels; ++c) {
        if (pcm.channel_samples[c].size() < pcm.total_frames) {
            if (out_error) {
                *out_error = "PCM channel buffer shorter than total_frames";
            }
            return false;
        }
    }

    const std::size_t tight_bytes = pocketxp::audio::adpcm_bytes_for_samples(pcm.total_frames);
    const std::uint16_t block_size = static_cast<std::uint16_t>(
        (tight_bytes < kDefaultBlockSize) ? std::max<std::size_t>(kFrameBytes, tight_bytes)
                                          : kDefaultBlockSize);
    const std::size_t frames_per_block = static_cast<std::size_t>(block_size) / kFrameBytes;
    const std::size_t samples_per_block = frames_per_block * kFrameSamples;
    const std::size_t block_count =
        (static_cast<std::size_t>(pcm.total_frames) + samples_per_block - 1) / samples_per_block;

    pocketxp::pal::AdpcmStreamHeader header{};
    header.sample_rate = pcm.sample_rate;
    header.channels = pcm.channels;
    header.block_size = block_size;
    header.total_samples = pcm.total_frames;
    if (pcm.loop_length > 0 && pcm.loop_start < pcm.total_frames) {
        header.loop_start = pcm.loop_start;
        header.loop_length = std::min(pcm.loop_length, pcm.total_frames - pcm.loop_start);
        header.flags = 1;
        out_asset_flags |= kAssetFlagAudHasLoop;
    }
    if (pcm.channels == 2) {
        out_asset_flags |= kAssetFlagAudStereo;
    }

    std::vector<std::uint8_t> ch_encoded[2];
    const std::size_t total_encoded_frames =
        (static_cast<std::size_t>(pcm.total_frames) + kFrameSamples - 1) / kFrameSamples;

    for (std::uint8_t c = 0; c < pcm.channels; ++c) {
        auto& cc = header.channel_coefs[c];
        cc.coefs = train_adpcm_coefs(pcm.channel_samples[c]);
        cc.initial_hist1 = 0;
        cc.initial_hist2 = 0;
        cc.loop_hist1 = 0;
        cc.loop_hist2 = 0;

        ch_encoded[c].assign(block_count * block_size, 0);

        std::int16_t h1 = 0;
        std::int16_t h2 = 0;
        for (std::size_t f = 0; f < total_encoded_frames; ++f) {
            const std::size_t base = f * kFrameSamples;
            const std::size_t valid =
                std::min<std::size_t>(kFrameSamples, pcm.total_frames - base);

            std::size_t loop_off = kFrameSamples + 1;
            if (header.loop_length > 0 &&
                header.loop_start >= base &&
                header.loop_start < base + kFrameSamples) {
                loop_off = header.loop_start - base;
            }

            const FrameEncodeResult fr = encode_one_frame(
                pcm.channel_samples[c].data() + base, valid, cc.coefs, h1, h2, loop_off);

            if (f == 0) {
                cc.initial_predictor_scale = fr.header;
            }
            if (loop_off < kFrameSamples) {
                cc.loop_predictor_scale = fr.header;
                cc.loop_hist1 = fr.loop_hist1;
                cc.loop_hist2 = fr.loop_hist2;
            }

            const std::size_t block_idx = f / frames_per_block;
            const std::size_t frame_in_block = f % frames_per_block;
            const std::size_t dst_off =
                block_idx * static_cast<std::size_t>(block_size) + frame_in_block * kFrameBytes;
            std::memcpy(ch_encoded[c].data() + dst_off, fr.bytes, kFrameBytes);

            h1 = fr.hist1;
            h2 = fr.hist2;
        }
    }

    const std::vector<std::uint8_t> hdr_bytes = pocketxp::audio::serialize_adpcm_header(header);
    const std::size_t payload_bytes = block_count * static_cast<std::size_t>(block_size) * pcm.channels;
    out_payload.resize(hdr_bytes.size() + payload_bytes, 0);
    std::memcpy(out_payload.data(), hdr_bytes.data(), hdr_bytes.size());

    std::size_t off = hdr_bytes.size();
    for (std::size_t b = 0; b < block_count; ++b) {
        for (std::uint8_t c = 0; c < pcm.channels; ++c) {
            std::memcpy(out_payload.data() + off,
                        ch_encoded[c].data() + b * block_size,
                        block_size);
            off += block_size;
        }
    }
    return true;
}

void downsample_pcm_linear(PcmAudio& pcm, std::uint32_t max_sample_rate) {
    if (max_sample_rate == 0 || pcm.sample_rate == 0 || pcm.sample_rate <= max_sample_rate ||
        pcm.total_frames == 0 || pcm.channels == 0 || pcm.channels > 2) {
        return;
    }
    const std::uint64_t old_frames = pcm.total_frames;
    const std::uint32_t old_rate = pcm.sample_rate;
    const std::uint32_t new_rate = max_sample_rate;

    std::uint64_t new_frames64 = (old_frames * new_rate + old_rate / 2) / old_rate;
    if (new_frames64 == 0) {
        new_frames64 = 1;
    }
    if (new_frames64 > std::numeric_limits<std::uint32_t>::max()) {
        new_frames64 = std::numeric_limits<std::uint32_t>::max();
    }
    const std::uint32_t new_frames = static_cast<std::uint32_t>(new_frames64);

    const std::uint32_t last_src = static_cast<std::uint32_t>(old_frames - 1);
    for (std::uint8_t c = 0; c < pcm.channels; ++c) {
        const auto& src = pcm.channel_samples[c];
        if (src.size() < old_frames) {
            continue;
        }
        std::vector<std::int16_t> dst(new_frames);
        for (std::uint32_t i = 0; i < new_frames; ++i) {
            const double pos = static_cast<double>(i) * static_cast<double>(old_rate) /
                               static_cast<double>(new_rate);
            std::uint32_t i0 = static_cast<std::uint32_t>(pos);
            if (i0 > last_src) {
                i0 = last_src;
            }
            const std::uint32_t i1 = std::min<std::uint32_t>(i0 + 1, last_src);
            const double frac = pos - static_cast<double>(i0);
            const double v = static_cast<double>(src[i0]) * (1.0 - frac) +
                             static_cast<double>(src[i1]) * frac;
            dst[i] = clamp_pcm16(static_cast<std::int32_t>(std::lround(v)));
        }
        pcm.channel_samples[c].swap(dst);
    }

    auto scale_pos = [&](std::uint32_t v) -> std::uint32_t {
        const std::uint64_t scaled =
            (static_cast<std::uint64_t>(v) * new_rate + old_rate / 2) / old_rate;
        return static_cast<std::uint32_t>(std::min<std::uint64_t>(scaled, new_frames));
    };

    if (pcm.loop_length > 0) {
        const std::uint32_t new_loop_start = scale_pos(pcm.loop_start);
        if (new_loop_start >= new_frames) {
            pcm.loop_start = 0;
            pcm.loop_length = 0;
        } else {
            std::uint32_t new_len = scale_pos(pcm.loop_length);
            if (new_len == 0) {
                new_len = 1;
            }
            if (new_len > new_frames - new_loop_start) {
                new_len = new_frames - new_loop_start;
            }
            pcm.loop_start = new_loop_start;
            pcm.loop_length = new_len;
        }
    } else {
        pcm.loop_start = 0;
    }

    pcm.total_frames = new_frames;
    pcm.sample_rate = new_rate;
}

bool pack_audio_asset(const std::uint8_t* data,
                      std::size_t size,
                      std::string_view ext,
                      AudioModeOption mode,
                      AudioPackResult& out,
                      std::string* out_error,
                      std::uint32_t max_sample_rate,
                      const std::string& soundfont_path) {
    out = {};
    if (data == nullptr || size == 0) {
        if (out_error) {
            *out_error = "empty audio buffer";
        }
        return false;
    }

    const std::string ext_l = to_lower_ascii(ext);
    const bool is_midi = (ext_l == ".mid" || ext_l == ".midi");
    std::uint32_t ogg_loop_start = 0;
    std::uint32_t ogg_loop_len = 0;
    bool ogg_has_loop = false;
    std::uint32_t ogg_rate = 0;
    std::uint16_t ogg_ch = 0;

    if (ext_l == ".ogg") {
        std::vector<std::string> comments;
        std::string hdr_err;
        if (pocketxp::audio::parse_ogg_vorbis_headers_from_memory(
                data, size, ogg_rate, ogg_ch, comments, &hdr_err)) {
            pocketxp::audio::parse_vorbis_comment_loop_tags(
                comments, ogg_loop_start, ogg_loop_len, ogg_has_loop);
            out.sample_rate = ogg_rate;
            out.channels = static_cast<std::uint8_t>(std::min<std::uint16_t>(ogg_ch, 255));
            out.loop_start = ogg_loop_start;
            out.loop_length = ogg_loop_len;
        }
    }

    if (mode == AudioModeOption::Raw) {
        out.payload.assign(data, data + size);
        return true;
    }

    PcmAudio pcm;
    bool decoded = false;
    std::string decode_err;
    std::string midi_err;

    if (ext_l == ".wav") {
        decoded = decode_wav_to_pcm(data, size, pcm, &decode_err);
    } else if (ext_l == ".ogg") {
#ifdef PXP_HAVE_VORBISFILE
        decoded = decode_ogg_vorbisfile(
            data, size, ogg_loop_start, ogg_loop_len, ogg_has_loop, pcm, &decode_err);
#endif
        if (!decoded) {
            decoded = decode_via_ffmpeg(data, size, ext_l, pcm);
            if (decoded && ogg_has_loop && pcm.total_frames > 0 && ogg_loop_start < pcm.total_frames) {
                pcm.loop_start = ogg_loop_start;
                pcm.loop_length = (ogg_loop_len == 0)
                                      ? (pcm.total_frames - ogg_loop_start)
                                      : std::min(ogg_loop_len, pcm.total_frames - ogg_loop_start);
            }
        }
    } else if (ext_l == ".mp3") {
        decoded = decode_via_ffmpeg(data, size, ext_l, pcm);
    } else if (is_midi) {
        if (!soundfont_path.empty()) {
            const std::uint32_t render_rate = (max_sample_rate > 0) ? max_sample_rate : 44100u;
            std::vector<std::uint8_t> wav_bytes;
            std::string render_err;
            if (render_midi_to_wav_fluidsynth(
                    data, size, soundfont_path, render_rate, wav_bytes, &render_err)) {
                std::string wav_err;
                if (decode_wav_to_pcm(wav_bytes.data(), wav_bytes.size(), pcm, &wav_err)) {
                    decoded = true;
                } else {
                    midi_err = "rendered WAV decode failed: " + wav_err;
                }
            } else {
                midi_err = render_err;
            }
        } else {
            midi_err = "no SoundFont configured (pass --soundfont <path.sf2>)";
        }
        if (!decoded) {
            decoded = decode_via_ffmpeg(data, size, ext_l, pcm);
        }
    }

    if (!decoded) {
        out.payload.assign(data, data + size);
        if (is_midi) {
            out.warning = "kept raw audio (" + ext_l + "): MIDI decoder unavailable" +
                          (midi_err.empty() ? "" : (" [" + midi_err + "]")) +
                          "; pass --soundfont <path.sf2> with fluidsynth on PATH to render MIDI to AUD_ADPCM";
        } else {
            out.warning = "kept raw audio (" + ext_l + "): decoder unavailable" +
                          (decode_err.empty() ? "" : (" [" + decode_err + "]"));
        }
        return true;
    }

    if (max_sample_rate > 0 && pcm.sample_rate > max_sample_rate) {
        downsample_pcm_linear(pcm, max_sample_rate);
    }

    if (!encode_dsp_adpcm(pcm, out.payload, out.asset_flags, out_error)) {
        return false;
    }
    out.converted_to_adpcm = true;
    out.midi_rendered = is_midi;
    out.sample_rate = pcm.sample_rate;
    out.channels = pcm.channels;
    out.loop_start = pcm.loop_start;
    out.loop_length = pcm.loop_length;
    return true;
}

bool render_midi_to_wav_fluidsynth(const std::uint8_t* data,
                                   std::size_t size,
                                   const std::string& soundfont_path,
                                   std::uint32_t sample_rate,
                                   std::vector<std::uint8_t>& out_wav,
                                   std::string* out_error) {
    out_wav.clear();
    if (data == nullptr || size == 0) {
        if (out_error) {
            *out_error = "empty MIDI buffer";
        }
        return false;
    }
    if (soundfont_path.empty()) {
        if (out_error) {
            *out_error = "no SoundFont configured (pass --soundfont <path.sf2>)";
        }
        return false;
    }
    std::error_code sf_ec;
    if (!std::filesystem::is_regular_file(std::filesystem::path(soundfont_path), sf_ec)) {
        if (out_error) {
            *out_error = "SoundFont file not found: " + soundfont_path;
        }
        return false;
    }
    if (sample_rate == 0) {
        sample_rate = 44100;
    }

    static std::atomic<std::uint64_t> counter{0};
    const std::uint64_t id = ++counter;
#if defined(_WIN32)
    const unsigned long pid_part = static_cast<unsigned long>(_getpid());
#else
    const unsigned long pid_part = static_cast<unsigned long>(getpid());
#endif
    const std::string suffix = std::to_string(pid_part) + "_" + std::to_string(id);
    const auto tmp_dir = std::filesystem::temp_directory_path();
    const auto in_path = tmp_dir / ("pxp_pack_midi_in_" + suffix + ".mid");
    const auto out_path = tmp_dir / ("pxp_pack_midi_out_" + suffix + ".wav");

    struct Cleanup {
        std::filesystem::path a, b;
        ~Cleanup() {
            std::error_code ec;
            std::filesystem::remove(a, ec);
            std::filesystem::remove(b, ec);
        }
    } cleanup{in_path, out_path};

    {
        std::ofstream ofs(in_path, std::ios::binary | std::ios::trunc);
        if (!ofs) {
            if (out_error) {
                *out_error = "failed to create temporary MIDI input file";
            }
            return false;
        }
        ofs.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(size));
        if (!ofs) {
            if (out_error) {
                *out_error = "failed to write temporary MIDI input file";
            }
            return false;
        }
    }

    if (!run_fluidsynth_to_wav(in_path, out_path, soundfont_path, sample_rate)) {
        if (out_error) {
            *out_error = "fluidsynth failed to render MIDI (is fluidsynth installed on PATH and the SoundFont valid?)";
        }
        return false;
    }

    std::ifstream ifs(out_path, std::ios::binary | std::ios::ate);
    if (!ifs) {
        if (out_error) {
            *out_error = "fluidsynth did not produce a WAV output file";
        }
        return false;
    }
    const auto out_size = ifs.tellg();
    if (out_size <= 0) {
        if (out_error) {
            *out_error = "fluidsynth produced an empty WAV file";
        }
        return false;
    }
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(out_size));
    ifs.seekg(0, std::ios::beg);
    ifs.read(reinterpret_cast<char*>(bytes.data()), out_size);
    if (!ifs) {
        if (out_error) {
            *out_error = "failed to read fluidsynth WAV output";
        }
        return false;
    }
    if (bytes.size() < 4 || std::memcmp(bytes.data(), "RIFF", 4) != 0) {
        if (out_error) {
            *out_error = "fluidsynth output is not a valid RIFF WAV stream";
        }
        return false;
    }
    out_wav = std::move(bytes);
    return true;
}

bool transcode_mp3_to_ogg_ffmpeg(const std::uint8_t* data,
                                 std::size_t size,
                                 std::vector<std::uint8_t>& out_ogg,
                                 std::string* out_error) {
    out_ogg.clear();
    if (data == nullptr || size == 0) {
        if (out_error) {
            *out_error = "empty MP3 buffer";
        }
        return false;
    }

    static std::atomic<std::uint64_t> counter{0};
    const std::uint64_t id = ++counter;
    const auto tmp_dir = std::filesystem::temp_directory_path();
    const auto in_path = tmp_dir / ("pxp_pack_mp3_in_" + std::to_string(id) + ".mp3");
    const auto out_path = tmp_dir / ("pxp_pack_mp3_out_" + std::to_string(id) + ".ogg");

    struct Cleanup {
        std::filesystem::path a, b;
        ~Cleanup() {
            std::error_code ec;
            std::filesystem::remove(a, ec);
            std::filesystem::remove(b, ec);
        }
    } cleanup{in_path, out_path};

    {
        std::ofstream ofs(in_path, std::ios::binary | std::ios::trunc);
        if (!ofs) {
            if (out_error) {
                *out_error = "failed to create temporary MP3 input file";
            }
            return false;
        }
        ofs.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(size));
        if (!ofs) {
            if (out_error) {
                *out_error = "failed to write temporary MP3 input file";
            }
            return false;
        }
    }

    if (!run_ffmpeg_mp3_to_ogg(in_path, out_path)) {
        if (out_error) {
            *out_error = "ffmpeg MP3->Ogg Vorbis transcode failed (ffmpeg or libvorbis unavailable)";
        }
        return false;
    }

    std::ifstream ifs(out_path, std::ios::binary | std::ios::ate);
    if (!ifs) {
        if (out_error) {
            *out_error = "ffmpeg did not produce an Ogg output file";
        }
        return false;
    }
    const auto out_size = ifs.tellg();
    if (out_size <= 4) {
        if (out_error) {
            *out_error = "ffmpeg produced an empty Ogg stream";
        }
        return false;
    }
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(out_size));
    ifs.seekg(0, std::ios::beg);
    ifs.read(reinterpret_cast<char*>(bytes.data()), out_size);
    if (!ifs || std::memcmp(bytes.data(), "OggS", 4) != 0) {
        if (out_error) {
            *out_error = "ffmpeg output is not a valid Ogg stream";
        }
        return false;
    }
    out_ogg = std::move(bytes);
    return true;
}

}  // namespace pxp_pack
