#ifndef CFB_NATIVE_SCENE_H
#define CFB_NATIVE_SCENE_H

#include "native_morph.h"

#ifdef __cplusplus
extern "C" {
#endif

enum {
    CFB_SCENE_AUXILIARY = 1,
    CFB_SCENE_EARLY_LISTS = 2,
    CFB_SCENE_LATE_LISTS = 4,
    CFB_SCENE_ALL_PATHS = 7,
};

typedef enum {
    CFB_SCENE_OK,
    CFB_SCENE_LAYOUT,
    CFB_SCENE_BUSY_LIST,
    CFB_SCENE_CALLBACK,
    CFB_SCENE_COMMAND,
    CFB_SCENE_CAPACITY,
} CfbNativeSceneStatus;

typedef enum {
    CFB_SCENE_MORPH,
    CFB_SCENE_MATRIX,
    CFB_SCENE_VERTEX_BINDINGS,
    CFB_SCENE_INDEXED_DRAW,
} CfbNativeSceneOpcode;

typedef struct {
    uint64_t node, command, operand;
    CfbNativeSceneOpcode opcode;
    unsigned pass, bucket, lane;
    uint32_t index_count, primitive;
    float matrix[16];
} CfbNativeSceneCommand;

typedef struct {
    uint64_t image, framework;
    unsigned context_index, paths, prepass_mask;
    size_t node_budget;
} CfbNativeSceneFrame;

typedef struct {
    CfbNativeSceneCommand *commands;
    size_t capacity, count;
    uint64_t rejected_address;
} CfbNativeScenePlan;

/* The worker owns the selected lists for the duration of the capture. */
CfbNativeSceneStatus cfb_native_scene_capture(CfbProbeRead read, void *context, const CfbNativeSceneFrame *frame,
                                              CfbNativeScenePlan *plan);

typedef struct {
    uint64_t model;
    unsigned bank;
    CfbNativeMorphStorage storage;
} CfbNativeSceneMesh;

/* Mesh scratch is disjoint. Keep the prepared pass array at a stable address through dispatch. */
int cfb_native_scene_prepare(CfbProbeRead read, void *context, const CfbNativeScenePlan *plan, uint64_t image,
                             float alpha, const CfbNativeSceneMesh *meshes, size_t mesh_count,
                             CfbNativeMorphPass *passes, size_t *prepared);

typedef struct {
    float matrix[16];
    uint32_t dirty;
    uint8_t identity;
} CfbNativeSceneTransform;

/* For the transform opcode, after the caller has exclusive ownership of the encoder state. */
int cfb_native_scene_transform_save(const void *encoder, size_t size, CfbNativeSceneTransform *state);
int cfb_native_scene_transform_restore(void *encoder, size_t size, const CfbNativeSceneTransform *state);

enum {
    CFB_SCENE_ENCODER_ALIGNMENT = 256,
    CFB_SCENE_ENCODER_BYTES = 0x60da00,
};

typedef struct {
    const uint32_t *words;
    size_t bytes;
} CfbNativeSceneRecording;

typedef int (*CfbNativeSceneEncode)(void *context);

/* Requires the verified image and exclusive render-worker ownership. Encode only, with no submit or flip.
 * The recording borrows scratch until the caller consumes it. */
int cfb_native_scene_record(uint8_t *image, size_t image_size, void *scratch, size_t scratch_size,
                            CfbNativeSceneEncode encode, void *context, CfbNativeSceneRecording *recording);

#ifdef __cplusplus
}
#endif
#endif
