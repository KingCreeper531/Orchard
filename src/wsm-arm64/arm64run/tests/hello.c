// Milestone 2: an ordinary arm64 C program, on Apple's arm64 libSystem and dyld.
#include <stdio.h>
#include <sys/utsname.h>

int main(int argc, char **argv) {
    struct utsname u;
    uname(&u);
    printf("hello from arm64 libSystem: %s %s, %d argument(s)\n", u.sysname, u.release, argc - 1);
    return 0;
}
