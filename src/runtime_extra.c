/* Imports the shared runtime files do not own, with the offline, single-user contracts of runtime_services.c.
 * The libc start-up and service contracts follow MediEvil PC's runtime_extra.c; the POSIX semaphores follow
 * shadPS4's kernel/threads/semaphore.cpp (sem_t holds a pointer to the semaphore). */
#include "runtime.h"
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define ERR(n) ((int32_t)(UINT32_C(0x80020000)|(n)))
#define E_SRCH 3
#define E_INVAL 22
#define E_OVERFLOW 84

static ABI int32_t ok_noop(void) { return 0; }
static ABI void *null_pointer(void) { return NULL; }
static ABI int32_t not_found(void) { return ERR(E_SRCH); }

/* ---- libc.prx start-up (SDK 5.x): thread-exit and sanitizer hooks the runtime does not need ---- */
static ABI int32_t kernel_nanosleep(const struct timespec *request, struct timespec *remain) {
    if (!request) return ERR(E_INVAL);
    runtime_thread_sleep_ns((uint64_t)request->tv_sec*1000000000u+(uint64_t)request->tv_nsec);
    if (remain) remain->tv_sec=remain->tv_nsec=0;
    return 0;
}
static ABI int32_t kernel_sleep(uint32_t seconds) {
    runtime_thread_sleep_ns((uint64_t)seconds*1000000000u);
    return 0;
}
static ABI int32_t thread_name(void *thread, char *name) {
    if (!name) return ERR(E_INVAL);
    const char *n=runtime_thread_name(thread);
    if (!n) return ERR(E_SRCH);
    snprintf(name,32,"%s",n);
    return 0;
}

/* ---- POSIX rwlocks: errno results, not SCE codes ---- */
typedef int32_t (ABI *RwOne)(void **);
static int32_t posix_code(int32_t r) { return r ? (int32_t)((uint32_t)r & 0xffff) : 0; }
#define POSIX_RW(name,nid) static ABI int32_t posix_rw_##name(void **rw) { \
    return posix_code(((RwOne)runtime_rwlock_resolve(nid))(rw)); }
POSIX_RW(rdlock,"Ox9i0c7L5w0#libkernel")
POSIX_RW(wrlock,"mqdNorrB+gI#libkernel")
POSIX_RW(unlock,"+L98PIbGttk#libkernel")

/* ---- POSIX semaphores: -1 and errno on failure ---- */
#define SEM_VALUE_MAX 0x7fffffff
typedef struct { pthread_mutex_t lock; pthread_cond_t posted; int32_t value; } Semaphore;
static int32_t sem_fail(int error) { *runtime_errno()=error; return -1; }
static ABI int32_t posix_sem_init(Semaphore **sem, int32_t shared, uint32_t value) {
    (void)shared;
    if (value>SEM_VALUE_MAX) return sem_fail(E_INVAL);
    if (!sem) return 0;
    Semaphore *s=calloc(1,sizeof(*s));
    if (!s) return sem_fail(12); /* ENOMEM */
    pthread_mutex_init(&s->lock,NULL); pthread_cond_init(&s->posted,NULL);
    s->value=(int32_t)value;
    *sem=s;
    return 0;
}
static ABI int32_t posix_sem_destroy(Semaphore **sem) {
    if (!sem || !*sem) return sem_fail(E_INVAL);
    pthread_cond_destroy(&(*sem)->posted); pthread_mutex_destroy(&(*sem)->lock);
    free(*sem); *sem=NULL;
    return 0;
}
static ABI int32_t posix_sem_wait(Semaphore **sem) {
    if (!sem || !*sem) return sem_fail(E_INVAL);
    Semaphore *s=*sem;
    pthread_mutex_lock(&s->lock);
    while (!s->value) pthread_cond_wait(&s->posted,&s->lock);
    --s->value;
    pthread_mutex_unlock(&s->lock);
    return 0;
}
static ABI int32_t posix_sem_post(Semaphore **sem) {
    if (!sem || !*sem) return sem_fail(E_INVAL);
    Semaphore *s=*sem;
    pthread_mutex_lock(&s->lock);
    if (s->value==SEM_VALUE_MAX) { pthread_mutex_unlock(&s->lock); return sem_fail(E_OVERFLOW); }
    ++s->value;
    pthread_cond_signal(&s->posted);
    pthread_mutex_unlock(&s->lock);
    return 0;
}
static ABI int32_t posix_sem_getvalue(Semaphore **sem, int32_t *value) {
    if (!sem || !*sem) return sem_fail(E_INVAL);
    if (value) {
        pthread_mutex_lock(&(*sem)->lock);
        *value=(*sem)->value;
        pthread_mutex_unlock(&(*sem)->lock);
    }
    return 0;
}

/* ---- Dialogs the offline console never shows: opening fails, status stays idle ---- */
static ABI int32_t dialog_unavailable(void) { return (int32_t)0x80B80001; }
static ABI int32_t dialog_none(void) { return 0; }

/* ---- VoiceQoS (voice chat transport): endpoints exist, no packets ever arrive ---- */
static int32_t voice_next=1;
static ABI int32_t voiceqos_create(int32_t *out) {
    if (!out) return (int32_t)0x80A30002; /* SCE_VOICE_QOS_ERROR_INVALID_ARGUMENT */
    *out=__atomic_add_fetch(&voice_next,1,__ATOMIC_RELAXED);
    return 0;
}
static ABI int32_t voiceqos_connect(int32_t *out, int32_t local, int32_t remote) {
    (void)local; (void)remote;
    return voiceqos_create(out);
}
static ABI int32_t voiceqos_get_attr(int32_t id, int32_t attr, void *value, int32_t size) {
    (void)id; (void)attr;
    if (value && size>0) memset(value,0,(size_t)size);
    return 0;
}
static ABI int32_t voiceqos_read(int32_t connection, void *data, uint32_t *size) {
    (void)connection; (void)data;
    if (size) *size=0;
    return 0;
}

static const RuntimeExport exports[]={
    {"_nanosleep",kernel_nanosleep}, {"sceKernelSleep",kernel_sleep}, {"scePthreadGetname",thread_name},
    {"_sceKernelRtldThreadAtexitIncrement",ok_noop}, {"_sceKernelRtldThreadAtexitDecrement",ok_noop},
    {"_sceKernelSetThreadAtexitCount",ok_noop}, {"_sceKernelSetThreadAtexitReport",ok_noop},
    {"_sceKernelSetThreadDtors",ok_noop},
    {"sceKernelIsAddressSanitizerEnabled",ok_noop},
    {"sceKernelGetSanitizerMallocReplaceExternal",null_pointer},
    {"sceKernelGetSanitizerNewReplaceExternal",null_pointer},
    {"sceKernelInternalMemoryGetModuleSegmentInfo",not_found},
    {"pthread_rwlock_rdlock",posix_rw_rdlock}, {"pthread_rwlock_wrlock",posix_rw_wrlock},
    {"pthread_rwlock_unlock",posix_rw_unlock},
    {"sem_init",posix_sem_init}, {"sem_destroy",posix_sem_destroy}, {"sem_wait",posix_sem_wait},
    {"sem_post",posix_sem_post}, {"sem_getvalue",posix_sem_getvalue},
    {"sceInvitationDialogInitialize",ok_noop}, {"sceInvitationDialogTerminate",ok_noop},
    {"sceInvitationDialogOpenA",dialog_unavailable}, {"sceInvitationDialogUpdateStatus",dialog_none},
    {"sceInvitationDialogGetResultA",dialog_unavailable}, {"sceInvitationDialogClose",ok_noop},
    {"sceNpFriendListDialogInitialize",ok_noop}, {"sceNpFriendListDialogTerminate",ok_noop},
    {"sceNpFriendListDialogOpenA",dialog_unavailable}, {"sceNpFriendListDialogUpdateStatus",dialog_none},
    {"sceNpFriendListDialogGetResultA",dialog_unavailable},
    {"sceSigninDialogOpen",dialog_unavailable}, {"sceSigninDialogUpdateStatus",dialog_none},
    {"sceSigninDialogGetResult",dialog_unavailable},
    {"sceNpCommerceDialogGetResult",dialog_unavailable},
    {"sceNpTrophyShowTrophyList",ok_noop},
    {"sceSystemServiceShowDisplaySafeAreaSettings",ok_noop},
    /* Console features with no PC counterpart: accepted and ignored. */
    {"sceScreenShotEnable",ok_noop}, {"sceScreenShotDisable",ok_noop},
    {"sceScreenShotSetParam",ok_noop}, {"sceScreenShotSetOverlayImage",ok_noop},
    {"sceSharePlayInitialize",ok_noop}, {"sceSharePlaySetProhibition",ok_noop}, {"sceSharePlayTerminate",ok_noop},
    {"sceGameLiveStreamingEnableLiveStreaming",ok_noop}, {"sceGameLiveStreamingSetStandbyScreenResource",ok_noop},
    {"sceVideoRecordingSetInfo",ok_noop},
    {"sceVoiceQoSCreateLocalEndpoint",voiceqos_create}, {"sceVoiceQoSDeleteLocalEndpoint",ok_noop},
    {"sceVoiceQoSCreateRemoteEndpoint",voiceqos_create}, {"sceVoiceQoSDeleteRemoteEndpoint",ok_noop},
    {"sceVoiceQoSConnect",voiceqos_connect}, {"sceVoiceQoSDisconnect",ok_noop},
    {"sceVoiceQoSGetLocalEndpointAttribute",voiceqos_get_attr}, {"sceVoiceQoSSetLocalEndpointAttribute",ok_noop},
    {"sceVoiceQoSGetRemoteEndpointAttribute",voiceqos_get_attr}, {"sceVoiceQoSSetRemoteEndpointAttribute",ok_noop},
    {"sceVoiceQoSGetConnectionAttribute",voiceqos_get_attr},
    {"sceVoiceQoSReadPacket",voiceqos_read}, {"sceVoiceQoSWritePacket",ok_noop},
    /* Rudp (peer transport after matchmaking): the library starts; no context is ever created offline. */
    {"sceRudpInit",ok_noop}, {"sceRudpEnd",ok_noop}, {"sceRudpEnableInternalIOThread",ok_noop},
    {"sceRudpSetEventHandler",ok_noop},
};
uintptr_t runtime_extra_resolve(const char *name) { return RUNTIME_LOOKUP(exports,name); }
