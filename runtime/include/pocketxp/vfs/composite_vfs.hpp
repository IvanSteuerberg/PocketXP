// SPDX-License-Identifier: MIT
#pragma once

#include <cstddef>
#include <string>
#include <vector>

#include "pocketxp/vfs/vfs.hpp"

namespace pocketxp {
namespace vfs {

// Priority-ordered overlay of several IVfs stores (e.g. `.pxp` archive first,
// then loose directory, then RGSSAD archive, then optional RTP data).
//
// Resolution is deterministic: mounts are consulted in the order they were
// added and the first store that provides a path wins. `list_prefix` merges
// every store and keeps the first occurrence of each normalized path.
class CompositeVfs final : public IVfs {
public:
    CompositeVfs() = default;
    ~CompositeVfs() override = default;
    CompositeVfs(const CompositeVfs&) = delete;
    CompositeVfs& operator=(const CompositeVfs&) = delete;

    // Appends a non-owning store at the end of the priority list. First
    // mounted has the highest priority. Null pointers and self-mounts (`store == this`) are rejected. The caller
    // must keep each store alive for as long as it is mounted.
    void mount(const IVfs* store);
    void clear() noexcept { mounts_.clear(); }
    std::size_t mount_count() const noexcept { return mounts_.size(); }

    bool exists(const std::string& path) const override;
    VfsError stat(const std::string& path, VfsEntry& out) const override;
    // Returns the winning mount so range reads respect the same overlay priority.
    VfsError stat_with_source(const std::string& path, VfsEntry& out, const IVfs*& source) const;
    VfsError read_file(const std::string& path, std::vector<std::uint8_t>& out) const override;
    std::vector<VfsEntry> list_prefix(const std::string& prefix) const override;
    std::string find_with_extensions(const std::string& logical_path,
                                     const std::vector<std::string>& extensions) const override;

private:
    std::vector<const IVfs*> mounts_;
};

}  // namespace vfs
}  // namespace pocketxp
