#include "no_clothes_movie.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "no_clothes.h"
#include "prompt_archive.h"

namespace {

namespace prompts = cfb::prompts;

constexpr uint32_t kWidth = 960;
constexpr uint32_t kHeight = 1088;
constexpr size_t kMaxArchiveEntry = 32u * 1024u * 1024u;
constexpr size_t kClip3Offset = 0x0aca35u;

using Mat4 = std::array<float, 16>;
using Vec3 = std::array<float, 3>;
using Quat = std::array<float, 4>;

struct Key {
    Vec3 pos;
    Quat rot;
    Vec3 scale;
};

struct Track {
    std::vector<float> times;
    std::vector<Key> keys;
};

struct Node {
    int parent = -1;
    std::string name;
    Vec3 pos{};
    Quat rot{0.0f, 0.0f, 0.0f, 1.0f};
    Vec3 scale{1.0f, 1.0f, 1.0f};
    const Track* track = nullptr;
};

struct BoneWeight {
    float w = 0.0f;
    uint16_t slot = 0;
};

struct RetargetVertex {
    float x = 0.0f, y = 0.0f, z = 0.0f;
    float nx = 0.0f, ny = 0.0f, nz = 0.0f;
    uint8_t count = 0;
    BoneWeight bw[4]{};
};

struct Triangle {
    uint16_t i0 = 0, i1 = 0, i2 = 0;
};

struct SlotSkin {
    Mat4 inv_bind{};
    int drive_node = 0;
};

struct Camera {
    Vec3 pos{};
    Vec3 right{};
    Vec3 up{};
    Vec3 fwd{};
    float fy = 1615.0f;
};

// c03 body remapped onto c20_00's 221-bone palette with twist helper bones collapsed onto their parent limb slots.
constexpr uint16_t kC03ToRinPalette221Map[70] = {
    104, 104, 84,  186, 107, 108, 93,  178, 185, 178, 183, 189, 179, 220, 189, 178, 113, 114, 114, 114,
    193, 190, 190, 192, 197, 144, 195, 198, 196, 200, 148, 194, 199, 202, 201, 204, 203, 155, 205, 220,
    220, 181, 93,  97,  96,  206, 206, 102, 103, 103, 103, 208, 207, 207, 210, 161, 213, 164, 162, 212,
    168, 169, 211, 214, 215, 216, 217, 218, 174, 219,
};

constexpr uint8_t kRinAnchors[70] = {
    0,  1,  2,  3,  4,  5,  6,  7,  8,  9,  10, 14, 12, 13, 14, 15, 16, 17, 17, 17, 20, 21, 21, 23,
    24, 25, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 40, 41, 42, 43, 44, 46, 46, 47,
    48, 48, 48, 51, 52, 52, 54, 55, 56, 57, 58, 59, 60, 61, 62, 63, 64, 65, 66, 67, 68, 69,
};

struct RinScene {
    bool ready = false;
    bool failed = false;
    std::vector<Node> nodes;
    std::unordered_map<std::string, Track> tracks;
    std::vector<uint16_t> used_slots;
    std::vector<SlotSkin> slot_skins;
    std::vector<RetargetVertex> verts;
    std::vector<Triangle> tris;
    Camera cam{};
};

struct Scratch {
    std::vector<Mat4> world_mats;
    std::vector<Mat4> skin_mats;
    std::vector<Vec3> spts;
    std::vector<float> slum;
    std::vector<float> zbuf;
    std::vector<uint8_t> orig_y;
    std::vector<uint8_t> orig_uv;
    std::vector<uint8_t> bg_y;
    std::vector<uint8_t> bg_uv;
    std::vector<uint8_t> bg_valid;
    bool bg_initialized = false;
};

struct Binding {
    bool active = false;
    uint32_t generation = 0;
    uint32_t count = 0;
    int64_t first_pts = 0;
    int64_t last_pts = 0;
    int64_t step = 0;
};

struct State {
    std::mutex mutex;
    std::filesystem::path app0;
    bool armed = false;
    uint32_t generation = 0;
    std::unordered_map<const void*, Binding> decoders;
    RinScene scene;
    Scratch scratch;
};

State& TheState() {
    static State state;
    return state;
}

uint8_t ClampByte(int v) {
    return uint8_t(v < 0 ? 0 : (v > 255 ? 255 : v));
}

uint16_t Be16(const uint8_t* p) {
    return uint16_t((uint16_t(p[0]) << 8) | uint16_t(p[1]));
}

uint32_t Be32(const uint8_t* p) {
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}

float BeFloat(const uint8_t* p) {
    const uint32_t bits = Be32(p);
    float value = 0.0f;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

bool EndsWithNoCase(std::string_view text, std::string_view suffix) {
    if (text.size() < suffix.size()) return false;
    const size_t start = text.size() - suffix.size();
    for (size_t i = 0; i < suffix.size(); ++i) {
        char a = text[start + i];
        if (a == '\\') a = '/';
        if (std::tolower(static_cast<unsigned char>(a)) != std::tolower(static_cast<unsigned char>(suffix[i])))
            return false;
    }
    return true;
}

bool IsTargetMovie(std::string_view guest) {
    if (!EndsWithNoCase(guest, "movie2/mov332.usm")) return false;
    const size_t prefix = guest.size() - std::string_view("movie2/mov332.usm").size();
    return prefix == 0 || guest[prefix - 1] == '/' || guest[prefix - 1] == '\\';
}

Mat4 MatMul(const Mat4& a, const Mat4& b) {
    Mat4 out{};
    for (int r = 0; r < 4; ++r) {
        const int r4 = r * 4;
        const float a0 = a[size_t(r4)], a1 = a[size_t(r4 + 1)], a2 = a[size_t(r4 + 2)], a3 = a[size_t(r4 + 3)];
        for (int c = 0; c < 4; ++c) {
            out[size_t(r4 + c)] =
                a0 * b[size_t(c)] + a1 * b[size_t(4 + c)] + a2 * b[size_t(8 + c)] + a3 * b[size_t(12 + c)];
        }
    }
    return out;
}

float MatDet3(const Mat4& m) {
    return m[0] * (m[5] * m[10] - m[6] * m[9]) - m[1] * (m[4] * m[10] - m[6] * m[8]) +
           m[2] * (m[4] * m[9] - m[5] * m[8]);
}

Mat4 MatInvAffine(const Mat4& m) {
    const double a = m[0], b = m[1], c = m[2];
    const double d = m[4], e = m[5], f = m[6];
    const double g = m[8], h = m[9], i = m[10];
    double det = a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g);
    if (std::fabs(det) < 1e-12) det = 1.0;
    const double inv = 1.0 / det;
    const double r00 = (e * i - f * h) * inv, r01 = (c * h - b * i) * inv, r02 = (b * f - c * e) * inv;
    const double r10 = (f * g - d * i) * inv, r11 = (a * i - c * g) * inv, r12 = (c * d - a * f) * inv;
    const double r20 = (d * h - e * g) * inv, r21 = (b * g - a * h) * inv, r22 = (a * e - b * d) * inv;
    const double tx = m[12], ty = m[13], tz = m[14];
    return {
        float(r00), float(r01), float(r02), 0.0f,
        float(r10), float(r11), float(r12), 0.0f,
        float(r20), float(r21), float(r22), 0.0f,
        float(-(tx * r00 + ty * r10 + tz * r20)),
        float(-(tx * r01 + ty * r11 + tz * r21)),
        float(-(tx * r02 + ty * r12 + tz * r22)),
        1.0f,
    };
}

Mat4 TrsToMat(const Vec3& p, const Quat& q, const Vec3& s) {
    const float x = q[0], y = q[1], z = q[2], w = q[3];
    const float sx = s[0], sy = s[1], sz = s[2];
    const float xx = x * x, yy = y * y, zz = z * z;
    const float xy = x * y, xz = x * z, yz = y * z;
    const float wx = w * x, wy = w * y, wz = w * z;
    return {
        (1.0f - 2.0f * (yy + zz)) * sx, 2.0f * (xy + wz) * sx,          2.0f * (xz - wy) * sx,          0.0f,
        2.0f * (xy - wz) * sy,          (1.0f - 2.0f * (xx + zz)) * sy, 2.0f * (yz + wx) * sy,          0.0f,
        2.0f * (xz + wy) * sz,          2.0f * (yz - wx) * sz,          (1.0f - 2.0f * (xx + yy)) * sz, 0.0f,
        p[0],                           p[1],                           p[2],                           1.0f,
    };
}

Camera MakeCamera(const Vec3& pos, const Vec3& target, float fy) {
    const float fx = target[0] - pos[0], fy_v = target[1] - pos[1], fz = target[2] - pos[2];
    const float fl = std::sqrt(fx * fx + fy_v * fy_v + fz * fz);
    const float inv_fl = fl > 1e-6f ? (1.0f / fl) : 1.0f;
    const Vec3 fwd{fx * inv_fl, fy_v * inv_fl, fz * inv_fl};
    const float rx = -fwd[2], rz = fwd[0];
    const float rl = std::sqrt(rx * rx + rz * rz);
    const float inv_rl = rl > 1e-6f ? (1.0f / rl) : 1.0f;
    const Vec3 right{rx * inv_rl, 0.0f, rz * inv_rl};
    const Vec3 up{
        right[1] * fwd[2] - right[2] * fwd[1],
        right[2] * fwd[0] - right[0] * fwd[2],
        right[0] * fwd[1] - right[1] * fwd[0],
    };
    return Camera{pos, right, up, fwd, fy};
}

bool FindChunk(const prompts::Bytes& gfs, uint32_t want_type, const uint8_t*& payload, size_t& size) {
    size_t pos = 16;
    while (pos + 16 <= gfs.size()) {
        const uint32_t typ = Be32(gfs.data() + pos + 4);
        const uint32_t sz = Be32(gfs.data() + pos + 8);
        if (sz < 16 || pos + sz > gfs.size()) return false;
        if (typ == want_type) {
            payload = gfs.data() + pos + 16;
            size = sz - 16;
            return true;
        }
        if (typ == 0) break;
        pos += sz;
    }
    return false;
}

bool ReadPalette(const uint8_t* payload, size_t size, std::vector<Mat4>& inv_binds, std::vector<uint16_t>& node_ids,
                 size_t& node_tree_off) {
    if (size < 8) return false;
    const uint32_t flags = Be32(payload);
    const uint32_t count = Be32(payload + 4);
    if ((flags & 4u) == 0 || count == 0 || count > 1024) return false;
    const size_t need = 8 + size_t(count) * 66 + ((flags & 1u) ? 24 : 0) + ((flags & 2u) ? 16 : 0);
    if (need > size) return false;
    inv_binds.resize(count);
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t* base = payload + 8 + size_t(i) * 64;
        for (int k = 0; k < 16; ++k) inv_binds[i][size_t(k)] = BeFloat(base + size_t(k) * 4);
    }
    node_ids.resize(count);
    const uint8_t* id_base = payload + 8 + size_t(count) * 64;
    for (uint32_t i = 0; i < count; ++i) node_ids[i] = Be16(id_base + size_t(i) * 2);
    node_tree_off = need;
    return true;
}

bool SkipAttachment(const uint8_t* buf, size_t size, size_t& o) {
    if (o + 4 > size) return false;
    const uint32_t atype = Be32(buf + o);
    o += 4;
    if (atype != 4) return false;
    if (o + 22 > size) return false;
    const uint32_t gflags = Be32(buf + o);
    const uint32_t vfmt = Be32(buf + o + 4);
    const uint32_t tcnt = Be32(buf + o + 8);
    const uint16_t itype = Be16(buf + o + 12);
    const uint32_t vcnt = Be32(buf + o + 14);
    o += 22;
    size_t stride = 0;
    if (vfmt & 0x002u) stride += 12;
    if (vfmt & 0x010u) stride += 12;
    if (vfmt & 0x020u) stride += 12;
    if (vfmt & 0x040u) stride += 4;
    if (vfmt & 0x100u) stride += 8;
    if (vfmt & 0x200u) stride += 8;
    if (vfmt & 0x400u) stride += 8;
    if (gflags & 1u) stride += 20;
    if (size_t(vcnt) * stride > size - o) return false;
    o += size_t(vcnt) * stride;
    if (gflags & 64u) {
        if (o + 8 > size) return false;
        const uint32_t mcnt = Be32(buf + o + 4);
        o += 8;
        for (uint32_t m = 0; m < mcnt; ++m) {
            if (o + 8 > size) return false;
            const uint32_t mvc = Be32(buf + o + 4);
            o += 8;
            if (size_t(mvc) * 12 > size - o) return false;
            o += size_t(mvc) * 12;
        }
    }
    if (gflags & 2u) {
        const size_t ib = size_t(tcnt) * (itype == 1 ? 6u : 12u);
        if (ib > size - o) return false;
        o += ib;
    }
    if (gflags & 4u) {
        if (o + 2 > size) return false;
        const uint16_t mlen = Be16(buf + o);
        if (size_t(mlen) + 6 > size - o) return false;
        o += 2 + size_t(mlen) + 4;
    }
    if (gflags & 8u) {
        if (o + 24 > size) return false;
        o += 24;
    }
    if (gflags & 16u) {
        if (o + 16 > size) return false;
        o += 16;
    }
    if (gflags & 128u) {
        if (o + 8 > size) return false;
        o += 8;
    }
    return true;
}

bool ParseNodeTree(const uint8_t* buf, size_t size, size_t& o, int parent_idx, std::vector<Node>& nodes) {
    if (o + 2 > size) return false;
    const uint16_t nlen = Be16(buf + o);
    o += 2;
    std::string name;
    if (nlen > 0) {
        if (o + nlen + 4 > size) return false;
        name.assign(reinterpret_cast<const char*>(buf + o), nlen);
        o += size_t(nlen) + 4;
    }
    if (name == "h_accessory") return false;
    if (o + 44 > size) return false;
    Node nd;
    nd.parent = parent_idx;
    nd.name = std::move(name);
    nd.pos = {BeFloat(buf + o), BeFloat(buf + o + 4), BeFloat(buf + o + 8)};
    nd.rot = {BeFloat(buf + o + 12), BeFloat(buf + o + 16), BeFloat(buf + o + 20), BeFloat(buf + o + 24)};
    nd.scale = {BeFloat(buf + o + 28), BeFloat(buf + o + 32), BeFloat(buf + o + 36)};
    o += 40;
    const uint32_t acnt = Be32(buf + o);
    o += 4;
    for (uint32_t a = 0; a < acnt; ++a) {
        if (!SkipAttachment(buf, size, o)) return false;
    }
    if (o + 1 > size) return false;
    const uint8_t has_props = buf[o++];
    if (has_props) {
        if (o + 4 > size) return false;
        const uint32_t pcnt = Be32(buf + o);
        o += 4;
        for (uint32_t p = 0; p < pcnt; ++p) {
            if (o + 6 > size) return false;
            o += 4;
            const uint16_t plen = Be16(buf + o);
            if (o + 2 + plen + 8 > size) return false;
            o += 2 + size_t(plen) + 4;
            const uint32_t psize = Be32(buf + o);
            o += 4;
            if (psize > size - o) return false;
            o += psize;
        }
    }
    if (o + 8 > size) return false;
    o += 4;
    const uint32_t ccnt = Be32(buf + o);
    o += 4;
    const int my_idx = int(nodes.size());
    nodes.push_back(std::move(nd));
    for (uint32_t c = 0; c < ccnt; ++c) {
        if (!ParseNodeTree(buf, size, o, my_idx, nodes)) return false;
    }
    return true;
}

size_t FindTaggedName(const uint8_t* buf, size_t size, std::string_view name) {
    if (name.empty() || size < name.size() + 2) return size;
    const uint8_t hi = uint8_t(name.size() >> 8);
    const uint8_t lo = uint8_t(name.size() & 0xffu);
    for (size_t i = 0; i + 2 + name.size() <= size; ++i) {
        if (buf[i] == hi && buf[i + 1] == lo && std::memcmp(buf + i + 2, name.data(), name.size()) == 0) return i;
    }
    return size;
}

struct MeshRef {
    size_t vstart = 0;
    uint32_t vcnt = 0;
    size_t ipos = 0;
    uint32_t tcnt = 0;
};

bool FindMeshInPayload(const uint8_t* payload, size_t size, std::string_view mat_name, MeshRef& out) {
    const size_t nlen = mat_name.size();
    for (size_t pos = 0; pos + 22 <= size; ++pos) {
        const uint32_t gflags = Be32(payload + pos);
        if ((gflags & 0x1fu) != 0x1fu || Be32(payload + pos + 4) != 0x112u) continue;
        const uint32_t tcnt = Be32(payload + pos + 8);
        if (Be16(payload + pos + 12) != 1 || tcnt == 0 || tcnt > 40000) continue;
        const uint32_t vcnt = Be32(payload + pos + 14);
        if (vcnt == 0 || vcnt > 20000) continue;
        const size_t vstart = pos + 22;
        size_t ipos = vstart + size_t(vcnt) * 52;
        if (ipos > size) continue;
        if (gflags & 64u) {
            if (size - ipos < 8) continue;
            const uint32_t mcnt = Be32(payload + ipos + 4);
            if (mcnt > 512) continue;
            size_t q = ipos + 8;
            bool ok = true;
            for (uint32_t m = 0; m < mcnt; ++m) {
                if (q + 8 > size) {
                    ok = false;
                    break;
                }
                const uint32_t mvc = Be32(payload + q + 4);
                if (mvc > 30000 || size - q - 8 < size_t(mvc) * 12) {
                    ok = false;
                    break;
                }
                q += 8 + size_t(mvc) * 12;
            }
            if (!ok) continue;
            ipos = q;
        }
        const size_t mat_pos = ipos + size_t(tcnt) * 6;
        if (mat_pos + 2 + nlen > size) continue;
        if (Be16(payload + mat_pos) == nlen && std::memcmp(payload + mat_pos + 2, mat_name.data(), nlen) == 0) {
            out = MeshRef{vstart, vcnt, ipos, tcnt};
            return true;
        }
    }
    return false;
}

bool ParseClip3(const prompts::Bytes& gap, std::unordered_map<std::string, Track>& tracks,
                std::unordered_map<uint32_t, std::string>& tid_to_name) {
    if (kClip3Offset + 20 > gap.size()) return false;
    const uint32_t c1 = Be32(gap.data() + kClip3Offset + 8);
    const uint32_t dsz = Be32(gap.data() + kClip3Offset + 16);
    const size_t end_clip = std::min(gap.size(), kClip3Offset + 20 + size_t(dsz));
    size_t pos = kClip3Offset + 20;

    const auto find_next = [&](size_t start) -> size_t {
        const size_t limit = std::min(end_clip > 12 ? end_clip - 12 : 0, start + 30000);
        for (size_t q = start; q < limit; ++q) {
            const uint16_t tk = Be16(gap.data() + q);
            const uint32_t tid = Be32(gap.data() + q + 2);
            const uint16_t nlen = Be16(gap.data() + q + 6);
            if (tk == 1 && tid >= 1 && tid <= 300 && nlen >= 2 && nlen <= 48 && q + 8 + nlen < end_clip) {
                bool ascii = true;
                for (uint16_t i = 0; i < nlen; ++i) {
                    const uint8_t ch = gap[q + 8 + i];
                    if (ch < 32 || ch >= 127) {
                        ascii = false;
                        break;
                    }
                }
                if (ascii && gap[q + 8 + nlen] == 0) return q;
            }
        }
        return end_clip;
    };

    for (uint32_t c = 0; c < c1 && pos + 16 <= end_clip; ++c) {
        const uint32_t tid = Be32(gap.data() + pos + 2);
        const uint16_t nlen = Be16(gap.data() + pos + 6);
        pos += 8;
        if (pos + nlen + 9 > end_clip) break;
        std::string name(reinterpret_cast<const char*>(gap.data() + pos), nlen);
        pos += size_t(nlen) + 5;
        tid_to_name[tid] = name;
        const uint32_t lcnt = Be32(gap.data() + pos);
        pos += 4;
        if (lcnt == 1 && pos + 8 <= end_clip) {
            const uint32_t ktype = Be32(gap.data() + pos);
            const uint32_t fcnt = Be32(gap.data() + pos + 4);
            pos += 8;
            if (ktype == 2 && fcnt <= 500 && pos + size_t(fcnt) * 44 <= end_clip) {
                Track tr;
                tr.times.resize(fcnt);
                tr.keys.resize(fcnt);
                for (uint32_t i = 0; i < fcnt; ++i) {
                    tr.times[i] = BeFloat(gap.data() + pos);
                    pos += 4;
                }
                for (uint32_t i = 0; i < fcnt; ++i) {
                    const uint8_t* kp = gap.data() + pos;
                    tr.keys[i] = Key{
                        {BeFloat(kp), BeFloat(kp + 4), BeFloat(kp + 8)},
                        {BeFloat(kp + 12), BeFloat(kp + 16), BeFloat(kp + 20), BeFloat(kp + 24)},
                        {BeFloat(kp + 28), BeFloat(kp + 32), BeFloat(kp + 36)},
                    };
                    pos += 40;
                }
                tracks[std::move(name)] = std::move(tr);
                continue;
            }
            if (ktype == 31 && fcnt <= 500 && pos + size_t(fcnt) * 32 + 12 <= end_clip) {
                Track tr;
                tr.times.resize(fcnt);
                tr.keys.resize(fcnt);
                for (uint32_t i = 0; i < fcnt; ++i) {
                    tr.times[i] = BeFloat(gap.data() + pos);
                    pos += 4;
                }
                const uint8_t* kp_base = gap.data() + pos;
                pos += size_t(fcnt) * 28;
                const Vec3 sc{BeFloat(gap.data() + pos), BeFloat(gap.data() + pos + 4), BeFloat(gap.data() + pos + 8)};
                pos += 12;
                for (uint32_t i = 0; i < fcnt; ++i) {
                    const uint8_t* kp = kp_base + size_t(i) * 28;
                    tr.keys[i] = Key{
                        {BeFloat(kp), BeFloat(kp + 4), BeFloat(kp + 8)},
                        {BeFloat(kp + 12), BeFloat(kp + 16), BeFloat(kp + 20), BeFloat(kp + 24)},
                        sc,
                    };
                }
                tracks[std::move(name)] = std::move(tr);
                continue;
            }
        }
        pos = find_next(pos);
    }
    return !tracks.empty();
}

bool LoadRinScene(const std::filesystem::path& app0, RinScene& scene) {
    if (scene.ready) return true;
    if (scene.failed || app0.empty()) return false;
    scene.failed = true;

    prompts::CpkArchive model;
    std::string err;
    if (!model.Open(app0 / "data" / "Model.cpk", &err)) return false;

    const auto read_entry = [&](std::string_view path, prompts::Bytes& out) -> bool {
        const prompts::CpkEntry* e = model.Find(path);
        if (!e) return false;
        std::optional<prompts::Bytes> d = model.Read(*e, kMaxArchiveEntry, &err);
        if (!d) return false;
        out = std::move(*d);
        return true;
    };

    prompts::Bytes gfs_c20, gfs_c03, gap;
    if (!read_entry("character/20/c20_00.GFS", gfs_c20) || !read_entry("character/03/c03_03.gfs", gfs_c03) ||
        !read_entry("character/20/c20_00_35020.GAP", gap))
        return false;

    std::unordered_map<uint32_t, std::string> tid_to_name;
    if (!ParseClip3(gap, scene.tracks, tid_to_name)) return false;

    const uint8_t *pl_c20 = nullptr, *pl_c03 = nullptr;
    size_t sz_c20 = 0, sz_c03 = 0;
    if (!FindChunk(gfs_c20, 0x00010003u, pl_c20, sz_c20) || !FindChunk(gfs_c03, 0x00010003u, pl_c03, sz_c03))
        return false;

    std::vector<Mat4> inv_c20, inv_c03;
    std::vector<uint16_t> pal_c20, pal_c03;
    size_t p0_c20 = 0, p0_c03 = 0;
    if (!ReadPalette(pl_c20, sz_c20, inv_c20, pal_c20, p0_c20) ||
        !ReadPalette(pl_c03, sz_c03, inv_c03, pal_c03, p0_c03) || inv_c20.size() < 221 || inv_c03.size() < 70)
        return false;

    std::vector<Mat4> bind_c20(inv_c20.size()), bind_c03(inv_c03.size());
    for (size_t i = 0; i < inv_c20.size(); ++i) bind_c20[i] = MatInvAffine(inv_c20[i]);
    for (size_t i = 0; i < inv_c03.size(); ++i) bind_c03[i] = MatInvAffine(inv_c03[i]);

    // Parse c20_00 skeleton; resume past h_accessory EPL attachment on the three remaining Bip01 branches.
    size_t off = p0_c20;
    ParseNodeTree(pl_c20, sz_c20, off, -1, scene.nodes);
    std::unordered_map<std::string, int> name_to_idx;
    for (size_t i = 0; i < scene.nodes.size(); ++i) name_to_idx[scene.nodes[i].name] = int(i);
    const std::pair<const char*, const char*> kBranches[3] = {
        {"Bip01 R Clavicle", "Bip01 Neck"},
        {"Bip01 L Thigh", "Bip01 Pelvis"},
        {"Bip01 R Thigh", "Bip01 Pelvis"},
    };
    for (const auto& [bn, pn] : kBranches) {
        if (name_to_idx.count(bn)) continue;
        const auto pit = name_to_idx.find(pn);
        if (pit == name_to_idx.end()) continue;
        size_t at = FindTaggedName(pl_c20, sz_c20, bn);
        if (at < sz_c20) {
            ParseNodeTree(pl_c20, sz_c20, at, pit->second, scene.nodes);
            for (size_t i = 0; i < scene.nodes.size(); ++i) name_to_idx[scene.nodes[i].name] = int(i);
        }
    }
    if (!name_to_idx.count("Bip01 Pelvis") || !name_to_idx.count("Bip01 R Clavicle")) return false;
    for (Node& nd : scene.nodes) {
        const auto it = scene.tracks.find(nd.name);
        if (it != scene.tracks.end()) nd.track = &it->second;
    }

    // AlignRinTorsoRotations + ScaleRinCalves matching launcher/no_clothes_models.cpp.
    for (const int b : {2, 3, 7, 8}) {
        const uint16_t tgt = kC03ToRinPalette221Map[b];
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 3; ++c) bind_c03[size_t(b)][size_t(r * 4 + c)] = bind_c20[tgt][size_t(r * 4 + c)];
        }
    }
    constexpr int kCalfPairs[2][2] = {{4, 16}, {44, 47}};
    for (const auto& pair : kCalfPairs) {
        const int calf = pair[0], ankle = pair[1];
        const uint16_t tc = kC03ToRinPalette221Map[calf], ta = kC03ToRinPalette221Map[ankle];
        const auto dist = [](const Mat4& a, const Mat4& b) {
            const float dx = b[12] - a[12], dy = b[13] - a[13], dz = b[14] - a[14];
            return std::sqrt(dx * dx + dy * dy + dz * dz);
        };
        const float sl = dist(bind_c03[size_t(calf)], bind_c03[size_t(ankle)]);
        const float tl = dist(bind_c20[tc], bind_c20[ta]);
        if (sl > 1e-4f && tl > 1e-4f) {
            const float inv_sc = sl / tl;
            for (int c = 0; c < 3; ++c) bind_c03[size_t(calf)][size_t(c)] *= inv_sc;
        }
    }

    std::vector<Mat4> inv_c03_adj(inv_c03.size());
    for (size_t i = 0; i < inv_c03.size(); ++i) inv_c03_adj[i] = MatInvAffine(bind_c03[i]);

    std::unordered_map<uint16_t, std::pair<uint8_t, bool>> group_anchor;
    for (int src_b = 0; src_b < 70; ++src_b) {
        const uint16_t tgt = kC03ToRinPalette221Map[src_b];
        const uint8_t own = kRinAnchors[src_b];
        const bool matches = (MatDet3(bind_c03[own]) >= 0.0f) == (MatDet3(bind_c20[tgt]) >= 0.0f);
        auto it = group_anchor.find(tgt);
        if (it == group_anchor.end() || (!it->second.second && matches)) group_anchor[tgt] = {own, matches};
    }

    std::array<Mat4, 70> retarget_mats{};
    for (int b = 0; b < 70; ++b) {
        const uint16_t tgt = kC03ToRinPalette221Map[b];
        const uint8_t anc = group_anchor[tgt].first;
        retarget_mats[size_t(b)] = MatMul(inv_c03_adj[anc], bind_c20[tgt]);
    }

    std::unordered_map<uint16_t, uint16_t> slot_to_compact;
    scene.used_slots.clear();
    scene.slot_skins.clear();
    for (int b = 0; b < 70; ++b) {
        const uint16_t sl = kC03ToRinPalette221Map[b];
        if (slot_to_compact.count(sl)) continue;
        const uint16_t compact = uint16_t(scene.used_slots.size());
        slot_to_compact[sl] = compact;
        scene.used_slots.push_back(sl);
        const auto tit = tid_to_name.find(pal_c20[sl]);
        int drive_node = 0;
        if (tit != tid_to_name.end()) {
            const auto nit = name_to_idx.find(tit->second);
            if (nit != name_to_idx.end()) drive_node = nit->second;
        }
        scene.slot_skins.push_back(SlotSkin{inv_c20[sl], drive_node});
    }

    scene.verts.clear();
    scene.tris.clear();
    for (const char* mat_name : {"skin_body_aMt", "skin_body_dMt"}) {
        MeshRef m;
        if (!FindMeshInPayload(pl_c03, sz_c03, mat_name, m)) return false;
        const uint32_t vbase = uint32_t(scene.verts.size());
        scene.verts.reserve(scene.verts.size() + m.vcnt);
        scene.tris.reserve(scene.tris.size() + m.tcnt);
        for (uint32_t i = 0; i < m.vcnt; ++i) {
            const uint8_t* vp = pl_c03 + m.vstart + size_t(i) * 52;
            const float px = BeFloat(vp), py = BeFloat(vp + 4), pz = BeFloat(vp + 8);
            const float nx = BeFloat(vp + 12), ny = BeFloat(vp + 16), nz = BeFloat(vp + 20);
            float ox = 0.0f, oy = 0.0f, oz = 0.0f, onx = 0.0f, ony = 0.0f, onz = 0.0f, wsum = 0.0f;
            RetargetVertex rv{};
            for (int k = 0; k < 4; ++k) {
                const float w = BeFloat(vp + 32 + size_t(k) * 4);
                const uint8_t b = vp[51 - k];
                if (w <= 0.0f || b >= 70) continue;
                const Mat4& M = retarget_mats[b];
                ox += w * (px * M[0] + py * M[4] + pz * M[8] + M[12]);
                oy += w * (px * M[1] + py * M[5] + pz * M[9] + M[13]);
                oz += w * (px * M[2] + py * M[6] + pz * M[10] + M[14]);
                onx += w * (nx * M[0] + ny * M[4] + nz * M[8]);
                ony += w * (nx * M[1] + ny * M[5] + nz * M[9]);
                onz += w * (nx * M[2] + ny * M[6] + nz * M[10]);
                wsum += w;
                rv.bw[rv.count++] = BoneWeight{w, slot_to_compact[kC03ToRinPalette221Map[b]]};
            }
            if (wsum > 1e-6f) {
                const float inv_w = 1.0f / wsum;
                ox *= inv_w;
                oy *= inv_w;
                oz *= inv_w;
            }
            const float nl = std::sqrt(onx * onx + ony * ony + onz * onz);
            const float inv_nl = nl > 1e-6f ? (1.0f / nl) : 1.0f;
            rv.x = ox;
            rv.y = oy;
            rv.z = oz;
            rv.nx = onx * inv_nl;
            rv.ny = ony * inv_nl;
            rv.nz = onz * inv_nl;
            scene.verts.push_back(rv);
        }
        for (uint32_t i = 0; i < m.tcnt; ++i) {
            const uint8_t* tp = pl_c03 + m.ipos + size_t(i) * 6;
            const uint16_t i0 = Be16(tp), i1 = Be16(tp + 2), i2 = Be16(tp + 4);
            if (i0 >= m.vcnt || i1 >= m.vcnt || i2 >= m.vcnt) return false;
            scene.tris.push_back(Triangle{uint16_t(vbase + i0), uint16_t(vbase + i1), uint16_t(vbase + i2)});
        }
    }

    scene.cam = MakeCamera({-304.0f, 122.0f, -352.0f}, {-472.0f, 127.0f, -435.0f}, 1615.0f);
    scene.ready = true;
    scene.failed = false;
    std::printf("No Clothes: 3D phone video model ready (%zu verts, %zu tris)\n", scene.verts.size(), scene.tris.size());
    return true;
}

Key SampleTrack(const Track& tr, float t) {
    if (tr.times.size() == 1 || t <= tr.times.front()) return tr.keys.front();
    if (t >= tr.times.back()) return tr.keys.back();
    size_t lo = 0, hi = tr.times.size() - 1;
    while (lo + 1 < hi) {
        const size_t mid = (lo + hi) >> 1;
        if (tr.times[mid] <= t) lo = mid;
        else hi = mid;
    }
    const float span = tr.times[hi] - tr.times[lo];
    const float u = span > 1e-6f ? (t - tr.times[lo]) / span : 0.0f;
    const Key& a = tr.keys[lo];
    const Key& b = tr.keys[hi];
    Key out{};
    for (int i = 0; i < 3; ++i) {
        out.pos[size_t(i)] = a.pos[size_t(i)] + (b.pos[size_t(i)] - a.pos[size_t(i)]) * u;
        out.scale[size_t(i)] = a.scale[size_t(i)] + (b.scale[size_t(i)] - a.scale[size_t(i)]) * u;
    }
    Quat rb = b.rot;
    if (a.rot[0] * rb[0] + a.rot[1] * rb[1] + a.rot[2] * rb[2] + a.rot[3] * rb[3] < 0.0f) {
        for (float& v : rb) v = -v;
    }
    for (int i = 0; i < 4; ++i) out.rot[size_t(i)] = a.rot[size_t(i)] + (rb[size_t(i)] - a.rot[size_t(i)]) * u;
    const float rl = std::sqrt(out.rot[0] * out.rot[0] + out.rot[1] * out.rot[1] + out.rot[2] * out.rot[2] +
                               out.rot[3] * out.rot[3]);
    if (rl > 1e-6f) {
        const float inv = 1.0f / rl;
        for (float& v : out.rot) v *= inv;
    }
    return out;
}

void UpdateBackgroundPlate(Scratch& s, const uint8_t* luma, const uint8_t* chroma, uint32_t pitch) {
    const size_t stride = pitch;
    if (!s.bg_initialized) {
        s.bg_y.resize(size_t(kWidth) * kHeight);
        s.bg_uv.resize(size_t(kWidth) * (kHeight / 2));
        s.bg_valid.assign(size_t(kWidth) * kHeight, 0);
        for (uint32_t y = 0; y < kHeight; ++y) {
            std::memcpy(s.bg_y.data() + size_t(y) * kWidth, luma + size_t(y) * stride, kWidth);
        }
        for (uint32_t uy = 0; uy < kHeight / 2; ++uy) {
            std::memcpy(s.bg_uv.data() + size_t(uy) * kWidth, chroma + size_t(uy) * stride, kWidth);
        }
        for (uint32_t y = 200; y < kHeight; ++y) {
            const uint8_t* row = luma + size_t(y) * stride;
            uint8_t* vrow = s.bg_valid.data() + size_t(y) * kWidth;
            for (uint32_t x = 120; x < 820; ++x) {
                if (row[x] < 56) vrow[x] = 1;
            }
        }
        // Fill initially clothed pixels cleanly from adjacent brick wall or burgundy bench.
        for (uint32_t y = 380; y < kHeight; ++y) {
            uint8_t* by = s.bg_y.data() + size_t(y) * kWidth;
            uint8_t* buv = s.bg_uv.data() + size_t(y / 2) * kWidth;
            const uint8_t* vr = s.bg_valid.data() + size_t(y) * kWidth;
            uint32_t lx = 130;
            while (lx < 520 && vr[lx]) ++lx;
            lx = lx > 133 ? lx - 8 : 125;
            uint32_t rx = 520;
            while (rx > 130 && vr[rx]) --rx;
            rx = std::min<uint32_t>(560, rx + 8);
            int ly = by[lx], ry = by[rx];
            int lu = buv[(lx & ~1u)], ru = buv[(rx & ~1u)];
            int lv = buv[(lx & ~1u) + 1], rv = buv[(rx & ~1u) + 1];
            if (y >= 885 && y < 980) {
                ly = by[170];
                lu = buv[170];
                lv = buv[171];
                ry = std::max(22, ly - 8);
                ru = lu;
                rv = std::max(132, lv - 4);
            } else if (y >= 980) {
                ly = ry = 18;
                lu = ru = 127;
                lv = rv = 129;
            } else if (ry < 24) {
                ry = std::max(30, ly - 3);
                ru = lu;
                rv = lv;
            }
            const float span = float(rx > lx ? (rx - lx) : 1u);
            for (uint32_t x = 135; x < 800; ++x) {
                if (!vr[x] || (y >= 888 && x < 470)) {
                    const float t = std::clamp(float(int(x) - int(lx)) / span, 0.0f, 1.0f);
                    by[x] = ClampByte(int(ly * (1.0f - t) + ry * t));
                    if ((x & 1u) == 0 && (y & 1u) == 0) {
                        buv[x] = ClampByte(int(lu * (1.0f - t) + ru * t));
                        buv[x + 1] = ClampByte(int(lv * (1.0f - t) + rv * t));
                    }
                }
            }
        }
        s.bg_initialized = true;
        return;
    }

    // Progressively harvest real static brick wall pixels whenever Rin sways away from them.
    for (uint32_t y = 380; y < 888; ++y) {
        const uint8_t* row = luma + size_t(y) * stride;
        const uint8_t* uv_row = chroma + size_t(y / 2) * stride;
        uint8_t* by = s.bg_y.data() + size_t(y) * kWidth;
        uint8_t* buv = s.bg_uv.data() + size_t(y / 2) * kWidth;
        uint8_t* vr = s.bg_valid.data() + size_t(y) * kWidth;
        for (uint32_t x = 135; x < 540; ++x) {
            if (!vr[x] && row[x] < 54) {
                by[x] = row[x];
                vr[x] = 1;
                if ((x & 1u) == 0 && (y & 1u) == 0) {
                    buv[x] = uv_row[x];
                    buv[x + 1] = uv_row[x + 1];
                }
            }
        }
    }
}

void RenderRin3dFrame(const RinScene& scene, Scratch& s, uint32_t frame, uint8_t* luma, uint8_t* chroma,
                      uint32_t pitch) {
    const size_t stride = pitch;
    UpdateBackgroundPlate(s, luma, chroma, pitch);

    s.orig_y.resize(size_t(kWidth) * kHeight);
    s.orig_uv.resize(size_t(kWidth) * (kHeight / 2));
    for (uint32_t y = 0; y < kHeight; ++y) {
        std::memcpy(s.orig_y.data() + size_t(y) * kWidth, luma + size_t(y) * stride, kWidth);
    }
    for (uint32_t uy = 0; uy < kHeight / 2; ++uy) {
        std::memcpy(s.orig_uv.data() + size_t(uy) * kWidth, chroma + size_t(uy) * stride, kWidth);
    }

    // 1. Evaluate 3D forward kinematics and skinning matrices at t = frame / 30.0.
    const float t = float(std::min<uint32_t>(frame, 149)) / 30.0f;
    s.world_mats.resize(scene.nodes.size());
    for (size_t i = 0; i < scene.nodes.size(); ++i) {
        const Node& nd = scene.nodes[i];
        Mat4 lm;
        if (nd.track) {
            const Key k = SampleTrack(*nd.track, t);
            lm = TrsToMat(k.pos, k.rot, k.scale);
        } else {
            lm = TrsToMat(nd.pos, nd.rot, nd.scale);
        }
        s.world_mats[i] = nd.parent < 0 ? lm : MatMul(lm, s.world_mats[size_t(nd.parent)]);
    }

    s.skin_mats.resize(scene.slot_skins.size());
    for (size_t i = 0; i < scene.slot_skins.size(); ++i) {
        s.skin_mats[i] = MatMul(scene.slot_skins[i].inv_bind, s.world_mats[size_t(scene.slot_skins[i].drive_node)]);
    }

    // 2. Skin vertices and compute view-space Gouraud + rim lighting.
    const Camera& cam = scene.cam;
    constexpr float lx = -0.60f, ly = 0.55f, lz = -0.58f;
    s.spts.resize(scene.verts.size());
    s.slum.resize(scene.verts.size());
    for (size_t idx = 0; idx < scene.verts.size(); ++idx) {
        const RetargetVertex& rv = scene.verts[idx];
        float wx = 0.0f, wy = 0.0f, wz = 0.0f, wnx = 0.0f, wny = 0.0f, wnz = 0.0f;
        for (uint8_t k = 0; k < rv.count; ++k) {
            const float w = rv.bw[k].w;
            const Mat4& M = s.skin_mats[rv.bw[k].slot];
            wx += w * (rv.x * M[0] + rv.y * M[4] + rv.z * M[8] + M[12]);
            wy += w * (rv.x * M[1] + rv.y * M[5] + rv.z * M[9] + M[13]);
            wz += w * (rv.x * M[2] + rv.y * M[6] + rv.z * M[10] + M[14]);
            wnx += w * (rv.nx * M[0] + rv.ny * M[4] + rv.nz * M[8]);
            wny += w * (rv.nx * M[1] + rv.ny * M[5] + rv.nz * M[9]);
            wnz += w * (rv.nx * M[2] + rv.ny * M[6] + rv.nz * M[10]);
        }
        const float dx = wx - cam.pos[0], dy = wy - cam.pos[1], dz = wz - cam.pos[2];
        float cz = dx * cam.fwd[0] + dy * cam.fwd[1] + dz * cam.fwd[2];
        if (cz < 1.0f) cz = 1.0f;
        const float inv_cz = 1.0f / cz;
        const float sx = float(kWidth) * 0.5f + ((dx * cam.right[0] + dy * cam.right[1] + dz * cam.right[2]) * inv_cz) * cam.fy;
        const float sy = float(kHeight) * 0.5f - ((dx * cam.up[0] + dy * cam.up[1] + dz * cam.up[2]) * inv_cz) * cam.fy;
        const float nl = std::sqrt(wnx * wnx + wny * wny + wnz * wnz);
        const float inv_nl = nl > 1e-6f ? (1.0f / nl) : 1.0f;
        const float vnx = (wnx * cam.right[0] + wny * cam.right[1] + wnz * cam.right[2]) * inv_nl;
        const float vny = (wnx * cam.up[0] + wny * cam.up[1] + wnz * cam.up[2]) * inv_nl;
        const float vnz = (wnx * cam.fwd[0] + wny * cam.fwd[1] + wnz * cam.fwd[2]) * inv_nl;
        const float ndotl = std::max(0.0f, vnx * lx + vny * ly + vnz * lz);
        const float rim_base = std::max(0.0f, 1.0f - std::fabs(vnz));
        const float rim = std::pow(rim_base, 2.2f) * std::max(0.0f, -vnx * 0.85f + 0.15f);
        s.spts[idx] = {sx, sy, cz};
        s.slum[idx] = 144.0f + 44.0f * ndotl + 60.0f * rim;
    }

    // 3. Clear clothed Rin below the neck onto the clean static background plate, preserving hair and piano.
    for (uint32_t y = 420; y < kHeight; ++y) {
        uint8_t* ly_row = luma + size_t(y) * stride;
        uint8_t* uv_row = chroma + size_t(y / 2) * stride;
        const uint8_t* oy = s.orig_y.data() + size_t(y) * kWidth;
        const uint8_t* ouv = s.orig_uv.data() + size_t(y / 2) * kWidth;
        const uint8_t* by = s.bg_y.data() + size_t(y) * kWidth;
        const uint8_t* buv = s.bg_uv.data() + size_t(y / 2) * kWidth;
        for (uint32_t x = 150; x < 820; ++x) {
            if (x >= 458 && y <= 872 && oy[x] < 32) continue;
            if (x >= 590 && y < 760) continue;
            if (y < 480 && ouv[(x & ~1u) + 1] >= 151 && oy[x] >= 60) continue;
            if (oy[x] >= 44) {
                ly_row[x] = by[x];
                if ((x & 1u) == 0 && (y & 1u) == 0) {
                    uv_row[x] = buv[x];
                    uv_row[x + 1] = buv[x + 1];
                }
            }
        }
    }

    // 4. Z-buffered Gouraud rasterization of Rin's 3D nude body.
    s.zbuf.assign(size_t(kWidth) * kHeight, 1e9f);
    for (const Triangle& tri : scene.tris) {
        const Vec3& p0 = s.spts[tri.i0];
        const Vec3& p1 = s.spts[tri.i1];
        const Vec3& p2 = s.spts[tri.i2];
        const float area = (p1[0] - p0[0]) * (p2[1] - p0[1]) - (p1[1] - p0[1]) * (p2[0] - p0[0]);
        if (std::fabs(area) < 0.15f) continue;
        const int minx = std::max(0, int(std::min({p0[0], p1[0], p2[0]})));
        const int maxx = std::min(int(kWidth) - 1, int(std::max({p0[0], p1[0], p2[0]})) + 1);
        const int miny = std::max(395, int(std::min({p0[1], p1[1], p2[1]})));
        const int maxy = std::min(int(kHeight) - 1, int(std::max({p0[1], p1[1], p2[1]})) + 1);
        if (minx >= maxx || miny >= maxy) continue;
        const float inv_a = 1.0f / area;
        const float l0 = s.slum[tri.i0], l1 = s.slum[tri.i1], l2 = s.slum[tri.i2];

        for (int py = miny; py < maxy; ++py) {
            const float fpy = float(py);
            uint8_t* ly_row = luma + size_t(py) * stride;
            uint8_t* uv_row = chroma + size_t(py / 2) * stride;
            const uint8_t* oy = s.orig_y.data() + size_t(py) * kWidth;
            const uint8_t* ouv = s.orig_uv.data() + size_t(py / 2) * kWidth;
            float* zrow = s.zbuf.data() + size_t(py) * kWidth;
            for (int px = minx; px < maxx; ++px) {
                const float fpx = float(px);
                const float w0 = ((p1[0] - fpx) * (p2[1] - fpy) - (p1[1] - fpy) * (p2[0] - fpx)) * inv_a;
                if (w0 < 0.0f) continue;
                const float w1 = ((p2[0] - fpx) * (p0[1] - fpy) - (p2[1] - fpy) * (p0[0] - fpx)) * inv_a;
                if (w1 < 0.0f) continue;
                const float w2 = 1.0f - w0 - w1;
                if (w2 < 0.0f) continue;
                // Keep black piano keyboard shelf/cheek, pink hair, and face above the neck in front.
                if (py >= 748 && py <= 872 && px >= 460 && oy[px] < 32) continue;
                if (py < 760 && px >= 610 && oy[px] < 32) continue;
                const size_t uvx = size_t(px & ~1);
                if (py < 465 && ouv[uvx + 1] >= 151 && oy[px] >= 60) continue;
                if (py < 418 && oy[px] >= 95 && int(ouv[uvx + 1]) - int(ouv[uvx]) >= 18) continue;

                const float z = w0 * p0[2] + w1 * p1[2] + w2 * p2[2];
                if (z < zrow[px]) {
                    zrow[px] = z;
                    const int lum = ClampByte(int(w0 * l0 + w1 * l1 + w2 * l2));
                    const float hi = std::clamp(float(lum - 190) / 35.0f, 0.0f, 1.0f);
                    ly_row[px] = uint8_t(lum);
                    uv_row[uvx] = ClampByte(int(115.0f + 7.0f * hi));
                    uv_row[uvx + 1] = ClampByte(int(147.0f - 8.0f * hi));
                }
            }
        }
    }
}

} // namespace

extern "C" void cfb_no_clothes_movie_configure(const char* app0) {
    State& o = TheState();
    std::lock_guard<std::mutex> lock(o.mutex);
    const std::filesystem::path next = app0 ? std::filesystem::path(app0) : std::filesystem::path();
    if (o.app0 != next) {
        o.app0 = next;
        o.scene = RinScene{};
        o.scratch.bg_initialized = false;
    }
}

extern "C" int cfb_no_clothes_movie_is_target(const char* guest) {
    return guest && IsTargetMovie(guest) ? 1 : 0;
}

extern "C" void cfb_no_clothes_movie_opened(const char* guest, const char* host) {
    (void)host;
    if (!guest) return;
    const std::string_view path(guest);
    if (!EndsWithNoCase(path, ".usm")) return;
    State& o = TheState();
    std::lock_guard<std::mutex> lock(o.mutex);
    ++o.generation;
    o.armed = IsTargetMovie(path);
    if (o.armed) {
        o.scratch.bg_initialized = false;
        if (!LoadRinScene(o.app0, o.scene)) std::puts("No Clothes: 3D phone video unavailable; the movie is unchanged");
    }
}

extern "C" void cfb_no_clothes_movie_frame(const void* decoder, uint8_t* luma, uint8_t* chroma, uint32_t pitch,
                                           uint32_t width, uint32_t height, int64_t pts) {
    State& o = TheState();
    std::lock_guard<std::mutex> lock(o.mutex);
    if (!luma) {
        o.decoders.erase(decoder);
        return;
    }
    auto found = o.decoders.find(decoder);
    const bool restarted = found != o.decoders.end() && pts >= 0 && found->second.count && pts < found->second.last_pts;
    if (found == o.decoders.end() || (restarted && found->second.generation != o.generation)) {
        Binding binding;
        binding.active = o.armed;
        binding.generation = o.generation;
        found = o.decoders.insert_or_assign(decoder, binding).first;
    }
    Binding& b = found->second;
    uint32_t frame = b.count;
    if (!b.count) {
        b.first_pts = pts;
    } else if (pts >= 0 && b.first_pts >= 0) {
        if (pts < b.first_pts) {
            b.first_pts = pts;
            b.count = 0;
            frame = 0;
        } else {
            if (!b.step && pts > b.last_pts) b.step = pts - b.last_pts;
            if (b.step) frame = uint32_t((pts - b.first_pts + b.step / 2) / b.step);
        }
    }
    b.last_pts = pts;
    ++b.count;
    if (!b.active || !cfb_no_clothes_enabled()) return;
    if (!chroma || width != kWidth || height != kHeight || pitch < width) return;
    if (!LoadRinScene(o.app0, o.scene)) return;
    RenderRin3dFrame(o.scene, o.scratch, frame, luma, chroma, pitch);
}

extern "C" void cfb_no_clothes_movie_reset(void) {
    State& o = TheState();
    std::lock_guard<std::mutex> lock(o.mutex);
    o.app0.clear();
    o.armed = false;
    o.generation = 0;
    o.decoders.clear();
    o.scene = RinScene{};
    o.scratch.bg_initialized = false;
}
