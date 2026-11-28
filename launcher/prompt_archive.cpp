#include "prompt_archive.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <fstream>
#include <limits>

#include <zlib.h>

namespace cfb::prompts {
namespace {

constexpr uint8_t kStorageMask = 0xF0, kStorageConstant = 0x30, kStoragePerRow = 0x50;
constexpr uint8_t kTypeMask = 0x0F, kTypeString = 0x0A, kTypeData = 0x0B;
constexpr size_t kTypeSizes[] = {1, 1, 2, 2, 4, 4, 8, 8, 4};
constexpr uint64_t kMaxSection = 64u << 20;
constexpr size_t kZzz1Chunk = 0x10000;

uint32_t Le32(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }
uint64_t Le64(const uint8_t* p) { return uint64_t(Le32(p)) | uint64_t(Le32(p + 4)) << 32; }
uint16_t Be16(const uint8_t* p) { return uint16_t(p[0] << 8 | p[1]); }
uint32_t Be32(const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | uint32_t(p[3]); }
void PutLe32(uint8_t* p, uint32_t v) {
    for (int i = 0; i < 4; ++i) p[i] = uint8_t(v >> (8 * i));
}

bool Fail(std::string* error, std::string why) {
    if (error) *error = std::move(why);
    return false;
}

bool IEquals(std::string_view a, std::string_view b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](unsigned char x, unsigned char y) {
               return std::tolower(x) == std::tolower(y);
           });
}

// The XOR CRI applies to some @UTF packets; it is its own inverse.
void CryptUtf(Bytes& packet) {
    uint32_t m = 0x5F;
    for (uint8_t& b : packet) {
        b ^= uint8_t(m);
        m = (m * 0x15) & 0xFF;
    }
}

uint64_t ReadNumber(const uint8_t* p, int type) {
    uint64_t v = 0;
    for (size_t i = 0; i < kTypeSizes[type]; ++i) v = v << 8 | p[i];
    return v;
}

bool WriteNumber(uint8_t* p, int type, uint64_t v) {
    const size_t size = kTypeSizes[type];
    if (size < 8 && v >> (size * 8)) return false;
    for (size_t i = 0; i < size; ++i) p[i] = uint8_t(v >> (8 * (size - 1 - i)));
    return true;
}

bool ReadRange(std::ifstream& in, uint64_t offset, uint64_t size, Bytes& out) {
    out.assign(size_t(size), 0);
    in.clear();
    in.seekg(std::streamoff(offset));
    in.read(reinterpret_cast<char*>(out.data()), std::streamsize(size));
    return in.gcount() == std::streamsize(size);
}

struct UtfTable {
    Bytes packet;
    bool encrypted = false;
    size_t strings = 0;
    std::vector<std::pair<std::string, uint8_t>> columns;
    std::vector<std::vector<std::pair<std::string, uint64_t>>> numbers;
    std::vector<std::vector<std::pair<std::string, std::string>>> texts;
    std::vector<std::vector<std::pair<std::string, CpkArchive::Field>>> fields;

    bool StringAt(uint64_t offset, std::string& out) const {
        if (offset >= packet.size() - strings) return false;
        const auto start = packet.begin() + std::ptrdiff_t(strings + offset);
        const auto end = std::find(start, packet.end(), uint8_t(0));
        if (end == packet.end()) return false;
        out.assign(start, end);
        return true;
    }

    bool Parse(Bytes bytes, std::string* error) {
        packet = std::move(bytes);
        if (packet.size() < 32) return Fail(error, "@UTF packet too short");
        if (std::memcmp(packet.data(), "@UTF", 4) != 0) {
            CryptUtf(packet);
            encrypted = true;
            if (std::memcmp(packet.data(), "@UTF", 4) != 0) return Fail(error, "not a @UTF table");
        }
        const uint8_t* p = packet.data();
        const uint64_t rows_at = uint64_t(Be32(p + 8)) + 8;
        strings = size_t(Be32(p + 12)) + 8;
        const uint16_t ncols = Be16(p + 24), row_len = Be16(p + 26);
        const uint32_t nrows = Be32(p + 28);
        if (strings > packet.size() || rows_at > packet.size() || nrows > (1u << 20) ||
            uint64_t(row_len) * nrows > packet.size() - rows_at) {
            return Fail(error, "@UTF offsets out of range");
        }
        size_t pos = 32;
        std::vector<std::pair<std::string, uint64_t>> constants;
        std::vector<std::pair<std::string, std::string>> constant_texts;
        const auto field_size = [](uint8_t flags) -> size_t {
            const int type = flags & kTypeMask;
            return type == kTypeString ? 4 : type == kTypeData ? 8 : type <= 8 ? kTypeSizes[type] : 0;
        };
        for (uint16_t c = 0; c < ncols; ++c) {
            if (pos + 5 > packet.size()) return Fail(error, "@UTF column table truncated");
            const uint8_t flags = p[pos];
            std::string name;
            if (!StringAt(Be32(p + pos + 1), name)) return Fail(error, "@UTF column name out of range");
            pos += 5;
            const size_t size = field_size(flags);
            if (!size) return Fail(error, "@UTF unknown column type");
            if ((flags & kStorageMask) == kStorageConstant) {
                if (pos + size > packet.size()) return Fail(error, "@UTF constant out of range");
                const int type = flags & kTypeMask;
                if (type <= 8) constants.emplace_back(name, ReadNumber(p + pos, type));
                pos += size;
            }
            columns.emplace_back(std::move(name), flags);
        }
        numbers.assign(nrows, constants);
        texts.assign(nrows, constant_texts);
        fields.assign(nrows, {});
        for (uint32_t r = 0; r < nrows; ++r) {
            size_t at = size_t(rows_at) + size_t(r) * row_len;
            const size_t end = at + row_len;
            for (const auto& [name, flags] : columns) {
                if ((flags & kStorageMask) != kStoragePerRow) continue;
                const size_t size = field_size(flags);
                if (at + size > end) return Fail(error, "@UTF row out of range");
                const int type = flags & kTypeMask;
                if (type == kTypeString) {
                    std::string text;
                    if (!StringAt(Be32(p + at), text)) return Fail(error, "@UTF string out of range");
                    texts[r].emplace_back(name, std::move(text));
                } else if (type <= 8) {
                    numbers[r].emplace_back(name, ReadNumber(p + at, type));
                    fields[r].emplace_back(name, CpkArchive::Field{at, type});
                }
                at += size;
            }
        }
        return true;
    }

    std::optional<uint64_t> Number(size_t row, std::string_view column) const {
        for (const auto& [name, value] : numbers[row]) {
            if (name == column) return value;
        }
        return std::nullopt;
    }
    std::string Text(size_t row, std::string_view column) const {
        for (const auto& [name, value] : texts[row]) {
            if (name == column) return value;
        }
        return {};
    }
};

bool ReadSection(std::ifstream& in, uint64_t length, uint64_t offset, const char* magic, UtfTable& table, std::string* error) {
    Bytes head;
    if (offset > length || length - offset < 16 || !ReadRange(in, offset, 16, head) || std::memcmp(head.data(), magic, 4) != 0) {
        return Fail(error, std::string("no ") + magic + "section");
    }
    const uint64_t size = Le64(head.data() + 8);
    if (size > kMaxSection || size > length - offset - 16) return Fail(error, std::string(magic) + "section out of range");
    Bytes packet;
    if (!ReadRange(in, offset + 16, size, packet)) return Fail(error, std::string(magic) + "section unreadable");
    return table.Parse(std::move(packet), error);
}

} // namespace

uint32_t Crc32(std::span<const uint8_t> bytes) {
    uLong crc = crc32(0L, Z_NULL, 0);
    for (size_t pos = 0; pos < bytes.size();) {
        const size_t chunk = std::min<size_t>(bytes.size() - pos, 1u << 30);
        crc = crc32(crc, bytes.data() + pos, uInt(chunk));
        pos += chunk;
    }
    return uint32_t(crc);
}

std::optional<Bytes> CrilaylaDecompress(std::span<const uint8_t> data, size_t max_size, std::string* error) {
    if (data.size() < 16 || std::memcmp(data.data(), "CRILAYLA", 8) != 0) {
        Fail(error, "not CRILAYLA");
        return std::nullopt;
    }
    const uint32_t out_size = Le32(data.data() + 8), header_off = Le32(data.data() + 12);
    if (uint64_t(16) + header_off + 0x100 > data.size() || uint64_t(out_size) + 0x100 > max_size) {
        Fail(error, "CRILAYLA truncated or too large");
        return std::nullopt;
    }
    Bytes out(size_t(out_size) + 0x100);
    std::memcpy(out.data(), data.data() + 16 + header_off, 0x100); // the first 0x100 bytes are stored raw
    const uint8_t* src = data.data() + 16;
    int64_t in_pos = int64_t(header_off) - 1;
    uint64_t bit_buf = 0;
    int bits_left = 0;
    bool underflow = false;
    const auto bits = [&](int n) -> uint32_t {
        while (bits_left < n && bits_left <= 56 && in_pos >= 0) {
            bit_buf = (bit_buf << 8) | src[in_pos--];
            bits_left += 8;
        }
        if (bits_left < n) {
            underflow = true;
            return 0;
        }
        bits_left -= n;
        return uint32_t((bit_buf >> bits_left) & ((uint64_t(1) << n) - 1));
    };
    int64_t out_pos = int64_t(out.size()) - 1;
    uint64_t written = 0;
    static constexpr int kLevels[] = {2, 3, 5, 8};
    while (written < out_size) {
        if (bits(1)) {
            const int64_t offset = int64_t(bits(13)) + 3;
            int64_t length = 3;
            for (int level = 0;;) {
                const int nbits = level < 4 ? kLevels[level] : 8;
                const uint32_t more = bits(nbits);
                length += more;
                if (more != (1u << nbits) - 1) break;
                if (level < 4) ++level;
            }
            if (underflow || out_pos - length + 1 < 0x100 || out_pos + offset >= int64_t(out.size())) {
                Fail(error, "CRILAYLA corrupt");
                return std::nullopt;
            }
            for (int64_t i = 0; i < length; ++i, --out_pos) out[size_t(out_pos)] = out[size_t(out_pos + offset)];
            written += uint64_t(length);
        } else {
            const uint32_t byte = bits(8);
            if (underflow || out_pos < 0x100) {
                Fail(error, "CRILAYLA corrupt");
                return std::nullopt;
            }
            out[size_t(out_pos--)] = uint8_t(byte);
            ++written;
        }
    }
    return out;
}

bool CpkArchive::Open(const std::filesystem::path& file, std::string* error) {
    std::ifstream in(file, std::ios::binary);
    if (!in) return Fail(error, "cannot open");
    in.seekg(0, std::ios::end);
    const std::streamoff end = in.tellg();
    if (end <= 0) return Fail(error, "empty");
    length_ = uint64_t(end);
    UtfTable header, toc;
    if (!ReadSection(in, length_, 0, "CPK ", header, error)) return false;
    if (header.numbers.size() != 1) return Fail(error, "unexpected CPK header");
    const uint64_t toc_offset = header.Number(0, "TocOffset").value_or(0);
    const uint64_t content_offset = header.Number(0, "ContentOffset").value_or(0);
    align_ = uint32_t(header.Number(0, "Align").value_or(0x800));
    if (!toc_offset) return Fail(error, "no table of contents");
    if (align_ == 0 || align_ > (1u << 20)) return Fail(error, "unsupported alignment");
    // A checked table of contents could not be rewritten.
    if (header.Number(0, "EnableTocCrc").value_or(0) || header.Number(0, "EnableFileCrc").value_or(0) ||
        header.Number(0, "ItocOffset").value_or(0) || header.Number(0, "EtocOffset").value_or(0)) {
        return Fail(error, "archive layout not supported");
    }
    if (!ReadSection(in, length_, toc_offset, "TOC ", toc, error)) return false;
    toc_pos_ = toc_offset + 16;
    const uint64_t toc_base = std::min<uint64_t>(toc_offset, 0x800);
    toc_base_ = content_offset ? std::min(content_offset, toc_base) : toc_base;
    entries_.clear();
    for (size_t r = 0; r < toc.numbers.size(); ++r) {
        CpkEntry e;
        const std::string dir = toc.Text(r, "DirName"), name = toc.Text(r, "FileName");
        e.path = dir.empty() ? name : dir + "/" + name;
        e.size = uint32_t(toc.Number(r, "FileSize").value_or(0));
        e.extract_size = uint32_t(toc.Number(r, "ExtractSize").value_or(e.size));
        e.offset = toc_base_ + toc.Number(r, "FileOffset").value_or(0);
        e.row = r;
        if (e.offset > length_ || e.size > length_ - e.offset) return Fail(error, e.path + " outside the archive");
        entries_.push_back(std::move(e));
    }
    toc_encrypted_ = toc.encrypted;
    toc_packet_ = std::move(toc.packet);
    toc_fields_ = std::move(toc.fields);
    file_ = file;
    return true;
}

const CpkEntry* CpkArchive::Find(std::string_view path) const {
    for (const CpkEntry& e : entries_) {
        if (IEquals(e.path, path)) return &e;
    }
    return nullptr;
}

std::optional<Bytes> CpkArchive::Read(const CpkEntry& entry, size_t max_size, std::string* error) const {
    if (entry.size > max_size || entry.extract_size > max_size) {
        Fail(error, entry.path + " too large");
        return std::nullopt;
    }
    std::ifstream in(file_, std::ios::binary);
    Bytes data;
    if (!in || !ReadRange(in, entry.offset, entry.size, data)) {
        Fail(error, "cannot read " + entry.path);
        return std::nullopt;
    }
    if (data.size() >= 8 && std::memcmp(data.data(), "CRILAYLA", 8) == 0) {
        std::optional<Bytes> out = CrilaylaDecompress(data, max_size, error);
        if (out && out->size() != entry.extract_size) {
            Fail(error, entry.path + " size mismatch");
            return std::nullopt;
        }
        return out;
    }
    if (entry.size != entry.extract_size) {
        Fail(error, entry.path + " compressed in an unknown way");
        return std::nullopt;
    }
    return data;
}

std::optional<ArchiveOverlay> CpkArchive::Overlay(std::span<const std::pair<std::string, const Bytes*>> replaced,
                                                  std::string* error) const {
    Bytes packet = toc_packet_;
    ArchiveOverlay overlay;
    uint64_t pos = length_;
    const auto set = [&](size_t row, std::string_view column, uint64_t value) {
        for (const auto& [name, field] : toc_fields_[row]) {
            if (name == column) return WriteNumber(packet.data() + field.pos, field.type, value);
        }
        return false;
    };
    for (const auto& [path, data] : replaced) {
        const CpkEntry* entry = Find(path);
        if (!entry || !data) {
            Fail(error, "no " + path + " in the archive");
            return std::nullopt;
        }
        if (pos > std::numeric_limits<uint64_t>::max() - align_ - data->size()) {
            Fail(error, "archive too large");
            return std::nullopt;
        }
        pos = (pos + align_ - 1) / align_ * align_;
        if (!set(entry->row, "FileOffset", pos - toc_base_) || !set(entry->row, "FileSize", data->size()) ||
            !set(entry->row, "ExtractSize", data->size())) {
            Fail(error, path + ": table of contents field does not fit");
            return std::nullopt;
        }
        overlay.patches.push_back({pos, *data, entry->path});
        pos += data->size();
    }
    if (toc_encrypted_) CryptUtf(packet);
    overlay.patches.push_back({toc_pos_, std::move(packet), {}});
    overlay.length = pos;
    return overlay;
}

const Member* FindMember(const std::vector<Member>& members, std::string_view name) {
    for (const Member& m : members) {
        if (IEquals(m.name, name)) return &m;
    }
    return nullptr;
}

std::optional<std::vector<Member>> PacMembers(std::span<const uint8_t> pac, std::string* error) {
    std::vector<Member> members;
    size_t pos = 0;
    while (pos + 256 <= pac.size()) {
        const uint8_t* p = pac.data() + pos;
        const size_t name_len = size_t(std::find(p, p + 252, uint8_t(0)) - p);
        if (name_len == 0) break;
        const uint32_t size = Le32(p + 252);
        if (name_len == 252 || size > pac.size() - pos - 256) {
            Fail(error, "PAC record out of range");
            return std::nullopt;
        }
        members.push_back({std::string(reinterpret_cast<const char*>(p), name_len), pos + 256, size});
        pos = (pos + 256 + size + 63) & ~size_t(63);
    }
    if (members.empty()) {
        Fail(error, "empty PAC");
        return std::nullopt;
    }
    return members;
}

std::optional<std::vector<Member>> ApkMembers(std::span<const uint8_t> apk, std::string* error) {
    if (apk.size() < 16 || Le32(apk.data()) != 0x20000) {
        Fail(error, "not an APK");
        return std::nullopt;
    }
    const uint32_t count = Le32(apk.data() + 4), table = Le32(apk.data() + 8);
    if (count == 0 || count > 4096 || table < 16 || table > apk.size() || uint64_t(count) * 0xB0 > apk.size() - table) {
        Fail(error, "APK table out of range");
        return std::nullopt;
    }
    std::vector<Member> members;
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t* e = apk.data() + table + size_t(i) * 0xB0;
        const size_t name_len = size_t(std::find(e, e + 0x80, uint8_t(0)) - e);
        const uint32_t size = Le32(e + 0x80), offset = Le32(e + 0x98);
        if (name_len == 0x80 || offset > apk.size() || size > apk.size() - offset) {
            Fail(error, "APK member out of range");
            return std::nullopt;
        }
        members.push_back({std::string(reinterpret_cast<const char*>(e), name_len), offset, size});
    }
    return members;
}

std::optional<Bytes> ApkReplace(std::span<const uint8_t> apk, std::string_view member, std::span<const uint8_t> stored,
                                std::string* error) {
    std::optional<std::vector<Member>> members = ApkMembers(apk, error);
    if (!members) return std::nullopt;
    const uint32_t table = Le32(apk.data() + 8);
    size_t data_start = table + members->size() * 0xB0;
    for (const Member& m : *members) data_start = std::min(data_start, m.offset);
    Bytes out(apk.begin(), apk.begin() + std::ptrdiff_t(data_start));
    bool found = false;
    for (size_t i = 0; i < members->size(); ++i) {
        const Member& m = (*members)[i];
        const bool target = IEquals(m.name, member);
        found = found || target;
        const std::span<const uint8_t> bytes = target ? stored : apk.subspan(m.offset, m.size);
        if (out.size() > 0xFFFFFFFFu || bytes.size() > 0xFFFFFFFFu) {
            Fail(error, "APK too large");
            return std::nullopt;
        }
        uint8_t* e = out.data() + table + i * 0xB0;
        PutLe32(e + 0x80, uint32_t(bytes.size()));
        PutLe32(e + 0x98, uint32_t(out.size()));
        out.insert(out.end(), bytes.begin(), bytes.end());
    }
    if (!found) {
        Fail(error, "no " + std::string(member) + " in the APK");
        return std::nullopt;
    }
    return out;
}

bool IsZzz1(std::span<const uint8_t> data) { return data.size() >= 0x20 && std::memcmp(data.data(), "ZZZ1", 4) == 0; }

std::optional<Bytes> Zzz1Decompress(std::span<const uint8_t> data, size_t max_size, std::string* error) {
    if (!IsZzz1(data) || Le32(data.data() + 4) != 1 || Le32(data.data() + 8) != kZzz1Chunk) {
        Fail(error, "not ZZZ1");
        return std::nullopt;
    }
    const uint32_t size = Le32(data.data() + 12), chunks = Le32(data.data() + 16);
    if (size > max_size || chunks != (size + kZzz1Chunk - 1) / kZzz1Chunk || uint64_t(chunks) * 16 > data.size() - 0x20) {
        Fail(error, "ZZZ1 header out of range");
        return std::nullopt;
    }
    const size_t base = 0x20 + size_t(chunks) * 16;
    Bytes out(size);
    for (uint32_t i = 0; i < chunks; ++i) {
        const uint32_t stored = Le32(data.data() + 0x20 + i * 16), offset = Le32(data.data() + 0x24 + i * 16);
        const size_t want = std::min<size_t>(kZzz1Chunk, size - size_t(i) * kZzz1Chunk);
        if (offset > data.size() - base || stored > data.size() - base - offset) {
            Fail(error, "ZZZ1 chunk out of range");
            return std::nullopt;
        }
        uLongf got = uLongf(want);
        if (uncompress(out.data() + size_t(i) * kZzz1Chunk, &got, data.data() + base + offset, uLong(stored)) != Z_OK ||
            got != want) {
            Fail(error, "ZZZ1 chunk corrupt");
            return std::nullopt;
        }
    }
    return out;
}

Bytes Zzz1Compress(std::span<const uint8_t> data) {
    const uint32_t chunks = uint32_t((data.size() + kZzz1Chunk - 1) / kZzz1Chunk);
    Bytes table(size_t(chunks) * 16, 0), body;
    for (uint32_t i = 0; i < chunks; ++i) {
        const size_t size = std::min<size_t>(kZzz1Chunk, data.size() - size_t(i) * kZzz1Chunk);
        uLongf bound = compressBound(uLong(size));
        Bytes chunk(bound);
        compress2(chunk.data(), &bound, data.data() + size_t(i) * kZzz1Chunk, uLong(size), Z_BEST_COMPRESSION);
        PutLe32(table.data() + i * 16, uint32_t(bound));
        PutLe32(table.data() + i * 16 + 4, uint32_t(body.size()));
        body.insert(body.end(), chunk.begin(), chunk.begin() + std::ptrdiff_t(bound));
    }
    Bytes out(0x20, 0);
    std::memcpy(out.data(), "ZZZ1", 4);
    PutLe32(out.data() + 4, 1);
    PutLe32(out.data() + 8, uint32_t(kZzz1Chunk));
    PutLe32(out.data() + 12, uint32_t(data.size()));
    PutLe32(out.data() + 16, chunks);
    PutLe32(out.data() + 20, uint32_t(body.size()));
    out.insert(out.end(), table.begin(), table.end());
    out.insert(out.end(), body.begin(), body.end());
    return out;
}

std::optional<DdsInfo> ReadDds(std::span<const uint8_t> dds, std::string* error) {
    if (dds.size() < 128 || std::memcmp(dds.data(), "DDS ", 4) != 0 || Le32(dds.data() + 4) != 124) {
        Fail(error, "not a DDS");
        return std::nullopt;
    }
    DdsInfo info;
    info.height = Le32(dds.data() + 12);
    info.width = Le32(dds.data() + 16);
    info.mips = Le32(dds.data() + 28);
    std::memcpy(info.fourcc, dds.data() + 84, 4);
    if (info.width == 0 || info.height == 0 || info.width > 8192 || info.height > 8192) {
        Fail(error, "DDS size out of range");
        return std::nullopt;
    }
    return info;
}

std::optional<std::pair<size_t, size_t>> SpdTexture(std::span<const uint8_t> spd, uint32_t id, std::string* error) {
    if (spd.size() < 0x20 || std::memcmp(spd.data(), "SPR0", 4) != 0) {
        Fail(error, "not an SPR0 sheet");
        return std::nullopt;
    }
    const uint32_t textures = uint32_t(spd[0x14] | spd[0x15] << 8), table = Le32(spd.data() + 0x18);
    if (table > spd.size() || uint64_t(textures) * 0x30 > spd.size() - table) {
        Fail(error, "SPR0 texture table out of range");
        return std::nullopt;
    }
    for (uint32_t i = 0; i < textures; ++i) {
        const uint8_t* e = spd.data() + table + size_t(i) * 0x30;
        if (Le32(e) != id) continue;
        const uint32_t offset = Le32(e + 8), size = Le32(e + 12);
        if (offset > spd.size() || size > spd.size() - offset) break;
        return std::pair<size_t, size_t>(offset, size);
    }
    Fail(error, "no texture " + std::to_string(id) + " in the sheet");
    return std::nullopt;
}

} // namespace cfb::prompts
