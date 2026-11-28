/* Guest threads on host pthreads. Each guest thread owns a FreeBSD-style TCB
 * (variant II: static TLS below the TCB). The loader rewrites the eboot's
 * `mov rax, fs:[0]` into `mov rax, gs:[0]`, so GS base = guest TCB while glibc
 * keeps FS. Priorities/affinity are recorded, not enforced by a PS4 scheduler.
 * Windows: GS is the TEB and cannot be moved. The guest TCB lives in a TLS slot of the TEB
 * instead, and the loader rewrites the load to `mov rax, gs:[0x1480+8*slot]` (TlsSlots),
 * the same 9-byte instruction with another displacement. */
#define _GNU_SOURCE
#include "runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <sched.h>
#include <setjmp.h>
#include <errno.h>
#include <time.h>
#include <unistd.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/syscall.h>
#include <sys/mman.h>
#include <asm/prctl.h>
#endif
#define ERR(n) ((int32_t)(UINT32_C(0x80020000)|(n)))
#define ATTR_MAGIC UINT32_C(0x41545452)
#define STACK_MARGIN (256*1024)
#define MIN_STACK (64*1024)
#define DEFAULT_STACK (1024*1024)
#define DEFAULT_PRIO 700
#define CANCELED_RESULT ((void *)1) /* FreeBSD PTHREAD_CANCELED */
#define SLEEP_SLICE_NS UINT64_C(20000000)

typedef void *(ABI *GuestEntry)(void *);
typedef struct ThreadAttr {
    uint32_t magic;
    int detached, policy, prio, inherit;
    uint64_t stack, guard, affinity;
    struct ThreadAttr *next;
} ThreadAttr;
typedef struct GuestThread {
    /* Guest-visible TCB is allocated separately; this is the ScePthread handle. */
    uint64_t *tcb;
    unsigned char *tls_block;
    pthread_t host;
    GuestEntry entry;
    void *argument, *result;
    ThreadAttr attr;
    char name[32];
    int detached, finished, joined, host_owned;
    int cancel_pending;
    pthread_mutex_t wait_lock;     /* guards wait_cond/wait_mutex, the wait a cancellation must wake */
    pthread_cond_t *wait_cond;
    pthread_mutex_t *wait_mutex;
    int wakes_in_flight;
    pthread_cond_t wake_done;      /* with *wait_mutex: a wake in flight finished */
    /* Diagnostics for the hang report, read by the watchdog without a lock. */
    const char *wait_what;
    uintptr_t wait_object;
    uint64_t wait_since_ms;
    uint64_t host_id;
    char fiber[32];
#ifdef _WIN32
    cfb_jmp_buf exit_jump; /* no SEH unwinding through guest frames */
#else
    jmp_buf exit_jump;
    void *stack;
    size_t stack_size;
    int queued;
    struct GuestThread *next_to_reap;
#endif
    struct GuestThread *next;
} GuestThread;

static pthread_mutex_t lock=PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed=PTHREAD_COND_INITIALIZER; /* with `lock`: a thread finished or a cancellation was requested */
static ThreadAttr *attributes;
static GuestThread *threads;
static _Thread_local GuestThread *current;
static _Thread_local int32_t guest_errno;
static const unsigned char *tls_template;
static uint64_t tls_filesz, tls_memsz, tls_align=16;
static size_t created, joined_count, exited, cancelled;
#ifndef _WIN32
/* Detached threads whose stacks can be reused once they have exited; the host threads stay joinable for that. */
static GuestThread *to_reap;
static void queue_for_reap_locked(GuestThread *t) {
    if (!t->detached || !t->finished || t->queued) return;
    t->queued=1; t->next_to_reap=to_reap; to_reap=t;
}
static void release_stack(GuestThread *t) {
    runtime_stack_release(t->stack,t->stack_size);
    t->stack=NULL;
}
static void reap_detached(void) {
    pthread_mutex_lock(&lock);
    GuestThread *list=to_reap;
    to_reap=NULL;
    pthread_mutex_unlock(&lock);
    for (GuestThread *t=list,*next;t;t=next) {
        next=t->next_to_reap;
        pthread_join(t->host,NULL);
        release_stack(t);
    }
}
#endif

void runtime_set_main_tls(const void *data,uint64_t filesz,uint64_t memsz,uint64_t align) {
    tls_template=data; tls_filesz=filesz; tls_memsz=memsz; tls_align=align ? align : 16;
}
static uint64_t tls_offset(void) { return (tls_memsz+tls_align-1)&~(tls_align-1); }
#ifdef _WIN32
/* TEB TlsSlots[64] start at gs:0x1480; slots 64+ live elsewhere and cannot be used. */
static DWORD tls_slot=TLS_OUT_OF_INDEXES;
uint32_t runtime_thread_tcb_offset(void) {
    if (tls_slot==TLS_OUT_OF_INDEXES) {
        tls_slot=TlsAlloc();
        if (tls_slot>=64) { fprintf(stderr,"STOP: no TEB TLS slot below 64 (got %lu)\n",tls_slot); exit(21); }
    }
    return 0x1480+8*(uint32_t)tls_slot;
}
static void set_gs(void *base) {
    runtime_thread_tcb_offset();
    if (!TlsSetValue(tls_slot,base)) { fprintf(stderr,"STOP: TlsSetValue failed (%lu)\n",GetLastError()); exit(21); }
}
#define tls_block_alloc(size) _aligned_malloc(size,64)
#else
static void set_gs(void *base) {
    if (syscall(SYS_arch_prctl,ARCH_SET_GS,(unsigned long)base)) { perror("STOP: arch_prctl(ARCH_SET_GS)"); exit(21); }
}
#define tls_block_alloc(size) aligned_alloc(64,size)
#endif
/* Build TCB/static TLS for the calling host thread and point GS at it. */
static void attach(GuestThread *t) {
    uint64_t offset=tls_offset();
    size_t total=offset+256;
    unsigned char *block=tls_block_alloc((total+63)&~(size_t)63);
    if (!block) { fputs("Cannot allocate guest TLS\n",stderr); exit(1); }
    memset(block,0,total);
    if (tls_filesz) memcpy(block,tls_template,tls_filesz);
    uint64_t *tcb=(uint64_t *)(block+offset);
    static uint64_t dtv[3];
    tcb[0]=(uint64_t)(uintptr_t)tcb;         /* tcb_self */
    tcb[1]=(uint64_t)(uintptr_t)dtv;         /* tcb_dtv (static module only) */
    tcb[2]=(uint64_t)(uintptr_t)t;           /* tcb_thread */
    t->tls_block=block; t->tcb=tcb;
    set_gs(tcb);
#ifdef _WIN32
    t->host_id=GetCurrentThreadId();
#else
    t->host_id=(uint64_t)syscall(SYS_gettid);
#endif
    current=t;
}
static GuestThread *new_thread(void) {
    GuestThread *t=calloc(1,sizeof(*t));
    if (!t) return NULL;
    pthread_mutex_init(&t->wait_lock,NULL);
    pthread_cond_init(&t->wake_done,NULL);
    t->attr=(ThreadAttr){.magic=ATTR_MAGIC,.policy=1,.prio=DEFAULT_PRIO,.stack=DEFAULT_STACK,.affinity=0x7f};
    return t;
}
/* Release order: the watchdog walks the list without the lock, and records are never freed. */
static void publish(GuestThread *t) {
    pthread_mutex_lock(&lock); t->next=threads; __atomic_store_n(&threads,t,__ATOMIC_RELEASE); pthread_mutex_unlock(&lock);
}
/* Host threads that call into guest code without being created by the guest
 * (the main thread, test threads) get a record on first use. */
GuestThread *runtime_thread_current(void) {
    if (current) return current;
    GuestThread *t=new_thread();
    if (!t) { fputs("Cannot allocate guest thread\n",stderr); exit(1); }
    t->host=pthread_self(); t->host_owned=1;
    snprintf(t->name,sizeof(t->name),"host");
    attach(t); publish(t);
    return t;
}
/* Host threads that call guest code (HLE decoders invoking guest callbacks) need
 * a TCB/TLS like guest threads; the record lives until process exit. */
void runtime_thread_attach_host(const char *name) {
    GuestThread *t=runtime_thread_current();
    snprintf(t->name,sizeof(t->name),"%s",name ? name : "host");
}
void runtime_thread_attach_main(void) {
    GuestThread *t=runtime_thread_current();
    snprintf(t->name,sizeof(t->name),"main");
}
static GuestThread *find_thread(void *handle) {
    GuestThread *found=NULL;
    pthread_mutex_lock(&lock);
    for (GuestThread *t=threads;t;t=t->next) if (t==handle) { found=t; break; }
    pthread_mutex_unlock(&lock);
    return found;
}
static ThreadAttr *find_attr(ThreadAttr **slot) {
    if (!slot || !*slot) return NULL;
    ThreadAttr *found=NULL;
    pthread_mutex_lock(&lock);
    for (ThreadAttr *a=attributes;a;a=a->next) if (a==*slot && a->magic==ATTR_MAGIC) { found=a; break; }
    pthread_mutex_unlock(&lock);
    return found;
}

static ABI void *thread_self(void) { return runtime_thread_current(); }
const char *runtime_thread_name(void *handle) {
    GuestThread *t=find_thread(handle);
    return t ? t->name : NULL;
}
static ABI int32_t *guest_error(void) { return &guest_errno; }
int32_t *runtime_errno(void) { return &guest_errno; }

static ABI int32_t attr_init(ThreadAttr **out) {
    if (!out) return ERR(22);
    ThreadAttr *a=calloc(1,sizeof(*a));
    if (!a) return ERR(12);
    *a=(ThreadAttr){.magic=ATTR_MAGIC,.policy=1,.prio=DEFAULT_PRIO,.inherit=4,.stack=DEFAULT_STACK,.guard=4096,.affinity=0x7f};
    pthread_mutex_lock(&lock); a->next=attributes; attributes=a; pthread_mutex_unlock(&lock);
    *out=a; return 0;
}
static ABI int32_t attr_destroy(ThreadAttr **slot) {
    ThreadAttr *a=find_attr(slot);
    if (!a) return ERR(22);
    pthread_mutex_lock(&lock);
    ThreadAttr **link=&attributes;
    while (*link!=a) link=&(*link)->next;
    *link=a->next; a->magic=0;
    pthread_mutex_unlock(&lock);
    free(a); *slot=NULL; return 0;
}
static ABI int32_t attr_get(void *thread,ThreadAttr **out) {
    ThreadAttr *a=find_attr(out);
    if (!a || !thread) return ERR(22);
    GuestThread *t=find_thread(thread);
    if (!t) return ERR(3);
    ThreadAttr *next=a->next;
    *a=t->attr; a->magic=ATTR_MAGIC; a->next=next;
    a->detached=t->detached;
    return 0;
}
static ABI int32_t attr_set_stack(ThreadAttr **slot,uint64_t size) {
    ThreadAttr *a=find_attr(slot);
    if (!a || size<16384) return ERR(22);
    a->stack=size; return 0;
}
static ABI int32_t attr_get_stack(ThreadAttr **slot,uint64_t *size) {
    ThreadAttr *a=find_attr(slot);
    if (!a || !size) return ERR(22);
    *size=a->stack; return 0;
}
/* scePthreadAttrGetstack: the host allocates guest stacks, so the address is the calling
 * thread's own stack base (callers query the attributes of the thread they run on). */
static ABI int32_t attr_get_stack_full(ThreadAttr **slot,void **address,uint64_t *size) {
    ThreadAttr *a=find_attr(slot);
    if (!a || !address || !size) return ERR(22);
#ifdef _WIN32
    ULONG_PTR low=0,high=0;
    GetCurrentThreadStackLimits(&low,&high);
    *address=(void *)low;
#else
    *address=NULL;
#endif
    *size=a->stack; return 0;
}
static ABI int32_t attr_set_detach(ThreadAttr **slot,int state) {
    ThreadAttr *a=find_attr(slot);
    if (!a || (state!=0 && state!=1)) return ERR(22);
    a->detached=state; return 0;
}
static ABI int32_t attr_get_detach(ThreadAttr **slot,int *state) {
    ThreadAttr *a=find_attr(slot);
    if (!a || !state) return ERR(22);
    *state=a->detached; return 0;
}
static ABI int32_t attr_set_policy(ThreadAttr **slot,int policy) {
    ThreadAttr *a=find_attr(slot);
    if (!a || policy<1 || policy>3) return ERR(22);
    a->policy=policy; return 0;
}
static ABI int32_t attr_set_inherit(ThreadAttr **slot,int inherit) {
    ThreadAttr *a=find_attr(slot);
    if (!a || (inherit!=0 && inherit!=4)) return ERR(22);
    a->inherit=inherit; return 0;
}
static ABI int32_t attr_set_param(ThreadAttr **slot,const int *param) {
    ThreadAttr *a=find_attr(slot);
    if (!a || !param) return ERR(22);
    a->prio=*param; return 0;
}
static ABI int32_t attr_get_param(ThreadAttr **slot,int *param) {
    ThreadAttr *a=find_attr(slot);
    if (!a || !param) return ERR(22);
    *param=a->prio; return 0;
}
static ABI int32_t attr_set_affinity(ThreadAttr **slot,uint64_t mask) {
    ThreadAttr *a=find_attr(slot);
    if (!a) return ERR(22);
    a->affinity=mask; return 0;
}
static ABI int32_t attr_affinity(ThreadAttr **slot,uint64_t *mask) {
    ThreadAttr *a=find_attr(slot);
    if (!a || !mask) return ERR(22);
    *mask=a->affinity; return 0;
}
static ABI int32_t attr_set_guard(ThreadAttr **slot,uint64_t size) {
    ThreadAttr *a=find_attr(slot);
    if (!a) return ERR(22);
    a->guard=size; return 0;
}

/* Linux thread names hold 15 characters; longer ones would be rejected. */
static void set_host_name(const char *name) {
    char host[16]={0};
    memcpy(host,name,strnlen(name,sizeof(host)-1));
    pthread_setname_np(pthread_self(),host);
#ifdef _WIN32
    /* winpthreads keeps its own name: the full one for debuggers, profilers and crash dumps. */
    wchar_t wide[64]={0};
    MultiByteToWideChar(CP_UTF8,0,name,-1,wide,63);
    SetThreadDescription(GetCurrentThread(),wide);
#endif
}
#ifdef _WIN32
#define exit_setjmp(t) cfb_setjmp((t)->exit_jump)
#define exit_longjmp(t) cfb_longjmp((t)->exit_jump,1)
#else
#define exit_setjmp(t) setjmp((t)->exit_jump)
#define exit_longjmp(t) longjmp((t)->exit_jump,1)
#endif
/* A PS4 thread starts on zeroed stack; guest code reads locals it never initialised. */
static __attribute__((noinline)) void scrub_stack(void) {
    char buffer[16*1024];
    memset(buffer,0,sizeof(buffer));
    __asm__ volatile("" :: "r"(buffer) : "memory");
}
/* Deferred cancellation: a requested cancellation takes effect at the thread's next cancellation point (join,
 * condition, semaphore or event flag wait, sleep). The thread leaves through the same longjmp as scePthreadExit. */
static int cancel_requested(const GuestThread *t) {
    return __atomic_load_n(&t->cancel_pending,__ATOMIC_ACQUIRE);
}
static __attribute__((noreturn)) void cancel_exit(GuestThread *t,const char *point) {
    printf("Runtime: thread '%s' exited by cancellation at %s\n",t->name,point);
    __atomic_add_fetch(&cancelled,1,__ATOMIC_RELAXED);
    t->result=CANCELED_RESULT;
    exit_longjmp(t);
}
int runtime_thread_cancel_pending(void) {
    GuestThread *t=current;
    return t && !t->host_owned && cancel_requested(t);
}
void runtime_thread_test_cancel(const char *point) {
    if (runtime_thread_cancel_pending()) cancel_exit(current,point);
}
int runtime_thread_wait_enter(void *cond,void *mutex) {
    GuestThread *t=current;
    if (!t || t->host_owned) return 0;
    pthread_mutex_lock(&t->wait_lock);
    t->wait_cond=cond; t->wait_mutex=mutex;
    pthread_mutex_unlock(&t->wait_lock);
    return cancel_requested(t);
}
void runtime_thread_wait_end(void) {
    GuestThread *t=current;
    if (!t || t->host_owned) return;
    pthread_mutex_lock(&t->wait_lock);
    pthread_mutex_t *mutex=t->wait_mutex;
    t->wait_cond=NULL; t->wait_mutex=NULL;
    pthread_mutex_unlock(&t->wait_lock);
    /* A wake still in flight uses the condition and mutex of this wait: they must outlive it. */
    while (__atomic_load_n(&t->wakes_in_flight,__ATOMIC_ACQUIRE)) pthread_cond_wait(&t->wake_done,mutex);
}
/* With the waiter's mutex held the waiter is blocked in its wait, not on its way in, so the broadcast reaches it. */
static void finish_wake(GuestThread *t,pthread_cond_t *cond,pthread_mutex_t *mutex) {
    pthread_cond_broadcast(cond);
    __atomic_sub_fetch(&t->wakes_in_flight,1,__ATOMIC_RELEASE);
    pthread_cond_broadcast(&t->wake_done);
    pthread_mutex_unlock(mutex);
}
typedef struct { GuestThread *thread; pthread_cond_t *cond; pthread_mutex_t *mutex; } PendingWake;
static void *wake_when_waiting(void *p) {
    PendingWake wake=*(PendingWake *)p;
    free(p);
    pthread_mutex_lock(wake.mutex);
    finish_wake(wake.thread,wake.cond,wake.mutex);
    return NULL;
}
/* The canceller may hold the waiter's mutex itself, so it never blocks on it: a helper thread takes it instead. */
static void wake_waiter(GuestThread *t) {
    pthread_mutex_lock(&t->wait_lock);
    pthread_cond_t *cond=t->wait_cond;
    pthread_mutex_t *mutex=t->wait_mutex;
    if (cond) __atomic_add_fetch(&t->wakes_in_flight,1,__ATOMIC_ACQ_REL);
    pthread_mutex_unlock(&t->wait_lock);
    if (!cond) return;
    if (!pthread_mutex_trylock(mutex)) { finish_wake(t,cond,mutex); return; }
    PendingWake *wake=malloc(sizeof(*wake));
    int e=ENOMEM;
    if (wake) {
        *wake=(PendingWake){t,cond,mutex};
        pthread_t helper;
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setdetachstate(&attr,PTHREAD_CREATE_DETACHED);
        e=pthread_create(&helper,&attr,wake_when_waiting,wake);
        pthread_attr_destroy(&attr);
    }
    if (e) { fprintf(stderr,"STOP: cannot wake a cancelled thread: %d\n",e); exit(21); }
}
static uint64_t monotonic_ms(void) {
#ifdef _WIN32
    return GetTickCount64();
#else
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC,&now);
    return (uint64_t)now.tv_sec*1000u+(uint64_t)now.tv_nsec/1000000u;
#endif
}
void runtime_thread_wait_note(const char *what,const void *object) {
    GuestThread *t=current;
    if (!t) return;
    __atomic_store_n(&t->wait_object,(uintptr_t)object,__ATOMIC_RELAXED);
    __atomic_store_n(&t->wait_since_ms,monotonic_ms(),__ATOMIC_RELAXED);
    __atomic_store_n(&t->wait_what,what,__ATOMIC_RELEASE);
}
void runtime_thread_wait_done(void) {
    GuestThread *t=current;
    if (t) __atomic_store_n(&t->wait_what,NULL,__ATOMIC_RELEASE);
}
void runtime_thread_note_fiber(const char *name) {
    GuestThread *t=current;
    if (t) snprintf(t->fiber,sizeof(t->fiber),"%s",name ? name : "");
}
size_t runtime_thread_format_waits(char *out,size_t size,uint64_t now_ms,
                                   int (*guest_location)(uintptr_t address,uint64_t *offset,int *moved)) {
    if (!size) return 0;
    size_t at=0;
    out[0]=0;
    if (!now_ms) now_ms=monotonic_ms();
    for (GuestThread *t=__atomic_load_n(&threads,__ATOMIC_ACQUIRE);t && at<size;t=t->next) {
        char name[sizeof(t->name)], fiber[sizeof(t->fiber)], object[64];
        memcpy(name,t->name,sizeof(name)); name[sizeof(name)-1]=0;
        memcpy(fiber,t->fiber,sizeof(fiber)); fiber[sizeof(fiber)-1]=0;
        const char *what=__atomic_load_n(&t->wait_what,__ATOMIC_ACQUIRE);
        const uintptr_t at_object=__atomic_load_n(&t->wait_object,__ATOMIC_RELAXED);
        const uint64_t since=__atomic_load_n(&t->wait_since_ms,__ATOMIC_RELAXED);
        uint64_t offset=0;
        int moved=0;
        if (guest_location && at_object && guest_location(at_object,&offset,&moved))
            snprintf(object,sizeof(object),"guest offset 0x%llx",(unsigned long long)offset);
        else
            snprintf(object,sizeof(object),"0x%llx",(unsigned long long)at_object);
        char wait[160];
        if (__atomic_load_n(&t->finished,__ATOMIC_RELAXED)) snprintf(wait,sizeof(wait),"finished");
        else if (what) snprintf(wait,sizeof(wait),"%s on %s for %llu ms",what,object,
                                (unsigned long long)(now_ms>since ? now_ms-since : 0));
        else snprintf(wait,sizeof(wait),"running or in a wait the runtime does not track");
        int n=snprintf(out+at,size-at,"Guest thread '%s' (host %llu)%s%s%s: %s\n",name[0] ? name : "?",
                       (unsigned long long)t->host_id,fiber[0] ? ", fiber '" : "",fiber,fiber[0] ? "'" : "",wait);
        if (n<0) break;
        at=at+(size_t)n<size ? at+(size_t)n : size-1;
    }
    return at;
}
static void host_sleep(uint64_t ns) {
#ifdef _WIN32
    compat_sleep_ns(ns);
#else
    struct timespec t={.tv_sec=(time_t)(ns/1000000000),.tv_nsec=(long)(ns%1000000000)};
    while (nanosleep(&t,&t) && errno==EINTR) {}
#endif
}
/* Sleeps in slices so a cancellation request is seen within one slice. */
void runtime_thread_sleep_ns(uint64_t ns) {
    runtime_thread_test_cancel("sleep");
    while (ns>SLEEP_SLICE_NS) {
        host_sleep(SLEEP_SLICE_NS);
        ns-=SLEEP_SLICE_NS;
        runtime_thread_test_cancel("sleep");
    }
    host_sleep(ns);
    runtime_thread_test_cancel("sleep");
}
static void *host_start(void *p) {
    GuestThread *t=p;
    attach(t);
    set_host_name(t->name);
    scrub_stack();
    if (!exit_setjmp(t)) t->result=t->entry(t->argument);
    runtime_thread_keys_cleanup();
    pthread_mutex_lock(&lock); t->finished=1; ++exited;
#ifndef _WIN32
    queue_for_reap_locked(t);
#endif
    pthread_cond_broadcast(&changed);
    pthread_mutex_unlock(&lock);
    return t->result;
}
static int32_t create(GuestThread **out,ThreadAttr **attr_slot,GuestEntry entry,void *argument,const char *name) {
    if (!out || !entry) return ERR(22);
    ThreadAttr *a=NULL;
    if (attr_slot && !(a=find_attr(attr_slot))) return ERR(22);
    GuestThread *t=new_thread();
    if (!t) return ERR(12);
    if (a) { t->attr=*a; t->attr.next=NULL; }
    t->entry=entry; t->argument=argument; t->detached=t->attr.detached;
    snprintf(t->name,sizeof(t->name),"%s",name ? name : "guest");
    pthread_attr_t host;
    pthread_attr_init(&host);
    uint64_t stack=t->attr.stack<MIN_STACK ? MIN_STACK : t->attr.stack;
    /* Stacks below 1 TiB as on PS4; guest code may pack stack addresses. */
    size_t stack_bytes=(size_t)stack+STACK_MARGIN;
#ifdef _WIN32
    /* Windows places the stack itself (low: no high-entropy ASLR) and commits all of it:
     * guest code has no stack probes and would step over the guard page. */
    pthread_attr_setstacksize(&host,stack_bytes);
#else
    reap_detached();
    stack_bytes=(stack_bytes+16383)&~(size_t)16383;
    t->stack=runtime_stack_acquire(stack_bytes);
    if (t->stack) { t->stack_size=stack_bytes; pthread_attr_setstack(&host,t->stack,stack_bytes); }
    else pthread_attr_setstacksize(&host,stack_bytes);
#endif
    publish(t);
    /* Publish the handle before the thread can run and inspect itself. */
    *out=t;
    int e=pthread_create(&t->host,&host,host_start,t);
    pthread_attr_destroy(&host);
    if (e) { fprintf(stderr,"STOP: host pthread_create failed: %d\n",e); exit(21); }
#ifdef _WIN32
    if (t->detached) pthread_detach(t->host);
#endif
    pthread_mutex_lock(&lock); ++created; pthread_mutex_unlock(&lock);
    printf("Runtime: guest thread '%s' created (stack=%llu, prio=%d)\n",t->name,(unsigned long long)stack,t->attr.prio);
    return 0;
}
static ABI int32_t thread_create(GuestThread **out,ThreadAttr **attr,GuestEntry entry,void *argument,const char *name) {
    return create(out,attr,entry,argument,name);
}
static ABI int32_t thread_join(GuestThread *t,void **result) {
    if (!find_thread(t) || t->host_owned) return ERR(3);
    GuestThread *self=current;
    if (t==self) return ERR(11);
    runtime_thread_test_cancel("join");
    pthread_mutex_lock(&lock);
    if (t->detached || t->joined) { pthread_mutex_unlock(&lock); return ERR(22); }
    t->joined=1;
    while (!t->finished && !(self && !self->host_owned && cancel_requested(self))) pthread_cond_wait(&changed,&lock);
    if (!t->finished) {
        t->joined=0;
        pthread_mutex_unlock(&lock);
        cancel_exit(self,"join");
    }
    pthread_mutex_unlock(&lock);
    void *value=NULL;
    int e=pthread_join(t->host,&value);
    if (e) { fprintf(stderr,"STOP: host pthread_join failed: %d\n",e); exit(21); }
    if (result) *result=t->result;
#ifndef _WIN32
    if (t->stack) release_stack(t);
#endif
    pthread_mutex_lock(&lock); ++joined_count; pthread_mutex_unlock(&lock);
    return 0;
}
static ABI int32_t thread_detach(GuestThread *t) {
    if (!find_thread(t)) return ERR(3);
    pthread_mutex_lock(&lock);
    /* A joined or joining host thread is released by its join: detaching (or, on Linux, reaping) it too would
     * release it twice. */
    const int refused=t->detached || t->joined;
    if (!refused) {
        t->detached=1;
#ifdef _WIN32
        if (!t->host_owned) pthread_detach(t->host);
#else
        queue_for_reap_locked(t);
#endif
    }
    pthread_mutex_unlock(&lock);
    return refused ? ERR(22) : 0;
}
/* Returns at once, as FreeBSD's does: the request is acted on at the target's next cancellation point. Host-owned
 * threads never reach one, so they refuse the request instead of reporting it accepted. */
static ABI int32_t thread_cancel(GuestThread *t) {
    if (!find_thread(t)) return ERR(3);
    if (t->host_owned) return ERR(1);
    int32_t result=0;
    int newly=0;
    pthread_mutex_lock(&lock);
    if (t->finished) result=ERR(3);
    else if (!t->cancel_pending) {
        __atomic_store_n(&t->cancel_pending,1,__ATOMIC_RELEASE);
        newly=1;
        pthread_cond_broadcast(&changed);
    }
    pthread_mutex_unlock(&lock);
    if (newly) {
        printf("Runtime: thread '%s' cancellation requested\n",t->name);
        wake_waiter(t);
    }
    return result;
}
static ABI __attribute__((noreturn)) void thread_exit(void *value) {
    GuestThread *t=runtime_thread_current();
    if (t->host_owned) { fputs("STOP: pthread_exit on host-owned/main thread\n",stderr); exit(21); }
    t->result=value;
    /* No host unwinder: guest frames have no registered FDEs. */
    exit_longjmp(t);
}
static ABI int32_t thread_yield(void) { sched_yield(); return 0; }
static ABI int32_t thread_get_prio(GuestThread *t,int *prio) {
    if (!find_thread(t)) return ERR(3);
    if (!prio) return ERR(22);
    *prio=t->attr.prio; return 0;
}
static ABI int32_t thread_set_prio(GuestThread *t,int prio) {
    if (!find_thread(t)) return ERR(3);
    t->attr.prio=prio; return 0;
}
static ABI int32_t thread_set_affinity(GuestThread *t,uint64_t mask) {
    if (!find_thread(t)) return ERR(3);
    t->attr.affinity=mask; return 0;
}
static ABI int32_t thread_get_affinity(GuestThread *t,uint64_t *mask) {
    if (!find_thread(t)) return ERR(3);
    if (!mask) return ERR(22);
    *mask=t->attr.affinity; return 0;
}
static ABI int32_t thread_rename(GuestThread *t,const char *name) {
    if (!find_thread(t)) return ERR(3);
    if (!name) return ERR(22);
    snprintf(t->name,sizeof(t->name),"%s",name);
    if (t==current) set_host_name(t->name);
    return 0;
}
static ABI int32_t thread_equal(GuestThread *a,GuestThread *b) { return a==b; }

/* POSIX (libScePosix) variants return positive errno values. */
static int32_t posix(int32_t r) { return r ? (int32_t)((uint32_t)r&0xffff) : 0; }
static ABI int32_t posix_attr_init(ThreadAttr **a) { return posix(attr_init(a)); }
static ABI int32_t posix_attr_destroy(ThreadAttr **a) { return posix(attr_destroy(a)); }
static ABI int32_t posix_attr_set_detach(ThreadAttr **a,int s) { return posix(attr_set_detach(a,s)); }
static ABI int32_t posix_attr_set_stack(ThreadAttr **a,uint64_t s) { return posix(attr_set_stack(a,s)); }
static ABI int32_t posix_attr_set_param(ThreadAttr **a,const int *p) { return posix(attr_set_param(a,p)); }
static ABI int32_t posix_create(GuestThread **t,ThreadAttr **a,GuestEntry e,void *arg) { return posix(create(t,a,e,arg,"posix")); }
static ABI int32_t posix_create_name(GuestThread **t,ThreadAttr **a,GuestEntry e,void *arg,const char *name) { return posix(create(t,a,e,arg,name)); }
static ABI int32_t posix_join(GuestThread *t,void **r) { return posix(thread_join(t,r)); }

uintptr_t runtime_thread_resolve(const char *name) {
    static const struct { const char *nid; void *fn; } table[]={
        {"aI+OeCz8xrQ#libkernel",thread_self}, {"EotR8a3ASf4#libkernel",thread_self},
        {"9BcDykPmo1I#libkernel",guest_error},
        {"nsYoNRywwNg#libkernel",attr_init}, {"62KCwEMmzcM#libkernel",attr_destroy},
        {"x1X76arYMxU#libkernel",attr_get}, {"8+s5BzZjxSg#libkernel",attr_affinity},
        {"UTXzJbWhhTE#libkernel",attr_set_stack}, {"-Wreprtu0Qs#libkernel",attr_set_detach},
        {"4+h9EzwKF4I#libkernel",attr_set_policy}, {"DzES9hQF4f4#libkernel",attr_set_param},
        {"3qxgM4ezETA#libkernel",attr_set_affinity}, {"eXbUSpEaTsA#libkernel",attr_set_inherit},
        {"JaRMy+QcpeU#libkernel",attr_get_detach}, {"-fA+7ZlGDQs#libkernel",attr_get_stack},
        {"-quPa4SEJUw#libkernel",attr_get_stack_full},
        {"FXPWHNk8Of0#libkernel",attr_get_param}, {"El+cQ20DynU#libkernel",attr_set_guard},
        {"6UgtwV+0zb4#libkernel",thread_create}, {"onNY9Byn-W8#libkernel",thread_join},
        {"4qGrR6eoP9Y#libkernel",thread_detach}, {"qBDmpCyGssE#libkernel",thread_cancel}, {"3kg7rT0NQIs#libkernel",thread_exit},
        {"T72hz6ffq08#libkernel",thread_yield}, {"1tKyG7RlMJo#libkernel",thread_get_prio},
        {"W0Hpm2X0uPE#libkernel",thread_set_prio}, {"bt3CTBKmGyI#libkernel",thread_set_affinity}, {"rcrVFJsQWRY#libkernel",thread_get_affinity},
        {"GBUY7ywdULE#libkernel",thread_rename}, {"3PtV6p3QNX4#libkernel",thread_equal},
        {"wtkt-teR1so#libkernel",posix_attr_init}, {"zHchY8ft5pk#libkernel",posix_attr_destroy},
        {"E+tyo3lp5Lw#libkernel",posix_attr_set_detach}, {"2Q0z6rnBrTE#libkernel",posix_attr_set_stack},
        {"euKRgm0Vn2M#libkernel",posix_attr_set_param}, {"OxhIB8LB-PQ#libkernel",posix_create},
        {"Jmi+9w9u0E4#libkernel",posix_create_name}, {"h9CcP3J0oVM#libkernel",posix_join},
        {"FJrT5LuUBAU#libkernel",thread_exit},
    };
    for (size_t i=0;i<sizeof(table)/sizeof(*table);++i)
        if (!strcmp(name,table[i].nid)) return (uintptr_t)table[i].fn;
    return 0;
}
void runtime_thread_report(void) {
    pthread_mutex_lock(&lock);
    printf("Runtime: guest threads created=%zu, exited=%zu, joined=%zu, cancelled=%zu\n",created,exited,joined_count,
           __atomic_load_n(&cancelled,__ATOMIC_RELAXED));
    pthread_mutex_unlock(&lock);
}
