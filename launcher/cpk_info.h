// Read-only metadata of a CRI CPK archive: the CPK header and the TOC table, never an entry's data. Built on the @UTF
// table reader of Dragon's Crown Pro PC's cpk_patch.cpp, with every offset, size and count bounded.
#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace cfb {

inline constexpr uint64_t kMaxCpkSection = 16ull << 20;
inline constexpr uint64_t kMaxCpkRows = 65536;

struct CpkEntryInfo {
    std::string dir, name;
    uint64_t size = 0, extract_size = 0;
};

struct CpkInfo {
    std::string error; // why it is not a CPK this reader understands; empty when it is
    bool header_encrypted = false, toc_encrypted = false;
    std::optional<uint64_t> version, revision, files, align, toc_offset, itoc_offset, etoc_offset, gtoc_offset,
        content_offset;
    std::string tool_version;
    std::vector<CpkEntryInfo> entries; // the TOC rows
    bool ok() const { return error.empty(); }
};

// `read` fills `out` with [offset, offset + length) of the archive, false when it cannot.
using CpkRangeReader = std::function<bool(uint64_t offset, uint64_t length, std::vector<uint8_t>& out)>;
CpkInfo ReadCpkInfo(uint64_t archive_size, const CpkRangeReader& read);

} // namespace cfb
