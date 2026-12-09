// arm64run: runs an arm64 (Apple silicon) macOS program inside Orchard's Intel macOS.
//
// The program's instructions run on an emulated ARM processor (Unicorn). Everything else is real
// macOS: the program and the translator share one address space (an address means the same in
// both), so a call into the macOS kernel is passed on as it is, with only the registers moved from
// the ARM convention (number in x16, arguments in x0-x7, carry flag on error) to the Intel one.
//
// A program that uses libSystem starts in Apple's own arm64 dyld, which loads Apple's arm64
// libraries from an arm64e shared cache (mapped privately: the kernel's shared region is the Intel
// one). Memory the kernel gives the program (mmap, vm_allocate, messages) is mapped into the
// emulated processor the first time the program touches it.
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <mach/mach_vm.h>
#include <mach-o/dyld.h>
#include <mach-o/fat.h>
#include <mach-o/loader.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <unistd.h>
#include <unicorn/unicorn.h>

#ifndef CPU_TYPE_ARM64
#define CPU_TYPE_ARM64 (CPU_TYPE_ARM | CPU_ARCH_ABI64)
#endif
#ifndef MACH64_MSG_VECTOR
#define MACH64_MSG_VECTOR 0x0000000100000000ull   // mach_msg2: data is a vector, not one buffer
#endif
#define ARM_THREAD_STATE64 6
#define STACK_BASE 0x170000000ull     // the main thread's stack, below the arm64 shared cache
#define STACK_SIZE (8ull << 20)
#define DYLD_BASE 0x160000000ull       // where arm64 dyld is loaded (it is position independent)
#define COMMPAGE_RW 0xFFFFFC000ull     // _COMM_PAGE64_BASE_ADDRESS
#define COMMPAGE_RO 0xFFFFF4000ull     // _COMM_PAGE64_RO_ADDRESS
#define PAGE 4096ull

static int trace = 0;
static void die(const char *what) { fprintf(stderr, "arm64run: %s\n", what); exit(127); }
static void die_uc(const char *what, uc_err e) { fprintf(stderr, "arm64run: %s: %s\n", what, uc_strerror(e)); exit(127); }

// ---- processors: every arm64 thread runs on a host thread of its own, with an emulated processor
// (Unicorn engine) of its own. They share all memory, as threads do. Unicorn is patched to translate
// for processors running at the same time (patches/unicorn-parallel.patch).

struct range { uint64_t s, e; };

struct cpu {
    uc_engine *engine;
    int id;                       // for traces: 0 is the main thread
    struct range *mapped;         // what this processor has mapped, sorted, no overlaps
    size_t nmapped, capmapped;
    uint64_t inval_seen;          // how many of the shared invalidations it has applied
    int done;                     // the thread ended, or (workqueue) went back to the kernel
    uint64_t ret_events;          // workqueue: what the thread gave back with its return
    int ret_nevents;
    uint64_t wq_self, wq_stacklow;// workqueue: the arm64 pthread and stack of this host thread
    int wq_used;                  // it ran before: the next start is a reuse
    mach_port_t kport;            // the thread's port, as the kernel gives it to libpthread
    // What it is doing, for the SIGINFO report: the call it is in (number as in x16), if busy.
    volatile int busy;
    int64_t call;
    uint64_t call_args[4], call_pc, call_lr, call_fp;
};

static __thread struct cpu *cpu;  // the processor of the calling host thread
static struct cpu *volatile all_cpus[256];   // by id % 256, for the SIGINFO report
#define uc (cpu->engine)
static int next_cpu_id;
#define TRACE(...) do { if (trace) { fprintf(stderr, "[arm64run %d] ", cpu ? cpu->id : -1); fprintf(stderr, __VA_ARGS__); } } while (0)

// libpthread's registration (bsdthread_register): where new threads start, and its layout.
static uint64_t arm64_thread_start, arm64_wqthread, arm64_pthread_size;
static uint32_t arm64_tsd_offset;

// ---- memory: every region is mapped at the same address for the host and the emulated processors.
// A processor maps host memory the first time it touches it. When the program unmaps memory or
// changes its protection, the processor that made the call forgets it at once, and the others when
// they next enter arm64run (system call, fault): an invalidation is queued for them.

static uint64_t page_down(uint64_t a) { return a & ~(PAGE - 1); }
static uint64_t page_up(uint64_t a) { return (a + PAGE - 1) & ~(PAGE - 1); }

static void add_range(uint64_t s, uint64_t e) {
    if (cpu->nmapped == cpu->capmapped) {
        cpu->capmapped = cpu->capmapped ? cpu->capmapped * 2 : 64;
        cpu->mapped = realloc(cpu->mapped, cpu->capmapped * sizeof *cpu->mapped);
    }
    size_t i = 0;
    while (i < cpu->nmapped && cpu->mapped[i].s < s) ++i;
    memmove(cpu->mapped + i + 1, cpu->mapped + i, (cpu->nmapped - i) * sizeof *cpu->mapped);
    cpu->mapped[i] = (struct range){s, e};
    ++cpu->nmapped;
}

// Maps [s, e) into this processor, skipping what it already has.
static void map_missing(uint64_t s, uint64_t e, int prot) {
    s = page_down(s); e = page_up(e);
    uint64_t at = s;
    size_t i = 0;
    while (at < e) {
        while (i < cpu->nmapped && cpu->mapped[i].e <= at) ++i;
        uint64_t stop = e;
        if (i < cpu->nmapped && cpu->mapped[i].s <= at) { at = cpu->mapped[i].e; continue; }
        if (i < cpu->nmapped && cpu->mapped[i].s < stop) stop = cpu->mapped[i].s;
        uc_err err = uc_mem_map_ptr(uc, at, stop - at, prot & UC_PROT_ALL, (void *)at);
        if (err != UC_ERR_OK) {
            fprintf(stderr, "arm64run: mapping %#llx-%#llx: %s\n", at, stop, uc_strerror(err));
            exit(127);
        }
        add_range(at, stop);
        TRACE("map %#llx-%#llx prot %d\n", at, stop, prot);
        at = stop;
    }
}

// This processor drops whatever it has mapped in [s, e) (whole regions: Unicorn can't split one
// mapped from a pointer). What's still there in the host is mapped again on the next touch, with
// the host's protection then.
static void forget(uint64_t s, uint64_t e) {
    s = page_down(s); e = page_up(e);
    for (size_t i = 0; i < cpu->nmapped;) {
        struct range r = cpu->mapped[i];
        if (r.e <= s || r.s >= e) { ++i; continue; }
        uc_mem_unmap(uc, r.s, r.e - r.s);
        memmove(cpu->mapped + i, cpu->mapped + i + 1, (cpu->nmapped - i - 1) * sizeof *cpu->mapped);
        --cpu->nmapped;
        TRACE("unmap %#llx-%#llx\n", r.s, r.e);
    }
}

#define NINVAL 1024
static struct range inval[NINVAL];
static uint64_t ninval;           // invalidations queued so far (inval[] keeps the last NINVAL)
static pthread_mutex_t inval_lock = PTHREAD_MUTEX_INITIALIZER;

// Applies the invalidations other processors queued since this one last looked.
static void catch_up(void) {
    if (__atomic_load_n(&ninval, __ATOMIC_ACQUIRE) == cpu->inval_seen) return;
    pthread_mutex_lock(&inval_lock);
    if (ninval - cpu->inval_seen > NINVAL) forget(0, UINT64_MAX & ~(PAGE - 1));
    else for (uint64_t k = cpu->inval_seen; k < ninval; ++k) forget(inval[k % NINVAL].s, inval[k % NINVAL].e);
    cpu->inval_seen = ninval;
    pthread_mutex_unlock(&inval_lock);
}

// Queues [s, e) for the other processors to forget. Returns the count with it.
static uint64_t queue_invalidation(uint64_t s, uint64_t e) {
    pthread_mutex_lock(&inval_lock);
    inval[ninval % NINVAL] = (struct range){page_down(s), page_up(e)};
    uint64_t n = ninval + 1;
    __atomic_store_n(&ninval, n, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&inval_lock);
    return n;
}

// The program unmapped [s, e) or changed its protection: no processor may keep its old view.
static void invalidate(uint64_t s, uint64_t e) {
    catch_up();
    forget(s, e);
    uint64_t n = queue_invalidation(s, e);
    if (cpu->inval_seen == n - 1) cpu->inval_seen = n;   // else others queued too: catch up later
}

// Host memory at exactly addr (it has to be free).
static void *alloc_at(uint64_t addr, uint64_t size) {
    void *p = mmap((void *)addr, size, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE | MAP_FIXED, -1, 0);
    if (p == MAP_FAILED) die("can't reserve memory at the program's address");
    return p;
}

// The host region at addr, if any: its bounds and protection.
static bool host_region(uint64_t addr, uint64_t *s, uint64_t *e, int *prot) {
    mach_vm_address_t a = addr;
    mach_vm_size_t sz = 0;
    vm_region_basic_info_data_64_t info;
    mach_msg_type_number_t n = VM_REGION_BASIC_INFO_COUNT_64;
    mach_port_t obj;
    if (mach_vm_region(mach_task_self(), &a, &sz, VM_REGION_BASIC_INFO_64, (vm_region_info_t)&info, &n, &obj) != KERN_SUCCESS ||
        a > addr || addr >= a + sz)
        return false;
    *s = a; *e = a + sz;
    // The host's memory has no execute permission (see on_svc): readable is executable here.
    *prot = (info.protection & VM_PROT_READ) ? (info.protection | UC_PROT_EXEC) & UC_PROT_ALL : 0;
    return true;
}

static const char *access_name(uc_mem_type type) {
    switch (type) {
    case UC_MEM_FETCH_UNMAPPED: case UC_MEM_FETCH_PROT: return "execution";
    case UC_MEM_WRITE_UNMAPPED: case UC_MEM_WRITE_PROT: return "write";
    default: return "read";
    }
}

// The program touched memory it can't: report it and end the program here. (Unicorn would only
// stop at the end of the block, after running the rest of it without the failed access.)
static void __attribute__((noreturn)) fatal_fault(const char *what, uc_mem_type type, uint64_t addr) {
    uint64_t pc, lr;
    uc_reg_read(uc, UC_ARM64_REG_PC, &pc);
    uc_reg_read(uc, UC_ARM64_REG_LR, &lr);
    fprintf(stderr, "arm64run: %s of %s at %#llx (pc %#llx, lr %#llx, thread %d)\n", access_name(type), what,
            addr, pc, lr, cpu->id);
    exit(134);
}

// The processor touched an address it doesn't have: if the host has memory there (the kernel
// mapped it for the program), map the whole host region in and carry on.
static bool hook_unmapped(uc_engine *u, uc_mem_type type, uint64_t addr, int size, int64_t value, void *user) {
    (void)u; (void)size; (void)value; (void)user;
    catch_up();
    uint64_t s, e;
    int prot;
    if (host_region(addr, &s, &e, &prot) && prot) {
        map_missing(s, e, prot);
        return true;
    }
    fatal_fault("unmapped memory", type, addr);
}

// The processor's view of the protection is out of date when another thread changed it: look again.
static bool hook_prot(uc_engine *u, uc_mem_type type, uint64_t addr, int size, int64_t value, void *user) {
    (void)u; (void)size; (void)value; (void)user;
    catch_up();
    uint64_t s, e;
    int prot;
    int need = type == UC_MEM_WRITE_PROT ? UC_PROT_WRITE : type == UC_MEM_FETCH_PROT ? UC_PROT_EXEC : UC_PROT_READ;
    if (host_region(addr, &s, &e, &prot) && (prot & need)) {
        forget(s, e);
        map_missing(s, e, prot);
        return true;
    }
    fatal_fault("protected memory", type, addr);
}

// ---- loading Mach-O images

struct image {
    uint64_t base;        // where its mach header is
    uint64_t entry;       // LC_UNIXTHREAD pc, slid
    uint64_t main_off;    // LC_MAIN entryoff (0 if none)
    char dylinker[1024];  // LC_LOAD_DYLINKER
};

static const uint8_t *arm64_slice(const uint8_t *file, size_t size) {
    const struct fat_header *fh = (const struct fat_header *)file;
    if (size >= sizeof *fh && OSSwapBigToHostInt32(fh->magic) == FAT_MAGIC) {
        uint32_t n = OSSwapBigToHostInt32(fh->nfat_arch);
        const struct fat_arch *fa = (const struct fat_arch *)(fh + 1);
        for (uint32_t i = 0; i < n; ++i)
            if ((cpu_type_t)OSSwapBigToHostInt32(fa[i].cputype) == CPU_TYPE_ARM64)
                return file + OSSwapBigToHostInt32(fa[i].offset);
        die("the program has no arm64 code");
    }
    return file;
}

// Loads an image at load_base (0: at its own addresses). Segments are copied into anonymous
// memory, as the kernel would map them.
static void load_image(const char *path, uint64_t load_base, struct image *img) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) { fprintf(stderr, "arm64run: can't open %s\n", path); exit(127); }
    struct stat st;
    fstat(fd, &st);
    const uint8_t *file = mmap(NULL, st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (file == MAP_FAILED) die("can't read the program");
    const uint8_t *m = arm64_slice(file, st.st_size);
    const struct mach_header_64 *mh = (const struct mach_header_64 *)m;
    if (mh->magic != MH_MAGIC_64 || mh->cputype != CPU_TYPE_ARM64) { fprintf(stderr, "arm64run: %s is not arm64\n", path); exit(127); }

    // The slide: from the lowest segment to load_base.
    uint64_t low = UINT64_MAX;
    const uint8_t *lc = (const uint8_t *)(mh + 1);
    for (uint32_t i = 0; i < mh->ncmds; ++i, lc += ((const struct load_command *)lc)->cmdsize) {
        const struct segment_command_64 *seg = (const struct segment_command_64 *)lc;
        if (seg->cmd == LC_SEGMENT_64 && seg->filesize && seg->vmaddr < low) low = seg->vmaddr;
    }
    uint64_t slide = load_base ? load_base - low : 0;

    memset(img, 0, sizeof *img);
    lc = (const uint8_t *)(mh + 1);
    for (uint32_t i = 0; i < mh->ncmds; ++i, lc += ((const struct load_command *)lc)->cmdsize) {
        const struct load_command *c = (const struct load_command *)lc;
        if (c->cmd == LC_SEGMENT_64) {
            const struct segment_command_64 *seg = (const struct segment_command_64 *)c;
            if (seg->vmsize == 0 || (seg->initprot == 0 && seg->maxprot == 0)) continue;   // __PAGEZERO
            uint64_t at = seg->vmaddr + slide;
            uint8_t *p = alloc_at(at, seg->vmsize);
            if (seg->filesize) memcpy(p, m + seg->fileoff, seg->filesize);
            if (seg->fileoff == 0 && seg->filesize) img->base = at;
            map_missing(at, at + seg->vmsize, seg->initprot | UC_PROT_READ);
            TRACE("%s %-16.16s %#llx-%#llx prot %d\n", path, seg->segname, at, at + seg->vmsize, seg->initprot);
        } else if (c->cmd == LC_UNIXTHREAD) {
            const uint32_t *t = (const uint32_t *)(c + 1);
            if (t[0] != ARM_THREAD_STATE64) die("unknown thread state");
            img->entry = ((const uint64_t *)(t + 2))[32] + slide;   // x0-x28, fp, lr, sp, pc
        } else if (c->cmd == LC_MAIN) {
            img->main_off = ((const struct entry_point_command *)c)->entryoff;
        } else if (c->cmd == LC_LOAD_DYLINKER) {
            const struct dylinker_command *d = (const struct dylinker_command *)c;
            snprintf(img->dylinker, sizeof img->dylinker, "%s", (const char *)c + d->name.offset);
        }
    }
}

// ---- the commpage: what the kernel shares with every arm64 process, as on an Apple silicon Mac
// (osfmk/arm/cpu_capabilities.h). Its fields at the same offsets in the read-write and read-only
// pages.

static void make_commpage(void) {
    for (int k = 0; k < 2; ++k) {
        uint64_t base = k ? COMMPAGE_RO : COMMPAGE_RW;
        uint8_t *p = alloc_at(base, 0x4000);
        memcpy(p, "commpage 64-bit", 16);
        int ncpu = (int)sysconf(_SC_NPROCESSORS_ONLN);
        if (ncpu > 255) ncpu = 255;
        // Advanced SIMD, FP16 conversions, FMA, CRC32, LSE atomics, AES/SHA, TLS in a register,
        // 128-byte cache lines; nothing the emulated processor lacks (no SME, no AMX).
        uint64_t caps = 0x100 /*AdvSIMD*/ | 0x200 /*AdvSIMD_HPFPCvt*/ | 0x400 /*Vfp*/ | 0x2000 /*FMA*/ |
                        0x04000000 /*CRC32*/ | 0x02000000 /*LSE*/ | 0x01000000 /*Crypto*/ | 0x80 /*fast TLS*/ |
                        0x40 /*Cache128*/ | ((uint64_t)ncpu << 16) | (ncpu == 1 ? 0x8000 : 0);
        memcpy(p + 0x010, &caps, 8);
        uint16_t version = 3;
        memcpy(p + 0x01E, &version, 2);
        uint32_t caps32 = (uint32_t)caps;
        memcpy(p + 0x020, &caps32, 4);
        p[0x022] = (uint8_t)ncpu;
        p[0x024] = 12;   // page shift: Intel macOS's kernel gives 4 KB pages
        p[0x025] = 12;
        uint16_t line = 128;
        memcpy(p + 0x026, &line, 2);
        p[0x02F] = 1;    // CPU clusters
        p[0x034] = p[0x035] = p[0x036] = (uint8_t)ncpu;
        p[0x037] = 12;
        uint64_t mem = 0;
        size_t len = sizeof mem;
        sysctlbyname("hw.memsize", &mem, &len, NULL, 0);
        memcpy(p + 0x038, &mem, 8);
        uint32_t family = 0x1b588bb3;   // CPUFAMILY_ARM_FIRESTORM_ICESTORM (M1)
        memcpy(p + 0x080, &family, 4);
        // mach_absolute_time() reads the counter register, which is the host's mach_absolute_time()
        // (patches/unicorn-host-clock.patch): no offset. mach_continuous_time() adds the time
        // slept so far, as the host had it at the start (the kernel would keep it current).
        p[0x090] = 1;
        uint64_t slept = mach_continuous_time() - mach_absolute_time();
        memcpy(p + 0x098, &slept, 8);
        struct timeval boot = {0, 0};
        len = sizeof boot;
        sysctlbyname("kern.boottime", &boot, &len, NULL, 0);
        uint64_t boot_usec = (uint64_t)boot.tv_sec * 1000000 + (uint64_t)boot.tv_usec;
        memcpy(p + 0x0A0, &boot_usec, 8);
        p[0x0C8] = 0;    // no approximate time
        map_missing(base, base + 0x4000, UC_PROT_READ);
    }
}

// ---- the initial stack, as the kernel lays it out for dyld:
// mach header of the program, argc, argv[], 0, envp[], 0, apple[], 0, then the strings.

static uint64_t build_stack(uint64_t mh, int argc, char **argv, char **envp, char **extra_env, const char *exe_path) {
    alloc_at(STACK_BASE, STACK_SIZE);
    map_missing(STACK_BASE, STACK_BASE + STACK_SIZE, UC_PROT_READ | UC_PROT_WRITE);
    int envc = 0, extrac = 0;
    while (envp[envc]) ++envc;
    while (extra_env && extra_env[extrac]) ++extrac;
    uint64_t *ptrs = calloc(argc + envc + extrac + 8, sizeof(uint64_t));
    char *s = (char *)(STACK_BASE + STACK_SIZE);
#define PUSH_STR(str) (s -= strlen(str) + 1, strcpy(s, str), (uint64_t)s)
    int n = 0;
    for (int i = 0; i < argc; ++i) ptrs[n++] = PUSH_STR(argv[i]);
    for (int i = 0; i < extrac; ++i) ptrs[n++] = PUSH_STR(extra_env[i]);
    for (int i = 0; i < envc; ++i) ptrs[n++] = PUSH_STR(envp[i]);
    // apple[]: what the kernel tells libSystem (bsd/kern/kern_exec.c, exec_add_apple_strings).
    char buf[1200];
    uint64_t apple[8];
    int napple = 0;
    snprintf(buf, sizeof buf, "executable_path=%s", exe_path);
    apple[napple++] = PUSH_STR(buf);
    snprintf(buf, sizeof buf, "ptr_munge=0x%llx", ((uint64_t)arc4random() << 32 | arc4random()) | 1);
    apple[napple++] = PUSH_STR(buf);
    snprintf(buf, sizeof buf, "main_stack=0x%llx,0x%llx,0x%llx,0x%llx", STACK_BASE + STACK_SIZE, STACK_SIZE,
             STACK_BASE, STACK_SIZE);
    apple[napple++] = PUSH_STR(buf);
    snprintf(buf, sizeof buf, "stack_guard=0x%llx", (uint64_t)arc4random() << 32 | arc4random());
    apple[napple++] = PUSH_STR(buf);
    snprintf(buf, sizeof buf, "malloc_entropy=0x%llx,0x%llx", (uint64_t)arc4random() << 32 | arc4random(),
             (uint64_t)arc4random() << 32 | arc4random());
    apple[napple++] = PUSH_STR(buf);
    apple[napple++] = PUSH_STR("arm64e_abi=os");
    uint64_t sp = ((uint64_t)s - 8 * (argc + envc + extrac + napple + 8)) & ~15ull;
    uint64_t *w = (uint64_t *)sp;
    if (mh) *w++ = mh;
    *w++ = argc;
    for (int i = 0; i < argc; ++i) *w++ = ptrs[i];
    *w++ = 0;
    for (int i = 0; i < extrac + envc; ++i) *w++ = ptrs[argc + i];
    *w++ = 0;
    for (int i = 0; i < napple; ++i) *w++ = apple[i];
    *w++ = 0;
    free(ptrs);
    return sp;
}

// ---- system calls

// One call into the Intel macOS kernel, with up to 8 arguments (the 7th and 8th on the stack, where
// the kernel reads them). class | number: 0x2000000 BSD, 0x1000000 Mach trap. Returns rax; rdx and
// the carry flag through the pointers.
uint64_t host_syscall8(uint64_t number, const uint64_t *args, uint64_t *second, uint64_t *carry);
__asm__(
    ".text\n"
    ".globl _host_syscall8\n"
    "_host_syscall8:\n"
    "    pushq %rbp\n"
    "    movq %rsp, %rbp\n"
    "    pushq %rbx\n"
    "    pushq %r12\n"
    "    movq %rdx, %rbx\n"          // second
    "    movq %rcx, %r12\n"          // carry
    "    movq %rsi, %r11\n"          // args
    "    pushq 56(%r11)\n"           // arg 8
    "    pushq 48(%r11)\n"           // arg 7
    "    pushq $0\n"                 // where a caller's return address would be
    "    movq %rdi, %rax\n"
    "    movq 0(%r11), %rdi\n"
    "    movq 8(%r11), %rsi\n"
    "    movq 16(%r11), %rdx\n"
    "    movq 24(%r11), %r10\n"
    "    movq 32(%r11), %r8\n"
    "    movq 40(%r11), %r9\n"
    "    syscall\n"
    "    setc %cl\n"
    "    movzbq %cl, %rcx\n"
    "    movq %rcx, (%r12)\n"
    "    movq %rdx, (%rbx)\n"
    "    addq $24, %rsp\n"
    "    popq %r12\n"
    "    popq %rbx\n"
    "    popq %rbp\n"
    "    ret\n");

#define NZCV_C (1u << 29)
static const int xreg[8] = {UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2, UC_ARM64_REG_X3,
                            UC_ARM64_REG_X4, UC_ARM64_REG_X5, UC_ARM64_REG_X6, UC_ARM64_REG_X7};

static void bsd_return(uint64_t result, uint64_t second, int failed) {
    uint64_t nzcv;
    uc_reg_read(uc, UC_ARM64_REG_NZCV, &nzcv);
    nzcv = failed ? (nzcv | NZCV_C) : (nzcv & ~(uint64_t)NZCV_C);
    uc_reg_write(uc, UC_ARM64_REG_X0, &result);
    if (!failed) uc_reg_write(uc, UC_ARM64_REG_X1, &second);
    uc_reg_write(uc, UC_ARM64_REG_NZCV, &nzcv);
}

// ---- sysctl: what the program learns about the processor is what an Apple silicon Mac says.
// Names libc looks up (sysctl {0, 3} turns a name into numbers) get numbers of their own here,
// {CTL_HW, FAKE_OID + index}, which no real entry uses.

#define FAKE_OID 0x7ffff000
static const struct { const char *name; const char *s; int64_t v; } hw_answers[] = {
    {"hw.machine", "arm64", 0},
    {"hw.cputype", NULL, CPU_TYPE_ARM64},
    {"hw.cpusubtype", NULL, 2 /*CPU_SUBTYPE_ARM64E*/},
    {"hw.cpufamily", NULL, 0x1b588bb3},
    {"hw.cputhreadtype", NULL, 0},
    {"hw.optional.arm64", NULL, 1},
    {"hw.optional.floatingpoint", NULL, 1},
    {"hw.optional.neon", NULL, 1},
    {"hw.optional.neon_hpfp", NULL, 1},
    {"hw.optional.neon_fp16", NULL, 1},
    {"hw.optional.AdvSIMD", NULL, 1},
    {"hw.optional.AdvSIMD_HPFPCvt", NULL, 1},
    {"hw.optional.armv8_crc32", NULL, 1},
    {"hw.optional.armv8_1_atomics", NULL, 1},
    {"hw.optional.arm.FEAT_LSE", NULL, 1},
    {"hw.optional.arm.FEAT_CRC32", NULL, 1},
    {"hw.optional.arm.FEAT_AES", NULL, 1},
    {"hw.optional.arm.FEAT_SHA1", NULL, 1},
    {"hw.optional.arm.FEAT_SHA256", NULL, 1},
    {"hw.optional.arm.FEAT_PMULL", NULL, 1},
    {"hw.optional.arm.FEAT_FP16", NULL, 1},
    {"hw.optional.arm.AdvSIMD", NULL, 1},
    {"hw.optional.arm.FP_SyncExceptions", NULL, 1},
    {"hw.optional.x86_64", NULL, 0},
    {"sysctl.proc_translated", NULL, 0},
    {"sysctl.proc_native", NULL, 1},
};
#define NHW (int)(sizeof hw_answers / sizeof hw_answers[0])

static int hw_index(const char *name, size_t len) {
    for (int i = 0; i < NHW; ++i)
        if (strlen(hw_answers[i].name) == len && !memcmp(hw_answers[i].name, name, len)) return i;
    return -1;
}

// Writes answer i the way sysctl does: the size alone when old is NULL, ENOMEM when it's too small.
static void hw_answer(int i, uint64_t old, uint64_t oldlenp) {
    size_t *lenp = (size_t *)oldlenp;
    const void *data;
    size_t size;
    int32_t v32 = (int32_t)hw_answers[i].v;
    if (hw_answers[i].s) { data = hw_answers[i].s; size = strlen(hw_answers[i].s) + 1; }
    else { data = &v32; size = 4; }
    TRACE("sysctl %s answered here\n", hw_answers[i].name);
    if (!old) { if (lenp) *lenp = size; bsd_return(0, 0, 0); return; }
    if (!lenp || *lenp < size) { if (lenp) *lenp = size; bsd_return(ENOMEM, 0, 1); return; }
    memcpy((void *)old, data, size);
    *lenp = size;
    bsd_return(0, 0, 0);
}

// sysctl(mib, n, old, oldlenp, new, newlen): true when answered here.
static bool sysctl_here(const uint64_t *x) {
    const int *mib = (const int *)x[0];
    if (x[1] == 2 && mib[0] == 0 && mib[1] == 3 && x[4] && x[5]) {   // name to numbers
        size_t len = x[5];
        const char *name = (const char *)x[4];
        if (len && name[len - 1] == 0) --len;
        int i = hw_index(name, len);
        if (i < 0) return false;
        size_t *lenp = (size_t *)x[3];
        if (!x[2] || !lenp || *lenp < 2 * sizeof(int)) { bsd_return(ENOMEM, 0, 1); return true; }
        ((int *)x[2])[0] = CTL_HW;
        ((int *)x[2])[1] = FAKE_OID + i;
        *lenp = 2 * sizeof(int);
        bsd_return(0, 0, 0);
        return true;
    }
    if (x[1] == 2 && mib[0] == CTL_HW) {
        if (mib[1] >= FAKE_OID && mib[1] < FAKE_OID + NHW) { hw_answer(mib[1] - FAKE_OID, x[2], x[3]); return true; }
        if (mib[1] == HW_MACHINE || mib[1] == 12 /*HW_MACHINE_ARCH*/) { hw_answer(0, x[2], x[3]); return true; }
    }
    if (x[1] == 2 && mib[0] == CTL_KERN && mib[1] == KERN_USRSTACK64 && x[2] && x[3]) {
        // The top of the arm64 program's stack, not arm64run's.
        *(uint64_t *)x[2] = STACK_BASE + STACK_SIZE;
        *(size_t *)x[3] = 8;
        bsd_return(0, 0, 0);
        return true;
    }
    return false;
}

// mach_msg2_trap(data, options, bits|send_size<<32, remote|local<<32, voucher|id<<32, ...): some
// requests to the kernel are about arm64 features the Intel kernel lacks; they're answered here.
// - 8000 task_restartable_ranges_register, 8001 task_restartable_ranges_synchronize: the ranges
//   (objc_msgSend's cache lookup) only matter when a thread is interrupted inside one, which is
//   up to arm64run's own thread switching.
// - IOKit's io_service_add_notification (2884) for a service only Apple silicon has: refused
//   (kIOReturnNotFound) here. Registered, it would never fire on an Intel Mac, and a library
//   that waits for it (MobileGestalt, for the machine's colour) would wait for good.
static const char *const apple_silicon_only[] = {"AppleDiagnosticDataAccess", NULL};

static bool names_apple_silicon_only(const uint64_t *x) {
    uint32_t size = (uint32_t)(x[2] >> 32);
    const char *m = (const char *)x[0];
    for (int k = 0; apple_silicon_only[k]; ++k)
        if (memmem(m, size, apple_silicon_only[k], strlen(apple_silicon_only[k]))) return true;
    return false;
}

static bool mig_reply_here(const uint64_t *x) {
    if ((x[1] & 3) != 3 || (x[1] & MACH64_MSG_VECTOR)) return false;   // a request with a reply, in one buffer
    int32_t id = (int32_t)(x[4] >> 32);
    kern_return_t answer = KERN_SUCCESS;
    if (id == 2884 && names_apple_silicon_only(x)) answer = (kern_return_t)0xe00002f0;   // kIOReturnNotFound
    else if ((id != 8000 && id != 8001) || (mach_port_t)x[3] != mach_task_self()) return false;
    struct {
        mach_msg_header_t head;
        NDR_record_t ndr;
        kern_return_t ret;
    } *reply = (void *)x[0];
    uint32_t reply_port = (uint32_t)(x[3] >> 32);
    memset(reply, 0, sizeof *reply);
    reply->head.msgh_bits = MACH_MSGH_BITS(0, MACH_MSG_TYPE_MOVE_SEND_ONCE);
    reply->head.msgh_size = sizeof *reply;
    reply->head.msgh_local_port = reply_port;
    reply->head.msgh_id = id + 100;
    reply->ndr = NDR_record;
    reply->ret = answer;
    TRACE("mach message %d answered here (%#x)\n", id, (unsigned)answer);
    uint64_t ok = MACH_MSG_SUCCESS;
    uc_reg_write(uc, UC_ARM64_REG_X0, &ok);
    return true;
}

// Requests the kernel answers, but with the Intel processor in the answer: what to change in the
// reply once it's back. host_info (200): HOST_BASIC_INFO (1) and HOST_PREFERRED_USER_ARCH (12).
struct msg_fixup { int32_t id, flavor; uint64_t buf; };

static struct msg_fixup msg_before(const uint64_t *x) {
    struct msg_fixup f = {0, 0, 0};
    if ((x[1] & 3) != 3 || (x[1] & MACH64_MSG_VECTOR)) return f;
    f.id = (int32_t)(x[4] >> 32);
    f.buf = x[0];
    static mach_port_t host;
    if (!host) host = mach_host_self();
    if (f.id == 200 && (mach_port_t)x[3] == host) f.flavor = *(const int32_t *)(x[0] + 32);   // after the header and NDR
    else f.id = 0;
    return f;
}

static void msg_after(struct msg_fixup f) {
    if (f.id != 200) return;
    // Reply: header (24), NDR (8), RetCode, count, then the info as integers.
    const mach_msg_header_t *h = (const mach_msg_header_t *)f.buf;
    int32_t *r = (int32_t *)(f.buf + 24 + 8);
    if (h->msgh_id != 300 || r[0] != KERN_SUCCESS) return;
    int32_t *info = r + 2;
    if (f.flavor == HOST_BASIC_INFO && r[1] >= 6) {
        info[3] = CPU_TYPE_ARM64; info[4] = 2 /*CPU_SUBTYPE_ARM64E*/; info[5] = 0;
    } else if (f.flavor == 12 /*HOST_PREFERRED_USER_ARCH*/ && r[1] >= 2) {
        info[0] = CPU_TYPE_ARM64; info[1] = 2;
    } else return;
    TRACE("host_info %d: arm64 processor in the answer\n", f.flavor);
}

// ---- threads

static void hook_intr(uc_engine *u, uint32_t intno, void *user);
static pthread_key_t cpu_key;     // ends a workqueue thread's processor with its host thread

static struct cpu *cpu_new(void) {
    struct cpu *c = calloc(1, sizeof *c);
    c->id = __atomic_fetch_add(&next_cpu_id, 1, __ATOMIC_RELAXED);
    uc_err e = uc_open(UC_ARCH_ARM64, UC_MODE_ARM, &c->engine);
    if (e != UC_ERR_OK) die_uc("starting an ARM processor", e);
    uc_ctl_set_cpu_model(c->engine, UC_CPU_ARM64_MAX);
    // Top byte ignored in data addresses, as xnu sets it for user programs (TCR_EL1.TBI0, and
    // TBID0: not for instruction addresses). macOS's libraries keep tags there.
    uc_arm64_cp_reg tcr = {.crn = 2, .crm = 0, .op0 = 3, .op1 = 0, .op2 = 2};
    uc_reg_read(c->engine, UC_ARM64_REG_CP_REG, &tcr);
    tcr.val |= 1ull << 37 | 1ull << 51;
    e = uc_reg_write(c->engine, UC_ARM64_REG_CP_REG, &tcr);
    if (e != UC_ERR_OK) die_uc("setting the processor's address tags", e);
    uc_hook h;
    uc_hook_add(c->engine, &h, UC_HOOK_INTR, hook_intr, NULL, 1, 0);
    uc_hook_add(c->engine, &h, UC_HOOK_MEM_UNMAPPED, hook_unmapped, NULL, 1, 0);
    uc_hook_add(c->engine, &h, UC_HOOK_MEM_PROT, hook_prot, NULL, 1, 0);
    c->inval_seen = __atomic_load_n(&ninval, __ATOMIC_ACQUIRE);   // it has nothing mapped yet
    all_cpus[c->id % 256] = c;
    return c;
}

static void cpu_free(struct cpu *c) {
    if (all_cpus[c->id % 256] == c) all_cpus[c->id % 256] = NULL;
    uc_close(c->engine);
    free(c->mapped);
    free(c);
}

// Runs this thread's processor from pc until the thread ends (or returns to the workqueue).
static void cpu_run(uint64_t pc) {
    cpu->done = 0;
    // Until an address no instruction can be at: Unicorn stops (successfully) when the program
    // counter reaches it, and 0 is where a call through a null pointer goes.
    uc_err e = uc_emu_start(uc, pc, UINT64_MAX, 0, 0);
    if (!cpu->done) {   // only the thread's end stops it on purpose
        uint64_t at, lr;
        uc_reg_read(uc, UC_ARM64_REG_PC, &at);
        uc_reg_read(uc, UC_ARM64_REG_LR, &lr);
        fprintf(stderr, "arm64run: thread %d stopped at pc %#llx (lr %#llx): %s\n", cpu->id, at, lr,
                e != UC_ERR_OK ? uc_strerror(e) : "stopped without ending");
        exit(134);
    }
}

static void set_regs(uint64_t sp, const uint64_t *x, int n, uint64_t tsd) {
    uc_reg_write(uc, UC_ARM64_REG_SP, &sp);
    for (int i = 0; i < n; ++i) uc_reg_write(uc, UC_ARM64_REG_X0 + i, &x[i]);
    uc_reg_write(uc, UC_ARM64_REG_TPIDRRO_EL0, &tsd);
}

// pthread priority -> QoS class, for the host thread that runs an arm64 thread.
static qos_class_t pp_qos_class(uint64_t pp) {
    static const qos_class_t by_thread_qos[] = {QOS_CLASS_UNSPECIFIED, (qos_class_t)0x05 /* maintenance */, QOS_CLASS_BACKGROUND,
                                               QOS_CLASS_UTILITY, QOS_CLASS_DEFAULT, QOS_CLASS_USER_INITIATED,
                                               QOS_CLASS_USER_INTERACTIVE};
    unsigned bits = (pp >> 8) & 0x3f;
    return bits ? by_thread_qos[__builtin_ctz(bits) + 1 < 7 ? __builtin_ctz(bits) + 1 : 6] : QOS_CLASS_UNSPECIFIED;
}

// bsdthread_create(func, arg, stack, pthread, flags), done as the kernel does it: the new thread
// starts in libpthread's thread_start(pthread, kport, func, arg, stacksize, flags), on the stack
// libpthread made for it, with its TSD base set.
struct new_thread { uint64_t func, arg, stack, pthread, flags; semaphore_t ready, go; };
#define PTHREAD_START_SUSPENDED 0x20000000

// One pair per creating thread, kept: the new thread's port is written, it may go on.
static __thread semaphore_t thread_ready, thread_go;

static void *thread_main(void *p) {
    struct new_thread t = *(struct new_thread *)p;
    free(p);
    cpu = cpu_new();
    cpu->kport = mach_thread_self();
    // The kernel writes the thread's port into its TSD slot 3 (MACH_THREAD_SELF) before
    // bsdthread_create returns: _pthread_start checks it ("Unable to allocate thread port"), and
    // pthread_join takes an empty slot for a thread that has ended already (it then frees the
    // thread under it). The creator waits for this.
    *(uint64_t *)(t.pthread + arm64_tsd_offset + 3 * 8) = cpu->kport;
    semaphore_signal(t.ready);
    // Started suspended (pthread_create_suspended_np): the creator suspends it before letting it
    // go, so it runs once the program resumes it.
    if (t.flags & PTHREAD_START_SUSPENDED)
        while (semaphore_wait(t.go) == KERN_ABORTED) {}
    if (t.flags & 0x08000000 /*PTHREAD_START_QOSCLASS*/)
        pthread_set_qos_class_self_np(pp_qos_class(t.flags & 0x00ffffff), 0);
    TRACE("new thread: pthread %#llx, start %#llx(%#llx)\n", t.pthread, t.func, t.arg);
    // The kernel adds PTHREAD_START_TSD_BASE_SET once it has set the TSD base (set_regs does):
    // libpthread's _pthread_start crashes without it ("thread_set_tsd_base() wasn't called").
    // The kernel clears PTHREAD_START_SUSPENDED once it has done it.
    uint64_t x[6] = {t.pthread, cpu->kport, t.func, t.arg, 0, (t.flags & ~(uint64_t)PTHREAD_START_SUSPENDED) | 0x10000000};
    set_regs(t.stack & ~15ull, x, 6, t.pthread + arm64_tsd_offset);
    cpu_run(arm64_thread_start);
    struct cpu *c = cpu;
    cpu = NULL;
    cpu_free(c);
    return NULL;
}

static void bsdthread_create(const uint64_t *x) {
    if ((!thread_ready && semaphore_create(mach_task_self(), &thread_ready, SYNC_POLICY_FIFO, 0) != KERN_SUCCESS) ||
        (!thread_go && semaphore_create(mach_task_self(), &thread_go, SYNC_POLICY_FIFO, 0) != KERN_SUCCESS))
        die("no semaphore for thread creation");
    struct new_thread *t = malloc(sizeof *t);
    *t = (struct new_thread){x[0], x[1], x[2], x[3], x[4], thread_ready, thread_go};
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&attr, 4 << 20);   // arm64run's own stack, not the program's
    pthread_t h;
    int err = pthread_create(&h, &attr, thread_main, t);
    pthread_attr_destroy(&attr);
    if (err) { free(t); bsd_return(err, 0, 1); return; }
    while (semaphore_wait(thread_ready) == KERN_ABORTED) {}   // its TSD port slot is written
    if (x[4] & PTHREAD_START_SUSPENDED) {
        thread_suspend((thread_act_t)*(uint64_t *)(x[3] + arm64_tsd_offset + 3 * 8));
        semaphore_signal(thread_go);
    }
    bsd_return(x[3], 0, 0);
}

// bsdthread_terminate(stackaddr, freesize, kport, join_semaphore): the kernel frees the stack,
// drops the port, wakes the joiner and ends the thread.
static void bsdthread_terminate(const uint64_t *x) {
    TRACE("thread ends\n");
    if (x[1]) {
        mach_vm_deallocate(mach_task_self(), x[0], x[1]);
        invalidate(x[0], x[0] + x[1]);
    }
    if (x[2]) mach_port_deallocate(mach_task_self(), (mach_port_t)x[2]);
    if (x[3]) semaphore_signal((semaphore_t)x[3]);
    if (cpu->wq_self) {
        // A workqueue thread that exits (libpthread narrowing the pool): its stack and pthread were
        // freed above, but its host thread goes back to the host pool and may be handed work
        // again. Then it starts over as a new thread: new memory (cpu_destroy mustn't free this
        // again either), no reuse flag, its port asked for anew.
        cpu->wq_self = cpu->wq_stacklow = 0;
        cpu->wq_used = 0;
        cpu->ret_events = 0;
        cpu->ret_nevents = 0;
        cpu->kport = mach_thread_self();
    } else {
        cpu->kport = MACH_PORT_NULL;
    }
    cpu->done = 1;
    uc_emu_stop(uc);
}

// ---- the workqueue (GCD's threads): the kernel's own. arm64run registers itself with its own
// libpthread for workqueue threads; when the kernel starts one (or wakes a parked one) with work
// for the program, arm64run enters arm64 libpthread's start_wqthread on that thread, as the kernel
// would, and the program's "return to the kernel" ends the call back into the host libpthread,
// which then makes that return. Kernel events and workloops the program sets up go to the kernel
// as they are: they are this process's.

typedef void (*wq_func_t)(unsigned long priority);
typedef void (*wq_kevent_func_t)(void **events, int *nevents);
typedef void (*wq_workloop_func_t)(uint64_t *workloop_id, void **events, int *nevents);
extern int _pthread_workqueue_init_with_workloop(wq_func_t, wq_kevent_func_t, wq_workloop_func_t, int offset, int flags);

#define WQ_FLAG_THREAD_PRIO_QOS 0x00004000
#define WQ_FLAG_THREAD_OVERCOMMIT 0x00010000
#define WQ_FLAG_THREAD_REUSE 0x00020000
#define WQ_FLAG_THREAD_NEWSPI 0x00040000
#define WQ_FLAG_THREAD_KEVENT 0x00080000
#define WQ_FLAG_THREAD_EVENT_MANAGER 0x00100000
#define WQ_FLAG_THREAD_TSD_BASE_SET 0x00200000
#define WQ_FLAG_THREAD_WORKLOOP 0x00400000
#define WQ_FLAG_THREAD_COOPERATIVE 0x01000000

static void cpu_destroy(void *p) {   // a workqueue thread ended
    struct cpu *c = p;
    if (c->wq_self) {
        uint64_t s = c->wq_stacklow - PAGE * 4, size = PAGE * 4 + (512 << 10) + page_up(arm64_pthread_size);
        mach_vm_deallocate(mach_task_self(), s, size);
        queue_invalidation(s, s + size);   // other processors may have its pages mapped
    }
    if (c->kport) mach_port_deallocate(mach_task_self(), c->kport);
    cpu_free(c);
}

static void wq_enter(uint32_t kind, void **events, int *nevents) {
    if (!cpu) {
        cpu = cpu_new();
        cpu->kport = mach_thread_self();
        pthread_setspecific(cpu_key, cpu);
    }
    if (!cpu->wq_self) {
        // As the kernel lays out a workqueue thread: guard, 512 KB stack, then the pthread.
        uint64_t size = PAGE * 4 + (512 << 10) + page_up(arm64_pthread_size);
        mach_vm_address_t a = 0;
        if (mach_vm_allocate(mach_task_self(), &a, size, VM_FLAGS_ANYWHERE) != KERN_SUCCESS) die("no memory for a thread");
        mach_vm_protect(mach_task_self(), a, PAGE * 4, false, VM_PROT_NONE);
        cpu->wq_stacklow = a + PAGE * 4;
        cpu->wq_self = cpu->wq_stacklow + (512 << 10);
    }
    // The priority the kernel gave the host libpthread (its TSD QoS slot), as upcall flags.
    uint64_t pp = (uint64_t)pthread_getspecific(4);
    uint32_t flags = WQ_FLAG_THREAD_NEWSPI | WQ_FLAG_THREAD_TSD_BASE_SET | kind;
    if (cpu->wq_used) flags |= WQ_FLAG_THREAD_REUSE;
    if (pp & 0x02000000) flags |= WQ_FLAG_THREAD_EVENT_MANAGER;
    else {
        unsigned bits = (pp >> 8) & 0x3f;
        flags |= WQ_FLAG_THREAD_PRIO_QOS | (bits ? __builtin_ctz(bits) + 1 : 4);
        if (pp & 0x80000000) flags |= WQ_FLAG_THREAD_OVERCOMMIT;
        if (pp & 0x08000000) flags |= WQ_FLAG_THREAD_COOPERATIVE;
    }
    uint64_t ev = events ? (uint64_t)*events : 0;
    int nev = nevents ? *nevents : 0;
    TRACE("workqueue thread: flags %#x, %d event(s)\n", flags, nev);
    // start_wqthread(self, kport, stacklowaddr, keventlist, flags, nkevents)
    uint64_t x[6] = {cpu->wq_self, cpu->kport, cpu->wq_stacklow, ev, flags, (uint64_t)nev};
    set_regs((cpu->wq_self - 64) & ~15ull, x, 6, cpu->wq_self + arm64_tsd_offset);
    cpu_run(arm64_wqthread);
    cpu->wq_used = cpu->wq_self != 0;   // not after the thread exited (bsdthread_terminate)
    if (events) { *events = (void *)cpu->ret_events; *nevents = cpu->ret_nevents; }
}

static void wq_worker(unsigned long priority) { (void)priority; wq_enter(0, NULL, NULL); }
static void wq_kevent(void **events, int *nevents) { wq_enter(WQ_FLAG_THREAD_KEVENT, events, nevents); }
static void wq_workloop(uint64_t *id, void **events, int *nevents) {
    (void)id;   // the kernel puts it just before the events, where arm64 libpthread looks for it
    wq_enter(WQ_FLAG_THREAD_KEVENT | WQ_FLAG_THREAD_WORKLOOP, events, nevents);
}

// workq_kernreturn(op, item, arg2, arg3): true when handled here.
static bool workq_kernreturn(const uint64_t *x) {
    switch (x[0]) {
    case 0x04:    // WQOPS_THREAD_RETURN
    case 0x40:    // WQOPS_THREAD_KEVENT_RETURN
    case 0x100:   // WQOPS_THREAD_WORKLOOP_RETURN
        if (!cpu->wq_self) return false;
        cpu->ret_events = x[1];
        cpu->ret_nevents = (int)x[2];
        TRACE("workqueue thread returns (%#llx, %d event(s))\n", x[0], (int)x[2]);
        cpu->done = 1;
        uc_emu_stop(uc);
        return true;
    case 0x10:    // WQOPS_QUEUE_NEWSPISUPP: done when arm64run registered
    case 0x400:   // WQOPS_SETUP_DISPATCH: the host libpthread's setup stands
        bsd_return(0, 0, 0);
        return true;
    }
    return false;
}

static int workq_err;
static void workq_init(void) { workq_err = _pthread_workqueue_init_with_workloop(wq_worker, wq_kevent, wq_workloop, 0, 0); }

static void workq_open(void) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, workq_init);
    TRACE("workq_open -> %d\n", workq_err);
    bsd_return(workq_err, 0, workq_err != 0);
}

// --trace: a message being sent (mach_msg2, not vector): its id, ports and the text in it.
static void trace_msg(const uint64_t *x) {
    if (!(x[1] & 1) || (x[1] & MACH64_MSG_VECTOR) || !x[0]) return;
    uint32_t size = (uint32_t)(x[2] >> 32);
    if (size > 65536) size = 65536;
    const unsigned char *m = (const unsigned char *)x[0];
    char text[400];
    size_t t = 0;
    for (uint32_t i = 24, run = 0; i < size && t < sizeof text - 2; ++i) {
        bool printable = m[i] >= 0x20 && m[i] < 0x7f;
        if (printable) ++run;
        if (!printable || i == size - 1) {
            if (run >= 5) {
                uint32_t start = i - run + (printable ? 1 : 0);
                for (uint32_t k = start; k < start + run && t < sizeof text - 2; ++k) text[t++] = (char)m[k];
                text[t++] = '|';
            }
            run = 0;
        }
    }
    text[t] = 0;
    TRACE("msg id %d to port %#x, %u bytes: %s\n", (int)(x[4] >> 32), (unsigned)x[3], size, text);
}

// The call this thread is about to wait in, for the SIGINFO report.
static void note_call(int64_t number, const uint64_t *x) {
    cpu->call = number;
    memcpy(cpu->call_args, x, sizeof cpu->call_args);
    uc_reg_read(uc, UC_ARM64_REG_PC, &cpu->call_pc);
    uc_reg_read(uc, UC_ARM64_REG_LR, &cpu->call_lr);
    uc_reg_read(uc, UC_ARM64_REG_FP, &cpu->call_fp);
    cpu->busy = 1;
}

// SIGINFO (Ctrl-T, or kill -INFO): what every arm64 thread is doing, to see where a program waits.
static void on_siginfo(int sig) {
    (void)sig;
    char line[256];
    for (int i = 0; i < 256; ++i) {
        struct cpu *c = all_cpus[i];
        if (!c) continue;
        int n;
        if (c->busy)
            n = snprintf(line, sizeof line, "arm64run: thread %d in %s %lld(%#llx, %#llx, %#llx, %#llx) from pc %#llx, lr %#llx\n",
                         c->id, c->call < 0 ? "mach trap" : "syscall", c->call < 0 ? -c->call : c->call,
                         c->call_args[0], c->call_args[1], c->call_args[2], c->call_args[3], c->call_pc, c->call_lr);
        else {
            // Where it last left translated code (the program counter isn't kept up to date while
            // it runs from block to chained block): a rough place, enough to find a loop.
            uint64_t pc = 0, lr = 0;
            if (!c->done) {
                uc_reg_read(c->engine, UC_ARM64_REG_PC, &pc);
                uc_reg_read(c->engine, UC_ARM64_REG_LR, &lr);
            }
            n = snprintf(line, sizeof line, "arm64run: thread %d %s, near pc %#llx, lr %#llx\n", c->id,
                         c->done ? "ended" : "running arm64 code", pc, lr & 0x7fffffffffffull);
        }
        if (n > 0) write(2, line, (size_t)n < sizeof line ? (size_t)n : sizeof line - 1);
        if (!c->busy) continue;
        // Its callers, along the frame pointer chain (each frame: the caller's fp, then lr),
        // pointer signatures dropped. Only a chain that climbs the stack is followed.
        n = snprintf(line, sizeof line, "  called from");
        uint64_t fp = c->call_fp;
        for (int depth = 0; depth < 16 && fp && !(fp & 15) && n < (int)sizeof line - 24; ++depth) {
            const uint64_t *frame = (const uint64_t *)fp;
            uint64_t next = frame[0], ret = frame[1] & 0x7fffffffffffull;
            if (!ret) break;
            n += snprintf(line + n, sizeof line - (size_t)n, " %#llx", ret);
            if (next <= fp || next - fp > (1u << 24)) break;
            fp = next;
        }
        if (n < (int)sizeof line - 1) line[n++] = '\n';
        write(2, line, (size_t)n);
    }
}

// ---- processes

static char self_path[1024];   // arm64run itself, to run arm64-only programs the program starts

// fork, with the host library's own fork handlers (its malloc, its Mach ports), so that the child
// can go on running arm64run. arm64run's threads but this one are gone in the child: their
// processors, a lock one of them may hold, the creation semaphores (Mach names don't carry over).
// The kernel's answer: x1 = 1 in the child (libSystem's __fork then returns 0), else the pid.
static void fork_here(void) {
    pid_t pid = fork();
    if (pid < 0) { bsd_return((uint64_t)errno, 0, 1); return; }
    if (pid == 0) {
        pthread_mutex_init(&inval_lock, NULL);
        for (int i = 0; i < 256; ++i)
            if (all_cpus[i] != cpu) all_cpus[i] = NULL;
        thread_ready = thread_go = 0;
        cpu->kport = mach_thread_self();
    }
    bsd_return(pid ? (uint64_t)pid : 0, pid ? 0 : 1, 0);
}

// Which code a Mach-O file has: 1 arm64, 2 x86_64 (both for a universal file with both).
static int file_archs(const char *path) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return 0;
    union { struct fat_header fat; struct mach_header_64 mh; char bytes[4096]; } h;
    ssize_t n = read(fd, &h, sizeof h);
    close(fd);
    if (n >= (ssize_t)sizeof h.mh && h.mh.magic == MH_MAGIC_64)
        return h.mh.cputype == CPU_TYPE_ARM64 ? 1 : h.mh.cputype == CPU_TYPE_X86_64 ? 2 : 0;
    if (n < (ssize_t)sizeof h.fat || OSSwapBigToHostInt32(h.fat.magic) != FAT_MAGIC) return 0;
    uint32_t count = OSSwapBigToHostInt32(h.fat.nfat_arch);
    const struct fat_arch *fa = (const struct fat_arch *)(&h.fat + 1);
    int archs = 0;
    for (uint32_t k = 0; k < count && (const char *)(fa + k + 1) <= h.bytes + n; ++k) {
        cpu_type_t t = (cpu_type_t)OSSwapBigToHostInt32(fa[k].cputype);
        archs |= t == CPU_TYPE_ARM64 ? 1 : t == CPU_TYPE_X86_64 ? 2 : 0;
    }
    return archs;
}

static bool has_arm64(const char *path) { return file_archs(path) & 1; }

// What a program the arm64 program starts gets: its environment without the two variables
// arm64run added for arm64 dyld (an Intel dyld would look for its libraries there), and, for a
// program with only arm64 code, arm64run to run it (keeping its argv[0]). Freed with free_child.
struct child { const char *path; char **argv, **envp; };

static struct child child_of(const char *path, char **argv, char **envp) {
    struct child c = {path, argv, envp};
    size_t n = 0;
    while (envp && envp[n]) ++n;
    c.envp = malloc((n + 1) * sizeof *c.envp);
    size_t k = 0;
    for (size_t i = 0; i < n; ++i)
        if (strncmp(envp[i], "DYLD_SHARED_REGION=", 19) && strncmp(envp[i], "DYLD_SHARED_CACHE_DIR=", 22))
            c.envp[k++] = envp[i];
    c.envp[k] = NULL;
    if (path && file_archs(path) == 1 && self_path[0]) {
        size_t m = 0;
        while (argv && argv[m]) ++m;
        c.argv = malloc((m + 5) * sizeof *c.argv);
        c.argv[0] = self_path;
        c.argv[1] = "--argv0";
        c.argv[2] = m ? argv[0] : (char *)path;
        c.argv[3] = (char *)path;
        for (size_t i = 1; i < m; ++i) c.argv[3 + i] = argv[i];
        c.argv[m ? m + 3 : 4] = NULL;
        c.path = self_path;
        TRACE("starts %s, which only has arm64 code: with arm64run\n", path);
    }
    return c;
}

static void free_child(struct child c, char **argv) {
    free(c.envp);
    if (c.argv != argv) free(c.argv);
}

static void exec_here(int64_t number, uint64_t *x) {
    struct child c = child_of((const char *)x[0], (char **)x[1], (char **)x[2]);
    uint64_t y[8] = {(uint64_t)c.path, (uint64_t)c.argv, (uint64_t)c.envp, x[3], 0, 0, 0, 0}, second = 0, carry = 0;
    uint64_t result = host_syscall8(0x2000000 | (uint64_t)number, y, &second, &carry);
    free_child(c, (char **)x[1]);   // still here: it failed
    bsd_return(result, second, (int)carry);
}

static void spawn_here(uint64_t *x) {
    struct child c = child_of((const char *)x[1], (char **)x[3], (char **)x[4]);
    uint64_t y[8] = {x[0], (uint64_t)c.path, x[2], (uint64_t)c.argv, (uint64_t)c.envp, 0, 0, 0}, second = 0, carry = 0;
    note_call(244, x);
    uint64_t result = host_syscall8(0x2000000 | 244, y, &second, &carry);
    cpu->busy = 0;
    free_child(c, (char **)x[3]);
    bsd_return(result, second, (int)carry);
}

static void on_svc(void) {
    uint64_t x[8], x16;
    for (int i = 0; i < 8; ++i) uc_reg_read(uc, xreg[i], &x[i]);
    uc_reg_read(uc, UC_ARM64_REG_X16, &x16);
    int64_t number = (int64_t)x16;
    catch_up();

    if (number == (int64_t)0x80000000) {
        // Platform calls: x3 = 2 sets the thread's TSD base (TPIDRRO_EL0), 3 reads it.
        uint64_t r = 0;
        if (x[3] == 2) uc_reg_write(uc, UC_ARM64_REG_TPIDRRO_EL0, &x[0]);
        else if (x[3] == 3) uc_reg_read(uc, UC_ARM64_REG_TPIDRRO_EL0, &r);
        else TRACE("platform call %llu\n", x[3]);
        uc_reg_write(uc, UC_ARM64_REG_X0, &r);
        return;
    }
    uint64_t second = 0, carry = 0, result;
    if (number == -47 && mig_reply_here(x)) return;
    if (number < 0) {   // Mach trap: returns a kern_return_t, no carry flag
        int trap = (int)-number;
        uint64_t prot_asked = x[4];
        if (trap == 14) x[4] &= ~(uint64_t)VM_PROT_EXECUTE;   // as for mprotect below
        uint64_t map_prot = x[5];
        if (trap == 15) x[5] &= ~(uint64_t)VM_PROT_EXECUTE;   // mach_vm_map's protection
        struct msg_fixup fix = {0, 0, 0};
        if (trap == 47) fix = msg_before(x);
        if (trap == 47 && trace) trace_msg(x);
        note_call(number, x);
        result = host_syscall8(0x1000000 | (uint64_t)trap, x, &second, &carry);
        cpu->busy = 0;
        x[4] = prot_asked;
        x[5] = map_prot;
        if (trap == 47 && result == MACH_MSG_SUCCESS) msg_after(fix);
        TRACE("mach trap %d(%#llx, %#llx, %#llx) -> %#llx\n", trap, x[0], x[1], x[2], result);
        if (result == KERN_SUCCESS) {
            if (trap == 12) invalidate(x[1], x[1] + x[2]);   // mach_vm_deallocate
            else if (trap == 14) invalidate(x[1], x[1] + x[2]);   // mach_vm_protect
            else if (trap == 15 && (x[4] & VM_FLAGS_OVERWRITE) && x[1])   // mach_vm_map over memory
                invalidate(*(const uint64_t *)x[1], *(const uint64_t *)x[1] + x[2]);
        }
        uc_reg_write(uc, UC_ARM64_REG_X0, &result);
        return;
    }
    if (number == 0) {  // syscall(2): the number is the first argument
        number = (int64_t)x[0];
        memmove(x, x + 1, 7 * sizeof x[0]);
        x[7] = 0;
    }
    switch (number) {
    case 294:   // shared_region_check_np: the kernel's shared region is the Intel one
    case 438:   // shared_region_map_and_slide_np
    case 536:   // shared_region_map_and_slide_2_np
        TRACE("syscall %lld: no shared region for arm64\n", number);
        bsd_return(EINVAL, 0, 1);
        return;
    case 92:    // fcntl
        // Code signatures of arm64 code: the Intel kernel can't check them, and only the emulated
        // processor runs that code, so registering them succeeds here without the kernel.
        if (x[1] == 59 /*F_ADDSIGS*/ || x[1] == 61 /*F_ADDFILESIGS*/ || x[1] == 83 /*F_ADDFILESIGS_FOR_DYLD_SIM*/ ||
            x[1] == 97 /*F_ADDFILESIGS_RETURN*/ || x[1] == 98 /*F_CHECK_LV*/) {
            if (x[1] == 97) {
                // fsignatures_t: fs_file_start comes back as the end of what the signature covers,
                // which is where the signature starts (fs_blob_start, an offset in the file).
                uint64_t *fs = (uint64_t *)x[2];
                fs[0] = fs[1];
            }
            TRACE("fcntl %llu on fd %llu: code signature accepted\n", x[1], x[0]);
            bsd_return(0, 0, 0);
            return;
        }
        break;
    case 202:   // sysctl
        if (sysctl_here(x)) return;
        break;
    case 366:   // bsdthread_register(thread_start, wqthread, pthread_size, data, data_size, dq_offset)
        // arm64run's own (Intel) libpthread has registered with the kernel already, and new arm64
        // threads are started by arm64run, at the arm64 entry points kept here. data is
        // struct _pthread_registration_data (packed): tsd_offset at 24.
        arm64_thread_start = x[0];
        arm64_wqthread = x[1];
        arm64_pthread_size = x[2];
        if (x[3] && x[4] >= 28) arm64_tsd_offset = *(const uint32_t *)(x[3] + 24);
        TRACE("bsdthread_register: thread_start %#llx, wqthread %#llx, pthread size %#llx, tsd at %#x\n",
              x[0], x[1], x[2], arm64_tsd_offset);
        // DISPATCHFUNC FINEPRIO BSDTHREADCTL SETSELF QOS_MAINTENANCE KEVENT WORKLOOP QOS_DEFAULT
        bsd_return(0x400000DF, 0, 0);
        return;
    case 360:   // bsdthread_create
        bsdthread_create(x);
        return;
    case 361:   // bsdthread_terminate
        bsdthread_terminate(x);
        return;
    case 367:   // workq_open
        workq_open();
        return;
    case 368:   // workq_kernreturn
        if (workq_kernreturn(x)) return;
        break;
    case 2:     // fork
    case 66:    // vfork: as fork. The child of a real vfork would run on this host thread and its
                // stack, and return through Unicorn on the parent's processor state.
        fork_here();
        return;
    case 59:    // execve(path, argv, envp)
    case 380:   // __mac_execve(path, argv, envp, label)
        exec_here(number, x);
        return;
    case 244:   // posix_spawn(pid, path, args, argv, envp)
        spawn_here(x);
        return;
    case 274: { // sysctlbyname(name, namelen, old, oldlenp, new, newlen)
        int i = hw_index((const char *)x[0], x[1]);
        if (i >= 0) { hw_answer(i, x[2], x[3]); return; }
        break;
    }
    }
    // The host never runs the program's memory, only the emulated processor does: ask the kernel
    // for memory without execute permission (it would check Intel code signatures for it).
    if (number == 74 || number == 197) x[2] &= ~(uint64_t)PROT_EXEC;
    note_call(number, x);
    result = host_syscall8(0x2000000 | (uint64_t)number, x, &second, &carry);
    cpu->busy = 0;
    TRACE("syscall %lld(%#llx, %#llx, %#llx, %#llx) -> %#llx%s\n", number, x[0], x[1], x[2], x[3], result,
          carry ? " (error)" : "");
    if (trace && number == 202 && x[1] >= 2) {
        const int *mib = (const int *)x[0];
        TRACE("  sysctl {%d, %d%s}\n", mib[0], mib[1], x[1] > 2 ? ", ..." : "");
    }
    if (!carry) {
        if (number == 73) invalidate(x[0], x[0] + x[1]);              // munmap
        else if (number == 74) invalidate(x[0], x[0] + x[1]);         // mprotect
        else if (number == 197 && (x[3] & MAP_FIXED)) invalidate(result, result + x[1]);  // mmap over memory
    }
    bsd_return(result, second, (int)carry);
}

static void hook_intr(uc_engine *u, uint32_t intno, void *user) {
    (void)u; (void)user;
    if (intno == 2) { on_svc(); return; }   // EXCP_SWI
    uint64_t pc, lr, sp, r[31];
    uc_reg_read(uc, UC_ARM64_REG_PC, &pc);
    uc_reg_read(uc, UC_ARM64_REG_LR, &lr);
    uc_reg_read(uc, UC_ARM64_REG_SP, &sp);
    for (int i = 0; i < 29; ++i) uc_reg_read(uc, UC_ARM64_REG_X0 + i, &r[i]);
    fprintf(stderr, "arm64run: processor exception %u at %#llx (lr %#llx, sp %#llx)\n", intno, pc, lr, sp);
    for (int i = 0; i < 29; ++i) fprintf(stderr, "  x%-2d %#18llx%s", i, r[i], i % 4 == 3 ? "\n" : "");
    fprintf(stderr, "\n");
    // Apple's libraries crash with brk after putting the reason in x20 (CRASH_REPORTER message).
    char msg[256];
    if (intno == 7 && uc_mem_read(uc, r[20], msg, sizeof msg - 1) == UC_ERR_OK) {
        msg[sizeof msg - 1] = 0;
        fprintf(stderr, "arm64run: crash message: %s\n", msg);
    }
    exit(134);
}

static void usage(void) {
    fprintf(stderr, "usage: arm64run [--trace] [--root DIR] [--cache DIR] program [arguments]\n"
                    "  --root   folder with arm64 usr/lib/dyld (default ~/arm64/root)\n"
                    "  --cache  folder with dyld_shared_cache_arm64e (default: the mounted arm64e system cryptex)\n");
    exit(2);
}

// The mounted arm64e system cryptex (/Volumes/<train><build>.arm64eSystemCryptex): the one of this
// macOS's own build if it is there, else any.
static void find_cache(char *cache, size_t size) {
    char build[32] = "";
    size_t len = sizeof build;
    sysctlbyname("kern.osversion", build, &len, NULL, 0);
    snprintf(cache, size, "/Volumes/arm64eSystemCryptex/System/Library/dyld");   // reported if none
    DIR *d = opendir("/Volumes");
    if (!d) return;
    bool exact = false;
    for (struct dirent *e; !exact && (e = readdir(d));) {
        const char *suffix = strstr(e->d_name, ".arm64eSystemCryptex");
        if (!suffix || suffix[sizeof ".arm64eSystemCryptex" - 1]) continue;
        exact = build[0] && strstr(e->d_name, build) != NULL;
        snprintf(cache, size, "/Volumes/%s/System/Library/dyld", e->d_name);
    }
    closedir(d);
}

int main(int argc, char **argv, char **envp) {
    char root[1024], cache[1024];
    // macOS's own dyld (Intel macOS ships it with an arm64e part) matches the system exactly.
    if (has_arm64("/usr/lib/dyld")) root[0] = 0;
    else snprintf(root, sizeof root, "%s/arm64/root", getenv("HOME") ? getenv("HOME") : "");
    find_cache(cache, sizeof cache);
    uint32_t self_size = sizeof self_path;
    char self[1024];
    if (_NSGetExecutablePath(self, &self_size) != 0 || !realpath(self, self_path)) self_path[0] = 0;
    const char *argv0 = NULL;
    int i = 1;
    for (; i < argc && argv[i][0] == '-'; ++i) {
        if (!strcmp(argv[i], "--trace")) trace = 1;
        else if (!strcmp(argv[i], "--argv0") && i + 1 < argc) argv0 = argv[++i];   // what the program is called
        else if (!strcmp(argv[i], "--root") && i + 1 < argc) snprintf(root, sizeof root, "%s", argv[++i]);
        else if (!strcmp(argv[i], "--cache") && i + 1 < argc) snprintf(cache, sizeof cache, "%s", argv[++i]);
        else usage();
    }
    if (i >= argc) usage();
    char exe[1024];
    if (!realpath(argv[i], exe)) die("can't find the program");
    if (argv0) argv[i] = (char *)argv0;

    pthread_key_create(&cpu_key, cpu_destroy);
    signal(SIGINFO, on_siginfo);
    cpu = cpu_new();
    cpu->kport = mach_thread_self();

    struct image prog, dyld;
    load_image(exe, 0, &prog);
    make_commpage();
    uint64_t entry, sp;
    if (prog.main_off || prog.dylinker[0]) {
        char path[1100];
        snprintf(path, sizeof path, "%s/usr/lib/dyld", root);
        load_image(path, DYLD_BASE, &dyld);
        char env_cache[1100];
        snprintf(env_cache, sizeof env_cache, "%s/dyld_shared_cache_arm64e", cache);
        if (access(env_cache, R_OK) != 0) {
            fprintf(stderr, "arm64run: no arm64 system libraries at %s: attach the arm64e system cryptex "
                            "(hdiutil attach -readonly -nobrowse <image>) or name its dyld folder with --cache\n", cache);
            exit(127);
        }
        snprintf(env_cache, sizeof env_cache, "DYLD_SHARED_CACHE_DIR=%s", cache);
        char *extra[] = {"DYLD_SHARED_REGION=private", env_cache, NULL};
        sp = build_stack(prog.base, argc - i, argv + i, envp, extra, exe);
        entry = dyld.entry;
        TRACE("dyld entry %#llx, program at %#llx\n", entry, prog.base);
    } else {
        sp = build_stack(0, argc - i, argv + i, envp, NULL, exe);
        entry = prog.entry;
    }
    uc_reg_write(uc, UC_ARM64_REG_SP, &sp);

    cpu_run(entry);
    // The main thread ended without exit() (pthread_exit): the process lasts while other threads
    // do, as it would.
    if (cpu->done) pthread_exit(NULL);
    return 0;
}
