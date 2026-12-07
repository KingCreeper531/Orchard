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
#include <errno.h>
#include <fcntl.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <mach-o/fat.h>
#include <mach-o/loader.h>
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
#define ARM_THREAD_STATE64 6
#define STACK_BASE 0x170000000ull     // the main thread's stack, below the arm64 shared cache
#define STACK_SIZE (8ull << 20)
#define DYLD_BASE 0x160000000ull       // where arm64 dyld is loaded (it is position independent)
#define COMMPAGE_RW 0xFFFFFC000ull     // _COMM_PAGE64_BASE_ADDRESS
#define COMMPAGE_RO 0xFFFFF4000ull     // _COMM_PAGE64_RO_ADDRESS
#define PAGE 4096ull

static uc_engine *uc;
static int trace = 0;
static uint64_t arm64_thread_start, arm64_wqthread;   // libpthread's entry points for new threads

static void die(const char *what) { fprintf(stderr, "arm64run: %s\n", what); exit(127); }
static void die_uc(const char *what, uc_err e) { fprintf(stderr, "arm64run: %s: %s\n", what, uc_strerror(e)); exit(127); }
#define TRACE(...) do { if (trace) fprintf(stderr, "[arm64run] " __VA_ARGS__); } while (0)

// ---- memory: every region is mapped at the same address for the host and the emulated CPU.
// mapped[] lists what the emulated CPU has, sorted and without overlaps.

struct range { uint64_t s, e; };
static struct range *mapped;
static size_t nmapped, capmapped;

static uint64_t page_down(uint64_t a) { return a & ~(PAGE - 1); }
static uint64_t page_up(uint64_t a) { return (a + PAGE - 1) & ~(PAGE - 1); }

static void add_range(uint64_t s, uint64_t e) {
    if (nmapped == capmapped) {
        capmapped = capmapped ? capmapped * 2 : 64;
        mapped = realloc(mapped, capmapped * sizeof *mapped);
    }
    size_t i = 0;
    while (i < nmapped && mapped[i].s < s) ++i;
    memmove(mapped + i + 1, mapped + i, (nmapped - i) * sizeof *mapped);
    mapped[i] = (struct range){s, e};
    ++nmapped;
}

// Maps [s, e) into the emulated CPU, skipping what it already has.
static void map_missing(uint64_t s, uint64_t e, int prot) {
    s = page_down(s); e = page_up(e);
    uint64_t at = s;
    size_t i = 0;
    while (at < e) {
        while (i < nmapped && mapped[i].e <= at) ++i;
        uint64_t stop = e;
        if (i < nmapped && mapped[i].s <= at) { at = mapped[i].e; continue; }
        if (i < nmapped && mapped[i].s < stop) stop = mapped[i].s;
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

// The program unmapped [s, e): the emulated CPU must not keep it.
static void forget(uint64_t s, uint64_t e) {
    s = page_down(s); e = page_up(e);
    for (size_t i = 0; i < nmapped;) {
        struct range r = mapped[i];
        if (r.e <= s || r.s >= e) { ++i; continue; }
        // Unicorn can't split a region mapped from a pointer: drop it whole, then map back what
        // stays (it is mapped again from the same host memory).
        uc_mem_unmap(uc, r.s, r.e - r.s);
        memmove(mapped + i, mapped + i + 1, (nmapped - i - 1) * sizeof *mapped);
        --nmapped;
        TRACE("unmap %#llx-%#llx\n", r.s, r.e);
        if (r.s < s) map_missing(r.s, s, UC_PROT_ALL);
        if (r.e > e) map_missing(e, r.e, UC_PROT_ALL);
    }
    uc_ctl_remove_cache(uc, s, e);
}

// Protection changed on [s, e) (mprotect, vm_protect, mmap over it).
static void reprotect(uint64_t s, uint64_t e, int prot) {
    s = page_down(s); e = page_up(e);
    for (size_t i = 0; i < nmapped; ++i) {
        uint64_t a = mapped[i].s > s ? mapped[i].s : s, b = mapped[i].e < e ? mapped[i].e : e;
        if (a < b) uc_mem_protect(uc, a, b - a, prot & UC_PROT_ALL);
    }
    uc_ctl_remove_cache(uc, s, e);
}

// Host memory at exactly addr (it has to be free).
static void *alloc_at(uint64_t addr, uint64_t size) {
    void *p = mmap((void *)addr, size, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE | MAP_FIXED, -1, 0);
    if (p == MAP_FAILED) die("can't reserve memory at the program's address");
    return p;
}

// The emulated CPU touched an address it doesn't have: if the host has memory there (the kernel
// mapped it for the program), map the whole host region in and carry on.
static bool hook_unmapped(uc_engine *u, uc_mem_type type, uint64_t addr, int size, int64_t value, void *user) {
    (void)u; (void)size; (void)value; (void)user;
    mach_vm_address_t a = addr;
    mach_vm_size_t sz = 0;
    vm_region_basic_info_data_64_t info;
    mach_msg_type_number_t n = VM_REGION_BASIC_INFO_COUNT_64;
    mach_port_t obj;
    if (mach_vm_region(mach_task_self(), &a, &sz, VM_REGION_BASIC_INFO_64, (vm_region_info_t)&info, &n, &obj) == KERN_SUCCESS &&
        a <= addr && addr < a + sz && (info.protection & VM_PROT_READ)) {
        // The host's memory has no execute permission (see on_svc): readable is executable here.
        map_missing(a, a + sz, info.protection | UC_PROT_EXEC);
        return true;
    }
    uint64_t pc;
    uc_reg_read(uc, UC_ARM64_REG_PC, &pc);
    fprintf(stderr, "arm64run: %s of unmapped memory at %#llx (pc %#llx)\n",
            type == UC_MEM_FETCH_UNMAPPED ? "execution" : type == UC_MEM_WRITE_UNMAPPED ? "write" : "read", addr, pc);
    return false;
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
        p[0x090] = 1;    // mach_absolute_time() reads the counter register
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
//   8000 task_restartable_ranges_register, 8001 task_restartable_ranges_synchronize: the ranges
//   (objc_msgSend's cache lookup) only matter when a thread is interrupted inside one, which is
//   up to arm64run's own thread switching.
static bool mig_reply_here(const uint64_t *x) {
    if ((x[1] & 3) != 3) return false;   // a request with a reply (MACH_SEND_MSG | MACH_RCV_MSG)
    int32_t id = (int32_t)(x[4] >> 32);
    if (id != 8000 && id != 8001) return false;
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
    reply->ret = KERN_SUCCESS;
    TRACE("mach message %d answered here\n", id);
    uint64_t ok = MACH_MSG_SUCCESS;
    uc_reg_write(uc, UC_ARM64_REG_X0, &ok);
    return true;
}

// Requests the kernel answers, but with the Intel processor in the answer: what to change in the
// reply once it's back. host_info (200): HOST_BASIC_INFO (1) and HOST_PREFERRED_USER_ARCH (12).
struct msg_fixup { int32_t id, flavor; uint64_t buf; };

static struct msg_fixup msg_before(const uint64_t *x) {
    struct msg_fixup f = {0, 0, 0};
    if ((x[1] & 3) != 3) return f;
    f.id = (int32_t)(x[4] >> 32);
    f.buf = x[0];
    if (f.id == 200) f.flavor = *(const int32_t *)(x[0] + 32);   // after the header and NDR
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

static void on_svc(void) {
    uint64_t x[8], x16;
    for (int i = 0; i < 8; ++i) uc_reg_read(uc, xreg[i], &x[i]);
    uc_reg_read(uc, UC_ARM64_REG_X16, &x16);
    int64_t number = (int64_t)x16;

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
        struct msg_fixup fix = {0, 0, 0};
        if (trap == 47) fix = msg_before(x);
        result = host_syscall8(0x1000000 | (uint64_t)trap, x, &second, &carry);
        x[4] = prot_asked;
        if (trap == 47 && result == MACH_MSG_SUCCESS) msg_after(fix);
        TRACE("mach trap %d(%#llx, %#llx, %#llx) -> %#llx\n", trap, x[0], x[1], x[2], result);
        if (result == KERN_SUCCESS) {
            if (trap == 12) forget(x[1], x[1] + x[2]);                    // mach_vm_deallocate
            else if (trap == 14) reprotect(x[1], x[1] + x[2], (int)x[4]); // mach_vm_protect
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
        // threads will be started by arm64run, at the arm64 entry points kept here.
        arm64_thread_start = x[0];
        arm64_wqthread = x[1];
        TRACE("bsdthread_register: arm64 thread_start %#llx, wqthread %#llx\n", x[0], x[1]);
        // DISPATCHFUNC FINEPRIO BSDTHREADCTL SETSELF QOS_MAINTENANCE KEVENT WORKLOOP QOS_DEFAULT
        bsd_return(0x400000DF, 0, 0);
        return;
    case 274: { // sysctlbyname(name, namelen, old, oldlenp, new, newlen)
        int i = hw_index((const char *)x[0], x[1]);
        if (i >= 0) { hw_answer(i, x[2], x[3]); return; }
        break;
    }
    }
    // The host never runs the program's memory, only the emulated processor does: ask the kernel
    // for memory without execute permission (it would check Intel code signatures for it).
    uint64_t prot_asked = 0;
    if (number == 74 || number == 197) { prot_asked = x[2]; x[2] &= ~(uint64_t)PROT_EXEC; }
    result = host_syscall8(0x2000000 | (uint64_t)number, x, &second, &carry);
    TRACE("syscall %lld(%#llx, %#llx, %#llx, %#llx) -> %#llx%s\n", number, x[0], x[1], x[2], x[3], result,
          carry ? " (error)" : "");
    if (trace && number == 202 && x[1] >= 2) {
        const int *mib = (const int *)x[0];
        TRACE("  sysctl {%d, %d%s}\n", mib[0], mib[1], x[1] > 2 ? ", ..." : "");
    }
    if (!carry) {
        if (number == 73) forget(x[0], x[0] + x[1]);                                       // munmap
        else if (number == 74) reprotect(x[0], x[0] + x[1], (int)prot_asked);             // mprotect
        else if (number == 197 && (x[3] & MAP_FIXED)) reprotect(result, result + x[1], (int)prot_asked);  // mmap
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

int main(int argc, char **argv, char **envp) {
    char root[1024], cache[1024];
    snprintf(root, sizeof root, "%s/arm64/root", getenv("HOME") ? getenv("HOME") : "");
    snprintf(cache, sizeof cache, "%s", "/Volumes/CheerG25G83.arm64eSystemCryptex/System/Library/dyld");
    int i = 1;
    for (; i < argc && argv[i][0] == '-'; ++i) {
        if (!strcmp(argv[i], "--trace")) trace = 1;
        else if (!strcmp(argv[i], "--root") && i + 1 < argc) snprintf(root, sizeof root, "%s", argv[++i]);
        else if (!strcmp(argv[i], "--cache") && i + 1 < argc) snprintf(cache, sizeof cache, "%s", argv[++i]);
        else usage();
    }
    if (i >= argc) usage();
    char exe[1024];
    if (!realpath(argv[i], exe)) die("can't find the program");

    uc_err e = uc_open(UC_ARCH_ARM64, UC_MODE_ARM, &uc);
    if (e != UC_ERR_OK) die_uc("starting the ARM processor", e);
    uc_ctl_set_cpu_model(uc, UC_CPU_ARM64_MAX);
    uc_hook h1, h2;
    uc_hook_add(uc, &h1, UC_HOOK_INTR, hook_intr, NULL, 1, 0);
    uc_hook_add(uc, &h2, UC_HOOK_MEM_UNMAPPED, hook_unmapped, NULL, 1, 0);

    struct image prog, dyld;
    load_image(exe, 0, &prog);
    make_commpage();
    uint64_t entry, sp;
    if (prog.main_off || prog.dylinker[0]) {
        char path[1100];
        snprintf(path, sizeof path, "%s/usr/lib/dyld", root);
        load_image(path, DYLD_BASE, &dyld);
        char env_cache[1100];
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

    e = uc_emu_start(uc, entry, 0, 0, 0);
    if (e != UC_ERR_OK) {
        uint64_t pc, lr;
        uc_reg_read(uc, UC_ARM64_REG_PC, &pc);
        uc_reg_read(uc, UC_ARM64_REG_LR, &lr);
        fprintf(stderr, "arm64run: stopped at pc %#llx (lr %#llx): %s\n", pc, lr, uc_strerror(e));
        return 134;
    }
    return 0;
}
