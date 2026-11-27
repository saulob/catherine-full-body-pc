/* What the loader accepts in a boot image (launcher/boot_image.cpp writes it), and its guest TCB load search. */
#ifndef CFB_BOOT_FORMAT_H
#define CFB_BOOT_FORMAT_H
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define CFB_BOOT_MAX_IMAGE (UINT64_C(512) << 20)
#define CFB_BOOT_MAX_SEGMENTS 64
#define CFB_BOOT_MAX_RELOCATIONS 1000000
#define CFB_BOOT_MAX_IMPORTS 100000
#define CFB_BOOT_MAX_MODULES 16

/* mov rax, gs:[0]: a guest TCB load once the boot image builder rewrote fs:[0]. */
static const unsigned char CFB_TCB_LOAD[9] = {0x65, 0x48, 0x8b, 0x04, 0x25, 0, 0, 0, 0};
enum { CFB_TCB_LOAD_DISPLACEMENT = 5 };

/* The next TCB load in [at, end), or NULL. */
static inline const unsigned char *cfb_next_tcb_load(const unsigned char *at, const unsigned char *end) {
    for (; end - at >= (ptrdiff_t)sizeof(CFB_TCB_LOAD); ++at)
        if (at[0] == 0x65 && !memcmp(at, CFB_TCB_LOAD, sizeof(CFB_TCB_LOAD))) return at;
    return NULL;
}

#endif
