#include "engine_probe.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define ANY CFB_ANY
#define COUNT(a) (sizeof(a) / sizeof(*(a)))

static const CfbEngineSites kSites[] = {
    {"CUSA14836-1.00", 0xd45740, 0xba3e90, 0xba3c70, 0x43167d, 0x432a7c, 0x40cdb2, 0x41596a, 0x401ea8, 0x402312,
     0x3bed10, 0x3bed70, 0x40fe77, 0x3a9cc8},
};

enum {
    kFlags = 0x0, kTotalTime = 0x4, kFrameTime = 0x8, kFrameCount = 0xc, kFrameRate = 0x2c, kFrameHeap = 0x48,
    kBuffer = 0x154,
    kDisplayBuffer = 0xd0, kContexts = 0xe8, kFiberHead = 0x6e8,
    kContextStride = 0xcbd8, kContextLabel = 0xcbc8, kContextSubmitted = 0xcbd0,
    kHeapCursor = 0x10, kHeapStart = 0x18, kHeapEnd = 0x20,
    kQueueState = 0x40, kQueueRing = 0x48, kQueueCapacity = 0x50, kQueueRead = 0x54, kQueueWrite = 0x58, kJobSize = 0x40,
    kFiberFlags = 0x100, kFiberEntry = 0x108, kFiberNext = 0x128,
};

const CfbEngineSites *cfb_engine_sites(const char *build) {
    for (size_t i = 0; build && i < COUNT(kSites); ++i)
        if (!strcmp(build, kSites[i].build)) return &kSites[i];
    return NULL;
}

/* lea rcx, graphics; test rdi, rdi; cmove rdi, [rcx+0x6e8]: the yield wraps to the head of the fiber list */
static const short kFiberYieldHead[] = {0x48, 0x8d, 0x0d, ANY, ANY, ANY, ANY, 0x48, 0x85, 0xff,
                                        0x48, 0x0f, 0x44, 0xb9, 0xe8, 0x06, 0x00, 0x00};
/* lea rcx, graphics; cmp [rcx+0x6f0], rax; jne; call yield: on the thread that runs the fibers, a wait yields first */
static const short kFiberThread[] = {0x48, 0x8d, 0x0d, ANY,  ANY,  ANY,  ANY,  0x48, 0x39, 0x81,
                                     0xf0, 0x06, 0x00, 0x00, 0x75, 0x05, 0xe8, ANY,  ANY,  ANY,  ANY};
/* lea rbx, graphics; movsxd rcx, edi; lea rsi, ...; imul rdi, rcx, 0xcbd8; ...; add rdi, [rbx+0xe8] */
static const short kContextSelect[] = {0x48, 0x8d, 0x1d, ANY,  ANY,  ANY,  ANY,  0x48, 0x63, 0xcf, 0x48, 0x8d, 0x35,
                                       ANY,  ANY,  ANY,  ANY,  0x48, 0x69, 0xf9, 0xd8, 0xcb, 0x00, 0x00, 0x49, 0x8b,
                                       0x06, 0x48, 0x89, 0x45, 0xe8, 0x48, 0x03, 0xbb, 0xe8, 0x00, 0x00, 0x00};
/* mov rax, [rbx+0xcbc8]; mov eax, [rax]; cmp eax, 0xdeadbeef; jne; ret: the flip waits until the GPU finished the
 * context */
static const short kLabelWait[] = {0x48, 0x8b, 0x83, 0xc8, 0xcb, 0x00, 0x00, 0x8b, 0x00, 0x3d, 0xef, 0xbe,
                                   0xad, 0xde, 0x75, 0xe6, 0x48, 0x83, 0xc4, 0x08, 0x5b, 0x5d, 0xc3};
/* lea rcx, job queues; xor esi, esi; xor r12d, r12d; ...; mov eax, edi; mov rbx, [rcx+rax*8] */
static const short kJobPost[] = {0x48, 0x8d, 0x0d, ANY,  ANY,  ANY,  ANY,  0x31, 0xf6, 0x45, 0x31, 0xe4, 0x49,
                                 0x8b, 0x07, 0x48, 0x89, 0x45, 0xd0, 0x89, 0xf8, 0x48, 0x8b, 0x1c, 0xc1};
/* movsxd r15, [rbx+0x54]; mov edx, 0x40; ...; shl rsi, 6; add rsi, [rbx+0x48]; call; lea eax, [r15+1]; cmp eax, [rbx+0x50] */
static const short kJobTake[] = {0x4c, 0x63, 0x7b, 0x54, 0xba, 0x40, 0x00, 0x00, 0x00, 0x4c, 0x89, 0xef, 0x4c, 0x89,
                                 0xfe, 0x48, 0xc1, 0xe6, 0x06, 0x48, 0x03, 0x73, 0x48, 0xe8, ANY,  ANY,  ANY,  ANY,
                                 0x41, 0x8d, 0x47, 0x01, 0x3b, 0x43, 0x50};
/* add esi, 15; add rdi, 0x10; and esi, -16; movsxd rsi, esi; jmp (lock xadd [rdi], rsi) */
static const short kHeapAlloc[] = {0x83, 0xc6, 0x0f, 0x48, 0x83, 0xc7, 0x10, 0x83, 0xe6, 0xf0, 0x48, 0x63, 0xf6, 0xe9};
/* the buffer's base becomes the cursor and the start, the end is base + [rdi+0x28] */
static const short kHeapReset[] = {0x48, 0x63, 0xc6, 0x48, 0x8b, 0x04, 0xc7, 0x48, 0x89, 0x47, 0x10, 0x48, 0x89,
                                   0x47, 0x18, 0x48, 0x63, 0x4f, 0x28, 0x48, 0x01, 0xc1, 0x48, 0x89, 0x4f, 0x20, 0xc3};
/* lea r14, framework; mov esi, 0x40; mov rdi, [r14+0x48]; call heap_alloc */
static const short kHeapUser[] = {0x4c, 0x8d, 0x35, ANY, ANY, ANY, ANY, 0xbe, 0x40, 0x00, 0x00,
                                  0x00, 0x49, 0x8b, 0x7e, 0x48, 0xe8, ANY, ANY,  ANY,  ANY};
/* render: mov eax, [r12+0x154]; ...; andn edi, eax, ebx; mov [r12+0x154], edi; call flip */
static const short kRenderToggle[] = {0x41, 0x8b, 0x84, 0x24, 0x54, 0x01, 0x00, 0x00, 0xbb, 0x01, 0x00, 0x00, 0x00,
                                      0xc4, 0xe2, 0x78, 0xf2, 0xfb, 0xe8, ANY,  ANY,  ANY,  ANY,  0x48, 0x8d, 0x75,
                                      0x90, 0xbf, 0x02, 0x00, 0x00, 0x00, 0xe8, ANY,  ANY,  ANY,  ANY,  0x41, 0x8b,
                                      0x84, 0x24, 0x54, 0x01, 0x00, 0x00, 0xc4, 0xe2, 0x78, 0xf2, 0xfb, 0x41, 0x89,
                                      0xbc, 0x24, 0x54, 0x01, 0x00, 0x00, 0xe8};

static const CfbLocator kLocators[] = {
    {"engine probe: fiber list", kFiberYieldHead, COUNT(kFiberYieldHead)},
    {"engine probe: fiber thread", kFiberThread, COUNT(kFiberThread)},
    {"engine probe: GPU contexts", kContextSelect, COUNT(kContextSelect)},
    {"engine probe: GPU completion label", kLabelWait, COUNT(kLabelWait)},
    {"engine probe: job queues", kJobPost, COUNT(kJobPost)},
    {"engine probe: job queue read", kJobTake, COUNT(kJobTake)},
    {"engine probe: frame heap allocation", kHeapAlloc, COUNT(kHeapAlloc)},
    {"engine probe: frame heap reset", kHeapReset, COUNT(kHeapReset)},
    {"engine probe: frame heap owner", kHeapUser, COUNT(kHeapUser)},
    {"engine probe: render buffer toggle", kRenderToggle, COUNT(kRenderToggle)},
};

const CfbLocator *cfb_engine_locators(size_t *count) {
    *count = COUNT(kLocators);
    return kLocators;
}

static int fail(char *error, size_t size, const char *what) {
    if (error && size) snprintf(error, size, "%s", what);
    return 0;
}

static int unique_at(const uint8_t *image, uint64_t size, uint64_t start, const CfbLocator *locator) {
    uint64_t first = 0;
    return cfb_pattern_at(image, size, start, locator->pattern, locator->count) &&
           cfb_pattern_count(image, size, locator->pattern, locator->count, 2, &first) == 1 && first == start;
}

int cfb_engine_check(const uint8_t *image, uint64_t size, const CfbEngineSites *sites, char *error, size_t error_size) {
    if (!sites) return fail(error, error_size, "not a supported game build");
    const uint32_t at[] = {sites->fiber_yield_head, sites->fiber_thread_check, sites->context_select, sites->label_wait,
                           sites->job_post,         sites->job_take,           sites->heap_alloc,     sites->heap_reset,
                           sites->heap_user,        sites->render_toggle};
    for (size_t i = 0; i < COUNT(kLocators); ++i)
        if (!unique_at(image, size, at[i], &kLocators[i])) return fail(error, error_size, kLocators[i].name);
    if (cfb_rel32_target(image, size, sites->fiber_yield_head, 7) != sites->graphics ||
        cfb_rel32_target(image, size, sites->fiber_thread_check, 7) != sites->graphics ||
        cfb_rel32_target(image, size, sites->context_select, 7) != sites->graphics)
        return fail(error, error_size, "engine probe: the graphics state differs");
    if (cfb_rel32_target(image, size, sites->job_post, 7) != sites->job_queues)
        return fail(error, error_size, "engine probe: the job queue table differs");
    if (cfb_rel32_target(image, size, sites->heap_user, 7) != sites->framework ||
        cfb_rel32_target(image, size, (uint64_t)sites->heap_user + 16, 5) != sites->heap_alloc)
        return fail(error, error_size, "engine probe: the frame heap differs");
    return 1;
}

typedef struct {
    CfbEngineRead read;
    void *context;
} Reader;

static int get(const Reader *r, uint64_t address, void *out, size_t size) {
    return address && r->read(address, out, size, r->context);
}

static uint64_t pointer_at(const Reader *r, uint64_t address, int *ok) {
    uint64_t value = 0;
    *ok = get(r, address, &value, sizeof(value));
    return *ok ? value : 0;
}

uint32_t cfb_engine_frame_count(uint64_t base, const CfbEngineSites *sites, CfbEngineRead read, void *context, int *ok) {
    uint32_t value = 0;
    const Reader r = {read, context};
    *ok = sites && base && get(&r, base + sites->framework + kFrameCount, &value, sizeof(value));
    return *ok ? value : 0;
}

static void snapshot_contexts(const Reader *r, uint64_t graphics, CfbEngineSnapshot *out);

int cfb_engine_tick(uint64_t base, const CfbEngineSites *sites, CfbEngineRead read, void *context, CfbEngineTick *out) {
    memset(out, 0, sizeof(*out));
    if (!sites || !base || !read) return 0;
    const Reader r = {read, context};
    const uint64_t framework = base + sites->framework;
    if (!get(&r, framework + kFlags, &out->flags, 4) || !get(&r, framework + kFrameCount, &out->frame_count, 4) ||
        !get(&r, framework + kBuffer, &out->buffer, 4))
        return 0;
    CfbEngineSnapshot contexts;
    memset(&contexts, 0, sizeof(contexts));
    snapshot_contexts(&r, base + sites->graphics, &contexts);
    out->labels_valid = contexts.contexts[0].valid && contexts.contexts[1].valid;
    out->labels[0] = contexts.contexts[0].label;
    out->labels[1] = contexts.contexts[1].label;
    out->label_addresses[0] = contexts.contexts[0].label_address;
    out->label_addresses[1] = contexts.contexts[1].label_address;
    return 1;
}

static void snapshot_frame_heap(const Reader *r, uint64_t framework, CfbEngineSnapshot *out) {
    int ok = 0;
    const uint64_t heap = pointer_at(r, framework + kFrameHeap, &ok);
    uint64_t cursor = 0, start = 0, end = 0;
    if (ok && get(r, heap + kHeapCursor, &cursor, 8) && get(r, heap + kHeapStart, &start, 8) &&
        get(r, heap + kHeapEnd, &end, 8) && start <= end) {
        out->heap_valid = 1;
        out->heap_used = cursor >= start ? cursor - start : 0;
        out->heap_size = end - start;
    }
}

static void snapshot_contexts(const Reader *r, uint64_t graphics, CfbEngineSnapshot *out) {
    int ok = 0;
    const uint64_t contexts = pointer_at(r, graphics + kContexts, &ok);
    for (int i = 0; ok && i < 2; ++i) {
        const uint64_t context = contexts + (uint64_t)i * kContextStride;
        int label_ok = 0;
        const uint64_t label = pointer_at(r, context + kContextLabel, &label_ok);
        if (label_ok && get(r, label, &out->contexts[i].label, 4) &&
            get(r, context + kContextSubmitted, &out->contexts[i].submitted, 1)) {
            out->contexts[i].valid = 1;
            out->contexts[i].label_address = label;
        }
    }
}

static void snapshot_queues(const Reader *r, uint64_t table, CfbEngineSnapshot *out) {
    for (int q = 0; q < CFB_ENGINE_JOB_QUEUES; ++q) {
        int ok = 0;
        const uint64_t queue = pointer_at(r, table + (uint64_t)q * 8, &ok);
        CfbEngineQueue *s = &out->queues[q];
        if (!ok || !get(r, queue + kQueueState, &s->state, 4) || !get(r, queue + kQueueCapacity, &s->capacity, 4) ||
            !get(r, queue + kQueueRead, &s->read, 4) || !get(r, queue + kQueueWrite, &s->write, 4))
            continue;
        s->valid = 1;
        if (s->capacity > 0 && s->read >= 0 && s->read < s->capacity) {
            const int32_t last = (s->read + s->capacity - 1) % s->capacity;
            const uint64_t ring = pointer_at(r, queue + kQueueRing, &ok);
            if (ok) get(r, ring + (uint64_t)last * kJobSize, &s->last_job, 8);
        }
    }
}

static void snapshot_fibers(const Reader *r, uint64_t graphics, CfbEngineSnapshot *out) {
    int ok = 0;
    uint64_t fiber = pointer_at(r, graphics + kFiberHead, &ok);
    while (ok && fiber && out->fibers < CFB_ENGINE_FIBERS) {
        CfbEngineFiber *f = &out->fiber[out->fibers];
        if (!get(r, fiber + kFiberFlags, &f->flags, 4) || !get(r, fiber + kFiberEntry, &f->entry, 8)) break;
        f->address = fiber;
        ++out->fibers;
        fiber = pointer_at(r, fiber + kFiberNext, &ok);
    }
    out->fibers_truncated = ok && fiber && out->fibers == CFB_ENGINE_FIBERS;
}

void cfb_engine_snapshot(uint64_t base, const CfbEngineSites *sites, CfbEngineRead read, void *context,
                         CfbEngineSnapshot *out) {
    memset(out, 0, sizeof(*out));
    out->display_buffer = -1;
    if (!sites || !base || !read) return;
    const Reader r = {read, context};
    const uint64_t framework = base + sites->framework, graphics = base + sites->graphics;
    if (!get(&r, framework + kFlags, &out->flags, 4) || !get(&r, framework + kFrameCount, &out->frame_count, 4) ||
        !get(&r, framework + kTotalTime, &out->total_time, 4) || !get(&r, framework + kFrameTime, &out->frame_time, 4) ||
        !get(&r, framework + kFrameRate, &out->frame_rate, 4) || !get(&r, framework + kBuffer, &out->buffer, 4))
        return;
    out->valid = 1;
    int16_t display = -1;
    if (get(&r, graphics + kDisplayBuffer, &display, 2)) out->display_buffer = display;
    snapshot_frame_heap(&r, framework, out);
    snapshot_contexts(&r, graphics, out);
    snapshot_queues(&r, base + sites->job_queues, out);
    snapshot_fibers(&r, graphics, out);
}

__attribute__((format(printf, 4, 5))) static size_t append(char *out, size_t size, size_t at, const char *format, ...) {
    if (at >= size) return at;
    va_list args;
    va_start(args, format);
    const int n = vsnprintf(out + at, size - at, format, args);
    va_end(args);
    return n < 0 ? at : at + (size_t)n < size ? at + (size_t)n : size - 1;
}

static void where(uint64_t address, uint64_t base, uint64_t image_size, char *out, size_t size) {
    if (address >= base && address - base < image_size)
        snprintf(out, size, "guest offset 0x%llx", (unsigned long long)(address - base));
    else
        snprintf(out, size, "0x%llx", (unsigned long long)address);
}

static const char *label_state(uint32_t label) {
    return label == CFB_ENGINE_GPU_DONE ? "done" : label == 0xffffffffu ? "pending" : "other";
}

static const char *kQueueNames[CFB_ENGINE_JOB_QUEUES] = {"resource", "update", "render"};

size_t cfb_engine_format(const CfbEngineSnapshot *s, uint64_t base, uint64_t image_size, char *out, size_t size) {
    if (!size) return 0;
    out[0] = 0;
    size_t at = 0;
    if (!s->valid) return append(out, size, at, "Engine: state not readable\n");
    /* Flags: 0x2 running, 0x4 and 0x8 paused (no task manager), 0x10 inside the per-frame fiber yield. */
    at = append(out, size, at,
                "Engine: frame count %u, flags 0x%x (%s%s%s), total time %.3f s, frame time %.2f ms, frame rate %u, "
                "render buffer %u, display buffer %d\n",
                s->frame_count, s->flags, s->flags & 0x2 ? "running" : "stopping", s->flags & 0xc ? ", paused" : "",
                s->flags & 0x10 ? ", in the fiber yield" : "", (double)s->total_time, (double)s->frame_time * 1000.0,
                s->frame_rate, s->buffer, s->display_buffer);
    if (s->heap_valid)
        at = append(out, size, at, "Engine: frame heap %llu of %llu bytes used\n", (unsigned long long)s->heap_used,
                     (unsigned long long)s->heap_size);
    for (int i = 0; i < 2; ++i)
        if (s->contexts[i].valid)
            at = append(out, size, at, "Engine: GPU context %d label 0x%08x (%s), submitted %u\n", i, s->contexts[i].label,
                         label_state(s->contexts[i].label), s->contexts[i].submitted);
    for (int q = 0; q < CFB_ENGINE_JOB_QUEUES; ++q) {
        if (!s->queues[q].valid) continue;
        char job[48] = "none";
        if (s->queues[q].last_job) where(s->queues[q].last_job, base, image_size, job, sizeof(job));
        const int32_t cap = s->queues[q].capacity > 0 ? s->queues[q].capacity : 1;
        const int32_t pending = ((s->queues[q].write - s->queues[q].read) % cap + cap) % cap;
        at = append(out, size, at, "Engine: %s jobs: read %d, write %d of %d (%d waiting), state %d, last taken %s\n",
                     kQueueNames[q], s->queues[q].read, s->queues[q].write, s->queues[q].capacity, pending,
                     s->queues[q].state, job);
    }
    at = append(out, size, at, "Engine: %u fibers%s\n", s->fibers, s->fibers_truncated ? " (list cut)" : "");
    for (unsigned i = 0; i < s->fibers; ++i) {
        char entry[48];
        where(s->fiber[i].entry, base, image_size, entry, sizeof(entry));
        at = append(out, size, at, "Engine: fiber %u at 0x%llx, entry %s, flags 0x%x%s\n", i,
                     (unsigned long long)s->fiber[i].address, entry, s->fiber[i].flags,
                     s->fiber[i].flags & 0x2 ? " (finished)" : s->fiber[i].flags & 0x1 ? " (ending)" : "");
    }
    return at;
}
