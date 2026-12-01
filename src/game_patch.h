/* In-memory changes to the supported game executable: each one is checked against the bytes it replaces, and a set is
 * written whole or not at all. */
#ifndef CFB_GAME_PATCH_H
#define CFB_GAME_PATCH_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Host routines the game's code calls or jumps to directly use its calling convention. */
#if defined(__x86_64__) && (defined(__clang__) || defined(__GNUC__))
#define CFB_GUEST_ABI __attribute__((sysv_abi))
#else
#define CFB_GUEST_ABI
#endif

#define CFB_PATCH_MAX_BYTES 16
#define CFB_PATCH_SET_MAX 160
#define CFB_ANY (-1) /* a wildcard in a byte pattern */

typedef struct {
    const char *what;
    uint64_t offset;
    uint8_t length;
    uint8_t original[CFB_PATCH_MAX_BYTES];
    uint8_t replacement[CFB_PATCH_MAX_BYTES];
} CfbPatch;

typedef struct {
    CfbPatch items[CFB_PATCH_SET_MAX];
    size_t count;
} CfbPatchSet;

/* 0 with a message when the set is full or the length is 0 or above CFB_PATCH_MAX_BYTES. */
int cfb_patch_add(CfbPatchSet *set, const char *what, uint64_t offset, const void *original, const void *replacement,
                  size_t length, char *error, size_t error_size);

/* 1 when every change lies inside the image, finds its original bytes there and shares no byte with another. */
int cfb_patch_check(const uint8_t *image, uint64_t size, const CfbPatchSet *set, char *error, size_t error_size);

/* Checks the set, then writes all of it; nothing is written when the check fails. */
int cfb_patch_apply(uint8_t *image, uint64_t size, const CfbPatchSet *set, char *error, size_t error_size);

/* Appends `from` to `into` when no change of one overlaps a change of the other. */
int cfb_patch_merge(CfbPatchSet *into, const CfbPatchSet *from, char *error, size_t error_size);

/* 1 when none of the 8-byte relocation writes at `targets` shares a byte with a change of the set. */
int cfb_patch_check_relocations(const CfbPatchSet *set, const uint64_t *targets, size_t count, char *error,
                                size_t error_size);

/* A byte pattern that a feature expects exactly once in the executable. */
typedef struct {
    const char *name;
    const short *pattern;
    size_t count;
} CfbLocator;

/* `pattern` (bytes, or CFB_ANY) at `offset`, inside the image. */
int cfb_pattern_at(const uint8_t *image, uint64_t size, uint64_t offset, const short *pattern, size_t count);

/* Occurrences of `pattern` in the image, stopping at `limit`; the first one in *first. */
uint32_t cfb_pattern_count(const uint8_t *image, uint64_t size, const short *pattern, size_t count, uint32_t limit,
                           uint64_t *first);

/* The target of the rel32 that ends `end` bytes after `instruction` (its displacement at instruction + end - 4);
 * UINT64_MAX when it falls outside the image. */
uint64_t cfb_rel32_target(const uint8_t *image, uint64_t size, uint64_t instruction, uint64_t end);

#ifdef __cplusplus
}
#endif

#endif
