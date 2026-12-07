// What an arm64 program learns about the machine: it should see an Apple silicon Mac.
#include <mach-o/arch.h>
#include <stdio.h>
#include <sys/sysctl.h>
#include <sys/utsname.h>

static int num(const char *name) {
    int v = -1;
    size_t len = sizeof v;
    if (sysctlbyname(name, &v, &len, NULL, 0) != 0) return -1;
    return v;
}

int main(void) {
    struct utsname u;
    uname(&u);
    char machine[32] = "";
    size_t len = sizeof machine;
    sysctlbyname("hw.machine", machine, &len, NULL, 0);
    printf("uname -m: %s\n", u.machine);
    printf("hw.machine: %s\n", machine);
    printf("hw.cputype: %#x, hw.cpusubtype: %d\n", num("hw.cputype"), num("hw.cpusubtype"));
    printf("hw.optional.arm64: %d, sysctl.proc_translated: %d\n", num("hw.optional.arm64"), num("sysctl.proc_translated"));
    printf("hw.ncpu: %d\n", num("hw.ncpu"));
    return 0;
}
