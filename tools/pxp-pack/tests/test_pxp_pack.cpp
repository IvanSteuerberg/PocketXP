// SPDX-License-Identifier: MIT
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <string>
#include <unordered_map>
#include <vector>

#if !defined(_WIN32)
#include <sys/wait.h>
#endif

#include <png.h>

#include "audio_packer.hpp"
#include "common.hpp"
#include "image_io.hpp"
#include "lz4_codec.hpp"
#include "pocketxp/audio/adpcm_stream.hpp"
#include "pxp_writer.hpp"
#include "rgssad_reader.hpp"
#include "ruby18_patcher.hpp"
#include "tex_packer.hpp"

namespace fs = std::filesystem;

namespace {

int g_failures = 0;

void check_impl(bool cond, const char* expr, int line) {
    if (!cond) {
        std::cerr << "FAIL [line " << line << "]: " << expr << "\n";
        ++g_failures;
    }
}

#define CHECK(expr) check_impl((expr), #expr, __LINE__)

void write_binary_file(const fs::path& path, const std::vector<std::uint8_t>& bytes) {
    fs::create_directories(path.parent_path());
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    CHECK(static_cast<bool>(ofs));
    ofs.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    CHECK(static_cast<bool>(ofs));
}

void write_text_file(const fs::path& path, const std::string& text) {
    fs::create_directories(path.parent_path());
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    CHECK(static_cast<bool>(ofs));
    ofs.write(text.data(), static_cast<std::streamsize>(text.size()));
    CHECK(static_cast<bool>(ofs));
}

std::vector<std::uint8_t> read_binary_file(const fs::path& path) {
    std::ifstream ifs(path, std::ios::binary | std::ios::ate);
    CHECK(static_cast<bool>(ifs));
    const auto sz = ifs.tellg();
    std::vector<std::uint8_t> out(static_cast<std::size_t>(std::max<std::streamoff>(0, sz)));
    if (sz > 0) {
        ifs.seekg(0, std::ios::beg);
        ifs.read(reinterpret_cast<char*>(out.data()), sz);
    }
    return out;
}

bool write_png_rgba(const fs::path& path,
                    std::uint32_t w,
                    std::uint32_t h,
                    const std::vector<std::uint8_t>& rgba) {
    fs::create_directories(path.parent_path());
    std::FILE* fp = std::fopen(path.string().c_str(), "wb");
    if (!fp) return false;
    png_structp png_ptr = png_create_write_struct(PNG_LIBPNG_VER_STRING, nullptr, nullptr, nullptr);
    png_infop info_ptr = png_ptr ? png_create_info_struct(png_ptr) : nullptr;
    if (!png_ptr || !info_ptr || setjmp(png_jmpbuf(png_ptr))) {
        if (png_ptr) png_destroy_write_struct(&png_ptr, info_ptr ? &info_ptr : nullptr);
        std::fclose(fp);
        return false;
    }
    png_init_io(png_ptr, fp);
    png_set_IHDR(png_ptr, info_ptr, w, h, 8, PNG_COLOR_TYPE_RGBA,
                 PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
    png_write_info(png_ptr, info_ptr);
    std::vector<png_bytep> rows(h);
    for (std::uint32_t y = 0; y < h; ++y) {
        rows[y] = const_cast<png_bytep>(rgba.data() + static_cast<std::size_t>(y) * w * 4);
    }
    png_write_image(png_ptr, rows.data());
    png_write_end(png_ptr, nullptr);
    png_destroy_write_struct(&png_ptr, &info_ptr);
    std::fclose(fp);
    return true;
}

// Generates a valid 24-bit bottom-up BMP image.
std::vector<std::uint8_t> make_synthetic_bmp_24(std::uint32_t w, std::uint32_t h) {
    const std::size_t stride = ((static_cast<std::size_t>(w) * 3 + 3) / 4) * 4;
    const std::uint32_t pixel_bytes = static_cast<std::uint32_t>(stride * h);
    std::vector<std::uint8_t> bmp(54 + pixel_bytes, 0);
    bmp[0] = 'B';
    bmp[1] = 'M';
    pxp_pack::write_u32_le(bmp.data() + 2, 54 + pixel_bytes);
    pxp_pack::write_u32_le(bmp.data() + 10, 54);
    pxp_pack::write_u32_le(bmp.data() + 14, 40);
    pxp_pack::write_u32_le(bmp.data() + 18, w);
    pxp_pack::write_u32_le(bmp.data() + 22, h);
    pxp_pack::write_u16_le(bmp.data() + 26, 1);
    pxp_pack::write_u16_le(bmp.data() + 28, 24);
    pxp_pack::write_u32_le(bmp.data() + 34, pixel_bytes);
    for (std::uint32_t y = 0; y < h; ++y) {
        const std::uint32_t row = h - 1 - y;
        for (std::uint32_t x = 0; x < w; ++x) {
            std::uint8_t* p = bmp.data() + 54 + row * stride + x * 3;
            p[0] = static_cast<std::uint8_t>((x * 7) & 0xFF);
            p[1] = static_cast<std::uint8_t>((y * 7) & 0xFF);
            p[2] = static_cast<std::uint8_t>(200);
        }
    }
    return bmp;
}

// Generates a valid GIF89a 4-color 4x4 image with transparency (color index 0) using clear-coded LZW.
std::vector<std::uint8_t> make_synthetic_gif89a() {
    std::vector<std::uint8_t> g;
    g.reserve(128);
    // Header "GIF89a" + 4x4 LSD (GCT flag + 2-bit table = 4 colors)
    // + GCT (0=black/trans, 1=red, 2=green, 3=blue)
    // + GCE (transparency index 0)
    // + Image Descriptor (4x4 at 0,0)
    // + LZW min code size = 2 (clear=4, eoi=5, initial code_size=3).
    const std::uint8_t prefix[] = {
        'G', 'I', 'F', '8', '9', 'a',
        4, 0, 4, 0, 0x91, 0, 0,
        0, 0, 0,
        255, 0, 0,
        0, 255, 0,
        0, 0, 255,
        0x21, 0xF9, 0x04, 0x01, 0x00, 0x00, 0x00, 0x00,
        0x2C, 0, 0, 0, 0, 4, 0, 4, 0, 0,
        2,
    };
    g.assign(prefix, prefix + sizeof(prefix));
    const std::uint8_t pixels[16] = {
        0, 1, 2, 3,
        1, 2, 3, 0,
        2, 3, 0, 1,
        3, 0, 1, 2,
    };
    // Emit clear, then literal 3-bit codes (with clear every 2 pixels to avoid code width growth).
    std::vector<std::uint8_t> packed;
    std::uint32_t bitbuf = 0;
    int bitcnt = 0;
    auto push_code = [&](std::uint32_t code) {
        bitbuf |= code << bitcnt;
        bitcnt += 3;
        while (bitcnt >= 8) {
            packed.push_back(static_cast<std::uint8_t>(bitbuf & 0xFFu));
            bitbuf >>= 8;
            bitcnt -= 8;
        }
    };
    push_code(4);
    for (int i = 0; i < 16; ++i) {
        push_code(pixels[i]);
        if ((i & 1) == 1) {
            push_code(4);
        }
    }
    push_code(5);
    if (bitcnt > 0) {
        packed.push_back(static_cast<std::uint8_t>(bitbuf & 0xFFu));
    }
    g.push_back(static_cast<std::uint8_t>(packed.size()));
    g.insert(g.end(), packed.begin(), packed.end());
    g.push_back(0x00);
    g.push_back(0x3B);
    return g;
}

// Generates a 440 Hz stereo WAV PCM16 with a RIFF `smpl` loop chunk.
std::vector<std::uint8_t> make_sine_wav_stereo(std::uint32_t sample_rate,
                                               std::uint32_t total_frames,
                                               std::uint32_t loop_start,
                                               std::uint32_t loop_end_inclusive,
                                               std::vector<std::int16_t>& out_interleaved) {
    out_interleaved.resize(static_cast<std::size_t>(total_frames) * 2);
    const double pi2 = 6.28318530717958647692;
    for (std::uint32_t i = 0; i < total_frames; ++i) {
        const double t = static_cast<double>(i) / static_cast<double>(sample_rate);
        const double sL = 0.65 * std::sin(pi2 * 440.0 * t);
        const double sR = 0.55 * std::sin(pi2 * 660.0 * t + 0.3);
        out_interleaved[i * 2 + 0] = static_cast<std::int16_t>(std::lround(sL * 32767.0));
        out_interleaved[i * 2 + 1] = static_cast<std::int16_t>(std::lround(sR * 32767.0));
    }

    const std::uint32_t data_bytes = total_frames * 4;
    const std::uint32_t smpl_bytes = 36 + 24;
    const std::uint32_t riff_size = 4 + (8 + 16) + (8 + data_bytes) + (8 + smpl_bytes);
    std::vector<std::uint8_t> wav(8 + riff_size, 0);

    std::memcpy(wav.data() + 0, "RIFF", 4);
    pxp_pack::write_u32_le(wav.data() + 4, riff_size);
    std::memcpy(wav.data() + 8, "WAVE", 4);

    // fmt chunk
    std::memcpy(wav.data() + 12, "fmt ", 4);
    pxp_pack::write_u32_le(wav.data() + 16, 16);
    pxp_pack::write_u16_le(wav.data() + 20, 1);
    pxp_pack::write_u16_le(wav.data() + 22, 2);
    pxp_pack::write_u32_le(wav.data() + 24, sample_rate);
    pxp_pack::write_u32_le(wav.data() + 28, sample_rate * 4);
    pxp_pack::write_u16_le(wav.data() + 32, 4);
    pxp_pack::write_u16_le(wav.data() + 34, 16);

    // data chunk
    std::memcpy(wav.data() + 36, "data", 4);
    pxp_pack::write_u32_le(wav.data() + 40, data_bytes);
    for (std::size_t i = 0; i < out_interleaved.size(); ++i) {
        pxp_pack::write_i16_le(wav.data() + 44 + i * 2, out_interleaved[i]);
    }

    // smpl chunk
    const std::size_t smpl_off = 44 + data_bytes;
    std::memcpy(wav.data() + smpl_off, "smpl", 4);
    pxp_pack::write_u32_le(wav.data() + smpl_off + 4, smpl_bytes);
    pxp_pack::write_u32_le(wav.data() + smpl_off + 8 + 28, 1);  // num_loops
    pxp_pack::write_u32_le(wav.data() + smpl_off + 8 + 36 + 8, loop_start);
    pxp_pack::write_u32_le(wav.data() + smpl_off + 8 + 36 + 12, loop_end_inclusive);
    return wav;
}

double compute_snr_db(const std::vector<std::int16_t>& ref,
                      const std::vector<std::int16_t>& dec) {
    const std::size_t n = std::min(ref.size(), dec.size());
    double sig = 0.0;
    double noise = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        const double r = static_cast<double>(ref[i]);
        const double e = r - static_cast<double>(dec[i]);
        sig += r * r;
        noise += e * e;
    }
    if (noise <= 1e-9) return 99.0;
    return 10.0 * std::log10(sig / noise);
}

double compute_psnr_db(const std::uint8_t* a, const std::uint8_t* b, std::size_t pixels, bool check_rgb_only) {
    double mse = 0.0;
    std::size_t channels = check_rgb_only ? 3 : 4;
    for (std::size_t i = 0; i < pixels; ++i) {
        for (std::size_t c = 0; c < channels; ++c) {
            const double d = static_cast<double>(a[i * 4 + c]) - static_cast<double>(b[i * 4 + c]);
            mse += d * d;
        }
    }
    mse /= static_cast<double>(pixels * channels);
    if (mse <= 1e-9) return 99.0;
    return 10.0 * std::log10((255.0 * 255.0) / mse);
}

std::vector<std::uint8_t> build_synthetic_rgssad_v1(
    const std::vector<std::pair<std::string, std::vector<std::uint8_t>>>& files) {
    std::vector<std::uint8_t> arc;
    const std::uint8_t hdr[8] = {'R', 'G', 'S', 'S', 'A', 'D', 0, 1};
    arc.insert(arc.end(), hdr, hdr + 8);
    std::uint32_t magic = 0xDEADCAFEu;
    auto next_key = [&]() {
        std::uint32_t old = magic;
        magic = magic * 7u + 3u;
        return old;
    };
    auto push_u32 = [&](std::uint32_t v) {
        std::uint8_t b[4]{};
        pxp_pack::write_u32_le(b, v);
        arc.insert(arc.end(), b, b + 4);
    };

    for (const auto& [name, data] : files) {
        push_u32(static_cast<std::uint32_t>(name.size()) ^ next_key());
        for (char ch : name) {
            arc.push_back(static_cast<std::uint8_t>(static_cast<std::uint8_t>(ch) ^ (next_key() & 0xFFu)));
        }
        push_u32(static_cast<std::uint32_t>(data.size()) ^ next_key());
        std::uint32_t dkey = magic;
        auto next_dkey = [&]() {
            std::uint32_t old = dkey;
            dkey = dkey * 7u + 3u;
            return old;
        };
        std::vector<std::uint8_t> enc = data;
        std::size_t pos = 0;
        while (pos + 4 <= enc.size()) {
            const std::uint32_t w = pxp_pack::read_u32_le(enc.data() + pos) ^ next_dkey();
            pxp_pack::write_u32_le(enc.data() + pos, w);
            pos += 4;
        }
        if (pos < enc.size()) {
            const std::uint32_t m = next_dkey();
            for (std::size_t i = 0; pos + i < enc.size(); ++i) {
                enc[pos + i] ^= static_cast<std::uint8_t>((m >> (i * 8)) & 0xFFu);
            }
        }
        arc.insert(arc.end(), enc.begin(), enc.end());
    }
    return arc;
}

std::vector<std::uint8_t> build_synthetic_rgssad_v3(
    const std::vector<std::pair<std::string, std::vector<std::uint8_t>>>& files) {
    const std::uint32_t seed = 0x12345678u;
    const std::uint32_t key = seed * 9u + 3u;
    std::vector<std::uint8_t> arc;
    const std::uint8_t hdr[8] = {'R', 'G', 'S', 'S', 'A', 'D', 0, 3};
    arc.insert(arc.end(), hdr, hdr + 8);
    std::uint8_t sb[4]{};
    pxp_pack::write_u32_le(sb, seed);
    arc.insert(arc.end(), sb, sb + 4);

    // Compute TOC size.
    std::size_t toc_size = 16;  // terminating entry
    for (const auto& [name, _] : files) {
        toc_size += 16 + name.size();
    }
    std::uint32_t cur_off = static_cast<std::uint32_t>(arc.size() + toc_size);
    std::vector<std::uint8_t> payloads;
    std::uint32_t dkey_seed = 0x0BADF00Du;

    auto push_u32 = [&](std::uint32_t v) {
        std::uint8_t b[4]{};
        pxp_pack::write_u32_le(b, v);
        arc.insert(arc.end(), b, b + 4);
    };

    for (const auto& [name, data] : files) {
        const std::uint32_t dkey = dkey_seed;
        dkey_seed += 0x1111u;
        push_u32(cur_off ^ key);
        push_u32(static_cast<std::uint32_t>(data.size()) ^ key);
        push_u32(dkey ^ key);
        push_u32(static_cast<std::uint32_t>(name.size()) ^ key);
        for (std::size_t i = 0; i < name.size(); ++i) {
            arc.push_back(static_cast<std::uint8_t>(
                static_cast<std::uint8_t>(name[i]) ^ ((key >> ((i & 3u) * 8u)) & 0xFFu)));
        }
        std::vector<std::uint8_t> enc = data;
        std::uint32_t k = dkey;
        auto nk = [&]() { std::uint32_t o = k; k = k * 7u + 3u; return o; };
        std::size_t pos = 0;
        while (pos + 4 <= enc.size()) {
            pxp_pack::write_u32_le(enc.data() + pos, pxp_pack::read_u32_le(enc.data() + pos) ^ nk());
            pos += 4;
        }
        if (pos < enc.size()) {
            const std::uint32_t m = nk();
            for (std::size_t i = 0; pos + i < enc.size(); ++i) {
                enc[pos + i] ^= static_cast<std::uint8_t>((m >> (i * 8)) & 0xFFu);
            }
        }
        payloads.insert(payloads.end(), enc.begin(), enc.end());
        cur_off += static_cast<std::uint32_t>(enc.size());
    }
    push_u32(0u ^ key);
    push_u32(0u);
    push_u32(0u);
    push_u32(0u);
    arc.insert(arc.end(), payloads.begin(), payloads.end());
    return arc;
}

void test_lz4_codec() {
    const std::string pattern =
        "PocketXP synthetic LZ4 round-trip test block. "
        "Repeated pattern AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA "
        "0123456789abcdef0123456789abcdef0123456789abcdef!";
    std::string big;
    for (int i = 0; i < 64; ++i) big += pattern;

    const auto comp = pxp_pack::lz4_compress_block(
        reinterpret_cast<const std::uint8_t*>(big.data()), big.size());
    CHECK(!comp.empty());
    CHECK(comp.size() < big.size() / 4);

    std::vector<std::uint8_t> dec;
    std::string err;
    CHECK(pxp_pack::lz4_decompress_block(comp.data(), comp.size(), big.size(), dec, &err));
    CHECK(dec.size() == big.size());
    CHECK(std::memcmp(dec.data(), big.data(), big.size()) == 0);

    // Tiny input edge case (< 13 bytes).
    const std::uint8_t tiny[7] = {1, 2, 3, 4, 5, 6, 7};
    const auto c_tiny = pxp_pack::lz4_compress_block(tiny, sizeof(tiny));
    CHECK(pxp_pack::lz4_decompress_block(c_tiny.data(), c_tiny.size(), sizeof(tiny), dec, &err));
    CHECK(dec.size() == sizeof(tiny) && std::memcmp(dec.data(), tiny, sizeof(tiny)) == 0);
}

void test_etc1_and_swizzle_roundtrip() {
    const std::uint32_t w = 64;
    const std::uint32_t h = 64;
    pxp_pack::RgbaImage opaque_img{w, h, std::vector<std::uint8_t>(w * h * 4)};
    pxp_pack::RgbaImage alpha_img{w, h, std::vector<std::uint8_t>(w * h * 4)};
    for (std::uint32_t y = 0; y < h; ++y) {
        for (std::uint32_t x = 0; x < w; ++x) {
            const std::size_t off = (static_cast<std::size_t>(y) * w + x) * 4;
            const std::uint8_t r = static_cast<std::uint8_t>((x * 255) / (w - 1));
            const std::uint8_t g = static_cast<std::uint8_t>((y * 255) / (h - 1));
            const std::uint8_t b = static_cast<std::uint8_t>(((x + y) * 127) / (w + h));
            opaque_img.rgba[off + 0] = r;
            opaque_img.rgba[off + 1] = g;
            opaque_img.rgba[off + 2] = b;
            opaque_img.rgba[off + 3] = 255;

            alpha_img.rgba[off + 0] = r;
            alpha_img.rgba[off + 1] = g;
            alpha_img.rgba[off + 2] = b;
            alpha_img.rgba[off + 3] = static_cast<std::uint8_t>(((x / 4) * 17) & 0xFF);
        }
    }

    // RGBA8888 must be bit-exact after swizzle + deswizzle.
    const auto sw8 = pxp_pack::swizzle_pica_8x8(
        alpha_img.rgba.data(), w, h, pocketxp::pal::PixelFormat::RGBA8888);
    const auto de8 = pxp_pack::deswizzle_pica_8x8(
        sw8.data(), w, h, pocketxp::pal::PixelFormat::RGBA8888);
    CHECK(de8 == alpha_img.rgba);

    // ETC1 opaque selection & quality.
    pxp_pack::TexPackResult tpr_opaque;
    std::string err;
    CHECK(pxp_pack::pack_texture_pica(opaque_img, pxp_pack::TexFormatOption::Etc1a4, tpr_opaque, &err));
    CHECK(tpr_opaque.header.pixel_format == pocketxp::pal::PixelFormat::ETC1);
    pocketxp::pal::TexPicaHeader hdr{};
    std::vector<pxp_pack::ParsedTexPage> pages;
    CHECK(pxp_pack::parse_tex_pica_payload(tpr_opaque.payload.data(), tpr_opaque.payload.size(), hdr, pages, &err));
    const auto dec_etc1 = pxp_pack::deswizzle_pica_8x8(
        tpr_opaque.payload.data() + pages[0].data_offset,
        pages[0].desc.page_w_pot, pages[0].desc.page_h_pot, hdr.pixel_format);
    const double etc1_psnr = compute_psnr_db(opaque_img.rgba.data(), dec_etc1.data(), w * h, true);
    CHECK(etc1_psnr >= 38.0);

    // ETC1A4 smooth-alpha selection & exact 4-bit alpha fidelity.
    pxp_pack::TexPackResult tpr_alpha;
    CHECK(pxp_pack::pack_texture_pica(alpha_img, pxp_pack::TexFormatOption::Etc1a4, tpr_alpha, &err));
    CHECK(tpr_alpha.header.pixel_format == pocketxp::pal::PixelFormat::ETC1A4);
    CHECK(pxp_pack::parse_tex_pica_payload(tpr_alpha.payload.data(), tpr_alpha.payload.size(), hdr, pages, &err));
    const auto dec_etc1a4 = pxp_pack::deswizzle_pica_8x8(
        tpr_alpha.payload.data() + pages[0].data_offset,
        pages[0].desc.page_w_pot, pages[0].desc.page_h_pot, hdr.pixel_format);
    const double etc1a4_psnr = compute_psnr_db(alpha_img.rgba.data(), dec_etc1a4.data(), w * h, false);
    CHECK(etc1a4_psnr >= 39.0);
    for (std::size_t i = 0; i < w * h; ++i) {
        CHECK(dec_etc1a4[i * 4 + 3] == alpha_img.rgba[i * 4 + 3]);
    }
    std::cout << "  ETC1 PSNR: " << std::fixed << std::setprecision(2) << etc1_psnr
              << " dB, ETC1A4 PSNR: " << etc1a4_psnr << " dB\n";
}

void test_etc1_fast_paths() {
    std::string err;

    // --- Uniform solid-color 4x4 blocks: exact RGB fidelity for RGB444 and
    // RGB555 palette values, including bright white, pure black, and mid-tones. ---
    struct Color3 {
        std::uint8_t r;
        std::uint8_t g;
        std::uint8_t b;
    };
    auto e4 = [](int q) { return static_cast<std::uint8_t>((q << 4) | q); };
    auto e5 = [](int q) { return static_cast<std::uint8_t>((q << 3) | (q >> 2)); };

    std::vector<Color3> palette;
    for (int q = 0; q < 16; ++q) {
        const std::uint8_t v = e4(q);
        palette.push_back({v, v, v});
    }
    for (int q = 0; q < 32; ++q) {
        const std::uint8_t v = e5(q);
        palette.push_back({v, v, v});
    }
    const Color3 exact_colors[] = {
        {204, 102, 51}, {0, 17, 34}, {0, 17, 51}, {0, 17, 68},
        {0, 17, 85}, {0, 17, 102}, {0, 17, 119}, {0, 17, 136},
        {0, 8, 16}, {0, 8, 24}, {0, 8, 33}, {0, 8, 41},
        {0, 8, 49}, {0, 8, 57}, {0, 8, 66}, {0, 8, 74},
    };
    for (const auto& c : exact_colors) {
        palette.push_back(c);
    }
    CHECK(palette.size() == 64);
    const std::uint32_t sw = 32;
    const std::uint32_t sh = 32;
    pxp_pack::RgbaImage solid_img{sw, sh, std::vector<std::uint8_t>(sw * sh * 4, 255)};
    for (std::uint32_t y = 0; y < sh; ++y) {
        for (std::uint32_t x = 0; x < sw; ++x) {
            const std::size_t bi =
                static_cast<std::size_t>(y / 4) * (sw / 4) + (x / 4);
            const auto& c = palette[bi];
            const std::size_t off = (static_cast<std::size_t>(y) * sw + x) * 4;
            solid_img.rgba[off + 0] = c.r;
            solid_img.rgba[off + 1] = c.g;
            solid_img.rgba[off + 2] = c.b;
        }
    }

    pxp_pack::TexPackResult solid_res;
    CHECK(pxp_pack::pack_texture_pica(
        solid_img, pxp_pack::TexFormatOption::Etc1a4, solid_res, &err));
    CHECK(solid_res.header.pixel_format == pocketxp::pal::PixelFormat::ETC1);
    pocketxp::pal::TexPicaHeader solid_hdr{};
    std::vector<pxp_pack::ParsedTexPage> solid_pages;
    CHECK(pxp_pack::parse_tex_pica_payload(
        solid_res.payload.data(), solid_res.payload.size(), solid_hdr, solid_pages, &err));
    CHECK(solid_pages.size() == 1);
    const auto solid_dec = pxp_pack::deswizzle_pica_8x8(
        solid_res.payload.data() + solid_pages[0].data_offset,
        solid_pages[0].desc.page_w_pot, solid_pages[0].desc.page_h_pot, solid_hdr.pixel_format);
    bool solid_exact = true;
    for (std::size_t i = 0; i < static_cast<std::size_t>(sw) * sh; ++i) {
        if (solid_dec[i * 4 + 0] != solid_img.rgba[i * 4 + 0] ||
            solid_dec[i * 4 + 1] != solid_img.rgba[i * 4 + 1] ||
            solid_dec[i * 4 + 2] != solid_img.rgba[i * 4 + 2]) {
            solid_exact = false;
        }
    }
    CHECK(solid_exact);
    const double solid_psnr =
        compute_psnr_db(solid_img.rgba.data(), solid_dec.data(), sw * sh, true);
    CHECK(solid_psnr >= 99.0);

    // Deterministic output across repeated runs.
    pxp_pack::TexPackResult solid_res2;
    CHECK(pxp_pack::pack_texture_pica(
        solid_img, pxp_pack::TexFormatOption::Etc1a4, solid_res2, &err));
    CHECK(solid_res2.payload == solid_res.payload);

    // Broad palette coverage: every uniform block should stay within 1 LSB per
    // channel, so overall PSNR stays above 48 dB for mixed RGB444/RGB555 triples.
    const std::uint32_t mw = 64;
    const std::uint32_t mh = 64;
    pxp_pack::RgbaImage mix_img{mw, mh, std::vector<std::uint8_t>(mw * mh * 4, 255)};
    for (std::uint32_t by = 0; by < mh / 4; ++by) {
        for (std::uint32_t bx = 0; bx < mw / 4; ++bx) {
            const std::uint32_t bi = by * (mw / 4) + bx;
            const bool use5 = (bi & 1u) != 0;
            const std::uint8_t r = use5 ? e5(static_cast<int>((bi * 5u) & 31u))
                                        : e4(static_cast<int>((bi * 7u) & 15u));
            const std::uint8_t g = use5 ? e5(static_cast<int>((bi * 11u + 3u) & 31u))
                                        : e4(static_cast<int>((bi * 3u + 5u) & 15u));
            const std::uint8_t b = use5 ? e5(static_cast<int>((bi * 17u + 7u) & 31u))
                                        : e4(static_cast<int>((bi * 13u + 9u) & 15u));
            for (std::uint32_t py = 0; py < 4; ++py) {
                for (std::uint32_t px = 0; px < 4; ++px) {
                    const std::size_t off =
                        (static_cast<std::size_t>(by * 4 + py) * mw + bx * 4 + px) * 4;
                    mix_img.rgba[off + 0] = r;
                    mix_img.rgba[off + 1] = g;
                    mix_img.rgba[off + 2] = b;
                    mix_img.rgba[off + 3] = 255;
                }
            }
        }
    }
    pxp_pack::TexPackResult mix_res;
    CHECK(pxp_pack::pack_texture_pica(
        mix_img, pxp_pack::TexFormatOption::Etc1a4, mix_res, &err));
    pocketxp::pal::TexPicaHeader mix_hdr{};
    std::vector<pxp_pack::ParsedTexPage> mix_pages;
    CHECK(pxp_pack::parse_tex_pica_payload(
        mix_res.payload.data(), mix_res.payload.size(), mix_hdr, mix_pages, &err));
    const auto mix_dec = pxp_pack::deswizzle_pica_8x8(
        mix_res.payload.data() + mix_pages[0].data_offset,
        mix_pages[0].desc.page_w_pot, mix_pages[0].desc.page_h_pot, mix_hdr.pixel_format);
    const double mix_psnr =
        compute_psnr_db(mix_img.rgba.data(), mix_dec.data(), mw * mh, true);
    CHECK(mix_psnr >= 48.0);

    // --- Fully transparent 4x4 block fast path (ETC1A4) ---
    const std::uint32_t tw = 16;
    const std::uint32_t th = 16;
    pxp_pack::RgbaImage trans_img{tw, th, std::vector<std::uint8_t>(tw * th * 4, 0)};
    for (std::uint32_t y = 0; y < th; ++y) {
        for (std::uint32_t x = 0; x < tw; ++x) {
            const std::size_t off = (static_cast<std::size_t>(y) * tw + x) * 4;
            if (x < 8 && y < 8) {
                // Four fully transparent 4x4 blocks. Block (0..3, 0..3) has zero
                // hidden RGB; the other three carry non-zero hidden RGB.
                if (x >= 4 || y >= 4) {
                    trans_img.rgba[off + 0] = static_cast<std::uint8_t>(x * 12 + 3);
                    trans_img.rgba[off + 1] = static_cast<std::uint8_t>(y * 9 + 1);
                    trans_img.rgba[off + 2] =
                        static_cast<std::uint8_t>(40 + ((x + y) & 3u) * 10);
                }
                trans_img.rgba[off + 3] = 0;
            } else {
                trans_img.rgba[off + 0] = static_cast<std::uint8_t>((x * 11) & 0xFF);
                trans_img.rgba[off + 1] = static_cast<std::uint8_t>((y * 13) & 0xFF);
                trans_img.rgba[off + 2] = static_cast<std::uint8_t>(((x + y) * 7) & 0xFF);
                trans_img.rgba[off + 3] = 255;
            }
        }
    }
    pxp_pack::TexPackResult trans_res;
    CHECK(pxp_pack::pack_texture_pica(
        trans_img, pxp_pack::TexFormatOption::Etc1a4, trans_res, &err));
    CHECK(trans_res.header.pixel_format == pocketxp::pal::PixelFormat::ETC1A4);
    pocketxp::pal::TexPicaHeader trans_hdr{};
    std::vector<pxp_pack::ParsedTexPage> trans_pages;
    CHECK(pxp_pack::parse_tex_pica_payload(
        trans_res.payload.data(), trans_res.payload.size(), trans_hdr, trans_pages, &err));
    CHECK(trans_pages.size() == 1);
    // The four blocks of the top-left 8x8 tile are the first four ETC1A4 blocks
    // in the swizzled stream; each must have an all-zero alpha word.
    for (std::size_t i = 0; i < 4; ++i) {
        const std::size_t blk_off = trans_pages[0].data_offset + i * 16;
        CHECK(pxp_pack::read_u64_le(trans_res.payload.data() + blk_off) == 0);
    }
    const auto trans_dec = pxp_pack::deswizzle_pica_8x8(
        trans_res.payload.data() + trans_pages[0].data_offset,
        trans_pages[0].desc.page_w_pot, trans_pages[0].desc.page_h_pot,
        trans_hdr.pixel_format);
    for (std::uint32_t y = 0; y < th; ++y) {
        for (std::uint32_t x = 0; x < tw; ++x) {
            const std::size_t off = (static_cast<std::size_t>(y) * tw + x) * 4;
            if (x < 8 && y < 8) {
                CHECK(trans_dec[off + 3] == 0);
                if (x < 4 && y < 4) {
                    // Zero hidden RGB yields a canonical solid black color block.
                    CHECK(trans_dec[off + 0] == 0);
                    CHECK(trans_dec[off + 1] == 0);
                    CHECK(trans_dec[off + 2] == 0);
                }
            } else {
                CHECK(trans_dec[off + 3] == 255);
            }
        }
    }

    std::cout << "  ETC1 fast paths: solid palette exact (RGB444+RGB555 greys/colors), "
              << "mixed solid PSNR: " << std::fixed << std::setprecision(2) << mix_psnr
              << " dB, transparent blocks alpha=0 OK\n";
}

void test_etc1_checkerboard_and_throughput() {
    std::string err;

    // Checkerboard benchmark: 16x16 alternating cells with smooth internal
    // gradients, exercised as opaque ETC1 and smooth-alpha ETC1A4.
    const std::uint32_t cw = 64;
    const std::uint32_t ch = 64;
    pxp_pack::RgbaImage cb{cw, ch, std::vector<std::uint8_t>(cw * ch * 4)};
    pxp_pack::RgbaImage cba{cw, ch, std::vector<std::uint8_t>(cw * ch * 4)};
    for (std::uint32_t y = 0; y < ch; ++y) {
        for (std::uint32_t x = 0; x < cw; ++x) {
            const bool odd = (((x / 16) + (y / 16)) & 1u) != 0;
            const int lx = static_cast<int>(x & 15u);
            const int ly = static_cast<int>(y & 15u);
            const std::uint8_t r = static_cast<std::uint8_t>((odd ? 64 : 160) + lx * 2);
            const std::uint8_t g = static_cast<std::uint8_t>((odd ? 140 : 40) + ly * 2);
            const std::uint8_t b = static_cast<std::uint8_t>(60 + (lx + ly) * 2);
            const std::size_t off = (static_cast<std::size_t>(y) * cw + x) * 4;
            cb.rgba[off + 0] = r;
            cb.rgba[off + 1] = g;
            cb.rgba[off + 2] = b;
            cb.rgba[off + 3] = 255;
            cba.rgba[off + 0] = r;
            cba.rgba[off + 1] = g;
            cba.rgba[off + 2] = b;
            cba.rgba[off + 3] = odd ? 136 : 255;  // multiples of 17 -> exact 4-bit alpha
        }
    }

    pxp_pack::TexPackResult cb_res;
    CHECK(pxp_pack::pack_texture_pica(cb, pxp_pack::TexFormatOption::Etc1a4, cb_res, &err));
    CHECK(cb_res.header.pixel_format == pocketxp::pal::PixelFormat::ETC1);
    pocketxp::pal::TexPicaHeader cb_hdr{};
    std::vector<pxp_pack::ParsedTexPage> cb_pages;
    CHECK(pxp_pack::parse_tex_pica_payload(
        cb_res.payload.data(), cb_res.payload.size(), cb_hdr, cb_pages, &err));
    const auto cb_dec = pxp_pack::deswizzle_pica_8x8(
        cb_res.payload.data() + cb_pages[0].data_offset,
        cb_pages[0].desc.page_w_pot, cb_pages[0].desc.page_h_pot, cb_hdr.pixel_format);
    const double cb_psnr = compute_psnr_db(cb.rgba.data(), cb_dec.data(), cw * ch, true);
    CHECK(cb_psnr >= 38.0);

    pxp_pack::TexPackResult cba_res;
    CHECK(pxp_pack::pack_texture_pica(cba, pxp_pack::TexFormatOption::Etc1a4, cba_res, &err));
    CHECK(cba_res.header.pixel_format == pocketxp::pal::PixelFormat::ETC1A4);
    pocketxp::pal::TexPicaHeader cba_hdr{};
    std::vector<pxp_pack::ParsedTexPage> cba_pages;
    CHECK(pxp_pack::parse_tex_pica_payload(
        cba_res.payload.data(), cba_res.payload.size(), cba_hdr, cba_pages, &err));
    const auto cba_dec = pxp_pack::deswizzle_pica_8x8(
        cba_res.payload.data() + cba_pages[0].data_offset,
        cba_pages[0].desc.page_w_pot, cba_pages[0].desc.page_h_pot, cba_hdr.pixel_format);
    const double cba_psnr = compute_psnr_db(cba.rgba.data(), cba_dec.data(), cw * ch, false);
    CHECK(cba_psnr >= 39.0);
    bool alpha_exact = true;
    for (std::size_t i = 0; i < static_cast<std::size_t>(cw) * ch; ++i) {
        if (cba_dec[i * 4 + 3] != cba.rgba[i * 4 + 3]) {
            alpha_exact = false;
        }
    }
    CHECK(alpha_exact);

    // Throughput benchmark: synthetic 512x512 sprite sheet with 65% fully
    // transparent 4x4 blocks.
    const std::uint32_t bw = 512;
    const std::uint32_t bh = 512;
    const std::uint32_t blocks_x = bw / 4;
    const std::uint32_t blocks_y = bh / 4;
    const std::uint32_t total_blocks = blocks_x * blocks_y;
    std::vector<std::uint8_t> rgba(static_cast<std::size_t>(bw) * bh * 4, 0);
    std::uint32_t transparent_blocks = 0;
    for (std::uint32_t by = 0; by < blocks_y; ++by) {
        for (std::uint32_t bx = 0; bx < blocks_x; ++bx) {
            const std::uint32_t bi = by * blocks_x + bx;
            const bool transparent = (bi % 20u) < 13u;  // 13/20 = 65%
            if (transparent) {
                ++transparent_blocks;
                continue;
            }
            for (std::uint32_t py = 0; py < 4; ++py) {
                for (std::uint32_t px = 0; px < 4; ++px) {
                    const std::uint32_t x = bx * 4 + px;
                    const std::uint32_t y = by * 4 + py;
                    const std::size_t off = (static_cast<std::size_t>(y) * bw + x) * 4;
                    rgba[off + 0] = static_cast<std::uint8_t>((x * 3 + y) & 0xFFu);
                    rgba[off + 1] = static_cast<std::uint8_t>((y * 2 + x * 5) & 0xFFu);
                    rgba[off + 2] = static_cast<std::uint8_t>(((x ^ y) * 3) & 0xFFu);
                    rgba[off + 3] = 255;
                }
            }
        }
    }
    const std::uint64_t transparent_pct =
        static_cast<std::uint64_t>(transparent_blocks) * 100u / total_blocks;
    CHECK(transparent_pct >= 64u && transparent_pct <= 66u);

    pxp_pack::RgbaImage sheet{bw, bh, std::move(rgba)};
    pxp_pack::TexPackResult sheet_res;
    CHECK(pxp_pack::pack_texture_pica(
        sheet, pxp_pack::TexFormatOption::Etc1a4, sheet_res, &err));
    CHECK(sheet_res.header.pixel_format == pocketxp::pal::PixelFormat::ETC1A4);
    const int kIters = 3;
    double total_s = 0.0;
    for (int i = 0; i < kIters; ++i) {
        const auto t0 = std::chrono::steady_clock::now();
        CHECK(pxp_pack::pack_texture_pica(
            sheet, pxp_pack::TexFormatOption::Etc1a4, sheet_res, &err));
        const auto t1 = std::chrono::steady_clock::now();
        total_s += std::chrono::duration<double>(t1 - t0).count();
    }
    const double avg_s = total_s / kIters;
    const double blocks_per_sec = avg_s > 0.0 ? total_blocks / avg_s : 0.0;
    const double mb_per_sec =
        avg_s > 0.0
            ? (static_cast<double>(bw) * bh * 4.0 / (1024.0 * 1024.0)) / avg_s
            : 0.0;
    CHECK(blocks_per_sec > 0.0);
    CHECK(mb_per_sec > 0.0);

    std::cout << "  checkerboard PSNR: ETC1 " << std::fixed << std::setprecision(2)
              << cb_psnr << " dB, ETC1A4 " << cba_psnr << " dB\n";
    std::cout << "  ETC1A4 throughput (512x512, 65% transparent, " << total_blocks
              << " blocks): " << std::setprecision(1) << blocks_per_sec << " blocks/s ("
              << mb_per_sec << " MB/s input, " << avg_s * 1000.0 << " ms)\n";
}

void test_ruby18_patcher() {
    const std::string src =
        "if File.exists?('a.txt') && Dir.exists?('d')\n"
        "  msg = \"File.exists? literal must stay untouched\"\n"
        "  # Dir.exists? comment must stay untouched\n"
        "  case val\n"
        "  when 1: foo\n"
        "  when flag ? 2 : 3\n"
        "    bar\n"
        "  when :sym\n"
        "    baz\n"
        "  end\n"
        "end\n";
    const auto res = pxp_pack::rewrite_ruby18_source(src);
    CHECK(res.rewrite_count == 3);
    CHECK(res.source.find("if File.exist?('a.txt') && Dir.exist?('d')") != std::string::npos);
    CHECK(res.source.find("\"File.exists? literal must stay untouched\"") != std::string::npos);
    CHECK(res.source.find("# Dir.exists? comment must stay untouched") != std::string::npos);
    CHECK(res.source.find("when 1 then foo") != std::string::npos);
    CHECK(res.source.find("when flag ? 2 : 3") != std::string::npos);
    CHECK(res.source.find("when :sym") != std::string::npos);
}

void test_full_pipeline_and_determinism(const fs::path& tmp_root) {
    const fs::path proj = tmp_root / "project";
    fs::remove_all(tmp_root);
    fs::create_directories(proj);

    // 1. Normal 64x64 sprite with binary 1-bit alpha -> auto selects RGBA5551.
    std::vector<std::uint8_t> sprite(64 * 64 * 4, 0);
    for (std::uint32_t y = 0; y < 64; ++y) {
        for (std::uint32_t x = 0; x < 64; ++x) {
            const std::size_t off = (static_cast<std::size_t>(y) * 64 + x) * 4;
            const bool inside = (x >= 8 && x < 56 && y >= 8 && y < 56);
            sprite[off + 0] = static_cast<std::uint8_t>((x * 4) & 0xFF);
            sprite[off + 1] = static_cast<std::uint8_t>((y * 4) & 0xFF);
            sprite[off + 2] = 180;
            sprite[off + 3] = inside ? 255 : 0;
        }
    }
    CHECK(write_png_rgba(proj / "Graphics" / "Characters" / "Hero.png", 64, 64, sprite));

    // 2. Smooth-alpha 64x64 UI image -> auto selects RGBA4444.
    std::vector<std::uint8_t> ui(64 * 64 * 4, 0);
    for (std::uint32_t y = 0; y < 64; ++y) {
        for (std::uint32_t x = 0; x < 64; ++x) {
            const std::size_t off = (static_cast<std::size_t>(y) * 64 + x) * 4;
            ui[off + 0] = 240;
            ui[off + 1] = 128;
            ui[off + 2] = 64;
            ui[off + 3] = static_cast<std::uint8_t>(x * 4);
        }
    }
    CHECK(write_png_rgba(proj / "Graphics" / "Pictures" / "Glow.png", 64, 64, ui));

    // 3. Wide horizontal animation strip (3072x128) -> 3x1 pages.
    std::vector<std::uint8_t> wide(3072 * 128 * 4, 255);
    for (std::uint32_t y = 0; y < 128; ++y) {
        for (std::uint32_t x = 0; x < 3072; ++x) {
            const std::size_t off = (static_cast<std::size_t>(y) * 3072 + x) * 4;
            wide[off + 0] = static_cast<std::uint8_t>((x / 1024) * 80 + 40);
            wide[off + 1] = static_cast<std::uint8_t>((y * 2) & 0xFF);
            wide[off + 2] = static_cast<std::uint8_t>((x / 4) & 0xFF);
            wide[off + 3] = 255;
        }
    }
    CHECK(write_png_rgba(proj / "Graphics" / "Animations" / "WideStrip.png", 3072, 128, wide));

    // 4. Tall tileset (256x2560) -> 1x3 pages (1024, 1024, 512 tall).
    std::vector<std::uint8_t> tall(256 * 2560 * 4, 255);
    for (std::uint32_t y = 0; y < 2560; ++y) {
        for (std::uint32_t x = 0; x < 256; ++x) {
            const std::size_t off = (static_cast<std::size_t>(y) * 256 + x) * 4;
            tall[off + 0] = static_cast<std::uint8_t>(x);
            tall[off + 1] = static_cast<std::uint8_t>((y / 1024) * 90 + 30);
            tall[off + 2] = static_cast<std::uint8_t>((y / 4) & 0xFF);
            tall[off + 3] = 255;
        }
    }
    CHECK(write_png_rgba(proj / "Graphics" / "Tilesets" / "TallSet.png", 256, 2560, tall));

    // 5. Synthetic BMP & GIF89a.
    write_binary_file(proj / "Graphics" / "Icons" / "Badge.bmp", make_synthetic_bmp_24(32, 32));
    write_binary_file(proj / "Graphics" / "Icons" / "Mini.gif", make_synthetic_gif89a());

    // 6. Synthetic 440 Hz stereo WAV with `smpl` loop points.
    std::vector<std::int16_t> orig_pcm;
    const std::uint32_t sample_rate = 22050;
    const std::uint32_t total_frames = 22050;
    const std::uint32_t loop_start = 2205;
    const std::uint32_t loop_end_inc = 19844;
    const auto wav = make_sine_wav_stereo(sample_rate, total_frames, loop_start, loop_end_inc, orig_pcm);
    write_binary_file(proj / "Audio" / "BGM" / "Theme.wav", wav);

    // 7. Synthetic .rxdata, mkxp.json, and Ruby 1.8 script.
    std::vector<std::uint8_t> rxdata(2048);
    for (std::size_t i = 0; i < rxdata.size(); ++i) {
        rxdata[i] = static_cast<std::uint8_t>((i / 8) % 16 + 'A');
    }
    write_binary_file(proj / "Data" / "Map001.rxdata", rxdata);
    write_text_file(proj / "mkxp.json",
                    "// synthetic config\n"
                    "{\n  \"defScreenW\": 640,\n  \"defScreenH\": 480,\n  \"rgssVersion\": 1\n}\n");
    write_text_file(proj / "Scripts" / "compat.rb",
                    "def check_f(p)\n  File.exists?(p)\nend\n");

    // 8. Desktop junk files that MUST be excluded.
    write_binary_file(proj / "Game.exe", {0x4D, 0x5A, 0x90, 0x00});
    write_binary_file(proj / "RGSS104E.dll", {0x4D, 0x5A, 0x01, 0x02});
    write_text_file(proj / "shortcut.lnk", "junk");
    write_text_file(proj / "debug.pdb", "junk");
    write_text_file(proj / "manual.pdf", "junk");
    write_text_file(proj / "doc.mhtml", "junk");
    write_text_file(proj / "cache.pyc", "junk");
    write_text_file(proj / "libfoo.so", "junk");

    const fs::path out_t4 = tmp_root / "out_t4.pxp";
    const fs::path out_t1 = tmp_root / "out_t1.pxp";
    const fs::path report_json = tmp_root / "report.json";

    pxp_pack::PackOptions opts;
    opts.input_path = proj.string();
    opts.output_path = out_t4.string();
    opts.threads = 4;
    opts.tex_format = pxp_pack::TexFormatOption::Auto;
    opts.audio_mode = pxp_pack::AudioModeOption::Adpcm;
    opts.compress_raw = pxp_pack::CompressionType::Lz4;
    opts.rewrite_ruby18 = true;
    opts.report_json_path = report_json.string();

    pxp_pack::PackStats stats4{};
    std::string err;
    CHECK(pxp_pack::pack_to_pxp(opts, stats4, &err));
    if (!err.empty()) std::cerr << "pack error: " << err << "\n";
    CHECK(stats4.files_skipped_junk == 8);
    CHECK(stats4.files_packed == 10);
    CHECK(stats4.tex_count == 6);
    CHECK(stats4.tex_paginated_count == 2);
    CHECK(stats4.tex_pages_total == 10);  // 1+1+3+3+1+1
    CHECK(stats4.aud_adpcm_count == 1);
    CHECK(stats4.script_patch_count == 1);
    CHECK(stats4.raw_compressed_count >= 1);
    CHECK(fs::exists(report_json));

    // Determinism across threads (4 vs 1).
    opts.output_path = out_t1.string();
    opts.threads = 1;
    opts.report_json_path.clear();
    pxp_pack::PackStats stats1{};
    CHECK(pxp_pack::pack_to_pxp(opts, stats1, &err));
    const auto bytes_t4 = read_binary_file(out_t4);
    const auto bytes_t1 = read_binary_file(out_t1);
    CHECK(bytes_t4 == bytes_t1);

    // Inspect binary header, index ordering, 64-byte alignment, and junk exclusion.
    pxp_pack::PxpHeaderInfo hdr{};
    std::vector<pxp_pack::PxpIndexEntryInfo> entries;
    CHECK(pxp_pack::read_pxp_directory(out_t4.string(), hdr, entries, &err));
    CHECK(hdr.version_major == 1 && hdr.version_minor == 0);
    CHECK((hdr.flags & pxp_pack::kPxpFlagHasScriptPatches) != 0);
    CHECK(hdr.entry_count == 10);

    std::unordered_map<std::string, pxp_pack::PxpIndexEntryInfo> by_path;
    for (std::size_t i = 0; i < entries.size(); ++i) {
        const auto& e = entries[i];
        CHECK(e.path_hash == pxp_pack::fnv1a_64(e.logical_path));
        CHECK((e.data_offset % pxp_pack::kPxpPayloadAlign) == 0);
        if (i > 0) {
            CHECK(entries[i - 1].path_hash < e.path_hash ||
                  (entries[i - 1].path_hash == e.path_hash &&
                   entries[i - 1].logical_path < e.logical_path));
        }
        CHECK(e.logical_path.find(".dll") == std::string::npos);
        CHECK(e.logical_path.find(".exe") == std::string::npos);
        by_path[e.logical_path] = e;
    }

    // Verify auto format selection.
    auto check_tex = [&](const std::string& key,
                         std::uint16_t exp_w,
                         std::uint16_t exp_h,
                         std::uint16_t exp_cols,
                         std::uint16_t exp_rows,
                         pocketxp::pal::PixelFormat exp_fmt,
                         std::vector<pxp_pack::ParsedTexPage>& out_pages,
                         std::vector<std::uint8_t>& out_payload) {
        CHECK(by_path.count(key) == 1);
        const auto& e = by_path[key];
        CHECK(e.asset_type == pxp_pack::AssetType::TexPica);
        CHECK(pxp_pack::read_pxp_entry_payload(out_t4.string(), e, out_payload, &err));
        pocketxp::pal::TexPicaHeader th{};
        CHECK(pxp_pack::parse_tex_pica_payload(out_payload.data(), out_payload.size(), th, out_pages, &err));
        CHECK(th.orig_width == exp_w && th.orig_height == exp_h);
        CHECK(th.page_cols == exp_cols && th.page_rows == exp_rows);
        CHECK(th.page_count == exp_cols * exp_rows);
        CHECK(th.page_stride_x == 1024 && th.page_stride_y == 1024);
        CHECK(th.pixel_format == exp_fmt);
        CHECK((th.flags & pxp_pack::kTexFlagRowOrderTopToBottom) != 0);
    };

    std::vector<pxp_pack::ParsedTexPage> pages;
    std::vector<std::uint8_t> payload;

    check_tex("graphics/characters/hero", 64, 64, 1, 1,
              pocketxp::pal::PixelFormat::RGBA5551, pages, payload);
    CHECK(pages[0].desc.page_w_pot == 64 && pages[0].desc.page_h_pot == 64);
    const auto hero_dec = pxp_pack::deswizzle_pica_8x8(
        payload.data() + pages[0].data_offset, 64, 64, pocketxp::pal::PixelFormat::RGBA5551);
    CHECK(hero_dec[3] == 0);
    CHECK(hero_dec[(32 * 64 + 32) * 4 + 3] == 255);

    check_tex("graphics/pictures/glow", 64, 64, 1, 1,
              pocketxp::pal::PixelFormat::RGBA4444, pages, payload);

    check_tex("graphics/animations/widestrip", 3072, 128, 3, 1,
              pocketxp::pal::PixelFormat::RGBA5551, pages, payload);
    for (int c = 0; c < 3; ++c) {
        CHECK(pages[c].desc.page_w_pot == 1024 && pages[c].desc.page_h_pot == 128);
        CHECK(pages[c].desc.logical_w == 1024 && pages[c].desc.logical_h == 128);
        const auto pdec = pxp_pack::deswizzle_pica_8x8(
            payload.data() + pages[c].data_offset, 1024, 128, pocketxp::pal::PixelFormat::RGBA5551);
        const std::uint8_t expected_r = static_cast<std::uint8_t>(c * 80 + 40);
        CHECK(std::abs(static_cast<int>(pdec[0]) - static_cast<int>(expected_r)) <= 8);
    }

    check_tex("graphics/tilesets/tallset", 256, 2560, 1, 3,
              pocketxp::pal::PixelFormat::RGBA5551, pages, payload);
    CHECK(pages[0].desc.page_w_pot == 256 && pages[0].desc.page_h_pot == 1024);
    CHECK(pages[1].desc.page_w_pot == 256 && pages[1].desc.page_h_pot == 1024);
    CHECK(pages[2].desc.page_w_pot == 256 && pages[2].desc.page_h_pot == 512);
    CHECK(pages[2].desc.logical_h == 512);

    check_tex("graphics/icons/badge", 32, 32, 1, 1,
              pocketxp::pal::PixelFormat::RGBA5551, pages, payload);
    check_tex("graphics/icons/mini", 4, 4, 1, 1,
              pocketxp::pal::PixelFormat::RGBA5551, pages, payload);
    CHECK(pages[0].desc.page_w_pot == 8 && pages[0].desc.page_h_pot == 8);
    const auto mini_dec = pxp_pack::deswizzle_pica_8x8(
        payload.data() + pages[0].data_offset, 8, 8, pocketxp::pal::PixelFormat::RGBA5551);
    CHECK(mini_dec[3] == 0);        // transparent (0,0)
    CHECK(mini_dec[4 + 0] == 255);  // red (1,0)
    CHECK(mini_dec[4 + 3] == 255);

    // Verify AUD_ADPCM round-trip via pocketxp::audio::AdpcmBlockStreamer!
    CHECK(by_path.count("audio/bgm/theme") == 1);
    const auto& aud_e = by_path["audio/bgm/theme"];
    CHECK(aud_e.asset_type == pxp_pack::AssetType::AudAdpcm);
    CHECK((aud_e.asset_flags & pxp_pack::kAssetFlagAudHasLoop) != 0);
    CHECK((aud_e.asset_flags & pxp_pack::kAssetFlagAudStereo) != 0);
    std::vector<std::uint8_t> aud_payload;
    CHECK(pxp_pack::read_pxp_entry_payload(out_t4.string(), aud_e, aud_payload, &err));

    pocketxp::audio::AdpcmBlockStreamer streamer;
    CHECK(streamer.open_memory(aud_payload.data(), aud_payload.size()));
    CHECK(streamer.header().sample_rate == sample_rate);
    CHECK(streamer.header().channels == 2);
    CHECK(streamer.header().total_samples == total_frames);
    CHECK(streamer.header().loop_start == loop_start);
    CHECK(streamer.header().loop_length == (loop_end_inc - loop_start + 1));

    std::vector<std::int16_t> dec_pcm(static_cast<std::size_t>(total_frames) * 2, 0);
    const std::size_t got = streamer.read_pcm16(dec_pcm.data(), total_frames, false);
    CHECK(got == total_frames);
    const double snr_db = compute_snr_db(orig_pcm, dec_pcm);
    CHECK(snr_db > 25.0);
    std::cout << "  AUD_ADPCM 440Hz/660Hz stereo round-trip SNR: "
              << std::fixed << std::setprecision(2) << snr_db << " dB\n";

    // Also test loop wrap stays smooth (decodes cleanly past loop end).
    streamer.reset();
    std::vector<std::int16_t> loop_pcm(static_cast<std::size_t>(loop_end_inc + 256) * 2, 0);
    const std::size_t got_loop = streamer.read_pcm16(loop_pcm.data(), loop_end_inc + 256, true);
    CHECK(got_loop == loop_end_inc + 256);
    CHECK(streamer.tell_sample() == loop_start + 255);

    // Verify compressed .rxdata round-trip.
    CHECK(by_path.count("data/map001.rxdata") == 1);
    const auto& rx_e = by_path["data/map001.rxdata"];
    CHECK(rx_e.compression == pxp_pack::CompressionType::Lz4);
    CHECK(rx_e.stored_size < rx_e.uncompressed_size);
    std::vector<std::uint8_t> rx_dec;
    CHECK(pxp_pack::read_pxp_entry_payload(out_t4.string(), rx_e, rx_dec, &err));
    CHECK(rx_dec == rxdata);

    // Verify Ruby 1.8 SCRIPT_PATCH entry.
    CHECK(by_path.count("scripts/compat.rb") == 1);
    const auto& rb_e = by_path["scripts/compat.rb"];
    CHECK(rb_e.asset_type == pxp_pack::AssetType::ScriptPatch);
    std::vector<std::uint8_t> rb_dec;
    CHECK(pxp_pack::read_pxp_entry_payload(out_t4.string(), rb_e, rb_dec, &err));
    const std::string rb_text(rb_dec.begin(), rb_dec.end());
    CHECK(rb_text.find("File.exist?(p)") != std::string::npos);

    // Verify CLI executable directly with --threads 4.
#ifdef PXP_PACK_BIN_PATH
    const fs::path out_cli = tmp_root / "out_cli.pxp";
    const std::string cmd = std::string("\"") + PXP_PACK_BIN_PATH + "\" \"" +
                            proj.string() + "\" -o \"" + out_cli.string() +
                            "\" --threads 4 --tex-format auto --audio-mode adpcm"
                            " --compress-raw lz4 --rewrite-ruby18"
#ifdef _WIN32
                            " > NUL";
#else
                            " > /dev/null";
#endif
    CHECK(std::system(cmd.c_str()) == 0);
    CHECK(read_binary_file(out_cli) == bytes_t4);
#endif
}

void test_rgssad_inputs(const fs::path& tmp_root) {
    const std::vector<std::pair<std::string, std::vector<std::uint8_t>>> files = {
        {"Data\\Actors.rxdata", {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11}},
        {"Graphics\\Titles\\Title.bmp", make_synthetic_bmp_24(16, 16)},
        {"junk.dll", {0x4D, 0x5A, 0x00, 0x00}},
    };

    for (int ver : {1, 3}) {
        const fs::path arc_path = tmp_root / (ver == 1 ? "test_v1.rgssad" : "test_v3.rgssad");
        const fs::path pxp_path = tmp_root / (ver == 1 ? "from_v1.pxp" : "from_v3.pxp");
        write_binary_file(arc_path,
                          ver == 1 ? build_synthetic_rgssad_v1(files)
                                   : build_synthetic_rgssad_v3(files));

        pxp_pack::PackOptions opts;
        opts.input_path = arc_path.string();
        opts.output_path = pxp_path.string();
        opts.threads = 2;
        pxp_pack::PackStats stats{};
        std::string err;
        CHECK(pxp_pack::pack_to_pxp(opts, stats, &err));
        CHECK(stats.files_packed == 2);
        CHECK(stats.files_skipped_junk == 1);

        pxp_pack::PxpHeaderInfo hdr{};
        std::vector<pxp_pack::PxpIndexEntryInfo> entries;
        CHECK(pxp_pack::read_pxp_directory(pxp_path.string(), hdr, entries, &err));
        CHECK(entries.size() == 2);
        std::vector<std::uint8_t> actors;
        const auto it = std::find_if(entries.begin(), entries.end(), [](const auto& e) {
            return e.logical_path == "data/actors.rxdata";
        });
        CHECK(it != entries.end());
        if (it != entries.end()) {
            CHECK(pxp_pack::read_pxp_entry_payload(pxp_path.string(), *it, actors, &err));
            CHECK(actors == files[0].second);
        }
    }
}

void test_tex_lz4_compression(const fs::path& tmp_root) {
    const fs::path proj = tmp_root / "proj_tex_lz4";
    fs::remove_all(proj);
    fs::create_directories(proj);

    // Large pixel-art style sprite with transparent margins and flat color blocks
    // (TEX_PICA payload compresses heavily with LZ4).
    const std::uint32_t w = 512;
    const std::uint32_t h = 512;
    std::vector<std::uint8_t> sprite(static_cast<std::size_t>(w) * h * 4, 0);
    for (std::uint32_t y = 0; y < h; ++y) {
        for (std::uint32_t x = 0; x < w; ++x) {
            const std::size_t off = (static_cast<std::size_t>(y) * w + x) * 4;
            const bool inside = (x >= 64 && x < 448 && y >= 64 && y < 448);
            if (inside) {
                const std::uint32_t bx = x / 32;
                const std::uint32_t by = y / 32;
                sprite[off + 0] = ((bx + by) & 1) ? 0xE0 : 0x20;
                sprite[off + 1] = 0x80;
                sprite[off + 2] = ((bx ^ by) & 1) ? 0xFF : 0x00;
                sprite[off + 3] = 255;
            }
        }
    }
    CHECK(write_png_rgba(proj / "Graphics" / "Tilesets" / "Big.png", w, h, sprite));

    // High-entropy noise texture (forced RGBA8888) -> TEX_PICA must fall back to NONE.
    const std::uint32_t nw = 128;
    const std::uint32_t nh = 128;
    std::vector<std::uint8_t> noise(static_cast<std::size_t>(nw) * nh * 4);
    std::uint32_t rng = 0x9E3779B9u;
    auto next_byte = [&]() {
        rng ^= rng << 13;
        rng ^= rng >> 17;
        rng ^= rng << 5;
        return static_cast<std::uint8_t>(rng & 0xFFu);
    };
    for (auto& b : noise) {
        b = next_byte();
    }
    CHECK(write_png_rgba(proj / "Graphics" / "Tilesets" / "Noise.png", nw, nh, noise));

    // Defaults: compress-tex is LZ4, audio-mode is hybrid, max rate 0.
    pxp_pack::PackOptions defaults;
    CHECK(defaults.compress_tex == pxp_pack::CompressionType::Lz4);
    CHECK(defaults.audio_mode == pxp_pack::AudioModeOption::Hybrid);
    CHECK(defaults.audio_max_rate == 0);

    const fs::path out_lz4 = tmp_root / "tex_lz4.pxp";
    const fs::path report = tmp_root / "tex_lz4_report.json";
    pxp_pack::PackOptions opts;
    opts.input_path = proj.string();
    opts.output_path = out_lz4.string();
    opts.threads = 2;
    opts.tex_format = pxp_pack::TexFormatOption::Rgba8888;
    opts.report_json_path = report.string();

    pxp_pack::PackStats stats{};
    std::string err;
    CHECK(pxp_pack::pack_to_pxp(opts, stats, &err));
    if (!err.empty()) std::cerr << "tex lz4 pack error: " << err << "\n";
    CHECK(stats.tex_count == 2);
    CHECK(stats.tex_compressed_count == 1);
    CHECK(stats.tex_uncompressed_bytes > 0);
    CHECK(stats.tex_output_bytes < stats.tex_uncompressed_bytes);
    // Pixel-art sprite should compress at least 2x despite the noise texture in the mix.
    CHECK(stats.tex_output_bytes * 2 < stats.tex_uncompressed_bytes);

    pxp_pack::PxpHeaderInfo hdr{};
    std::vector<pxp_pack::PxpIndexEntryInfo> entries;
    CHECK(pxp_pack::read_pxp_directory(out_lz4.string(), hdr, entries, &err));
    CHECK(entries.size() == 2);

    const fs::path big_png = proj / "Graphics" / "Tilesets" / "Big.png";
    auto big_file = read_binary_file(big_png);
    pxp_pack::RgbaImage big_img;
    CHECK(pxp_pack::decode_image_memory(big_file.data(), big_file.size(), ".png", big_img, &err));
    pxp_pack::TexPackResult expected_tpr;
    CHECK(pxp_pack::pack_texture_pica(big_img, pxp_pack::TexFormatOption::Rgba8888, expected_tpr, &err));

    bool found_big = false;
    bool found_noise = false;
    for (const auto& e : entries) {
        if (e.logical_path == "graphics/tilesets/big") {
            found_big = true;
            CHECK(e.asset_type == pxp_pack::AssetType::TexPica);
            CHECK(e.compression == pxp_pack::CompressionType::Lz4);
            CHECK(e.uncompressed_size == expected_tpr.payload.size());
            CHECK(e.stored_size < e.uncompressed_size);

            // Raw stored payload must LZ4-decompress to the exact TEX_PICA payload.
            auto archive = read_binary_file(out_lz4);
            CHECK(e.data_offset + e.stored_size <= archive.size());
            std::vector<std::uint8_t> decoded;
            CHECK(pxp_pack::lz4_decompress_block(
                archive.data() + e.data_offset, e.stored_size, e.uncompressed_size, decoded, &err));
            CHECK(decoded == expected_tpr.payload);
            const double ratio =
                static_cast<double>(e.uncompressed_size) / static_cast<double>(e.stored_size);
            CHECK(ratio > 2.0);
            std::cout << "  TEX_PICA LZ4 ratio (512x512 sprite): " << std::fixed
                      << std::setprecision(2) << ratio << "x\n";

            std::vector<std::uint8_t> via_reader;
            CHECK(pxp_pack::read_pxp_entry_payload(out_lz4.string(), e, via_reader, &err));
            CHECK(via_reader == expected_tpr.payload);
        } else if (e.logical_path == "graphics/tilesets/noise") {
            found_noise = true;
            CHECK(e.asset_type == pxp_pack::AssetType::TexPica);
            CHECK(e.compression == pxp_pack::CompressionType::None);
            CHECK(e.stored_size == e.uncompressed_size);
        }
    }
    CHECK(found_big);
    CHECK(found_noise);

    const auto report_bytes = read_binary_file(report);
    const std::string report_text(report_bytes.begin(), report_bytes.end());
    CHECK(report_text.find("\"compress_tex\": \"lz4\"") != std::string::npos);
    CHECK(report_text.find("\"tex_output_bytes\": " + std::to_string(stats.tex_output_bytes)) !=
          std::string::npos);
    CHECK(report_text.find("\"tex_uncompressed_bytes\": " +
                           std::to_string(stats.tex_uncompressed_bytes)) != std::string::npos);
    CHECK(report_text.find("\"tex_compressed_count\": 1") != std::string::npos);
    CHECK(report_text.find("\"aud_output_bytes\": ") != std::string::npos);
    CHECK(report_text.find("\"raw_output_bytes\": ") != std::string::npos);
    CHECK(report_text.find("\"fat32_limit_exceeded\": false") != std::string::npos);

    // --compress-tex none keeps every TEX_PICA payload uncompressed.
    const fs::path out_none = tmp_root / "tex_none.pxp";
    opts.output_path = out_none.string();
    opts.compress_tex = pxp_pack::CompressionType::None;
    opts.report_json_path.clear();
    pxp_pack::PackStats stats_none{};
    CHECK(pxp_pack::pack_to_pxp(opts, stats_none, &err));
    CHECK(stats_none.tex_compressed_count == 0);
    CHECK(stats_none.tex_output_bytes == stats_none.tex_uncompressed_bytes);
    CHECK(stats_none.output_bytes > stats.output_bytes);
    CHECK(pxp_pack::read_pxp_directory(out_none.string(), hdr, entries, &err));
    for (const auto& e : entries) {
        CHECK(e.asset_type == pxp_pack::AssetType::TexPica);
        CHECK(e.compression == pxp_pack::CompressionType::None);
        CHECK(e.stored_size == e.uncompressed_size);
    }
}

void test_audio_hybrid_and_downsample(const fs::path& tmp_root) {
    const fs::path proj = tmp_root / "proj_audio_hybrid";
    fs::remove_all(proj);
    fs::create_directories(proj);

    // Short SE WAV under audio/se/ (44100 Hz stereo) -> AUD_ADPCM.
    std::vector<std::int16_t> se_pcm;
    const auto se_wav = make_sine_wav_stereo(44100, 4410, 441, 4409, se_pcm);
    write_binary_file(proj / "audio" / "se" / "Blip.wav", se_wav);

    // Short BGM WAV -> AUD_ADPCM (only OGG music is preserved raw).
    std::vector<std::int16_t> bgm_wav_pcm;
    const auto bgm_wav = make_sine_wav_stereo(22050, 2205, 0, 2204, bgm_wav_pcm);
    write_binary_file(proj / "audio" / "bgm" / "Short.wav", bgm_wav);

    // Long OGG music placeholders under audio/bgm/ and audio/bgs/ -> RAW verbatim.
    std::vector<std::uint8_t> bgm_ogg(70000);
    for (std::size_t i = 0; i < bgm_ogg.size(); ++i) {
        bgm_ogg[i] = static_cast<std::uint8_t>((i * 37u + 11u) & 0xFFu);
    }
    std::memcpy(bgm_ogg.data(), "OggS", 4);
    write_binary_file(proj / "audio" / "bgm" / "Theme.ogg", bgm_ogg);
    std::vector<std::uint8_t> bgs_ogg(9000);
    for (std::size_t i = 0; i < bgs_ogg.size(); ++i) {
        bgs_ogg[i] = static_cast<std::uint8_t>((i * 13u + 7u) & 0xFFu);
    }
    std::memcpy(bgs_ogg.data(), "OggS", 4);
    write_binary_file(proj / "audio" / "bgs" / "Rain.ogg", bgs_ogg);

    const fs::path out = tmp_root / "audio_hybrid.pxp";
    const fs::path report = tmp_root / "audio_hybrid_report.json";
    pxp_pack::PackOptions opts;
    opts.input_path = proj.string();
    opts.output_path = out.string();
    opts.threads = 2;
    opts.audio_mode = pxp_pack::AudioModeOption::Hybrid;
    opts.report_json_path = report.string();

    pxp_pack::PackStats stats{};
    std::string err;
    CHECK(pxp_pack::pack_to_pxp(opts, stats, &err));
    if (!err.empty()) std::cerr << "audio hybrid pack error: " << err << "\n";
    CHECK(stats.aud_adpcm_count == 2);
    CHECK(stats.aud_output_bytes > 0);
    CHECK(stats.raw_output_bytes >= bgm_ogg.size() + bgs_ogg.size());

    pxp_pack::PxpHeaderInfo hdr{};
    std::vector<pxp_pack::PxpIndexEntryInfo> entries;
    CHECK(pxp_pack::read_pxp_directory(out.string(), hdr, entries, &err));
    CHECK(entries.size() == 4);

    std::uint64_t expected_aud_bytes = 0;
    for (const auto& e : entries) {
        if (e.logical_path == "audio/se/blip") {
            CHECK(e.asset_type == pxp_pack::AssetType::AudAdpcm);
            expected_aud_bytes += e.stored_size;
        } else if (e.logical_path == "audio/bgm/short") {
            CHECK(e.asset_type == pxp_pack::AssetType::AudAdpcm);
            expected_aud_bytes += e.stored_size;
        } else if (e.logical_path == "audio/bgm/theme.ogg") {
            CHECK(e.asset_type == pxp_pack::AssetType::Raw);
            CHECK(e.compression == pxp_pack::CompressionType::None);
            CHECK(e.stored_size == bgm_ogg.size());
            std::vector<std::uint8_t> payload;
            CHECK(pxp_pack::read_pxp_entry_payload(out.string(), e, payload, &err));
            CHECK(payload == bgm_ogg);
        } else if (e.logical_path == "audio/bgs/rain.ogg") {
            CHECK(e.asset_type == pxp_pack::AssetType::Raw);
            CHECK(e.compression == pxp_pack::CompressionType::None);
            std::vector<std::uint8_t> payload;
            CHECK(pxp_pack::read_pxp_entry_payload(out.string(), e, payload, &err));
            CHECK(payload == bgs_ogg);
        } else {
            CHECK(false);
        }
    }
    CHECK(stats.aud_output_bytes == expected_aud_bytes);

    const auto report_bytes = read_binary_file(report);
    const std::string report_text(report_bytes.begin(), report_bytes.end());
    CHECK(report_text.find("\"audio_mode\": \"hybrid\"") != std::string::npos);
    CHECK(report_text.find("\"aud_output_bytes\": " + std::to_string(stats.aud_output_bytes)) !=
          std::string::npos);
    CHECK(report_text.find("\"raw_output_bytes\": " + std::to_string(stats.raw_output_bytes)) !=
          std::string::npos);
    CHECK(report_text.find("\"audio_max_rate\": 0") != std::string::npos);

    // --audio-mode adpcm: the dummy OGG files cannot be decoded -> raw fallback warnings,
    // and audio/se + BGM WAV still become AUD_ADPCM.
    opts.audio_mode = pxp_pack::AudioModeOption::Adpcm;
    opts.output_path = (tmp_root / "audio_adpcm.pxp").string();
    opts.report_json_path.clear();
    pxp_pack::PackStats stats_adpcm{};
    CHECK(pxp_pack::pack_to_pxp(opts, stats_adpcm, &err));
    CHECK(stats_adpcm.aud_adpcm_count == 2);
    CHECK(stats_adpcm.aud_raw_fallback_count >= 2);

    // --audio-mode raw: nothing becomes AUD_ADPCM.
    opts.audio_mode = pxp_pack::AudioModeOption::Raw;
    opts.output_path = (tmp_root / "audio_raw.pxp").string();
    pxp_pack::PackStats stats_raw{};
    CHECK(pxp_pack::pack_to_pxp(opts, stats_raw, &err));
    CHECK(stats_raw.aud_adpcm_count == 0);
    CHECK(stats_raw.raw_count == 4);

    // Downsampling test: 44100 Hz stereo -> 22050 Hz, loop points halved, SNR > 25 dB.
    const fs::path ds_proj = tmp_root / "proj_audio_ds";
    fs::remove_all(ds_proj);
    fs::create_directories(ds_proj);
    const std::uint32_t orig_rate = 44100;
    const std::uint32_t orig_frames = 44100;
    const std::uint32_t orig_loop_start = 4410;
    const std::uint32_t orig_loop_end_inc = 39689;  // loop_length = 35280
    std::vector<std::int16_t> ds_src;
    const auto ds_wav = make_sine_wav_stereo(
        orig_rate, orig_frames, orig_loop_start, orig_loop_end_inc, ds_src);
    write_binary_file(ds_proj / "audio" / "se" / "Tone.wav", ds_wav);

    const fs::path ds_out = tmp_root / "audio_ds.pxp";
    const fs::path ds_report = tmp_root / "audio_ds_report.json";
    pxp_pack::PackOptions ds_opts;
    ds_opts.input_path = ds_proj.string();
    ds_opts.output_path = ds_out.string();
    ds_opts.threads = 2;
    ds_opts.audio_mode = pxp_pack::AudioModeOption::Hybrid;
    ds_opts.audio_max_rate = 22050;
    ds_opts.report_json_path = ds_report.string();

    pxp_pack::PackStats ds_stats{};
    CHECK(pxp_pack::pack_to_pxp(ds_opts, ds_stats, &err));
    if (!err.empty()) std::cerr << "audio downsample pack error: " << err << "\n";
    CHECK(ds_stats.aud_adpcm_count == 1);

    pxp_pack::PxpHeaderInfo ds_hdr{};
    std::vector<pxp_pack::PxpIndexEntryInfo> ds_entries;
    CHECK(pxp_pack::read_pxp_directory(ds_out.string(), ds_hdr, ds_entries, &err));
    CHECK(ds_entries.size() == 1);
    if (ds_entries.size() == 1) {
        const auto& e = ds_entries[0];
        CHECK(e.logical_path == "audio/se/tone");
        CHECK(e.asset_type == pxp_pack::AssetType::AudAdpcm);
        CHECK((e.asset_flags & pxp_pack::kAssetFlagAudHasLoop) != 0);
        CHECK((e.asset_flags & pxp_pack::kAssetFlagAudStereo) != 0);
        std::vector<std::uint8_t> payload;
        CHECK(pxp_pack::read_pxp_entry_payload(ds_out.string(), e, payload, &err));

        pocketxp::audio::AdpcmBlockStreamer streamer;
        CHECK(streamer.open_memory(payload.data(), payload.size()));
        CHECK(streamer.header().sample_rate == 22050);
        CHECK(streamer.header().channels == 2);
        CHECK(streamer.header().total_samples == 22050);
        CHECK(streamer.header().loop_start == orig_loop_start / 2);
        CHECK(streamer.header().loop_length == (orig_loop_end_inc - orig_loop_start + 1) / 2);

        std::vector<std::int16_t> dec_pcm(static_cast<std::size_t>(22050) * 2, 0);
        const std::size_t got = streamer.read_pcm16(dec_pcm.data(), 22050, false);
        CHECK(got == 22050);

        // Reference: the same dual-tone sine directly sampled at 22050 Hz.
        const double pi2 = 6.28318530717958647692;
        std::vector<std::int16_t> ref_pcm(static_cast<std::size_t>(22050) * 2, 0);
        for (std::uint32_t i = 0; i < 22050; ++i) {
            const double t = static_cast<double>(i) / 22050.0;
            ref_pcm[i * 2 + 0] =
                static_cast<std::int16_t>(std::lround(0.65 * std::sin(pi2 * 440.0 * t) * 32767.0));
            ref_pcm[i * 2 + 1] = static_cast<std::int16_t>(
                std::lround(0.55 * std::sin(pi2 * 660.0 * t + 0.3) * 32767.0));
        }
        const double snr_db = compute_snr_db(ref_pcm, dec_pcm);
        CHECK(snr_db > 25.0);
        std::cout << "  downsample 44100->22050 Hz loop-scaled AUD_ADPCM SNR: " << std::fixed
                  << std::setprecision(2) << snr_db << " dB\n";
    }

    const auto ds_report_bytes = read_binary_file(ds_report);
    const std::string ds_report_text(ds_report_bytes.begin(), ds_report_bytes.end());
    CHECK(ds_report_text.find("\"audio_max_rate\": 22050") != std::string::npos);

    // Direct downsample_pcm_linear edge checks: no-op at/below rate, exact loop scaling.
    {
        pxp_pack::PcmAudio pcm;
        pcm.sample_rate = 32000;
        pcm.channels = 1;
        pcm.total_frames = 3200;
        pxp_pack::downsample_pcm_linear(pcm, 44100);
        CHECK(pcm.sample_rate == 32000 && pcm.total_frames == 3200);  // no upsample

        pcm.channel_samples[0].resize(3200);
        for (std::uint32_t i = 0; i < 3200; ++i) {
            pcm.channel_samples[0][i] = static_cast<std::int16_t>(i);
        }
        pcm.loop_start = 320;
        pcm.loop_length = 1600;
        pxp_pack::downsample_pcm_linear(pcm, 16000);
        CHECK(pcm.sample_rate == 16000);
        CHECK(pcm.total_frames == 1600);
        CHECK(pcm.loop_start == 160);
        CHECK(pcm.loop_length == 800);
        CHECK(pcm.channel_samples[0].size() == 1600);
        CHECK(pcm.channel_samples[0][0] == 0);
        CHECK(pcm.channel_samples[0][1] == 2);
        CHECK(pcm.channel_samples[0][1599] == 3198);
    }

#ifdef PXP_PACK_BIN_PATH
    // CLI must accept the new options and surface the new report fields.
    const fs::path cli_out = tmp_root / "audio_cli.pxp";
    const fs::path cli_report = tmp_root / "audio_cli_report.json";
    const std::string cmd = std::string("\"") + PXP_PACK_BIN_PATH + "\" \"" +
                            ds_proj.string() + "\" -o \"" + cli_out.string() +
                            "\" --audio-mode hybrid --audio-max-rate 22050"
                            " --compress-tex lz4 --report \"" + cli_report.string() + "\""
#ifdef _WIN32
                            " > NUL";
#else
                            " > /dev/null";
#endif
    CHECK(std::system(cmd.c_str()) == 0);
    const auto cli_report_bytes = read_binary_file(cli_report);
    const std::string cli_report_text(cli_report_bytes.begin(), cli_report_bytes.end());
    CHECK(cli_report_text.find("\"audio_mode\": \"hybrid\"") != std::string::npos);
    CHECK(cli_report_text.find("\"audio_max_rate\": 22050") != std::string::npos);
    CHECK(cli_report_text.find("\"compress_tex\": \"lz4\"") != std::string::npos);
    CHECK(cli_report_text.find("\"tex_output_bytes\": 0") != std::string::npos);
    CHECK(cli_report_text.find("\"tex_uncompressed_bytes\": 0") != std::string::npos);
    CHECK(cli_report_text.find("\"aud_output_bytes\": ") != std::string::npos);
    CHECK(cli_report_text.find("\"raw_output_bytes\": 0") != std::string::npos);
#endif
}

void test_inspect_and_verify(const fs::path& tmp_root) {
    const fs::path proj = tmp_root / "proj_inspect";
    fs::remove_all(proj);
    fs::create_directories(proj);

    // 1. 2D paginated 1088x1088 opaque block pattern -> 2x2 page grid
    //    (wide + tall pagination with mixed POT page dimensions).
    const std::uint32_t gw = 1088;
    const std::uint32_t gh = 1088;
    std::vector<std::uint8_t> grid(static_cast<std::size_t>(gw) * gh * 4);
    for (std::uint32_t y = 0; y < gh; ++y) {
        for (std::uint32_t x = 0; x < gw; ++x) {
            const std::size_t off = (static_cast<std::size_t>(y) * gw + x) * 4;
            const std::uint32_t bx = x / 64;
            const std::uint32_t by = y / 64;
            grid[off + 0] = static_cast<std::uint8_t>((bx * 53u + by * 17u) & 0xFFu);
            grid[off + 1] = static_cast<std::uint8_t>((bx * 29u + by * 71u) & 0xFFu);
            grid[off + 2] = static_cast<std::uint8_t>((bx * 13u + by * 37u) & 0xFFu);
            grid[off + 3] = 255;
        }
    }
    CHECK(write_png_rgba(proj / "Graphics" / "Pictures" / "Grid.png", gw, gh, grid));

    // 2. Smooth-alpha 64x64 -> RGBA4444 under auto, ETC1A4 under --tex-format etc1a4.
    std::vector<std::uint8_t> glow(64 * 64 * 4);
    for (std::uint32_t y = 0; y < 64; ++y) {
        for (std::uint32_t x = 0; x < 64; ++x) {
            const std::size_t off = (static_cast<std::size_t>(y) * 64 + x) * 4;
            glow[off + 0] = 240;
            glow[off + 1] = 128;
            glow[off + 2] = 64;
            glow[off + 3] = static_cast<std::uint8_t>(x * 4);
        }
    }
    CHECK(write_png_rgba(proj / "Graphics" / "Pictures" / "Glow.png", 64, 64, glow));

    // 3. LZ4-compressible raw data.
    std::vector<std::uint8_t> rxdata(2048);
    for (std::size_t i = 0; i < rxdata.size(); ++i) {
        rxdata[i] = static_cast<std::uint8_t>((i / 8) % 16 + 'A');
    }
    write_binary_file(proj / "Data" / "Map001.rxdata", rxdata);

    // 4. Short SE WAV -> AUD_ADPCM.
    std::vector<std::int16_t> blip_pcm;
    const auto blip_wav = make_sine_wav_stereo(22050, 2205, 0, 2204, blip_pcm);
    write_binary_file(proj / "Audio" / "SE" / "Blip.wav", blip_wav);

    // 5. Long OGG music placeholder -> RAW verbatim under hybrid audio mode.
    std::vector<std::uint8_t> bgm_ogg(70000);
    for (std::size_t i = 0; i < bgm_ogg.size(); ++i) {
        bgm_ogg[i] = static_cast<std::uint8_t>((i * 37u + 11u) & 0xFFu);
    }
    std::memcpy(bgm_ogg.data(), "OggS", 4);
    write_binary_file(proj / "Audio" / "BGM" / "Theme.ogg", bgm_ogg);

    const fs::path out_auto = tmp_root / "inspect_auto.pxp";
    pxp_pack::PackOptions opts;
    opts.input_path = proj.string();
    opts.output_path = out_auto.string();
    opts.threads = 2;
    opts.tex_format = pxp_pack::TexFormatOption::Auto;
    opts.audio_mode = pxp_pack::AudioModeOption::Hybrid;
    opts.compress_raw = pxp_pack::CompressionType::Lz4;
    opts.compress_tex = pxp_pack::CompressionType::Lz4;

    pxp_pack::PackStats stats{};
    std::string err;
    CHECK(pxp_pack::pack_to_pxp(opts, stats, &err));
    if (!err.empty()) std::cerr << "inspect pack error: " << err << "\n";
    CHECK(stats.files_packed == 5);
    CHECK(stats.tex_count == 2);
    CHECK(stats.tex_paginated_count == 1);
    CHECK(stats.tex_pages_total == 5);
    CHECK(stats.aud_adpcm_count == 1);
    // Raw = 2 entries: data/map001.rxdata (LZ4) + audio/bgm/theme.ogg (stored).
    CHECK(stats.raw_count == 2);

    // Full inspection with payload verification.
    pxp_pack::InspectReport rep;
    CHECK(pxp_pack::inspect_pxp_archive(out_auto.string(), rep, true, &err));
    if (!err.empty()) std::cerr << "inspect error: " << err << "\n";
    CHECK(rep.payloads_verified);
    CHECK(rep.header.version_major == 1 && rep.header.version_minor == 0);
    CHECK(rep.header.entry_count == 5);
    CHECK(rep.entries.size() == 5);
    CHECK(rep.file_size == static_cast<std::uint64_t>(fs::file_size(out_auto)));
    CHECK(rep.raw_count == 2);
    CHECK(rep.raw_compressed_count == 1);  // data/map001.rxdata is LZ4-compressed Raw.
    // Includes theme.ogg stored verbatim plus the LZ4-compressed rxdata payload.
    CHECK(rep.raw_stored_bytes > bgm_ogg.size());
    CHECK(rep.aud_adpcm_count == 1);
    CHECK(rep.aud_stored_bytes > 0);
    CHECK(rep.tex_count == 2);
    CHECK(rep.tex_paginated_count == 1);
    CHECK(rep.tex_pages_total == 5);
    CHECK(rep.tex_etc1_count == 0);
    CHECK(rep.tex_etc1a4_count == 0);
    CHECK(rep.tex_rgba5551_count == 1);
    CHECK(rep.tex_rgba4444_count == 1);
    CHECK(rep.tex_rgba8888_count == 0);
    CHECK(rep.script_patch_count == 0);
    CHECK(rep.lz4_entry_count >= 2);  // rxdata + compressed paginated TEX_PICA
    CHECK(rep.warning_count == 0);
    CHECK(rep.warnings_summary.empty());
    CHECK(!rep.fat32_limit_exceeded);

    std::uint64_t sum_stored = 0;
    std::uint64_t sum_uncomp = 0;
    std::uint64_t sum_lz4_stored = 0;
    std::uint64_t sum_lz4_uncomp = 0;
    std::uint64_t sum_raw_stored = 0;
    std::uint64_t sum_tex_stored = 0;
    std::uint64_t sum_tex_uncomp = 0;
    std::uint64_t sum_aud_stored = 0;
    const pxp_pack::PxpIndexEntryInfo* grid_e = nullptr;
    const pxp_pack::PxpIndexEntryInfo* glow_e = nullptr;
    const pxp_pack::PxpIndexEntryInfo* rx_e = nullptr;
    const pxp_pack::PxpIndexEntryInfo* blip_e = nullptr;
    const pxp_pack::PxpIndexEntryInfo* theme_e = nullptr;
    for (const auto& e : rep.entries) {
        sum_stored += e.stored_size;
        sum_uncomp += e.uncompressed_size;
        if (e.compression == pxp_pack::CompressionType::Lz4) {
            sum_lz4_stored += e.stored_size;
            sum_lz4_uncomp += e.uncompressed_size;
        }
        if (e.asset_type == pxp_pack::AssetType::Raw) sum_raw_stored += e.stored_size;
        if (e.asset_type == pxp_pack::AssetType::TexPica) {
            sum_tex_stored += e.stored_size;
            sum_tex_uncomp += e.uncompressed_size;
        }
        if (e.asset_type == pxp_pack::AssetType::AudAdpcm) sum_aud_stored += e.stored_size;
        if (e.logical_path == "graphics/pictures/grid") grid_e = &e;
        if (e.logical_path == "graphics/pictures/glow") glow_e = &e;
        if (e.logical_path == "data/map001.rxdata") rx_e = &e;
        if (e.logical_path == "audio/se/blip") blip_e = &e;
        if (e.logical_path == "audio/bgm/theme.ogg") theme_e = &e;
    }
    CHECK(rep.stored_bytes == sum_stored);
    CHECK(rep.uncompressed_bytes == sum_uncomp);
    CHECK(rep.lz4_stored_bytes == sum_lz4_stored);
    CHECK(rep.lz4_uncompressed_bytes == sum_lz4_uncomp);
    CHECK(rep.raw_stored_bytes == sum_raw_stored);
    CHECK(rep.tex_stored_bytes == sum_tex_stored);
    CHECK(rep.tex_uncompressed_bytes == sum_tex_uncomp);
    CHECK(rep.aud_stored_bytes == sum_aud_stored);
    CHECK(rep.script_stored_bytes == 0);

    CHECK(grid_e != nullptr && glow_e != nullptr && rx_e != nullptr && blip_e != nullptr &&
          theme_e != nullptr);
    if (grid_e != nullptr && glow_e != nullptr && rx_e != nullptr && blip_e != nullptr &&
        theme_e != nullptr) {
        CHECK(grid_e->asset_type == pxp_pack::AssetType::TexPica);
        CHECK(grid_e->compression == pxp_pack::CompressionType::Lz4);
        CHECK(grid_e->stored_size < grid_e->uncompressed_size);
        CHECK(glow_e->asset_type == pxp_pack::AssetType::TexPica);
        CHECK(rx_e->asset_type == pxp_pack::AssetType::Raw);
        CHECK(rx_e->compression == pxp_pack::CompressionType::Lz4);
        CHECK(rx_e->stored_size < rx_e->uncompressed_size);
        CHECK(blip_e->asset_type == pxp_pack::AssetType::AudAdpcm);
        CHECK(blip_e->compression == pxp_pack::CompressionType::None);
        CHECK(theme_e->asset_type == pxp_pack::AssetType::Raw);
        CHECK(theme_e->compression == pxp_pack::CompressionType::None);
        CHECK(theme_e->stored_size == bgm_ogg.size());

        // Confirm the 2D wide/tall page geometry produced for Grid.
        std::vector<std::uint8_t> grid_payload;
        CHECK(pxp_pack::read_pxp_entry_payload(out_auto.string(), *grid_e, grid_payload, &err));
        pocketxp::pal::TexPicaHeader th{};
        std::vector<pxp_pack::ParsedTexPage> pages;
        CHECK(pxp_pack::parse_tex_pica_payload(grid_payload.data(), grid_payload.size(), th,
                                               pages, &err));
        CHECK(th.page_cols == 2 && th.page_rows == 2 && th.page_count == 4);
        CHECK(pages.size() == 4);
        if (pages.size() == 4) {
            CHECK(pages[0].desc.logical_w == 1024 && pages[0].desc.logical_h == 1024);
            CHECK(pages[0].desc.page_w_pot == 1024 && pages[0].desc.page_h_pot == 1024);
            CHECK(pages[1].desc.logical_w == 64 && pages[1].desc.logical_h == 1024);
            CHECK(pages[1].desc.page_w_pot == 64 && pages[1].desc.page_h_pot == 1024);
            CHECK(pages[2].desc.logical_w == 1024 && pages[2].desc.logical_h == 64);
            CHECK(pages[2].desc.page_w_pot == 1024 && pages[2].desc.page_h_pot == 64);
            CHECK(pages[3].desc.logical_w == 64 && pages[3].desc.logical_h == 64);
            CHECK(pages[3].desc.page_w_pot == 64 && pages[3].desc.page_h_pot == 64);
        }
    }

    // Metadata-only inspection (no --verify): TOC/header checks still succeed,
    // but payload-derived breakdowns are not computed.
    pxp_pack::InspectReport rep_meta;
    CHECK(pxp_pack::inspect_pxp_archive(out_auto.string(), rep_meta, false, &err));
    CHECK(!rep_meta.payloads_verified);
    CHECK(rep_meta.tex_count == 2);
    CHECK(rep_meta.lz4_entry_count == rep.lz4_entry_count);
    CHECK(rep_meta.aud_adpcm_count == 1);
    CHECK(rep_meta.raw_count == 2);
    CHECK(rep_meta.tex_pages_total == 0);
    CHECK(rep_meta.warning_count == 0);

    // Summary and JSON formatting.
    const std::string summary = pxp_pack::format_inspect_summary(out_auto.string(), rep);
    CHECK(summary.find("PXP v1.0") != std::string::npos);
    CHECK(summary.find("verified: yes") != std::string::npos);
    CHECK(summary.find("RGBA5551=1") != std::string::npos);
    CHECK(summary.find("RGBA4444=1") != std::string::npos);
    const std::string summary_meta = pxp_pack::format_inspect_summary(out_auto.string(), rep_meta);
    CHECK(summary_meta.find("verified: no") != std::string::npos);
    const std::string json = pxp_pack::format_inspect_report_json(out_auto.string(), rep);
    CHECK(json.find("\"payloads_verified\": true") != std::string::npos);
    CHECK(json.find("\"tex_paginated_count\": 1") != std::string::npos);
    CHECK(json.find("\"tex_pages_total\": 5") != std::string::npos);
    CHECK(json.find("\"raw_count\": 2") != std::string::npos);
    CHECK(json.find("\"aud_adpcm_count\": 1") != std::string::npos);

    // ETC1A4 + ETC1 archive: opaque Grid -> ETC1, smooth-alpha Glow -> ETC1A4.
    const fs::path out_etc = tmp_root / "inspect_etc1a4.pxp";
    opts.output_path = out_etc.string();
    opts.tex_format = pxp_pack::TexFormatOption::Etc1a4;
    pxp_pack::PackStats stats_etc{};
    CHECK(pxp_pack::pack_to_pxp(opts, stats_etc, &err));
    pxp_pack::InspectReport rep_etc;
    CHECK(pxp_pack::inspect_pxp_archive(out_etc.string(), rep_etc, true, &err));
    if (!err.empty()) std::cerr << "inspect etc1a4 error: " << err << "\n";
    CHECK(rep_etc.payloads_verified);
    CHECK(rep_etc.tex_count == 2);
    CHECK(rep_etc.tex_etc1_count == 1);
    CHECK(rep_etc.tex_etc1a4_count == 1);
    CHECK(rep_etc.tex_rgba5551_count == 0);
    CHECK(rep_etc.tex_paginated_count == 1);
    CHECK(rep_etc.tex_pages_total == 5);
    CHECK(rep_etc.warning_count == 0);

    // --- Corruption detection ---
    const std::vector<std::uint8_t> pristine = read_binary_file(out_auto);
    CHECK(pristine.size() > 128);

    // 1. Flipped FNV-1a path hash in the TOC.
    const fs::path corrupt_hash_path = tmp_root / "corrupt_hash.pxp";
    {
        auto bad = pristine;
        const std::size_t idx0 = pxp_pack::kPxpHeaderSize;
        CHECK(pxp_pack::read_u64_le(bad.data() + idx0) == rep.entries[0].path_hash);
        bad[idx0] ^= 0x01;
        write_binary_file(corrupt_hash_path, bad);
        pxp_pack::InspectReport r;
        std::string cerr;
        CHECK(!pxp_pack::inspect_pxp_archive(corrupt_hash_path.string(), r, false, &cerr));
        CHECK(cerr.find("hash") != std::string::npos);
    }

    // 2. Truncated payload (last payload cut short).
    const fs::path corrupt_trunc_path = tmp_root / "corrupt_truncated.pxp";
    {
        auto bad = pristine;
        std::uint64_t max_end = 0;
        for (const auto& e : rep.entries) {
            max_end = std::max(max_end, e.data_offset + static_cast<std::uint64_t>(e.stored_size));
        }
        CHECK(max_end == bad.size());
        bad.resize(bad.size() - 4);
        write_binary_file(corrupt_trunc_path, bad);
        pxp_pack::InspectReport r;
        std::string cerr;
        CHECK(!pxp_pack::inspect_pxp_archive(corrupt_trunc_path.string(), r, true, &cerr));
        CHECK(!cerr.empty());
    }

    // 3. Bad LZ4 block: metadata inspection passes, --verify fails.
    const fs::path corrupt_lz4_path = tmp_root / "corrupt_lz4.pxp";
    {
        CHECK(rx_e != nullptr);
        if (rx_e != nullptr) {
            CHECK(rx_e->stored_size >= 3);
            auto bad = pristine;
            std::memset(bad.data() + rx_e->data_offset, 0, rx_e->stored_size);
            write_binary_file(corrupt_lz4_path, bad);
            pxp_pack::InspectReport r_meta;
            std::string cerr;
            CHECK(pxp_pack::inspect_pxp_archive(corrupt_lz4_path.string(), r_meta, false, &cerr));
            pxp_pack::InspectReport r;
            CHECK(!pxp_pack::inspect_pxp_archive(corrupt_lz4_path.string(), r, true, &cerr));
            CHECK(cerr.find("LZ4") != std::string::npos);
            CHECK(cerr.find("data/map001.rxdata") != std::string::npos);
        }
    }

    // 4. Bad TEX_PICA header (uncompressed archive so the header is directly editable).
    const fs::path out_tex_none = tmp_root / "inspect_tex_none.pxp";
    const fs::path corrupt_tex_format_path = tmp_root / "corrupt_tex_format.pxp";
    const fs::path corrupt_tex_grid_path = tmp_root / "corrupt_tex_grid.pxp";
    {
        pxp_pack::PackOptions no_tex_opts = opts;
        no_tex_opts.tex_format = pxp_pack::TexFormatOption::Auto;
        no_tex_opts.compress_tex = pxp_pack::CompressionType::None;
        no_tex_opts.output_path = out_tex_none.string();
        pxp_pack::PackStats st{};
        CHECK(pxp_pack::pack_to_pxp(no_tex_opts, st, &err));
        pxp_pack::InspectReport pre;
        CHECK(pxp_pack::inspect_pxp_archive(out_tex_none.string(), pre, false, &err));
        const pxp_pack::PxpIndexEntryInfo* tex_e = nullptr;
        for (const auto& e : pre.entries) {
            if (e.asset_type == pxp_pack::AssetType::TexPica &&
                e.compression == pxp_pack::CompressionType::None &&
                e.logical_path == "graphics/pictures/grid") {
                tex_e = &e;
                break;
            }
        }
        CHECK(tex_e != nullptr);
        if (tex_e != nullptr) {
            const auto none_bytes = read_binary_file(out_tex_none);

            // Invalid pixel_format byte at header offset 0x0E.
            auto bad_fmt = none_bytes;
            bad_fmt[tex_e->data_offset + 0x0E] = 0x7F;
            write_binary_file(corrupt_tex_format_path, bad_fmt);
            pxp_pack::InspectReport r_meta;
            std::string cerr;
            CHECK(pxp_pack::inspect_pxp_archive(corrupt_tex_format_path.string(), r_meta, false,
                                                &cerr));
            pxp_pack::InspectReport r;
            CHECK(!pxp_pack::inspect_pxp_archive(corrupt_tex_format_path.string(), r, true,
                                                 &cerr));
            CHECK(cerr.find("TEX_PICA") != std::string::npos);

            // Inconsistent page_count at header offset 0x04 (grid is 2x2 = 4 pages).
            auto bad_grid = none_bytes;
            pxp_pack::write_u16_le(bad_grid.data() + tex_e->data_offset + 0x04, 3);
            write_binary_file(corrupt_tex_grid_path, bad_grid);
            pxp_pack::InspectReport r_grid;
            CHECK(!pxp_pack::inspect_pxp_archive(corrupt_tex_grid_path.string(), r_grid, true,
                                                 &cerr));
            CHECK(cerr.find("TEX_PICA") != std::string::npos);
        }
    }

    // 5. Bad AUD_ADPCM header (invalid channel count).
    const fs::path corrupt_adpcm_path = tmp_root / "corrupt_adpcm.pxp";
    {
        CHECK(blip_e != nullptr);
        if (blip_e != nullptr) {
            auto bad = pristine;
            bad[blip_e->data_offset + 0x04] = 3;
            write_binary_file(corrupt_adpcm_path, bad);
            pxp_pack::InspectReport r_meta;
            std::string cerr;
            CHECK(pxp_pack::inspect_pxp_archive(corrupt_adpcm_path.string(), r_meta, false, &cerr));
            pxp_pack::InspectReport r;
            CHECK(!pxp_pack::inspect_pxp_archive(corrupt_adpcm_path.string(), r, true, &cerr));
            CHECK(cerr.find("AUD_ADPCM") != std::string::npos);
        }
        // 6. Overlapping payload byte ranges between two entries.
        if (rep.entries.size() >= 2) {
            auto bad_overlap = pristine;
            // Point entry 1's data_offset to entry 0's data_offset so their payloads overlap.
            const std::size_t idx1 = pxp_pack::kPxpHeaderSize + pxp_pack::kPxpIndexEntrySize;
            pxp_pack::write_u64_le(bad_overlap.data() + idx1 + 0x08, rep.entries[0].data_offset);
            const fs::path overlap_path = tmp_root / "corrupt_overlap.pxp";
            write_binary_file(overlap_path, bad_overlap);
            pxp_pack::InspectReport r_ov;
            std::string cerr;
            CHECK(!pxp_pack::inspect_pxp_archive(overlap_path.string(), r_ov, false, &cerr));
            CHECK(cerr.find("overlap") != std::string::npos);
        }

        // 7. Unsorted TOC (swap entries 0 and 1 so path_hash is descending).
        if (rep.entries.size() >= 2) {
            auto bad_sort = pristine;
            const std::size_t idx0 = pxp_pack::kPxpHeaderSize;
            const std::size_t idx1 = idx0 + pxp_pack::kPxpIndexEntrySize;
            for (std::size_t b = 0; b < pxp_pack::kPxpIndexEntrySize; ++b) {
                std::swap(bad_sort[idx0 + b], bad_sort[idx1 + b]);
            }
            const fs::path unsorted_path = tmp_root / "corrupt_unsorted.pxp";
            write_binary_file(unsorted_path, bad_sort);
            pxp_pack::InspectReport r_us;
            std::string cerr;
            CHECK(!pxp_pack::inspect_pxp_archive(unsorted_path.string(), r_us, false, &cerr));
            CHECK(cerr.find("sorted") != std::string::npos);
        }

        // 8. Mismatched TEX_PICA entry paginated flag (clear kAssetFlagTexPaginated on 4-page Grid).
        {
            std::size_t grid_idx = rep.entries.size();
            for (std::size_t i = 0; i < rep.entries.size(); ++i) {
                if (rep.entries[i].logical_path == "graphics/pictures/grid") {
                    grid_idx = i;
                    break;
                }
            }
            CHECK(grid_idx < rep.entries.size());
            if (grid_idx < rep.entries.size()) {
                auto bad_flag = pristine;
                const std::size_t flag_off =
                    pxp_pack::kPxpHeaderSize + grid_idx * pxp_pack::kPxpIndexEntrySize + 0x1E;
                const std::uint16_t orig_flags = pxp_pack::read_u16_le(bad_flag.data() + flag_off);
                CHECK((orig_flags & pxp_pack::kAssetFlagTexPaginated) != 0);
                pxp_pack::write_u16_le(bad_flag.data() + flag_off,
                                       static_cast<std::uint16_t>(orig_flags & ~pxp_pack::kAssetFlagTexPaginated));
                const fs::path bad_flag_path = tmp_root / "corrupt_tex_flag.pxp";
                write_binary_file(bad_flag_path, bad_flag);
                pxp_pack::InspectReport r_fl;
                std::string cerr;
                CHECK(!pxp_pack::inspect_pxp_archive(bad_flag_path.string(), r_fl, true, &cerr));
                CHECK(cerr.find("paginated") != std::string::npos);
            }
        }
    }

    // CLI --inspect [--verify] [--list] [--quiet] [--report], --version, and pack --verify.
#ifdef PXP_PACK_BIN_PATH
    {
        const fs::path cli_log = tmp_root / "inspect_cli.txt";
        const fs::path cli_json = tmp_root / "inspect_cli.json";
        const std::string cmd = std::string("\"") + PXP_PACK_BIN_PATH + "\" --inspect \"" +
                                out_auto.string() + "\" --verify --list --report \"" +
                                cli_json.string() + "\" > \"" + cli_log.string() + "\" 2>&1";
        CHECK(std::system(cmd.c_str()) == 0);
        const auto log_bytes = read_binary_file(cli_log);
        const std::string log_text(log_bytes.begin(), log_bytes.end());
        CHECK(log_text.find("PXP v1.0, 5 entries") != std::string::npos);
        CHECK(log_text.find("verified: yes") != std::string::npos);
        CHECK(log_text.find("RGBA5551=1") != std::string::npos);
        CHECK(log_text.find("audio:    1 ADPCM") != std::string::npos);
        CHECK(log_text.find("Entries (5):") != std::string::npos);
        CHECK(log_text.find("graphics/pictures/grid") != std::string::npos);
        CHECK(log_text.find("audio/se/blip") != std::string::npos);
        const auto json_bytes = read_binary_file(cli_json);
        const std::string json_text(json_bytes.begin(), json_bytes.end());
        CHECK(json_text.find("\"payloads_verified\": true") != std::string::npos);
        CHECK(json_text.find("\"aud_adpcm_count\": 1") != std::string::npos);

        // --version / -V prints version string and exits 0.
        const fs::path ver_log = tmp_root / "version_cli.txt";
        const std::string vcmd = std::string("\"") + PXP_PACK_BIN_PATH + "\" --version > \"" +
                                 ver_log.string() + "\" 2>&1";
        CHECK(std::system(vcmd.c_str()) == 0);
        const auto vbytes = read_binary_file(ver_log);
        const std::string vtext(vbytes.begin(), vbytes.end());
        CHECK(vtext.find("pxp-pack ") != std::string::npos);

        // Pack + post-pack --verify in a single CLI invocation.
        const fs::path pack_ver_out = tmp_root / "pack_and_verify.pxp";
        const fs::path pack_ver_log = tmp_root / "pack_and_verify.txt";
        const std::string pvcmd = std::string("\"") + PXP_PACK_BIN_PATH + "\" \"" + proj.string() +
                                  "\" -o \"" + pack_ver_out.string() + "\" --threads 2 --verify > \"" +
                                  pack_ver_log.string() + "\" 2>&1";
        CHECK(std::system(pvcmd.c_str()) == 0);
        const auto pvbytes = read_binary_file(pack_ver_log);
        const std::string pvtext(pvbytes.begin(), pvbytes.end());
        CHECK(pvtext.find("pxp-pack complete") != std::string::npos);
        CHECK(pvtext.find("verified: yes (5 entries") != std::string::npos);

        // --list without --inspect exits with code 2.
        const fs::path list_err_log = tmp_root / "list_err.txt";
        const std::string lcmd = std::string("\"") + PXP_PACK_BIN_PATH + "\" --list > \"" +
                                 list_err_log.string() + "\" 2>&1";
        const int lrc = std::system(lcmd.c_str());
#if defined(_WIN32)
        CHECK(lrc == 2);
#else
        CHECK(lrc != -1 && WIFEXITED(lrc) && WEXITSTATUS(lrc) == 2);
#endif

        // --quiet suppresses stdout while still validating successfully.
        const fs::path quiet_log = tmp_root / "inspect_cli_quiet.txt";
        const std::string qcmd = std::string("\"") + PXP_PACK_BIN_PATH + "\" --inspect \"" +
                                 out_auto.string() + "\" --verify --quiet > \"" +
                                 quiet_log.string() + "\" 2>&1";
        CHECK(std::system(qcmd.c_str()) == 0);
        const auto qbytes = read_binary_file(quiet_log);
        CHECK(qbytes.empty());

        // Corrupt archive fails with a non-zero exit code under --inspect --verify.
        const std::string bad_cmd = std::string("\"") + PXP_PACK_BIN_PATH + "\" --inspect \"" +
                                    corrupt_tex_format_path.string() + "\" --verify > \"" +
                                    cli_log.string() + "\" 2>&1";
        CHECK(std::system(bad_cmd.c_str()) != 0);
    }
#endif
}

void test_etc1a4_lz4_inspect_cli(const fs::path& tmp_root) {
    const fs::path proj = tmp_root / "proj_etc1a4_lz4";
    fs::remove_all(proj);
    fs::create_directories(proj);

    // Synthetic 128x128 sprite: transparent border + solid interior -> highly
    // compressible ETC1A4 TEX_PICA payload under LZ4.
    const std::uint32_t w = 128;
    const std::uint32_t h = 128;
    std::vector<std::uint8_t> img(static_cast<std::size_t>(w) * h * 4, 0);
    for (std::uint32_t y = 32; y < 96; ++y) {
        for (std::uint32_t x = 32; x < 96; ++x) {
            const std::size_t off = (static_cast<std::size_t>(y) * w + x) * 4;
            img[off + 0] = 204;
            img[off + 1] = 102;
            img[off + 2] = 51;
            img[off + 3] = 255;
        }
    }
    CHECK(write_png_rgba(proj / "Graphics" / "Pictures" / "Sheet.png", w, h, img));

    const fs::path out = tmp_root / "etc1a4_lz4.pxp";
    pxp_pack::PackOptions opts;
    opts.input_path = proj.string();
    opts.output_path = out.string();
    opts.threads = 2;
    opts.tex_format = pxp_pack::TexFormatOption::Etc1a4;
    opts.compress_tex = pxp_pack::CompressionType::Lz4;

    pxp_pack::PackStats stats{};
    std::string err;
    CHECK(pxp_pack::pack_to_pxp(opts, stats, &err));
    if (!err.empty()) std::cerr << "etc1a4 lz4 pack error: " << err << "\n";
    CHECK(stats.tex_count == 1);
    CHECK(stats.tex_compressed_count == 1);
    CHECK(stats.tex_output_bytes < stats.tex_uncompressed_bytes);

    pxp_pack::PxpHeaderInfo hdr{};
    std::vector<pxp_pack::PxpIndexEntryInfo> entries;
    CHECK(pxp_pack::read_pxp_directory(out.string(), hdr, entries, &err));
    CHECK(entries.size() == 1);
    if (entries.size() == 1) {
        const auto& e = entries[0];
        CHECK(e.asset_type == pxp_pack::AssetType::TexPica);
        CHECK(e.compression == pxp_pack::CompressionType::Lz4);
        CHECK(e.stored_size < e.uncompressed_size);
        std::vector<std::uint8_t> payload;
        CHECK(pxp_pack::read_pxp_entry_payload(out.string(), e, payload, &err));
        pocketxp::pal::TexPicaHeader th{};
        std::vector<pxp_pack::ParsedTexPage> pages;
        CHECK(pxp_pack::parse_tex_pica_payload(
            payload.data(), payload.size(), th, pages, &err));
        CHECK(th.pixel_format == pocketxp::pal::PixelFormat::ETC1A4);
        if (pages.size() == 1) {
            const auto dec = pxp_pack::deswizzle_pica_8x8(
                payload.data() + pages[0].data_offset, pages[0].desc.page_w_pot,
                pages[0].desc.page_h_pot, th.pixel_format);
            CHECK(dec[3] == 0);  // transparent border
            const std::size_t center = (static_cast<std::size_t>(64) * w + 64) * 4;
            CHECK(dec[center + 3] == 255);
            CHECK(dec[center + 0] == 204 && dec[center + 1] == 102 &&
                  dec[center + 2] == 51);
        }
    }

    pxp_pack::InspectReport rep;
    CHECK(pxp_pack::inspect_pxp_archive(out.string(), rep, true, &err));
    CHECK(rep.payloads_verified);
    CHECK(rep.tex_etc1a4_count == 1);
    CHECK(rep.tex_etc1_count == 0);
    CHECK(rep.lz4_entry_count == 1);
    CHECK(rep.warning_count == 0);

#ifdef PXP_PACK_BIN_PATH
    const fs::path log_path = tmp_root / "etc1a4_lz4_inspect.txt";
    const fs::path json_path = tmp_root / "etc1a4_lz4_inspect.json";
    const std::string cmd = std::string("\"") + PXP_PACK_BIN_PATH + "\" --inspect \"" +
                            out.string() + "\" --verify --report \"" +
                            json_path.string() + "\" > \"" + log_path.string() + "\" 2>&1";
    CHECK(std::system(cmd.c_str()) == 0);
    const auto log_bytes = read_binary_file(log_path);
    const std::string log_text(log_bytes.begin(), log_bytes.end());
    CHECK(log_text.find("PXP v1.0, 1 entries") != std::string::npos);
    CHECK(log_text.find("verified: yes") != std::string::npos);
    CHECK(log_text.find("ETC1A4=1") != std::string::npos);
    CHECK(log_text.find("LZ4: 1 entries") != std::string::npos);
    const auto json_bytes = read_binary_file(json_path);
    const std::string json_text(json_bytes.begin(), json_bytes.end());
    CHECK(json_text.find("\"payloads_verified\": true") != std::string::npos);
    CHECK(json_text.find("\"tex_etc1a4_count\": 1") != std::string::npos);
    std::cout << "  pxp-pack --inspect --verify: ETC1A4 + LZ4 archive verified ("
              << stats.tex_uncompressed_bytes << " -> " << stats.tex_output_bytes
              << " bytes)\n";
#endif
}

// Builds a minimal valid Standard MIDI File (Type 0, 1 track, one short note
// followed by End-of-Track, 35 bytes total) with zero external data.
std::vector<std::uint8_t> make_synthetic_midi() {
    std::vector<std::uint8_t> midi;
    auto push_be16 = [&](std::uint16_t v) {
        midi.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
        midi.push_back(static_cast<std::uint8_t>(v & 0xFFu));
    };
    auto push_be32 = [&](std::uint32_t v) {
        midi.push_back(static_cast<std::uint8_t>((v >> 24) & 0xFFu));
        midi.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFFu));
        midi.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
        midi.push_back(static_cast<std::uint8_t>(v & 0xFFu));
    };
    // MThd: format 0, 1 track, 480 ticks per quarter note.
    const char thd[] = "MThd";
    midi.insert(midi.end(), thd, thd + 4);
    push_be32(6);
    push_be16(0);
    push_be16(1);
    push_be16(480);
    // MTrk events:
    //   delta 0:   Note On  channel 0 note 60 velocity 100
    //   delta 480: Note Off channel 0 note 60 velocity 0  (VLQ 0x83 0x60)
    //   delta 0:   End of Track (0xFF 0x2F 0x00)
    const std::vector<std::uint8_t> track = {
        0x00, 0x90, 0x3C, 0x64,
        0x83, 0x60, 0x80, 0x3C, 0x00,
        0x00, 0xFF, 0x2F, 0x00,
    };
    const char trk[] = "MTrk";
    midi.insert(midi.end(), trk, trk + 4);
    push_be32(static_cast<std::uint32_t>(track.size()));
    midi.insert(midi.end(), track.begin(), track.end());
    return midi;
}

std::size_t count_temp_files_with_prefix(const std::string& prefix) {
    std::size_t count = 0;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(fs::temp_directory_path(), ec)) {
        const std::string name = entry.path().filename().string();
        if (name.compare(0, prefix.size(), prefix) == 0) {
            ++count;
        }
    }
    return count;
}

void test_midi_render_failure(const fs::path& tmp_root) {
    const auto midi = make_synthetic_midi();
    CHECK(midi.size() == 35);

    const std::string prefix = "pxp_pack_midi_";
    const std::size_t temps_before = count_temp_files_with_prefix(prefix);

    std::vector<std::uint8_t> wav;
    std::string err;
    CHECK(!pxp_pack::render_midi_to_wav_fluidsynth(
        midi.data(), midi.size(), "", 44100, wav, &err));
    CHECK(wav.empty());
    CHECK(!err.empty());
    CHECK(err.find("SoundFont") != std::string::npos);

    err.clear();
    const fs::path missing_sf = tmp_root / "missing_soundfont.sf2";
    CHECK(!pxp_pack::render_midi_to_wav_fluidsynth(
        midi.data(), midi.size(), missing_sf.string(), 44100, wav, &err));
    CHECK(wav.empty());
    CHECK(!err.empty());
    CHECK(err.find("not found") != std::string::npos);

    err.clear();
    CHECK(!pxp_pack::render_midi_to_wav_fluidsynth(
        nullptr, 0, missing_sf.string(), 44100, wav, &err));
    CHECK(!err.empty());

    // An existing but invalid .sf2 reaches the fluidsynth invocation and must
    // still fail cleanly with no leftover temporary files.
    const fs::path dummy_sf = tmp_root / "dummy_soundfont.sf2";
    write_binary_file(dummy_sf, {'R', 'I', 'F', 'F', 0, 0, 0, 0});
    err.clear();
    CHECK(!pxp_pack::render_midi_to_wav_fluidsynth(
        midi.data(), midi.size(), dummy_sf.string(), 44100, wav, &err));
    CHECK(wav.empty());
    CHECK(!err.empty());

    CHECK(count_temp_files_with_prefix(prefix) == temps_before);
}

void test_midi_pack_without_soundfont(const fs::path& tmp_root) {
    const fs::path proj = tmp_root / "proj_midi_nosf";
    fs::remove_all(proj);
    fs::create_directories(proj);
    const auto midi = make_synthetic_midi();
    write_binary_file(proj / "Audio" / "BGM" / "synth.mid", midi);

    const fs::path out_hybrid = tmp_root / "midi_nosf_hybrid.pxp";
    const fs::path report = tmp_root / "midi_nosf_report.json";
    pxp_pack::PackOptions opts;
    opts.input_path = proj.string();
    opts.output_path = out_hybrid.string();
    opts.threads = 2;
    opts.audio_mode = pxp_pack::AudioModeOption::Hybrid;
    opts.report_json_path = report.string();

    pxp_pack::PackStats stats{};
    std::string err;
    CHECK(pxp_pack::pack_to_pxp(opts, stats, &err));
    if (!err.empty()) std::cerr << "midi nosf pack error: " << err << "\n";
    CHECK(stats.files_packed == 1);
    CHECK(stats.aud_adpcm_count == 0);
    CHECK(stats.aud_midi_rendered_count == 0);
    CHECK(stats.aud_raw_fallback_count == 1);
    CHECK(stats.warning_count >= 1);
    CHECK(stats.warnings_summary.find("decoder") != std::string::npos);
    CHECK(stats.warnings_summary.find("soundfont") != std::string::npos);

    pxp_pack::PxpHeaderInfo hdr{};
    std::vector<pxp_pack::PxpIndexEntryInfo> entries;
    CHECK(pxp_pack::read_pxp_directory(out_hybrid.string(), hdr, entries, &err));
    CHECK(entries.size() == 1);
    if (entries.size() == 1) {
        CHECK(entries[0].logical_path == "audio/bgm/synth.mid");
        CHECK(entries[0].asset_type == pxp_pack::AssetType::Raw);
        std::vector<std::uint8_t> payload;
        CHECK(pxp_pack::read_pxp_entry_payload(out_hybrid.string(), entries[0], payload, &err));
        CHECK(payload == midi);
    }

    // Explicit ADPCM mode falls back the same way (keeps raw .mid + warning).
    pxp_pack::PackOptions adpcm_opts = opts;
    adpcm_opts.audio_mode = pxp_pack::AudioModeOption::Adpcm;
    adpcm_opts.output_path = (tmp_root / "midi_nosf_adpcm.pxp").string();
    adpcm_opts.report_json_path.clear();
    pxp_pack::PackStats stats_adpcm{};
    CHECK(pxp_pack::pack_to_pxp(adpcm_opts, stats_adpcm, &err));
    CHECK(stats_adpcm.aud_midi_rendered_count == 0);
    CHECK(stats_adpcm.aud_adpcm_count == 0);
    CHECK(stats_adpcm.aud_raw_fallback_count == 1);
    CHECK(stats_adpcm.warning_count >= 1);
    CHECK(stats_adpcm.warnings_summary.find("soundfont") != std::string::npos);

    const auto report_bytes = read_binary_file(report);
    const std::string report_text(report_bytes.begin(), report_bytes.end());
    CHECK(report_text.find("\"aud_midi_rendered_count\": 0") != std::string::npos);
}

void test_midi_mkxp_soundfont_autodetect(const fs::path& tmp_root) {
    const auto midi = make_synthetic_midi();

    // 1. mkxp.json references a nonexistent SoundFont -> pack still succeeds gracefully.
    const fs::path proj_missing = tmp_root / "proj_midi_mkxp_missing";
    fs::remove_all(proj_missing);
    fs::create_directories(proj_missing);
    write_binary_file(proj_missing / "Audio" / "BGM" / "synth.mid", midi);
    write_text_file(proj_missing / "mkxp.json",
                    "// synthetic config with comments\n"
                    "{\n"
                    "  // \"midiSoundFont\": \"commented_out.sf2\",\n"
                    "  \"midiSoundFont\": \"missing.sf2\",\n"
                    "  \"rgssVersion\": 1\n"
                    "}\n");

    const fs::path out_missing = tmp_root / "midi_mkxp_missing.pxp";
    pxp_pack::PackOptions opts;
    opts.input_path = proj_missing.string();
    opts.output_path = out_missing.string();
    opts.threads = 2;
    pxp_pack::PackStats stats{};
    std::string err;
    CHECK(pxp_pack::pack_to_pxp(opts, stats, &err));
    if (!err.empty()) std::cerr << "midi mkxp missing pack error: " << err << "\n";
    CHECK(stats.files_packed == 2);
    CHECK(stats.aud_midi_rendered_count == 0);
    CHECK(stats.aud_adpcm_count == 0);
    CHECK(stats.warning_count >= 1);

    // 2. mkxp.json references an existing (synthetic, invalid) .sf2 -> auto-detected
    //    for rendering, but the .sf2 itself is never bundled into the archive.
    const fs::path proj_existing = tmp_root / "proj_midi_mkxp_existing";
    fs::remove_all(proj_existing);
    fs::create_directories(proj_existing);
    write_binary_file(proj_existing / "Audio" / "BGM" / "synth.mid", midi);
    write_binary_file(proj_existing / "fonts" / "dummy.sf2",
                      {'R', 'I', 'F', 'F', 0, 0, 0, 0, 's', 'f', 'b', 'k'});
    write_text_file(proj_existing / "mkxp.json",
                    "/* block comment */\n"
                    "{\n"
                    "  \"midiSoundFont\": \"fonts/dummy.sf2\",\n"
                    "  \"rgssVersion\": 1\n"
                    "}\n");

    const fs::path out_existing = tmp_root / "midi_mkxp_existing.pxp";
    opts.input_path = proj_existing.string();
    opts.output_path = out_existing.string();
    pxp_pack::PackStats stats_existing{};
    CHECK(pxp_pack::pack_to_pxp(opts, stats_existing, &err));
    if (!err.empty()) std::cerr << "midi mkxp existing pack error: " << err << "\n";
    CHECK(stats_existing.aud_midi_rendered_count == 0);
    CHECK(stats_existing.files_skipped_junk == 1);
    CHECK(stats_existing.files_packed == 2);
    pxp_pack::PxpHeaderInfo hdr{};
    std::vector<pxp_pack::PxpIndexEntryInfo> entries;
    CHECK(pxp_pack::read_pxp_directory(out_existing.string(), hdr, entries, &err));
    CHECK(entries.size() == 2);
    for (const auto& e : entries) {
        CHECK(e.logical_path.find(".sf2") == std::string::npos);
    }
}

#ifdef PXP_PACK_BIN_PATH
void test_midi_cli_options(const fs::path& tmp_root) {
    const fs::path help_log = tmp_root / "midi_help.txt";
    const std::string help_cmd = std::string("\"") + PXP_PACK_BIN_PATH + "\" --help > \"" +
                                 help_log.string() + "\" 2>&1";
    CHECK(std::system(help_cmd.c_str()) == 0);
    const auto help_bytes = read_binary_file(help_log);
    const std::string help_text(help_bytes.begin(), help_bytes.end());
    CHECK(help_text.find("--soundfont") != std::string::npos);

    // --soundfont with a missing path is rejected with exit code 2 before packing.
    const fs::path proj = tmp_root / "proj_midi_cli";
    fs::remove_all(proj);
    fs::create_directories(proj);
    write_binary_file(proj / "Audio" / "BGM" / "synth.mid", make_synthetic_midi());
    const fs::path never_out = tmp_root / "midi_cli_never.pxp";
    fs::remove(never_out);
    const fs::path err_log = tmp_root / "midi_cli_err.txt";
    const std::string bad_cmd = std::string("\"") + PXP_PACK_BIN_PATH + "\" \"" +
                                proj.string() + "\" -o \"" + never_out.string() +
                                "\" --soundfont \"" + (tmp_root / "absent.sf2").string() +
                                "\" > \"" + err_log.string() + "\" 2>&1";
    const int rc = std::system(bad_cmd.c_str());
#if defined(_WIN32)
    CHECK(rc == 2);
#else
    CHECK(rc != -1 && WIFEXITED(rc) && WEXITSTATUS(rc) == 2);
#endif
    CHECK(!fs::exists(never_out));
    const auto err_bytes = read_binary_file(err_log);
    const std::string err_text(err_bytes.begin(), err_bytes.end());
    CHECK(err_text.find("--soundfont") != std::string::npos);
}
#endif

void benchmark_throughput(const fs::path& tmp_root) {
    const fs::path bench_dir = tmp_root / "bench";
    fs::create_directories(bench_dir / "Graphics" / "Sprites");
    std::vector<std::uint8_t> img(64 * 64 * 4, 255);
    for (std::uint32_t y = 0; y < 64; ++y) {
        for (std::uint32_t x = 0; x < 64; ++x) {
            const std::size_t off = (static_cast<std::size_t>(y) * 64 + x) * 4;
            img[off + 0] = static_cast<std::uint8_t>(x * 4);
            img[off + 1] = static_cast<std::uint8_t>(y * 4);
            img[off + 2] = 128;
            img[off + 3] = ((x + y) & 1) ? 255 : 0;
        }
    }
    const fs::path base_png = bench_dir / "Graphics" / "Sprites" / "s000.png";
    CHECK(write_png_rgba(base_png, 64, 64, img));
    const auto png_bytes = read_binary_file(base_png);
    for (int i = 1; i < 400; ++i) {
        write_binary_file(bench_dir / "Graphics" / "Sprites" /
                              ("s" + std::to_string(i) + ".png"),
                          png_bytes);
    }

    pxp_pack::PackOptions opts;
    opts.input_path = bench_dir.string();
    opts.output_path = (tmp_root / "bench.pxp").string();
    opts.threads = 4;
    pxp_pack::PackStats stats{};
    std::string err;
    CHECK(pxp_pack::pack_to_pxp(opts, stats, &err));
    const double files_per_sec =
        stats.elapsed_ms > 0.0 ? (static_cast<double>(stats.files_packed) * 1000.0 / stats.elapsed_ms) : 0.0;
    const double out_mb_per_sec =
        stats.elapsed_ms > 0.0
            ? ((static_cast<double>(stats.output_bytes) / (1024.0 * 1024.0)) * 1000.0 / stats.elapsed_ms)
            : 0.0;
    std::cout << "  benchmark (400x 64x64 PNG, 4 threads): "
              << std::fixed << std::setprecision(1) << stats.elapsed_ms << " ms ("
              << files_per_sec << " files/s, " << out_mb_per_sec << " MB/s out)\n";
}

}  // namespace

int main() {
    const fs::path tmp_root = fs::temp_directory_path() / "pxp_pack_unit_tests";
    std::cout << "Running test_pxp_pack...\n";
    test_lz4_codec();
    test_etc1_and_swizzle_roundtrip();
    test_etc1_fast_paths();
    test_etc1_checkerboard_and_throughput();
    test_ruby18_patcher();
    test_full_pipeline_and_determinism(tmp_root);
    test_rgssad_inputs(tmp_root);
    test_tex_lz4_compression(tmp_root);
    test_audio_hybrid_and_downsample(tmp_root);
    test_midi_render_failure(tmp_root);
    test_midi_pack_without_soundfont(tmp_root);
    test_midi_mkxp_soundfont_autodetect(tmp_root);
#ifdef PXP_PACK_BIN_PATH
    test_midi_cli_options(tmp_root);
#endif
    test_inspect_and_verify(tmp_root);
    test_etc1a4_lz4_inspect_cli(tmp_root);
    benchmark_throughput(tmp_root);

    std::error_code ec;
    fs::remove_all(tmp_root, ec);

    if (g_failures != 0) {
        std::cerr << "FAILED: " << g_failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "PASS: test_pxp_pack (all checks passed)\n";
    return 0;
}
