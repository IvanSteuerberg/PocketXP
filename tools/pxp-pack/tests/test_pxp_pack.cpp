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
    CHECK(etc1_psnr > 28.0);

    // ETC1A4 smooth-alpha selection & exact 4-bit alpha fidelity.
    pxp_pack::TexPackResult tpr_alpha;
    CHECK(pxp_pack::pack_texture_pica(alpha_img, pxp_pack::TexFormatOption::Etc1a4, tpr_alpha, &err));
    CHECK(tpr_alpha.header.pixel_format == pocketxp::pal::PixelFormat::ETC1A4);
    CHECK(pxp_pack::parse_tex_pica_payload(tpr_alpha.payload.data(), tpr_alpha.payload.size(), hdr, pages, &err));
    const auto dec_etc1a4 = pxp_pack::deswizzle_pica_8x8(
        tpr_alpha.payload.data() + pages[0].data_offset,
        pages[0].desc.page_w_pot, pages[0].desc.page_h_pot, hdr.pixel_format);
    const double etc1a4_psnr = compute_psnr_db(alpha_img.rgba.data(), dec_etc1a4.data(), w * h, false);
    CHECK(etc1a4_psnr > 28.0);
    for (std::size_t i = 0; i < w * h; ++i) {
        CHECK(dec_etc1a4[i * 4 + 3] == alpha_img.rgba[i * 4 + 3]);
    }
    std::cout << "  ETC1 PSNR: " << std::fixed << std::setprecision(2) << etc1_psnr
              << " dB, ETC1A4 PSNR: " << etc1a4_psnr << " dB\n";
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
    test_ruby18_patcher();
    test_full_pipeline_and_determinism(tmp_root);
    test_rgssad_inputs(tmp_root);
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
