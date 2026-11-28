/* System modules and an offline AppContent provider, after Dragon's Crown Pro PC's runtime_content.c.
 * Every library the game imports is provided by the host runtime. With Enable DLC Content on, the six add-ons whose
 * content is already in the game's archives are listed as installed; nothing is downloaded and no online entitlement
 * is reported. */
#include "runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define INVALID_ID ((int32_t)0x805a1000)
#define NOT_LOADED ((int32_t)0x805a1001)
#define PARAMETER ((int32_t)0x80d90002)
#define BUSY ((int32_t)0x80d90003)
#define NOT_MOUNTED ((int32_t)0x80d90004)
#define NOT_FOUND ((int32_t)0x80d90005)
#define APP_CONTENT_MODULE 0xb4
#define ADDCONT_INSTALLED 4u
#define ADDON_COUNT 6
#define DEBUG_CALLS 32

typedef struct { char data[17]; char padding[3]; } EntitlementLabel;
typedef struct { EntitlementLabel label; uint32_t status; } AddcontInfo;
typedef struct { char data[16]; } MountPoint;

/* dlc/DLC.bin of the supported builds' Base.cpk, in its order. The game counts an add-on as owned once it is listed,
 * mounts and "<mount>/<label>.txt" opens; it never reads the file (the packages hold a UTF-8 BOM). */
static const char kLabels[ADDON_COUNT][17] = {"DLCPLAYER0000000", "DLCCATHERINEV000", "DLCCATHERINEV001",
                                              "DLCCATHERINEV002", "DLCPERSONA5SPPLY", "DLCEROMEGANESP00"};
static const uint8_t kMarker[] = {0xef, 0xbb, 0xbf};

static unsigned module_refs[0x10000];
static unsigned initialized, lists, mounts, refused;
static size_t listed;
static int mounted[ADDON_COUNT];
static unsigned debug_calls;

static ABI int32_t module_load(uint16_t id) {
    if (!id) return INVALID_ID;
    if (module_refs[id]==UINT32_MAX) { fputs("STOP: module reference overflow\n",stderr); exit(21); }
    if (!module_refs[id]++) printf("Runtime: system module 0x%x loaded (host implementation)\n",id);
    return 0;
}
/* Internal modules (libSceFios2 asks for its helpers): nothing to load on the host. */
static ABI int32_t module_load_internal_arg(uint32_t id, uint64_t argc, const void *argv, uint32_t flags, int32_t *result) {
    (void)argc; (void)argv; (void)flags;
    if (result) *result=0;
    printf("Runtime: internal system module 0x%x loaded (host implementation)\n",id);
    return 0;
}
static ABI int32_t module_loaded(uint16_t id) {
    if (!id) return INVALID_ID;
    return module_refs[id] ? 0 : NOT_LOADED;
}
static ABI int32_t module_unload(uint16_t id) {
    const int32_t result=module_loaded(id);
    if (result) return result;
    if (!--module_refs[id] && id==APP_CONTENT_MODULE) initialized=0;
    return 0;
}

static void mount_name(size_t index, char *out, size_t size) { snprintf(out,size,"/addcont%zu",index); }

size_t runtime_content_enable_builtin(void) {
    if (initialized || listed) return listed;
    for (size_t i=0;i<ADDON_COUNT;++i) {
        char marker[64];
        mount_name(i,marker,sizeof(marker));
        snprintf(marker+strlen(marker),sizeof(marker)-strlen(marker),"/%s.txt",kLabels[i]);
        if (runtime_file_memory(marker,kMarker,sizeof(kMarker))) {
            printf("DLC content: %s could not be exposed\n",kLabels[i]);
            break;
        }
        listed=i+1;
    }
    return listed;
}

static void debug_call(const char *what, const char *label, int32_t result) {
    if (debug_calls>=DEBUG_CALLS) return;
    if (++debug_calls==DEBUG_CALLS) puts("DEBUG_SAULO AppContent: further calls are not logged");
    else printf("DEBUG_SAULO AppContent: %s%s%s -> 0x%x\n",what,label ? " " : "",label ? label : "",(unsigned)result);
}

static ABI int32_t content_init(const unsigned char *init, unsigned char *boot) {
    if (!init || !boot) return PARAMETER;
    if (initialized) return BUSY;
    /* Only the reserved-zero init parameter exists. */
    for (unsigned i=0;i<32;++i) if (init[i]) return PARAMETER;
    memset(boot,0,40); initialized=1;
    printf("Runtime: AppContent initialized; %zu add-on%s listed\n",listed,listed==1 ? "" : "s");
    return 0;
}
static void require_initialized(void) {
    if (!initialized) { fputs("STOP: AppContent used before sceAppContentInitialize\n",stderr); exit(21); }
}
static ABI int32_t addon_list(uint32_t service, AddcontInfo *list, uint32_t capacity, uint32_t *hits) {
    require_initialized();
    if (service) { fputs("STOP: nonzero AppContent service label unsupported\n",stderr); exit(21); }
    if ((!capacity || !list) && !hits) return PARAMETER;
    uint32_t count=(uint32_t)listed;
    if (list && capacity) {
        if (count>capacity) count=capacity;
        for (uint32_t i=0;i<count;++i) {
            memset(&list[i],0,sizeof(*list));
            memcpy(list[i].label.data,kLabels[i],16);
            list[i].status=ADDCONT_INSTALLED;
        }
    }
    if (hits) *hits=count;
    ++lists;
    debug_call(list ? "GetAddcontInfoList (entries)" : "GetAddcontInfoList (count)",NULL,(int32_t)count);
    return 0;
}
static int listed_index(const EntitlementLabel *label) {
    for (size_t i=0;i<listed;++i) if (!strncmp(kLabels[i],label->data,sizeof(kLabels[i]))) return (int)i;
    return -1;
}
static ABI int32_t addon_mount(uint32_t service, const EntitlementLabel *label, MountPoint *mount_point) {
    require_initialized();
    (void)service;
    if (!label || !mount_point) return PARAMETER;
    char name[18];
    snprintf(name,sizeof(name),"%.16s",label->data);
    const int index=listed_index(label);
    if (index<0) { ++refused; debug_call("AddcontMount (not listed)",name,NOT_FOUND); return NOT_FOUND; }
    if (mounted[index]) { debug_call("AddcontMount (already mounted)",name,BUSY); return BUSY; }
    mounted[index]=1;
    memset(mount_point,0,sizeof(*mount_point));
    mount_name((size_t)index,mount_point->data,sizeof(mount_point->data));
    ++mounts;
    debug_call("AddcontMount",name,0);
    return 0;
}
static ABI int32_t addon_unmount(const MountPoint *mount_point) {
    require_initialized();
    if (!mount_point) return PARAMETER;
    for (size_t i=0;i<listed;++i) {
        char guest[16];
        mount_name(i,guest,sizeof(guest));
        if (mounted[i] && !strncmp(mount_point->data,guest,sizeof(mount_point->data))) {
            mounted[i]=0;
            debug_call("AddcontUnmount",kLabels[i],0);
            return 0;
        }
    }
    debug_call("AddcontUnmount (not mounted)",NULL,NOT_MOUNTED);
    return NOT_MOUNTED;
}

static const RuntimeExport exports[]={
    {"sceSysmoduleLoadModule",module_load}, {"sceSysmoduleUnloadModule",module_unload},
    {"sceSysmoduleIsLoaded",module_loaded}, {"sceSysmoduleLoadModuleInternalWithArg",module_load_internal_arg},
    {"sceAppContentInitialize",content_init}, {"sceAppContentGetAddcontInfoList",addon_list},
    {"sceAppContentAddcontMount",addon_mount}, {"sceAppContentAddcontUnmount",addon_unmount},
};
uintptr_t runtime_content_resolve(const char *name) { return RUNTIME_LOOKUP(exports,name); }
void runtime_content_report(void) {
    printf("Runtime: AppContent initialized=%u, add-ons listed=%zu, list queries=%u, mounts=%u, refused mounts=%u\n",
           initialized,listed,lists,mounts,refused);
}
