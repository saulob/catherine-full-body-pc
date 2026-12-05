#ifndef CFB_NATIVE_MORPH_H
#define CFB_NATIVE_MORPH_H

#include "gameplay_probe.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    void *descriptor, *vertices, *indices;
    size_t descriptor_capacity, vertex_capacity, index_capacity;
    uint64_t guest_vertices, guest_indices;
} CfbNativeMorphStorage;

typedef struct {
    size_t descriptor_bytes, vertex_bytes, index_bytes;
    uint64_t commands[10];
    float transform[16];
} CfbNativeMorphPass;

typedef struct {
    uint64_t morph_opcode, indexed_opcode, index_address;
    uint32_t index_count, primitive;
    uint64_t expected_descriptor;
} CfbNativeMorphDraw;

/* Prepare a 16-bit triangle list. The caller holds both model banks stable and supplies the original draw state. */
int cfb_native_morph_prepare(CfbProbeRead read, void *context, uint64_t model, unsigned current_slot,
                             const CfbNativeMorphDraw *draw, float alpha,
                             const CfbNativeMorphStorage *storage, CfbNativeMorphPass *pass);

#ifdef __cplusplus
}
#endif
#endif
