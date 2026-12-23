/* libSceSaveData on host directories:
 *   <user>/savedata/<user id>/<title id>/<dir name>/        files the game writes
 *   <user>/savedata/<user id>/<title id>/<dir name>.sce_sys/ param.bin, icon0.png
 *   <user>/savedata/<user id>/<title id>.memory/memory.dat  SaveDataMemory
 * A mounted directory appears to the guest as /savedata0../savedata15.
 * Metadata lives beside the directory so the guest's own files are untouched.
 *
 * As on the console, a writable mount is committed when it is unmounted: the guest works on <dir>.cfb-work, and the
 * unmount swaps it in. <dir>.cfb-commit marks a work copy as complete, so an interrupted swap finishes at the next
 * mount or search, and a work copy without it (the game stopped before unmounting) is dropped. A work copy that would
 * lose what the save holds is never swapped in. */
#define _GNU_SOURCE
#include "runtime.h"
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <time.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <ftw.h>
#endif

#define ERR_PARAMETER ((int32_t)0x809F0000)
#define ERR_NOT_INITIALIZED ((int32_t)0x809F0001)
#define ERR_NOT_MOUNTED ((int32_t)0x809F0004)
#define ERR_EXISTS ((int32_t)0x809F0007)
#define ERR_NOT_FOUND ((int32_t)0x809F0008)
#define ERR_INTERNAL ((int32_t)0x809F000B)
#define ERR_MOUNT_FULL ((int32_t)0x809F000C)
#define ERR_BAD_MOUNTED ((int32_t)0x809F000D)
#define ERR_INVALID_USER ((int32_t)0x809F0011)
#define ERR_MEMORY_NOT_READY ((int32_t)0x809F0012)
#define MODE_RDONLY 1
#define MODE_RDWR 2
#define MODE_CREATE 4
#define MODE_DESTRUCT_OFF 8
#define MODE_COPY_ICON 16
#define MODE_CREATE2 32
#define SLOTS 16
#define WORK_SUFFIX ".cfb-work"
#define OLD_SUFFIX ".cfb-old"
#define COMMIT_SUFFIX ".cfb-commit"
#define TEMP_SUFFIX ".cfb-tmp"
/* The game's only save file: positions with the Story progress, then the block with settings and the modes' records. */
#define GAME_SAVE_FILE "SYSTEM.DAT"
#define STORY_POSITIONS 25
#define STORY_POSITION_SIZE 0x8000
/* One save is several mounts in a row (probe, write, system data). */
#define SAVE_SETTLE_MS 1500

typedef struct { char data[10]; char pad[6]; } TitleId;
typedef struct { char data[32]; } DirName;
typedef struct { char data[16]; } MountPoint;
typedef struct {
    char title[128], subtitle[128], detail[1024];
    uint32_t user_param; int32_t pad;
    int64_t mtime;
    uint8_t reserved[32];
} Param;
typedef struct { int32_t user; int32_t pad; const TitleId *title; const DirName *dir; const void *fingerprint;
                 uint64_t blocks; uint32_t mode; uint8_t reserved[32]; } Mount1;
typedef struct { int32_t user; int32_t pad; const DirName *dir; uint64_t blocks; uint32_t mode;
                 uint8_t reserved[32]; int32_t pad2; } Mount2;
typedef struct { MountPoint point; uint64_t required_blocks; uint32_t unused, status; uint8_t reserved[28]; int32_t pad; } MountResult;
typedef struct { int32_t user; int32_t pad; const TitleId *title; const DirName *dir; uint32_t unused;
                 uint8_t reserved[32]; int32_t pad2; } Delete;
typedef struct { int32_t user; int32_t pad; const TitleId *title; const DirName *dir; uint32_t key, order;
                 uint8_t reserved[32]; } SearchCond;
typedef struct { uint64_t blocks, free_blocks; uint8_t reserved[32]; } SearchInfo;
typedef struct { uint32_t hits; int32_t pad; DirName *names; uint32_t names_capacity, set_count;
                 Param *params; SearchInfo *infos; uint8_t reserved[12]; int32_t pad2; } SearchResult;
typedef struct { const void *buffer; uint64_t buffer_size, data_size; uint8_t reserved[32]; } Icon;
_Static_assert(sizeof(Param)==1328,"OrbisSaveDataParam layout");
_Static_assert(sizeof(Mount1)==80 && sizeof(Mount2)==64,"OrbisSaveDataMount layouts");
_Static_assert(sizeof(MountResult)==64,"OrbisSaveDataMountResult layout");
_Static_assert(offsetof(Mount1,dir)==16 && offsetof(Mount1,blocks)==32 && offsetof(Mount1,mode)==40,"OrbisSaveDataMount offsets");
_Static_assert(offsetof(Mount2,dir)==8 && offsetof(Mount2,blocks)==16 && offsetof(Mount2,mode)==24,"OrbisSaveDataMount2 offsets");
_Static_assert(offsetof(MountResult,required_blocks)==16 && offsetof(MountResult,status)==28,"OrbisSaveDataMountResult offsets");
_Static_assert(sizeof(SearchCond)==64 && sizeof(SearchResult)==56,"dir name search layouts");

static pthread_mutex_t lock=PTHREAD_MUTEX_INITIALIZER;
static int initialized;
static char title_id[16]="UNKNOWN";
static struct { int used, writable; char host[700], work[720], meta[700], name[33]; uint64_t blocks; } slots[SLOTS];
static char memory_path[720];
static uint64_t memory_size;
static size_t mounts_done, commits_done, failed_commits, refused_commits, pending_reads, failed_params, memory_writes, missing_probes, failed_mounts;
#define MAX_LOGGED_FAILURES 32
static int64_t last_write_ms=-SAVE_SETTLE_MS;

void runtime_savedata_configure(const char *title) {
    if (title && *title) snprintf(title_id,sizeof(title_id),"%s",title);
}

static int make_dirs(const char *path) {
    char buffer[700];
    snprintf(buffer,sizeof(buffer),"%s",path);
    for (char *p=buffer+1;*p;++p) if (*p=='/') { *p=0; mkdir(buffer,0755); *p='/'; }
    return mkdir(buffer,0755) && errno!=EEXIST ? -1 : 0;
}
static void root(int32_t user, const char *title, char *out, size_t size) {
    snprintf(out,size,"%s/savedata/%d/%s",runtime_file_user_dir(),user,title && *title ? title : title_id);
}
static int valid_name(const char *name, size_t max) {
    size_t n=strnlen(name,max);
    if (!n || n==max) return 0;
    for (size_t i=0;i<n;++i) if (name[i]=='/' || name[i]=='\\' || (name[i]=='.' && (i==0 || name[i-1]=='.'))) return 0;
    return 1;
}
static int read_param(const char *meta, Param *p) {
    char path[700]; snprintf(path,sizeof(path),"%s/param.bin",meta);
    memset(p,0,sizeof(*p));
    FILE *f=fopen(path,"rb");
    if (!f) return -1;
    size_t n=fread(p,sizeof(*p),1,f); fclose(f);
    struct stat st;
    if (!stat(path,&st)) p->mtime=st.st_mtime;
    return n==1 ? 0 : -1;
}
static int is_dir(const char *path) { struct stat st; return !stat(path,&st) && S_ISDIR(st.st_mode); }
/* Antivirus and indexers hold new files and their folder for a moment. */
static int wait_while_held(int attempt) {
#ifdef _WIN32
    if (attempt<10) { Sleep(50); return 1; }
#endif
    (void)attempt;
    return 0;
}
/* 1: there; 0: not there; -1: the host cannot tell, which must never be taken for "no save yet". */
static int path_state(const char *path) {
    for (int attempt=0;;++attempt) {
#ifdef _WIN32
        if (GetFileAttributesA(path)!=INVALID_FILE_ATTRIBUTES) return 1;
        const DWORD e=GetLastError();
        if (e==ERROR_FILE_NOT_FOUND || e==ERROR_PATH_NOT_FOUND) return 0;
#else
        struct stat st;
        if (!stat(path,&st)) return 1;
        if (errno==ENOENT || errno==ENOTDIR) return 0;
#endif
        if (!wait_while_held(attempt)) { errno=EACCES; return -1; }
    }
}
static int rename_dir(const char *from, const char *to) {
    for (int attempt=0;;++attempt) {
        if (!rename(from,to)) return 0;
        const int e=errno;
        if (e!=EACCES || !wait_while_held(attempt)) { errno=e; return -1; }
    }
}
static int is_file(const char *path) { struct stat st; return !stat(path,&st) && S_ISREG(st.st_mode); }
static int ends_with(const char *s, const char *suffix) {
    size_t n=strlen(s), k=strlen(suffix);
    return n>=k && !strcmp(s+n-k,suffix);
}
static int internal_name(const char *name) {
    return ends_with(name,WORK_SUFFIX) || ends_with(name,OLD_SUFFIX) || ends_with(name,COMMIT_SUFFIX) ||
           ends_with(name,TEMP_SUFFIX);
}
#ifdef _WIN32
static void remove_tree(const char *path) { compat_remove_tree(path); }
static int replace_file(const char *from, const char *to) {
    return MoveFileExA(from,to,MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH) ? 0 : -1;
}
static void sync_dir(const char *path) { (void)path; } /* MOVEFILE_WRITE_THROUGH flushes the rename */
#else
static int remove_entry(const char *path, const struct stat *st, int flag, struct FTW *ftw) {
    (void)st; (void)flag; (void)ftw; return remove(path);
}
static void remove_tree(const char *path) { nftw(path,remove_entry,16,FTW_DEPTH|FTW_PHYS); }
static int replace_file(const char *from, const char *to) { return rename(from,to); }
static void sync_dir(const char *path) {
    int fd=open(path,O_RDONLY);
    if (fd>=0) { fsync(fd); close(fd); }
}
#endif
static void parent_of(const char *path, char *out, size_t size) {
    snprintf(out,size,"%s",path);
    char *slash=strrchr(out,'/');
    if (slash && slash!=out) *slash=0;
}
static int sync_file(const char *path) {
    int fd=open(path,O_RDWR);
    if (fd<0) return errno==EACCES ? 0 : -1; /* a read-only file was copied, not written */
    int r=fsync(fd);
    close(fd);
    return r;
}
/* Temporary file, flushed to disk, then renamed over `path`: a reader sees the old file or the new one. */
static int write_file_atomic(const char *path, const void *data, size_t size) {
    char temp[760], dir[760];
    snprintf(temp,sizeof(temp),"%s" TEMP_SUFFIX,path);
    FILE *f=fopen(temp,"wb");
    if (!f) return -1;
    int ok=fwrite(data,1,size,f)==size && !fflush(f) && !fsync(fileno(f));
    ok&=!fclose(f);
    if (!ok || replace_file(temp,path)) { remove(temp); return -1; }
    parent_of(path,dir,sizeof(dir));
    sync_dir(dir);
    return 0;
}
static int write_param(const char *meta, const Param *p) {
    char path[700]; snprintf(path,sizeof(path),"%s/param.bin",meta);
    Param copy=*p; copy.mtime=time(NULL);
    return write_file_atomic(path,&copy,sizeof(copy));
}
/* The game drops the save itself when its title and date cannot be set: a failure is only counted, and logged once. */
static void update_param(const char *name, const char *meta, const Param *p) {
    if (write_param(meta,p) && !failed_params++)
        printf("Runtime: save data '%s': its title and date could not be updated\n",name);
}
static int copy_file(const char *from, const char *to) {
    FILE *in=fopen(from,"rb");
    if (!in) return -1;
    FILE *out=fopen(to,"wb");
    if (!out) { fclose(in); return -1; }
    char buffer[65536];
    size_t n;
    int ok=1;
    while (ok && (n=fread(buffer,1,sizeof(buffer),in))>0) ok=fwrite(buffer,1,n,out)==n;
    ok&=!ferror(in);
    fclose(in);
    ok&=!fflush(out) && !fsync(fileno(out));
    ok&=!fclose(out);
    return ok ? 0 : -1;
}
static int copy_tree(const char *from, const char *to) {
    if (make_dirs(to)) return -1;
    DIR *d=opendir(from);
    if (!d) return -1;
    int r=0;
    for (struct dirent *e;!r && (e=readdir(d));) {
        if (!strcmp(e->d_name,".") || !strcmp(e->d_name,"..")) continue;
        char a[1100], b[1100];
        snprintf(a,sizeof(a),"%s/%s",from,e->d_name);
        snprintf(b,sizeof(b),"%s/%s",to,e->d_name);
        r=is_dir(a) ? copy_tree(a,b) : copy_file(a,b);
    }
    closedir(d);
    return r;
}
static int sync_tree(const char *path) {
    DIR *d=opendir(path);
    if (!d) return -1;
    int r=0;
    for (struct dirent *e;!r && (e=readdir(d));) {
        if (!strcmp(e->d_name,".") || !strcmp(e->d_name,"..")) continue;
        char child[1100];
        snprintf(child,sizeof(child),"%s/%s",path,e->d_name);
        r=is_dir(child) ? sync_tree(child) : sync_file(child);
    }
    closedir(d);
    sync_dir(path);
    return r;
}
static void sibling(const char *host, const char *suffix, char *out, size_t size) { snprintf(out,size,"%s%s",host,suffix); }
static const char *leaf(const char *path) { const char *slash=strrchr(path,'/'); return slash ? slash+1 : path; }

/* A save that was created and never committed holds no files and must not be listed. rmdir keeps any other. */
static void drop_empty_save(const char *host) {
    char meta[720];
    sibling(host,".sce_sys",meta,sizeof(meta));
    if (!rmdir(host)) remove_tree(meta);
}

/* Finishes a committed swap or drops an uncommitted work copy left by a stopped process. -1: the save is not back in
 * place yet (folder in use) and must not be used. */
static int recover(const char *host) {
    char work[720], old[720], marker[720];
    sibling(host,WORK_SUFFIX,work,sizeof(work));
    sibling(host,OLD_SUFFIX,old,sizeof(old));
    sibling(host,COMMIT_SUFFIX,marker,sizeof(marker));
    if (path_state(host)<0 || path_state(work)<0 || path_state(old)<0 || path_state(marker)<0) return -1;
    if (is_file(marker)) {
        if (is_dir(work)) {
            if (is_dir(host)) {
                if (is_dir(old)) remove_tree(old);
                if (rename_dir(host,old)) return -1;
            }
            if (rename_dir(work,host)) {
                const int e=errno;
                if (!is_dir(host) && is_dir(old)) rename_dir(old,host);
                errno=e;
                return -1;
            }
            printf("Runtime: save data '%s': finished an interrupted save\n",leaf(host));
        } else if (!is_dir(host) && is_dir(old) && rename_dir(old,host)) return -1;
        remove(marker);
        if (is_dir(old) && is_dir(host)) remove_tree(old);
        return 0;
    }
    const int stopped=is_dir(work);
    if (stopped) {
        remove_tree(work);
        printf("Runtime: save data '%s': dropped unsaved changes (the game stopped before saving)\n",leaf(host));
    }
    /* `old` may be the only copy left: it is removed only once the save is in place. */
    if (is_dir(old)) { if (is_dir(host)) remove_tree(old); else if (rename_dir(old,host)) return -1; }
    if (stopped) drop_empty_save(host);
    return 0;
}
/* The newest complete copy of a save whose swap cannot be finished now. */
static int complete_copy(const char *host, char *out, size_t size) {
    char marker[720];
    sibling(host,COMMIT_SUFFIX,marker,sizeof(marker));
    sibling(host,WORK_SUFFIX,out,size);
    if (is_file(marker) && is_dir(out)) return 1;
    snprintf(out,size,"%s",host);
    if (is_dir(out)) return 1;
    sibling(host,OLD_SUFFIX,out,size);
    return is_dir(out);
}
typedef struct { int64_t size; uint32_t story; } SaveContents;
/* 1: read; 0: this save has no game file; -1: it cannot be read. Only sizes and which Story positions are in use. */
static int read_contents(const char *dir, SaveContents *c) {
    char path[1100];
    snprintf(path,sizeof(path),"%s/" GAME_SAVE_FILE,dir);
    *c=(SaveContents){0};
    FILE *f=fopen(path,"rb");
    if (!f) return errno==ENOENT ? 0 : -1;
    for (int i=0;i<STORY_POSITIONS;++i) {
        unsigned char used=0;
        if (fseek(f,(long)i*STORY_POSITION_SIZE+1,SEEK_SET) || fread(&used,1,1,f)!=1) break;
        if (used==1) c->story|=1u<<i;
    }
    int r=ferror(f) ? -1 : 1;
    if (fseek(f,0,SEEK_END) || (c->size=ftell(f))<0) r=-1;
    fclose(f);
    return r;
}
static int story_saves(const SaveContents *c) { return __builtin_popcount(c->story); }
/* Why the work copy must not replace the save, or NULL. The game never frees a Story position and never shortens its
 * file, but it does rewrite the whole file from memory, also after a list it could not read. */
static const char *loses_progress(const char *host, const char *work) {
    const int state=path_state(host);
    if (!state) return NULL;
    DIR *d=state>0 ? opendir(host) : NULL;
    if (!d) return "the previous save cannot be read to compare";
    const char *why=NULL;
    for (struct dirent *e;!why && (e=readdir(d));) {
        char before[1100], after[1100]; struct stat a, b;
        snprintf(before,sizeof(before),"%s/%s",host,e->d_name);
        snprintf(after,sizeof(after),"%s/%s",work,e->d_name);
        if (stat(before,&a) || !S_ISREG(a.st_mode)) continue;
        if (stat(after,&b) || !S_ISREG(b.st_mode) || b.st_size<a.st_size) why="a file of the previous save is missing or cut short in it";
    }
    closedir(d);
    if (why) return why;
    SaveContents before, after;
    if (read_contents(host,&before)<0 || read_contents(work,&after)<0) return "it cannot be compared with the previous save";
    return before.story & ~after.story ? "it would empty Story saves of the previous save" : NULL;
}
/* The work copy is flushed, marked complete, then renamed in place of the save. 0: done; 1: complete but not swapped
 * in yet (the next mount finishes it); -1: nothing saved, the previous save stays. */
static int commit(const char *host, const char *work) {
    char old[720], marker[720], dir[720];
    sibling(host,OLD_SUFFIX,old,sizeof(old));
    sibling(host,COMMIT_SUFFIX,marker,sizeof(marker));
    parent_of(host,dir,sizeof(dir));
    if (sync_tree(work) || write_file_atomic(marker,"",0)) { remove(marker); remove_tree(work); return -1; }
    if (is_dir(old)) remove_tree(old);
    if (is_dir(host) && rename_dir(host,old)) return 1;
    if (rename_dir(work,host)) { rename_dir(old,host); return 1; }
    sync_dir(dir);
    remove(marker);
    remove_tree(old);
    return 0;
}

/* A save's param (title, subtitle, date) for the save dialog; 0 when it exists. */
int runtime_savedata_param(int32_t user, const char *dir, void *param) {
    if (!valid_name(dir,32)) return -1;
    char base[600], meta[680];
    root(user,NULL,base,sizeof(base));
    snprintf(meta,sizeof(meta),"%s/%s.sce_sys",base,dir);
    return read_param(meta,(Param *)param);
}
/* Host path of a save's icon0.png (the location picture in the save dialog); 0 when named. */
int runtime_savedata_icon(int32_t user, const char *dir, char *out, size_t size) {
    if (!valid_name(dir,32)) return -1;
    char base[600];
    root(user,NULL,base,sizeof(base));
    snprintf(out,size,"%s/%s.sce_sys/icon0.png",base,dir);
    return 0;
}
/* Save data directories the game has mounted and not unmounted yet: its writes are still going. */
int runtime_savedata_active_mounts(void) {
    int active=0;
    pthread_mutex_lock(&lock);
    for (int i=0;i<SLOTS;++i) active+=slots[i].used!=0;
    pthread_mutex_unlock(&lock);
    return active;
}
static int64_t monotonic_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC,&t);
    return (int64_t)t.tv_sec*1000+t.tv_nsec/1000000;
}
int runtime_savedata_pending(void) {
    return runtime_savedata_active_mounts()>0 || monotonic_ms()-__atomic_load_n(&last_write_ms,__ATOMIC_ACQUIRE)<SAVE_SETTLE_MS;
}
static ABI int32_t save_initialize(const void *param) { (void)param; initialized=1; return 0; }
static ABI int32_t save_terminate(void) {
    if (!initialized) return ERR_NOT_INITIALIZED;
    initialized=0; return 0;
}
typedef struct { const char *reason; int host_error; } MountFailure;
static int32_t mount_failed(MountFailure *why, int32_t error, const char *reason, int host_error) {
    why->reason=reason; why->host_error=host_error;
    return error;
}
static int32_t mount(int32_t user, const char *title, const DirName *dir, uint64_t blocks, uint32_t mode, MountResult *result,
                     MountFailure *why) {
    if (!initialized) return mount_failed(why,ERR_NOT_INITIALIZED,"save data is not initialized",0);
    if (user<0) return mount_failed(why,ERR_INVALID_USER,"invalid user",0);
    if (!dir || !result || !valid_name(dir->data,sizeof(dir->data)) || internal_name(dir->data))
        return mount_failed(why,ERR_PARAMETER,"invalid request or directory name",0);
    char base[600], host[640], meta[680], work[720], marker[720], view[720];
    root(user,title,base,sizeof(base));
    snprintf(host,sizeof(host),"%s/%s",base,dir->data);
    snprintf(meta,sizeof(meta),"%s/%s.sce_sys",base,dir->data);
    sibling(host,WORK_SUFFIX,work,sizeof(work));
    const int writable=!(mode & MODE_RDONLY);
    pthread_mutex_lock(&lock);
    int slot=-1;
    for (int i=0;i<SLOTS;++i) {
        if (slots[i].used && !strcmp(slots[i].host,host)) {
            pthread_mutex_unlock(&lock);
            return mount_failed(why,ERR_BAD_MOUNTED,"already mounted",0);
        }
        if (!slots[i].used && slot<0) slot=i;
    }
    if (slot<0) { pthread_mutex_unlock(&lock); return mount_failed(why,ERR_MOUNT_FULL,"every mount point is in use",0); }
    sibling(host,COMMIT_SUFFIX,marker,sizeof(marker));
    snprintf(view,sizeof(view),"%s",writable ? work : host);
    int pending=0;
    if (recover(host)) {
        const int e=errno;
        /* The game takes a failed read for an empty save: it reads the complete copy it cannot replace yet. */
        pending=!writable && complete_copy(host,view,sizeof(view));
        if (!pending) {
            pthread_mutex_unlock(&lock);
            return mount_failed(why,ERR_INTERNAL,"its last save is still being swapped in (folder in use)",e);
        }
    } else if (writable && (path_state(work) || path_state(marker))) {
        pthread_mutex_unlock(&lock);
        return mount_failed(why,ERR_INTERNAL,"files of an earlier save are still in use",0);
    }
    const int exists=pending || is_dir(host);
    if (!exists && path_state(host)) {
        pthread_mutex_unlock(&lock);
        return mount_failed(why,ERR_INTERNAL,"its folder cannot be read",0);
    }
    if ((mode & MODE_CREATE) && exists) { pthread_mutex_unlock(&lock); return mount_failed(why,ERR_EXISTS,"it already exists",0); }
    if (!(mode & (MODE_CREATE|MODE_CREATE2)) && !exists) {
        pthread_mutex_unlock(&lock);
        return mount_failed(why,ERR_NOT_FOUND,"it does not exist",0);
    }
    if (!exists && (make_dirs(host) || make_dirs(meta))) {
        const int e=errno;
        pthread_mutex_unlock(&lock);
        return mount_failed(why,ERR_INTERNAL,"cannot create its folder",e);
    }
    if (!exists) { Param empty={0}; update_param(dir->data,meta,&empty); }
    if (writable && copy_tree(host,work)) {
        const int e=errno;
        remove_tree(work);
        if (!exists) drop_empty_save(host);
        pthread_mutex_unlock(&lock);
        return mount_failed(why,ERR_INTERNAL,"cannot prepare it for writing",e);
    }
    memset(result,0,sizeof(*result));
    char point[32];
    snprintf(point,sizeof(point),"/savedata%d",slot&15);
    memcpy(result->point.data,point,strlen(point)+1);
    result->status=exists ? 0 : 1; /* CREATED */
    if (runtime_file_mount(result->point.data,view)) {
        if (writable) remove_tree(work);
        if (!exists) drop_empty_save(host);
        pthread_mutex_unlock(&lock);
        return mount_failed(why,ERR_INTERNAL,"cannot map its folder (path too long or too many mounts)",0);
    }
    slots[slot].used=1;
    slots[slot].writable=writable;
    slots[slot].blocks=blocks;
    snprintf(slots[slot].host,sizeof(slots[slot].host),"%s",host);
    snprintf(slots[slot].work,sizeof(slots[slot].work),"%s",view);
    snprintf(slots[slot].meta,sizeof(slots[slot].meta),"%s",meta);
    snprintf(slots[slot].name,sizeof(slots[slot].name),"%s",dir->data);
    ++mounts_done;
    pending_reads+=pending!=0;
    SaveContents c={0};
    const int contents=exists ? read_contents(view,&c) : 0;
    pthread_mutex_unlock(&lock);
    char detail[96]="";
    if (contents>0) snprintf(detail,sizeof(detail),": %lld bytes, %d Story saves",(long long)c.size,story_saves(&c));
    else if (exists) snprintf(detail,sizeof(detail),": %s",contents<0 ? "its file cannot be read" : "no game file");
    printf("Runtime: save data '%s' mounted at %s (%s%s)%s%s\n",dir->data,result->point.data,
           exists ? "existing" : "created",writable ? "" : ", read-only",detail,
           pending ? ", from the copy still being swapped in" : "");
    return 0;
}
/* The guest's name is logged only when it is a valid save name, and only as printable ASCII. */
static void loggable_name(const DirName *dir, char out[33]) {
    if (!dir || !valid_name(dir->data,sizeof(dir->data))) { snprintf(out,33,"(invalid name)"); return; }
    size_t i=0;
    for (;i<32 && dir->data[i];++i) out[i]=dir->data[i]>=0x20 && dir->data[i]<0x7f ? dir->data[i] : '?';
    out[i]=0;
}
/* A first run probes for saves that do not exist yet: the first probe is logged, the rest only counted. */
static int expected_probe(int32_t error, uint32_t mode) {
    return error==ERR_NOT_FOUND && !(mode & (MODE_CREATE|MODE_CREATE2));
}
static int32_t mount_logged(const char *api, int32_t user, const char *title, const DirName *dir, uint64_t blocks,
                            uint32_t mode, MountResult *result) {
    MountFailure why={0};
    const int32_t r=mount(user,title,dir,blocks,mode,result,&why);
    if (!r) return 0;
    char name[33];
    loggable_name(dir,name);
    if (expected_probe(r,mode)) {
        if (__atomic_fetch_add(&missing_probes,1,__ATOMIC_RELAXED)==0)
            printf("Runtime: save data '%s' not found (%s, mode=%#x): no save yet\n",name,api,mode);
        return r;
    }
    const size_t logged=__atomic_fetch_add(&failed_mounts,1,__ATOMIC_RELAXED);
    if (logged>=MAX_LOGGED_FAILURES) {
        if (logged==MAX_LOGGED_FAILURES) puts("Runtime: further save data mount failures are only counted");
        return r;
    }
    char host[128]="";
    if (why.host_error) snprintf(host,sizeof(host)," (host error %d: %s)",why.host_error,strerror(why.host_error));
    printf("Runtime: save data mount '%s' failed (%s, error=%#x, mode=%#x): %s%s\n",name,api,(unsigned)r,mode,why.reason,host);
    return r;
}
static ABI int32_t save_mount(const Mount1 *m, MountResult *result) {
    if (!m) return ERR_PARAMETER;
    return mount_logged("sceSaveDataMount",m->user,m->title ? m->title->data : NULL,m->dir,m->blocks,m->mode,result);
}
static ABI int32_t save_mount2(const Mount2 *m, MountResult *result) {
    if (!m) return ERR_PARAMETER;
    return mount_logged("sceSaveDataMount2",m->user,NULL,m->dir,m->blocks,m->mode,result);
}
static int slot_of(const MountPoint *point) {
    if (!point || strncmp(point->data,"/savedata",9)) return -1;
    int slot=atoi(point->data+9);
    return slot>=0 && slot<SLOTS && slots[slot].used ? slot : -1;
}
static ABI int32_t save_umount(const MountPoint *point) {
    if (!initialized) return ERR_NOT_INITIALIZED;
    pthread_mutex_lock(&lock);
    int slot=slot_of(point);
    if (slot<0) { pthread_mutex_unlock(&lock); return ERR_NOT_FOUND; }
    const size_t failed_writes=runtime_file_failed_writes(point->data);
    runtime_file_unmount(point->data);
    int committed=0;
    if (slots[slot].writable) {
        const char *refused=failed_writes ? "the game's writes failed" : loses_progress(slots[slot].host,slots[slot].work);
        if (refused) { ++refused_commits; remove_tree(slots[slot].work); }
        committed=refused ? -1 : commit(slots[slot].host,slots[slot].work);
        __atomic_store_n(&last_write_ms,monotonic_ms(),__ATOMIC_RELEASE);
        if (committed<0) {
            ++failed_commits;
            drop_empty_save(slots[slot].host);
            printf("Runtime: save data '%s' could not be saved; the previous save is kept (%s)\n",slots[slot].name,
                   refused ? refused : "the new files could not be written to disk");
        } else {
            ++commits_done;
            if (committed>0)
                printf("Runtime: save data '%s' saved; it replaces the previous save at its next mount (folder in use)\n",
                       slots[slot].name);
        }
    }
    slots[slot].used=0;
    pthread_mutex_unlock(&lock);
    return committed<0 ? ERR_INTERNAL : 0;
}
#define BLOCK_SIZE 32768
static uint64_t used_blocks(const char *dir) {
    uint64_t bytes=0;
    DIR *d=opendir(dir);
    if (!d) return 0;
    for (struct dirent *e;(e=readdir(d));) {
        char path[1100]; struct stat st;
        snprintf(path,sizeof(path),"%s/%s",dir,e->d_name);
        if (strcmp(e->d_name,".") && strcmp(e->d_name,"..") && !stat(path,&st) && S_ISREG(st.st_mode)) bytes+=(uint64_t)st.st_size;
    }
    closedir(d);
    return (bytes+BLOCK_SIZE-1)/BLOCK_SIZE;
}
static ABI int32_t save_get_mount_info(const MountPoint *point, SearchInfo *info) {
    if (!initialized) return ERR_NOT_INITIALIZED;
    if (!info) return ERR_PARAMETER;
    pthread_mutex_lock(&lock);
    int slot=slot_of(point);
    if (slot<0) { pthread_mutex_unlock(&lock); return ERR_NOT_MOUNTED; }
    uint64_t used=used_blocks(slots[slot].work), total=slots[slot].blocks>used ? slots[slot].blocks : used;
    pthread_mutex_unlock(&lock);
    memset(info,0,sizeof(*info));
    info->blocks=total; info->free_blocks=total-used;
    return 0;
}
static ABI int32_t save_set_param(const MountPoint *point, uint32_t type, const void *buffer, uint64_t size) {
    if (!initialized) return ERR_NOT_INITIALIZED;
    if (!buffer) return ERR_PARAMETER;
    pthread_mutex_lock(&lock);
    int slot=slot_of(point);
    if (slot<0) { pthread_mutex_unlock(&lock); return ERR_NOT_MOUNTED; }
    Param p; read_param(slots[slot].meta,&p);
    switch (type) {
    case 0: if (size<sizeof(Param)) goto bad; memcpy(&p,buffer,sizeof(p)); break;     /* ALL */
    case 1: snprintf(p.title,sizeof(p.title),"%.*s",(int)size,(const char *)buffer); break;
    case 2: snprintf(p.subtitle,sizeof(p.subtitle),"%.*s",(int)size,(const char *)buffer); break;
    case 3: snprintf(p.detail,sizeof(p.detail),"%.*s",(int)size,(const char *)buffer); break;
    case 4: if (size<4) goto bad; memcpy(&p.user_param,buffer,4); break;
    default: goto bad;
    }
    update_param(slots[slot].name,slots[slot].meta,&p);
    pthread_mutex_unlock(&lock);
    return 0;
bad:
    pthread_mutex_unlock(&lock);
    return ERR_PARAMETER;
}
static ABI int32_t save_get_param(const MountPoint *point, uint32_t type, void *buffer, uint64_t size, uint64_t *got) {
    if (!initialized) return ERR_NOT_INITIALIZED;
    if (!buffer) return ERR_PARAMETER;
    pthread_mutex_lock(&lock);
    int slot=slot_of(point);
    if (slot<0) { pthread_mutex_unlock(&lock); return ERR_NOT_MOUNTED; }
    Param p; read_param(slots[slot].meta,&p);
    pthread_mutex_unlock(&lock);
    const void *value; uint64_t length;
    switch (type) {
    case 0: value=&p; length=sizeof(p); break;                         /* ALL */
    case 1: value=p.title; length=strnlen(p.title,sizeof(p.title)-1)+1; break;
    case 2: value=p.subtitle; length=strnlen(p.subtitle,sizeof(p.subtitle)-1)+1; break;
    case 3: value=p.detail; length=strnlen(p.detail,sizeof(p.detail)-1)+1; break;
    case 4: value=&p.user_param; length=sizeof(p.user_param); break;
    case 5: value=&p.mtime; length=sizeof(p.mtime); break;
    default: return ERR_PARAMETER;
    }
    if (length>size) length=size;
    memcpy(buffer,value,length);
    if (got) *got=length;
    return 0;
}
/* No separate backups are kept: unmounting with a backup commits like an unmount, and there is never one to check or
 * restore. */
static ABI int32_t save_umount_with_backup(const MountPoint *point) { return save_umount(point); }
static ABI int32_t save_no_backup(const void *check) {
    if (!initialized) return ERR_NOT_INITIALIZED;
    return check ? ERR_NOT_FOUND : ERR_PARAMETER;
}
static ABI int32_t save_clear_progress(void) { return 0; }
static ABI int32_t save_icon(const MountPoint *point, const Icon *icon) {
    if (!initialized) return ERR_NOT_INITIALIZED;
    if (!icon || !icon->buffer) return ERR_PARAMETER;
    pthread_mutex_lock(&lock);
    int slot=slot_of(point);
    int32_t r=ERR_NOT_MOUNTED;
    if (slot>=0) {
        char path[700]; snprintf(path,sizeof(path),"%s/icon0.png",slots[slot].meta);
        r=write_file_atomic(path,icon->buffer,icon->data_size) ? ERR_INTERNAL : 0;
    }
    pthread_mutex_unlock(&lock);
    return r;
}
static ABI int32_t save_delete(const Delete *d) {
    if (!initialized) return ERR_NOT_INITIALIZED;
    if (!d || !d->dir || !valid_name(d->dir->data,sizeof(d->dir->data)) || internal_name(d->dir->data)) return ERR_PARAMETER;
    char base[600], host[640], meta[680], extra[720];
    root(d->user,d->title ? d->title->data : NULL,base,sizeof(base));
    snprintf(host,sizeof(host),"%s/%s",base,d->dir->data);
    snprintf(meta,sizeof(meta),"%s/%s.sce_sys",base,d->dir->data);
    struct stat st;
    if (stat(host,&st)) return ERR_NOT_FOUND;
    remove_tree(host);
    remove_tree(meta);
    sibling(host,WORK_SUFFIX,extra,sizeof(extra)); remove_tree(extra);
    sibling(host,OLD_SUFFIX,extra,sizeof(extra)); remove_tree(extra);
    sibling(host,COMMIT_SUFFIX,extra,sizeof(extra)); remove(extra);
    printf("Runtime: save data '%s' deleted\n",d->dir->data);
    return 0;
}
/* SQL-LIKE pattern: % any run, _ one character. */
static int like(const char *s, const char *p) {
    if (!*p) return !*s;
    if (*p=='%') { for (;;++s) { if (like(s,p+1)) return 1; if (!*s) return 0; } }
    return *s && (*p=='_' || *p==*s) && like(s+1,p+1);
}
typedef struct { char name[32]; Param param; } Entry;
static uint32_t sort_key, sort_order;
static int compare(const void *a, const void *b) {
    const Entry *x=a, *y=b;
    int c = sort_key==1 ? (x->param.user_param>y->param.user_param)-(x->param.user_param<y->param.user_param)
          : sort_key==3 ? (x->param.mtime>y->param.mtime)-(x->param.mtime<y->param.mtime)
          : strcmp(x->name,y->name);
    return sort_order ? -c : c;
}
static int is_mounted(const char *host) {
    for (int i=0;i<SLOTS;++i) if (slots[i].used && !strcmp(slots[i].host,host)) return 1;
    return 0;
}
/* The game lists before it mounts: a save left mid-swap must not look like an empty slot it may overwrite. */
static void recover_all(const char *base) {
    pthread_mutex_lock(&lock);
    DIR *d=opendir(base);
    for (struct dirent *e; d && (e=readdir(d));) {
        const char *suffix=ends_with(e->d_name,COMMIT_SUFFIX) ? COMMIT_SUFFIX : WORK_SUFFIX;
        if (!ends_with(e->d_name,suffix)) continue;
        char host[640];
        snprintf(host,sizeof(host),"%s/%.*s",base,(int)(strlen(e->d_name)-strlen(suffix)),e->d_name);
        if (!is_mounted(host)) recover(host);
    }
    if (d) closedir(d);
    pthread_mutex_unlock(&lock);
}
static ABI int32_t save_search(const SearchCond *cond, SearchResult *result) {
    if (!initialized) return ERR_NOT_INITIALIZED;
    if (!cond || !result) return ERR_PARAMETER;
    char base[600];
    root(cond->user,cond->title ? cond->title->data : NULL,base,sizeof(base));
    Entry *entries=NULL; size_t count=0, capacity=0;
    recover_all(base);
    DIR *d=opendir(base);
    for (struct dirent *e; d && (e=readdir(d));) {
        size_t n=strlen(e->d_name);
        if (e->d_name[0]=='.' || n>=32 || (n>8 && !strcmp(e->d_name+n-8,".sce_sys")) || internal_name(e->d_name)) continue;
        if (cond->dir && cond->dir->data[0] && !like(e->d_name,cond->dir->data)) continue;
        if (count==capacity) { capacity=capacity ? capacity*2 : 16; entries=realloc(entries,capacity*sizeof(*entries)); }
        snprintf(entries[count].name,32,"%s",e->d_name);
        char meta[680]; snprintf(meta,sizeof(meta),"%s/%s.sce_sys",base,e->d_name);
        read_param(meta,&entries[count].param);
        ++count;
    }
    if (d) closedir(d);
    sort_key=cond->key; sort_order=cond->order;
    if (count) qsort(entries,count,sizeof(*entries),compare);
    result->hits=(uint32_t)count;
    uint32_t set=count<result->names_capacity ? (uint32_t)count : result->names_capacity;
    for (uint32_t i=0;i<set;++i) {
        if (result->names) memcpy(result->names[i].data,entries[i].name,32);
        if (result->params) result->params[i]=entries[i].param;
        if (result->infos) { memset(&result->infos[i],0,sizeof(SearchInfo)); result->infos[i].blocks=32768; result->infos[i].free_blocks=16384; }
    }
    result->set_count=set;
    free(entries);
    return 0;
}
/* SaveDataMemory: one fixed-size blob per user/title. */
static ABI int32_t memory_setup(int32_t user, uint64_t size, const Param *param) {
    if (!initialized) return ERR_NOT_INITIALIZED;
    if (!size) return ERR_PARAMETER;
    char base[600], dir[640];
    root(user,NULL,base,sizeof(base));
    snprintf(dir,sizeof(dir),"%s.memory",base);
    if (make_dirs(dir)) return ERR_INTERNAL;
    pthread_mutex_lock(&lock);
    snprintf(memory_path,sizeof(memory_path),"%s/memory.dat",dir);
    FILE *f=fopen(memory_path,"r+b");
    if (!f) f=fopen(memory_path,"w+b");
    int32_t r=ERR_INTERNAL;
    if (f) {
        fseek(f,0,SEEK_END);
        if ((uint64_t)ftell(f)<size && ftruncate(fileno(f),(off_t)size)) goto done;
        memory_size=size; r=0;
    done:
        fclose(f);
    }
    if (!r && param) write_param(dir,param);
    pthread_mutex_unlock(&lock);
    if (!r) printf("Runtime: save data memory ready (%llu bytes)\n",(unsigned long long)size);
    return r;
}
static int32_t memory_io(void *buffer, uint64_t size, int64_t offset, int write) {
    if (!initialized) return ERR_NOT_INITIALIZED;
    if (!buffer || offset<0) return ERR_PARAMETER;
    pthread_mutex_lock(&lock);
    if (!memory_size) { pthread_mutex_unlock(&lock); return ERR_MEMORY_NOT_READY; }
    if ((uint64_t)offset+size>memory_size) { pthread_mutex_unlock(&lock); return ERR_PARAMETER; }
    FILE *f=fopen(memory_path,"r+b");
    int32_t r=ERR_INTERNAL;
    if (f && !fseek(f,offset,SEEK_SET) &&
        (write ? fwrite(buffer,1,size,f) : fread(buffer,1,size,f))==size) r=0;
    if (f) fclose(f);
    if (!r && write) ++memory_writes;
    pthread_mutex_unlock(&lock);
    return r;
}
static ABI int32_t memory_get(int32_t user, void *buffer, uint64_t size, int64_t offset) { (void)user; return memory_io(buffer,size,offset,0); }
static ABI int32_t memory_set(int32_t user, void *buffer, uint64_t size, int64_t offset) { (void)user; return memory_io(buffer,size,offset,1); }

static const RuntimeExport exports[]={
    {"sceSaveDataInitialize",save_initialize}, {"sceSaveDataInitialize2",save_initialize},
    {"sceSaveDataInitialize3",save_initialize}, {"sceSaveDataTerminate",save_terminate},
    {"sceSaveDataMount",save_mount}, {"sceSaveDataMount2",save_mount2}, {"sceSaveDataUmount",save_umount}, {"sceSaveDataGetMountInfo",save_get_mount_info},
    {"sceSaveDataSetParam",save_set_param}, {"sceSaveDataGetParam",save_get_param},
    {"sceSaveDataUmountWithBackup",save_umount_with_backup}, {"sceSaveDataCheckBackupData",save_no_backup},
    {"sceSaveDataRestoreBackupData",save_no_backup}, {"sceSaveDataClearProgress",save_clear_progress},
    {"sceSaveDataSaveIcon",save_icon}, {"sceSaveDataDelete",save_delete},
    {"sceSaveDataDirNameSearch",save_search},
    {"sceSaveDataSetupSaveDataMemory",memory_setup}, {"sceSaveDataGetSaveDataMemory",memory_get},
    {"sceSaveDataSetSaveDataMemory",memory_set},
};
uintptr_t runtime_savedata_resolve(const char *name) { return RUNTIME_LOOKUP(exports,name); }
void runtime_savedata_report(void) {
    printf("Runtime: save data mounts=%zu, commits=%zu, failed commits=%zu (refused=%zu), pending reads=%zu, "
           "failed params=%zu, memory writes=%zu, not-found probes=%zu, "
           "failed mounts=%zu\n",mounts_done,commits_done,failed_commits,refused_commits,pending_reads,failed_params,memory_writes,
           __atomic_load_n(&missing_probes,__ATOMIC_RELAXED),__atomic_load_n(&failed_mounts,__ATOMIC_RELAXED));
}
