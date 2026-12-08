/* Linux guest memory: sparse backing, aliases, protection, executable allocation, guest ABI and release.
 * The counterpart of memory_windows_tests.c; includes the implementation so its host calls can be failed on demand. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include "runtime.h"
uintptr_t runtime_lookup(const RuntimeExport *table, size_t count, const char *name) {
    for (size_t i=0;i<count;++i) if (!strcmp(table[i].name,name)) return (uintptr_t)table[i].function;
    return 0;
}
void runtime_log_flush(void) {}
int32_t *runtime_errno(void) { static int32_t value; return &value; }
static int fail_pool_creation, fail_mapping;
static int test_memfd_create(const char *name, unsigned flags) {
    if (fail_pool_creation) { errno=ENOMEM; return -1; }
    return memfd_create(name,flags);
}
/* Only mappings of the pool fail: the reservation of the guest range stays real. */
static void *test_mmap(void *address, size_t size, int prot, int flags, int fd, off_t offset) {
    if (fail_mapping && fd>=0) { errno=ENOMEM; return MAP_FAILED; }
    return mmap(address,size,prot,flags,fd,offset);
}
#define memfd_create test_memfd_create
#define mmap test_mmap
#include "../src/runtime_memory.c"
#undef memfd_create
#undef mmap
static int checks, failures;
#define CHECK(x) do { ++checks; if (!(x)) { ++failures; printf("FAIL %d: %s (errno %d)\n",__LINE__,#x,errno); } } while(0)

typedef struct { int mapped, protection, pool; } Page;
/* What the kernel itself reports for the page holding address. */
static Page page_at(const void *address) {
    Page page={0,0,0};
    FILE *maps=fopen("/proc/self/maps","r");
    if (!maps) return page;
    char line[1024];
    while (fgets(line,sizeof(line),maps)) {
        uint64_t start, end; char perms[5];
        if (sscanf(line,"%" SCNx64 "-%" SCNx64 " %4s",&start,&end,perms)!=3) continue;
        if ((uint64_t)(uintptr_t)address<start || (uint64_t)(uintptr_t)address>=end) continue;
        page.mapped=1;
        page.protection=(perms[0]=='r' ? PROT_READ : 0)|(perms[1]=='w' ? PROT_WRITE : 0)|(perms[2]=='x' ? PROT_EXEC : 0);
        page.pool=strstr(line,"memfd:cfb-guest-memory")!=NULL;
        break;
    }
    fclose(maps);
    return page;
}
/* Reserved guest address space: inaccessible and backed by nothing of the pool. */
static int reserved_at(const void *address) {
    Page page=page_at(address);
    return page.mapped && !page.protection && !page.pool;
}
static int protection_at(const void *address) {
    Page page=page_at(address);
    return page.mapped && page.pool ? page.protection : -1;
}
/* Memory the pool really holds. */
static uint64_t pool_allocated(void) {
    struct stat info;
    return fstat(pool_fd,&info) ? 0 : (uint64_t)info.st_blocks*512;
}
static int pool_has_data(uint64_t offset, uint64_t size) {
    off_t at=lseek(pool_fd,(off_t)offset,SEEK_DATA);
    if (at<0) return errno!=ENXIO;
    return (uint64_t)at<offset+size;
}
/* This process's private memory: an alias backed by its own pages would show here. */
static uint64_t anonymous_bytes(void) {
    FILE *status=fopen("/proc/self/status","r");
    if (!status) return 0;
    char line[256];
    uint64_t kib=0;
    while (fgets(line,sizeof(line),status))
        if (sscanf(line,"RssAnon: %" SCNu64,&kib)==1) break;
    fclose(status);
    return kib*1024;
}
int main(void) {
    setvbuf(stdout,NULL,_IONBF,0);
    fail_pool_creation=1;
    CHECK(runtime_memory_prepare()!=0);
    CHECK(backing_base==NULL && pool_fd<0);
    fail_pool_creation=0;
    fail_mapping=1;
    CHECK(runtime_memory_prepare()!=0);
    CHECK(backing_base==NULL && pool_fd<0);
    fail_mapping=0;
    CHECK(runtime_memory_prepare()==0);
    CHECK(backing_base!=NULL && pool_fd>=0);
    if (!backing_base) return 1;
    CHECK(pool_allocated()<(POOL_SIZE+FLEX_SPAN)/4);
    CHECK(runtime_memory_prepare()==0);
    CHECK(reserved_at((void *)USER_MIN));

    void *at=NULL;
    CHECK(map_flexible(&at,4*PAGE,3,0)==0);
    if (!at) return 1;
    unsigned char *code=at;
    code[0]=0xb8; code[1]=42; code[2]=0; code[3]=0; code[4]=0; code[5]=0xc3;
    CHECK(kernel_mprotect(at,4*PAGE,7)==0);
    CHECK(((int (*)(void))at)()==42);
    CHECK(kernel_mprotect(at,4*PAGE,1)==0);
    CHECK(protection_at(at)==PROT_READ);
    CHECK(kernel_mprotect(at,4*PAGE,5)==0);
    CHECK(protection_at(at)==(PROT_READ|PROT_EXEC));
    CHECK(kernel_mprotect(at,4*PAGE,7)==0);
    CHECK(protection_at(at)==(PROT_READ|PROT_WRITE|PROT_EXEC));
    /* The guest's calling convention: first argument in rdi, second in rsi. mov rax,rdi; sub rax,rsi; ret */
    static const unsigned char difference[]={0x48,0x89,0xf8,0x48,0x29,0xf0,0xc3};
    memcpy(code+64,difference,sizeof(difference));
    CHECK(((uint64_t (ABI *)(uint64_t,uint64_t))(code+64))(50,8)==42);
    CHECK(kernel_mprotect(at,4*PAGE,3)==0);
    CHECK(protection_at(at)==(PROT_READ|PROT_WRITE));
    runtime_memory_gpu_protect((uintptr_t)at,4*PAGE,0,0);
    CHECK(protection_at(at)==0);
    runtime_memory_gpu_protect((uintptr_t)at,4*PAGE,1,1);
    CHECK(protection_at(at)==(PROT_READ|PROT_WRITE));
    CHECK(kernel_mprotect(at,4*PAGE,1)==0);
    const unsigned char marker=17;
    CHECK(runtime_memory_write_backing((uintptr_t)at,&marker,1));
    CHECK(*(unsigned char *)at==marker);
    CHECK(direct_unmap(at,4*PAGE)==0);
    CHECK(reserved_at(at));
    at=NULL; CHECK(map_flexible(&at,4*PAGE,3,0)==0); CHECK(at && *(unsigned char *)at==0); CHECK(direct_unmap(at,4*PAGE)==0);

    void *executable=NULL;
    CHECK(map_flexible(&executable,PAGE,7,0)==0);
    if (executable) {
        *(unsigned char *)executable=0xc3;
        CHECK(protection_at(executable)==(PROT_READ|PROT_WRITE|PROT_EXEC));
        CHECK(kernel_mprotect(executable,PAGE,5)==0);
        CHECK(protection_at(executable)==(PROT_READ|PROT_EXEC));
        CHECK(direct_unmap(executable,PAGE)==0);
    }
    int64_t phys=-1;
    void *direct_code=NULL;
    CHECK(direct_allocate(0,INT64_MAX,PAGE,0,3,&phys)==0);
    CHECK(direct_map(&direct_code,PAGE,7,0,phys,0)==0);
    if (direct_code) {
        *(unsigned char *)direct_code=0xc3;
        CHECK(protection_at(direct_code)==(PROT_READ|PROT_WRITE|PROT_EXEC));
        ((void (*)(void))direct_code)();
        CHECK(direct_unmap(direct_code,PAGE)==0);
    }
    CHECK(direct_release(phys,PAGE)==0);

    const uint64_t charged=128u<<20;
    CHECK(direct_allocate(0,INT64_MAX,charged,0,3,&phys)==0);
    void *first=NULL,*second=NULL;
    CHECK(direct_map(&first,charged,3,0,phys,0)==0);
    CHECK(direct_map(&second,charged,3,0,phys,0)==0);
    if (!first || !second) return 1;
    const uint64_t held_before=pool_allocated(), private_before=anonymous_bytes();
    memset(first,1,charged);
    const uint64_t held_first=pool_allocated();
    memset(second,2,charged);
    const uint64_t held_second=pool_allocated(), private_after=anonymous_bytes();
    CHECK((int64_t)(held_first-held_before)>=(int64_t)(charged*3/4));
    CHECK((int64_t)(held_second-held_first)<(int64_t)(charged/2));
    CHECK((int64_t)(private_after-private_before)<(int64_t)(charged/2));
    CHECK(((unsigned char *)first)[charged-1]==2);
    CHECK(direct_unmap(first,charged)==0); CHECK(direct_unmap(second,charged)==0); CHECK(direct_release(phys,charged)==0);

    CHECK(direct_allocate(0,INT64_MAX,8*PAGE,0,3,&phys)==0);
    first=NULL; second=NULL;
    CHECK(direct_map(&first,8*PAGE,3,0,phys,0)==0); CHECK(direct_map(&second,8*PAGE,3,0,phys,0)==0);
    CHECK(first && second && first!=second);
    if (!first || !second) return 1;
    ((uint64_t *)first)[3]=UINT64_C(0x1122334455667788);
    CHECK(((uint64_t *)second)[3]==UINT64_C(0x1122334455667788));
    ((uint64_t *)second)[5]=UINT64_C(0x8877665544332211);
    CHECK(((uint64_t *)first)[5]==UINT64_C(0x8877665544332211));

    void *failed=NULL; fail_mapping=1;
    CHECK(map_flexible(&failed,PAGE,3,0)==NO_MEMORY);
    CHECK(((uint64_t *)first)[3]==UINT64_C(0x1122334455667788));
    void *replacement=first;
    CHECK(map_flexible(&replacement,PAGE,3,MAP_FIXED_FLAG)==NO_MEMORY);
    replacement=first;
    CHECK(direct_map(&replacement,PAGE,3,MAP_FIXED_FLAG,phys,0)==NO_MEMORY);
    fail_mapping=0;
    CHECK(((uint64_t *)first)[3]==UINT64_C(0x1122334455667788));
    CHECK(((uint64_t *)second)[3]==UINT64_C(0x1122334455667788));
    void *start=NULL,*end=NULL; uint32_t prot=0;
    CHECK(query_protection(first,&start,&end,&prot)==0 && start==first && end>=(void *)((char *)first+8*PAGE) && prot==3);
    failed=NULL; CHECK(map_flexible(&failed,PAGE,3,0)==0); CHECK(direct_unmap(failed,PAGE)==0);

    CHECK(kernel_mprotect(first,2*PAGE,1)==0);
    CHECK(direct_unmap((char *)first+2*PAGE,2*PAGE)==0);
    CHECK(protection_at(first)==PROT_READ);
    CHECK(((uint64_t *)first)[3]==UINT64_C(0x1122334455667788));
    CHECK(direct_unmap(first,2*PAGE)==0); CHECK(direct_unmap((char *)first+4*PAGE,4*PAGE)==0);
    CHECK(direct_unmap(second,8*PAGE)==0); CHECK(direct_release(phys,8*PAGE)==0);
    int64_t reused_phys=-1; void *reused=NULL; CHECK(direct_allocate(0,INT64_MAX,8*PAGE,0,3,&reused_phys)==0);
    CHECK(reused_phys==phys);
    CHECK(direct_map(&reused,8*PAGE,3,0,reused_phys,0)==0);
    CHECK(reused && ((uint64_t *)reused)[3]==0 && ((uint64_t *)reused)[5]==0);
    CHECK(direct_unmap(reused,8*PAGE)==0); CHECK(direct_release(reused_phys,8*PAGE)==0);

    const int64_t untouched=INT64_C(2)<<30;
    CHECK(direct_allocate(untouched,INT64_MAX,8*PAGE,0,3,&phys)==0);
    CHECK(phys==untouched);
    void *partial=NULL; CHECK(direct_map(&partial,2*PAGE,3,0,phys,0)==0);
    if (partial) *(unsigned char *)partial=0x77;
    CHECK(!pool_has_data((uint64_t)phys+2*PAGE,6*PAGE));
    CHECK(direct_unmap(partial,2*PAGE)==0); CHECK(direct_release(phys,8*PAGE)==0);
    CHECK(!pool_has_data((uint64_t)untouched,8*PAGE));
    partial=NULL; CHECK(direct_allocate(untouched,INT64_MAX,8*PAGE,0,3,&phys)==0);
    CHECK(phys==untouched);
    CHECK(direct_map(&partial,2*PAGE,3,0,phys,0)==0);
    CHECK(partial && *(unsigned char *)partial==0);
    CHECK(direct_unmap(partial,2*PAGE)==0); CHECK(direct_release(phys,8*PAGE)==0);

    int64_t high=(int64_t)(POOL_SIZE-65536); CHECK(direct_allocate(high,(int64_t)POOL_SIZE,65536,65536,3,&phys)==0);
    CHECK(direct_release(phys,65536)==0);
    CHECK(!pool_has_data((uint64_t)high,65536));

    CHECK(pool_expand(0,INT64_MAX,65536,65536,&phys)==0);
    void *reserved=NULL; CHECK(pool_reserve(NULL,65536,65536,0,&reserved)==0);
    if (!reserved) return 1;
    CHECK(reserved_at(reserved));
    CHECK(pool_commit(reserved,65536,3,3,0)==0); memset(reserved,0x5a,65536);
    CHECK(protection_at(reserved)==(PROT_READ|PROT_WRITE));
    CHECK(pool_decommit(reserved,65536,0)==0);
    CHECK(reserved_at(reserved));
    CHECK(pool_commit(reserved,65536,3,3,0)==0);
    CHECK(pool_decommit(reserved,65536,0)==0);
    printf("Linux memory: %d checks, %d failures\n",checks,failures);
    return failures ? 1 : 0;
}
