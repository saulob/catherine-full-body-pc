/* libSceZlib: asynchronous inflate of zlib streams on one worker thread, as shadPS4's
 * core/libraries/zlib/zlib.cpp does. */
#include "runtime.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <zlib.h>

#define ZLIB_NOT_FOUND ((int32_t)0x81120002)
#define ZLIB_INVALID ((int32_t)0x81120016)
#define ZLIB_NOSPACE ((int32_t)0x8112001C)
#define ZLIB_TIMEDOUT ((int32_t)0x81120027)
#define ZLIB_NOT_INITIALIZED ((int32_t)0x81120032)
#define ZLIB_ALREADY_INITIALIZED ((int32_t)0x81120033)
#define ZLIB_FATAL ((int32_t)0x811200FF)

typedef struct Request {
    uint64_t id;
    const void *src;
    uint32_t src_length;
    void *dst;
    uint32_t dst_length, length;
    int32_t status;
    int done, collected;
    struct Request *next;
} Request;

static pthread_mutex_t lock=PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t queued=PTHREAD_COND_INITIALIZER, finished=PTHREAD_COND_INITIALIZER;
static pthread_t worker;
static int running, stopping;
static Request *requests; /* newest first */
static uint64_t next_id, inflates;

static Request *find(uint64_t id) {
    for (Request *r=requests;r;r=r->next) if (r->id==id) return r;
    return NULL;
}
static void forget(Request *r) {
    for (Request **at=&requests;*at;at=&(*at)->next)
        if (*at==r) { *at=r->next; free(r); return; }
}
static Request *oldest(int done, int collected) {
    Request *found=NULL;
    for (Request *r=requests;r;r=r->next) if (r->done==done && r->collected==collected) found=r;
    return found;
}
static void *inflate_worker(void *unused) {
    (void)unused;
    pthread_mutex_lock(&lock);
    for (;;) {
        Request *r;
        while (!stopping && !(r=oldest(0,0))) pthread_cond_wait(&queued,&lock);
        if (stopping) break;
        pthread_mutex_unlock(&lock);
        uLongf length=r->dst_length;
        const int result=uncompress(r->dst,&length,r->src,r->src_length);
        pthread_mutex_lock(&lock);
        r->length=(uint32_t)length;
        r->status=result==Z_OK ? 0 : result==Z_BUF_ERROR ? ZLIB_NOSPACE : ZLIB_FATAL;
        r->done=1;
        ++inflates;
        pthread_cond_broadcast(&finished);
    }
    pthread_mutex_unlock(&lock);
    return NULL;
}
static void release_all(void) {
    while (requests) { Request *next=requests->next; free(requests); requests=next; }
}
static ABI int32_t zlib_initialize(const void *buffer, uint32_t length) {
    (void)buffer; (void)length;
    pthread_mutex_lock(&lock);
    if (running) { pthread_mutex_unlock(&lock); return ZLIB_ALREADY_INITIALIZED; }
    release_all();
    next_id=1; stopping=0;
    const int failed=pthread_create(&worker,NULL,inflate_worker,NULL);
    running=!failed;
    pthread_mutex_unlock(&lock);
    if (failed) return ZLIB_FATAL;
    puts("Runtime: Zlib initialized");
    return 0;
}
static ABI int32_t zlib_inflate(const void *src, uint32_t src_length, void *dst, uint32_t dst_length, uint64_t *id) {
    if (!src || !src_length || !dst || !dst_length || !id || dst_length>64*1024 || dst_length%2048) return ZLIB_INVALID;
    Request *r=calloc(1,sizeof(*r));
    if (!r) return ZLIB_FATAL;
    r->src=src; r->src_length=src_length; r->dst=dst; r->dst_length=dst_length;
    pthread_mutex_lock(&lock);
    if (!running) { pthread_mutex_unlock(&lock); free(r); return ZLIB_NOT_INITIALIZED; }
    r->id=*id=next_id++;
    r->next=requests; requests=r;
    pthread_cond_signal(&queued);
    pthread_mutex_unlock(&lock);
    return 0;
}
/* Hands out the oldest finished request; timeout in milliseconds, none waits indefinitely. */
static ABI int32_t zlib_wait(uint64_t *id, const uint32_t *timeout) {
    if (!id) return ZLIB_INVALID;
    struct timespec deadline;
    if (timeout) {
        clock_gettime(CLOCK_REALTIME,&deadline);
        const uint64_t ns=(uint64_t)deadline.tv_nsec+(uint64_t)*timeout*1000000u;
        deadline.tv_sec+=(time_t)(ns/1000000000u); deadline.tv_nsec=(long)(ns%1000000000u);
    }
    pthread_mutex_lock(&lock);
    if (!running) { pthread_mutex_unlock(&lock); return ZLIB_NOT_INITIALIZED; }
    Request *r;
    while (!(r=oldest(1,0))) {
        if (!timeout) pthread_cond_wait(&finished,&lock);
        else if (pthread_cond_timedwait(&finished,&lock,&deadline) && !oldest(1,0)) {
            pthread_mutex_unlock(&lock);
            return ZLIB_TIMEDOUT;
        }
    }
    r->collected=1;
    *id=r->id;
    pthread_mutex_unlock(&lock);
    return 0;
}
static ABI int32_t zlib_result(uint64_t id, uint32_t *length, int32_t *status) {
    if (!length || !status) return ZLIB_INVALID;
    pthread_mutex_lock(&lock);
    if (!running) { pthread_mutex_unlock(&lock); return ZLIB_NOT_INITIALIZED; }
    Request *r=find(id);
    const int32_t result=r && r->done ? 0 : ZLIB_NOT_FOUND;
    if (!result) {
        *length=r->length; *status=r->status;
        if (r->collected) forget(r);
    }
    pthread_mutex_unlock(&lock);
    return result;
}
static ABI int32_t zlib_finalize(void) {
    pthread_mutex_lock(&lock);
    if (!running) { pthread_mutex_unlock(&lock); return ZLIB_NOT_INITIALIZED; }
    stopping=1;
    pthread_cond_broadcast(&queued);
    pthread_mutex_unlock(&lock);
    pthread_join(worker,NULL);
    pthread_mutex_lock(&lock);
    running=0;
    release_all();
    pthread_mutex_unlock(&lock);
    return 0;
}

static const RuntimeExport exports[]={
    {"sceZlibInitialize",zlib_initialize}, {"sceZlibFinalize",zlib_finalize}, {"sceZlibInflate",zlib_inflate},
    {"sceZlibWaitForDone",zlib_wait}, {"sceZlibGetResult",zlib_result},
};
uintptr_t runtime_zlib_resolve(const char *name) { return RUNTIME_LOOKUP(exports,name); }
void runtime_zlib_report(void) { printf("Runtime: Zlib inflates=%llu\n",(unsigned long long)inflates); }
