// A bad load followed, in the same block, by a load from fresh memory that arm64run maps in on
// first touch, then a system call. The fault has to end the program (exit 134): the load that
// succeeds after it must not clear it, and the write must not run.
.globl _main
.p2align 2
_main:
    mov     x0, #0              // mmap(NULL, 16384, PROT_READ|PROT_WRITE, MAP_ANON|MAP_PRIVATE, -1, 0)
    mov     x1, #16384
    mov     x2, #3
    mov     x3, #0x1002
    mov     x4, #-1
    mov     x5, #0
    mov     x16, #197           // SYS_mmap
    svc     #0x80
    mov     x9, x0              // fresh memory, never touched
    mov     x10, #8
    ldr     x11, [x10]          // bad load
    ldr     x12, [x9]           // first touch of the fresh page
    mov     x0, #1
    adr     x1, msg
    adr     x2, msg_end
    sub     x2, x2, x1
    mov     x16, #4             // SYS_write: must not happen
    svc     #0x80
    mov     x0, #0
    mov     x16, #1             // SYS_exit(0): must not happen
    svc     #0x80
msg:
    .ascii  "still running after the bad load\n"
msg_end:
