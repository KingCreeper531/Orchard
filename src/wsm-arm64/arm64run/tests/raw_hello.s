// Milestone 1: an arm64 program that talks to the macOS kernel directly, without libSystem.
// write(1, msg, len); exit(0). Darwin arm64: syscall number in x16, svc #0x80, carry set on error.
.globl _main
.p2align 2
_main:
    mov     x0, #1
    adr     x1, msg
    adr     x2, msg_end
    sub     x2, x2, x1
    mov     x16, #4             // SYS_write
    svc     #0x80
    mov     x0, #0
    mov     x16, #1             // SYS_exit
    svc     #0x80
msg:
    .ascii  "hello from arm64, run by Orchard\n"
msg_end:
