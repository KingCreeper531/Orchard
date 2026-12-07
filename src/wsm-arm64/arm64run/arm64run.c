// arm64run: runs an arm64 (Apple silicon) macOS program inside Orchard's Intel macOS.
//
// The program's instructions run on an emulated ARM processor (Unicorn). Everything else is real
// macOS: the program and the translator share one address space (an address means the same in
// both), so a call into the macOS kernel is passed on as it is, with only the registers moved from
// the ARM convention (number in x16, arguments in x0-x7, carry flag on error) to the Intel one.
//
// Milestone 1: a program linked without libSystem (LC_UNIXTHREAD), BSD system calls.
#include <errno.h>
#include <fcntl.h>
#include <mach-o/fat.h>
#include <mach-o/loader.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <unicorn/unicorn.h>

#ifndef CPU_TYPE_ARM64
#define CPU_TYPE_ARM64 (CPU_TYPE_ARM | CPU_ARCH_ABI64)
#endif
#define ARM_THREAD_STATE64 6
#define STACK_SIZE (8ull << 20)

static uc_engine *uc;
static int trace = 0;

static void die(const char *what) { fprintf(stderr, "arm64run: %s\n", what); exit(127); }
static void die_uc(const char *what, uc_err e) { fprintf(stderr, "arm64run: %s: %s\n", what, uc_strerror(e)); exit(127); }

// ---- memory: every region is mapped at the same address for the host and the emulated CPU

static void map_identity(uint64_t addr, uint64_t size, int prot) {
    uc_err e = uc_mem_map_ptr(uc, addr, size, prot & (UC_PROT_READ | UC_PROT_WRITE | UC_PROT_EXEC), (void *)addr);
    if (e != UC_ERR_OK) die_uc("mapping memory for the ARM processor", e);
}

// Host memory at exactly addr (it has to be free).
static void *alloc_at(uint64_t addr, uint64_t size) {
    void *p = mmap((void *)addr, size, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE | MAP_FIXED, -1, 0);
    if (p == MAP_FAILED) die("can't reserve memory at the program's address");
    return p;
}

// ---- loading the program

struct image {
    uint64_t entry;          // LC_UNIXTHREAD pc
    uint64_t text_base;      // the __TEXT segment (the program's mach header)
};

static const uint8_t *arm64_slice(const uint8_t *file, size_t size, size_t *slice_size) {
    const struct fat_header *fh = (const struct fat_header *)file;
    if (size >= sizeof *fh && (OSSwapBigToHostInt32(fh->magic) == FAT_MAGIC)) {
        uint32_t n = OSSwapBigToHostInt32(fh->nfat_arch);
        const struct fat_arch *fa = (const struct fat_arch *)(fh + 1);
        for (uint32_t i = 0; i < n; ++i)
            if ((cpu_type_t)OSSwapBigToHostInt32(fa[i].cputype) == CPU_TYPE_ARM64) {
                *slice_size = OSSwapBigToHostInt32(fa[i].size);
                return file + OSSwapBigToHostInt32(fa[i].offset);
            }
        die("the program has no arm64 code");
    }
    *slice_size = size;
    return file;
}

static void load_image(const char *path, struct image *img) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) die("can't open the program");
    struct stat st;
    fstat(fd, &st);
    const uint8_t *file = mmap(NULL, st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (file == MAP_FAILED) die("can't read the program");
    size_t slice_size;
    const uint8_t *m = arm64_slice(file, st.st_size, &slice_size);
    const struct mach_header_64 *mh = (const struct mach_header_64 *)m;
    if (mh->magic != MH_MAGIC_64 || mh->cputype != CPU_TYPE_ARM64) die("not an arm64 Mach-O program");

    memset(img, 0, sizeof *img);
    const uint8_t *lc = (const uint8_t *)(mh + 1);
    for (uint32_t i = 0; i < mh->ncmds; ++i, lc += ((const struct load_command *)lc)->cmdsize) {
        const struct load_command *c = (const struct load_command *)lc;
        if (c->cmd == LC_SEGMENT_64) {
            const struct segment_command_64 *seg = (const struct segment_command_64 *)c;
            if (seg->vmsize == 0 || (seg->initprot == 0 && seg->maxprot == 0)) continue;   // __PAGEZERO
            uint8_t *at = alloc_at(seg->vmaddr, seg->vmsize);
            if (seg->filesize) memcpy(at, m + seg->fileoff, seg->filesize);
            map_identity(seg->vmaddr, seg->vmsize, seg->initprot | UC_PROT_READ);
            if (!strcmp(seg->segname, SEG_TEXT)) img->text_base = seg->vmaddr;
            if (trace) fprintf(stderr, "[arm64run] %-16.16s %#llx-%#llx prot %d\n", seg->segname,
                               seg->vmaddr, seg->vmaddr + seg->vmsize, seg->initprot);
        } else if (c->cmd == LC_UNIXTHREAD) {
            const uint32_t *t = (const uint32_t *)(c + 1);
            if (t[0] != ARM_THREAD_STATE64) die("unknown thread state in the program");
            const uint64_t *regs = (const uint64_t *)(t + 2);   // x0-x28, fp, lr, sp, pc
            img->entry = regs[32];
        } else if (c->cmd == LC_MAIN) {
            die("this program needs dyld and libSystem (milestone 2)");
        }
    }
    if (!img->entry) die("the program has no entry point");
}

// The initial stack, as the kernel lays it out for a program without dyld:
// argc, argv[], 0, envp[], 0, apple[], 0, then the strings.
static uint64_t build_stack(int argc, char **argv, char **envp) {
    const uint64_t base = 0x170000000ull;   // below the region arm64 shared caches use
    uint8_t *mem = alloc_at(base, STACK_SIZE);
    map_identity(base, STACK_SIZE, UC_PROT_READ | UC_PROT_WRITE);
    uint64_t top = base + STACK_SIZE;
    int envc = 0;
    while (envp[envc]) ++envc;
    const char *apple[] = {"executable_path=", NULL};
    uint64_t *ptrs = calloc(argc + envc + 4, sizeof(uint64_t));
    char *s = (char *)top;
    #define PUSH_STR(str) (s -= strlen(str) + 1, strcpy(s, str), (uint64_t)s)
    int n = 0;
    for (int i = 0; i < argc; ++i) ptrs[n++] = PUSH_STR(argv[i]);
    for (int i = 0; i < envc; ++i) ptrs[n++] = PUSH_STR(envp[i]);
    char exe[1100];
    snprintf(exe, sizeof exe, "executable_path=%s", argv[0]);
    uint64_t apple0 = PUSH_STR(exe);
    (void)apple;
    uint64_t sp = ((uint64_t)s - 8 * (argc + envc + 6)) & ~15ull;
    uint64_t *w = (uint64_t *)sp;
    *w++ = argc;
    for (int i = 0; i < argc; ++i) *w++ = ptrs[i];
    *w++ = 0;
    for (int i = 0; i < envc; ++i) *w++ = ptrs[argc + i];
    *w++ = 0;
    *w++ = apple0;
    *w++ = 0;
    free(ptrs);
    (void)mem;
    return sp;
}

// ---- system calls

// One call into the Intel macOS kernel. class: 0x2000000 BSD, 0x1000000 Mach trap.
static uint64_t host_syscall(uint64_t number, const uint64_t a[6], uint64_t *second, int *failed) {
    register uint64_t r10 __asm__("r10") = a[3];
    register uint64_t r8 __asm__("r8") = a[4];
    register uint64_t r9 __asm__("r9") = a[5];
    uint64_t rax = number, rdx = a[2];
    unsigned char carry;
    __asm__ volatile("syscall"
                     : "+a"(rax), "+d"(rdx), "=@ccc"(carry), "+r"(r10), "+r"(r8), "+r"(r9)
                     : "D"(a[0]), "S"(a[1])
                     : "rcx", "r11", "memory", "cc");
    *second = rdx;
    *failed = carry;
    return rax;
}

#define NZCV_C (1u << 29)

static void on_svc(void) {
    uint64_t x[8], x16, nzcv;
    static const int regs[8] = {UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2, UC_ARM64_REG_X3,
                                UC_ARM64_REG_X4, UC_ARM64_REG_X5, UC_ARM64_REG_X6, UC_ARM64_REG_X7};
    for (int i = 0; i < 8; ++i) uc_reg_read(uc, regs[i], &x[i]);
    uc_reg_read(uc, UC_ARM64_REG_X16, &x16);
    uc_reg_read(uc, UC_ARM64_REG_NZCV, &nzcv);
    int64_t number = (int64_t)x16;

    if (number == (int64_t)0x80000000) {
        // Platform call: x3 = 2 sets the thread's TSD base (TPIDRRO_EL0).
        if (x[3] == 2) uc_reg_write(uc, UC_ARM64_REG_TPIDRRO_EL0, &x[0]);
        uint64_t zero = 0;
        uc_reg_write(uc, UC_ARM64_REG_X0, &zero);
        return;
    }
    uint64_t second = 0, result;
    int failed = 0;
    if (number < 0) {   // Mach trap: returns a kern_return_t, no carry flag
        result = host_syscall(0x1000000 | (uint64_t)(-number), x, &second, &failed);
        uc_reg_write(uc, UC_ARM64_REG_X0, &result);
        if (trace) fprintf(stderr, "[arm64run] mach trap %lld -> %#llx\n", -number, result);
        return;
    }
    if (number == 0) {  // syscall(2): the number is the first argument
        number = (int64_t)x[0];
        memmove(x, x + 1, 7 * sizeof x[0]);
    }
    result = host_syscall(0x2000000 | (uint64_t)number, x, &second, &failed);
    if (trace) fprintf(stderr, "[arm64run] syscall %lld(%#llx, %#llx, %#llx) -> %#llx%s\n", number, x[0], x[1],
                       x[2], result, failed ? " (error)" : "");
    nzcv = failed ? (nzcv | NZCV_C) : (nzcv & ~(uint64_t)NZCV_C);
    uc_reg_write(uc, UC_ARM64_REG_X0, &result);
    if (!failed) uc_reg_write(uc, UC_ARM64_REG_X1, &second);
    uc_reg_write(uc, UC_ARM64_REG_NZCV, &nzcv);
}

static void hook_intr(uc_engine *u, uint32_t intno, void *user) {
    (void)u; (void)user;
    if (intno == 2) { on_svc(); return; }   // EXCP_SWI
    uint64_t pc;
    uc_reg_read(uc, UC_ARM64_REG_PC, &pc);
    fprintf(stderr, "arm64run: processor exception %u at %#llx\n", intno, pc);
    exit(134);
}

static bool hook_unmapped(uc_engine *u, uc_mem_type type, uint64_t addr, int size, int64_t value, void *user) {
    (void)u; (void)size; (void)value; (void)user;
    uint64_t pc;
    uc_reg_read(uc, UC_ARM64_REG_PC, &pc);
    fprintf(stderr, "arm64run: %s of unmapped memory at %#llx (pc %#llx)\n",
            type == UC_MEM_FETCH_UNMAPPED ? "execution" : type == UC_MEM_WRITE_UNMAPPED ? "write" : "read", addr, pc);
    return false;
}

int main(int argc, char **argv, char **envp) {
    if (argc > 1 && !strcmp(argv[1], "--trace")) { trace = 1; --argc; ++argv; }
    if (argc < 2) { fprintf(stderr, "usage: arm64run [--trace] program [arguments]\n"); return 2; }

    uc_err e = uc_open(UC_ARCH_ARM64, UC_MODE_ARM, &uc);
    if (e != UC_ERR_OK) die_uc("starting the ARM processor", e);
    uc_ctl_set_cpu_model(uc, UC_CPU_ARM64_MAX);

    struct image img;
    load_image(argv[1], &img);
    uint64_t sp = build_stack(argc - 1, argv + 1, envp);
    uc_reg_write(uc, UC_ARM64_REG_SP, &sp);

    uc_hook h1, h2;
    uc_hook_add(uc, &h1, UC_HOOK_INTR, hook_intr, NULL, 1, 0);
    uc_hook_add(uc, &h2, UC_HOOK_MEM_UNMAPPED, hook_unmapped, NULL, 1, 0);

    e = uc_emu_start(uc, img.entry, 0, 0, 0);
    if (e != UC_ERR_OK) {
        uint64_t pc;
        uc_reg_read(uc, UC_ARM64_REG_PC, &pc);
        fprintf(stderr, "arm64run: stopped at %#llx: %s\n", pc, uc_strerror(e));
        return 134;
    }
    return 0;
}
