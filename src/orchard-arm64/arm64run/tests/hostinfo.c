// host_info names an arm64 processor (arm64run fixes the Intel kernel's answer): HOST_BASIC_INFO
// and HOST_PREFERRED_USER_ARCH, which libraries check to pick their code.
#include <mach/mach.h>
#include <stdio.h>

int main(void) {
    host_basic_info_data_t basic;
    mach_msg_type_number_t n = HOST_BASIC_INFO_COUNT;
    kern_return_t kr = host_info(mach_host_self(), HOST_BASIC_INFO, (host_info_t)&basic, &n);
    struct { cpu_type_t type; cpu_subtype_t subtype; } pref = {0, 0};
    mach_msg_type_number_t m = 2;
    kern_return_t kr2 = host_info(mach_host_self(), 12 /*HOST_PREFERRED_USER_ARCH*/, (host_info_t)&pref, &m);
    printf("basic: %d, cpu type %#x subtype %d; preferred: %d, cpu type %#x\n", kr, basic.cpu_type, basic.cpu_subtype, kr2, pref.type);
    return kr == KERN_SUCCESS && basic.cpu_type == CPU_TYPE_ARM64 && (kr2 != KERN_SUCCESS || pref.type == CPU_TYPE_ARM64) ? 0 : 1;
}
