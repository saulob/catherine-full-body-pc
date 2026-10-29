/* System modules and an offline AppContent provider, after Dragon's Crown Pro PC's runtime_content.c.
 * Every library the game imports is provided by the host runtime; no add-on content is installed, mounted,
 * downloaded or entitled. */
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

static unsigned module_refs[0x10000];
static unsigned initialized, lists;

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

static ABI int32_t content_init(const unsigned char *init, unsigned char *boot) {
    if (!init || !boot) return PARAMETER;
    if (initialized) return BUSY;
    /* Only the reserved-zero init parameter exists. */
    for (unsigned i=0;i<32;++i) if (init[i]) return PARAMETER;
    memset(boot,0,40); initialized=1;
    puts("Runtime: AppContent initialized; no add-on content installed");
    return 0;
}
static void require_initialized(void) {
    if (!initialized) { fputs("STOP: AppContent used before sceAppContentInitialize\n",stderr); exit(21); }
}
static ABI int32_t addon_list(uint32_t service, void *list, uint32_t capacity, uint32_t *hits) {
    require_initialized();
    if (service) { fputs("STOP: nonzero AppContent service label unsupported\n",stderr); exit(21); }
    if ((!capacity || !list) && !hits) return PARAMETER;
    if (hits) *hits=0;
    ++lists;
    return 0;
}
static ABI int32_t addon_mount(uint32_t service, const void *label, void *mount_point) {
    require_initialized();
    (void)service;
    return label && mount_point ? NOT_FOUND : PARAMETER;
}
static ABI int32_t addon_unmount(const void *mount_point) {
    require_initialized();
    return mount_point ? NOT_MOUNTED : PARAMETER;
}

static const RuntimeExport exports[]={
    {"sceSysmoduleLoadModule",module_load}, {"sceSysmoduleUnloadModule",module_unload},
    {"sceSysmoduleIsLoaded",module_loaded}, {"sceSysmoduleLoadModuleInternalWithArg",module_load_internal_arg},
    {"sceAppContentInitialize",content_init}, {"sceAppContentGetAddcontInfoList",addon_list},
    {"sceAppContentAddcontMount",addon_mount}, {"sceAppContentAddcontUnmount",addon_unmount},
};
uintptr_t runtime_content_resolve(const char *name) { return RUNTIME_LOOKUP(exports,name); }
void runtime_content_report(void) {
    printf("Runtime: AppContent initialized=%u, add-on list queries=%u\n",initialized,lists);
}
