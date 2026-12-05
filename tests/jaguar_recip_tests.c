/* Jaguar RSQRTPS/RCPPS results (src/jaguar_recip.c) on this processor: the correction rule, the host check, the plan
 * on a synthetic image of the sites, every patched window against the original instructions with the rule applied,
 * and the game's vector normalize with the pull direction of session 065. */
#include "jaguar_recip.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#endif

static int failures;
#define CHECK(condition) do { if (!(condition)) { printf("FAIL line %d: %s\n", __LINE__, #condition); ++failures; } } while (0)

enum { kImageBytes = 0x6cd000, kNormalize = 0x432fe0, kHalf = 0x6ccf90, kThree = 0x6ccfa0 };

/* CUSA14836 1.00 0x432fe0: out = in * rsqrt estimate refined twice (0.5 and 3.0 at 0x6ccf90 and 0x6ccfa0). */
static const uint8_t kNormalizeCode[103] = {
    0xc5, 0xf8, 0x10, 0x06, 0xc5, 0xf8, 0x10, 0x35, 0xb4, 0x9f, 0x29, 0x00, 0xc5, 0xf8, 0x59, 0xc8,
    0xc4, 0xe3, 0x79, 0x04, 0xd1, 0x00, 0xc4, 0xe3, 0x79, 0x04, 0xd9, 0x55, 0xc4, 0xe3, 0x79, 0x04,
    0xc9, 0xaa, 0xc5, 0xe8, 0x58, 0xd3, 0xc5, 0xf8, 0x10, 0x1d, 0x82, 0x9f, 0x29, 0x00, 0xc5, 0xf0,
    0x58, 0xca, 0xc5, 0xf8, 0x52, 0xd1, 0xc5, 0xe8, 0x59, 0xe9, 0xc5, 0xe8, 0x59, 0xe3, 0xc5, 0xe8,
    0x59, 0xd5, 0xc5, 0xc8, 0x5c, 0xd2, 0xc5, 0xd8, 0x59, 0xd2, 0xc5, 0xf0, 0x59, 0xca, 0xc5, 0xe8,
    0x59, 0xdb, 0xc5, 0xe8, 0x59, 0xc9, 0xc5, 0xc8, 0x5c, 0xc9, 0xc5, 0xe0, 0x59, 0xc9, 0xc5, 0xf8,
    0x59, 0xc1, 0xc5, 0xf8, 0x11, 0x07, 0xc3};

static uint8_t *executable(size_t size) {
#ifdef _WIN32
    return VirtualAlloc(NULL, size, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
#else
    void *p = mmap(NULL, size, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return p == MAP_FAILED ? NULL : p;
#endif
}

static void release(uint8_t *p, size_t size) {
#ifdef _WIN32
    (void)size;
    VirtualFree(p, 0, MEM_RELEASE);
#else
    munmap(p, size);
#endif
}

static void rule(void) {
    CHECK(cfb_recip_jaguar_xor(1, 0x3f800000) == 0x800);   /* 1.0: Intel 0x3f7ff000, Jaguar 0x3f7ff800 */
    CHECK(cfb_recip_jaguar_xor(1, 0x40800000) == 0x800);   /* 4.0: same parity and mantissa */
    CHECK(cfb_recip_jaguar_xor(1, 0x40000000) == 0x1f800); /* 2.0: the other parity */
    CHECK(cfb_recip_jaguar_xor(0, 0x40400000) == 0x800);   /* RCP 3.0 */
    CHECK(cfb_recip_jaguar_xor(0, 0xc0400000) == 0x800);   /* RCP ignores the sign */
    CHECK(cfb_recip_jaguar_xor(0, 0x3f800000) == 0);
    const uint32_t same_rsqrt[] = {0xbf800000, 0x80000000, 0x00000000, 0x00400000, 0x7f800000, 0x7fc00000, 0xffc00000};
    for (size_t i = 0; i < sizeof(same_rsqrt) / sizeof(same_rsqrt[0]); ++i) CHECK(cfb_recip_jaguar_xor(1, same_rsqrt[i]) == 0);
    const uint32_t same_rcp[] = {0x00000000, 0x00400000, 0x7e800000, 0x7f000000, 0x7f7fffff, 0x7f800000, 0xfe800000};
    for (size_t i = 0; i < sizeof(same_rcp) / sizeof(same_rcp[0]); ++i) CHECK(cfb_recip_jaguar_xor(0, same_rcp[i]) == 0);
}

static void host(void) {
    static const uint32_t intel_rsqrt[4] = {0x3f7ff000, 0x3f34f800, 0x3f13c800, 0x3fb4f800};
    static const uint32_t intel_rcp[4] = {0x3f7ff000, 0x3efff000, 0x3eaaa000, 0x3ffff000};
    uint32_t jaguar_rsqrt[4], jaguar_rcp[4], other[4];
    for (int i = 0; i < 4; ++i) {
        jaguar_rsqrt[i] = intel_rsqrt[i] ^ cfb_recip_jaguar_xor(1, cfb_recip_probe_inputs[i]);
        jaguar_rcp[i] = intel_rcp[i] ^ cfb_recip_jaguar_xor(0, cfb_recip_probe_inputs[i]);
        other[i] = intel_rsqrt[i] + 1;
    }
    CHECK(cfb_recip_classify(intel_rsqrt, intel_rcp) == CFB_RECIP_HOST_INTEL);
    CHECK(cfb_recip_classify(jaguar_rsqrt, jaguar_rcp) == CFB_RECIP_HOST_JAGUAR);
    CHECK(cfb_recip_classify(other, intel_rcp) == CFB_RECIP_HOST_UNKNOWN);
    CHECK(cfb_recip_classify(intel_rsqrt, jaguar_rcp) == CFB_RECIP_HOST_UNKNOWN);
    uint32_t rsqrt[4], rcp[4];
    const CfbRecipHost kind = cfb_recip_host(rsqrt, rcp);
    CHECK(kind == cfb_recip_classify(rsqrt, rcp));
    printf("host estimates: %s (RSQRTPS 1.0 -> 0x%08x, RCPPS 1.0 -> 0x%08x)\n",
           kind == CFB_RECIP_HOST_INTEL ? "Intel" : kind == CFB_RECIP_HOST_JAGUAR ? "Jaguar" : "unknown", rsqrt[0], rcp[0]);
}

/* A run of guest code with every xmm register and rax, rcx, rdx given; the flags start from cmp r11, r11. */
typedef struct {
    uint8_t xmm[16][16];
    uint64_t rax, rcx, rdx, flags, rsp_in, rsp_out;
} State;
typedef CFB_GUEST_ABI void (*Harness)(State *);

static uint8_t *put(uint8_t *p, const void *bytes, size_t count) {
    memcpy(p, bytes, count);
    return p + count;
}

static uint8_t *put_far_jump(uint8_t *p, uint64_t target) {
    static const uint8_t jump[6] = {0xff, 0x25, 0, 0, 0, 0};
    return put(put(p, jump, 6), &target, 8);
}

/* vmovups xmm, [r11+16*xmm] (disp32) or the store */
static uint8_t *put_state_xmm(uint8_t *p, int load, unsigned xmm) {
    const uint8_t bytes[9] = {0xc4, (uint8_t)(xmm < 8 ? 0xc1 : 0x41), 0x78, (uint8_t)(load ? 0x10 : 0x11),
                              (uint8_t)(0x83 | (xmm & 7) << 3), (uint8_t)(16 * xmm), 0, 0, 0};
    return put(p, bytes, sizeof(bytes));
}

static uint8_t *put_prologue(uint8_t *p) {
    static const uint8_t state[3] = {0x49, 0x89, 0xfb}; /* mov r11, rdi */
    static const uint8_t gpr[] = {0x49, 0x8b, 0x83, 0x00, 0x01, 0, 0, 0x49, 0x8b, 0x8b, 0x08, 0x01, 0, 0,
                                  0x49, 0x8b, 0x93, 0x10, 0x01, 0, 0, 0x49, 0x89, 0xa3, 0x20, 0x01, 0, 0,
                                  0x4d, 0x39, 0xdb};
    p = put(p, state, sizeof(state));
    for (unsigned i = 0; i < 16; ++i) p = put_state_xmm(p, 1, i);
    return put(p, gpr, sizeof(gpr));
}

static uint8_t *put_epilogue(uint8_t *p) {
    static const uint8_t gpr[] = {0x49, 0x89, 0x83, 0x00, 0x01, 0, 0, 0x49, 0x89, 0x8b, 0x08, 0x01, 0, 0,
                                  0x49, 0x89, 0x93, 0x10, 0x01, 0, 0, 0x49, 0x89, 0xa3, 0x28, 0x01, 0, 0,
                                  0x9c, 0x58, 0x49, 0x89, 0x83, 0x18, 0x01, 0, 0, 0xc3};
    for (unsigned i = 0; i < 16; ++i) p = put_state_xmm(p, 0, i);
    return put(p, gpr, sizeof(gpr));
}

static void run_code(uint8_t *scratch, const uint8_t *code, size_t length, State *state) {
    uint8_t *p = put_prologue(scratch);
    p = put(p, code, length);
    put_epilogue(p);
    ((Harness)(uintptr_t)scratch)(state);
}

static uint32_t next_random(uint32_t *seed) {
    *seed = *seed * 1664525u + 1013904223u;
    return *seed;
}

static void random_state(State *state, uint32_t *seed) {
    static const uint32_t exact[] = {0x3f800000, 0x40800000, 0x3e800000, 0x40400000};
    memset(state, 0, sizeof(*state));
    for (int r = 0; r < 16; ++r)
        for (int lane = 0; lane < 4; ++lane) {
            const uint32_t bits = r < 4 && lane == r ? exact[r]
                                  : (((next_random(seed) % 40u) + 107u) << 23) | (next_random(seed) & 0x7fffff);
            memcpy(state->xmm[r] + 4 * lane, &bits, 4);
        }
    state->rax = 0x1111222233334444ull;
    state->rcx = 0x5555666677778888ull;
    state->rdx = 0x99990000aaaabbbbull;
}

/* Every patched window against the original instructions run in three parts, with the rule applied between them. */
static void windows(uint8_t *image, const CfbRecipSite *sites, uint8_t *scratch) {
    uint32_t seed = 0x065u;
    for (size_t i = 0; i < CFB_RECIP_SITE_COUNT; ++i) {
        const CfbRecipSite *s = &sites[i];
        for (int round = 0; round < 8; ++round) {
            State start, expected, patched;
            random_state(&start, &seed);
            expected = start;
            run_code(scratch, s->bytes, s->site, &expected);
            State before_site = expected;
            run_code(scratch, s->bytes + s->site, s->site_length, &expected);
            for (int lane = 0; lane < 4; ++lane) {
                uint32_t source, estimate;
                memcpy(&source, before_site.xmm[s->src] + 4 * lane, 4);
                memcpy(&estimate, expected.xmm[s->dst] + 4 * lane, 4);
                estimate ^= cfb_recip_jaguar_xor(s->rsqrt, source);
                memcpy(expected.xmm[s->dst] + 4 * lane, &estimate, 4);
            }
            const size_t post = s->site + s->site_length;
            run_code(scratch, s->bytes + post, s->length - post, &expected);

            uint8_t *end = image + s->window + s->length, saved[14];
            memcpy(saved, end, sizeof(saved));
            put_far_jump(put_prologue(scratch), (uint64_t)(uintptr_t)(image + s->window));
            uint8_t *epilogue = scratch + 2048;
            put_epilogue(epilogue);
            put_far_jump(end, (uint64_t)(uintptr_t)epilogue);
            patched = start;
            ((Harness)(uintptr_t)scratch)(&patched);
            memcpy(end, saved, sizeof(saved));

            const int same = !memcmp(patched.xmm, expected.xmm, sizeof(patched.xmm)) && patched.rax == start.rax &&
                             patched.rcx == start.rcx && patched.rdx == start.rdx && patched.flags == expected.flags &&
                             patched.rsp_out == patched.rsp_in;
            CHECK(same);
            if (!same) {
                printf("  window 0x%x round %d differs\n", s->window, round);
                break;
            }
        }
    }
}

static void normalize(const uint8_t *image, const float in[4], uint8_t out[12]) {
    float buffer[4];
    memcpy(buffer, in, sizeof(buffer));
    ((CFB_GUEST_ABI void (*)(float *, const float *))(uintptr_t)(image + kNormalize))(buffer, buffer);
    memcpy(out, buffer, 12);
}

static void plan_and_normalize(void) {
    const CfbRecipSite *sites = cfb_recip_sites("CUSA14836-1.00");
    CHECK(sites != NULL && cfb_recip_sites("CUSA99999-1.00") == NULL && cfb_recip_sites(NULL) == NULL);
    if (!sites) return;
    uint8_t *image = executable(kImageBytes), *thunks = executable(CFB_RECIP_THUNK_BYTES), *scratch = executable(4096);
    uint8_t *tables = malloc(2 * (size_t)CFB_RECIP_TABLE_ENTRIES);
    CHECK(image && thunks && scratch && tables);
    if (!image || !thunks || !scratch || !tables) return;
    memset(image, 0xcc, kImageBytes);
    memcpy(image + kNormalize, kNormalizeCode, sizeof(kNormalizeCode));
    const float half = 0.5f, three = 3.0f;
    for (int lane = 0; lane < 4; ++lane) {
        memcpy(image + kHalf + 4 * lane, &half, 4);
        memcpy(image + kThree + 4 * lane, &three, 4);
    }
    size_t relays = 0;
    for (size_t i = 0; i < CFB_RECIP_SITE_COUNT; ++i) {
        CHECK(!memcmp(image + sites[i].window, sites[i].bytes, sites[i].length) || sites[i].window < kNormalize ||
              sites[i].window >= kNormalize + sizeof(kNormalizeCode));
        memcpy(image + sites[i].window, sites[i].bytes, sites[i].length);
        if (sites[i].relay) {
            memset(image + sites[i].relay, 0x90, 15);
            ++relays;
        }
    }
    CHECK(relays == 2);
    cfb_recip_expand(tables, tables + CFB_RECIP_TABLE_ENTRIES);
    for (uint32_t index = 0; index < CFB_RECIP_TABLE_ENTRIES; index += 7) {
        CHECK((tables[index] == 0) == (cfb_recip_jaguar_xor(1, index << 11) == 0));
        CHECK((tables[CFB_RECIP_TABLE_ENTRIES + index] == 0) == (cfb_recip_jaguar_xor(0, index << 11) == 0));
    }
    const uint64_t at = (uint64_t)(uintptr_t)image, thunk_at = (uint64_t)(uintptr_t)thunks;
    const uint64_t rsqrt_at = (uint64_t)(uintptr_t)tables, rcp_at = rsqrt_at + CFB_RECIP_TABLE_ENTRIES;
    char error[256] = "";
    CfbPatchSet set = {0};

    /* Any differing instruction or relay padding refuses every site; nothing is added. */
    const uint32_t refused_at[2] = {sites[6].window + sites[6].site + 3, sites[30].relay + 2};
    for (int k = 0; k < 2; ++k) {
        image[refused_at[k]] ^= 0x01;
        CHECK(!cfb_recip_plan(image, kImageBytes, sites, at, thunks, thunk_at, rsqrt_at, rcp_at, &set, error,
                              sizeof(error)) && set.count == 0 && strstr(error, "Jaguar reciprocal estimates:"));
        image[refused_at[k]] ^= 0x01;
    }
    CHECK(!cfb_recip_plan(image, kImageBytes, NULL, at, thunks, thunk_at, rsqrt_at, rcp_at, &set, error, sizeof(error)) &&
          set.count == 0);
    CHECK(!cfb_recip_plan(image, 0x433000, sites, at, thunks, thunk_at, rsqrt_at, rcp_at, &set, error, sizeof(error)) &&
          set.count == 0);

    CHECK(cfb_recip_plan(image, kImageBytes, sites, at, thunks, thunk_at, rsqrt_at, rcp_at, &set, error, sizeof(error)));
    CHECK(set.count == CFB_RECIP_SITE_COUNT + relays);
    for (size_t i = 0; i < set.count; ++i) {
        const CfbPatch *change = &set.items[i];
        CHECK(!strcmp(change->what, "Jaguar reciprocal estimates"));
        CHECK((change->replacement[0] == 0xff && change->replacement[1] == 0x25) ||
              (change->replacement[0] == 0xe9 && change->length <= 8));
    }

    /* Session 065, episodes 2-4 and 1: the pull direction (-1, 0, 0) and (0, 0, -1) at actor +0x160. */
    static const float pulls[2][4] = {{-1.0f, 0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, -1.0f, 0.0f}};
    static const uint8_t captured[2][12] = {{0xff, 0xff, 0x7f, 0xbf, 0, 0, 0, 0, 0, 0, 0, 0},
                                            {0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff, 0x7f, 0xbf}};
    static const uint8_t unit[2][12] = {{0x00, 0x00, 0x80, 0xbf, 0, 0, 0, 0, 0, 0, 0, 0},
                                        {0, 0, 0, 0, 0, 0, 0, 0, 0x00, 0x00, 0x80, 0xbf}};
    const CfbRecipHost kind = cfb_recip_host(NULL, NULL);
    uint8_t before[2][12], after[2][12];
    for (int k = 0; k < 2; ++k) normalize(image, pulls[k], before[k]);
    CHECK(cfb_patch_apply(image, kImageBytes, &set, error, sizeof(error)));
    for (int k = 0; k < 2; ++k) normalize(image, pulls[k], after[k]);
    for (int k = 0; k < 2; ++k) {
        CHECK(!memcmp(after[k], unit[k], 12));
        if (kind == CFB_RECIP_HOST_INTEL) CHECK(!memcmp(before[k], captured[k], 12));
        if (kind == CFB_RECIP_HOST_JAGUAR) CHECK(!memcmp(before[k], unit[k], 12));
    }
    /* The pull end adds the truncated negated direction to the target: one cell with the Jaguar result. */
    float x_before, x_after;
    memcpy(&x_before, before[0], 4);
    memcpy(&x_after, after[0], 4);
    CHECK((int)(x_after * -1.0f) == 1);
    if (kind == CFB_RECIP_HOST_INTEL) CHECK((int)(x_before * -1.0f) == 0);

    windows(image, sites, scratch);
    free(tables);
    release(scratch, 4096);
    release(thunks, CFB_RECIP_THUNK_BYTES);
    release(image, kImageBytes);
}

/* The loader plans after the render resolution (whose fallback empties the set), checks relocations, merges, and
 * leaves the thunks read-only; Jaguar and unknown processors keep the game's own instructions. */
static void wiring(void) {
    FILE *file = fopen(CFB_SOURCE_DIR "/src/loader.c", "rb");
    CHECK(file != NULL);
    if (!file) return;
    static char text[1 << 20];
    const size_t length = fread(text, 1, sizeof(text) - 1, file);
    fclose(file);
    text[length] = 0;
    const char *order[] = {"static void plan_jaguar_recip(", "cfb_recip_host(rsqrt,rcp)",
                           "if (host==CFB_RECIP_HOST_JAGUAR) {", "return;", "if (host==CFB_RECIP_HOST_UNKNOWN) {",
                           "return;", "cfb_recip_expand(tables,", "cfb_recip_plan(image,size,sites,(uint64_t)(uintptr_t)image,",
                           "cfb_patch_check_relocations(&set,targets,", "cfb_patch_merge(patches,&set,",
                           "protect(thunks,CFB_RECIP_THUNK_BYTES,1|4);", "static const CfbResolution *plan_game_patches(",
                           "runtime_memory_set_direct_extra(growth)", "patches->count=0;",
                           "plan_jaguar_recip(image,size,build,targets,nr,patches);", "cfb_skip_intro(settings_file)"};
    const char *at = text;
    for (size_t i = 0; i < sizeof(order) / sizeof(order[0]); ++i) {
        const char *found = strstr(at, order[i]);
        CHECK(found != NULL);
        if (!found) {
            printf("  loader: missing or out of order: %s\n", order[i]);
            return;
        }
        at = found + strlen(order[i]);
    }
}

int main(void) {
    rule();
    host();
    plan_and_normalize();
    wiring();
    if (failures) return 1;
    puts("jaguar reciprocal tests passed");
    return 0;
}
