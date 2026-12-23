#ifndef CFB_RUNTIME_H
#define CFB_RUNTIME_H
#include <stdint.h>
#include <stddef.h>
#ifdef _WIN32
#include "compat_win.h"
/* No signals on Windows: the exception handler resumes the thread in cfb_longjmp
 * (gpu/shim/cfb_toggles.h uses the same buffer type). */
typedef cfb_jmp_buf sigjmp_buf;
#define sigsetjmp(buffer, save) cfb_setjmp(buffer)
#else
#include <setjmp.h>
#endif
/* Recovery point for speculative guest memory reads on this thread (probe.c fault handler). */
extern __thread sigjmp_buf *runtime_fault_recover;
#define ABI __attribute__((sysv_abi))
typedef void (ABI *GuestCallback)(void);
void runtime_start(uint64_t capabilities);
uintptr_t runtime_resolve(const char *name, int is_data);
/* Who provides an import ("NID#library") once the runtime runs, without starting it: a lookup only. */
enum { RUNTIME_IMPORT_NONE, RUNTIME_IMPORT_HOST, RUNTIME_IMPORT_VIDEO_CORE };
int runtime_import_provider(const char *name, int is_data);
/* The import's symbol name from src/import_names.inc (the supported build's imports), or NULL. */
const char *runtime_import_symbol(const char *name);
void runtime_report(void);
void runtime_finalize(void *dso);
uintptr_t runtime_mutex_resolve(const char *name);
void runtime_mutex_report(void);
uintptr_t runtime_memory_resolve(const char *name);
void runtime_memory_report(void);
int runtime_memory_is_mapped(uintptr_t address, uint64_t size);
const char *runtime_import_name(const char *name);
uintptr_t runtime_rwlock_resolve(const char *name);
void runtime_rwlock_report(void);
void runtime_set_libc_tls(const void *data, uint64_t filesz, uint64_t memsz);
void runtime_set_module_tls(uint64_t module, const void *data, uint64_t filesz, uint64_t memsz);
void runtime_set_procparam(void *param);
void **runtime_application_heap_api(void);
uintptr_t runtime_thread_resolve(const char *name);
void runtime_thread_report(void);
void runtime_set_main_tls(const void *data, uint64_t filesz, uint64_t memsz, uint64_t align);
void runtime_thread_attach_main(void);
int32_t *runtime_errno(void);
uintptr_t runtime_sema_resolve(const char *name);
uintptr_t runtime_fiber_resolve(const char *name);
void runtime_fiber_report(void);
uint64_t runtime_fiber_switch_count(void); /* any thread */
uintptr_t runtime_audio_resolve(const char *name);
void runtime_audio_report(void);
uintptr_t runtime_platform_resolve(const char *name);
uintptr_t runtime_content_resolve(const char *name);
void runtime_content_report(void);
/* Lists the add-ons whose content the game's archives hold (Enable DLC Content); before AppContent starts. The
 * number listed. */
size_t runtime_content_enable_builtin(void);
uintptr_t runtime_zlib_resolve(const char *name);
void runtime_zlib_report(void);
uintptr_t runtime_extra_resolve(const char *name);
/* Online play for this process (runtime_online.cpp): reads the settings, the profile's online identity, the game build
 * folder and the gameplay configuration that decides who can play together. */
void runtime_online_configure(const char *settings_file, const char *user_dir, const char *build, int engine_hz, int dlc);
/* Starts presence once the game patches are applied, with the engine rate actually in effect. */
void runtime_online_start(int engine_hz);
int runtime_online_active(void);
/* The game is ending: leaves the room and closes the lobby link so the seat and the presence go at once. */
void runtime_online_leave(void);
/* Matching2, the P2P socket and the online score boards while Online play is on; 0 otherwise or for another import. */
uintptr_t runtime_online_resolve(const char *name);
void runtime_online_pump(void);
/* The initial user signed in as `online_id` (16 characters at most), the network connected at `ip` (host byte order).
 * Off: runtime_np_resolve answers nothing and runtime_services.c keeps the offline behaviour. */
void runtime_np_configure(int enabled, uint64_t account, const char *online_id, uint32_t ip);
int runtime_np_enabled(void);
int runtime_np_signed_in(void);
/* Called at the end of every sceNpCheckCallback while Online play is on. */
void runtime_np_set_pump(void (*pump)(void));
uintptr_t runtime_np_resolve(const char *name);
void runtime_set_language(int ps4_language);
void runtime_user_login(int player);
int runtime_user_player(int32_t user);
uintptr_t runtime_font_resolve(const char *name);
uintptr_t runtime_eventflag_resolve(const char *name);
/* The cfb.ini whose keyboard bindings the pad reads, once, at the first sample. */
void runtime_pad_set_settings(const char *settings_file);
/* Also receives the pad's connection and mapping log lines (tests). */
void runtime_pad_set_log_sink(void (*sink)(const char *line));
uintptr_t runtime_pad_resolve(const char *name);
/* Where player 1's directions came from since the previous call, by CFB_PAD_SOURCE_* (interface_probe.h). */
uint32_t runtime_pad_take_direction_sources(void);
void runtime_pad_report(void);
void runtime_sema_report(void);
unsigned runtime_sema_waiters(uint32_t id);
uintptr_t runtime_time_resolve(const char *name);
typedef struct { const char *name; void *function; } RuntimeExport;
#define RUNTIME_LOOKUP(table, nid) runtime_lookup(table, sizeof(table)/sizeof(*(table)), nid)
const char *runtime_symbol(const char *nid);
uintptr_t runtime_lookup(const RuntimeExport *table, size_t count, const char *nid);
uintptr_t runtime_kernel_resolve(const char *name);
uintptr_t runtime_file_resolve(const char *name);
uintptr_t runtime_services_resolve(const char *name);
/* Locates the start-up network check in the executable (src/msg_dialog.h); when it is not found uniquely every confirmation is refused. */
void runtime_msg_dialog_configure(const unsigned char *image, uint64_t size);
void runtime_msg_dialog_set_flow(const void *flow, const unsigned char *base); /* a CfbMsgDialogFlow in guest memory `base`; tests */
void runtime_file_report(void);
void runtime_file_configure(const char *app0, const char *user);
/* Told the guest and host path of each host file the guest opens (any thread, after the open succeeded). */
void runtime_file_set_open_observer(void (*observer)(const char *guest, const char *host));
int runtime_file_mount(const char *guest, const char *host);
void runtime_file_unmount(const char *guest);
/* Writes, seeks and opens for writing under a mount point that failed or were cut short since it was mounted. */
size_t runtime_file_failed_writes(const char *guest);
int runtime_file_translate(const char *guest, char *out, size_t size);
int64_t runtime_file_open(const char *path, int flags, int mode);
int64_t runtime_file_close(int fd);
int64_t runtime_file_read(int fd, void *buffer, uint64_t size);
int64_t runtime_file_pread(int fd, void *buffer, uint64_t size, int64_t offset);
int64_t runtime_file_write(int fd, const void *buffer, uint64_t size);
int64_t runtime_file_lseek(int fd, int64_t offset, int whence);
int64_t runtime_file_stat(const char *path, void *guest_stat);
int64_t runtime_file_fstat(int fd, void *guest_stat);
int64_t runtime_file_getdents(int fd, char *buffer, uint64_t size, int64_t *base);
typedef struct {
    uint64_t offset, size;
    const unsigned char *data;
    const char *label; /* optional: named once in the log when the guest first reads the patch */
} RuntimeFilePatch;
/* The guest sees `guest` as `length` bytes: the host file, zeros past its end, and the patches on top. The patches' data
 * is borrowed and must outlive the process. Before the guest starts only; -1 with nothing registered when the table is
 * full, the path already has one or a patch falls outside `length`. */
int runtime_file_overlay(const char *guest, uint64_t length, const RuntimeFilePatch *patches, size_t count);
/* A read-only file that exists only in memory (`data` borrowed for the process); before the guest starts only. */
int runtime_file_memory(const char *guest, const uint8_t *data, uint64_t length);
size_t runtime_file_overlay_count(void);
/* Drops the overlays registered after the first `count`, before the guest starts only. */
void runtime_file_overlay_truncate(size_t count);
void runtime_thread_keys_cleanup(void);
/* Cancellation points (runtime_thread.c). With `mutex` held, a blocking pthread_cond wait calls wait_enter, which
 * returns nonzero when a cancellation is already pending, then wait_end once the wait returned, and test_cancel once
 * it no longer holds runtime state. */
int runtime_thread_cancel_pending(void);
void runtime_thread_test_cancel(const char *point);
int runtime_thread_wait_enter(void *cond, void *mutex);
void runtime_thread_wait_end(void);
void runtime_thread_sleep_ns(uint64_t ns);
/* Hang diagnostics, kept without locks: what the calling guest thread waits on (the runtime object, or the guest
 * caller of a sleep) and the fiber it runs. `what` must be a string literal. */
void runtime_thread_wait_note(const char *what, const void *object);
void runtime_thread_wait_done(void);
void runtime_thread_note_fiber(const char *name);
/* One line per live fiber: where it last switched away, as guest return addresses (runtime_fiber.c). */
size_t runtime_fiber_format_parks(char *out, size_t size,
                                  int (*guest_location)(uintptr_t address, uint64_t *offset, int *moved));
/* One line per guest thread: host id, fiber, and its wait with how long it has lasted. Any thread, no locks. */
size_t runtime_thread_format_waits(char *out, size_t size, uint64_t now_ms,
                                   int (*guest_location)(uintptr_t address, uint64_t *offset, int *moved));
/* Guest-visible errno values are FreeBSD's. */
int32_t runtime_guest_errno(int host_errno);
void *runtime_low_map(size_t size, int prot);
#ifndef _WIN32
/* Stacks below 1 TiB with a guard page at the bottom; released stacks are reused. */
void *runtime_stack_acquire(size_t size);
void runtime_stack_release(void *stack, size_t size);
#endif
/* Windows: reserves the PS4 user address range as a placeholder (no-op elsewhere). */
void runtime_memory_reserve(void);
/* Creates the guest memory pool and commits a first page; nonzero when that fails. */
int runtime_memory_prepare(void);
/* Before runtime_memory_prepare: direct memory beside the retail size, in 2 MiB steps up to 4 GiB; 0 otherwise. */
int runtime_memory_set_direct_extra(uint64_t bytes);
/* Before guest code runs: the game sees the retail direct memory size again, as when no extra was asked for. */
void runtime_memory_hide_direct_extra(void);
uintptr_t runtime_rtc_resolve(const char *name);
const char *runtime_file_user_dir(void);
void runtime_savedata_configure(const char *title);
uintptr_t runtime_savedata_resolve(const char *name);
void runtime_savedata_report(void);
/* OrbisSaveDataParam (1328 bytes) of a save directory of the current title. */
#define RUNTIME_SAVE_PARAM_SIZE 1328
int runtime_savedata_param(int32_t user, const char *dir, void *param);
int runtime_savedata_icon(int32_t user, const char *dir, char *out, size_t size);
/* The save data directories mounted now. */
int runtime_savedata_active_mounts(void);
/* Nonzero while a save is mounted or was written a moment ago; the window waits for 0 before it closes. */
int runtime_savedata_pending(void);
void runtime_thread_attach_host(const char *name);
/* Name of a guest thread handle, or NULL when it is not a live thread. */
const char *runtime_thread_name(void *handle);
uint64_t runtime_memory_flexible_available(void);
/* Windows: in guest functions that keep data below rsp (the System V red zone), accesses that can
 * fault run with rsp 128 lower, so the exception frame of a GPU page-tracking fault cannot overwrite
 * that data (runtime_redzone.c). segments: {address, size, flags} triples, flag 1 = executable. */
uint64_t runtime_redzone_install(unsigned char *image, uint64_t size, const uint64_t *segments, uint64_t count);
/* After a handled GPU page-tracking fault, before the thread resumes. */
void runtime_redzone_after_fault(void *context);
/* 1 when rip is in a red-zone stub; *site (may be null) gets the guest offset it replaces. */
int runtime_redzone_site(uintptr_t rip, uint64_t *site);
#endif
