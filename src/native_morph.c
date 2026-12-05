#include "native_morph.h"

#include <math.h>
#include <string.h>

enum {
    kDescriptorBytes = 0xc0,
    kBindingBytes = 16,
    kMaximumBindings = 16,
    kWeights = 32,
    kTriangleList = 4,
};

typedef struct {
    uint64_t address, bytes;
} Range;

typedef struct {
    Range descriptor, vertices;
    uint64_t sources[2];
    float weights[kWeights];
    uint32_t vertex_count;
    uint16_t blends, stride, bindings;
} Bank;

static int valid(Range range) {
    return range.address && range.bytes && range.bytes <= UINT64_MAX - range.address;
}

static int overlaps(Range a, Range b) {
    return a.address < b.address + b.bytes && b.address < a.address + a.bytes;
}

static int contains(Range outer, Range inner) {
    return valid(inner) && inner.address >= outer.address && inner.address + inner.bytes <= outer.address + outer.bytes;
}

static int get(CfbProbeRead read, void *ctx, uint64_t at, size_t offset, void *out, size_t bytes) {
    return at && offset <= UINT64_MAX - at && valid((Range){at + offset, bytes}) &&
           read(at + offset, out, bytes, ctx);
}

static int bank(CfbProbeRead read, void *ctx, uint64_t owner, unsigned slot, uint32_t capacity, Bank *out) {
    uint8_t header[kDescriptorBytes];
    uint64_t address, bindings;
    if (!get(read, ctx, owner, 0x90 + slot * 8, &address, 8) ||
        !get(read, ctx, address, 0, header, sizeof(header))) return 0;
    memcpy(out->sources, header, sizeof(out->sources));
    memcpy(out->weights, header + 0x10, sizeof(out->weights));
    memcpy(&out->blends, header + 0x90, 2);
    memcpy(&out->stride, header + 0x92, 2);
    memcpy(&out->vertices.address, header + 0xa0, 8);
    memcpy(&bindings, header + 0xb0, 8);
    memcpy(&out->bindings, header + 0xb8, 2);
    out->descriptor = (Range){address, kDescriptorBytes + out->bindings * kBindingBytes};
    out->vertices.bytes = capacity;
    return out->blends && out->blends <= kWeights && out->stride >= 12 &&
           out->bindings && out->bindings <= kMaximumBindings && valid(out->descriptor) &&
           bindings == address + kDescriptorBytes && valid(out->vertices);
}

static int pair(CfbProbeRead read, void *ctx, uint64_t model, unsigned slot, Bank banks[2]) {
    uint32_t flags, capacity, count;
    uint64_t owner, source;
    if (slot >= 2 || !get(read, ctx, model, 0x20, &flags, 4) || !(flags & 0x40) ||
        !get(read, ctx, model, 0x180, &owner, 8)) return 0;
    if (flags & 1) {
        uint64_t pieces;
        if (!get(read, ctx, model, 0x58, &pieces, 8) || !get(read, ctx, pieces, 0, &source, 8) ||
            !get(read, ctx, source, 0x14, &capacity, 4)) return 0;
    } else if (!get(read, ctx, model, 0x40, &source, 8) || !get(read, ctx, source, 0x10, &capacity, 4)) {
        return 0;
    }
    if (!bank(read, ctx, owner, 1 - slot, capacity, &banks[0]) ||
        !bank(read, ctx, owner, slot, capacity, &banks[1]) ||
        banks[0].blends != banks[1].blends || banks[0].stride != banks[1].stride ||
        banks[0].bindings != banks[1].bindings || !banks[1].sources[0] || !banks[1].sources[1] ||
        memcmp(banks[0].sources, banks[1].sources, sizeof(banks[0].sources)) ||
        !get(read, ctx, banks[1].sources[0], 4, &count, 4) || !count ||
        (uint64_t)count * banks[1].stride > capacity) return 0;
    const Range ranges[] = {banks[0].descriptor, banks[1].descriptor, banks[0].vertices, banks[1].vertices};
    for (size_t i = 0; i < sizeof(ranges) / sizeof(*ranges); ++i)
        for (size_t j = 0; j < i; ++j)
            if (overlaps(ranges[i], ranges[j])) return 0;
    banks[1].vertex_count = count;
    return 1;
}

static int storage_valid(const CfbNativeMorphStorage *s, const Bank banks[2], Range indices) {
    const Bank *now = &banks[1];
    const Range destinations[] = {
        {(uintptr_t)s->descriptor, now->descriptor.bytes},
        {(uintptr_t)s->vertices, now->vertices.bytes},
        {(uintptr_t)s->indices, indices.bytes},
    };
    const Range inputs[] = {banks[0].descriptor, now->descriptor, banks[0].vertices, now->vertices, indices};
    if (s->descriptor_capacity < now->descriptor.bytes || s->vertex_capacity < now->vertices.bytes ||
        s->index_capacity < indices.bytes) return 0;
    const Range device_vertices = {s->guest_vertices, now->vertices.bytes};
    const Range device_indices = {s->guest_indices, indices.bytes};
    if (!valid(device_vertices) || !valid(device_indices) ||
        ((uintptr_t)s->vertices & 15) || (device_vertices.address & 15) ||
        device_vertices.address + device_vertices.bytes > (UINT64_C(1) << 40) ||
        overlaps(device_vertices, device_indices)) return 0;
    for (size_t i = 0; i < sizeof(destinations) / sizeof(*destinations); ++i) {
        if (!valid(destinations[i])) return 0;
        for (size_t j = 0; j < i; ++j)
            if (overlaps(destinations[i], destinations[j])) return 0;
    }
    for (size_t i = 0; i < sizeof(inputs) / sizeof(*inputs); ++i) {
        if (i + 1 < sizeof(inputs) / sizeof(*inputs) && overlaps(inputs[i], indices)) return 0;
        if (overlaps(device_vertices, inputs[i]) || overlaps(device_indices, inputs[i])) return 0;
        for (size_t j = 0; j < sizeof(destinations) / sizeof(*destinations); ++j)
            if (overlaps(destinations[j], inputs[i])) return 0;
    }
    return 1;
}

static int rebind(uint8_t *entry, Range vertices, uint64_t destination) {
    const uint64_t address_mask = (UINT64_C(1) << 40) - 1;
    uint64_t packed;
    uint32_t records, control;
    memcpy(&packed, entry, 8);
    memcpy(&records, entry + 8, 4);
    memcpy(&control, entry + 12, 4);
    const uint64_t stride = (packed >> 48) & 0x3fff;
    const Range source = {packed & address_mask, records * (stride ? stride : 1)};
    if (control >> 30 || !contains(vertices, source)) return 0;
    packed = (packed & ~address_mask) | (destination + (source.address - vertices.address));
    memcpy(entry, &packed, 8);
    return 1;
}

int cfb_native_morph_prepare(CfbProbeRead read, void *ctx, uint64_t model, unsigned slot,
                             const CfbNativeMorphDraw *draw, float alpha,
                             const CfbNativeMorphStorage *s, CfbNativeMorphPass *pass) {
    if (!pass) return 0;
    memset(pass, 0, sizeof(*pass));
    if (!draw || !draw->morph_opcode || !draw->indexed_opcode || draw->primitive != kTriangleList ||
        draw->index_count % 3) return 0;
    Bank banks[2];
    const Range indices = {draw->index_address, draw->index_count * UINT64_C(2)};
    if (!read || !s || !valid(indices) || (indices.address & 1) || (s->guest_indices & 1) ||
        !isfinite(alpha) || alpha < 0.0f || alpha > 1.0f ||
        !pair(read, ctx, model, slot, banks) || !storage_valid(s, banks, indices)) return 0;

    const Bank *now = &banks[1];
    if (draw->expected_descriptor && draw->expected_descriptor != now->descriptor.address) return 0;
    uint8_t descriptor[kDescriptorBytes + kMaximumBindings * kBindingBytes] = {0};
    if (!get(read, ctx, now->descriptor.address, kDescriptorBytes, descriptor + kDescriptorBytes,
             now->bindings * kBindingBytes)) return 0;
    for (unsigned i = 0; i < now->bindings; ++i)
        if (!rebind(descriptor + kDescriptorBytes + i * kBindingBytes, now->vertices, s->guest_vertices)) return 0;

    memcpy(descriptor, now->sources, sizeof(now->sources));
    for (unsigned i = 0; i < now->blends; ++i) {
        const float weight = (1.0f - alpha) * banks[0].weights[i] + alpha * now->weights[i];
        if (!isfinite(weight)) return 0;
        memcpy(descriptor + 0x10 + i * sizeof(weight), &weight, sizeof(weight));
    }
    const uint64_t vertices = (uintptr_t)s->vertices;
    const uint64_t bindings = (uintptr_t)s->descriptor + kDescriptorBytes;
    memcpy(descriptor + 0x90, &now->blends, 2);
    memcpy(descriptor + 0x92, &now->stride, 2);
    memcpy(descriptor + 0xa0, &vertices, 8);
    memcpy(descriptor + 0xb0, &bindings, 8);
    memcpy(descriptor + 0xb8, &now->bindings, 2);
    if (!get(read, ctx, now->vertices.address, 0, s->vertices, now->vertices.bytes) ||
        !get(read, ctx, indices.address, 0, s->indices, indices.bytes)) return 0;
    for (uint32_t i = 0; i < draw->index_count; ++i) {
        uint16_t index;
        memcpy(&index, (const uint8_t *)s->indices + (size_t)i * sizeof(index), sizeof(index));
        if (index >= now->vertex_count) return 0;
    }
    memcpy(s->descriptor, descriptor, now->descriptor.bytes);
    pass->descriptor_bytes = now->descriptor.bytes;
    pass->vertex_bytes = now->vertices.bytes;
    pass->index_bytes = indices.bytes;
    pass->commands[0] = draw->morph_opcode;
    pass->commands[1] = (uintptr_t)s->descriptor;
    pass->commands[2] = draw->indexed_opcode;
    pass->commands[3] = s->guest_indices;
    pass->commands[5] = (uint64_t)draw->index_count << 32;
    pass->commands[6] = (uint64_t)draw->primitive << 32;
    return 1;
}
