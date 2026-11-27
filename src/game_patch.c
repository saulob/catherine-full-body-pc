#include "game_patch.h"

#include <stdio.h>
#include <string.h>

static int fail(char *error, size_t size, const char *what, const char *problem, uint64_t offset) {
    if (error && size) snprintf(error, size, "%s: %s at image offset 0x%llx", what, problem, (unsigned long long)offset);
    return 0;
}

int cfb_patch_add(CfbPatchSet *set, const char *what, uint64_t offset, const void *original, const void *replacement,
                  size_t length, char *error, size_t error_size) {
    if (set->count >= CFB_PATCH_SET_MAX) return fail(error, error_size, what, "too many changes", offset);
    if (!length || length > CFB_PATCH_MAX_BYTES) return fail(error, error_size, what, "invalid change length", offset);
    CfbPatch *patch = &set->items[set->count++];
    memset(patch, 0, sizeof(*patch));
    patch->what = what;
    patch->offset = offset;
    patch->length = (uint8_t)length;
    memcpy(patch->original, original, length);
    memcpy(patch->replacement, replacement, length);
    return 1;
}

static int overlaps(const CfbPatch *a, const CfbPatch *b) {
    return a->offset < b->offset + b->length && b->offset < a->offset + a->length;
}

int cfb_patch_check(const uint8_t *image, uint64_t size, const CfbPatchSet *set, char *error, size_t error_size) {
    if (set->count > CFB_PATCH_SET_MAX) return fail(error, error_size, "patch set", "too many changes", 0);
    for (size_t i = 0; i < set->count; ++i) {
        const CfbPatch *patch = &set->items[i];
        if (!patch->length || patch->length > CFB_PATCH_MAX_BYTES)
            return fail(error, error_size, patch->what, "invalid change length", patch->offset);
        if (patch->offset > size || size - patch->offset < patch->length)
            return fail(error, error_size, patch->what, "outside the image", patch->offset);
        if (memcmp(image + patch->offset, patch->original, patch->length))
            return fail(error, error_size, patch->what, "unexpected original bytes", patch->offset);
        for (size_t j = 0; j < i; ++j)
            if (overlaps(patch, &set->items[j]))
                return fail(error, error_size, patch->what, "overlaps another change", patch->offset);
    }
    return 1;
}

int cfb_patch_apply(uint8_t *image, uint64_t size, const CfbPatchSet *set, char *error, size_t error_size) {
    if (!cfb_patch_check(image, size, set, error, error_size)) return 0;
    for (size_t i = 0; i < set->count; ++i)
        memcpy(image + set->items[i].offset, set->items[i].replacement, set->items[i].length);
    return 1;
}

int cfb_patch_merge(CfbPatchSet *into, const CfbPatchSet *from, char *error, size_t error_size) {
    if (into->count + from->count > CFB_PATCH_SET_MAX)
        return fail(error, error_size, "patch set", "too many changes", 0);
    for (size_t i = 0; i < from->count; ++i)
        for (size_t j = 0; j < into->count; ++j)
            if (overlaps(&from->items[i], &into->items[j]))
                return fail(error, error_size, from->items[i].what, "overlaps another change", from->items[i].offset);
    memcpy(into->items + into->count, from->items, from->count * sizeof(*from->items));
    into->count += from->count;
    return 1;
}

int cfb_patch_check_relocations(const CfbPatchSet *set, const uint64_t *targets, size_t count, char *error,
                                size_t error_size) {
    for (size_t i = 0; i < set->count; ++i) {
        const CfbPatch *patch = &set->items[i];
        for (size_t j = 0; j < count; ++j)
            if (targets[j] < patch->offset + patch->length && patch->offset < targets[j] + 8)
                return fail(error, error_size, patch->what, "is rewritten by a relocation", patch->offset);
    }
    return 1;
}

int cfb_pattern_at(const uint8_t *image, uint64_t size, uint64_t offset, const short *pattern, size_t count) {
    if (offset > size || size - offset < count) return 0;
    for (size_t i = 0; i < count; ++i)
        if (pattern[i] != CFB_ANY && image[offset + i] != (uint8_t)pattern[i]) return 0;
    return 1;
}

uint32_t cfb_pattern_count(const uint8_t *image, uint64_t size, const short *pattern, size_t count, uint32_t limit,
                           uint64_t *first) {
    uint32_t found = 0;
    if (!count || pattern[0] == CFB_ANY || count > size) return 0;
    for (uint64_t at = 0; at <= size - count && found < limit; ++at) {
        if (image[at] != (uint8_t)pattern[0] || !cfb_pattern_at(image, size, at, pattern, count)) continue;
        if (!found++ && first) *first = at;
    }
    return found;
}

uint64_t cfb_rel32_target(const uint8_t *image, uint64_t size, uint64_t instruction, uint64_t end) {
    if (end < 4 || instruction > size || size - instruction < end) return UINT64_MAX;
    int32_t displacement;
    memcpy(&displacement, image + instruction + end - 4, sizeof(displacement));
    const int64_t target = (int64_t)(instruction + end) + displacement;
    return target < 0 || (uint64_t)target >= size ? UINT64_MAX : (uint64_t)target;
}
