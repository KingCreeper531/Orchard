// Self-modifying code: write a function, run it, rewrite it in place, run it again. The rewrite
// has to be seen every time (unicorn-fast-writes.patch keeps code pages on the checked path).
#include <libkern/OSCacheControl.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/mman.h>

int main(void) {
    uint32_t *code = mmap(NULL, 16384, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_ANON | MAP_PRIVATE, -1, 0);
    if (code == MAP_FAILED) { perror("mmap"); return 1; }
    int (*fn)(void) = (int (*)(void))code;
    int wrong = 0;
    for (int i = 0; i < 2000; ++i) {
        code[0] = 0x52800000 | ((uint32_t)(i & 0xffff) << 5);   // mov w0, #i
        code[1] = 0xd65f03c0;                                     // ret
        sys_icache_invalidate(code, 8);
        if (fn() != i) ++wrong;
    }
    // Data next to code on the same page: writes there must not lose the code check either.
    volatile uint32_t *data = code + 512;
    for (int i = 0; i < 2000; ++i) {
        data[0] = i;
        code[0] = 0x52800000 | ((uint32_t)((i * 7) & 0xffff) << 5);
        sys_icache_invalidate(code, 8);
        if (fn() != ((i * 7) & 0xffff) || data[0] != (uint32_t)i) ++wrong;
    }
    printf("self-modifying code: %d wrong of 4000\n", wrong);
    return wrong != 0;
}
