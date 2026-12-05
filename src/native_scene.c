#include "native_scene.h"

#include <string.h>

enum {
    kBucketBytes = 0x40,
    kMatrixOffset = 0x20,
    kIdentityOffset = 0x310,
    kDirtyOffset = 0x314,
    kMorphRva = 0x3ff180,
    kMatrixRva = 0x3ff2e0,
    kBindingsRva = 0x3ff360,
    kIndexedRva = 0x3ffe60,
};

typedef struct {
    CfbProbeRead read;
    void *context;
    const CfbNativeSceneFrame *frame;
    CfbNativeScenePlan *plan;
    size_t count, nodes_left;
} Capture;

static int get(const Capture *capture, uint64_t base, size_t offset, void *out, size_t size) {
    return base && offset <= UINT64_MAX - base && size <= UINT64_MAX - (base + offset) &&
           capture->read(base + offset, out, size, capture->context);
}

static CfbNativeSceneStatus reject(Capture *capture, CfbNativeSceneStatus status, uint64_t address) {
    capture->plan->rejected_address = address;
    return status;
}

static CfbNativeSceneStatus stream(Capture *capture, uint64_t at, uint64_t node, unsigned pass,
                                  unsigned bucket, unsigned lane) {
    for (;;) {
        uint64_t opcode;
        if (!get(capture, at, 0, &opcode, 8)) return reject(capture, CFB_SCENE_LAYOUT, at);
        if (!opcode) return CFB_SCENE_OK;
        if (capture->count == capture->plan->capacity) return reject(capture, CFB_SCENE_CAPACITY, at);

        CfbNativeSceneCommand operation = {.node = node, .command = at, .pass = pass, .bucket = bucket, .lane = lane};
        size_t bytes;
        if (opcode < capture->frame->image) return reject(capture, CFB_SCENE_COMMAND, opcode);
        switch (opcode - capture->frame->image) {
        case kMorphRva:
            operation.opcode = CFB_SCENE_MORPH;
            bytes = 0x10;
            if (!get(capture, at, 8, &operation.operand, 8) || !operation.operand)
                return reject(capture, CFB_SCENE_LAYOUT, at);
            break;
        case kMatrixRva:
            operation.opcode = CFB_SCENE_MATRIX;
            bytes = 0x10;
            if (!get(capture, at, 8, &operation.operand, 8) ||
                (operation.operand && !get(capture, operation.operand, 0, operation.matrix, sizeof(operation.matrix))))
                return reject(capture, CFB_SCENE_LAYOUT, at);
            break;
        case kBindingsRva: {
            operation.opcode = CFB_SCENE_VERTEX_BINDINGS;
            bytes = 0x40;
            uint32_t count;
            if (!get(capture, at, 0x38, &count, sizeof(count)))
                return reject(capture, CFB_SCENE_LAYOUT, at);
            if (!count || count > 2) return reject(capture, CFB_SCENE_COMMAND, opcode);
            break;
        }
        case kIndexedRva: {
            operation.opcode = CFB_SCENE_INDEXED_DRAW;
            bytes = 0x28;
            uint32_t state;
            if (!get(capture, at, 8, &operation.operand, 8) ||
                !get(capture, at, 0x1c, &operation.index_count, 4) ||
                !get(capture, at, 0x20, &state, 4) ||
                !get(capture, at, 0x24, &operation.primitive, 4))
                return reject(capture, CFB_SCENE_LAYOUT, at);
            if (!operation.operand || !operation.index_count || state)
                return reject(capture, CFB_SCENE_COMMAND, opcode);
            break;
        }
        default:
            return reject(capture, CFB_SCENE_COMMAND, opcode);
        }
        if (bytes > UINT64_MAX - at) return reject(capture, CFB_SCENE_LAYOUT, at);
        capture->plan->commands[capture->count++] = operation;
        at += bytes;
    }
}

static CfbNativeSceneStatus lane(Capture *capture, uint64_t node, uint64_t tail, unsigned pass,
                                unsigned bucket, unsigned lane_index, int callbacks_run) {
    uint64_t last = 0;
    while (node) {
        uint64_t fields[8];
        if (!capture->nodes_left) return reject(capture, CFB_SCENE_CAPACITY, node);
        --capture->nodes_left;
        if ((node & 7) || !get(capture, node, 0, fields, sizeof(fields))) return reject(capture, CFB_SCENE_LAYOUT, node);
        if (callbacks_run && (fields[3] || fields[4]))
            return reject(capture, CFB_SCENE_CALLBACK, fields[3] ? fields[3] : fields[4]);
        if (fields[0]) {
            CfbNativeSceneStatus status = stream(capture, fields[0], node, pass, bucket, lane_index);
            if (status != CFB_SCENE_OK) return status;
        }
        last = node;
        node = fields[5 + lane_index];
    }
    return last == tail ? CFB_SCENE_OK : reject(capture, CFB_SCENE_LAYOUT, tail);
}

static CfbNativeSceneStatus buckets(Capture *capture, size_t slot_offset, unsigned pass, unsigned begin,
                                    unsigned end, unsigned lanes, int node_callbacks, int bucket_callbacks) {
    uint64_t base;
    if (!get(capture, capture->frame->framework, slot_offset + capture->frame->context_index * 8, &base, 8))
        return reject(capture, CFB_SCENE_LAYOUT, capture->frame->framework);
    for (unsigned bucket = begin; bucket <= end; ++bucket) {
        uint64_t fields[8];
        if (!get(capture, base, bucket * kBucketBytes, fields, sizeof(fields)))
            return reject(capture, CFB_SCENE_LAYOUT, base);
        if ((uint32_t)fields[0] > INT32_MAX) return reject(capture, CFB_SCENE_BUSY_LIST, base + bucket * kBucketBytes);
        if (bucket_callbacks && (fields[3] || fields[5]) && (fields[1] || fields[2]))
            return reject(capture, CFB_SCENE_CALLBACK, fields[1] ? fields[1] : fields[2]);
        for (unsigned i = 0; i < lanes; ++i) {
            const CfbNativeSceneStatus status = lane(capture, fields[3 + 2 * i], fields[4 + 2 * i], pass, bucket, i,
                                                     node_callbacks);
            if (status != CFB_SCENE_OK) return status;
        }
    }
    return CFB_SCENE_OK;
}

CfbNativeSceneStatus cfb_native_scene_capture(CfbProbeRead read, void *context, const CfbNativeSceneFrame *frame,
                                              CfbNativeScenePlan *plan) {
    if (!plan) return CFB_SCENE_LAYOUT;
    plan->count = 0;
    plan->rejected_address = 0;
    if (!read || !frame || !frame->image || !frame->framework || frame->context_index > 1 ||
        (frame->paths & ~CFB_SCENE_ALL_PATHS) || (frame->prepass_mask & ~7u) ||
        (plan->capacity && !plan->commands)) return CFB_SCENE_LAYOUT;
    Capture capture = {read, context, frame, plan, 0, frame->node_budget};
    CfbNativeSceneStatus status;
    if (frame->paths & CFB_SCENE_AUXILIARY) {
        status = buckets(&capture, 0x128, 0, 0, 0, 1, 1, 0);
        if (status != CFB_SCENE_OK) return status;
    }
    for (unsigned prepass = 0; prepass < 3; ++prepass) {
        if (!(frame->prepass_mask & (1u << prepass))) continue;
        status = buckets(&capture, 0x108, 1 + prepass, 0, 1, 2, 0, 1);
        if (status != CFB_SCENE_OK) return status;
    }
    if (frame->paths & CFB_SCENE_EARLY_LISTS) {
        status = buckets(&capture, 0x118, 4, 0, 9, 2, 1, 1);
        if (status != CFB_SCENE_OK) return status;
    }
    if (frame->paths & CFB_SCENE_LATE_LISTS) {
        status = buckets(&capture, 0x118, 5, 10, 101, 2, 1, 1);
        if (status != CFB_SCENE_OK) return status;
    }
    plan->count = capture.count;
    return CFB_SCENE_OK;
}

static int morph_sequence(const CfbNativeSceneCommand commands[3]) {
    if (commands[0].opcode != CFB_SCENE_MORPH || commands[1].opcode != CFB_SCENE_MATRIX ||
        commands[2].opcode != CFB_SCENE_INDEXED_DRAW) return 0;
    for (unsigned i = 1; i < 3; ++i)
        if (commands[0].node != commands[i].node || commands[0].pass != commands[i].pass ||
            commands[0].lane != commands[i].lane || commands[0].bucket != commands[i].bucket) return 0;
    return 1;
}

static int overlaps(uint64_t first, size_t first_size, uint64_t second, size_t second_size) {
    if (!first || !second || !first_size || !second_size) return 0;
    return first <= second ? second - first < first_size : first - second < second_size;
}

static int aliases(const CfbNativeMorphStorage *a, const CfbNativeMorphStorage *b) {
    const uint64_t a_host[] = {(uintptr_t)a->descriptor, (uintptr_t)a->vertices, (uintptr_t)a->indices};
    const uint64_t b_host[] = {(uintptr_t)b->descriptor, (uintptr_t)b->vertices, (uintptr_t)b->indices};
    const size_t a_size[] = {a->descriptor_capacity, a->vertex_capacity, a->index_capacity};
    const size_t b_size[] = {b->descriptor_capacity, b->vertex_capacity, b->index_capacity};
    for (size_t i = 0; i < 3; ++i)
        for (size_t j = 0; j < 3; ++j)
            if (overlaps(a_host[i], a_size[i], b_host[j], b_size[j])) return 1;
    return overlaps(a->guest_vertices, a->vertex_capacity, b->guest_vertices, b->vertex_capacity) ||
           overlaps(a->guest_vertices, a->vertex_capacity, b->guest_indices, b->index_capacity) ||
           overlaps(a->guest_indices, a->index_capacity, b->guest_vertices, b->vertex_capacity) ||
           overlaps(a->guest_indices, a->index_capacity, b->guest_indices, b->index_capacity);
}

static int prepare_morph(CfbProbeRead read, void *context, const CfbNativeSceneCommand commands[3],
                         uint64_t image, const CfbNativeSceneMesh *mesh, float alpha, CfbNativeMorphPass *pass) {
    const CfbNativeMorphDraw draw = {image + kMorphRva, image + kIndexedRva, commands[2].operand,
                                    commands[2].index_count, commands[2].primitive, commands[0].operand};
    if (!cfb_native_morph_prepare(read, context, mesh->model, mesh->bank, &draw, alpha, &mesh->storage, pass)) return 0;
    memmove(pass->commands + 4, pass->commands + 2, 6 * sizeof(pass->commands[0]));
    pass->commands[2] = image + kMatrixRva;
    if (commands[1].operand) {
        memcpy(pass->transform, commands[1].matrix, sizeof(pass->transform));
        pass->commands[3] = (uintptr_t)pass->transform;
    } else {
        pass->commands[3] = 0;
    }
    return 1;
}

int cfb_native_scene_prepare(CfbProbeRead read, void *context, const CfbNativeScenePlan *plan, uint64_t image,
                             float alpha, const CfbNativeSceneMesh *meshes, size_t mesh_count,
                             CfbNativeMorphPass *passes, size_t *prepared) {
    if (!prepared) return 0;
    *prepared = 0;
    if (!plan || !plan->commands || plan->count > plan->capacity || !meshes || !passes || !mesh_count ||
        !image || image > UINT64_MAX - kIndexedRva ||
        plan->count % 3 || plan->count / 3 != mesh_count) return 0;
    for (size_t i = 0; i < mesh_count; ++i) {
        if (!morph_sequence(plan->commands + i * 3)) return 0;
        for (size_t j = 0; j < i; ++j)
            if (aliases(&meshes[i].storage, &meshes[j].storage)) return 0;
    }
    for (size_t i = 0; i < mesh_count; ++i) {
        if (!prepare_morph(read, context, plan->commands + i * 3, image, &meshes[i], alpha, &passes[i])) return 0;
    }
    *prepared = mesh_count;
    return 1;
}

int cfb_native_scene_transform_save(const void *encoder, size_t size, CfbNativeSceneTransform *state) {
    if (!encoder || !state || size < kDirtyOffset + sizeof(state->dirty)) return 0;
    const uint8_t *bytes = encoder;
    memcpy(state->matrix, bytes + kMatrixOffset, sizeof(state->matrix));
    memcpy(&state->identity, bytes + kIdentityOffset, sizeof(state->identity));
    memcpy(&state->dirty, bytes + kDirtyOffset, sizeof(state->dirty));
    return 1;
}

int cfb_native_scene_transform_restore(void *encoder, size_t size, const CfbNativeSceneTransform *state) {
    if (!encoder || !state || size < kDirtyOffset + sizeof(state->dirty)) return 0;
    uint8_t *bytes = encoder;
    memcpy(bytes + kMatrixOffset, state->matrix, sizeof(state->matrix));
    memcpy(bytes + kIdentityOffset, &state->identity, sizeof(state->identity));
    memcpy(bytes + kDirtyOffset, &state->dirty, sizeof(state->dirty));
    return 1;
}

enum {
    kGraphics = 0xba3e90,
    kGnmSlot = 0x140,
    kTransformsSlot = 0x108,
    kRasterSlot = 0x110,
    kTexturesSlot = 0x118,
    kTransformsBytes = 0x9a0,
    kRasterBytes = 0x38,
    kTexturesBytes = 0x310,
    kTransformsStorage = 0xcc00,
    kRasterStorage = 0xd600,
    kTexturesStorage = 0xd638,
    kDrawStorage = 0xda00,
    kDrawBytes = 0x400000,
    kConstantBytes = 0x200000,
    kGnmInit = 0x478b80,
    kGnmOverflow = 0x415850,
    kGnmBindings = 0x2e8,
    kTransformInit = 0x416540,
    kRasterInit = 0x415ed0,
};

_Static_assert(kDrawStorage + kDrawBytes + kConstantBytes == CFB_SCENE_ENCODER_BYTES, "encoder storage size");
_Static_assert(kTransformsStorage >= 0xcbd8 && kTransformsStorage + kTransformsBytes <= kRasterStorage &&
               kRasterStorage + kRasterBytes <= kTexturesStorage && kTexturesStorage + kTexturesBytes <= kDrawStorage,
               "disjoint native encoder objects");
_Static_assert(kTexturesSlot == kTransformsSlot + 2 * sizeof(void *) &&
               kRasterSlot == kTransformsSlot + sizeof(void *), "native graphics slots");

typedef void (CFB_GUEST_ABI *InitGnm)(void *, void *, uint32_t, void *, uint32_t, void *);
typedef void (CFB_GUEST_ABI *InitState)(void *);

static int encoder_sites(const uint8_t *image) {
    static const uint8_t gnm[] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54,
                                  0x53, 0x48, 0x83, 0xec, 0x28, 0x48, 0x8b, 0x05, 0xf0, 0x6a, 0x3c, 0x00};
    static const uint8_t transforms[] = {0x55, 0x48, 0x89, 0xe5, 0x53, 0x50, 0x48, 0x8d, 0x15, 0x43, 0xd9, 0x78, 0x00};
    static const uint8_t raster[] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x56, 0x53, 0x48, 0x89, 0xfb, 0xe8, 0x31, 0x09, 0x05, 0x00};
    static const uint8_t overflow[] = {0x48, 0x85, 0xd2, 0x74, 0x06, 0xc7, 0x02, 0, 0, 0, 0, 0x31, 0xc0, 0xc3};
    return !memcmp(image + kGnmInit, gnm, sizeof(gnm)) &&
           !memcmp(image + kTransformInit, transforms, sizeof(transforms)) &&
           !memcmp(image + kRasterInit, raster, sizeof(raster)) &&
           !memcmp(image + kGnmOverflow, overflow, sizeof(overflow));
}

int cfb_native_scene_record(uint8_t *image, size_t image_size, void *scratch, size_t scratch_size,
                            CfbNativeSceneEncode encode, void *context, CfbNativeSceneRecording *recording) {
    if (!recording) return 0;
    *recording = (CfbNativeSceneRecording){0};
    if (!image || image_size < kGraphics + kGnmSlot + sizeof(void *) || !scratch ||
        scratch_size < CFB_SCENE_ENCODER_BYTES || (uintptr_t)scratch % CFB_SCENE_ENCODER_ALIGNMENT || !encode ||
        overlaps((uintptr_t)image, image_size, (uintptr_t)scratch, CFB_SCENE_ENCODER_BYTES) ||
        !encoder_sites(image)) return 0;

    uint8_t *graphics = image + kGraphics;
    void *active;
    void *original[3];
    memcpy(&active, graphics + kGnmSlot, sizeof(active));
    memcpy(original, graphics + kTransformsSlot, sizeof(original));
    if (active || !original[0] || !original[1] || !original[2]) return 0;
    const size_t original_bytes[] = {kTransformsBytes, kRasterBytes, kTexturesBytes};
    for (size_t i = 0; i < sizeof(original_bytes) / sizeof(original_bytes[0]); ++i)
        if (overlaps((uintptr_t)original[i], original_bytes[i], (uintptr_t)scratch, CFB_SCENE_ENCODER_BYTES)) return 0;

    uint8_t *storage = scratch;
    uint8_t *draw = storage + kDrawStorage;
    void *bindings[] = {image + kGnmOverflow, storage};
    void *isolated[] = {storage + kTransformsStorage, storage + kRasterStorage, storage + kTexturesStorage};
    memset(storage, 0, kDrawStorage);
    ((InitGnm)(image + kGnmInit))(storage, draw, kDrawBytes - 4, draw + kDrawBytes, kConstantBytes - 2, NULL);
    memcpy(storage + kGnmBindings, bindings, sizeof(bindings));
    ((InitState)(image + kTransformInit))(isolated[0]);
    ((InitState)(image + kRasterInit))(isolated[1]);

    uintptr_t initial_cursor;
    memcpy(&initial_cursor, storage + 0x10, sizeof(initial_cursor));
    memcpy(graphics + kTransformsSlot, isolated, sizeof(isolated));
    memcpy(graphics + kGnmSlot, &scratch, sizeof(scratch));
    const int encoded = encode(context);
    memcpy(graphics + kGnmSlot, &active, sizeof(active));
    memcpy(graphics + kTransformsSlot, original, sizeof(original));

    uintptr_t cursor;
    memcpy(&cursor, storage + 0x10, sizeof(cursor));
    if (!encoded || cursor <= initial_cursor || cursor < (uintptr_t)draw || cursor - (uintptr_t)draw > kDrawBytes - 0x84 ||
        cursor % sizeof(uint32_t)) return 0;
    recording->words = (const uint32_t *)draw;
    recording->bytes = cursor - (uintptr_t)draw;
    return 1;
}
