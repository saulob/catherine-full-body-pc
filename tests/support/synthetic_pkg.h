// A fake PKG (image key index 3) that the production reader unpacks, built in memory for the installer tests.
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "crypto.h"
#include "pkg_keys.h"

namespace synthetic_pkg {

using namespace cfb;
using Bytes = std::vector<uint8_t>;
using Tree = std::map<std::string, Bytes>;

template <typename T> void Put(Bytes& out, size_t at, T value) {
    if (out.size() < at + sizeof(T)) {
        out.resize(at + sizeof(T));
    }
    std::memcpy(out.data() + at, &value, sizeof(T));
}

inline void PutBe(Bytes& out, size_t at, uint64_t value, int bytes) {
    if (out.size() < at + size_t(bytes)) {
        out.resize(at + size_t(bytes));
    }
    for (int i = 0; i < bytes; ++i) {
        out[at + size_t(i)] = uint8_t(value >> (8 * (bytes - 1 - i)));
    }
}

using Big = std::array<uint64_t, 32>;

inline Big FromBe(const uint8_t* p) {
    Big b{};
    for (size_t i = 0; i < 256; ++i) {
        b[i / 8] |= uint64_t(p[255 - i]) << (8 * (i % 8));
    }
    return b;
}

inline void ToBe(const Big& b, uint8_t* out) {
    for (size_t i = 0; i < 256; ++i) {
        out[255 - i] = uint8_t(b[i / 8] >> (8 * (i % 8)));
    }
}

inline bool AtLeast(const Big& a, const Big& b) {
    for (int i = 31; i >= 0; --i) {
        if (a[size_t(i)] != b[size_t(i)]) {
            return a[size_t(i)] > b[size_t(i)];
        }
    }
    return true;
}

inline void Subtract(Big& a, const Big& b) {
    uint64_t borrow = 0;
    for (size_t i = 0; i < 32; ++i) {
        const uint64_t x = a[i], y = b[i];
        const uint64_t d = x - y - borrow;
        borrow = (x < y + borrow) || (y + borrow < y) ? 1 : 0;
        a[i] = d;
    }
}

inline uint64_t AddTo(Big& a, const Big& b) {
    uint64_t carry = 0;
    for (size_t i = 0; i < 32; ++i) {
        const unsigned __int128 sum = (unsigned __int128)a[i] + b[i] + carry;
        a[i] = uint64_t(sum);
        carry = uint64_t(sum >> 64);
    }
    return carry;
}

inline Big ModMul(const Big& a, const Big& b, const Big& n) {
    Big r{};
    for (int bit = 2047; bit >= 0; --bit) {
        const uint64_t top = r[31] >> 63;
        for (int i = 31; i > 0; --i) {
            r[size_t(i)] = r[size_t(i)] << 1 | r[size_t(i) - 1] >> 63;
        }
        r[0] <<= 1;
        if (top || AtLeast(r, n)) {
            Subtract(r, n);
        }
        if ((b[size_t(bit) / 64] >> (bit % 64)) & 1) {
            if (AddTo(r, a) || AtLeast(r, n)) {
                Subtract(r, n);
            }
        }
    }
    return r;
}

// RSAES-PKCS1-v1_5 with public exponent 65537.
inline std::array<uint8_t, 256> RsaEncrypt(const uint8_t* modulus, const uint8_t (&message)[32]) {
    uint8_t block[256] = {0, 2};
    for (size_t i = 2; i < 256 - 33; ++i) {
        block[i] = uint8_t(0x31 + i % 200);
    }
    block[256 - 33] = 0;
    std::memcpy(block + 256 - 32, message, 32);
    const Big n = FromBe(modulus), m = FromBe(block);
    Big r = m;
    for (int i = 0; i < 16; ++i) {
        r = ModMul(r, r, n);
    }
    r = ModMul(r, m, n);
    std::array<uint8_t, 256> out{};
    ToBe(r, out.data());
    return out;
}

inline void XtsEncrypt(Bytes& pfs, uint64_t first_sector, const uint8_t* tweak_key, const uint8_t* data_key) {
    crypto::AesKey tweak, data;
    tweak.Init(crypto::AesMode::kEcb, tweak_key);
    data.Init(crypto::AesMode::kEcb, data_key);
    Bytes mask(0x1000);
    for (uint64_t sector = first_sector; sector < pfs.size() / 0x1000; ++sector) {
        uint8_t t[16] = {};
        std::memcpy(t, &sector, 8);
        tweak.Encrypt(t, 16);
        uint64_t low, high;
        std::memcpy(&low, t, 8);
        std::memcpy(&high, t + 8, 8);
        for (size_t block = 0; block < 0x1000; block += 16) {
            std::memcpy(&mask[block], &low, 8);
            std::memcpy(&mask[block + 8], &high, 8);
            const uint64_t carry = high >> 63;
            high = high << 1 | low >> 63;
            low = low << 1 ^ (carry ? 0x87 : 0);
        }
        uint8_t* p = pfs.data() + sector * 0x1000;
        for (size_t i = 0; i < 0x1000; ++i) {
            p[i] ^= mask[i];
        }
        data.Encrypt(p, 0x1000);
        for (size_t i = 0; i < 0x1000; ++i) {
            p[i] ^= mask[i];
        }
    }
}

inline constexpr uint64_t kBlock = 0x10000;

// The inner PFS: header block, inode block, one block per directory, then the files' blocks.
inline Bytes BuildInnerPfs(const Tree& tree, uint64_t& blocks_out) {
    struct Node {
        bool dir;
        std::string name;
        std::vector<size_t> children;
        const Bytes* data = nullptr;
        uint32_t loc = 0, blocks = 0;
    };
    std::vector<Node> nodes{{true, "", {1}}, {true, "uroot", {}}};
    for (const auto& [path, data] : tree) {
        size_t parent = 1, start = 0;
        while (true) {
            const size_t slash = path.find('/', start);
            const std::string part = path.substr(start, slash == std::string::npos ? std::string::npos : slash - start);
            if (slash == std::string::npos) {
                nodes.push_back({false, part, {}, &data});
                nodes[parent].children.push_back(nodes.size() - 1);
                break;
            }
            size_t found = 0;
            for (const size_t child : nodes[parent].children) {
                found = nodes[child].dir && nodes[child].name == part ? child : found;
            }
            if (!found) {
                nodes.push_back({true, part, {}});
                found = nodes.size() - 1;
                nodes[parent].children.push_back(found);
            }
            parent = found;
            start = slash + 1;
        }
    }
    uint32_t next = 2;
    for (Node& node : nodes) {
        node.blocks = node.dir ? 1 : uint32_t((node.data->size() + kBlock - 1) / kBlock);
        node.loc = node.blocks ? next : 0;
        next += node.blocks;
    }
    Bytes image(size_t(next) * kBlock, 0);
    Put<int64_t>(image, 0, 1);
    Put<int64_t>(image, 8, 20130315);
    Put<uint16_t>(image, 28, 0);
    Put<int32_t>(image, 32, int32_t(kBlock));
    Put<int64_t>(image, 40, next);
    Put<int64_t>(image, 48, int64_t(nodes.size()));
    Put<int64_t>(image, 64, 1);
    Put<int64_t>(image, 72, 0);
    for (size_t i = 0; i < nodes.size(); ++i) {
        const Node& node = nodes[i];
        const size_t at = kBlock + i * 0xA8;
        Put<uint16_t>(image, at, node.dir ? 0x41ED : 0x81A4);
        Put<int64_t>(image, at + 8, node.dir ? int64_t(kBlock) : int64_t(node.data->size()));
        Put<uint32_t>(image, at + 96, node.blocks);
        Put<uint32_t>(image, at + 100, node.loc);
        if (node.dir) {
            size_t entry = size_t(node.loc) * kBlock;
            for (const size_t child : node.children) {
                const std::string& name = nodes[child].name;
                const int32_t size = int32_t((16 + name.size() + 1 + 7) & ~size_t(7));
                Put<int32_t>(image, entry, int32_t(child));
                Put<int32_t>(image, entry + 4, nodes[child].dir ? 3 : 2);
                Put<int32_t>(image, entry + 8, int32_t(name.size()));
                Put<int32_t>(image, entry + 12, size);
                std::memcpy(image.data() + entry + 16, name.data(), name.size());
                entry += size_t(size);
            }
        } else if (node.blocks) {
            std::memcpy(image.data() + size_t(node.loc) * kBlock, node.data->data(), node.data->size());
        }
    }
    blocks_out = next;
    return image;
}

// A fake PKG (image key index 3) the production reader unpacks: its param.sfo entry and a PFSC image of `tree`.
inline Bytes BuildPkg(const std::string& content_id, const Tree& tree, uint32_t key_index = 3) {
    uint64_t blocks = 0;
    const Bytes inner = BuildInnerPfs(tree, blocks);
    Bytes pfsc(kBlock, 0);
    Put<uint32_t>(pfsc, 0, 0x43534650);
    Put<int32_t>(pfsc, 12, int32_t(kBlock));
    Put<int64_t>(pfsc, 0x10, int64_t(kBlock));
    Put<int64_t>(pfsc, 0x18, 0x400);
    Put<uint64_t>(pfsc, 0x20, kBlock);
    Put<int64_t>(pfsc, 0x28, int64_t(blocks * kBlock));
    for (uint64_t i = 0; i <= blocks; ++i) {
        Put<uint64_t>(pfsc, 0x400 + i * 8, kBlock + i * kBlock);
    }
    pfsc.insert(pfsc.end(), inner.begin(), inner.end());

    Bytes pfs(0x20000, 0);
    const uint8_t seed[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
    std::memcpy(pfs.data() + 0x370, seed, 16);
    pfs.insert(pfs.end(), pfsc.begin(), pfsc.end());

    uint8_t ekpfs[32], dk3[32];
    for (int i = 0; i < 32; ++i) {
        ekpfs[i] = uint8_t(0xA0 + i);
        dk3[i] = uint8_t(0x40 + i);
    }
    uint8_t input[20], digest[32];
    const uint32_t one = 1;
    std::memcpy(input, &one, 4);
    std::memcpy(input + 4, seed, 16);
    crypto::HmacSha256(ekpfs, 32, input, 20, digest);
    XtsEncrypt(pfs, 0x20000 / 0x1000, digest, digest + 16);

    const std::string sfo = tree.at("sce_sys/param.sfo").empty() ? std::string()
                                                                  : std::string(tree.at("sce_sys/param.sfo").begin(),
                                                                                tree.at("sce_sys/param.sfo").end());
    const uint64_t keys_at = 0x2000, image_key_at = 0x2800, sfo_at = 0x2900, pfs_at = 0x10000;
    Bytes pkg(pfs_at, 0);
    PutBe(pkg, 0, 0x7F434E54, 4);
    PutBe(pkg, 0x10, 3, 4);
    PutBe(pkg, 0x18, 0x1000, 4);
    PutBe(pkg, 0x30, pfs_at, 8);
    PutBe(pkg, 0x38, pfs.size(), 8);
    std::memcpy(pkg.data() + 0x40, content_id.data(), std::min<size_t>(content_id.size(), 0x24));
    PutBe(pkg, 0x410, pfs_at, 8);
    PutBe(pkg, 0x418, pfs.size(), 8);
    PutBe(pkg, 0x430, pfs_at + pfs.size(), 8);
    PutBe(pkg, 0x43C, pfs.size(), 4);
    const auto entry = [&](size_t index, uint32_t id, uint32_t flags2, uint64_t offset, uint64_t size) {
        const size_t at = 0x1000 + index * 32;
        PutBe(pkg, at, id, 4);
        PutBe(pkg, at + 12, flags2, 4);
        PutBe(pkg, at + 16, offset, 4);
        PutBe(pkg, at + 20, size, 4);
    };
    entry(0, 0x10, 0, keys_at, 0x800);
    entry(1, 0x20, key_index << 12, image_key_at, 0x100);
    entry(2, 0x1000, 0, sfo_at, sfo.size());
    const std::array<uint8_t, 256> key3 = RsaEncrypt(pkg_keys::kPkgDerivedKey3KeysetModulus, dk3);
    std::memcpy(pkg.data() + keys_at + 32 + 7 * 32 + 3 * 256, key3.data(), 256);
    std::array<uint8_t, 256> image_key = RsaEncrypt(pkg_keys::kFakeKeysetModulus, ekpfs);
    uint8_t ivkey_input[64], ivkey[32];
    std::memcpy(ivkey_input, pkg.data() + 0x1000 + 32, 32);
    std::memcpy(ivkey_input + 32, dk3, 32);
    crypto::Sha256(ivkey_input, 64, ivkey);
    crypto::AesKey cbc;
    cbc.Init(crypto::AesMode::kCbc, ivkey + 16);
    uint8_t iv[16];
    std::memcpy(iv, ivkey, 16);
    cbc.Encrypt(image_key.data(), 256, iv);
    std::memcpy(pkg.data() + image_key_at, image_key.data(), 256);
    std::memcpy(pkg.data() + sfo_at, sfo.data(), sfo.size());
    pkg.insert(pkg.end(), pfs.begin(), pfs.end());
    return pkg;
}

} // namespace synthetic_pkg
