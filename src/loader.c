/* Native x86-64 loader: maps the prepared PS4 image and runs the original code on the host CPU. */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <inttypes.h>
#include <stdatomic.h>
#include "runtime.h"
#include "cfbgpu.h"
#include "cfb_gpu_probe.h"
#include "cfb_boot_format.h"
#include "cfb_launcher.h"
#include "cfb_instance.h"
#include "cfb_version.h"
#include "runtime_log.h"
#include "crash_report.h"
#include "hang_watchdog.h"
#include "isa_emulate.h"
#include "broken_pipe.h"
#include "startup_stage.h"
#include "trophies/trophy_runtime.h"
#include "frame_timing.h"
#include "engine_probe.h"
#include "game_timing.h"
#include "gameplay_probe.h"
#include "interface_probe.h"
#include "puzzle_log.h"
#include "jaguar_recip.h"
#include "timing_validation.h"
#include "render_resolution.h"
#include "skip_intro.h"
#include "cutscene_borders.h"
#include "exit_game.h"
#include "no_clothes.h"
#include "no_clothes_movie.h"
#include "native_text_ptbr.h"
#include "title_menu_ptbr.h"
#include "rapunzel_font_ptbr.h"
#include "movie_subtitles_ptbr.h"
#include "movie_overlay_ptbr.h"
#include "cfb_video_observer.h"
#include "cfb_ui_text.h"
#include "crash_dump.h"
#include <stddef.h>
#include <cpuid.h>
#if !defined(__x86_64__) || !defined(__GNUC__)
#error Catherine: Full Body PC requires x86-64 GCC or Clang (including MinGW).
#endif
#ifdef _WIN32
#include <windows.h>
#include <signal.h>
#else
#include <sys/mman.h>
#include <malloc.h>
#include <unistd.h>
#include <signal.h>
#include <ucontext.h>
#include <fcntl.h>
#include <dlfcn.h>
#include <execinfo.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <sys/utsname.h>
#include <SDL3/SDL_messagebox.h>
#endif

typedef struct { uint64_t address, size, flags; } Segment;
typedef struct { uint64_t target, kind, value, addend; } Reloc;
static char (*names)[128];
static uint64_t import_count;
static unsigned char *image;
static uint64_t image_bytes;
void runtime_online_native_menu_init(const char *build) __attribute__((weak));
void runtime_online_native_set_title_observer(void (*observer)(const char *, uint32_t, int, int)) __attribute__((weak));
const char *runtime_online_native_activity(void) __attribute__((weak));
void runtime_online_install_score_hook(const char *build) __attribute__((weak));
static const CfbEngineSites *engine_sites; /* verified before the image runs */
static size_t page_size;
typedef struct { uint64_t base, size, init, tls_address, tls_memsz, tls_filesz, tls_module; } LinkedModule;
static LinkedModule modules[CFB_BOOT_MAX_MODULES];
static uint64_t module_count;
static int entered_game;
static int gpu_enabled;
static uint64_t start_ms;
static const char *crash_game_build;
static char host_os[192] = "unknown";

static uint64_t monotonic_ms(void) {
#ifdef _WIN32
    return GetTickCount64();
#else
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000 + (uint64_t)now.tv_nsec / 1000000;
#endif
}
/* The port version, operating system and processor of this run, for bug reports. */
static void log_host(void) {
    char os[192] = "unknown", cpu[49] = "unknown";
#ifdef _WIN32
    typedef LONG (WINAPI *VersionQuery)(OSVERSIONINFOW *);
    OSVERSIONINFOW version = {.dwOSVersionInfoSize = sizeof(version)};
    VersionQuery query = (VersionQuery)(void *)GetProcAddress(GetModuleHandleA("ntdll.dll"), "RtlGetVersion");
    if (query && !query(&version))
        snprintf(os, sizeof(os), "Windows %lu.%lu.%lu", version.dwMajorVersion, version.dwMinorVersion, version.dwBuildNumber);
#else
    struct utsname host;
    char distribution[128] = "";
    FILE *release = fopen("/etc/os-release", "r");
    for (char line[256]; release && fgets(line, sizeof(line), release);)
        if (!strncmp(line, "PRETTY_NAME=", 12)) {
            const char *value = line + 12 + (line[12] == '"');
            snprintf(distribution, sizeof(distribution), "%.*s", (int)strcspn(value, "\"\n"), value);
            break;
        }
    if (release) fclose(release);
    if (!uname(&host))
        snprintf(os, sizeof(os), "%s %s%s%s", host.sysname, host.release, distribution[0] ? ", " : "", distribution);
#endif
    unsigned brand[12] = {0};
    if (__get_cpuid_max(0x80000000u, NULL) >= 0x80000004u) {
        for (unsigned leaf = 0; leaf < 3; ++leaf)
            __get_cpuid(0x80000002u + leaf, &brand[leaf * 4], &brand[leaf * 4 + 1], &brand[leaf * 4 + 2], &brand[leaf * 4 + 3]);
        const char *name = (const char *)brand;
        while (*name == ' ') ++name;
        if (*name) snprintf(cpu, sizeof(cpu), "%.48s", name);
    }
    snprintf(host_os, sizeof(host_os), "%s", os);
    printf("[run] Catherine: Full Body PC %s, %s\n[run] CPU %s\n", CFB_VERSION_STRING, os, cpu);
}

static void fail(const char *message) {
    fprintf(stderr, "ERROR: %s\n", message);
#ifdef _WIN32
    char line[512];
    snprintf(line, sizeof(line), "ERROR: %s\n", message);
    runtime_log_write_direct(line);
#endif
    exit(1);
}
#ifdef _WIN32
/* For failures after the GPU threads started: exit() would run destructors under them. */
static void fail_running(const char *message) {
    fprintf(stderr, "ERROR: %s\n", message);
    runtime_log_flush();
    char line[512];
    snprintf(line, sizeof(line), "ERROR: %s\n", message);
    runtime_log_write_direct(line);
    _exit(1);
}
#endif

static void log_ui(const char *line) { puts(line); }

static unsigned timing_groups=CFB_TIMING_DEFAULT;
/* Executable thunks: the timing thunks first, then the gameplay probe's. */
static uint8_t *thunk_page;
static uint8_t *probe_block;
static int probe_planned;
static int morph_planned;
static char probe_mode[160];
static int validation_engine_target;
static char timing_fingerprint[65];
/* CFB_DEV_TIMING_GROUPS ("default", "none", or group names from game_timing.h joined by +) isolates the
 * frame rate's timing corrections for a test run; read once at start-up, never offered in the launcher. */
static unsigned dev_timing_groups(void) {
    const char *text=getenv("CFB_DEV_TIMING_GROUPS");
    unsigned groups=CFB_TIMING_DEFAULT;
    if (text && *text && !cfb_timing_groups_parse(text,&groups)) {
        printf("Timing: CFB_DEV_TIMING_GROUPS=\"%s\" is not understood; the default corrections stay on\n",
               text);
        groups=CFB_TIMING_DEFAULT;
    }
    return groups;
}

#define THUNK_PAGE_BYTES 32768
static size_t round_page(size_t size);
/* Patched guest code reaches the thunks through absolute jumps, so the page may be anywhere. */
static uint8_t *executable_thunks(void) {
#ifdef _WIN32
    if (!thunk_page) thunk_page=VirtualAlloc(NULL,THUNK_PAGE_BYTES,MEM_RESERVE|MEM_COMMIT,PAGE_EXECUTE_READWRITE);
#else
    if (!thunk_page) {
        void *page=mmap(NULL,THUNK_PAGE_BYTES,PROT_READ|PROT_WRITE|PROT_EXEC,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
        thunk_page=page==MAP_FAILED ? NULL : page;
    }
#endif
    return thunk_page;
}
static void flush_code(void *code, size_t size) {
#ifdef _WIN32
    FlushInstructionCache(GetCurrentProcess(),code,size);
#else
    __builtin___clear_cache((char *)code,(char *)code+size);
#endif
}

/* The last bytes of the pool after the image hold the rate's per-frame factors, within rel32 reach of its code. */
static uint64_t timing_constants_offset(uint64_t size) {
    return (uint64_t)round_page((size_t)size)+CFB_NATIVE_TEXT_POOL-CFB_TIMING_CONSTANT_BYTES;
}

/* The timing corrections for `engine_hz`, with their thunks and constants built from the image as read. */
static int plan_timing(unsigned char *image, uint64_t size, const char *build, int engine_hz, CfbPatchSet *timing,
                       char *error, size_t error_size) {
    const CfbTimingSites *sites=cfb_timing_sites(build);
    uint8_t *page=executable_thunks();
    if (!page || !sites || !cfb_timing_build_thunks(page,(uint64_t)(uintptr_t)page,image,sites,
                                                    (uint64_t)(uintptr_t)cfb_timing_hold_action_step,engine_hz)) {
        snprintf(error,error_size,"no executable memory for the timing thunks");
        return 0;
    }
    const uint64_t constants=timing_constants_offset(size);
    cfb_timing_build_constants(image+constants,engine_hz);
    cfb_timing_ui_cells(page,(float *)(void *)(image+constants+CFB_TIMING_RATE_BYTES));
    const CfbTimingTarget target={engine_hz,(uint64_t)(uintptr_t)page,constants};
    return cfb_timing_plan_target(image,size,sites,timing_groups,&target,timing,error,error_size);
}

static int interface_planned, interface_clock;

/* The observation thunks share the timing page; at a higher rate the tween thunk and the ui-frames gates observe their
 * own sites. */
static void plan_interface_probe(const unsigned char *image, uint64_t size, int engine_hz, const uint64_t *targets,
                                 uint64_t nr, CfbPatchSet *patches) {
    char error[256]="";
    CfbPatchSet set;
    uint8_t *page=executable_thunks();
    const int tween=engine_hz==30 || !(timing_groups&CFB_TIMING_TWEENS);
    const int gates=engine_hz!=30 && (timing_groups&CFB_TIMING_UI_FRAMES);
    interface_planned=0;
    if (!page) snprintf(error,sizeof(error),"no executable memory for its thunks");
    else if (cfb_timing_build_observers(page,image) &&
             cfb_timing_plan_observers(image,size,(uint64_t)(uintptr_t)page,tween,gates,&set,error,sizeof(error)) &&
             cfb_patch_check_relocations(&set,targets,(size_t)nr,error,sizeof(error)) &&
             cfb_patch_merge(patches,&set,error,sizeof(error))) {
        flush_code(page+CFB_TIMING_OBSERVER_OFFSET,CFB_TIMING_UI_CALL_BYTES+CFB_UI_OBSERVED*CFB_TIMING_OBSERVER_BYTES);
        interface_planned=1;
        puts("Interface probe: menu input, cursor moves, transitions, title, options, saving, dialogs, popups, "
             "Autoplay panel and tutorial prompt observed");
        return;
    }
    printf("Interface probe: unavailable (%s)\n",error[0] ? error : "the observation thunks do not fit");
}

static void plan_gameplay_probe(const unsigned char *image, uint64_t size, const char *build, int engine_hz,
                                const uint64_t *targets, uint64_t nr, CfbPatchSet *patches) {
    char error[256]="", groups[192];
    probe_planned=0;
    morph_planned=0;
    const CfbProbeSites *sites=cfb_probe_sites(build);
    probe_block=executable_thunks() ? executable_thunks()+CFB_TIMING_TICK_THUNK_BYTES : NULL;
    const size_t action_offset=CFB_PROBE_BLOCK_BYTES+CFB_MORPH_THUNK_BYTES;
    CfbPatchSet set;
    const CfbProbeHooks hooks={(uint64_t)(uintptr_t)probe_block+action_offset,
                               (uint64_t)(uintptr_t)probe_block+action_offset+CFB_PROBE_ACTION_THUNK_BYTES,
                               (uint64_t)(uintptr_t)probe_block, (uint64_t)(uintptr_t)cfb_probe_action_step};
    _Static_assert(CFB_TIMING_TICK_THUNK_BYTES+CFB_PROBE_BLOCK_BYTES+CFB_MORPH_THUNK_BYTES+
                   CFB_PROBE_ACTION_BLOCK_BYTES<=THUNK_PAGE_BYTES,"executable thunk page");
    if (!probe_block) snprintf(error,sizeof(error),"no executable memory for its thunks");
    else if (sites && cfb_probe_plan(image,size,sites,&hooks,&set,error,sizeof(error)) &&
             cfb_probe_build_thunks(probe_block,(uint64_t)(uintptr_t)probe_block,image,sites) &&
             cfb_patch_check_relocations(&set,targets,(size_t)nr,error,sizeof(error)) &&
             cfb_patch_merge(patches,&set,error,sizeof(error))) {
        cfb_probe_build_action_thunks(probe_block+action_offset,image,sites);
        flush_code(probe_block,action_offset+CFB_PROBE_ACTION_BLOCK_BYTES);
        probe_planned=1;
        snprintf(probe_mode,sizeof(probe_mode),"%d FPS%s",engine_hz,engine_hz!=30 ? " " : "");
        if (engine_hz!=30) snprintf(probe_mode+strlen(probe_mode),sizeof(probe_mode)-strlen(probe_mode),"%s",
                                    cfb_timing_groups_text(timing_groups,groups,sizeof(groups)));
        puts("Gameplay probe: entry counters verified");
        plan_interface_probe(image,size,engine_hz,targets,nr,patches);
        if (engine_hz==30) {
            morph_planned = cfb_morph_plan(image,size,sites,probe_block+CFB_PROBE_BLOCK_BYTES,&set,error,sizeof(error)) &&
                            cfb_patch_check_relocations(&set,targets,(size_t)nr,error,sizeof(error)) &&
                            cfb_patch_merge(patches,&set,error,sizeof(error));
            if (morph_planned)
                flush_code(probe_block+CFB_PROBE_BLOCK_BYTES,CFB_MORPH_THUNK_BYTES);
            if (!morph_planned) printf("Native morph probe: unavailable (%s)\n",error);
        }
        return;
    } else if (!sites) snprintf(error,sizeof(error),"not a supported game build");
    printf("Gameplay probe: unavailable (%s)\n",error);
}

/* The puzzle capture goes into this log as sections (src/puzzle_log.h): each episode once its window closes, at the
 * periodic report; everything at the end of the session or at a hang; a lock-free note at a crash. One writer at a
 * time, each section in one write, so other threads' lines never land inside one. */
static atomic_flag puzzle_writer=ATOMIC_FLAG_INIT;
static unsigned puzzle_persisted;
enum { kPuzzleSectionsMax = 16 };
static int puzzle_started;
static char puzzle_text[393216];
static char puzzle_section[786432];
static uint8_t puzzle_fixture[65536];
static uint8_t puzzle_scratch[262144];

static int puzzle_writer_take(unsigned long spins) {
    for (unsigned long i=0; atomic_flag_test_and_set_explicit(&puzzle_writer,memory_order_acquire); ++i)
        if (i==spins) return 0;
    return 1;
}
static void puzzle_writer_drop(void) { atomic_flag_clear_explicit(&puzzle_writer,memory_order_release); }

/* At a hang the stream's lock may be held by a stopped thread: the hang path skips it (stdout is unbuffered). */
static void puzzle_emit(const char *text, size_t size, int at_hang) {
    if (!size) return;
#ifdef _WIN32
    if (at_hang) {
        _fwrite_nolock(text,1,size,stdout);
        return;
    }
#else
    if (at_hang) {
        for (size_t done=0; done<size;) {
            const ssize_t n=write(1,text+done,size-done);
            if (n<=0) break;
            done+=(size_t)n;
        }
        return;
    }
#endif
    fwrite(text,1,size,stdout);
    fflush(stdout);
}

static void puzzle_note_start(int engine_hz) {
    char layout[512];
    if (!cfb_probe_capture_layout(layout,sizeof(layout))) return;
    printf(CFB_PUZZLE_LOG_START "format %d | boot image SHA-256 %s | engine %d FPS | %s\n",CFB_PUZZLE_LOG_FORMAT,
           timing_fingerprint[0] ? timing_fingerprint : "unknown",engine_hz,layout);
    puzzle_started=1;
}

/* The writer is held. */
static void persist_completed_episodes(int at_hang) {
    unsigned completed=cfb_probe_capture_completed();
    if (completed>kPuzzleSectionsMax) completed=kPuzzleSectionsMax;
    while (puzzle_persisted<completed) {
        const unsigned e=puzzle_persisted++;
        const size_t text=cfb_probe_capture_episode_report(e,puzzle_text,sizeof(puzzle_text));
        const size_t fixture=cfb_probe_capture_episode_fixture(e,puzzle_fixture,sizeof(puzzle_fixture));
        size_t section=text && fixture ?
            cfb_puzzle_log_section(puzzle_section,sizeof(puzzle_section),"episode",e+1,puzzle_text,text,puzzle_text,text,
                                   puzzle_fixture,fixture,puzzle_scratch,sizeof(puzzle_scratch)) : 0;
        if (!section) {
            const int n=snprintf(puzzle_section,sizeof(puzzle_section),
                                 "PUZZLE CAPTURE: episode %u is not in this log (dropped from the rolling history, capture busy or too large)\n",
                                 e+1);
            section=n>0 ? (size_t)n : 0;
        }
        puzzle_emit(puzzle_section,section,at_hang);
    }
}

static void persist_puzzle_checkpoint(void) {
    if (!puzzle_started || !puzzle_writer_take(0)) return;
    persist_completed_episodes(0);
    puzzle_writer_drop();
}

/* The whole capture, losslessly, in the payload; the visible part shows the header and the episodes no checkpoint wrote
 * yet. 0 when nothing was captured. */
static size_t persist_whole_capture(const char *kind, unsigned index, int at_hang) {
    int header=snprintf(puzzle_text,sizeof(puzzle_text),"Boot image SHA-256 %s | engine %d FPS\n",timing_fingerprint,
                        validation_engine_target);
    if (header<0 || (size_t)header>=sizeof(puzzle_text)) return 0;
    const size_t report=cfb_probe_capture_report(puzzle_text+header,sizeof(puzzle_text)-(size_t)header);
    if (!report) return 0;
    const size_t text=(size_t)header+report;
    const size_t fixture=cfb_probe_capture_fixture(puzzle_fixture,sizeof(puzzle_fixture));
    /* The visible part is built after the payload text, in the free end of the same buffer. */
    char *visible=puzzle_text+text+1;
    const size_t room=sizeof(puzzle_text)-text-1;
    size_t shown=cfb_probe_capture_header(visible,room);
    if (puzzle_persisted && shown+1<room)
        shown+=(size_t)snprintf(visible+shown,room-shown,"Episodes 1 to %u: in the episode sections above\n",puzzle_persisted);
    const unsigned last=cfb_probe_capture_completed()+1;
    for (unsigned e=puzzle_persisted; e<=last && shown+1<room; ++e)
        shown+=cfb_probe_capture_episode_report(e,visible+shown,room-shown);
    const size_t section=cfb_puzzle_log_section(puzzle_section,sizeof(puzzle_section),kind,index,visible,shown,
                                                puzzle_text,text,puzzle_fixture,fixture,puzzle_scratch,
                                                sizeof(puzzle_scratch));
    puzzle_emit(puzzle_section,section,at_hang);
    return section;
}

static void preserve_puzzle_at_hang(void) {
    static unsigned hangs;
    if (!puzzle_started || !puzzle_writer_take(1u<<24)) return;
    persist_completed_episodes(1);
    const size_t written=persist_whole_capture("hang",++hangs,1);
    const int n=snprintf(puzzle_section,sizeof(puzzle_section),"PUZZLE CAPTURE: %s at hang report %u\n",
                         written ? "the whole capture written to this log" :
                                   "nothing written (nothing captured, or the capture stayed locked)",hangs);
    puzzle_emit(puzzle_section,n>0 ? (size_t)n : 0,1);
    puzzle_writer_drop();
}

/* Crash handler: no lock, allocation or compression; the episode sections already written stay valid. */
static void note_puzzle_at_crash(void) {
    static char note[16384], section[20480];
    if (!puzzle_started) return;
    const size_t length=cfb_probe_crash_note(puzzle_persisted,note,sizeof(note));
    const size_t written=cfb_puzzle_log_plain_section(section,sizeof(section),"crash",1,note,length,
                                                      "crash handler: the episodes above hold the encoded capture");
    if (written) fputs(section,stderr);
}

static void report_timing_validation(void) {
    static char actions[131072];
    char frame[2048], gameplay[1024];
    cfb_probe_stop();
    const int writer=puzzle_started && puzzle_writer_take(1u<<24);
    if (writer) persist_completed_episodes(0);
    if (!cfb_validation_finish(actions,sizeof(actions))) {
        if (writer) puzzle_writer_drop();
        return;
    }
    cfb_probe_session(gameplay,sizeof(gameplay));
    cfbgpu_timing_summary(frame,sizeof(frame),validation_engine_target);
    printf("\nTIMING VALIDATION\n%s\n%s\n%s",frame,gameplay,actions);
    if (writer) {
        const size_t written=persist_whole_capture("final",puzzle_persisted,0);
        if (written) {
            printf("PUZZLE CAPTURE: embedded in this log (final section, %u episodes written as they completed); "
                   "support and rendering unverified\n",puzzle_persisted);
            runtime_log_keep();
        } else if (puzzle_persisted) {
            puts("PUZZLE CAPTURE: the final section could not be written; the episode sections above hold the capture");
            runtime_log_keep();
        }
        puzzle_writer_drop();
    }
}

static uint64_t interface_ticks(void) { return cfb_timing_ui_clock(executable_thunks())->firsts; }

static int debug_report(double seconds, char *line, size_t size) {
    size_t at=0;
    persist_puzzle_checkpoint();
    if (cfb_timing_active() && cfb_timing_report(seconds,line,size)) at=strlen(line);
    if (cfb_probe_active() && at+2<size) {
        if (at) line[at++]='\n';
        line[at]=0;
        at+=cfb_probe_report(seconds,line+at,size-at);
    }
    if (interface_clock && at+2<size) {
        uint64_t recorded=0,rejected=0;
        if (at) line[at++]='\n';
        line[at]=0;
        at+=cfb_timing_ui_report(executable_thunks(),seconds,line+at,size-at);
        cfb_interface_probe_counts(&recorded,&rejected);
        if (at+2<size)
            at+=(size_t)snprintf(line+at,size-at,"; interface samples %" PRIu64 " recorded, %" PRIu64 " rejected",
                                 recorded,rejected);
        if (at>=size) at=size-1;
    }
    if (interface_planned && at+2<size) {
        const size_t start=at;
        if (at) line[at++]='\n';
        line[at]=0;
        const size_t written=cfb_interface_probe_report(seconds,line+at,size-at);
        if (!written) line[at=start]=0;
        else at+=written;
        if (at && line[at-1]=='\n') line[--at]=0;
    }
    return at>0;
}

static void protect(void *p, size_t size, unsigned flags);

static void *host_pages(size_t size) {
#ifdef _WIN32
    return VirtualAlloc(NULL,size,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE);
#else
    void *p=mmap(NULL,size,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
    return p==MAP_FAILED ? NULL : p;
#endif
}

static void free_host_pages(void *p, size_t size) {
    if (!p) return;
#ifdef _WIN32
    (void)size;
    VirtualFree(p,0,MEM_RELEASE);
#else
    munmap(p,size);
#endif
}

static enum { RECIP_HOST, RECIP_NATIVE, RECIP_PLANNED } recip_estimates;

/* The PS4's RSQRTPS/RCPPS results where the processor gives Intel's (jaguar_recip.h). */
static void plan_jaguar_recip(const unsigned char *image, uint64_t size, const char *build, const uint64_t *targets,
                              uint64_t nr, CfbPatchSet *patches) {
    char error[256]="";
    uint32_t rsqrt[4], rcp[4];
    const CfbRecipHost host=cfb_recip_host(rsqrt,rcp);
    recip_estimates=host==CFB_RECIP_HOST_JAGUAR ? RECIP_NATIVE : RECIP_HOST;
    if (host==CFB_RECIP_HOST_JAGUAR) {
        puts("CPU estimates: the processor's RSQRTPS/RCPPS give the PS4's (Jaguar) results; nothing to correct");
        return;
    }
    if (host==CFB_RECIP_HOST_UNKNOWN) {
        printf("CPU estimates: unknown RSQRTPS/RCPPS results (1.0 gives 0x%08x and 0x%08x), not corrected; vector "
               "normalization may differ from the PS4\n",rsqrt[0],rcp[0]);
        return;
    }
    const size_t table_bytes=2*(size_t)CFB_RECIP_TABLE_ENTRIES;
    const CfbRecipSite *sites=cfb_recip_sites(build);
    uint8_t *thunks=sites ? host_pages(CFB_RECIP_THUNK_BYTES) : NULL;
    uint8_t *tables=sites ? host_pages(table_bytes) : NULL;
    CfbPatchSet set={0};
    if (!sites) snprintf(error,sizeof(error),"not a supported game build");
    else if (!thunks || !tables) snprintf(error,sizeof(error),"no memory for its thunks");
    else {
        cfb_recip_expand(tables,tables+CFB_RECIP_TABLE_ENTRIES);
        if (cfb_recip_plan(image,size,sites,(uint64_t)(uintptr_t)image,thunks,(uint64_t)(uintptr_t)thunks,
                           (uint64_t)(uintptr_t)tables,(uint64_t)(uintptr_t)(tables+CFB_RECIP_TABLE_ENTRIES),&set,
                           error,sizeof(error)) &&
            cfb_patch_check_relocations(&set,targets,(size_t)nr,error,sizeof(error)) &&
            cfb_patch_merge(patches,&set,error,sizeof(error))) {
            protect(tables,table_bytes,4);
            protect(thunks,CFB_RECIP_THUNK_BYTES,1|4);
            recip_estimates=RECIP_PLANNED;
            printf("CPU estimates: Intel RSQRTPS/RCPPS results; the game's %d vector-math sites get the PS4's (Jaguar) "
                   "results\n",CFB_RECIP_SITE_COUNT);
            return;
        }
    }
    free_host_pages(thunks,CFB_RECIP_THUNK_BYTES);
    free_host_pages(tables,table_bytes);
    printf("CPU estimates: the PS4's RSQRTPS/RCPPS results are unavailable (%s); vector normalization may differ from "
           "the PS4\n",error);
}

/* The render resolution, Skip Intro and cutscene border changes for the image as read; a feature whose sites do
 * not verify, or whose bytes a relocation rewrites, is left off and the game runs as it was made. Returns the render
 * size the changes give. */
static const CfbResolution *plan_game_patches(const unsigned char *image, uint64_t size, const char *build,
                                              const char *settings_file, const Reloc *relocs, uint64_t nr,
                                              CfbPatchSet *patches, int *engine_hz) {
    char error[256]="";
    CfbPatchSet set;
    uint64_t *targets=calloc(nr ? nr : 1,sizeof(*targets));
    if (!targets) fail("allocation failed");
    for (uint64_t i=0;i<nr;++i) targets[i]=relocs[i].target;
    const CfbResolution *render=&cfb_resolutions[cfb_render_resolution(settings_file)];
    printf("Render resolution: requested %s\n",render->key);
    if (!cfb_resolution_plan(image,size,cfb_resolution_sites(build),render,(uint64_t)(uintptr_t)cfb_ui_screen_size,&set,
                             error,sizeof(error)) ||
        !cfb_patch_check_relocations(&set,targets,(size_t)nr,error,sizeof(error)) ||
        !cfb_patch_merge(patches,&set,error,sizeof(error))) {
        printf("Render resolution: %s is unavailable (%s); rendering at the native 1920x1080\n",render->key,error);
        render=&cfb_resolutions[0];
    } else if (!set.count) {
        puts("Render resolution: native 1920x1080");
    } else {
        const uint64_t growth=cfb_resolution_heap_growth(render->width,render->height);
        if (!runtime_memory_set_direct_extra(growth)) {
            printf("Render resolution: %s is unavailable (direct memory cannot grow); rendering at the native 1920x1080\n",
                   render->key);
            patches->count=0;
            render=&cfb_resolutions[0];
        } else {
            printf("Render resolution: %dx%d (%s); GPU heap %" PRIu64 " MiB (retail 2048); the 1920x1080 UI canvas "
                   "fills the %dx%d picture\n",render->width,render->height,render->key,(UINT64_C(2048)+(growth>>20)),
                   render->width,render->height);
        }
    }
    plan_jaguar_recip(image,size,build,targets,nr,patches);
    if (cfb_skip_intro(settings_file)) {
        if (!cfb_skip_intro_plan(image,size,cfb_skip_intro_sites(build),&set,error,sizeof(error)) ||
            !cfb_patch_check_relocations(&set,targets,(size_t)nr,error,sizeof(error)) ||
            !cfb_patch_merge(patches,&set,error,sizeof(error)))
            printf("Skip Intro: unavailable (%s); the logos and the opening movie play\n",error);
        else
            puts("Skip Intro: on; the start-up logos and the opening movie (mov150) are skipped");
    }
    if (cfb_remove_cutscene_borders(settings_file)) {
        if (!cfb_cutscene_borders_plan(image,size,cfb_cutscene_borders_sites(build),&set,error,sizeof(error)) ||
            !cfb_patch_check_relocations(&set,targets,(size_t)nr,error,sizeof(error)) ||
            !cfb_patch_merge(patches,&set,error,sizeof(error)))
            printf("Remove Cutscene Borders: unavailable (%s); cutscenes keep their black bars\n",error);
        else
            puts("Remove Cutscene Borders: on; real-time cutscenes and their fades use the whole picture");
    }
    printf("Frame rate: %s\n",cfb_frame_rate_label(settings_file));
    if (cfb_frame_timing_check(image,size,cfb_frame_timing_sites(build),error,sizeof(error)))
        puts("Frame timing: verified; the engine asks for 30 FPS, requests flip rate 1 each frame and steps its game "
             "processes once a frame");
    else
        printf("Frame timing: not verified (%s); presentation follows the game's own flip rate\n",error);
    const int requested=cfb_frame_rate_requested(settings_file);
    *engine_hz=30;
    if (!requested) {
        puts("Frame rate: Unlimited is not available: the timing corrections need a fixed engine rate; the game runs "
             "at the original 30 FPS");
    } else if (requested!=30) {
        CfbPatchSet timing;
        char groups[192];
        timing_groups=dev_timing_groups();
        if (!cfb_timing_rate_supported(requested))
            snprintf(error,sizeof(error),"no timing corrections for %d Hz",requested);
        if (!cfb_timing_rate_supported(requested) ||
            !cfb_frame_timing_plan_every_vblank(image,size,cfb_frame_timing_sites(build),&set,error,sizeof(error)) ||
            !plan_timing((unsigned char *)image,size,build,requested,&timing,error,sizeof(error)) ||
            !cfb_patch_merge(&set,&timing,error,sizeof(error)) ||
            !cfb_patch_check_relocations(&set,targets,(size_t)nr,error,sizeof(error)) ||
            !cfb_patch_merge(patches,&set,error,sizeof(error)))
            printf("Frame rate: %d FPS is unavailable (%s); the game runs at the original 30 FPS\n",requested,error);
        else {
            *engine_hz=requested;
            printf("Frame rate: %d FPS planned: a %d Hz vblank with flip rate 0, so the whole original engine frame "
                   "(task manager, app callback, scripts, render, fibers) runs %d times a second; authored timing stays "
                   "30 Hz; timing corrections: %s\n",requested,requested,requested,
                   cfb_timing_groups_text(timing_groups,groups,sizeof(groups)));
        }
    }
    plan_gameplay_probe(image,size,build,*engine_hz,targets,nr,patches);
    engine_sites=NULL;
    if (cfb_engine_check(image,size,cfb_engine_sites(build),error,sizeof(error))) {
        engine_sites=cfb_engine_sites(build);
        puts("Engine probe: verified; hang reports include the engine's frame state, GPU labels, job queues and fibers");
    } else {
        printf("Engine probe: unavailable (%s); hang reports show thread stacks only\n",error);
    }
    free(targets);
    return render;
}

/* Exit Game, the main menu's sixth row (src/exit_game.h): all of it or none. The menu must verify, no change may
 * overlap another feature's or a relocation, and the label must be made from the player's own files. */
static CfbExitGamePlan exit_plan;
static const CfbExitGameSites *exit_sites;
static size_t exit_overlay_mark;
static int plan_exit_game(const unsigned char *image, uint64_t size, const char *build, const char *settings_file,
                          const char *app0, const Reloc *relocs, uint64_t nr, const CfbPatchSet *others) {
    char error[256]="";
    exit_sites=cfb_exit_game_sites(build);
    uint64_t *targets=calloc(nr ? nr : 1,sizeof(*targets));
    if (!targets) fail("allocation failed");
    for (uint64_t i=0;i<nr;++i) targets[i]=relocs[i].target;
    cfb_exit_game_set_pt_br(cfb_text_language_is_pt_br(settings_file));
    CfbPatchSet scratch=*others;
    const int verified=app0 && cfb_exit_game_plan(image,size,exit_sites,&exit_plan,error,sizeof(error)) &&
                       cfb_exit_game_check_relocations(&exit_plan,targets,(size_t)nr,error,sizeof(error)) &&
                       cfb_patch_merge(&scratch,&exit_plan.patches,error,sizeof(error));
    free(targets);
    if (!verified) {
        printf("Exit Game: unavailable (%s); the main menu keeps its five rows\n",app0 ? error : "no game folder");
        if (app0) cfb_exit_game_art_install(settings_file,app0,0);
        return 0;
    }
    exit_overlay_mark=runtime_file_overlay_count();
    if (!cfb_exit_game_art_install(settings_file,app0,1)) {
        puts("Exit Game: the main menu keeps its five rows");
        return 0;
    }
    printf("Exit Game: main menu verified, %zu changes planned\n",exit_plan.patches.count);
    return 1;
}

/* After the relocations: the six-row table, then the code and message changes. */
static void apply_exit_game(unsigned char *image, uint64_t size, const char *settings_file, const char *app0) {
    char error[256]="";
    if (cfb_exit_game_write_table(image,size,exit_sites,(uint64_t)(uintptr_t)cfb_exit_game_title_entry) &&
        cfb_patch_apply(image,size,&exit_plan.patches,error,sizeof(error))) {
        cfb_exit_game_set_host(cfbgpu_request_close);
        cfb_exit_game_set_active(1);
        printf("Exit Game: %zu changes applied; the main menu has a sixth row\n",exit_plan.patches.count);
        return;
    }
    runtime_file_overlay_truncate(exit_overlay_mark);
    printf("Exit Game: not applied (%s); the main menu keeps its five rows\n",
           error[0] ? error : "the relocated menu table differs");
    cfb_exit_game_art_install(settings_file,app0,0);
}
static int g_ptbr_movie_overlay = 0;
static int g_no_clothes_movie_overlay = 0;
static void movie_open_observer(const char *guest, const char *host) {
    if (g_ptbr_movie_overlay) cfb_movie_overlay_ptbr_opened(guest, host);
    if (g_no_clothes_movie_overlay) cfb_no_clothes_movie_opened(guest, host);
}
static void movie_frame_observer(const void *decoder, uint8_t *luma, uint8_t *chroma, uint32_t pitch, uint32_t width,
                                 uint32_t height, int64_t pts) {
    if (g_ptbr_movie_overlay) cfb_movie_overlay_ptbr_frame(decoder, luma, chroma, pitch, width, height, pts);
    if (g_no_clothes_movie_overlay) cfb_no_clothes_movie_frame(decoder, luma, chroma, pitch, width, height, pts);
}
/* No Clothes (src/no_clothes.h): the geometry reader's table slot, after the relocations and once Online Play is known. */
static void install_no_clothes(unsigned char *image, uint64_t size, const char *build, const char *settings_file,
                               const char *app0) {
    char error[256]="";
    const int online=runtime_online_active(), enabled=cfb_no_clothes_setting(settings_file);
    cfb_no_clothes_set_online(online);
    cfb_no_clothes_set_enabled(enabled);
    if (!cfb_no_clothes_install(image,size,cfb_no_clothes_sites(build),(uint64_t)(uintptr_t)cfb_no_clothes_read_geometry,
                                error,sizeof(error))) {
        printf("No Clothes: unavailable (%s)\n",error);
        return;
    }
    printf("No Clothes: verified; %s%s\n",cfb_no_clothes_enabled() ? "On" : "Off",
           cfb_no_clothes_online_locked() ? " (locked by Online Play)" : "");
    if (enabled && !online) {
        if (app0) cfb_no_clothes_movie_configure(app0);
        g_no_clothes_movie_overlay = 1;
    }
}
static uint64_t read64(FILE *f) {
    unsigned char b[8];
    if (fread(b, 1, 8, f) != 8) fail("truncated boot file");
    uint64_t n = 0;
    for (int i = 7; i >= 0; --i) n = (n << 8) | b[i];
    return n;
}
static size_t round_page(size_t size) { return (size + page_size - 1) & ~(page_size - 1); }
static void *allocate(size_t size) {
    void *low=runtime_low_map(size,PROT_READ|PROT_WRITE);
    if (low) return low;
#ifdef _WIN32
    void *p = VirtualAlloc(NULL, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!p) fail("VirtualAlloc failed");
#else
    void *p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) fail("mmap failed");
#endif
    return p;
}
static void protect(void *p, size_t size, unsigned flags) {
#ifdef _WIN32
    DWORD old, mode = PAGE_NOACCESS;
    if (flags & 1) mode = (flags & 2) ? PAGE_EXECUTE_READWRITE : PAGE_EXECUTE_READ;
    else if (flags & 2) mode = PAGE_READWRITE;
    else if (flags & 4) mode = PAGE_READONLY;
    if (!VirtualProtect(p, size, mode, &old)) fail("VirtualProtect failed");
    FlushInstructionCache(GetCurrentProcess(), p, size);
#else
    int mode = ((flags & 4) ? PROT_READ : 0) | ((flags & 2) ? PROT_WRITE : 0) | ((flags & 1) ? PROT_EXEC : 0);
    if (mprotect(p, size, mode)) fail("mprotect failed");
#endif
}
static ABI __attribute__((noreturn)) void unresolved(uint32_t id, uintptr_t argument) {
    if (id >= import_count) fail("bad import trap index");
    printf("STOP: first unsupported PS4 import: %s (index %u)\n", names[id], id);
    printf("API: %s\n", runtime_import_name(names[id]));
    printf("Caller return offset: 0x%" PRIxPTR "; first argument: 0x%" PRIxPTR "\n",
           (uintptr_t)__builtin_return_address(0) - (uintptr_t)image, argument);
    uintptr_t caller=(uintptr_t)__builtin_return_address(0)-(uintptr_t)image;
    for (uint64_t m=0;m<module_count;++m)
        if (caller>=modules[m].base && caller-modules[m].base<modules[m].size)
            printf("Caller in linked module %" PRIu64 " (%s): +0x%" PRIxPTR "\n",m,m==0 ? "libc.prx" : "system module",caller-modules[m].base);
    runtime_report();
    puts(entered_game ? "Original guest entry instructions executed; game initialization is incomplete." :
                        "Native libc initialization is incomplete; game entry has not run.");
    runtime_log_flush();
    _exit(20); /* no destructors: GPU, audio and guest threads are still running */
}
#ifndef _WIN32
/* enter_on_stack(entry, arg0, arg1, stack_top): call entry(arg0,arg1) on a new stack. */
void enter_on_stack(void *entry, void *arg0, void *arg1, void *top);
__asm__(".text\n.globl enter_on_stack\nenter_on_stack:\n"
        " push %rbp\n mov %rsp,%rbp\n and $-16,%rcx\n mov %rcx,%rsp\n"
        " mov %rdi,%rax\n mov %rsi,%rdi\n mov %rdx,%rsi\n call *%rax\n"
        " mov %rbp,%rsp\n pop %rbp\n ret\n");
#endif
static ABI void guest_exit(void) { puts("Runtime: process finalizer callback reached"); }
static void log_cpu(void) {
    char sets[96];
    const IsaHostFeatures host=isa_host_features();
    if (isa_missing_sets(host,1,sets,sizeof(sets))) printf("CPU: emulating %s\n",sets);
    if (isa_missing_sets(host,0,sets,sizeof(sets))) printf("CPU: missing %s, which cannot be emulated\n",sets);
}
/* A CfbGraphicsCheck for the processor, which runs the game's PS4 (Jaguar) code directly. */
static int cpu_usable(char *cause, size_t cause_size, char *advice, size_t advice_size) {
    char missing[96];
    if (!isa_missing_sets(isa_host_features(),0,missing,sizeof(missing))) return 1;
    snprintf(cause,cause_size,"This processor lacks %s, which the game's PS4 code needs.",missing);
    snprintf(advice,advice_size,"The game needs an Intel Core 4th generation (Haswell), AMD FX or newer processor.");
    return 0;
}
static void describe_address(char *out, size_t size, uintptr_t address) {
    if (image && address-(uintptr_t)image<0x20000000) { snprintf(out,size,"guest offset 0x%" PRIxPTR,address-(uintptr_t)image); return; }
    uint64_t site=0;
    if (runtime_redzone_site(address,&site)) { snprintf(out,size,"guest offset 0x%" PRIx64 " (moved access)",site); return; }
#ifdef _WIN32
    HMODULE module=NULL;
    char name[MAX_PATH]="?";
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,(LPCSTR)address,&module) && module) {
        GetModuleFileNameA(module,name,sizeof(name));
        const char *base=strrchr(name,'\\');
        snprintf(out,size,"%s+0x%" PRIxPTR,base ? base+1 : name,address-(uintptr_t)module);
        return;
    }
#else
    /* File names only, as on Windows: no install or home folders. */
    Dl_info where;
    if (dladdr((void *)address,&where) && where.dli_fname && where.dli_fbase) {
        const char *base=strrchr(where.dli_fname,'/');
        snprintf(out,size,"%s+0x%" PRIxPTR "%s%s%s",base ? base+1 : where.dli_fname,address-(uintptr_t)where.dli_fbase,
                 where.dli_sname ? " (" : "",where.dli_sname ? where.dli_sname : "",where.dli_sname ? ")" : "");
        return;
    }
#endif
    snprintf(out,size,"%p",(void *)address);
}
static int guest_location(uintptr_t address, uint64_t *offset, int *moved) {
    *moved=0;
    if (image && address-(uintptr_t)image<0x20000000) { *offset=address-(uintptr_t)image; return 1; }
    return *moved=runtime_redzone_site(address,offset);
}
/* The watchdog's reads of guest memory: a page the game unmapped fails instead of faulting. */
static int read_guest(uint64_t address, void *out, size_t size, void *context) {
    (void)context;
#ifdef _WIN32
    SIZE_T got=0;
    return ReadProcessMemory(GetCurrentProcess(),(const void *)(uintptr_t)address,out,size,&got) && got==size;
#else
    struct iovec local={out,size}, remote={(void *)(uintptr_t)address,size};
    return process_vm_readv(getpid(),&local,1,&remote,1,0)==(ssize_t)size;
#endif
}

uint64_t cfb_guest_image_base(void) { return (uint64_t)(uintptr_t)image; }
uint64_t cfb_guest_image_size(void) { return image_bytes; }
static int engine_progress(uint64_t *frames) {
    int ok=0;
    if (engine_sites && image) *frames=cfb_engine_frame_count((uint64_t)(uintptr_t)image,engine_sites,read_guest,NULL,&ok);
    return ok;
}
static int engine_sample(CfbGpuEngineSample *out) {
    CfbEngineTick tick;
    if (!engine_sites || !image || !cfb_engine_tick((uint64_t)(uintptr_t)image,engine_sites,read_guest,NULL,&tick)) return 0;
    out->frame_count=tick.frame_count; out->flags=tick.flags; out->buffer=tick.buffer;
    out->labels_valid=tick.labels_valid; out->labels[0]=tick.labels[0]; out->labels[1]=tick.labels[1];
    memcpy(out->label_addresses,tick.label_addresses,sizeof(out->label_addresses));
    return 1;
}
static size_t guest_state(char *out, size_t size) {
    size_t at=runtime_thread_format_waits(out,size,0,guest_location);
    return at+runtime_fiber_format_parks(out+at,size-at,guest_location);
}
static size_t engine_state(char *out, size_t size) {
    if (!engine_sites || !image) return 0;
    static CfbEngineSnapshot snapshot; /* the watchdog thread only */
    cfb_engine_snapshot((uint64_t)(uintptr_t)image,engine_sites,read_guest,NULL,&snapshot);
    return cfb_engine_format(&snapshot,(uint64_t)(uintptr_t)image,image_bytes,out,size);
}
#ifdef _WIN32
static int fatal_reported;
static DWORD fatal_thread;
static EXCEPTION_POINTERS *fatal_info;
static void end_after_crash(void) {
    fputs("Crash: the process ends with exit code 3\n",stderr);
    runtime_log_flush();
    TerminateProcess(GetCurrentProcess(),3);
}
static LONG fatal_exception(EXCEPTION_POINTERS *info, const char *reason) {
    if (__atomic_exchange_n(&fatal_reported,1,__ATOMIC_ACQ_REL)) {
        /* A fault inside the report itself ends the process instead of waiting for itself; the dump is the first fault's. */
        if (__atomic_load_n(&fatal_thread,__ATOMIC_ACQUIRE)==GetCurrentThreadId()) {
            cfb_crash_dump_write(fatal_info,fatal_thread);
            end_after_crash();
        }
        Sleep(INFINITE);
    }
    fatal_info=info;
    __atomic_store_n(&fatal_thread,GetCurrentThreadId(),__ATOMIC_RELEASE);
    runtime_log_mark_crash();
    const EXCEPTION_RECORD *record=info->ExceptionRecord;
    const CONTEXT *c=info->ContextRecord;
    char where[MAX_PATH+64];
    static char header[4096];
    describe_address(where,sizeof(where),(uintptr_t)c->Rip);
    char fatal[768];
    snprintf(fatal,sizeof(fatal),"FATAL exception 0x%08lx at %p (%s) thread %lu\n",
             record->ExceptionCode,(void *)c->Rip,where,GetCurrentThreadId());
    CrashReport crash={0};
    crash.event="Windows unhandled exception";
    crash.reason=reason;
    crash.version=CFB_VERSION_STRING;
    crash.game_build=crash_game_build;
    crash.startup_stage=cfb_startup_stage_last();
    crash.uptime_ms=monotonic_ms()-start_ms;
    crash.code=record->ExceptionCode;
    crash.flags=record->ExceptionFlags;
    crash.address=(uintptr_t)record->ExceptionAddress;
    describe_address(where,sizeof(where),(uintptr_t)record->ExceptionAddress);
    crash.location=where;
    crash.parameter_count=record->NumberParameters;
    for (DWORD i=0;i<record->NumberParameters && i<CRASH_REPORT_MAX_PARAMETERS;++i) crash.parameters[i]=record->ExceptionInformation[i];
    crash.thread_id=GetCurrentThreadId();
    crash.process_id=GetCurrentProcessId();
    crash_report_format(&crash,header,sizeof(header));
    fputs(header,stderr);
    fprintf(stderr,"  rax=%016llx rbx=%016llx rcx=%016llx rdx=%016llx\n  rsi=%016llx rdi=%016llx rbp=%016llx rsp=%016llx\n",
            c->Rax,c->Rbx,c->Rcx,c->Rdx,c->Rsi,c->Rdi,c->Rbp,c->Rsp);
    if (gpu_enabled) {
        cfbgpu_note_fatal_fault();
        cfbgpu_dump_guest_writes(info);
    }
    /* Host frames from the unwind tables (optimized host code and system libraries keep no frame
     * pointers). Guest code has none: the walk stops there and the rbp chain below follows it. */
    {
        CONTEXT unwound=*c;
        ULONG_PTR stack_low=0, stack_high=0;
        GetCurrentThreadStackLimits(&stack_low,&stack_high);
        for (int depth=0; depth<40; ++depth) {
            const uintptr_t rip=(uintptr_t)unwound.Rip;
            const int guest=(image && rip-(uintptr_t)image<0x20000000) || runtime_redzone_site(rip,NULL);
            if (unwound.Rsp<stack_low || unwound.Rsp>=stack_high) break;
            if (guest && !depth) break;
            describe_address(where,sizeof(where),rip);
            fprintf(stderr,"  host #%d %s\n",depth,where);
            if (guest) break;
            DWORD64 module_base=0;
            PRUNTIME_FUNCTION function=RtlLookupFunctionEntry(unwound.Rip,&module_base,NULL);
            if (!function) {
                if (depth) break;
                /* A leaf function: its return address is on top of the stack. */
                DWORD64 ret=0; SIZE_T got=0;
                if (!ReadProcessMemory(GetCurrentProcess(),(void *)(uintptr_t)unwound.Rsp,&ret,sizeof(ret),&got) || got!=sizeof(ret)) break;
                unwound.Rip=ret; unwound.Rsp+=8;
                continue;
            }
            PVOID handler_data=NULL; DWORD64 establisher=0;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER,module_base,unwound.Rip,function,&unwound,&handler_data,&establisher,NULL);
            if (!unwound.Rip) break;
        }
    }
    /* Top stack words: after a call through a null pointer [rsp] is the caller's return address. */
    uintptr_t words[8];
    SIZE_T read=0;
    if (ReadProcessMemory(GetCurrentProcess(),(void *)c->Rsp,words,sizeof(words),&read) && read==sizeof(words))
        for (int i=0;i<8;++i) {
            describe_address(where,sizeof(where),words[i]);
            fprintf(stderr,"  [rsp+%02x] %016llx %s\n",i*8,(unsigned long long)words[i],where);
        }
    /* rbp chain (guest and host code keep frame pointers). */
    uintptr_t rbp=(uintptr_t)c->Rbp;
    for (int depth=0; depth<24 && rbp; ++depth) {
        uintptr_t frame[2];
        SIZE_T got=0;
        if (!ReadProcessMemory(GetCurrentProcess(),(void *)rbp,frame,sizeof(frame),&got) || got!=sizeof(frame) || frame[0]<=rbp) break;
        describe_address(where,sizeof(where),frame[1]);
        fprintf(stderr,"  #%d %s\n",depth,where);
        rbp=frame[0];
    }
    note_puzzle_at_crash();
    fputs(CRASH_REPORT_RULE,stderr);
    runtime_log_flush();
    runtime_log_write_direct(fatal);
    cfb_crash_dump_write(info,fatal_thread);
    end_after_crash();
    return EXCEPTION_CONTINUE_SEARCH;
}
static LONG CALLBACK vectored_fault(EXCEPTION_POINTERS *info) {
    const EXCEPTION_RECORD *record=info->ExceptionRecord;
    DWORD code=record->ExceptionCode;
    if (code==EXCEPTION_ACCESS_VIOLATION && record->NumberParameters>=2) {
        /* GPU page tracking (write-protected guest pages) is resolved first, except during a
         * speculative read: resolving a GPU page can wait for the GPU thread, which may wait for a
         * lock the reading worker holds. That fault takes the recovery path below. */
        if (gpu_enabled && !runtime_fault_recover) {
            /* The GPU handlers may fault on another tracked page a level or two deep; a bug there
             * would recurse until the stack runs out (a silent freeze). */
            static __thread int handler_depth;
            if (handler_depth>=8) return fatal_exception(info,"the GPU fault handler faulted inside itself 8 levels deep");
            ++handler_depth;
            const int handled=cfbgpu_handle_fault(info,(void *)record->ExceptionInformation[1]);
            --handler_depth;
            if (handled) {
                runtime_redzone_after_fault(info->ContextRecord);
                return EXCEPTION_CONTINUE_EXECUTION;
            }
        }
        if (runtime_fault_recover) {
            /* A speculative guest memory read (GPU draw preparation) faulted: the thread resumes
             * in cfb_longjmp, outside the exception dispatcher, back at its recovery point. */
            unsigned long long *buffer=*runtime_fault_recover;
            runtime_fault_recover=NULL;
            CONTEXT *c=info->ContextRecord;
            c->Rsp=((c->Rsp-128)&~(DWORD64)15)-40;
            c->Rcx=(DWORD64)(uintptr_t)buffer;
            c->Rdx=1;
            c->Rip=(DWORD64)(uintptr_t)cfb_longjmp;
            return EXCEPTION_CONTINUE_EXECUTION;
        }
    }
    if (code==EXCEPTION_ILLEGAL_INSTRUCTION && image && (uintptr_t)info->ContextRecord->Rip-(uintptr_t)image<0x20000000) {
        /* Jaguar's MOVBE and BMI1 trap on hosts without them; cpu_usable refuses the sets that cannot be emulated. */
        CONTEXT *c=info->ContextRecord;
        _Static_assert(offsetof(CONTEXT,R15)-offsetof(CONTEXT,Rax)==15*sizeof(DWORD64),"CONTEXT register order");
        uint64_t flags=c->EFlags;
        size_t length=isa_emulate((const uint8_t *)(uintptr_t)c->Rip,c->Rip,&c->Rax,&flags);
        if (length) {
            c->EFlags=(DWORD)flags;
            c->Rip+=length;
            return EXCEPTION_CONTINUE_EXECUTION;
        }
    }
    if (code==EXCEPTION_ACCESS_VIOLATION || code==EXCEPTION_ILLEGAL_INSTRUCTION || code==EXCEPTION_PRIV_INSTRUCTION ||
        code==EXCEPTION_STACK_OVERFLOW || code==EXCEPTION_INT_DIVIDE_BY_ZERO || code==EXCEPTION_DATATYPE_MISALIGNMENT) {
        /* Faults in guest code, the loader or the runtime end the process with a report; drivers
         * and system libraries may handle their own exceptions. */
        uintptr_t rip=(uintptr_t)info->ContextRecord->Rip;
        HMODULE self=GetModuleHandleA(NULL), module=NULL;
        int ours=(image && rip-(uintptr_t)image<0x20000000) ||
                 (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,(LPCSTR)rip,&module) && module==self) ||
                 !module;
        if (ours) return fatal_exception(info,NULL);
    }
    /* CFB_STRICT_HANDLES=1: a closed or invalid handle used anywhere is reported (diagnostics). */
    if (code==0xC0000008 /* STATUS_INVALID_HANDLE */) return fatal_exception(info,NULL);
    return EXCEPTION_CONTINUE_SEARCH;
}
static LONG WINAPI unhandled_fault(EXCEPTION_POINTERS *info) { return fatal_exception(info,NULL); }
/* abort() (an uncaught C++ exception, a failed library check), the C runtime's invalid-parameter
 * check and a pure virtual call end the process with 0xC0000409, which no exception handler sees:
 * the same report as a crash, from here. */
static void report_runtime_check(const char *why) {
    CONTEXT context;
    EXCEPTION_RECORD record;
    memset(&context,0,sizeof(context));
    memset(&record,0,sizeof(record));
    RtlCaptureContext(&context);
    record.ExceptionCode=0xC0000409;
    record.ExceptionAddress=(PVOID)(uintptr_t)context.Rip;
    EXCEPTION_POINTERS pointers={&record,&context};
    fatal_exception(&pointers,why);
}
static void on_abort(int signal_number) {
    (void)signal_number;
    report_runtime_check("abort() was called (an uncaught C++ exception or a failed library check)");
}
static void on_pure_call(void) { report_runtime_check("a pure virtual function was called"); }
/* Guest code reads its TCB with `mov rax, gs:[0]` (the boot image builder rewrote fs:[0]); on Windows
 * the displacement becomes the TEB TLS slot that holds the guest TCB (runtime_thread.c). */
uint32_t runtime_thread_tcb_offset(void);
static uint64_t patch_tcb_loads(const Segment *segments, uint64_t count) {
    uint32_t displacement=runtime_thread_tcb_offset();
    uint64_t patched=0;
    for (uint64_t s=0;s<count;++s) {
        if (!(segments[s].flags&1)) continue;
        unsigned char *start=image+segments[s].address, *end=start+segments[s].size;
        for (const unsigned char *at=start; (at=cfb_next_tcb_load(at,end)); at+=sizeof(CFB_TCB_LOAD)) {
            memcpy(start+(at-start)+CFB_TCB_LOAD_DISPLACEMENT,&displacement,4);
            ++patched;
        }
    }
    return patched;
}
#endif
#ifndef _WIN32
static void say_fault(const char *text) { ssize_t written_=write(2, text, strlen(text)); (void)written_; }
static int read_host(uintptr_t address, void *out, size_t size) {
    struct iovec local = {out, size}, remote = {(void *)address, size};
    return process_vm_readv(getpid(), &local, 1, &remote, 1, 0) == (ssize_t)size;
}
static atomic_int fatal_reported;
static atomic_int fatal_thread;
/* The same report as Windows' fatal_exception: header, registers, host frames, stack words, rbp chain, the puzzle
 * capture, then the minidump. The process is terminating: dladdr/snprintf are acceptable here. */
static void fatal_signal(int sig, siginfo_t *info, ucontext_t *uc, const char *reason) {
    const int self = (int)gettid();
    if (atomic_exchange(&fatal_reported, 1)) {
        /* A fault inside the report itself ends the process; other threads wait for the reporting one to end it. */
        if (atomic_load(&fatal_thread) == self) {
            runtime_log_flush();
            _exit(128 + sig);
        }
        for (;;) pause();
    }
    atomic_store(&fatal_thread, self);
    runtime_log_mark_crash();
    const uintptr_t rip = (uintptr_t)uc->uc_mcontext.gregs[REG_RIP];
    static char header[4096], where[512], line[640];
    describe_address(where, sizeof(where), rip);
    CrashReport crash = {0};
    crash.event = "Linux fatal signal";
    crash.reason = reason;
    crash.version = CFB_VERSION_STRING;
    crash.game_build = crash_game_build;
    crash.startup_stage = cfb_startup_stage_last();
    crash.uptime_ms = monotonic_ms() - start_ms;
    crash.signal = sig;
    crash.signal_code = info->si_code;
    crash.address = rip;
    crash.location = where;
    crash.has_referenced_address = sig != SIGABRT;
    crash.referenced_address = (uintptr_t)info->si_addr;
    crash.thread_id = (uint64_t)self;
    crash.process_id = (uint64_t)getpid();
    { ssize_t written_=write(2, header, crash_report_format(&crash, header, sizeof(header))); (void)written_; }
    const greg_t *r = uc->uc_mcontext.gregs;
    snprintf(line, sizeof(line), "  rax=%016llx rbx=%016llx rcx=%016llx rdx=%016llx\n  rsi=%016llx rdi=%016llx rbp=%016llx rsp=%016llx\n",
             (unsigned long long)r[REG_RAX], (unsigned long long)r[REG_RBX], (unsigned long long)r[REG_RCX],
             (unsigned long long)r[REG_RDX], (unsigned long long)r[REG_RSI], (unsigned long long)r[REG_RDI],
             (unsigned long long)r[REG_RBP], (unsigned long long)r[REG_RSP]);
    say_fault(line);
    if (gpu_enabled) {
        cfbgpu_note_fatal_fault();
        cfbgpu_dump_guest_writes(uc);
    }
    /* Host frames from the unwind tables through the signal frame; guest code has none and ends the walk. */
    void *frames[40];
    const int depth = backtrace(frames, 40);
    for (int i = 2; i < depth; ++i) {
        uint64_t offset = 0;
        int moved = 0;
        if (guest_location((uintptr_t)frames[i], &offset, &moved)) break;
        describe_address(where, sizeof(where), (uintptr_t)frames[i]);
        snprintf(line, sizeof(line), "  host #%d %s\n", i - 2, where);
        say_fault(line);
    }
    /* Top stack words: after a call through a null pointer [rsp] is the caller's return address. */
    uintptr_t words[8];
    if (read_host((uintptr_t)r[REG_RSP], words, sizeof(words)))
        for (int i = 0; i < 8; ++i) {
            describe_address(where, sizeof(where), words[i]);
            snprintf(line, sizeof(line), "  [rsp+%02x] %016llx %s\n", i * 8, (unsigned long long)words[i], where);
            say_fault(line);
        }
    /* rbp chain (guest and host code keep frame pointers). */
    uintptr_t rbp = (uintptr_t)r[REG_RBP];
    for (int i = 0; i < 24 && rbp; ++i) {
        uintptr_t frame[2];
        if (!read_host(rbp, frame, sizeof(frame)) || frame[0] <= rbp) break;
        describe_address(where, sizeof(where), frame[1]);
        snprintf(line, sizeof(line), "  #%d %s\n", i, where);
        say_fault(line);
        rbp = frame[0];
    }
    note_puzzle_at_crash();
    say_fault(CRASH_REPORT_RULE);
    runtime_log_flush();
    cfb_crash_dump_write_fault(uc, sig, info->si_code, info->si_addr, (unsigned long)self);
    say_fault("Crash: the process ends with exit code ");
    snprintf(line, sizeof(line), "%d\n", 128 + sig);
    say_fault(line);
    runtime_log_flush();
    _exit(128 + sig);
}
static void fault(int sig, siginfo_t *info, void *context) {
    /* GPU page tracking (write-protected guest pages) is resolved first, except during a speculative
     * read (see vectored_fault). The handler runs with SA_NODEFER: it may fault on another tracked page a level or
     * two deep, as on Windows; a bug there would otherwise recurse until the stack runs out. */
    if (gpu_enabled && sig == SIGSEGV && !runtime_fault_recover) {
        static __thread int handler_depth;
        if (handler_depth >= 8) fatal_signal(sig, info, context, "the GPU fault handler faulted inside itself 8 levels deep");
        ++handler_depth;
        const int handled = cfbgpu_handle_fault(context, info->si_addr);
        --handler_depth;
        if (handled) return;
    }
    /* A speculative guest memory read (runtime_memory.c) failed: resume its recovery point. */
    if ((sig == SIGSEGV || sig == SIGBUS) && runtime_fault_recover) {
        sigjmp_buf *recover = runtime_fault_recover;
        runtime_fault_recover = NULL;
        sigset_t unblock;
        sigemptyset(&unblock);
        sigaddset(&unblock, sig);
        pthread_sigmask(SIG_UNBLOCK, &unblock, NULL);
        siglongjmp(*recover, 1);
    }
    /* Jaguar's MOVBE and BMI1 trap on hosts without them; cpu_usable refuses the sets that cannot be emulated. */
    if (sig == SIGILL && image) {
        static const int order[16] = {REG_RAX, REG_RCX, REG_RDX, REG_RBX, REG_RSP, REG_RBP, REG_RSI, REG_RDI,
                                      REG_R8, REG_R9, REG_R10, REG_R11, REG_R12, REG_R13, REG_R14, REG_R15};
        ucontext_t *state = context;
        uint64_t gpr[16];
        for (int i = 0; i < 16; ++i) gpr[i] = (uint64_t)state->uc_mcontext.gregs[order[i]];
        uint64_t at = (uint64_t)state->uc_mcontext.gregs[REG_RIP], flags = (uint64_t)state->uc_mcontext.gregs[REG_EFL];
        size_t length = at - (uintptr_t)image < 0x20000000 ? isa_emulate((const uint8_t *)(uintptr_t)at, at, gpr, &flags) : 0;
        if (length) {
            for (int i = 0; i < 16; ++i) state->uc_mcontext.gregs[order[i]] = (greg_t)gpr[i];
            state->uc_mcontext.gregs[REG_EFL] = (greg_t)flags;
            state->uc_mcontext.gregs[REG_RIP] = (greg_t)(at + length);
            return;
        }
    }
    fatal_signal(sig, info, context,
                 sig == SIGABRT ? "abort() was called (an uncaught C++ exception or a failed library check)" : NULL);
}
#endif
#ifndef _WIN32
/* Watchdog: dump RIP and the rbp frame chain of every thread (guest offsets
 * when inside the image). Reads use process_vm_readv so bad frames cannot fault. */
static uintptr_t exe_base;
static void write_hex(char *out, uint64_t v) {
    const char digits[] = "0123456789abcdef";
    for (int i = 0; i < 16; ++i) out[i] = digits[(v >> (60 - i * 4)) & 15];
}
static void dump_frames(ucontext_t *uc) {
    char line[] = "  tid=0000000000000000 rip=0000000000000000 image-relative=0000000000000000 host-relative=0000000000000000\n";
    uintptr_t rip=(uintptr_t)uc->uc_mcontext.gregs[REG_RIP], rbp=(uintptr_t)uc->uc_mcontext.gregs[REG_RBP];
    uint64_t tid=(uint64_t)gettid();
    /* First argument register: the lock address when a thread waits on a futex. */
    char arg[]="  tid=0000000000000000 rdi=0000000000000000\n";
    write_hex(arg+6,tid); write_hex(arg+27,(uint64_t)uc->uc_mcontext.gregs[REG_RDI]);
    { ssize_t written_=write(2,arg,sizeof(arg)-1); (void)written_; }
    for (int depth=0; depth<24; ++depth) {
        write_hex(line+6,tid); write_hex(line+27,rip); write_hex(line+59,rip-(uintptr_t)image); write_hex(line+90,rip-exe_base);
        { ssize_t written_=write(2,line,sizeof(line)-1); (void)written_; }
        uintptr_t frame[2];
        struct iovec local={frame,sizeof(frame)}, remote={(void *)rbp,sizeof(frame)};
        if (!rbp || process_vm_readv(getpid(),&local,1,&remote,1,0)!=(ssize_t)sizeof(frame)) break;
        if (frame[0]<=rbp) break;
        rbp=frame[0]; rip=frame[1];
    }
}
static void thread_dump(int sig, siginfo_t *info, void *context) { (void)sig; (void)info; dump_frames(context); }
static void watchdog(int sig, siginfo_t *info, void *context) {
    (void)info;
    runtime_log_mark_crash();
    const char head[]="STOP: watchdog timeout; thread stacks:\n";
    { ssize_t written_=write(2,head,sizeof(head)-1); (void)written_; }
    dump_frames(context);
    int dir=open("/proc/self/task",O_RDONLY|O_DIRECTORY);
    char buffer[4096];
    long n;
    pid_t self=gettid();
    while (dir>=0 && (n=syscall(SYS_getdents64,dir,buffer,sizeof(buffer)))>0)
        for (long at=0; at<n;) {
            struct { uint64_t ino; int64_t off; unsigned short reclen; unsigned char type; char name[]; } *d=(void *)(buffer+at);
            pid_t tid=(pid_t)strtol(d->name,NULL,10);
            if (tid>0 && tid!=self) { syscall(SYS_tgkill,getpid(),tid,SIGUSR2); usleep(20000); }
            at+=d->reclen;
        }
    usleep(100000);
    runtime_log_flush();
    _exit(128 + sig);
}
#endif
/* param.sfo lookup: string or integer value of key, 0 when absent. */
static int sfo_value(const char *path, const char *key, char *text, size_t text_size, uint32_t *number) {
    FILE *f=fopen(path,"rb");
    if (!f) return 0;
    unsigned char data[65536];
    size_t n=fread(data,1,sizeof(data),f); fclose(f);
    if (n<20 || memcmp(data,"\0PSF",4)) return 0;
    uint32_t keys, values, count;
    memcpy(&keys,data+8,4); memcpy(&values,data+12,4); memcpy(&count,data+16,4);
    for (uint32_t i=0;i<count && 20+i*16+16<=n;++i) {
        const unsigned char *e=data+20+i*16;
        uint16_t key_offset, format; uint32_t length, offset;
        memcpy(&key_offset,e,2); memcpy(&format,e+2,2); memcpy(&length,e+4,4); memcpy(&offset,e+12,4);
        if (keys+key_offset>=n || values+offset+length>n || strcmp((const char *)data+keys+key_offset,key)) continue;
        if (format==0x0404 && number && length>=4) { memcpy(number,data+values+offset,4); return 1; }
        if (text && text_size) {
            size_t copy=length<text_size-1 ? length : text_size-1;
            memcpy(text,data+values+offset,copy); text[copy]=0;
        }
        return 1;
    }
    return 0;
}
static int mapped(Segment *segments, uint64_t count, uint64_t address, uint64_t bytes) {
    for (uint64_t i = 0; i < count; ++i)
        if (address >= segments[i].address && bytes <= segments[i].size &&
            address - segments[i].address <= segments[i].size - bytes) return 1;
    return 0;
}
static const char *command_line(int argc, char **argv) {
#ifdef _WIN32
    (void)argc; (void)argv;
    return GetCommandLineA();
#else
    static char line[4096];
    size_t used=0;
    for (int i=0;i<argc && used<sizeof(line)-1;++i)
        used+=(size_t)snprintf(line+used,sizeof(line)-used,"%s%s",i ? " " : "",argv[i]);
    return line;
#endif
}
/* The launcher's unsupported-build diagnostics look imports up as the runtime will; nothing is started. */
static int import_provider(const char *name, int is_data) {
    cfbgpu_register_symbols();
    switch (runtime_import_provider(name,is_data)) {
    case RUNTIME_IMPORT_HOST: return CFB_IMPORT_HOST;
    case RUNTIME_IMPORT_VIDEO_CORE: return CFB_IMPORT_VIDEO_CORE;
    }
    return CFB_IMPORT_NONE;
}
int main(int argc, char **argv) {
#ifdef _WIN32
    /* The current directory leaves the DLL search path: every DLL the game ships lies beside it. */
    SetDllDirectoryW(L"");
#endif
    start_ms = monotonic_ms();
    setvbuf(stdout, NULL, _IONBF, 0);
    /* The launcher's graphics card probe, in a process of its own so that a driver that hangs or crashes cannot take the
       launcher with it. Nothing else starts. */
    if (argc == 3 && !strcmp(argv[1], CFB_GPU_PROBE_OPTION)) return cfb_gpu_probe_child(argv[2]);
    /* tools\build.ps1: the launcher's boot image builder on a prepared game folder, without starting anything. */
    if (argc == 4 && !strcmp(argv[1], "--prepare-image")) {
        char error[1024];
        if (cfb_build_boot_image(argv[2], argv[3], error, sizeof(error))) {
            fprintf(stderr, "Boot image failed: %s\n", error);
            return 1;
        }
        printf("Boot image written to %s\n", argv[3]);
        return 0;
    }
    /* Headless installation from the player's package: the launcher's installer, with progress on stdout. */
    if (argc == 3 && !strcmp(argv[1], "--install")) {
        static CfbPaths paths;
        const CfbPathRequest request={NULL,NULL,NULL,NULL};
        if (!cfb_resolve_paths(&request,&paths)) {
            fprintf(stderr, "Install failed: %s\n", paths.error[0] ? paths.error : "cannot locate the game folders");
            return 1;
        }
        /* Installing moves the active build, which every other test instance would then follow. */
        const char *pinned=getenv("CFB_GAME_BUILD");
        if (pinned && *pinned) {
            fprintf(stderr, "Install failed: CFB_GAME_BUILD pins the game build, so installing is off\n");
            return 1;
        }
        char detail[1024] = "";
        if (cfb_install_game(argv[2], paths.app0, paths.image_dir, detail, sizeof(detail))) {
            fprintf(stderr, "Install failed: %s\n", detail);
            return 1;
        }
        printf("Ready: %s\n", paths.app0);
        return 0;
    }
    /* Headless installation check: the launcher's readiness check, without a window or the game. */
    if (argc == 4 && !strcmp(argv[1], "--check-game")) {
        char detail[1024] = "";
        if (!cfb_check_game(argv[2], argv[3], detail, sizeof(detail))) {
            fprintf(stderr, "Game files: not ready: %s\n", detail);
            return 1;
        }
        CfbGameBuild build = {0};
        if (cfb_game_build(argv[3], &build)) printf("Game files: ready: %s\n", build.label);
        else printf("Game files: ready\n");
        return 0;
    }
#ifndef _WIN32
    /* Keep host heap objects handed to the guest (thread handles, TLS) in the
       non-PIE brk heap, i.e. below 1 TiB: the guest packs pointers into 40 bits. */
    mallopt(M_ARENA_MAX,1);
    mallopt(M_MMAP_THRESHOLD,32*1024*1024);
#endif
    /* The PS4 user range must stay free of host allocations (GPU driver, heaps). */
    runtime_memory_reserve();
#ifdef _WIN32
    /* The guest TCB needs one of the 64 TEB TLS slots before DLLs (Vulkan drivers) take them. */
    runtime_thread_tcb_offset();
#endif
    int cpu_only = 0, strict_imports = 0, check_imports = 0;
    unsigned timeout_seconds = 0;
    int skip_launcher = 0, force_launcher = 0, game_child = 0;
    const char *boot=NULL, *app0=NULL, *user_dir=NULL, *logs_dir=NULL, *log_file=NULL, *launcher_renderer=NULL;
    int first_option = 1;
    if (argc > 1 && strncmp(argv[1], "--", 2)) { boot = argv[1]; first_option = 2; }
    for (int i = first_option; i < argc; ++i) {
        if (!strcmp(argv[i], "--cpu-only")) cpu_only = 1;
        else if (!strcmp(argv[i], "--strict-imports")) strict_imports = 1;
        else if (!strcmp(argv[i], "--check-imports")) check_imports = 1;
        else if (!strcmp(argv[i], "--app0") && i+1<argc) app0=argv[++i];
        else if (!strcmp(argv[i], "--user") && i+1<argc) user_dir=argv[++i];
        else if (!strcmp(argv[i], "--logs") && i+1<argc) logs_dir=argv[++i];
        else if (!strcmp(argv[i], "--log") && i+1<argc) log_file=argv[++i];
        else if (!strcmp(argv[i], "--cfb-skip-launcher")) skip_launcher = 1;
        else if (!strcmp(argv[i], "--launcher")) force_launcher = 1;
        else if (!strcmp(argv[i], "--cfb-game")) game_child = 1;
        else if (!strcmp(argv[i], "--launcher-renderer")) {
            if (i+1>=argc || !cfb_launcher_renderer_known(argv[i+1])) {
                fprintf(stderr, "--launcher-renderer needs one of: auto|software\n");
                return 1;
            }
            launcher_renderer=argv[++i];
        }
        else if (!strcmp(argv[i], "--timeout") && i+1<argc) timeout_seconds=(unsigned)strtoul(argv[++i],NULL,10);
        else {
            fprintf(stderr, "Unknown option: %s\nUsage: %s [boot.bin] [--cpu-only] [--strict-imports] [--check-imports] [--app0 dir] [--user dir] [--logs dir] [--log file] [--cfb-skip-launcher] [--launcher] [--launcher-renderer auto|software] [--timeout seconds]\n", argv[i], argv[0]);
            return 1;
        }
    }
    static CfbPaths paths;
    const CfbPathRequest request={boot,app0,user_dir,logs_dir};
    if (!cfb_resolve_paths(&request,&paths)) fail(paths.error[0] ? paths.error : "cannot locate the game folders");
    boot=paths.boot; app0=paths.app0; user_dir=paths.user_dir;
    static char settings_file[4200];
    snprintf(settings_file,sizeof(settings_file),"%s/cfb.ini",user_dir);
    char log_path[4200]="";
    static char log_folder[4200];
    snprintf(log_folder,sizeof(log_folder),"%s",paths.logs_dir);
    /* The game process started by the launcher continues the launcher's log. */
    int log_started = game_child && log_file && runtime_log_continue(log_file,log_path,sizeof(log_path));
    if (!log_started) log_started = runtime_log_start(paths.logs_dir,log_file,log_path,sizeof(log_path));
    if (log_started) {
        time_t now=time(NULL);
        char stamp[32];
        strftime(stamp,sizeof(stamp),"%Y-%m-%dT%H:%M:%S",localtime(&now));
        printf("[run] %s\n[run] %s\n[run] log %s\n[run] prepared root %s\n",stamp,command_line(argc,argv),log_path,app0);
        log_host();
        log_cpu();
        cfb_startup_stage(CFB_STARTUP_LOG_READY,NULL);
        atexit(runtime_log_flush);
        runtime_log_set_detailed(cfb_detailed_logging(settings_file));
        runtime_log_install_cleanup();
        if (!cfb_logs_directory(paths.logs_dir,log_path,log_folder,sizeof(log_folder)))
            snprintf(log_folder,sizeof(log_folder),"%s",paths.logs_dir);
    } else {
        log_path[0]=0;
        fprintf(stderr,"Cannot create the log %s\n",log_file ? log_file : paths.logs_dir);
    }
    if (game_child) puts("Launcher: game process started for overlay programs");
    if (!cpu_only && !check_imports && !game_child) {
        CfbGraphicsCheck check_graphics=cpu_usable;
        CfbLauncherConfig launcher={app0,paths.image_dir,user_dir,settings_file,log_folder,skip_launcher,force_launcher,check_graphics,
                                    log_path[0] ? log_path : NULL,launcher_renderer,1};
        cfb_set_import_registry(import_provider,runtime_import_symbol);
        CfbLauncherResult launched=cfb_launcher_run(&launcher);
        runtime_log_set_detailed(cfb_detailed_logging(settings_file));
        if (cfb_launcher_keep_log()) runtime_log_keep();
        if (launched==CFB_LAUNCHER_QUIT) { runtime_log_mark_clean_exit(); exit(0); }
        if (launched==CFB_LAUNCHER_BLOCKED) exit(1);
        if (launched==CFB_LAUNCHER_GAME_STARTED) {
            /* The game process appends to this log: nothing here may write to it once it runs. */
            puts("Launcher: the game process continues this log");
            runtime_log_flush();
            runtime_log_release();
            exit(cfb_resume_game_process() ? 0 : 1);
        }
        cfb_startup_stage(CFB_STARTUP_GAME_FILES,NULL);
    }
    if (!check_imports) {
        char cause[160], advice[160], message[330];
        if (!cpu_usable(cause,sizeof(cause),advice,sizeof(advice))) {
            snprintf(message,sizeof(message),"%s %s",cause,advice);
            fail(message);
        }
        cfb_startup_stage(CFB_STARTUP_PROCESSOR,NULL);
    }
    if (!cfb_resolve_paths(&request,&paths)) fail(paths.error[0] ? paths.error : "cannot locate the game folders");
    boot=paths.boot; app0=paths.app0;
    CfbGameBuild game_build;
    const int known_build=cfb_game_build(paths.image_dir,&game_build);
    printf("CFB: game build %s\n",known_build ? game_build.label : "not a supported build");
    if (known_build) {
        crash_game_build=game_build.label;
        cfb_startup_stage(CFB_STARTUP_GAME_BUILD,game_build.label);
    }
    const char *pinned_build=getenv("CFB_GAME_BUILD");
    if (pinned_build && *pinned_build) {
        if (!known_build || strcmp(pinned_build,game_build.folder)) {
            char message[256];
            snprintf(message,sizeof(message),"CFB_GAME_BUILD is %s but the game image is %s",pinned_build,
                     known_build ? game_build.folder : "not a supported build");
            fail(message);
        }
        printf("CFB: game build pinned by CFB_GAME_BUILD\n");
    }
    if (*cfb_instance_label())
        printf("Instance: %s, user folder %s, logs %s\n",cfb_instance_label(),user_dir ? user_dir : "user",
               paths.logs_dir[0] ? paths.logs_dir : "default");
    runtime_pad_set_settings(settings_file);
    runtime_set_language(cfb_text_language(settings_file));
    cfb_ui_text_load_language(settings_file);
    if (app0) {
        runtime_file_configure(app0, user_dir ? user_dir : "user");
        char sfo[4096], id[16]="";
        snprintf(sfo,sizeof(sfo),"%s/sce_sys/param.sfo",app0);
        if (sfo_value(sfo,"INSTALL_DIR_SAVEDATA",id,sizeof(id),NULL) || sfo_value(sfo,"TITLE_ID",id,sizeof(id),NULL))
            runtime_savedata_configure(id);
        trophy_runtime_configure(app0, user_dir ? user_dir : "user", cfb_text_language_is_pt_br(settings_file));
        const int dlc=cfb_dlc_content(settings_file,paths.image_dir);
        if (dlc)
            printf("DLC content: built-in content entries exposed: %zu\n",runtime_content_enable_builtin());
        /* Before the imports are bound: Online play decides which NP, Matching2 and socket functions the game gets. */
        if (!check_imports)
            runtime_online_configure(settings_file,user_dir ? user_dir : "user",known_build ? game_build.folder : NULL,
                                     cfb_frame_rate_engine_hz(settings_file),dlc);
        /* Before anything of the game is read: its textures and messages are loaded once and kept. */
        if (!check_imports) cfb_controller_prompts_install(settings_file,app0,known_build ? game_build.label : NULL);
    }
    cfbgpu_register_kernel();
#ifdef _WIN32
    SYSTEM_INFO system_info; GetSystemInfo(&system_info); page_size = system_info.dwPageSize;
    const int dumps = cfb_crash_dump_install();
    AddVectoredExceptionHandler(1, vectored_fault);
    SetUnhandledExceptionFilter(unhandled_fault);
    signal(SIGABRT, on_abort);
    _set_purecall_handler(on_pure_call);
    cfb_startup_stage(CFB_STARTUP_CRASH_HANDLER,dumps ? "minidumps next to the log" : "no minidumps");
    if (getenv("CFB_STRICT_HANDLES")) {
        PROCESS_MITIGATION_STRICT_HANDLE_CHECK_POLICY strict={0};
        strict.RaiseExceptionOnInvalidHandleReference=1;
        strict.HandleExceptionsPermanentlyEnabled=1;
        if (!SetProcessMitigationPolicy(ProcessStrictHandleCheckPolicy,&strict,sizeof(strict)))
            fprintf(stderr,"CFB_STRICT_HANDLES: policy not set (%lu)\n",GetLastError());
    }
    (void)timeout_seconds; /* no watchdog on Windows */
#else
    page_size = (size_t)sysconf(_SC_PAGESIZE);
    const int dumps = cfb_crash_dump_install();
    struct sigaction sa = {0}; sa.sa_sigaction = fault; sa.sa_flags = SA_SIGINFO|SA_NODEFER;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, NULL); sigaction(SIGILL, &sa, NULL); sigaction(SIGBUS, &sa, NULL);
    sigaction(SIGABRT, &sa, NULL); /* abort(): an uncaught C++ exception or a failed library check */
    { void *warm[1]; (void)backtrace(warm, 1); } /* loads libgcc_s now, not in the handler */
    Dl_info self_info;
    if (dladdr((void *)main,&self_info)) exe_base=(uintptr_t)self_info.dli_fbase;
    struct sigaction dump = {0}; dump.sa_sigaction = thread_dump; dump.sa_flags = SA_SIGINFO|SA_RESTART;
    sigemptyset(&dump.sa_mask); sigaction(SIGUSR2, &dump, NULL);
    struct sigaction alarm_action = {0}; alarm_action.sa_sigaction = watchdog; alarm_action.sa_flags = SA_SIGINFO;
    sigemptyset(&alarm_action.sa_mask); sigaction(SIGALRM, &alarm_action, NULL);
    ignore_broken_pipe();
    alarm(timeout_seconds); /* 0 disables the watchdog */
    cfb_startup_stage(CFB_STARTUP_CRASH_HANDLER,dumps ? "minidumps next to the log" : "no minidumps");
#endif
    FILE *f = fopen(boot, "rb");
    if (!f) fail("cannot open boot file; install the game from the launcher first");
    char magic[8];
    if (fread(magic, 1, 8, f) != 8 || memcmp(magic, "CFBBOOT1", 8)) fail("bad boot file signature");
    uint64_t size = read64(f), entry = read64(f), ns = read64(f), nr = read64(f);
    import_count = read64(f);
    uint64_t capabilities = read64(f);
    if (capabilities & ~UINT64_C(1)) fail("unknown runtime capabilities");
    runtime_start(strict_imports ? 0 : capabilities);
    cfb_startup_stage(CFB_STARTUP_RUNTIME,NULL);
    if (!size || size > CFB_BOOT_MAX_IMAGE || entry >= size || !ns || ns > CFB_BOOT_MAX_SEGMENTS ||
        nr > CFB_BOOT_MAX_RELOCATIONS || import_count > CFB_BOOT_MAX_IMPORTS)
        fail("boot file limits exceeded");
    int native_libc=!strict_imports && (capabilities&1);
    uint64_t main_tls[4]={0};
    uint64_t nb=0,procparam=0;
    uint64_t *bindings=calloc(import_count ? import_count : 1,sizeof(*bindings));
    uint64_t *binding_kinds=calloc(import_count ? import_count : 1,sizeof(*binding_kinds));
    if (!bindings || !binding_kinds) fail("allocation failed");
    procparam=read64(f);
    for (int i=0;i<4;++i) main_tls[i]=read64(f);
    module_count=read64(f);
    if (!module_count || module_count>sizeof(modules)/sizeof(*modules)) fail("invalid module count");
    for (uint64_t m=0;m<module_count;++m) {
        LinkedModule *x=&modules[m];
        x->base=read64(f); x->size=read64(f); x->init=read64(f); x->tls_address=read64(f);
        x->tls_memsz=read64(f); x->tls_filesz=read64(f); x->tls_module=read64(f);
    }
    nb=read64(f);
    if (main_tls[1]>main_tls[2] || main_tls[2]>1024*1024 || main_tls[0]>size ||
        main_tls[1]>size-main_tls[0] || (main_tls[3] & (main_tls[3]-1)) || main_tls[3]>4096)
        fail("invalid eboot TLS metadata");
    for (uint64_t m=0;m<module_count;++m) {
        LinkedModule *x=&modules[m];
        if (x->base>=size || !x->size || x->size>size-x->base || x->init<x->base || x->init-x->base>=x->size ||
            (x->tls_module && (x->tls_address>=size || x->tls_memsz>size-x->tls_address || x->tls_memsz>1024*1024 ||
                               x->tls_filesz>x->tls_memsz || x->tls_module<2 || x->tls_module>7)))
            fail("invalid linked module metadata");
    }
    if (nb>import_count) fail("invalid binding count");
    for (uint64_t i=0;i<nb;++i) {
        uint64_t index=read64(f),address=read64(f),kind=read64(f);
        int inside=0;
        for (uint64_t m=0;m<module_count;++m)
            if (address>=modules[m].base && address-modules[m].base<modules[m].size) inside=1;
        if (index>=import_count || !inside || (kind!=1 && kind!=2) || bindings[index]) fail("invalid native binding");
        bindings[index]=address; binding_kinds[index]=kind;
    }
    Segment *segments = calloc(ns, sizeof(*segments));
    Reloc *relocs = calloc(nr ? nr : 1, sizeof(*relocs));
    names = calloc(import_count ? import_count : 1, sizeof(*names));
    if (!segments || !relocs || !names) fail("allocation failed");
    for (uint64_t i = 0; i < ns; ++i) {
        segments[i].address = read64(f);
        segments[i].size = read64(f);
        segments[i].flags = read64(f);
        if (segments[i].address > size || segments[i].size > size - segments[i].address ||
            segments[i].address % page_size || segments[i].flags > 7) fail("bad segment");
    }
    if (fread(names, 128, import_count, f) != import_count) fail("truncated import names");
    for (uint64_t i = 0; i < import_count; ++i)
        if (!memchr(names[i], 0, 128)) fail("unterminated import name");
    for (uint64_t i = 0; i < nr; ++i) {
        relocs[i].target = read64(f);
        relocs[i].kind = read64(f);
        relocs[i].value = read64(f);
        relocs[i].addend = read64(f);
        if (!mapped(segments, ns, relocs[i].target, 8) || relocs[i].kind > 2 ||
            (relocs[i].kind && relocs[i].value >= import_count) ||
            (relocs[i].kind != 2 && relocs[i].addend) || relocs[i].addend >= page_size) fail("bad relocation");
    }
    for (uint64_t m=0;m<module_count;++m)
        if (!mapped(segments,ns,modules[m].init,1) || (modules[m].tls_module && !mapped(segments,ns,modules[m].tls_address,modules[m].tls_memsz)))
            fail("unmapped module metadata");
    if (module_count && !mapped(segments,ns,procparam,64)) fail("unmapped procparam");
    for (uint64_t i=0;i<import_count;++i) {
        if (!bindings[i]) continue;
        if (!mapped(segments,ns,bindings[i],1)) fail("unmapped native export");
        if (binding_kinds[i]==1) {
            int executable=0;
            for (uint64_t s=0;s<ns;++s)
                if ((segments[s].flags&1) && bindings[i]>=segments[s].address &&
                    bindings[i]-segments[s].address<segments[s].size) executable=1;
            if (!executable) fail("native function is not executable");
        }
    }
    image = allocate(round_page(size) + CFB_NATIVE_TEXT_POOL);
    image_bytes = size;
    if (fread(image, 1, size, f) != size || fgetc(f) != EOF) fail("incorrect memory image size");
    fclose(f);
    if (known_build && !cpu_only && !check_imports)
        cfb_game_image_fingerprint(image,(size_t)size,timing_fingerprint);
    cfb_startup_stage(CFB_STARTUP_BOOT_IMAGE,NULL);
    /* Before the guest memory pool exists, which a larger GPU heap grows; no relocation touches the changed bytes. */
    CfbPatchSet game_patches={0};
    int engine_hz=30;
    const CfbResolution *render=plan_game_patches(image,size,known_build ? game_build.key : NULL,settings_file,relocs,nr,
                                                  &game_patches,&engine_hz);
    if (!check_imports) runtime_msg_dialog_configure(image,(size_t)size);
    const int exit_planned=!cpu_only && !check_imports && known_build &&
                           plan_exit_game(image,size,game_build.key,settings_file,app0,relocs,nr,&game_patches);
    if (runtime_memory_prepare()) {
#ifdef _WIN32
        MessageBoxW(NULL,L"Catherine: Full Body could not reserve or commit guest memory. Freeing virtual memory or disk space for the page file may help. Your saved data has not been opened.",
                    L"Catherine: Full Body - memory unavailable",MB_OK|MB_ICONERROR);
#else
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR,"Catherine: Full Body - memory unavailable",
                                 "Catherine: Full Body could not reserve guest memory. Closing other programs or freeing "
                                 "swap space may help. Your saved data has not been opened.",NULL);
#endif
        fail("guest memory unavailable before starting GPU or game threads");
    }
    cfb_startup_stage(CFB_STARTUP_GUEST_MEMORY,NULL);
    if (!cpu_only && !cfbgpu_available()) puts("GPU: no video core in this build; running CPU-side only");
    else if (!cpu_only) {
        char title[128]="Catherine: Full Body", serial[16]="UNKNOWN", sfo[4096];
        uint32_t attributes=0;
        snprintf(sfo,sizeof(sfo),"%s/sce_sys/param.sfo",app0 ? app0 : ".");
        sfo_value(sfo,"TITLE",title,sizeof(title),NULL);
        sfo_value(sfo,"TITLE_ID",serial,sizeof(serial),NULL);
        sfo_value(sfo,"ATTRIBUTE",NULL,0,&attributes);
        uint64_t sdk=0;
        if (procparam) memcpy(&sdk,image+procparam+16,8); /* procparam: size, magic, count, sdk_version */
        CfbGpuConfig gpu={title,serial,user_dir,settings_file,(uint32_t)sdk,attributes,1920,1080};
        gpu_enabled=1; /* page tracking starts while the rasterizer registers guest memory */
        if (cfbgpu_init(&gpu)) fail("GPU initialization failed");
        trophy_runtime_set_notice_sink(cfbgpu_trophy_notice);
        printf("GPU: window and Vulkan presenter ready; SDK 0x%08x, %u HLE symbols\n",(unsigned)sdk,cfbgpu_symbol_count());
        cfb_startup_stage(CFB_STARTUP_GPU_READY,NULL);
        const HangWatchdogConfig watchdog={cfbgpu_native_window(),log_folder,log_path[0] ? log_path : NULL,CFB_VERSION_STRING,
                                           crash_game_build,host_os,start_ms,cfbgpu_presented_frames,guest_location,
                                           engine_sites ? engine_progress : NULL,cfbgpu_vblank_count,
                                           engine_sites ? engine_state : NULL,guest_state,preserve_puzzle_at_hang};
        hang_watchdog_start(&watchdog);
        if (engine_sites) cfbgpu_set_engine_probe(engine_sample);
    }
    unsigned char *traps = allocate(round_page((import_count + 1) * 32));
    unsigned char *data_traps = allocate((import_count + 1) * page_size);
    protect(data_traps, (import_count + 1) * page_size, 0);
    for (uint64_t i = 0; i < import_count; ++i) {
        unsigned char *t = traps + i * 32;
        /* SysV: mov edi, index; movabs rax, handler; jmp rax. No fake return values. */
        uint32_t index = (uint32_t)i;
        uintptr_t handler = (uintptr_t)unresolved;
        t[0] = 0x48; t[1] = 0x89; t[2] = 0xfe; /* mov rsi,rdi: preserve arg0 */
        t[3] = 0xbf; memcpy(t + 4, &index, 4);
        t[8] = 0x48; t[9] = 0xb8; memcpy(t + 10, &handler, 8);
        t[18] = 0xff; t[19] = 0xe0;
    }
    printf("Boot image: %" PRIu64 " bytes, %" PRIu64 " segments, %" PRIu64 " relocations, %" PRIu64 " imports\n",
           size, ns, nr, import_count);
    for (uint64_t i = 0; i < nr; ++i) {
        uintptr_t value = relocs[i].kind == 2 ? (uintptr_t)(data_traps + page_size * relocs[i].value + relocs[i].addend)
                        : relocs[i].kind == 1 ? (uintptr_t)(traps + 32 * relocs[i].value)
                        : (uintptr_t)image + relocs[i].value;        if (relocs[i].kind) {
            uintptr_t resolved = runtime_resolve(names[relocs[i].value], relocs[i].kind == 2);
            if (resolved) value = resolved + relocs[i].addend;
            else if (native_libc && bindings[relocs[i].value]) {
                uint64_t address=bindings[relocs[i].value];
                if (binding_kinds[relocs[i].value]!=relocs[i].kind || !mapped(segments,ns,address,relocs[i].addend+1)) fail("native export kind/range mismatch");
                value=(uintptr_t)image+address+relocs[i].addend;
            }
        }
        memcpy(image + relocs[i].target, &value, 8);
    }
    if (!check_imports) cfb_startup_stage(CFB_STARTUP_IMPORTS,NULL);
    if (check_imports) {
        /* Lists every import the game would stop at, without running it (needs the GPU
         * library: without --cpu-only its symbols are registered above). */
        unsigned char *checked=calloc(import_count ? import_count : 1,1);
        if (!checked) fail("allocation failed");
        uint64_t missing=0;
        for (uint64_t i=0;i<nr;++i) {
            uint64_t index=relocs[i].value;
            if (!relocs[i].kind || checked[index]) continue;
            checked[index]=1;
            if (runtime_resolve(names[index],relocs[i].kind==2) || (native_libc && bindings[index])) continue;
            printf("MISSING: %s (%s)\n",names[index],runtime_import_name(names[index]));
            ++missing;
        }
        printf("Imports: %" PRIu64 " missing\n",missing);
        runtime_log_flush();
        _exit(missing ? 1 : 0); /* no destructors: GPU threads are running */
    }
    if (game_patches.count) {
        char error[256];
        if (cfb_patch_apply(image,size,&game_patches,error,sizeof(error))) {
            char applied[2048]="";
            for (size_t i=0;i<game_patches.count;++i)
                if (!i || strcmp(game_patches.items[i].what,game_patches.items[i-1].what))
                    snprintf(applied+strlen(applied),sizeof(applied)-strlen(applied),"%s%s",i ? ", " : "",
                             game_patches.items[i].what);
            printf("Game patches: %zu changes applied: %s\n",game_patches.count,applied);
            cfb_timing_set_engine_hz(engine_hz);
            if (probe_planned) {
                const CfbProbeContext context={(uint64_t)(uintptr_t)image,cfb_probe_sites(game_build.key),probe_block,
                                               read_guest,NULL,probe_mode,1,
                                               (unsigned)engine_hz,cfbgpu_rendered_frames,
                                               engine_hz!=30 ? timing_groups : 0};
                if (!cfb_probe_install_script(image,size,context.sites,error,sizeof(error)))
                    printf("Timing validation: script wait hooks unavailable (%s)\n",error);
                cfb_probe_start(&context);
                puzzle_note_start(engine_hz);
                if (interface_planned) {
                    const CfbTimingSites *ts=cfb_timing_sites(game_build.key);
                    const int clocked=engine_hz!=30 &&
                        (timing_groups&(CFB_TIMING_MENU_INPUT|CFB_TIMING_TWEENS|CFB_TIMING_UI_FRAMES));
                    const CfbInterfaceProbe ui={(uint64_t)(uintptr_t)image,read_guest,NULL,cfb_validation_now_ns,
                                                cfbgpu_rendered_frames,NULL,NULL,
                                                ts ? (uint64_t)(uintptr_t)image+ts->framework : 0,
                                                clocked ? interface_ticks : NULL,runtime_pad_take_direction_sources,
                                                runtime_online_native_activity};
                    cfb_interface_probe_start(&ui);
                    cfb_timing_set_ui_observer(cfb_interface_observed);
                    if (runtime_online_native_set_title_observer)
                        runtime_online_native_set_title_observer(cfb_interface_title_menu);
                }
                if (morph_planned) {
                    const CfbMorphSink sink = gpu_enabled && engine_sites ? cfbgpu_note_native_morph : NULL;
                    cfb_morph_start(probe_block+CFB_PROBE_BLOCK_BYTES,read_guest,sink);
                    if (sink) puts("Native morph probe: Vulkan context sampling active");
                }
            }
            if (probe_planned || engine_hz!=30) {
                const CfbTimingSites *timing=cfb_timing_sites(game_build.key);
                const uint64_t base=(uint64_t)(uintptr_t)image;
                const CfbTimingProbe probe={base+timing->framework,base+timing->app_singleton,base+timing->script_context,
                                            engine_hz!=30 ? timing_groups : 0,read_guest,NULL,runtime_fiber_switch_count};
                cfb_timing_start(&probe);
                if (engine_hz!=30 && (timing_groups&CFB_TIMING_PLAYER_TICKS)) {
                    const CfbProbeSites *sites=cfb_probe_sites(game_build.key);
                    CfbPuzzleTiming puzzle={0};
                    if (sites) {
                        puzzle=(CfbPuzzleTiming){base+sites->puzzle_manager,base+sites->player_vtable,read_guest,NULL};
                    }
                    cfb_timing_ticks_start(image+timing->framework,&puzzle);
                }
                if (gpu_enabled) cfbgpu_set_timing_report(debug_report);
            }
            if (engine_hz!=30) {
                char groups[192];
                interface_clock=(timing_groups&(CFB_TIMING_MENU_INPUT|CFB_TIMING_TWEENS|CFB_TIMING_UI_FRAMES))!=0;
                if (gpu_enabled) cfbgpu_set_engine_rate(engine_hz);
                printf("Frame rate: %d FPS active: the whole engine at %d Hz; timing corrections: %s\n",engine_hz,
                       engine_hz,cfb_timing_groups_text(timing_groups,groups,sizeof(groups)));
            }
        } else {
            printf("Game patches: none applied (%s); the game runs as it was made\n",error);
            interface_planned=0;
            render=&cfb_resolutions[0];
            runtime_memory_hide_direct_extra();
            engine_hz=30;
            if (recip_estimates==RECIP_PLANNED) recip_estimates=RECIP_HOST;
        }
    }
    if (gpu_enabled) {
        validation_engine_target=engine_hz;
        cfb_validation_start(user_dir,known_build ? game_build.folder : NULL,timing_fingerprint,
                             cfb_frame_rate_requested(settings_file),recip_estimates!=RECIP_HOST);
        runtime_log_set_final_report(report_timing_validation);
    }
    if (!check_imports) runtime_online_start(engine_hz);
    if (exit_planned) apply_exit_game(image,size,settings_file,app0);
    if (known_build && !cpu_only && !check_imports) install_no_clothes(image,size,game_build.key,settings_file,app0);
    if (known_build && cfb_text_language_is_pt_br(settings_file)) {
        char pt_err[256]="";
        const int patched=cfb_title_menu_ptbr_apply(image,size,game_build.key,pt_err,sizeof(pt_err));
        if (patched>0) printf("Localization: pt-BR applied %d embedded title-menu descriptions\n",patched);
        else printf("Localization: pt-BR title-menu descriptions skipped (%s)\n",pt_err);
        size_t native_size=0;
        const char *native_table=cfb_native_text_ptbr_table(&native_size);
        CfbNativeTextStats native={0};
        const int native_changed=cfb_native_text_ptbr_apply(image,size,image+round_page(size),
                                                            CFB_NATIVE_TEXT_POOL-CFB_TIMING_CONSTANT_BYTES,game_build.key,
                                                            native_table,native_size,&native,pt_err,sizeof(pt_err));
        if (native_changed>0) printf("Localization: pt-BR native text %d of %d strings (%d in place, %d moved; %d stale, %d rejected)\n",
                                     native_changed,native.rows,native.in_place,native.redirected,native.stale,native.rejected);
        else printf("Localization: pt-BR native text skipped (%s)\n",pt_err);
        if (cfb_rapunzel_font_ptbr_ready()) {
            const int glyphs=cfb_rapunzel_font_ptbr_apply(image,size,game_build.key,pt_err,sizeof(pt_err));
            if (glyphs>0) printf("Localization: pt-BR Rapunzel font has %d accented letters\n",glyphs);
            else printf("Localization: pt-BR Rapunzel font accents skipped (%s)\n",pt_err);
        }
        /* After the relocations: the cue table's text slots hold their relocated row addresses. */
        size_t movie_size=0;
        const char *movie_table=cfb_movie_subtitles_ptbr_table(&movie_size);
        CfbMovieSubtitleStats movie={0};
        const int cues=cfb_movie_subtitles_ptbr_apply(image,size,cfb_movie_subtitles_ptbr_sites(game_build.key),movie_table,
                                                      movie_size,&movie,pt_err,sizeof(pt_err));
        if (cues>0) printf("Localization: pt-BR movie subtitles for %d of %d rows (%d cues; %d table lines rejected, %d stale)\n",
                           movie.translated,movie.rows,cues,movie.rejected,movie.stale);
        else printf("Localization: pt-BR movie subtitles skipped (%s)\n",pt_err);
        /* The English burned into a few movies' pictures: replaced while the verified movie plays. */
        const int pictures=app0 ? cfb_movie_overlay_ptbr_configure(app0) : 0;
        if (pictures>0) {
            g_ptbr_movie_overlay = 1;
            printf("Localization: pt-BR picture text ready for %d movies\n",pictures);
        }
    }
    if (g_ptbr_movie_overlay || g_no_clothes_movie_overlay) {
        runtime_file_set_open_observer(movie_open_observer);
        cfb_videodec_set_frame_observer(movie_frame_observer);
    }
    /* The screen tracking serves Online play and, offline, the interface probe. */
    if (runtime_online_active() || interface_planned) {
        void (*online_menu)(const char *) = runtime_online_native_menu_init;
        if (online_menu) online_menu(game_build.key);
    }
    if (runtime_online_active()) {
        void (*online_score)(const char *) = runtime_online_install_score_hook;
        if (online_score) online_score(game_build.key);
    }
    if (render!=&cfb_resolutions[0]) cfb_ui_canvas_start(render->width,render->height,log_ui);
    printf("Display: render resolution %dx%d, UI canvas 1920x1080\n",render->width,render->height);
#ifdef _WIN32
    printf("Guest TCB loads redirected to the TEB TLS slot: %" PRIu64 "\n", patch_tcb_loads(segments, ns));
    /* After every other change to guest code. Only GPU page tracking resumes faulting guest code. */
    if (gpu_enabled) {
        uint64_t *triples=calloc(ns*3,sizeof(*triples));
        if (!triples) fail_running("allocation failed");
        for (uint64_t i=0;i<ns;++i) {
            triples[3*i]=segments[i].address; triples[3*i+1]=segments[i].size; triples[3*i+2]=segments[i].flags;
        }
        runtime_redzone_install(image,size,triples,ns);
        free(triples);
    }
#endif
    protect(traps, round_page((import_count + 1) * 32), 5);
    protect(image, round_page(size), 0);
    int executable_entry = 0;
    for (uint64_t i = 0; i < ns; ++i) {
        protect(image + segments[i].address, round_page(segments[i].size), (unsigned)segments[i].flags);
        if ((segments[i].flags & 1) && entry >= segments[i].address && entry - segments[i].address < segments[i].size)
            executable_entry = 1;
    }
    if (!executable_entry) fail("entry is not executable");
    printf("Mapped %" PRIu64 " bytes, %" PRIu64 " segments; applied %" PRIu64 " relocations\n", size, ns, nr);
    if (native_libc) {
        for (uint64_t m=0;m<module_count;++m) {
            int init_executable=0;
            for (uint64_t i=0;i<ns;++i)
                if ((segments[i].flags&1) && modules[m].init>=segments[i].address && modules[m].init-segments[i].address<segments[i].size) init_executable=1;
            if (!init_executable) fail("module init is not executable");
            if (modules[m].tls_module)
                runtime_set_module_tls(modules[m].tls_module,image+modules[m].tls_address,modules[m].tls_filesz,modules[m].tls_memsz);
        }
        runtime_set_main_tls(image+main_tls[0],main_tls[1],main_tls[2],main_tls[3]);
        runtime_thread_attach_main();
        runtime_set_procparam(image+procparam);
        /* Dependencies start in link order (libc first), as the PS4 dynamic linker does. */
        for (uint64_t m=0;m<module_count;++m) {
            printf("Starting linked module %" PRIu64 " at image offset 0x%" PRIx64 "; native bindings=%" PRIu64 "\n",m,modules[m].init,nb);
            typedef int (ABI *ModuleInit)(uint64_t,void *,void *);
            int result=((ModuleInit)(image+modules[m].init))(0,NULL,NULL);
            printf("Module %" PRIu64 " initializer returned %d\n",m,result);
            if (result) fail("module initializer failed");
        }
        cfb_startup_stage(CFB_STARTUP_MODULES,NULL);
    }
    printf("Entering original x86-64 code at guest offset 0x%" PRIx64 "\n", entry);
    entered_game=1;
    cfb_startup_stage(CFB_STARTUP_GUEST_ENTRY,NULL);
    struct { uint64_t argc; const char *argv[2]; } params = {1, {"/app0/eboot.bin", NULL}};
#ifdef _WIN32
    typedef void (ABI *Entry)(void *, void (ABI *)(void));
    ((Entry)(image + entry))(&params, guest_exit);
#else
    /* The guest main thread runs on a stack below 1 TiB like PS4 stacks. */
    enum { MAIN_STACK=8*1024*1024 };
    unsigned char *stack=runtime_low_map(MAIN_STACK,PROT_READ|PROT_WRITE);
    if (!stack) fail("cannot allocate guest main stack");
    enter_on_stack(image+entry,&params,(void *)guest_exit,stack+MAIN_STACK-64);
#endif
    fail("entry unexpectedly returned");
}
