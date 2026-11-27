// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// Adapted from shadPS4 d339b3f7 (the parent of be22674f, which removed it); see pkg_extract.h.
#include "pkg_extract.h"

#include <zlib.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <fstream>
#include <vector>

#include "crypto.h"
#include "pkg_keys.h"
#include "utf8.h"

namespace cfb {
namespace {

namespace fs = std::filesystem;
using Bytes = std::vector<uint8_t>;

constexpr uint32_t kPkgMagic = 0x7F434E54;
constexpr uint32_t kPfscMagic = 0x43534650; // "PFSC"
constexpr uint32_t kEntryKeys = 0x10, kImageKey = 0x20, kParamSfo = 0x1000;
// Lower ids are the package's own digests and keys, not game files.
constexpr uint32_t kFirstMetadataEntry = 0x400;
constexpr uint32_t kEntryEncrypted = 0x80000000;
constexpr uint32_t kFakeImageKeyIndex = 3;
constexpr size_t kMaxEntries = 4096;
constexpr uint32_t kMaxSfoSize = 1u << 20;
constexpr uint64_t kXtsSector = 0x1000;
constexpr uint64_t kBlockSize = 0x10000;
constexpr size_t kInodeSize = 0xA8;
constexpr uint64_t kChunkBlocks = 256;
constexpr int32_t kPfsFile = 2, kPfsDir = 3;

struct RsaKeyset {
    const uint8_t* modulus;
    const uint8_t* prime1;
    const uint8_t* prime2;
};
constexpr RsaKeyset kFakeKeyset{pkg_keys::kFakeKeysetModulus, pkg_keys::kFakeKeysetPrime1, pkg_keys::kFakeKeysetPrime2};
constexpr RsaKeyset kPkgDerivedKey3Keyset{pkg_keys::kPkgDerivedKey3KeysetModulus, pkg_keys::kPkgDerivedKey3KeysetPrime1,
                                          pkg_keys::kPkgDerivedKey3KeysetPrime2};

// pkg_type.cpp's names for the metadata entries a game package carries; others are written under their number.
constexpr struct {
    uint32_t id;
    const char* name;
} kEntryNames[] = {
    {0x0400, "license.dat"},
    {0x0401, "license.info"},
    {0x0402, "nptitle.dat"},
    {0x0403, "npbind.dat"},
    {0x0404, "selfinfo.dat"},
    {0x0406, "imageinfo.dat"},
    {0x0407, "target-deltainfo.dat"},
    {0x0408, "origin-deltainfo.dat"},
    {0x0409, "psreserved.dat"},
    {0x1000, "param.sfo"},
    {0x1001, "playgo-chunk.dat"},
    {0x1002, "playgo-chunk.sha"},
    {0x1003, "playgo-manifest.xml"},
    {0x1004, "pronunciation.xml"},
    {0x1005, "pronunciation.sig"},
    {0x1006, "pic1.png"},
    {0x1007, "pubtoolinfo.dat"},
    {0x1008, "app/playgo-chunk.dat"},
    {0x1009, "app/playgo-chunk.sha"},
    {0x100A, "app/playgo-manifest.xml"},
    {0x100B, "shareparam.json"},
    {0x100C, "shareoverlayimage.png"},
    {0x100D, "save_data.png"},
    {0x100E, "shareprivacyguardimage.png"},
    {0x1200, "icon0.png"},
    {0x1220, "pic0.png"},
    {0x1240, "snd0.at9"},
    {0x1280, "icon0.dds"},
    {0x12A0, "pic0.dds"},
    {0x12C0, "pic1.dds"},
    {0x1400, "trophy/trophy00.trp"},
};

// pfs.h
constexpr uint16_t kPfsSigned = 0x1, kPfsIs64Bit = 0x2;
constexpr uint32_t kInodeCompressed = 0x1;

struct PfsHeader {
    int64_t version, magic, id;
    uint8_t fmode, clean, read_only, rsv;
    uint16_t mode;
    int16_t unk1;
    int32_t block_size, n_backup;
    int64_t n_block, dinode_count, nd_block, dinode_block_count, superroot_ino;
};
static_assert(sizeof(PfsHeader) == 0x50);

struct PfscHeader {
    int32_t magic, unk4, unk8, block_sz;
    int64_t block_sz2, block_offsets;
    uint64_t data_start;
    int64_t data_length;
};
static_assert(sizeof(PfscHeader) == 0x30);

struct Inode {
    uint16_t mode, nlink;
    uint32_t flags;
    int64_t size, size_compressed;
    int64_t time_sec[4];
    uint32_t time_nsec[4];
    uint32_t uid, gid;
    uint64_t unk1, unk2;
    uint32_t blocks, loc;
};
static_assert(sizeof(Inode) == 0x68);

struct DirentHeader {
    int32_t ino, type, namelen, entsize;
};

struct Entry {
    uint32_t id, flags1, flags2, offset, size;
    uint8_t raw[32];
};

struct Item {
    std::string path;
    uint32_t inode;
    int32_t type;
};

uint32_t Be32(const uint8_t* p) {
    return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];
}

uint64_t Be64(const uint8_t* p) {
    return uint64_t(Be32(p)) << 32 | Be32(p + 4);
}

PackageResult Fail(PackageResult::Code code, std::string detail) {
    return {code, std::move(detail)};
}

std::string EntryName(uint32_t id) {
    for (const auto& entry : kEntryNames) {
        if (entry.id == id) {
            return entry.name;
        }
    }
    return std::to_string(id);
}

bool IsSafeName(const std::string& name) {
    if (name.empty() || name == "." || name == "..") {
        return false;
    }
    return std::none_of(name.begin(), name.end(), [](char c) {
        return static_cast<unsigned char>(c) < 0x20 || c == '/' || c == '\\' || c == ':';
    });
}

using crypto::AesKey;
using crypto::AesMode;

// RSAES-PKCS1-v1_5 with a 2048-bit private key; the message starts with the 32-byte key it carries.
bool RsaDecrypt(const RsaKeyset& keyset, const uint8_t* cipher, std::array<uint8_t, 32>& out) {
    Bytes plain;
    if (!crypto::RsaDecryptPkcs1(keyset.modulus, keyset.prime1, keyset.prime2, cipher, plain) || plain.size() < out.size()) {
        return false;
    }
    std::copy_n(plain.begin(), out.size(), out.begin());
    return true;
}

// AES-128-CBC with the IV and key from SHA-256(entry || dk3), in place. A partial last block stays as it is.
bool DecryptWithIvKey(const uint8_t (&ivkey)[32], uint8_t* data, size_t size) {
    const size_t whole = size & ~size_t(15);
    if (whole == 0) {
        return true;
    }
    AesKey key;
    if (!key.Init(AesMode::kCbc, ivkey + 16)) {
        return false;
    }
    uint8_t iv[16];
    std::memcpy(iv, ivkey, sizeof(iv));
    return key.Decrypt(data, whole, iv);
}

bool WriteWholeFile(const fs::path& path, const uint8_t* data, size_t size) {
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    return file && file.write(reinterpret_cast<const char*>(data), std::streamsize(size)).flush();
}

} // namespace

struct Package::Impl {
    std::ifstream file;
    uint64_t file_size = 0;
    std::string content_id, sfo;
    std::vector<Entry> entries;
    uint64_t pfs_offset = 0, pfs_size = 0, pfs_cache_size = 0;
    std::array<uint8_t, 32> dk3{}, ekpfs{};
    AesKey data_key, tweak_key;
    uint64_t pfsc_offset = 0, num_blocks = 0;
    std::vector<uint64_t> sector_map;
    std::vector<Inode> inodes;
    std::vector<Item> items;
    uint64_t total = 0;
    size_t files = 0;
    Bytes buffer, mask, tweaks;

    const Entry* Find(uint32_t id) const {
        for (const Entry& entry : entries) {
            if (entry.id == id) {
                return &entry;
            }
        }
        return nullptr;
    }

    bool ReadAt(uint64_t offset, void* data, size_t size) {
        if (offset > file_size || size > file_size - offset) {
            return false;
        }
        file.clear();
        file.seekg(std::streamoff(offset));
        return file.read(static_cast<char*>(data), std::streamsize(size)).gcount() == std::streamsize(size);
    }

    bool IvKey(const Entry& entry, uint8_t (&ivkey)[32]) const {
        uint8_t input[64];
        std::memcpy(input, entry.raw, 32);
        std::memcpy(input + 32, dk3.data(), 32);
        return crypto::Sha256(input, sizeof(input), ivkey);
    }

    // The outer PFS image: AES-XTS over 0x1000-byte sectors numbered from the start of the image (decryptPFS), with
    // the tweaks of a whole read computed first so CNG decrypts the read in one call.
    const uint8_t* ReadPfs(uint64_t offset, uint64_t size) {
        const uint64_t start = offset & ~(kXtsSector - 1);
        const uint64_t end = (offset + size + kXtsSector - 1) & ~(kXtsSector - 1);
        if (end > pfs_size || end <= start) {
            return nullptr;
        }
        const size_t length = size_t(end - start), sectors = length / kXtsSector;
        buffer.resize(length);
        mask.resize(length);
        tweaks.assign(sectors * 16, 0);
        if (!ReadAt(pfs_offset + start, buffer.data(), length)) {
            return nullptr;
        }
        for (size_t s = 0; s < sectors; ++s) {
            const uint64_t sector = start / kXtsSector + s;
            std::memcpy(&tweaks[s * 16], &sector, sizeof(sector));
        }
        if (!tweak_key.Encrypt(tweaks.data(), tweaks.size())) {
            return nullptr;
        }
        for (size_t s = 0; s < sectors; ++s) {
            uint64_t low, high;
            std::memcpy(&low, &tweaks[s * 16], 8);
            std::memcpy(&high, &tweaks[s * 16 + 8], 8);
            for (size_t block = 0; block < kXtsSector; block += 16) {
                std::memcpy(&mask[s * kXtsSector + block], &low, 8);
                std::memcpy(&mask[s * kXtsSector + block + 8], &high, 8);
                // xtsMult: the tweak times x in GF(2^128).
                const uint64_t carry = high >> 63;
                high = high << 1 | low >> 63;
                low = low << 1 ^ (carry ? 0x87 : 0);
            }
        }
        for (size_t i = 0; i < length; ++i) {
            buffer[i] ^= mask[i];
        }
        if (!data_key.Decrypt(buffer.data(), length)) {
            return nullptr;
        }
        for (size_t i = 0; i < length; ++i) {
            buffer[i] ^= mask[i];
        }
        return buffer.data() + (offset - start);
    }

    // Inner PFS blocks [first, first + count): zlib when shorter than a block, stored otherwise (DecompressPFSC).
    bool ReadBlocks(uint64_t first, uint64_t count, Bytes& out) {
        if (count == 0 || first > num_blocks || count > num_blocks - first) {
            return false;
        }
        const uint64_t low = sector_map[first], high = sector_map[first + count];
        if (high < low) {
            return false;
        }
        const uint8_t* data = ReadPfs(pfsc_offset + low, high - low);
        if (!data) {
            return false;
        }
        out.assign(size_t(count * kBlockSize), 0);
        for (uint64_t b = 0; b < count; ++b) {
            const uint64_t from = sector_map[first + b], to = sector_map[first + b + 1];
            if (to < from || to - from > kBlockSize) {
                return false;
            }
            uint8_t* dest = out.data() + b * kBlockSize;
            if (to - from == kBlockSize) {
                std::memcpy(dest, data + (from - low), kBlockSize);
                continue;
            }
            uLongf length = kBlockSize;
            if (uncompress(dest, &length, data + (from - low), uLong(to - from)) != Z_OK) {
                return false;
            }
        }
        return true;
    }

    const Item* FindFile(const std::string& path) const {
        const auto item = std::lower_bound(items.begin(), items.end(), path,
                                           [](const Item& a, const std::string& b) { return a.path < b; });
        return item != items.end() && item->path == path && item->type == kPfsFile && item->inode < inodes.size()
                   ? &*item
                   : nullptr;
    }

    // Bytes [offset, offset + length) of a file, a chunk of blocks at a time; `progress` returns false to cancel.
    PackageResult ReadRange(const Item& item, uint64_t offset, uint64_t length, Bytes& out,
                            const std::function<bool(uint64_t done, uint64_t total)>& progress) {
        const Inode& node = inodes[item.inode];
        out.clear();
        if (node.size < 0 || offset > uint64_t(node.size) || length > uint64_t(node.size) - offset) {
            return Fail(PackageResult::kIncomplete, "range outside " + item.path);
        }
        out.reserve(size_t(length));
        Bytes chunk;
        uint64_t at = offset;
        while (out.size() < length) {
            const uint64_t block = at / kBlockSize;
            if (block >= node.blocks) {
                out.clear();
                return Fail(PackageResult::kReadFailed, item.path + " lies outside its blocks");
            }
            if (!ReadBlocks(node.loc + block, std::min<uint64_t>(kChunkBlocks, node.blocks - block), chunk)) {
                out.clear();
                return Fail(PackageResult::kReadFailed, "cannot read " + item.path);
            }
            const uint64_t skip = at - block * kBlockSize;
            const uint64_t take = std::min<uint64_t>(length - out.size(), chunk.size() - skip);
            out.insert(out.end(), chunk.begin() + std::ptrdiff_t(skip), chunk.begin() + std::ptrdiff_t(skip + take));
            at += take;
            if (progress && !progress(out.size(), length)) {
                out.clear();
                return Fail(PackageResult::kCancelled, {});
            }
        }
        return {};
    }

    bool ReadDir(uint32_t ino, std::vector<Item>& out) {
        if (ino >= inodes.size()) {
            return false;
        }
        Bytes data;
        if (!ReadBlocks(inodes[ino].loc, inodes[ino].blocks, data)) {
            return false;
        }
        for (size_t block = 0; block < data.size(); block += kBlockSize) {
            const size_t end = block + kBlockSize;
            for (size_t at = block; at + sizeof(DirentHeader) <= end;) {
                DirentHeader dirent;
                std::memcpy(&dirent, &data[at], sizeof(dirent));
                if (dirent.ino == 0 || dirent.entsize <= 0) {
                    break;
                }
                if (dirent.namelen < 0 || size_t(dirent.namelen) > end - at - sizeof(dirent)) {
                    return false;
                }
                out.push_back({std::string(reinterpret_cast<const char*>(&data[at + sizeof(dirent)]),
                                           size_t(dirent.namelen)),
                               uint32_t(dirent.ino), dirent.type});
                at += size_t(dirent.entsize);
            }
        }
        return true;
    }
};

Package::Package() : impl_(std::make_unique<Impl>()) {}
Package::~Package() = default;

std::vector<PackageEntryInfo> Package::Entries() const {
    std::vector<PackageEntryInfo> entries;
    for (const Entry& entry : impl_->entries) {
        entries.push_back({entry.id, EntryName(entry.id), entry.size, (entry.flags1 & kEntryEncrypted) != 0});
    }
    return entries;
}

uint64_t Package::file_size() const {
    return impl_->file_size;
}

std::vector<PackageFile> Package::Files() const {
    std::vector<PackageFile> files;
    for (const Item& item : impl_->items) {
        if (item.type == kPfsFile && item.inode < impl_->inodes.size()) {
            files.push_back({item.path, uint64_t(std::max<int64_t>(impl_->inodes[item.inode].size, 0))});
        }
    }
    return files;
}

PackageResult Package::ReadFile(const std::string& path, uint64_t max_bytes, std::vector<uint8_t>& out,
                                const std::function<bool(uint64_t done, uint64_t total)>& progress) {
    out.clear();
    const Item* item = impl_->FindFile(path);
    if (!item) {
        return Fail(PackageResult::kIncomplete, path + " is not in the package");
    }
    const int64_t size = impl_->inodes[item->inode].size;
    if (size < 0 || uint64_t(size) > max_bytes) {
        return Fail(PackageResult::kIncomplete, path + " is larger than " + std::to_string(max_bytes) + " bytes");
    }
    return impl_->ReadRange(*item, 0, uint64_t(size), out, progress);
}

PackageResult Package::ReadFileRange(const std::string& path, uint64_t offset, uint64_t length,
                                     std::vector<uint8_t>& out) {
    out.clear();
    const Item* item = impl_->FindFile(path);
    if (!item) {
        return Fail(PackageResult::kIncomplete, path + " is not in the package");
    }
    return impl_->ReadRange(*item, offset, length, out, {});
}

const std::string& Package::content_id() const {
    return impl_->content_id;
}
const std::string& Package::sfo() const {
    return impl_->sfo;
}
uint64_t Package::total_bytes() const {
    return impl_->total;
}
size_t Package::file_count() const {
    return impl_->files;
}

PackageResult Package::Open(const fs::path& path) {
    Impl& p = *impl_;
    std::error_code ec;
    p.file_size = fs::file_size(path, ec);
    p.file.open(path, std::ios::binary);
    if (ec || !p.file) {
        return Fail(PackageResult::kReadFailed, "cannot open " + Utf8(path));
    }
    uint8_t header[0x1000];
    if (p.file_size < sizeof(header) || !p.ReadAt(0, header, sizeof(header)) || Be32(header) != kPkgMagic) {
        return Fail(PackageResult::kNotPackage, Utf8(path));
    }
    const char* content_id = reinterpret_cast<const char*>(header + 0x40);
    p.content_id.assign(content_id, strnlen(content_id, 0x24));
    const uint32_t entry_count = Be32(header + 0x10), table_offset = Be32(header + 0x18);
    const uint64_t content_offset = Be64(header + 0x30), content_size = Be64(header + 0x38);
    p.pfs_offset = Be64(header + 0x410);
    p.pfs_size = Be64(header + 0x418);
    const uint64_t pkg_size = Be64(header + 0x430);
    p.pfs_cache_size = Be32(header + 0x43C);

    // A download that stopped early is shorter than the size the header records.
    if (pkg_size > p.file_size) {
        return Fail(PackageResult::kIncomplete,
                    "package has " + std::to_string(p.file_size) + " of " + std::to_string(pkg_size) + " bytes");
    }
    if (content_offset + content_size > pkg_size || p.pfs_offset > p.file_size ||
        p.pfs_size > p.file_size - p.pfs_offset || entry_count > kMaxEntries) {
        return Fail(PackageResult::kReadFailed, "inconsistent package header");
    }

    Bytes table(size_t(entry_count) * 32);
    if (!p.ReadAt(table_offset, table.data(), table.size())) {
        return Fail(PackageResult::kReadFailed, "cannot read the entry table");
    }
    for (uint32_t i = 0; i < entry_count; ++i) {
        const uint8_t* raw = &table[size_t(i) * 32];
        Entry entry{Be32(raw), Be32(raw + 8), Be32(raw + 12), Be32(raw + 16), Be32(raw + 20), {}};
        std::memcpy(entry.raw, raw, sizeof(entry.raw));
        if (uint64_t(entry.offset) + entry.size > p.file_size) {
            return Fail(PackageResult::kReadFailed, "entry " + std::to_string(entry.id) + " is outside the package");
        }
        p.entries.push_back(entry);
    }
    const Entry* sfo = p.Find(kParamSfo);
    if (!sfo) {
        return Fail(PackageResult::kNotPackage, "package has no param.sfo");
    }
    if (sfo->size > kMaxSfoSize) {
        return Fail(PackageResult::kReadFailed, "param.sfo is " + std::to_string(sfo->size) + " bytes");
    }
    p.sfo.resize(sfo->size);
    if (!p.ReadAt(sfo->offset, p.sfo.data(), p.sfo.size())) {
        return Fail(PackageResult::kReadFailed, "cannot read param.sfo");
    }
    return {};
}

PackageResult Package::LoadFiles() {
    Impl& p = *impl_;
    const Entry* keys = p.Find(kEntryKeys);
    const Entry* image_key = p.Find(kImageKey);
    if (!keys || !image_key || keys->size < 32 + 7 * 32 + 4 * 256 || image_key->size < 256) {
        return Fail(PackageResult::kUnsupported, "package has no key entries");
    }
    const uint32_t key_index = (image_key->flags2 >> 12) & 0xF;
    if (key_index != kFakeImageKeyIndex) {
        return Fail(PackageResult::kUnsupported, "image key index " + std::to_string(key_index) + ", not a fake package");
    }

    // ENTRY_KEYS: a seed digest, 7 digests and 7 RSA-encrypted keys, of which the fourth is dk3.
    uint8_t key3[256];
    if (!p.ReadAt(keys->offset + 32 + 7 * 32 + 3 * 256, key3, sizeof(key3)) ||
        !RsaDecrypt(kPkgDerivedKey3Keyset, key3, p.dk3)) {
        return Fail(PackageResult::kUnsupported, "cannot decrypt dk3");
    }
    uint8_t image_key_data[256], ivkey[32];
    if (!p.ReadAt(image_key->offset, image_key_data, sizeof(image_key_data)) || !p.IvKey(*image_key, ivkey) ||
        !DecryptWithIvKey(ivkey, image_key_data, sizeof(image_key_data)) ||
        !RsaDecrypt(kFakeKeyset, image_key_data, p.ekpfs)) {
        return Fail(PackageResult::kUnsupported, "cannot decrypt the image key");
    }

    // PfsGenCryptoKey: HMAC-SHA256(ekpfs, 1 || seed) is the tweak key, then the data key.
    uint8_t input[20], digest[32];
    const uint32_t index = 1;
    std::memcpy(input, &index, sizeof(index));
    if (!p.ReadAt(p.pfs_offset + 0x370, input + 4, 16)) {
        return Fail(PackageResult::kReadFailed, "cannot read the PFS seed");
    }
    if (!crypto::HmacSha256(p.ekpfs.data(), p.ekpfs.size(), input, sizeof(input), digest) ||
        !p.tweak_key.Init(AesMode::kEcb, digest) || !p.data_key.Init(AesMode::kEcb, digest + 16)) {
        return Fail(PackageResult::kUnsupported, "cannot create the PFS keys");
    }

    // GetPFSCOffset: the compressed image starts on a 0x10000 boundary after the outer header.
    const uint64_t limit = std::min(p.pfs_size, p.pfs_cache_size * 2);
    for (uint64_t at = 0x20000; at + 4 <= limit && !p.pfsc_offset; at += 0x10000) {
        const uint8_t* magic = p.ReadPfs(at, 4);
        if (!magic) {
            return Fail(PackageResult::kReadFailed, "cannot read the PFS image");
        }
        if (uint32_t value; std::memcpy(&value, magic, 4), value == kPfscMagic) {
            p.pfsc_offset = at;
        }
    }
    if (!p.pfsc_offset) {
        return Fail(PackageResult::kUnsupported, "no PFSC image (wrong keys?)");
    }
    PfscHeader pfsc;
    const uint8_t* pfsc_data = p.ReadPfs(p.pfsc_offset, sizeof(pfsc));
    if (!pfsc_data) {
        return Fail(PackageResult::kReadFailed, "cannot read the PFSC header");
    }
    std::memcpy(&pfsc, pfsc_data, sizeof(pfsc));
    if (pfsc.block_sz2 != int64_t(kBlockSize) || pfsc.data_length <= 0 || pfsc.block_offsets < 0) {
        return Fail(PackageResult::kUnsupported, "unexpected PFSC header");
    }
    p.num_blocks = uint64_t(pfsc.data_length) / kBlockSize;
    const uint8_t* map = p.ReadPfs(p.pfsc_offset + uint64_t(pfsc.block_offsets), (p.num_blocks + 1) * 8);
    if (!map) {
        return Fail(PackageResult::kReadFailed, "cannot read the PFSC block map");
    }
    p.sector_map.resize(p.num_blocks + 1);
    std::memcpy(p.sector_map.data(), map, p.sector_map.size() * 8);

    // The inner PFS: its header, the 0xA8-byte inodes that follow, then the directories from the super-root.
    Bytes block;
    if (!p.ReadBlocks(0, 1, block)) {
        return Fail(PackageResult::kReadFailed, "cannot read the PFS header");
    }
    PfsHeader header;
    std::memcpy(&header, block.data(), sizeof(header));
    if (header.block_size != int32_t(kBlockSize) || (header.mode & (kPfsSigned | kPfsIs64Bit)) ||
        header.dinode_count <= 0 || header.dinode_block_count <= 0 || header.superroot_ino < 0) {
        return Fail(PackageResult::kUnsupported, "unexpected PFS header");
    }
    if (!p.ReadBlocks(1, uint64_t(header.dinode_block_count), block)) {
        return Fail(PackageResult::kReadFailed, "cannot read the inodes");
    }
    for (size_t at = 0; at < block.size(); at += kBlockSize) {
        for (size_t offset = 0; offset + kInodeSize <= kBlockSize; offset += kInodeSize) {
            Inode node;
            std::memcpy(&node, &block[at + offset], sizeof(node));
            if (node.mode == 0) {
                break;
            }
            p.inodes.push_back(node);
        }
    }
    if (p.inodes.size() < uint64_t(header.dinode_count)) {
        return Fail(PackageResult::kReadFailed, "read " + std::to_string(p.inodes.size()) + " of " +
                                                    std::to_string(header.dinode_count) + " inodes");
    }

    std::vector<Item> root;
    if (!p.ReadDir(uint32_t(header.superroot_ino), root)) {
        return Fail(PackageResult::kReadFailed, "cannot read the super-root");
    }
    const auto uroot = std::find_if(root.begin(), root.end(), [](const Item& item) { return item.path == "uroot"; });
    if (uroot == root.end()) {
        return Fail(PackageResult::kReadFailed, "no uroot in the PFS");
    }
    std::vector<bool> visited(p.inodes.size());
    std::vector<std::pair<std::string, uint32_t>> pending{{std::string(), uroot->inode}};
    while (!pending.empty()) {
        const auto [prefix, ino] = pending.back();
        pending.pop_back();
        if (ino >= visited.size() || visited[ino]) {
            return Fail(PackageResult::kReadFailed, "PFS directory loop");
        }
        visited[ino] = true;
        std::vector<Item> children;
        if (!p.ReadDir(ino, children)) {
            return Fail(PackageResult::kReadFailed, "cannot read the directory " + prefix);
        }
        for (Item& child : children) {
            if (child.type != kPfsFile && child.type != kPfsDir) {
                continue;
            }
            if (!IsSafeName(child.path) || child.inode >= p.inodes.size()) {
                return Fail(PackageResult::kReadFailed, "invalid PFS entry in " + prefix);
            }
            child.path = prefix.empty() ? child.path : prefix + "/" + child.path;
            if (child.type == kPfsDir) {
                pending.emplace_back(child.path, child.inode);
            } else {
                const Inode& node = p.inodes[child.inode];
                if (node.flags & kInodeCompressed) {
                    return Fail(PackageResult::kUnsupported, child.path + " is PFS-compressed");
                }
                if (node.size < 0 || uint64_t(node.blocks) * kBlockSize < uint64_t(node.size) ||
                    uint64_t(node.loc) + node.blocks > p.num_blocks) {
                    return Fail(PackageResult::kReadFailed, child.path + " lies outside the PFS");
                }
                p.total += uint64_t(node.size);
                ++p.files;
            }
            p.items.push_back(std::move(child));
        }
    }
    std::sort(p.items.begin(), p.items.end(), [](const Item& a, const Item& b) { return a.path < b.path; });
    return {};
}

PackageResult Package::Extract(const fs::path& out, const std::function<bool(uint64_t, uint64_t)>& progress) {
    Impl& p = *impl_;
    // The metadata entries go to sce_sys first, as shadPS4 writes them; the file system's own copies replace them.
    for (const Entry& entry : p.entries) {
        if (entry.id < kFirstMetadataEntry) {
            continue;
        }
        Bytes data(entry.size);
        if (!p.ReadAt(entry.offset, data.data(), data.size())) {
            return Fail(PackageResult::kReadFailed, "cannot read entry " + std::to_string(entry.id));
        }
        uint8_t ivkey[32];
        if ((entry.flags1 & kEntryEncrypted) &&
            (!p.IvKey(entry, ivkey) || !DecryptWithIvKey(ivkey, data.data(), data.size()))) {
            return Fail(PackageResult::kUnsupported, "cannot decrypt entry " + std::to_string(entry.id));
        }
        const fs::path target = out / "sce_sys" / PathFromUtf8(EntryName(entry.id));
        if (!WriteWholeFile(target, data.data(), data.size())) {
            return Fail(PackageResult::kWriteFailed, "cannot write " + Utf8(target));
        }
    }

    std::error_code ec;
    uint64_t done = 0;
    Bytes chunk;
    for (const Item& item : p.items) {
        const fs::path target = out / PathFromUtf8(item.path);
        fs::create_directories(item.type == kPfsDir ? target : target.parent_path(), ec);
        if (ec) {
            return Fail(PackageResult::kWriteFailed, "cannot create " + Utf8(target) + ": " + ec.message());
        }
        if (item.type == kPfsDir) {
            continue;
        }
        const Inode& node = p.inodes[item.inode];
        std::ofstream file(target, std::ios::binary | std::ios::trunc);
        if (!file) {
            return Fail(PackageResult::kWriteFailed, "cannot create " + Utf8(target));
        }
        uint64_t remaining = uint64_t(node.size);
        for (uint64_t block = 0; remaining > 0; block += kChunkBlocks) {
            if (!p.ReadBlocks(node.loc + block, std::min<uint64_t>(kChunkBlocks, node.blocks - block), chunk)) {
                return Fail(PackageResult::kReadFailed, "cannot read " + item.path);
            }
            const uint64_t length = std::min<uint64_t>(remaining, chunk.size());
            if (!file.write(reinterpret_cast<const char*>(chunk.data()), std::streamsize(length))) {
                return Fail(PackageResult::kWriteFailed, "cannot write " + Utf8(target));
            }
            remaining -= length;
            done += length;
            if (progress && !progress(done, p.total)) {
                return Fail(PackageResult::kCancelled, {});
            }
        }
        if (!file.flush()) {
            return Fail(PackageResult::kWriteFailed, "cannot write " + Utf8(target));
        }
    }
    return {};
}

} // namespace cfb
