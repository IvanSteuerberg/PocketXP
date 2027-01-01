// SPDX-License-Identifier: MIT
#include "rgssad_reader.hpp"

#include <cstring>
#include <fstream>

#include "common.hpp"

namespace pxp_pack {
namespace {

inline std::uint32_t advance_key(std::uint32_t& key) noexcept {
    const std::uint32_t old = key;
    key = key * 7u + 3u;
    return old;
}

void decrypt_rgssad_payload(std::uint8_t* data, std::size_t size, std::uint32_t key) noexcept {
    std::size_t pos = 0;
    while (pos + 4 <= size) {
        const std::uint32_t mask = advance_key(key);
        const std::uint32_t word = read_u32_le(data + pos) ^ mask;
        write_u32_le(data + pos, word);
        pos += 4;
    }
    if (pos < size) {
        const std::uint32_t mask = advance_key(key);
        for (std::size_t i = 0; pos + i < size; ++i) {
            data[pos + i] ^= static_cast<std::uint8_t>((mask >> (i * 8)) & 0xFFu);
        }
    }
}

bool read_bytes_exact(std::ifstream& ifs, void* dst, std::size_t count) {
    ifs.read(reinterpret_cast<char*>(dst), static_cast<std::streamsize>(count));
    return static_cast<std::size_t>(ifs.gcount()) == count;
}

}  // namespace

bool is_rgssad_file(const std::string& path) noexcept {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) {
        return false;
    }
    char hdr[8]{};
    if (!read_bytes_exact(ifs, hdr, sizeof(hdr))) {
        return false;
    }
    return std::memcmp(hdr, "RGSSAD\0", 7) == 0;
}

bool read_rgssad_archive(const std::string& path,
                         std::vector<RgssadEntry>& out_entries,
                         std::string* out_error) {
    out_entries.clear();
    std::ifstream ifs(path, std::ios::binary | std::ios::ate);
    if (!ifs) {
        if (out_error) {
            *out_error = "failed to open RGSSAD archive: " + path;
        }
        return false;
    }
    const auto end_pos = ifs.tellg();
    if (end_pos < 8) {
        if (out_error) {
            *out_error = "RGSSAD archive too small";
        }
        return false;
    }
    const std::uint64_t file_size = static_cast<std::uint64_t>(end_pos);
    ifs.seekg(0, std::ios::beg);

    std::uint8_t hdr[8]{};
    if (!read_bytes_exact(ifs, hdr, sizeof(hdr)) || std::memcmp(hdr, "RGSSAD\0", 7) != 0) {
        if (out_error) {
            *out_error = "invalid RGSSAD magic signature";
        }
        return false;
    }

    const std::uint8_t version = hdr[7];
    if (version == 1 || version == 2) {
        std::uint32_t magic = 0xDEADCAFEu;
        while (static_cast<std::uint64_t>(ifs.tellg()) < file_size) {
            std::uint8_t u32_buf[4]{};
            if (!read_bytes_exact(ifs, u32_buf, 4)) {
                if (out_error) *out_error = "truncated RGSSAD v1/v2 name length";
                return false;
            }
            const std::uint32_t name_len = read_u32_le(u32_buf) ^ advance_key(magic);
            if (name_len == 0 || name_len > 4096) {
                if (out_error) *out_error = "invalid RGSSAD v1/v2 entry name length";
                return false;
            }
            std::string name(name_len, '\0');
            if (!read_bytes_exact(ifs, name.data(), name_len)) {
                if (out_error) *out_error = "truncated RGSSAD v1/v2 entry name";
                return false;
            }
            for (std::uint32_t i = 0; i < name_len; ++i) {
                name[i] = static_cast<char>(
                    static_cast<std::uint8_t>(name[i]) ^
                    static_cast<std::uint8_t>(advance_key(magic) & 0xFFu));
            }
            if (!read_bytes_exact(ifs, u32_buf, 4)) {
                if (out_error) *out_error = "truncated RGSSAD v1/v2 entry size";
                return false;
            }
            const std::uint32_t data_size = read_u32_le(u32_buf) ^ advance_key(magic);
            const std::uint64_t cur = static_cast<std::uint64_t>(ifs.tellg());
            if (data_size > file_size - cur) {
                if (out_error) *out_error = "RGSSAD v1/v2 entry data exceeds archive bounds";
                return false;
            }

            RgssadEntry entry;
            entry.raw_path = std::move(name);
            entry.data.resize(data_size);
            if (data_size > 0 && !read_bytes_exact(ifs, entry.data.data(), data_size)) {
                if (out_error) *out_error = "truncated RGSSAD v1/v2 entry payload";
                return false;
            }
            decrypt_rgssad_payload(entry.data.data(), entry.data.size(), magic);
            out_entries.push_back(std::move(entry));
        }
        return true;
    }

    if (version == 3) {
        std::uint8_t u32_buf[4]{};
        if (!read_bytes_exact(ifs, u32_buf, 4)) {
            if (out_error) *out_error = "truncated RGSSAD v3 seed";
            return false;
        }
        const std::uint32_t key = read_u32_le(u32_buf) * 9u + 3u;

        struct TocItem {
            std::uint32_t offset = 0;
            std::uint32_t size = 0;
            std::uint32_t data_key = 0;
            std::string name;
        };
        std::vector<TocItem> toc;

        for (;;) {
            std::uint8_t entry_hdr[16]{};
            if (!read_bytes_exact(ifs, entry_hdr, sizeof(entry_hdr))) {
                if (out_error) *out_error = "truncated RGSSAD v3 directory entry";
                return false;
            }
            const std::uint32_t offset = read_u32_le(entry_hdr + 0) ^ key;
            if (offset == 0) {
                break;
            }
            const std::uint32_t size = read_u32_le(entry_hdr + 4) ^ key;
            const std::uint32_t data_key = read_u32_le(entry_hdr + 8) ^ key;
            const std::uint32_t name_len = read_u32_le(entry_hdr + 12) ^ key;
            if (name_len == 0 || name_len > 4096) {
                if (out_error) *out_error = "invalid RGSSAD v3 entry name length";
                return false;
            }
            std::string name(name_len, '\0');
            if (!read_bytes_exact(ifs, name.data(), name_len)) {
                if (out_error) *out_error = "truncated RGSSAD v3 entry name";
                return false;
            }
            for (std::uint32_t i = 0; i < name_len; ++i) {
                name[i] = static_cast<char>(
                    static_cast<std::uint8_t>(name[i]) ^
                    static_cast<std::uint8_t>((key >> ((i & 3u) * 8u)) & 0xFFu));
            }
            if (offset > file_size || size > file_size - offset) {
                if (out_error) *out_error = "RGSSAD v3 entry exceeds archive bounds";
                return false;
            }
            toc.push_back({offset, size, data_key, std::move(name)});
        }

        out_entries.reserve(toc.size());
        for (auto& item : toc) {
            ifs.seekg(static_cast<std::streamoff>(item.offset), std::ios::beg);
            RgssadEntry entry;
            entry.raw_path = std::move(item.name);
            entry.data.resize(item.size);
            if (item.size > 0 && !read_bytes_exact(ifs, entry.data.data(), item.size)) {
                if (out_error) *out_error = "truncated RGSSAD v3 entry payload";
                return false;
            }
            decrypt_rgssad_payload(entry.data.data(), entry.data.size(), item.data_key);
            out_entries.push_back(std::move(entry));
        }
        return true;
    }

    if (out_error) {
        *out_error = "unsupported RGSSAD version: " + std::to_string(version);
    }
    return false;
}

}  // namespace pxp_pack
