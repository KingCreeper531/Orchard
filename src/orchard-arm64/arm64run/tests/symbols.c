// Names for code addresses in the arm64 system libraries, for reading arm64run's SIGINFO reports.
// Run it under arm64run: the shared cache lands at the same place every time.
//   arm64run out/symbols <address>...
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv) {
    for (int i = 1; i < argc; ++i) {
        unsigned long long a = strtoull(argv[i], NULL, 0);
        Dl_info d;
        if (dladdr((void *)a, &d) && d.dli_fname) {
            const char *image = d.dli_fname, *slash = image;
            for (const char *p = image; *p; ++p) if (*p == '/') slash = p + 1;
            printf("%#llx  %s`%s + %llu\n", a, slash, d.dli_sname ? d.dli_sname : "?",
                   d.dli_saddr ? a - (unsigned long long)d.dli_saddr : 0ull);
        } else {
            printf("%#llx  ?\n", a);
        }
    }
    return 0;
}
